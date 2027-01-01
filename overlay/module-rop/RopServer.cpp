#include "RopPipe.h"
#include <objbase.h>
#pragma comment(lib, "ole32.lib")
#include <nlohmann/json.hpp>
#include "../mptrack/DebugApi.h"

#include <array>
#include <cstdio>
#include <chrono>
#include <deque>
#include <set>
#include <string>
#include <vector>

namespace
{
using Json = nlohmann::json;
constexpr wchar_t windowClass[] = L"OpenMPT.ROP.0.1";
constexpr DWORD requestLimit = 4096;
constexpr uint32_t rowLimit = 32;
constexpr UINT_PTR pollTimer = 1;

const RopHostV1 *host = nullptr;
const MptDebugInitHost *extended = nullptr;
const MptOrderInitHost *orderHost = nullptr;
const MptPreviewInitHost *previewHost = nullptr;
const MptWriteInitHost *writeHost = nullptr;
const MptInspectInitHost *inspectHost = nullptr;
const MptEditInitHost *editHost = nullptr;

// 管道按请求短连。仅在界面线程保留最近一份提案，不落盘。
constexpr ULONGLONG previewLifetime = 120000;
struct PendingPreview
{
	std::string id;
	RopNotePreview plan{};
	ULONGLONG expires = 0;
};
PendingPreview pending;
struct PendingEdit
{
	std::string id;
	std::string target;
	std::string before;
	std::string after;
	uint32_t pid = 0;
	uint64_t document = 0, revision = 0;
	ULONGLONG expires = 0;
};
PendingEdit editPending;
struct PendingAtomicEdit
{
	std::string id;
	RopAtomicEdit plan{};
	ULONGLONG expires = 0;
};
PendingAtomicEdit atomicPending;
HMODULE instance = nullptr;
HWND window = nullptr;
HANDLE pipeHandle = INVALID_HANDLE_VALUE;
bool connected = false;
bool draining = false;
std::string pendingReply;
ULONGLONG lastActivity = 0;

void Log(const char *event)
{
	wchar_t path[MAX_PATH];
	const DWORD length = GetModuleFileNameW(instance, path, MAX_PATH);
	if(!length || length >= MAX_PATH)
		return;
	auto *slash = wcsrchr(path, L'\\');
	if(!slash || wcscpy_s(slash + 1, MAX_PATH - (slash + 1 - path), L"rop.log") != 0)
		return;
	if(auto *file = _wfopen(path, L"ab"))
	{
		std::fprintf(file, "%lu %s\r\n", GetCurrentProcessId(), event);
		std::fclose(file);
	}
}

// 磁盘日志供编辑器和外部脚本跟踪。内存记录独立保留，便于诊断目录不可写的情况。
std::deque<Json> recent;
uint64_t sequence = 0;
DWORD logError = ERROR_SUCCESS;

DWORD AppendTrace(const std::string &line)
{
	wchar_t path[MAX_PATH];
	const DWORD n = GetModuleFileNameW(instance, path, MAX_PATH);
	if(!n || n >= MAX_PATH)
		return ERROR_BAD_PATHNAME;
	auto *slash = wcsrchr(path, L'\\');
	if(!slash)
		return ERROR_BAD_PATHNAME;
	std::wstring file(path, slash);
	file += L"\\rop-trace.jsonl";
	WIN32_FILE_ATTRIBUTE_DATA info{};
	if(GetFileAttributesExW(file.c_str(), GetFileExInfoStandard, &info)
		&& (info.nFileSizeHigh || info.nFileSizeLow >= 2 * 1024 * 1024))
	{
		if(!MoveFileExW(file.c_str(), (file + L".1").c_str(), MOVEFILE_REPLACE_EXISTING))
			return GetLastError();
	}
	HANDLE out = CreateFileW(file.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
		nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
	if(out == INVALID_HANDLE_VALUE)
		return GetLastError();
	DWORD written = 0;
	const BOOL ok = WriteFile(out, line.data(), static_cast<DWORD>(line.size()), &written, nullptr);
	const DWORD error = ok ? (written == line.size() ? ERROR_SUCCESS : ERROR_WRITE_FAULT) : GetLastError();
	CloseHandle(out);
	return error;
}

void Trace(const char *event, const Json *request = nullptr, const Json *reply = nullptr, int64_t elapsed = 0, DWORD winError = 0) noexcept
{
	try
	{
		SYSTEMTIME t{};
		GetSystemTime(&t);
		char stamp[32];
		sprintf_s(stamp, "%04u-%02u-%02uT%02u:%02u:%02u.%03uZ", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
		Json row = {{"time", stamp}, {"pid", GetCurrentProcessId()}, {"seq", ++sequence}, {"event", event}};
		if(winError)
			row["win32"] = winError;
		if(request)
		{
			row["elapsedUs"] = elapsed;
			row["method"] = "unknown";
			if(request->is_object())
			{
				const auto &req = *request;
				if(req.contains("id") && req["id"].is_number_integer())
					row["id"] = req["id"];
				// 只记录已知方法与数值坐标，不保存任意文本、音符数据或原始报文。
				if(req.contains("method") && (req["method"] == "rop.hello" || req["method"] == "song.get" || req["method"] == "project.inspect" || req["method"] == "project.snapshot" || req["method"] == "project.page"
					|| req["method"] == "pattern.read" || req["method"] == "pattern.region" || req["method"] == "rop.logs"
					|| req["method"] == "debug.status" || req["method"] == "editor.get" || req["method"] == "order.read" || req["method"] == "pattern.preview" || req["method"] == "pattern.commit"
					|| req["method"] == "edit.preview" || req["method"] == "edit.commit" || req["method"] == "edit.export"))
					row["method"] = req["method"];
				if((row["method"] == "pattern.preview" || row["method"] == "pattern.commit") && req.contains("params") && req["params"].is_object())
				{
					const auto &p = req["params"];
					for(auto key : {"pattern", "documentId", "revision", "sequence"})
						if(p.contains(key) && p[key].is_number_unsigned())
							row["params"][key] = p[key];
					if(row["method"] == "pattern.commit" && reply && reply->contains("result"))
					{
						for(auto key : {"pattern", "sequence", "count", "verified"})
							row["params"][key] = (*reply)["result"].at(key);
						row["newRevision"] = (*reply)["result"].at("revision");
					}
					if(row["method"] == "pattern.preview" && p.contains("changes") && p["changes"].is_array())
						row["params"]["count"] = p["changes"].size();
				}
				if((row["method"] == "order.read" || row["method"] == "project.inspect" || row["method"] == "project.snapshot" || row["method"] == "project.page") && req.contains("params") && req["params"].is_object())
				{
					const auto &p = req["params"];
					for(auto key : {"start", "count", "documentId", "revision", "sequence"})
						if(p.contains(key) && p[key].is_number_integer())
							row["params"][key] = p[key];
				}
				if((row["method"] == "pattern.read" || row["method"] == "pattern.region") && req.contains("params") && req["params"].is_object())
				{
					const auto &p = req["params"];
					for(auto key : {"pattern", "row", "channel", "count", "width", "documentId", "revision"})
						if(p.contains(key) && p[key].is_number_integer())
							row["params"][key] = p[key];
				}
			}
			if(reply && reply->contains("error"))
				row["error"] = (*reply)["error"];
			else if(reply && reply->contains("result"))
				row["ok"] = true;
		}
		if(recent.size() >= 128)
			recent.pop_front();
		recent.push_back(row);
		logError = AppendTrace(row.dump() + "\r\n");
	} catch(...)
	{
		logError = ERROR_WRITE_FAULT;
	}
}

// 管道仅允许当前进程所属用户连接，并在内核层拒绝远程客户端。
HANDLE CreateLocalPipe()
{
	alignas(TOKEN_USER) BYTE user[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE];
	DWORD used = 0;
	if(!GetTokenInformation(GetCurrentProcessToken(), TokenUser, user, sizeof(user), &used))
		return INVALID_HANDLE_VALUE;
	alignas(ACL) BYTE storage[sizeof(ACL) + sizeof(ACCESS_ALLOWED_ACE) + SECURITY_MAX_SID_SIZE];
	auto *acl = reinterpret_cast<ACL *>(storage);
	SECURITY_DESCRIPTOR descriptor;
	if(!InitializeAcl(acl, sizeof(storage), ACL_REVISION)
		|| !AddAccessAllowedAce(acl, ACL_REVISION, GENERIC_READ | GENERIC_WRITE, reinterpret_cast<TOKEN_USER *>(user)->User.Sid)
		|| !InitializeSecurityDescriptor(&descriptor, SECURITY_DESCRIPTOR_REVISION)
		|| !SetSecurityDescriptorDacl(&descriptor, TRUE, acl, FALSE))
		return INVALID_HANDLE_VALUE;
	SECURITY_ATTRIBUTES security = {sizeof(SECURITY_ATTRIBUTES), &descriptor, FALSE};
	wchar_t name[96];
	swprintf_s(name, L"\\\\.\\pipe\\OpenMPT.ROP.%lu", GetCurrentProcessId());
	return CreateNamedPipeW(name, PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE,
		PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_NOWAIT | PIPE_REJECT_REMOTE_CLIENTS,
		1, rop::pipe::replyLimit, requestLimit, 0, &security);
}

Json Error(const Json &id, int code, const char *message)
{
	return {{"jsonrpc", "2.0"}, {"id", id}, {"error", {{"code", code}, {"message", message}}}};
}

Json Error(const Json &id, int code, const char *message, Json data)
{
	return {{"jsonrpc", "2.0"}, {"id", id}, {"error", {{"code", code}, {"message", message}, {"data", std::move(data)}}}};
}

bool Index(const Json &params, const char *key, uint32_t &value)
{
	auto it = params.find(key);
	if(it == params.end() || !it->is_number_unsigned() || it->get<uint64_t>() > UINT32_MAX)
		return false;
	value = it->get<uint32_t>();
	return true;
}

// 使用固定视图和独立分页上限，拒绝多余参数，避免错误查询被静默降级。
Json Inspect(const Json &id, const Json &params)
{
	struct View { const char *name; RopView view; bool indexed; uint32_t initial, limit; };
	static constexpr View views[] = {
		{"overview",ROP_VIEW_OVERVIEW,false,1,0},
		{"limits",ROP_VIEW_LIMITS,false,1,0},
		{"message",ROP_VIEW_MESSAGE,false,512,1024},
		{"sequences",ROP_VIEW_SEQUENCES,false,8,16},
		{"channels",ROP_VIEW_CHANNELS,false,8,16},
		{"patterns",ROP_VIEW_PATTERNS,false,8,16},
		{"stats",ROP_VIEW_STATS,true,128,256},
		{"cell",ROP_VIEW_CELL,true,1,0},
		{"instruments",ROP_VIEW_INSTRUMENTS,false,8,16},
		{"instrument",ROP_VIEW_INSTRUMENT,true,1,0},
		{"map",ROP_VIEW_MAP,true,12,128},
		{"volumeEnv",ROP_VIEW_VOLUMEENV,true,16,128},
		{"panEnv",ROP_VIEW_PANENV,true,16,128},
		{"pitchEnv",ROP_VIEW_PITCHENV,true,16,128},
		{"samples",ROP_VIEW_SAMPLES,false,8,16},
		{"sample",ROP_VIEW_SAMPLE,true,1,0},
		{"wave",ROP_VIEW_WAVE,true,16,128},
		{"pcm",ROP_VIEW_PCM,true,16,256},
		{"pcmBlock",ROP_VIEW_PCM_BLOCK,true,1,8},
		{"midiMacros",ROP_VIEW_MIDI_MACROS,false,32,64},
		{"tunings",ROP_VIEW_TUNINGS,false,16,64},
		{"plugins",ROP_VIEW_PLUGINS,false,8,12},
		{"pluginParameters",ROP_VIEW_PLUGIN_PARAMETERS,true,16,64},
		{"playback",ROP_VIEW_PLAYBACK,false,1,0},
		{"voices",ROP_VIEW_VOICES,false,8,16},
		{"file",ROP_VIEW_FILE,false,1,0},
		{"dependencies",ROP_VIEW_DEPENDENCIES,false,1,0},
		{"channelStats",ROP_VIEW_CHANNEL_STATS,false,8,16},
		{"sequenceTimeline",ROP_VIEW_SEQUENCE_TIMELINE,true,16,32},
		{"audioAnalysis",ROP_VIEW_AUDIO_ANALYSIS,false,1,0},
	};
	const View *spec = &views[0];
	if(params.contains("view"))
	{
		spec = nullptr;
		for(const auto &item : views)
			if(params["view"] == item.name) { spec = &item; break; }
		if(!spec) return Error(id,-32602,"Unknown view");
	}
	RopInspection q{};
	q.size = sizeof(q);
	q.view = spec->view;
	q.count = spec->initial;
	const auto invalid = [&](const char *reason, Json data = Json::object()) {
		data["reason"] = reason;
		return Error(id,-32602,"Invalid project.inspect parameters",std::move(data));
	};
	std::set<std::string> allowed;
	if(params.contains("view")) allowed.insert("view");
	if(spec->indexed)
	{
		allowed.insert("index");
		if(!params.contains("index")) return invalid("missing_field",{{"missing",{"index"}}});
		if(!Index(params,"index",q.index)) return invalid("invalid_field",{{"field","index"}});
	}
	if(spec->view == ROP_VIEW_CELL)
	{
		allowed.insert("row");
		allowed.insert("channel");
		std::vector<std::string> missing;
		if(!params.contains("row")) missing.push_back("row");
		if(!params.contains("channel")) missing.push_back("channel");
		if(!missing.empty()) return invalid("missing_field",{{"missing",missing}});
		if(!Index(params,"row",q.row)) return invalid("invalid_field",{{"field","row"}});
		if(!Index(params,"channel",q.channel)) return invalid("invalid_field",{{"field","channel"}});
	}
	if(spec->limit)
	{
		allowed.insert("start");
		allowed.insert("count");
		if(params.contains("start") && !Index(params,"start",q.start)) return invalid("invalid_field",{{"field","start"}});
		if(params.contains("count") && !Index(params,"count",q.count)) return invalid("invalid_field",{{"field","count"}});
		if(!q.count || q.count > spec->limit)
			return invalid("invalid_range",{{"field","count"},{"minimum",1},{"maximum",spec->limit}});
	}
	const bool hasSnapshot = params.contains("pid") || params.contains("documentId") || params.contains("revision");
	if(q.start || hasSnapshot)
	{
		allowed.insert("pid");
		allowed.insert("documentId");
		allowed.insert("revision");
		std::vector<std::string> missing;
		for(const auto *key : {"pid", "documentId", "revision"})
			if(!params.contains(key)) missing.emplace_back(key);
		if(!missing.empty()) return invalid("missing_snapshot_fields",{{"missing",missing}});
		if(!Index(params,"pid",q.pid) || !q.pid) return invalid("invalid_field",{{"field","pid"}});
		if(!params["documentId"].is_number_unsigned()) return invalid("invalid_field",{{"field","documentId"}});
		if(!params["revision"].is_number_unsigned()) return invalid("invalid_field",{{"field","revision"}});
		q.document = params["documentId"].get<uint64_t>();
		q.revision = params["revision"].get<uint64_t>();
	}
	std::vector<std::string> unknown;
	for(const auto &item : params.items())
		if(allowed.find(item.key()) == allowed.end()) unknown.push_back(item.key());
	if(!unknown.empty()) return invalid("unknown_fields",{{"unknown",unknown}});
	const auto status = inspectHost->inspect(&q);
	if(status == ROP_NO_DOCUMENT) return Error(id,-32001,"No active document");
	if(status == ROP_STALE) return Error(id,-32003,"Process, document or revision changed");
	if(status == ROP_INVALID_RANGE) return invalid("invalid_range");
	if(status != ROP_OK || q.json[sizeof(q.json) - 1]) return Error(id,-32603,"Inspection failed, reduce count");
	auto result = Json::parse(q.json,nullptr,false);
	if(!result.is_object()) return Error(id,-32603,"Invalid inspection result");
	return {{"jsonrpc","2.0"},{"id",id},{"result",std::move(result)}};
}


// 在同一主线程回调中读取一组稳定的工程概览。每个视图都复用同一份文档身份，
// 宿主会在每次读取时检查 pid、documentId 和 revision，避免拼接出跨修订快照。
Json Snapshot(const Json &id, const Json &params)
{
	constexpr uint32_t defaultBudget = 7000;
	constexpr uint32_t maximumBudget = 7000;
	static constexpr const char *defaultViews[] = {"overview", "sequences", "channels", "instruments", "samples", "plugins", "playback"};
	static constexpr const char *optionalViews[] = {"overview", "limits", "message", "sequences", "channels", "patterns", "instruments", "samples", "plugins", "playback", "voices", "file", "dependencies", "channelStats", "audioAnalysis", "midiMacros", "tunings"};
	if(params.size() < 3 || params.size() > 5 || !params.contains("pid") || !params.contains("documentId") || !params.contains("revision"))
		return Error(id, -32602, "project.snapshot requires pid, documentId and revision");
	uint32_t pid = 0;
	if(!Index(params, "pid", pid) || pid == 0 || !params["documentId"].is_number_unsigned() || !params["revision"].is_number_unsigned())
		return Error(id, -32602, "Invalid project.snapshot identity");
	uint32_t budget = defaultBudget;
	if(params.contains("maxBytes") && (!Index(params, "maxBytes", budget) || budget < 1024 || budget > maximumBudget))
		return Error(id, -32602, "project.snapshot maxBytes must be between 1024 and 7000");
	Json snapshot = Json::object();
	snapshot["pid"] = pid;
	snapshot["documentId"] = params["documentId"];
	snapshot["revision"] = params["revision"];
	snapshot["sections"] = Json::object();
	std::vector<std::string> selected;
	if(params.contains("sections"))
	{
		if(!params["sections"].is_array() || params["sections"].empty() || params["sections"].size() > 8)
			return Error(id, -32602, "Invalid project.snapshot sections");
		for(const auto &value : params["sections"])
		{
			if(!value.is_string())
				return Error(id, -32602, "Invalid project.snapshot section name");
			const std::string name = value.get<std::string>();
			if(std::none_of(std::begin(optionalViews), std::end(optionalViews), [&name](const char *item) { return name == item; })
				|| std::find(selected.begin(), selected.end(), name) != selected.end())
				return Error(id, -32602, "Unsupported or duplicate project.snapshot section");
			selected.push_back(name);
		}
	} else
	{
		selected.assign(std::begin(defaultViews), std::end(defaultViews));
	}
	snapshot["requestedSections"] = selected;
	for(const std::string &view : selected)
	{
		Json request = {{"view", view}, {"pid", pid}, {"documentId", params["documentId"]}, {"revision", params["revision"]}};
		const Json reply = Inspect(id, request);
		if(!reply.contains("result"))
			return reply;
		snapshot["sections"][view] = reply["result"];
		if(snapshot.dump().size() > budget)
			return Error(id, -32004, "Snapshot exceeds maxBytes; select fewer sections or use project.page");
	}
	snapshot["maxBytes"] = budget;
	if(snapshot.dump().size() > budget)
		return Error(id, -32004, "Snapshot exceeds maxBytes; select fewer sections or use project.page");
	return {{"jsonrpc", "2.0"}, {"id", id}, {"result", std::move(snapshot)}};
}


// 详细数据分页入口。它强制携带文档身份，复用 project.inspect 的视图、索引和范围检查。
Json Page(const Json &id, const Json &params)
{
	if(!params.is_object() || !params.contains("view") || !params["view"].is_string()
		|| !params.contains("pid") || !params.contains("documentId") || !params.contains("revision"))
		return Error(id, -32602, "project.page requires view, pid, documentId and revision");
	return Inspect(id, params);
}

Json DescribeCell(const RopCellV1 &c)
{
	return {{"note",c.note},{"instr",c.instr},{"volcmd",c.volcmd},{"vol",c.vol},{"command",c.command},{"param",c.param}};
}

// 在同一次界面线程回调中读取所有通道，避免分次请求之间切换工程。
Json ReadRegion(const Json &id, const Json &params)
{
	uint32_t pattern, row, channel, count, width;
	if(params.size() != 7 || !Index(params,"pattern",pattern) || !Index(params,"row",row)
		|| !Index(params,"channel",channel) || !Index(params,"count",count) || !count || count > 16
		|| !Index(params,"width",width) || !width || width > 4 || channel > UINT32_MAX - (width - 1)
		|| !params.contains("documentId") || !params["documentId"].is_number_unsigned()
		|| !params.contains("revision") || !params["revision"].is_number_unsigned())
		return Error(id, -32602, "Invalid region");
	RopEditor e{};
	e.size = sizeof(e);
	if(extended->editor(&e) != ROP_OK || !e.active.id)
		return Error(id, -32001, "No active document");
	if(params["documentId"].get<uint64_t>() != e.active.id || params["revision"].get<uint64_t>() != e.active.revision)
		return Error(id, -32003, "Document or revision changed");
	Json result = params;
	result["columns"] = Json::array();
	for(uint32_t j = 0; j < width; ++j)
	{
		std::array<RopCellV1,16> cells{};
		uint32_t rows = 0;
		if(host->read_pattern(pattern, row, channel + j, count, cells.data(), &rows) != ROP_OK)
			return Error(id, -32602, "Invalid pattern range");
		Json column = Json::array();
		for(uint32_t i = 0; i < count; ++i)
			column.push_back(DescribeCell(cells[i]));
		result["patternRows"] = rows;
		result["columns"].push_back(std::move(column));
	}
	return {{"jsonrpc","2.0"},{"id",id},{"result",std::move(result)}};
}

// 续页时同时核对序列、文档和修订号，防止混入另一序列的内容。
Json ReadOrders(const Json &id, const Json &params)
{
	uint32_t start = 0, count = ROP_ORDER_LIMIT, sequenceIndex = 0;
	const bool guarded = params.contains("documentId") || params.contains("revision") || params.contains("sequence");
	if((params.contains("start") && !Index(params,"start",start))
		|| (params.contains("count") && !Index(params,"count",count))
		|| !count || count > ROP_ORDER_LIMIT || (start && !guarded)
		|| (guarded && (!Index(params,"sequence",sequenceIndex)
			|| !params.contains("documentId") || !params["documentId"].is_number_unsigned()
			|| !params.contains("revision") || !params["revision"].is_number_unsigned()))
		|| params.size() != params.count("start") + params.count("count") + (guarded ? 3u : 0u))
		return Error(id,-32602,"Invalid order parameters");
	RopOrderPage page{};
	page.size = sizeof(page);
	const auto status = orderHost->orders(start, count, &page);
	if(status == ROP_NO_DOCUMENT)
		return Error(id,-32001,"No active document");
	if(status != ROP_OK || page.returned > count)
		return Error(id,-32602,"Invalid order range");
	if(guarded && (page.active.id != params["documentId"].get<uint64_t>()
		|| page.active.revision != params["revision"].get<uint64_t>() || page.sequence != sequenceIndex))
		return Error(id,-32003,"Document, revision or sequence changed");
	Json entries = Json::array();
	for(uint32_t i = 0; i < page.returned; ++i)
	{
		const auto &entry = page.entries[i];
		const char *kind = entry.kind == ROP_PATTERN ? "pattern" : entry.kind == ROP_SKIP ? "skip"
			: entry.kind == ROP_STOP ? "stop" : "missing";
		Json item = {{"order", start+i}, {"kind",kind}, {"pattern",nullptr}};
		if(entry.kind == ROP_PATTERN || entry.kind == ROP_MISSING)
		{
			item["pattern"] = entry.pattern;
			item["references"] = entry.references;
		}
		if(entry.kind == ROP_PATTERN)
			item["rows"] = entry.rows;
		entries.push_back(std::move(item));
	}
	Json result = {{"documentId",page.active.id},{"revision",page.active.revision},{"sequence",page.sequence},
		{"sequences",page.sequences},{"total",page.total},{"start",start},{"next",nullptr},{"entries",std::move(entries)}};
	if(start + page.returned < page.total)
		result["next"] = start + page.returned;
	return {{"jsonrpc","2.0"},{"id",id},{"result",std::move(result)}};
}

Json PreviewNotes(const Json &id, const Json &params)
{
	RopNotePreview plan{};
	plan.size = sizeof(plan);
	if(params.size() != 6 || !Index(params,"pid",plan.pid) || !plan.pid || !Index(params,"pattern",plan.pattern)
		|| !Index(params,"sequence",plan.sequence) || !params.contains("documentId") || !params["documentId"].is_number_unsigned()
		|| !params["documentId"].get<uint64_t>() || !params.contains("revision") || !params["revision"].is_number_unsigned()
		|| !params.contains("changes") || !params["changes"].is_array() || params["changes"].empty()
		|| params["changes"].size() > ROP_PREVIEW_LIMIT)
		return Error(id,-32602,"Invalid preview parameters");
	plan.document_id = params["documentId"].get<uint64_t>();
	plan.revision = params["revision"].get<uint64_t>();
	for(const auto &item : params["changes"])
	{
		auto &c = plan.changes[plan.count++];
		if(!item.is_object() || item.size() != 4 || !Index(item,"row",c.row) || !Index(item,"channel",c.channel)
			|| !Index(item,"from",c.from) || !Index(item,"to",c.to))
			return Error(id,-32602,"Invalid note change");
	}
	const auto status = previewHost->preview(&plan);
	if(status == ROP_NO_DOCUMENT)
		return Error(id,-32001,"No active document");
	if(status == ROP_STALE)
		return Error(id,-32003,"Process, document, revision, sequence or original note changed");
	if(status != ROP_OK || plan.count != params["changes"].size())
		return Error(id,-32602,"Invalid pattern range, duplicate cell, unsupported note or no change");

	Json diff = Json::array(), locations = Json::array();
	for(uint32_t i = 0; i < plan.count; ++i)
	{
		const auto &c = plan.changes[i];
		auto after = plan.before[i];
		after.note = static_cast<uint8_t>(c.to);
		diff.push_back({{"row",c.row},{"channel",c.channel},{"before",DescribeCell(plan.before[i])},{"after",DescribeCell(after)}});
	}
	for(uint32_t i = 0; i < plan.references && i < ROP_LOCATION_LIMIT; ++i)
		locations.push_back({{"sequence",plan.locations[i].sequence},{"order",plan.locations[i].order}});
	Json result = {{"readOnly",true},{"pid",plan.pid},{"documentId",plan.document_id},{"revision",plan.revision},
		{"sequence",plan.sequence},{"pattern",plan.pattern},{"references",plan.references},{"shared",plan.references > 1},
		{"truncated",plan.references > ROP_LOCATION_LIMIT},{"locations",std::move(locations)},{"diff",std::move(diff)}};
	if(writeHost && writeHost->write_access() == ROP_OK && !id.is_null())
	{
		GUID guid{};
		if(FAILED(CoCreateGuid(&guid)))
			return Error(id,-32603,"Unable to issue preview ID");
		const auto *bytes = reinterpret_cast<const unsigned char *>(&guid);
		for(size_t i = 0; i < sizeof(guid); ++i)
		{
			constexpr char hex[] = "0123456789abcdef";
			pending.id += hex[bytes[i] >> 4];
			pending.id += hex[bytes[i] & 15];
		}
		pending.plan = plan;
		pending.expires = GetTickCount64() + previewLifetime;
		result["previewId"] = pending.id;
		result["expiresInMs"] = previewLifetime;
	}
	return {{"jsonrpc","2.0"},{"id",id},{"result",std::move(result)}};
}

// 只接受预览凭据和目标身份，不允许提交方另外指定格子或替换提案。
Json CommitNotes(const Json &id, const Json &params)
{
	if(id.is_null())
		return Error(id,-32600,"Commit requires a request ID");
	if(writeHost->write_access() != ROP_OK)
		return Error(id,-32004,"No write access for this document");
	uint32_t pid = 0;
	if(params.size() != 5 || !Index(params,"pid",pid) || !pid
		|| !params.contains("documentId") || !params["documentId"].is_number_unsigned()
		|| !params.contains("revision") || !params["revision"].is_number_unsigned()
		|| !params.contains("allowShared") || !params["allowShared"].is_boolean()
		|| !params.contains("previewId") || !params["previewId"].is_string())
		return Error(id,-32602,"Invalid commit parameters");
	if(pending.id.empty() || params["previewId"] != pending.id || GetTickCount64() >= pending.expires)
		return Error(id,-32003,"Unknown, expired or consumed preview");

	RopNoteCommit batch{};
	batch.size = sizeof(batch);
	batch.plan = pending.plan;
	pending = {};
	const auto &plan = batch.plan;
	if(pid != plan.pid || params["documentId"].get<uint64_t>() != plan.document_id
		|| params["revision"].get<uint64_t>() != plan.revision)
		return Error(id,-32003,"Preview identity mismatch");
	if(plan.references > 1 && !params["allowShared"].get<bool>())
		return Error(id,-32004,"Shared pattern requires explicit acknowledgement");

	const auto status = writeHost->commit(&batch);
	if(status == ROP_DENIED)
		return Error(id,-32004,"Open the authorized pattern grid and close modal dialogs");
	if(status == ROP_STALE || status == ROP_NO_DOCUMENT)
		return Error(id,-32003,"Document, revision, sequence, references or cells changed");
	if(status == ROP_UNDO_FAILED)
		return Error(id,-32005,"Unable to prepare undo, no changes applied");
	if(status == ROP_WRITE_EXCEPTION)
		return Error(id,-32006,"Commit status uncertain, read the grid before retrying");
	if(status != ROP_OK)
		return Error(id,-32602,"Invalid batch");

	Json cells = Json::array();
	bool verified = true;
	for(uint32_t i = 0; i < plan.count; ++i)
	{
		const auto &c = plan.changes[i];
		auto expected = plan.before[i];
		expected.note = static_cast<uint8_t>(c.to);
		const auto after = DescribeCell(batch.after[i]);
		const bool match = after == DescribeCell(expected);
		verified &= match;
		cells.push_back({{"row",c.row},{"channel",c.channel},{"after",after},{"verified",match}});
	}
	Json result = {{"pid",plan.pid},{"documentId",plan.document_id},{"previousRevision",plan.revision},
		{"revision",batch.revision},{"sequence",plan.sequence},{"pattern",plan.pattern},{"count",plan.count},
		{"verified",verified},{"cells",std::move(cells)}};
	return {{"jsonrpc","2.0"},{"id",id},{"result",std::move(result)}};
}

std::string NewEditPreviewId()
{
	GUID guid{};
	if(FAILED(CoCreateGuid(&guid)))
		throw std::runtime_error("Unable to issue edit preview ID");
	const auto *bytes = reinterpret_cast<const unsigned char *>(&guid);
	std::string id;
	constexpr char hex[] = "0123456789abcdef";
	for(size_t i = 0; i < sizeof(guid); ++i)
	{
		id += hex[bytes[i] >> 4];
		id += hex[bytes[i] & 15];
	}
	return id;
}

std::string NormalizeEditLineEndings(std::string text)
{
	std::string normalized;
	normalized.reserve(text.size() + 8);
	for(size_t i = 0; i < text.size(); ++i)
	{
		if(text[i] == '\r')
		{
			normalized.push_back('\r');
			if(i + 1 < text.size() && text[i + 1] == '\n') ++i, normalized.push_back('\n');
		} else if(text[i] == '\n')
		{
			normalized += "\r\n";
		} else
		{
			normalized.push_back(text[i]);
		}
	}
	return normalized;
}

Json PreviewMessageEdit(const Json &id, const Json &params)
{
	uint32_t pid = 0;
	if(params.size() != 5 || !Index(params, "pid", pid) || !pid
		|| !params.contains("documentId") || !params["documentId"].is_number_unsigned()
		|| !params.contains("revision") || !params["revision"].is_number_unsigned()
		|| params.value("target", "") != "message" || !params.contains("after") || !params["after"].is_string())
		return Error(id, -32602, "Invalid message edit preview parameters");
	RopMessageEdit current{};
	current.size = sizeof(current);
	if(editHost->read_message(&current) == ROP_NO_DOCUMENT)
		return Error(id, -32001, "No active document");
	if(current.pid != pid || current.document_id != params["documentId"].get<uint64_t>()
		|| current.revision != params["revision"].get<uint64_t>())
		return Error(id, -32003, "Process, document or revision changed");
	const auto after = params["after"].get<std::string>();
	if(after.find('\0') != std::string::npos || after.size() >= ROP_EDIT_TEXT_BYTES)
		return Error(id, -32602, "Message is not valid UTF-8 text or is too long");
	editPending = {NewEditPreviewId(), "message", std::string(current.text, current.bytes), after,
		current.pid, current.document_id, current.revision, GetTickCount64() + previewLifetime};
	return {{"jsonrpc","2.0"},{"id",id},{"result",{{"readOnly",true},{"target","message"},{"pid",current.pid},
		{"documentId",current.document_id},{"revision",current.revision},{"previewId",editPending.id},
		{"expiresInMs",previewLifetime},{"before",editPending.before},{"after",editPending.after},
		{"bytes",editPending.after.size()}}}};
}

Json PreviewEdit(const Json &id, const Json &params);

Json PreviewEditPlan(const Json &id, const Json &params)
{
	uint32_t pid = 0;
	if(params.size() != 5 || !Index(params, "pid", pid) || !pid
		|| !params.contains("documentId") || !params["documentId"].is_number_unsigned() || !params["documentId"].get<uint64_t>()
		|| !params.contains("revision") || !params["revision"].is_number_unsigned()
		|| params.value("target", "") != "plan" || !params.contains("operations") || !params["operations"].is_array()
		|| params["operations"].size() < 2 || params["operations"].size() > 4)
		return Error(id, -32602, "Invalid edit plan parameters");

	const auto document = params["documentId"].get<uint64_t>();
	const auto revision = params["revision"].get<uint64_t>();
	Json items = Json::array();
	std::set<std::string> touched;
	RopAtomicEdit combined{};
	combined.size = sizeof(combined);
	combined.pid = pid;
	combined.document_id = document;
	combined.revision = revision;
	const bool canCommit = !id.is_null() && editHost->commit_plan && writeHost && writeHost->write_access() == ROP_OK;
	for(const auto &operation : params["operations"])
	{
		if(!operation.is_object() || !operation.contains("target") || !operation["target"].is_string())
			return Error(id, -32602, "Each edit plan operation requires a target");
		const auto target = operation["target"].get<std::string>();
		if((target == "message" && operation.size() != 2)
			|| (target == "pattern.notes" && operation.size() != 4)
			|| (target != "message" && target != "pattern.notes"))
			return Error(id, -32602, "Unsupported or malformed edit plan operation");

		Json leaf = {{"pid", pid}, {"documentId", document}, {"revision", revision}};
		for(auto it = operation.begin(); it != operation.end(); ++it)
			leaf[it.key()] = it.value();
		const auto reply = PreviewEdit(id, leaf);
		if(reply.contains("error"))
		{
			pending = {};
			editPending = {};
			return reply;
		}
		Json result = reply["result"];
		if(canCommit && target == "pattern.notes" && !pending.id.empty())
		{
			if(combined.has_notes && (pending.plan.sequence != combined.notes.sequence || pending.plan.pattern != combined.notes.pattern))
			{
				pending = {};
				editPending = {};
				atomicPending = {};
				return Error(id, -32602, "Atomic edit plan currently supports one visible pattern");
			}
			if(combined.has_notes && combined.notes.count + pending.plan.count > ROP_PREVIEW_LIMIT)
			{
				pending = {};
				editPending = {};
				atomicPending = {};
				return Error(id, -32602, "Combined edit plan exceeds the note limit");
			}
			if(!combined.has_notes)
			{
				combined.notes = pending.plan;
				combined.has_notes = 1;
			} else
			{
				for(uint32_t i = 0; i < pending.plan.count; ++i)
				{
					const auto at = combined.notes.count++;
					combined.notes.changes[at] = pending.plan.changes[i];
					combined.notes.before[at] = pending.plan.before[i];
				}
			}
		}
		if(canCommit && target == "message" && !editPending.id.empty())
		{
			combined.has_message = 1;
			combined.message_bytes = static_cast<uint32_t>(editPending.after.size());
			std::memcpy(combined.message, editPending.after.data(), editPending.after.size());
			combined.message[combined.message_bytes] = '\0';
		}
		result.erase("previewId");
		result.erase("expiresInMs");
		items.push_back(std::move(result));

		if(target == "message")
		{
			if(!touched.insert("message").second)
			{
				pending = {};
				editPending = {};
				return Error(id, -32602, "Edit plan contains duplicate message targets");
			}
		}
		else
		{
			const auto sequence = leaf["sequence"].get<uint32_t>();
			const auto pattern = leaf["pattern"].get<uint32_t>();
			for(const auto &change : leaf["changes"])
			{
				uint32_t row = 0, channel = 0;
				if(!Index(change, "row", row) || !Index(change, "channel", channel))
				{
					pending = {};
					editPending = {};
					return Error(id, -32602, "Invalid edit plan note location");
				}
				const auto key = std::to_string(sequence) + ":" + std::to_string(pattern) + ":"
					+ std::to_string(row) + ":" + std::to_string(channel);
				if(!touched.insert(key).second)
				{
					pending = {};
					editPending = {};
					return Error(id, -32602, "Edit plan contains overlapping note changes");
				}
			}
		}
		pending = {};
		editPending = {};
	}
	Json result = {{"readOnly", true}, {"target", "plan"},
		{"pid", pid}, {"documentId", document}, {"revision", revision}, {"operationCount", items.size()},
		{"committable", canCommit}, {"items", std::move(items)}};
	if(!canCommit)
		result["commitReason"] = "This session has no authorized host atomic-edit capability";
	else
	{
		if(!combined.has_notes)
			return Error(id, -32602, "Atomic edit plan requires note changes");
		atomicPending.id = NewEditPreviewId();
		atomicPending.plan = combined;
		atomicPending.expires = GetTickCount64() + previewLifetime;
		result["previewId"] = atomicPending.id;
		result["expiresInMs"] = previewLifetime;
	}
	return {{"jsonrpc", "2.0"}, {"id", id}, {"result", std::move(result)}};
}

Json CommitMessageEdit(const Json &id, const Json &params)
{
	uint32_t pid = 0;
	if(id.is_null())
		return Error(id, -32600, "Commit requires a request ID");
	if(params.size() != 5 || !Index(params, "pid", pid) || !pid
		|| !params.contains("documentId") || !params["documentId"].is_number_unsigned()
		|| !params.contains("revision") || !params["revision"].is_number_unsigned()
		|| params.value("target", "") != "message" || !params.contains("previewId") || !params["previewId"].is_string())
		return Error(id, -32602, "Invalid message edit commit parameters");
	if(editPending.id.empty() || params["previewId"] != editPending.id || GetTickCount64() >= editPending.expires)
		return Error(id, -32003, "Unknown, expired or consumed edit preview");
	if(pid != editPending.pid || params["documentId"].get<uint64_t>() != editPending.document
		|| params["revision"].get<uint64_t>() != editPending.revision)
		return Error(id, -32003, "Edit preview identity mismatch");
	const auto pending = editPending;
	editPending = {};
	RopMessageEdit edit{};
	edit.size = sizeof(edit);
	edit.pid = pending.pid;
	edit.document_id = pending.document;
	edit.revision = pending.revision;
	edit.bytes = static_cast<uint32_t>(pending.after.size());
	std::memcpy(edit.text, pending.after.data(), edit.bytes);
	const auto status = editHost->write_message(&edit);
	if(status == ROP_DENIED)
		return Error(id, -32004, "No write access for this document");
	if(status == ROP_STALE || status == ROP_NO_DOCUMENT)
		return Error(id, -32003, "Document or revision changed");
	if(status != ROP_OK)
		return Error(id, -32602, "Unable to commit message edit");
	RopMessageEdit verify{};
	verify.size = sizeof(verify);
	const auto verifyStatus = editHost->read_message(&verify);
	const bool verified = verifyStatus == ROP_OK && verify.document_id == pending.document && verify.revision == edit.revision
		&& std::string(verify.text, verify.bytes) == NormalizeEditLineEndings(pending.after);
	return {{"jsonrpc","2.0"},{"id",id},{"result",{{"target","message"},{"pid",pending.pid},
		{"documentId",pending.document},{"previousRevision",pending.revision},{"revision",edit.revision},
		{"before",pending.before},{"after",pending.after},{"bytes",pending.after.size()},{"verified",verified}}}};
}

Json PreviewEdit(const Json &id, const Json &params)
{
	if(!params.contains("target") || !params["target"].is_string())
		return Error(id, -32602, "Edit preview requires target");
	if(params["target"] == "plan")
		return PreviewEditPlan(id, params);
	if(params["target"] == "message")
		return PreviewMessageEdit(id, params);
	if(params["target"] == "pattern.notes")
	{
		Json noteParams = params;
		noteParams.erase("target");
		auto reply = PreviewNotes(id, noteParams);
		if(reply.contains("result")) reply["result"]["target"] = "pattern.notes";
		return reply;
	}
	return Error(id, -32602, "Unknown edit target");
}

Json CommitEdit(const Json &id, const Json &params)
{
	if(!params.contains("target") || !params["target"].is_string())
		return Error(id, -32602, "Edit commit requires target");
	if(params["target"] == "plan")
	{
		uint32_t pid = 0;
		if(id.is_null())
			return Error(id, -32600, "Commit requires a request ID");
		if(params.size() != 6 || !Index(params, "pid", pid) || !pid
			|| !params.contains("documentId") || !params["documentId"].is_number_unsigned()
			|| !params.contains("revision") || !params["revision"].is_number_unsigned()
			|| !params.contains("previewId") || !params["previewId"].is_string()
			|| !params.contains("allowShared") || !params["allowShared"].is_boolean())
			return Error(id, -32602, "Invalid edit plan commit parameters");
		if(atomicPending.id.empty() || params["previewId"] != atomicPending.id || GetTickCount64() >= atomicPending.expires)
			return Error(id, -32003, "Unknown, expired or consumed edit plan");
		if(pid != atomicPending.plan.pid || params["documentId"].get<uint64_t>() != atomicPending.plan.document_id
			|| params["revision"].get<uint64_t>() != atomicPending.plan.revision)
			return Error(id, -32003, "Edit plan identity mismatch");
		if(!editHost || !editHost->commit_plan)
			return Error(id, -32004, "Host atomic-edit capability is unavailable");
		auto plan = atomicPending.plan;
		atomicPending = {};
		plan.allow_shared = params["allowShared"].get<bool>() ? 1u : 0u;
		const auto status = editHost->commit_plan(&plan);
		if(status == ROP_DENIED)
			return Error(id, -32004, "Write access, visible pattern or shared-pattern acknowledgement is required");
		if(status == ROP_STALE || status == ROP_NO_DOCUMENT)
			return Error(id, -32003, "Document, revision, pattern or original cells changed");
		if(status == ROP_UNDO_FAILED)
			return Error(id, -32005, "Unable to prepare one native undo step, no changes applied");
		if(status == ROP_WRITE_EXCEPTION)
			return Error(id, -32006, "Atomic edit status uncertain, read the document before retrying");
		if(status != ROP_OK)
			return Error(id, -32602, "Invalid atomic edit plan");
		Json cells = Json::array();
		for(uint32_t i = 0; i < plan.notes.count; ++i)
		{
			const auto &change = plan.notes.changes[i];
			cells.push_back({{"row", change.row}, {"channel", change.channel}, {"after", DescribeCell(plan.after[i])}});
		}
		Json result = {{"target", "plan"}, {"pid", plan.pid}, {"documentId", plan.document_id},
			{"previousRevision", plan.revision}, {"revision", plan.result_revision}, {"verified", plan.verified != 0},
			{"count", plan.notes.count}, {"cells", std::move(cells)}};
		if(plan.has_message)
		{
			result["message"] = std::string(plan.message, plan.message_bytes);
			result["messageVerified"] = plan.message_verified != 0;
		}
		return {{"jsonrpc", "2.0"}, {"id", id}, {"result", std::move(result)}};
	}
	if(params["target"] == "message")
		return CommitMessageEdit(id, params);
	if(params["target"] == "pattern.notes")
	{
		Json noteParams = params;
		noteParams.erase("target");
		auto reply = CommitNotes(id, noteParams);
		if(reply.contains("result")) reply["result"]["target"] = "pattern.notes";
		return reply;
	}
	return Error(id, -32602, "Unknown edit target");
}

Json Dispatch(const Json &id, const std::string &method, const Json &params)
{
	Json result;
	int32_t status = ROP_OK;
	if(method != "rop.hello" && method != "song.get" && method != "pattern.read" && method != "rop.logs"
		&& !(inspectHost && (method == "project.inspect" || method == "project.snapshot" || method == "project.page"))
		&& !(orderHost && method == "order.read") && !(previewHost && method == "pattern.preview") && !(writeHost && method == "pattern.commit")
		&& !(editHost && (method == "edit.preview" || method == "edit.commit" || method == "edit.export"))
		&& !(extended && (method == "debug.status" || method == "editor.get" || method == "pattern.region")))
		return Error(id, -32601, "Method not found");
	if(method == "pattern.preview")
		pending = {};
	if(!params.is_object() || (method != "project.inspect" && method != "project.snapshot" && method != "project.page" && method != "pattern.read" && method != "pattern.commit" && method != "pattern.region" && method != "order.read" && method != "pattern.preview" && method != "rop.logs" && method != "edit.preview" && method != "edit.commit" && method != "edit.export" && !params.empty()))
		return Error(id, -32602, "Invalid params");

	if(method == "rop.hello")
	{
		result = {{"version", "0.1"}, {"readOnly", true}, {"pid", GetCurrentProcessId()},
			{"methods", {"rop.hello", "song.get", "pattern.read", "rop.logs"}}, {"maxRows", rowLimit},
			{"maxRequestBytes", requestLimit}};
		if(extended)
		{
			result["methods"].push_back("debug.status");
			result["methods"].push_back("editor.get");
			result["methods"].push_back("pattern.region");
			result["maxRegionRows"] = 16;
			result["maxRegionChannels"] = 4;
		}
		if(inspectHost) result["methods"].push_back("project.inspect");
		if(inspectHost) result["methods"].push_back("project.snapshot");
		if(inspectHost) result["methods"].push_back("project.page");
		if(orderHost)
		{
			result["methods"].push_back("order.read");
			result["maxOrders"] = ROP_ORDER_LIMIT;
		}
		if(previewHost)
		{
			result["methods"].push_back("pattern.preview");
			result["maxPreviewCells"] = ROP_PREVIEW_LIMIT;
			result["maxPreviewLocations"] = ROP_LOCATION_LIMIT;
		}
		if(writeHost && writeHost->write_access() == ROP_OK)
		{
			result["readOnly"] = false;
			result["methods"].push_back("pattern.commit");
			result["previewLifetimeMs"] = previewLifetime;
		}
		if(editHost)
		{
			result["methods"].push_back("edit.preview");
			if(writeHost && writeHost->write_access() == ROP_OK)
				result["methods"].push_back("edit.commit");
			if(writeHost && writeHost->write_access() == ROP_OK && editHost->export_module)
				result["methods"].push_back("edit.export");
			result["editTargets"] = {"message", "pattern.notes", "plan"};
			result["maxEditTextBytes"] = ROP_EDIT_TEXT_BYTES - 1;
			result["editPlanMaxOperations"] = 4;
			result["editPlanCommittable"] = editHost->commit_plan && writeHost && writeHost->write_access() == ROP_OK;
		}
	} else if(method == "pattern.commit")
	{
		return CommitNotes(id, params);
	} else if(method == "edit.preview")
	{
		pending = {};
		editPending = {};
		atomicPending = {};
		return PreviewEdit(id, params);
	} else if(method == "edit.commit")
	{
		return CommitEdit(id, params);
	} else if(method == "edit.export")
	{
		uint32_t pid = 0;
		uint64_t document = 0, revision = 0;
		if(params.size() != 4 || !Index(params, "pid", pid) || !params.contains("documentId") || !params["documentId"].is_number_unsigned()
			|| !params.contains("revision") || !params["revision"].is_number_unsigned() || !params.contains("path") || !params["path"].is_string())
			return Error(id, -32602, "Invalid export parameters");
		document = params["documentId"].get<uint64_t>();
		revision = params["revision"].get<uint64_t>();
		const auto path = params["path"].get<std::string>();
		if(path.empty() || path.size() >= ROP_EXPORT_PATH_BYTES || path.find('\0') != std::string::npos)
			return Error(id, -32602, "Invalid export path");
		RopModuleExport request{};
		request.size = sizeof(request);
		request.pid = pid;
		request.document_id = document;
		request.revision = revision;
		request.path_bytes = static_cast<uint32_t>(path.size());
		std::memcpy(request.path, path.data(), path.size());
		request.path[path.size()] = '\0';
		const int32_t exportStatus = editHost->export_module(&request);
		if(exportStatus == ROP_STALE) return Error(id, -32003, "Export context changed");
		if(exportStatus == ROP_DENIED) return Error(id, -32004, "Export is not authorized");
		if(exportStatus == ROP_EXPORT_EXISTS) return Error(id, -32007, "Target already exists");
		if(exportStatus == ROP_EXPORT_FAILED) return Error(id, -32008, "Module export failed", {{"win32", request.win32_error}});
		if(exportStatus == ROP_NO_DOCUMENT) return Error(id, -32001, "No active document");
		if(exportStatus != ROP_OK) return Error(id, -32602, "Invalid export path or format");
		result = {{"path", path}, {"bytes", request.output_bytes}, {"documentId", document}, {"revision", revision}, {"activeDocumentModified", request.document_modified != 0}};
	} else if(method == "pattern.preview")
	{
		atomicPending = {};
		return PreviewNotes(id, params);
	} else if(method == "project.inspect")
	{
		return Inspect(id,params);
	} else if(method == "project.snapshot")
	{
		return Snapshot(id,params);
	} else if(method == "project.page")
	{
		return Page(id,params);
	} else if(method == "order.read")
	{
		return ReadOrders(id, params);
	} else if(method == "pattern.region")
	{
		return ReadRegion(id, params);
	} else if(method == "debug.status")
	{
		RopDebugSample d{};
		d.size = sizeof(d);
		if(extended->sample(&d) != ROP_OK)
			return Error(id, -32002, "AI-Debug unavailable");
		result = {{"uiThread",d.ui_thread},{"uptimeMs",d.uptime_ms},{"handles",d.handles},
			{"cpuUs",d.cpu_us},{"workingSetBytes",d.working_set},{"events",d.events},{"sample",d.samples},
			{"documents",d.documents},{"active",d.active != 0},{"modified",d.modified != 0},
			{"playing",d.playing != 0},{"playingActive",d.playing_active != 0},
			{"modules",{{"total",d.modules},{"enabled",d.enabled},{"loaded",d.loaded},{"failed",d.failed},{"warnings",d.warnings}}},
			{"pendingPrompt",d.pending_prompt ? Json{{"kind","missingPlugins"},{"count",d.pending_prompt_detail}} : Json(nullptr)}};
	} else if(method == "editor.get")
	{
		RopEditor e{};
		e.size = sizeof(e);
		if(extended->editor(&e) != ROP_OK)
			return Error(id, -32001, "Editor unavailable");
		const auto describe = [](const RopDocument &doc) -> Json {
			return {{"documentId",doc.id},{"revision",doc.revision},{"modified",doc.modified != 0}};
		};
		result = {{"total",e.total},{"documents",Json::array()},{"active",nullptr},{"grid",nullptr}};
		for(uint32_t i = 0; i < e.returned && i < ROP_MAX_DOCUMENTS; ++i)
			result["documents"].push_back(describe(e.documents[i]));
		if(e.active.id)
			result["active"] = describe(e.active);
		if(e.visible)
			result["grid"] = {{"pattern",e.pattern},{"order",e.order},{"row",e.row},{"channel",e.channel},{"column",e.column},
				{"selection",{{"start",{e.first_row,e.first_channel,e.first_column}},{"end",{e.last_row,e.last_channel,e.last_column}}}}};
	} else if(method == "rop.logs")
	{
		uint32_t after = 0;
		if(!params.empty() && (params.size() != 1 || !Index(params, "after", after)))
			return Error(id, -32602, "Invalid log cursor");
		Json entries = Json::array();
		const size_t start = params.empty() && recent.size() > 12 ? recent.size() - 12 : 0;
		for(size_t i = start; i < recent.size() && entries.size() < 12; ++i)
			if(recent[i]["seq"].get<uint64_t>() > after)
				entries.push_back(recent[i]);
		result = {{"pid", GetCurrentProcessId()}, {"latest", sequence}, {"fileError", logError},
			{"oldest", recent.empty() ? 0 : recent.front()["seq"].get<uint64_t>()}, {"entries", entries}};
	} else if(method == "song.get")
	{
		RopSongV1 song{};
		status = host->get_song(&song);
		result = {{"channels", song.channels}, {"patternSlots", song.pattern_slots},
			{"orders", song.orders}, {"instruments", song.instruments}, {"samples", song.samples}};
	} else
	{
		uint32_t pattern, row, channel, count = 1, rows = 0;
		if(!Index(params, "pattern", pattern) || !Index(params, "row", row) || !Index(params, "channel", channel)
			|| (params.contains("count") && !Index(params, "count", count))
			|| params.size() != (params.contains("count") ? 4u : 3u) || !count || count > rowLimit)
			return Error(id, -32602, "Invalid pattern range");
		std::array<RopCellV1, rowLimit> cells{};
		status = host->read_pattern(pattern, row, channel, count, cells.data(), &rows);
		if(status == ROP_OK)
		{
			result = {{"pattern", pattern}, {"row", row}, {"channel", channel}, {"patternRows", rows}, {"cells", Json::array()}};
			for(uint32_t i = 0; i < count; ++i)
				result["cells"].push_back(DescribeCell(cells[i]));
		}
	}
	if(status == ROP_NO_DOCUMENT)
		return Error(id, -32001, "No active document");
	if(status != ROP_OK)
		return Error(id, -32602, "Invalid pattern range");
	return {{"jsonrpc", "2.0"}, {"id", id}, {"result", result}};
}

Json Request(const Json &request)
{
	if(request.is_discarded())
		return Error(nullptr, -32700, "Parse error");
	if(!request.is_object() || !request.contains("jsonrpc") || request["jsonrpc"] != "2.0"
		|| !request.contains("method") || !request["method"].is_string())
		return Error(nullptr, -32600, "Invalid Request");
	// 任何通知都不执行，特别是不能用通知提交改动。
	if(!request.contains("id"))
		return {};
	const auto &id = request["id"];
	if(!id.is_null() && !id.is_string() && !id.is_number_integer())
		return Error(nullptr, -32600, "Invalid Request");
	return Dispatch(id, request["method"].get_ref<const std::string &>(),
		request.contains("params") ? request["params"] : Json::object());
}

void Disconnect()
{
	DisconnectNamedPipe(pipeHandle);
	connected = false;
	draining = false;
	pendingReply.clear();
}

// 消息模式的非阻塞写在空间不足时写入零字节。下次定时器重试整条消息，
// 禁止把剩余字节另写为一条新消息。
void WriteReply()
{
	DWORD written = 0;
	const BOOL ok = WriteFile(pipeHandle, pendingReply.data(), static_cast<DWORD>(pendingReply.size()), &written, nullptr);
	const DWORD error = ok ? ERROR_SUCCESS : GetLastError();
	if(ok && written == pendingReply.size())
	{
		pendingReply.clear();
		return;
	}
	if(!written && (ok || error == ERROR_PIPE_BUSY || error == ERROR_NOT_ENOUGH_QUOTA || error == ERROR_NO_SYSTEM_RESOURCES))
	{
		if(GetTickCount64() - lastActivity < 3000)
			return;
		Trace("write_timeout", nullptr, nullptr, 0, ERROR_TIMEOUT);
	} else
		Trace("write_failed", nullptr, nullptr, 0, error ? error : ERROR_WRITE_FAULT);
	Disconnect();
}

// 仅在界面线程处理，每次定时消息最多执行一个请求，管道读写均不等待。
void Poll()
{
	if(!connected)
	{
		if(!ConnectNamedPipe(pipeHandle, nullptr))
		{
			const DWORD error = GetLastError();
			if(error == ERROR_NO_DATA)
				Disconnect();
			if(error != ERROR_PIPE_CONNECTED)
				return;
		}
		// 非阻塞管道首次连接调用成功时也可能仅表示已进入监听。
		connected = true;
		lastActivity = GetTickCount64();
	}
	if(!pendingReply.empty())
	{
		WriteReply();
		return;
	}
	char buffer[requestLimit];
	DWORD bytes = 0;
	// 超限只排空当前消息。限制每轮工作量，避免占住界面线程。
	for(unsigned part = 0; ; ++part)
	{
		if(draining && GetTickCount64() - lastActivity >= 3000)
		{
			Trace("drain_timeout", nullptr, nullptr, 0, ERROR_TIMEOUT);
			Disconnect();
			return;
		}
		if(part == 16)
			return;
		if(ReadFile(pipeHandle, buffer, sizeof(buffer), &bytes, nullptr))
			break;
		const DWORD error = GetLastError();
		if(error == ERROR_MORE_DATA)
		{
			if(!draining)
				lastActivity = GetTickCount64();
			draining = true;
			continue;
		}
		if(error == ERROR_PIPE_LISTENING)
			connected = false;
		else if(error != ERROR_NO_DATA || GetTickCount64() - lastActivity > 5000)
		{
			if(error != ERROR_BROKEN_PIPE)
				Trace(error == ERROR_NO_DATA ? "idle" : "read_failed", nullptr, nullptr, 0, error);
			Disconnect();
		}
		return;
	}
	if(draining)
	{
		draining = false;
		Trace("request_too_large", nullptr, nullptr, 0, ERROR_MORE_DATA);
		pendingReply = Error(nullptr, -32600, "Request exceeds 4096 bytes").dump();
		lastActivity = GetTickCount64();
		WriteReply();
		return;
	}
	lastActivity = GetTickCount64();
	const auto start = std::chrono::steady_clock::now();
	const auto req = Json::parse(buffer, buffer + bytes, nullptr, false);
	const auto response = Request(req);
	const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start).count();
	// 查询日志本身不产生新记录，避免追踪客户端无限读到自己。
	if(!response.contains("result") || req["method"] != "rop.logs")
		Trace(response.is_null() ? "notification" : "request", &req, &response, elapsed);
	if(response.is_null())
		return;
	pendingReply = response.dump();
	if(pendingReply.size() > rop::pipe::replyLimit)
	{
		Trace("reply_too_large", nullptr, nullptr, 0, ERROR_BUFFER_OVERFLOW);
		pendingReply = Error(response.at("id"), -32004, "Reply exceeds 1 MiB").dump();
	}
	lastActivity = GetTickCount64();
	WriteReply();
}

LRESULT CALLBACK WindowProc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam)
{
	if(msg == WM_TIMER && wparam == pollTimer)
	{
		static bool polling = false;
		if(polling)
			return 0;
		polling = true;
		try
		{
			Poll();
		} catch(...)
		{
			Trace("internal_error");
			Disconnect();
		}
		polling = false;
		return 0;
	}
	return DefWindowProcW(hwnd, msg, wparam, lparam);
}

void CloseServer()
{
	if(window)
	{
		KillTimer(window, pollTimer);
		DestroyWindow(window);
		window = nullptr;
	}
	UnregisterClassW(windowClass, instance);
	if(pipeHandle != INVALID_HANDLE_VALUE)
	{
		CloseHandle(pipeHandle);
		pipeHandle = INVALID_HANDLE_VALUE;
	}
	connected = false;
	draining = false;
	pendingReply.clear();
	host = nullptr;
	extended = nullptr;
	orderHost = nullptr;
	previewHost = nullptr;
	writeHost = nullptr;
	inspectHost = nullptr;
	editHost = nullptr;
	pending = {};
	editPending = {};
	atomicPending = {};
}
}

