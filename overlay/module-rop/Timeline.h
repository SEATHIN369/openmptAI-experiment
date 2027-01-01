#pragma once
#include "TraceEvents.h"
#include <windows.h>
#include <filesystem>
#include <vector>
#include <string>
#include <set>
#include <nlohmann/json.hpp>

namespace timeline
{
using Json = nlohmann::json;
namespace fs = std::filesystem;

inline bool Digits(const std::string &s)
{
	return !s.empty() && s.size() <= 19 && s.find_first_not_of("0123456789") == std::string::npos;
}

// 只接受已知事件、数值字段和 UTC 时间。未知字段不能借日志进入工具输出。
inline Json Parse(const std::string &line)
{
	auto row = Json::parse(line,nullptr,false);
	if(!row.is_object() || !row["time"].is_string() || !row["created"].is_string() || !row["event"].is_string())
		return nullptr;
	const auto &time = row["time"].get_ref<const std::string &>();
	if(time.size() != 24 || time.find_first_not_of("0123456789-:.TZ") != std::string::npos
		|| !Digits(row["created"].get<std::string>()))
		return nullptr;
	Json clean = {{"time",time},{"created",row["created"]}};
	for(const auto *key : {"pid","seq","thread","elapsedMs","documentId","detail"})
	{
		if(!row[key].is_number_unsigned())
			return nullptr;
		clean[key] = row[key];
	}
	if(row["pid"] == 0 || row["pid"] > MAXDWORD || row["seq"] == 0)
		return nullptr;
	for(const auto &type : types)
	{
		if(row["event"] != type.name)
			continue;
		clean["event"] = type.name;
		clean["level"] = type.level;
		if(row.contains("state"))
		{
			if(!row["state"].is_object())
				return nullptr;
			for(const auto *key : {"revision","modified","channels","patterns","samples","instruments"})
			{
				if(!row["state"][key].is_number_unsigned())
					return nullptr;
				clean["state"][key] = row["state"][key];
			}
		}
		return clean;
	}
	return nullptr;
}

inline std::string ReadFilePart(const fs::path &path)
{
	HANDLE file = CreateFileW(path.c_str(),GENERIC_READ,FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
		nullptr,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,nullptr);
	if(file == INVALID_HANDLE_VALUE)
	{
		if(GetLastError() == ERROR_FILE_NOT_FOUND || GetLastError() == ERROR_PATH_NOT_FOUND)
			return {};
		throw std::runtime_error("时间线暂不可读");
	}
	struct Close { HANDLE file; ~Close() { CloseHandle(file); } } close{file};
	BY_HANDLE_FILE_INFORMATION info{};
	if(!GetFileInformationByHandle(file,&info) || (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)
		|| info.nFileSizeHigh || info.nFileSizeLow > 1024 * 1024 + 1024)
		throw std::runtime_error("时间线文件异常");
	std::string data(info.nFileSizeLow,'\0');
	DWORD n = 0;
	if(!ReadFile(file,data.data(),info.nFileSizeLow,&n,nullptr) || n != info.nFileSizeLow)
		throw std::runtime_error("读取时间线失败");
	return data;
}

// 不接触宿主线程。可在模态窗口期间、进程退出后或新客户端中读取。
inline Json Read(const fs::path &folder, const Json &args)
{
	if(!args.is_object() || args.size() != args.count("pid")+args.count("created")+args.count("after")+args.count("limit")+args.count("issuesOnly")
		|| (args.contains("pid") && (!args["pid"].is_number_unsigned() || args["pid"] == 0 || args["pid"] > MAXDWORD))
		|| (args.contains("created") && (!args.contains("pid") || !args["created"].is_string() || !Digits(args["created"].get<std::string>())))
		|| (args.contains("after") && (!args["after"].is_number_unsigned() || !args.contains("created")))
		|| (args.contains("limit") && (!args["limit"].is_number_unsigned() || args["limit"] == 0 || args["limit"] > 64))
		|| (args.contains("issuesOnly") && !args["issuesOnly"].is_boolean()))
		throw std::runtime_error("请核对 pid、created、limit 和 issuesOnly，续读 after 必须同时指定进程号与启动时间");
	const auto pid = args.value("pid",0u);
	const auto stamp = args.value("created",std::string{});
	const auto limit = args.value("limit",24u);
	const auto after = args.value("after",uint64_t{0});
	const auto issuesOnly = args.value("issuesOnly",false);
	std::vector<Json> rows;
	size_t skipped = 0;
	for(const auto *name : {L"timeline.jsonl.1",L"timeline.jsonl"})
	{
		const auto text = ReadFilePart(folder / name);
		for(size_t start = 0, end; start < text.size(); start = end + 1)
		{
			end = text.find('\n',start);
			if(end == std::string::npos) { ++skipped; break; }
			auto row = end - start < 1024 ? Parse(text.substr(start,end-start)) : Json(nullptr);
			if(row.is_null()) { ++skipped; continue; }
			if((pid && row["pid"] != pid) || (!stamp.empty() && row["created"] != stamp))
				continue;
			rows.push_back(std::move(row));
		}
	}
	if(rows.empty())
		return {{"status","no_events"},{"skippedLines",skipped},{"entries",Json::array()}};
	const auto selectedPid = rows.back().at("pid");
	const auto selectedTime = rows.back().at("created");
	Json entries = Json::array();
	uint64_t last = 0, first = 0, next = after;
	unsigned warnings = 0, errors = 0;
	bool gap = false, more = false;
	std::set<uint64_t> opening, destroyed;
	for(auto &row : rows)
	{
		if(row["pid"] != selectedPid || row["created"] != selectedTime)
			continue;
		const auto seq = row["seq"].get<uint64_t>();
		if(seq <= last)
			continue;
		if(!first) first = seq;
		if(seq != last+1)
		{
			gap = true;
			opening.clear();
			destroyed.clear();
		}
		last = seq;
		const auto doc = row["documentId"].get<uint64_t>();
		const auto &event = row["event"];
		// 只说明可观察的顺序。缺少上下文时不猜测文档失效的原因。
		if(event == "document.open") opening.insert(doc);
		if(event == "window.close" && !opening.empty())
			row["signal"] = "close_during_open";
		if(event == "document.destroy")
		{
			if(opening.count(doc)) row["signal"] = "destroy_before_ready";
			destroyed.insert(doc);
		} else if(doc && destroyed.count(doc))
		{
			row["signal"] = "event_after_destroy";
		}
		if(event == "document.ready" || event == "document.destroy" || event == "decode.failed"
			|| event == "load.exception" || event == "load.out_of_memory" || event == "song.invalid")
			opening.erase(doc);
		if(row["level"] == "error") ++errors;
		else if(row["level"] == "warning" || row.contains("signal")) ++warnings;
		if(seq <= after || (issuesOnly && row["level"] == "info" && !row.contains("signal")))
			continue;
		if(args.contains("after") && entries.size() >= limit) { more = true; continue; }
		entries.push_back(std::move(row));
		next = seq;
	}
	const bool tail = !args.contains("after") && entries.size() > limit;
	if(tail)
		entries.erase(entries.begin(),entries.end()-static_cast<Json::difference_type>(limit));
	return {{"status","ok"},{"pid",selectedPid},{"created",selectedTime},{"firstSeq",first},{"lastSeq",last},
		{"gap",gap},{"skippedLines",skipped},{"warnings",warnings},{"errors",errors},{"earlier",tail},
		{"next",more ? next : (after > last ? after : last)},{"more",more},{"entries",std::move(entries)}};
}
}