extern "C" MPTMOD_EXPORT int32_t __cdecl MptModQueryInfo(MptModInfo *info)
{
	if(!info || info->size < sizeof(*info))
		return 0;
	*info = {sizeof(*info), MPTMOD_ABI_VERSION, L"rop", L"ROP", L"0.1", nullptr, nullptr};
	return 1;
}

extern "C" MPTMOD_EXPORT int32_t __cdecl MptModInit(const MptModHostV1 *base)
{
	if(host || !base || base->version != MPTMOD_ABI_VERSION || base->size < sizeof(MptModInitHost))
		return 0;
	const auto *api = reinterpret_cast<const MptModInitHost *>(base)->rop;
	if(!api || api->size < sizeof(*api) || api->version != ROP_HOST_VERSION || !api->get_song || !api->read_pattern)
		return 0;
	if(!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, windowClass, &instance))
		return 0;
	WNDCLASSW wc{};
	wc.lpfnWndProc = WindowProc;
	wc.hInstance = instance;
	wc.lpszClassName = windowClass;
	if(!RegisterClassW(&wc))
		return 0;
	host = api;
	if(base->size >= sizeof(MptDebugInitHost))
	{
		const auto *extension = reinterpret_cast<const MptDebugInitHost *>(base);
		if(extension->sample && extension->editor)
			extended = extension;
	}
	if(extended && base->size >= sizeof(MptOrderInitHost))
	{
		const auto *extension = reinterpret_cast<const MptOrderInitHost *>(base);
		if(extension->orders)
			orderHost = extension;
	}
	if(orderHost && base->size >= sizeof(MptPreviewInitHost))
	{
		const auto *extension = reinterpret_cast<const MptPreviewInitHost *>(base);
		if(extension->preview)
			previewHost = extension;
	}
	if(previewHost && base->size >= sizeof(MptWriteInitHost))
	{
		const auto *extension = reinterpret_cast<const MptWriteInitHost *>(base);
		if(extension->write_access && extension->commit)
			writeHost = extension;
	}
	if(writeHost && base->size >= sizeof(MptInspectInitHost))
	{
		const auto *extension = reinterpret_cast<const MptInspectInitHost *>(base);
		if(extension->inspect) inspectHost = extension;
	}
	if(inspectHost && base->size >= sizeof(MptEditInitHost))
	{
		const auto *extension = reinterpret_cast<const MptEditInitHost *>(base);
		if(extension->read_message && extension->write_message && extension->commit_plan) editHost = extension;
	}
	pipeHandle = CreateLocalPipe();
	window = CreateWindowExW(0, windowClass, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, instance, nullptr);
	if(pipeHandle == INVALID_HANDLE_VALUE || !window || !SetTimer(window, pollTimer, 40, nullptr))
	{
		Trace("failed", nullptr, nullptr, 0, GetLastError());
		Log("failed");
		CloseServer();
		return 0;
	}
	Log("init");
	Trace("init");
	return 1;
}

extern "C" MPTMOD_EXPORT void __cdecl MptModShutdown()
{
	CloseServer();
	Trace("shutdown");
	Log("shutdown");
}

extern "C" MPTMOD_EXPORT int32_t __cdecl MptModOnEvent(uint32_t, const void *)
{
	return 0;
}
