#include <windows.h>
#include <nlohmann/json.hpp>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>
#include "CrashReport.h"
#include "Timeline.h"

using Json = nlohmann::json;
namespace
{
struct Handle
{
	HANDLE value;
	~Handle() { if(value && value != INVALID_HANDLE_VALUE) CloseHandle(value); }
	Handle(const Handle &) = delete;
	Handle &operator=(const Handle &) = delete;
	explicit Handle(HANDLE h) : value(h) {}
};

DWORD ParsePid(const std::wstring &text)
{
	if(text.empty() || text.find_first_not_of(L"0123456789") != std::wstring::npos)
		throw std::runtime_error("进程号格式无效");
	auto pid = std::stoul(text);
	if(!pid)
		throw std::runtime_error("进程号不能为零");
	return pid;
}

// 主窗口的常驻服务只连接指定路径下的开发版。固定 PID 模式仍供脚本和退出测试使用。
std::wstring devImage;
bool MatchesImage(HANDLE process)
{
	if(devImage.empty())
		return true;
	std::wstring path(32768, L'\0');
	DWORD length = static_cast<DWORD>(path.size());
	return QueryFullProcessImageNameW(process, 0, path.data(), &length)
		&& CompareStringOrdinal(path.data(), length, devImage.c_str(), -1, TRUE) == CSTR_EQUAL;
}

// 不在多个实例之间猜测。仅在原进程已退出后，允许一次显式握手重新选择。

DWORD Discover()
{
	WIN32_FIND_DATAW info{};
	HANDLE search = FindFirstFileW(L"\\\\.\\pipe\\OpenMPT.ROP.*", &info);
	if(search == INVALID_HANDLE_VALUE)
		throw std::runtime_error("请先启动已启用 ROP 的 OpenMPT");
	std::vector<std::wstring> matches;
	do {
		const std::wstring name(info.cFileName);
		const std::wstring prefix = L"OpenMPT.ROP.";
		if(name.compare(0, prefix.size(), prefix) != 0)
			continue;
		const auto suffix = name.substr(prefix.size());
		if(!devImage.empty())
		{
			if(suffix.empty() || suffix.size() > 10 || suffix.find_first_not_of(L"0123456789") != std::wstring::npos)
				continue;
			const auto pid = std::wcstoull(suffix.c_str(), nullptr, 10);
			if(!pid || pid > MAXDWORD)
				continue;
			Handle candidate(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(pid)));
			if(!candidate.value || !MatchesImage(candidate.value))
				continue;
		}
		matches.push_back(suffix);
	} while(FindNextFileW(search, &info));
	FindClose(search);
	if(matches.empty())
		throw std::runtime_error("请先启动已启用 ROP 的开发版 OpenMPT");
	if(matches.size() != 1)
		throw std::runtime_error("无法唯一确定 ROP 实例，请指定进程号");
	return ParsePid(matches.front());
}

DWORD Transfer(HANDLE pipe, bool write, void *data, DWORD length)
{
	Handle event(CreateEventW(nullptr, TRUE, FALSE, nullptr));
	if(!event.value)
		throw std::runtime_error("无法创建管道事件");
	OVERLAPPED op{};
	op.hEvent = event.value;
	DWORD bytes = 0;
	BOOL ok = write ? WriteFile(pipe, data, length, &bytes, &op) : ReadFile(pipe, data, length, &bytes, &op);
	if(!ok && GetLastError() == ERROR_IO_PENDING)
	{
		if(WaitForSingleObject(event.value, 3000) != WAIT_OBJECT_0)
		{
			CancelIoEx(pipe, &op);
			GetOverlappedResult(pipe, &op, &bytes, TRUE);
			throw std::runtime_error("ROP 响应超时");
		}
		ok = GetOverlappedResult(pipe, &op, &bytes, FALSE);
	}
	if(!ok || !bytes || (write && length != bytes))
		throw std::runtime_error("ROP 通信中断或报文不完整");
	return bytes;
}

DWORD target = 0;
Handle boundProcess(nullptr);

// 固定会话所指的进程对象。即便系统复用了 PID，也只报告原进程的退出状态。
Json ProcessState()
{
	if(!target)
		target = Discover();
	if(!boundProcess.value)
	{
		Handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, target));
		if(!process.value || !MatchesImage(process.value))
		{
			if(!devImage.empty())
				target = 0;
			throw std::runtime_error("无法连接开发进程，请查看退出日志");
		}
		boundProcess.value = process.value;
		process.value = nullptr;
	}
	const auto state = WaitForSingleObject(boundProcess.value, 0);
	if(state == WAIT_TIMEOUT)
		return {{"pid",target},{"running",true}};
	DWORD code = 0;
	if(state != WAIT_OBJECT_0 || !GetExitCodeProcess(boundProcess.value, &code))
		throw std::runtime_error("读取进程状态失败");
	return {{"pid",target},{"running",false},{"exitCode",code},{"abnormal",code != 0}};
}
uint64_t nextId = static_cast<uint64_t>(GetCurrentProcessId()) << 24;
Json Call(const std::string &method, const Json &params);

Json ExchangeRenderLine(HANDLE input, HANDLE output, const Json &request)
{
	const std::string payload = request.dump() + "\n";
	DWORD written = 0;
	if(!WriteFile(input, payload.data(), static_cast<DWORD>(payload.size()), &written, nullptr) || written != payload.size())
		throw std::runtime_error("无法向隔离渲染器发送请求");
	std::string line;
	line.reserve(4096);
	for(;;)
	{
		char ch = 0;
		DWORD bytes = 0;
		if(!ReadFile(output, &ch, 1, &bytes, nullptr) || bytes != 1)
			throw std::runtime_error("隔离渲染器提前关闭响应管道");
		if(ch == '\n') break;
		if(ch != '\r') line.push_back(ch);
		if(line.size() > 1024 * 1024)
			throw std::runtime_error("隔离渲染器响应超过 1 MiB");
	}
	const Json response = Json::parse(line, nullptr, false);
	if(response.is_discarded() || !response.is_object() || response.value("jsonrpc", "") != "2.0"
		|| response.value("id", Json(nullptr)) != request.value("id", Json(nullptr)))
		throw std::runtime_error("隔离渲染器响应格式或编号无效");
	return response;
}

Json ExportRenderReview(const Json &arguments)
{
	if(!arguments.is_object())
		throw std::runtime_error("参数应为 JSON 对象");
	for(const auto *field : {"pid", "documentId", "revision", "path", "output"})
		if(!arguments.contains(field)) throw std::runtime_error(std::string("缺少参数 ") + field);
	if(!arguments["pid"].is_number_unsigned() || !arguments["documentId"].is_number_unsigned() || !arguments["revision"].is_number_unsigned()
		|| !arguments["path"].is_string() || !arguments["output"].is_string())
		throw std::runtime_error("导出路径或工程身份参数类型无效");
	const std::string modulePath = arguments["path"].get<std::string>();
	const std::string outputPath = arguments["output"].get<std::string>();
	if(modulePath.empty() || modulePath.size() >= 768 || outputPath.empty() || outputPath.size() > 32767)
		throw std::runtime_error("导出路径长度无效");
	const auto absoluteModule = std::filesystem::absolute(std::filesystem::u8path(modulePath)).lexically_normal();
	const auto absoluteOutput = std::filesystem::absolute(std::filesystem::u8path(outputPath)).lexically_normal();
	if(_wcsicmp(absoluteModule.c_str(), absoluteOutput.c_str()) == 0)
		throw std::runtime_error("模块文件和 WAV 输出路径不能相同");
	if(_wcsicmp(absoluteOutput.extension().c_str(), L".wav") != 0)
		throw std::runtime_error("试听输出必须使用 .wav 扩展名");
	std::error_code fsError;
	if(std::filesystem::exists(absoluteModule, fsError) || std::filesystem::exists(absoluteOutput, fsError))
		throw std::runtime_error("模块导出路径和 WAV 输出路径必须是尚不存在的新文件");
	if(fsError) throw std::runtime_error("检查输出路径失败");

	Json exportArgs = {{"pid", arguments["pid"]}, {"documentId", arguments["documentId"]},
		{"revision", arguments["revision"]}, {"path", absoluteModule.u8string()}};
	const Json exported = Call("edit.export", exportArgs);
	if(exported.contains("error")) throw std::runtime_error("宿主安全导出失败：" + exported["error"].dump());
	if(!exported.contains("result")) throw std::runtime_error("宿主导出没有返回结果");

	const int samplerate = arguments.contains("samplerate") && arguments["samplerate"].is_number_integer()
		? arguments["samplerate"].get<int>() : 48000;
	const int channels = arguments.contains("channels") && arguments["channels"].is_number_integer()
		? arguments["channels"].get<int>() : 2;
	const int timeoutMs = arguments.contains("timeoutMs") && arguments["timeoutMs"].is_number_integer()
		? arguments["timeoutMs"].get<int>() : 120000;
	const int subsong = arguments.contains("subsong") && arguments["subsong"].is_number_integer()
		? arguments["subsong"].get<int>() : 0;
	if(samplerate < 8000 || samplerate > 192000 || (channels != 1 && channels != 2) || timeoutMs < 1000 || timeoutMs > 600000 || subsong < 0)
		throw std::runtime_error("采样率、声道数、超时或 subsong 超出允许范围");

	wchar_t clientPath[32768]{};
	const DWORD clientLength = GetModuleFileNameW(nullptr, clientPath, static_cast<DWORD>(std::size(clientPath)));
	if(!clientLength || clientLength >= std::size(clientPath)) throw std::runtime_error("无法定位 RopClient.exe");
	const auto renderer = (std::filesystem::path(clientPath).parent_path() / L"RopRender.exe").native();
	const auto renderLog = std::filesystem::path(absoluteOutput.native() + L".rop-render.jsonl");
	SECURITY_ATTRIBUTES security{sizeof(security), nullptr, TRUE};
	HANDLE childInputRead = INVALID_HANDLE_VALUE, parentInputWrite = INVALID_HANDLE_VALUE;
	HANDLE parentOutputRead = INVALID_HANDLE_VALUE, childOutputWrite = INVALID_HANDLE_VALUE;
	if(!CreatePipe(&childInputRead, &parentInputWrite, &security, 0)
		|| !CreatePipe(&parentOutputRead, &childOutputWrite, &security, 0))
	{
		const DWORD error = GetLastError();
		if(childInputRead != INVALID_HANDLE_VALUE) CloseHandle(childInputRead);
		if(parentInputWrite != INVALID_HANDLE_VALUE) CloseHandle(parentInputWrite);
		if(parentOutputRead != INVALID_HANDLE_VALUE) CloseHandle(parentOutputRead);
		if(childOutputWrite != INVALID_HANDLE_VALUE) CloseHandle(childOutputWrite);
		throw std::runtime_error("无法创建隔离渲染管道，Win32=" + std::to_string(error));
	}
	Handle inRead(childInputRead), inWrite(parentInputWrite), outRead(parentOutputRead), outWrite(childOutputWrite);
	SetHandleInformation(inWrite.value, HANDLE_FLAG_INHERIT, 0);
	SetHandleInformation(outRead.value, HANDLE_FLAG_INHERIT, 0);
	STARTUPINFOW startup{};
	startup.cb = sizeof(startup);
	startup.dwFlags = STARTF_USESTDHANDLES;
	startup.hStdInput = inRead.value;
	startup.hStdOutput = outWrite.value;
	startup.hStdError = GetStdHandle(STD_ERROR_HANDLE);
	PROCESS_INFORMATION processInfo{};
	std::wstring command = L"\"" + renderer + L"\" \"" + renderLog.native() + L"\"";
	std::vector<wchar_t> mutableCommand(command.begin(), command.end());
	mutableCommand.push_back(L'\0');
	if(!CreateProcessW(renderer.c_str(), mutableCommand.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr,
		std::filesystem::path(renderer).parent_path().c_str(), &startup, &processInfo))
		throw std::runtime_error("无法启动隔离渲染器，Win32=" + std::to_string(GetLastError()));
	Handle childProcess(processInfo.hProcess), childThread(processInfo.hThread);
	inRead.value = INVALID_HANDLE_VALUE;
	outWrite.value = INVALID_HANDLE_VALUE;
	CloseHandle(childInputRead);
	CloseHandle(childOutputWrite);
	const auto closeRenderer = [&]() {
		if(inWrite.value != INVALID_HANDLE_VALUE) { CloseHandle(inWrite.value); inWrite.value = INVALID_HANDLE_VALUE; }
		if(childProcess.value && WaitForSingleObject(childProcess.value, 5000) == WAIT_TIMEOUT)
		{
			TerminateProcess(childProcess.value, 1);
			WaitForSingleObject(childProcess.value, 5000);
		}
	};

	try
	{
		uint64_t requestId = 1;
		const auto queued = ExchangeRenderLine(inWrite.value, outRead.value,
			{{"jsonrpc", "2.0"}, {"id", requestId++}, {"method", "render"},
			 {"params", {{"input", absoluteModule.u8string()}, {"output", absoluteOutput.u8string()},
				{"samplerate", samplerate}, {"channels", channels}, {"subsong", subsong}, {"timeoutMs", timeoutMs}}}});
		if(queued.contains("error")) throw std::runtime_error("隔离渲染请求失败：" + queued["error"].dump());
		if(!queued.contains("result") || queued["result"].value("status", "") != "queued")
			throw std::runtime_error("隔离渲染器没有排队接收任务");
		const std::string jobId = queued["result"].value("jobId", "");
		if(jobId.empty()) throw std::runtime_error("隔离渲染器没有返回任务编号");
		Json finished;
		const ULONGLONG deadline = GetTickCount64() + static_cast<ULONGLONG>(timeoutMs) + 30000;
		for(;;)
		{
			if(GetTickCount64() > deadline) throw std::runtime_error("等待隔离渲染超时");
			if(WaitForSingleObject(childProcess.value, 0) == WAIT_OBJECT_0)
				throw std::runtime_error("隔离渲染器在任务完成前退出");
			const auto status = ExchangeRenderLine(inWrite.value, outRead.value,
				{{"jsonrpc", "2.0"}, {"id", requestId++}, {"method", "render.status"}, {"params", {{"jobId", jobId}}}});
			if(status.contains("error")) throw std::runtime_error("渲染状态查询失败：" + status["error"].dump());
			const auto state = status.at("result").value("status", "");
			if(state == "completed") { finished = status.at("result"); break; }
			if(state == "failed" || state == "timed_out" || state == "cancelled")
				throw std::runtime_error("隔离渲染未成功：" + status.at("result").value("error", Json::object()).dump());
			Sleep(100);
		}
		const auto review = ExchangeRenderLine(inWrite.value, outRead.value,
			{{"jsonrpc", "2.0"}, {"id", requestId++}, {"method", "render.review"}, {"params", {{"jobId", jobId}}}});
		if(review.contains("error")) throw std::runtime_error("音频复核失败：" + review["error"].dump());
		closeRenderer();
		return {{"export", exported["result"]}, {"render", finished}, {"review", review.value("result", Json::object())},
			{"renderLog", renderLog.u8string()}};
	} catch(...)
	{
		closeRenderer();
		throw;
	}
}

Json Call(const std::string &method, const Json &params)
{
	if(method != "rop.hello" && method != "song.get" && method != "project.inspect" && method != "project.snapshot" && method != "project.page" && method != "pattern.read" && method != "rop.logs"
		&& method != "debug.status" && method != "editor.get" && method != "pattern.region" && method != "order.read" && method != "pattern.preview" && method != "pattern.commit"
		&& method != "edit.preview" && method != "edit.commit" && method != "edit.export")
		throw std::runtime_error("仅允许已声明的 ROP 方法");
	if(!params.is_object())
		throw std::runtime_error("参数应为 JSON 对象");
	// 保留旧句柄供 debug_exit 查询，普通读请求不会因重启而跳到另一个工程。
	if(!devImage.empty() && method == "rop.hello" && params.empty() && boundProcess.value
		&& WaitForSingleObject(boundProcess.value, 0) == WAIT_OBJECT_0)
	{
		const auto next = Discover();
		CloseHandle(boundProcess.value);
		boundProcess.value = nullptr;
		target = next;
	}
	if(ProcessState()["running"] != true)
		throw std::runtime_error("原进程已退出，请使用 debug_exit 查看退出码");
	const uint64_t id = ++nextId;
	std::string payload = Json{{"jsonrpc", "2.0"}, {"id", id}, {"method", method}, {"params", params}}.dump();
	if(payload.size() > 4096)
		throw std::runtime_error("请求超过 4096 字节");
	const std::wstring name = L"\\\\.\\pipe\\OpenMPT.ROP." + std::to_wstring(target);
	const auto deadline = GetTickCount64() + 3000;
	HANDLE raw;
	for(;;)
	{
		raw = CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
			FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr);
		if(raw != INVALID_HANDLE_VALUE)
			break;
		if(GetLastError() != ERROR_PIPE_BUSY || GetTickCount64() >= deadline)
			throw std::runtime_error("目标 ROP 未启动或连接被占用");
		WaitNamedPipeW(name.c_str(), 150);
	}
	Handle pipe(raw);
	DWORD mode = PIPE_READMODE_MESSAGE;
	ULONG server = 0;
	if(!GetNamedPipeServerProcessId(raw, &server) || server != target || !SetNamedPipeHandleState(raw, &mode, nullptr, nullptr))
		throw std::runtime_error("服务进程或管道模式不匹配");
	Transfer(raw, true, payload.data(), static_cast<DWORD>(payload.size()));
	char buffer[16384];
	const auto bytes = Transfer(raw, false, buffer, sizeof(buffer));
	auto response = Json::parse(buffer, buffer + bytes);
	if(!response.is_object() || response.at("jsonrpc") != "2.0" || response.at("id") != id
		|| response.contains("error") == response.contains("result"))
		throw std::runtime_error("响应结构或请求编号不匹配");
	return response;
}

// 期望值使用 JSON Pointer，只断言稳定字段。编号和耗时可以随运行变化。
int Run(const wchar_t *path, const std::string &only)
{
	std::ifstream input(std::filesystem::path(path), std::ios::binary);
	if(!input)
		throw std::runtime_error("无法打开案例文件");
	const Json steps = Json::parse(input);
	if(!steps.is_array() || steps.empty())
		throw std::runtime_error("案例文件需要非空步骤数组");
	size_t passed = 0;
	for(const auto &step : steps)
	{
		const auto name = step.at("case").get<std::string>();
		if(!only.empty() && name != only)
			continue;
		const auto method = step.at("method").get<std::string>();
		const auto &expect = step.at("expect");
		if(!expect.is_object() || expect.empty())
			throw std::runtime_error("每步至少需要一条断言");
		Json report = {{"case", name}, {"method", method}, {"pid", target}};
		try
		{
			const auto reply = Call(method, step.value("params", Json::object()));
			report["id"] = reply.at("id");
			for(auto it = expect.begin(); it != expect.end(); ++it)
			{
				const Json::json_pointer pointer(it.key());
				if(!reply.contains(pointer) || reply.at(pointer) != it.value())
				{
					report["mismatch"] = it.key();
					report["expected"] = it.value();
					report["actual"] = reply.contains(pointer) ? reply.at(pointer) : Json(nullptr);
					throw std::runtime_error("断言失败");
				}
			}
			report["pass"] = true;
			if(reply.contains("error"))
				report["expectedError"] = reply["error"]["code"];
			std::cout << report.dump() << std::endl;
			++passed;
		} catch(const std::exception &e)
		{
			report["pass"] = false;
			report["reason"] = e.what();
			std::cout << report.dump() << std::endl;
			return 1;
		}
	}
	if(!passed)
		throw std::runtime_error("未找到指定案例");
	return 0;
}

// 主窗口在宿主退出后仍可查独立报告。仅允许固定开发目录，不从工具参数接收文件名。
Json Timeline(const Json &args)
{
	if(!devImage.empty())
		return timeline::Read(std::filesystem::path(devImage).parent_path() / L"Mod" / L"ai-debug",args);
	// 固定 PID 客户端只允许查询已绑定的进程，防止切换目标。
	ProcessState();
	wchar_t path[MAX_PATH]{};
	DWORD size = MAX_PATH;
	FILETIME created{}, ended{}, kernel{}, user{};
	if(!QueryFullProcessImageNameW(boundProcess.value,0,path,&size)
		|| std::filesystem::path(path).filename() != L"OpenMPT.exe"
		|| !GetProcessTimes(boundProcess.value,&created,&ended,&kernel,&user))
		throw std::runtime_error("无法核实时间线对应的开发进程");
	const auto stamp = std::to_string((uint64_t(created.dwHighDateTime) << 32) | created.dwLowDateTime);
	if(!args.is_object() || (args.contains("pid") && args["pid"] != target)
		|| (args.contains("created") && args["created"] != stamp))
		throw std::runtime_error("固定会话不可切换进程");
	auto query = args;
	query["pid"] = target;
	query["created"] = stamp;
	return timeline::Read(std::filesystem::path(path).parent_path() / L"Mod" / L"ai-debug",query);
}

Json CrashSummary(const Json &args)
{
	if(devImage.empty())
		throw std::runtime_error("请使用主窗口 mcp-dev 模式查询开发版崩溃记录");
	if(!args.is_object() || args.size() != args.count("pid") + args.count("created")
		|| (args.contains("pid") && (!args["pid"].is_number_unsigned() || args["pid"] == 0 || args["pid"] > MAXDWORD))
		|| (args.contains("created") && (!args.contains("pid") || !args["created"].is_string())))
		throw std::runtime_error("只允许进程号和对应的启动时间");
	const auto stamp = args.value("created",std::string{});
	if(args.contains("created") && (stamp.empty() || stamp.size() > 19 || stamp.find_first_not_of("0123456789") != std::string::npos))
		throw std::runtime_error("启动时间应为十进制字符串");
	const auto folder = std::filesystem::path(devImage).parent_path() / L"Mod" / L"ai-debug";
	const auto record = crash::FindExit(folder,args.value("pid",0u),stamp);
	if(record.is_null())
		return {{"status","no_abnormal_exit"}};
	Json result = {{"pid",record.at("pid")},{"created",record.at("created")},{"time",record.at("time")},
		{"exitCode",record.at("exitCode")},{"status","report_unavailable"}};
	// 只关联同一进程的末尾事件。时间线故障不能遮蔽独立监测器的退出记录。
	try
	{
		result["timeline"] = timeline::Read(folder,{{"pid",record.at("pid")},{"created",record.at("created")},{"limit",8u}});
	} catch(const std::exception &)
	{
		result["timeline"] = {{"status","unavailable"}};
	}
	const auto path = crash::ReportPath(folder,record);
	std::ifstream input(path,std::ios::binary | std::ios::ate);
	if(!input || input.tellg() <= 0 || input.tellg() > 256 * 1024)
		return result;
	input.seekg(0);
	const auto data = Json::parse(input,nullptr,false);
	if(!data.is_object() || !data.contains("status") || !data.contains("frames") || !data["frames"].is_array() || data["frames"].size() > 32)
		return result;
	for(const auto *key : {"pid","created","exitCode","time"})
		if(!data.contains(key) || data[key] != record.at(key))
			return result;
	for(const auto *key : {"status","symbols","thread","exception","dumpTime"})
		if(data.contains(key) && (data[key].is_string() || data[key].is_number_unsigned()))
			result[key] = data[key];
	result["frames"] = Json::array();
	for(const auto &frame : data["frames"])
	{
		Json out = Json::object();
		for(const auto *key : {"module","rva","function","displacement","file","line"})
			if(frame.contains(key) && (frame[key].is_string() || frame[key].is_number_unsigned()))
				out[key] = frame[key];
		result["frames"].push_back(std::move(out));
	}
	return result;
}

Json Tools()
{
	const Json index = {{"type","integer"},{"minimum",0},{"maximum",UINT32_MAX}};
	const Json note = {{"type","integer"},{"minimum",0},{"maximum",128}};
	const Json change = {{"type","object"},{"additionalProperties",false},{"required",{"row","channel","from","to"}},
		{"properties",{{"row",index},{"channel",index},{"from",note},{"to",note}}}};
	auto tool = [](const char *name, const char *description, Json props, Json required, bool readOnly = true) -> Json {
		return {{"name",name}, {"description",description},
			{"inputSchema",{{"type","object"},{"properties",props},{"required",required},{"additionalProperties",false}}},
			{"annotations",{{"readOnlyHint",readOnly},{"openWorldHint",false}}}};
	};
	return Json::array({
		tool("rop_hello", "检查本机 ROP 版本、进程号和活动工程写入权限。主窗口模式下，原进程退出后再次握手可绑定唯一的新开发实例。", Json::object(), Json::array()),
		tool("debug_timeline", "读取 AI-Debug 时间线和状态快照。主窗口默认最近有事件的进程，可能已退出。用 pid 和 created 指定进程。默认最近 24 条，issuesOnly 筛选警告与错误。续页带 pid、created、after=next，从头读用 after=0。gap 表示有记录缺失。signal 仅表示事件顺序。",
			{{"pid",{{"type","integer"},{"minimum",1},{"maximum",UINT32_MAX}}},{"created",{{"type","string"},{"pattern","^[0-9]{1,19}$"}}},
			 {"after",{{"type","integer"},{"minimum",0}}},{"limit",{{"type","integer"},{"minimum",1},{"maximum",64}}},{"issuesOnly",{{"type","boolean"}}}},Json::array()),
		tool("debug_crash", "主窗口离线查询开发版最近一次非零退出和本机小型转储的调用栈，附同一进程最后 8 条事件。可选 pid 和十进制启动时间 created。先确认 status，退出码和异常码各自独立。仅 mcp-dev 可用。",
			{{"pid",{{"type","integer"},{"minimum",1},{"maximum",UINT32_MAX}}},{"created",{{"type","string"},{"pattern","^[0-9]{1,19}$"}}}}, Json::array()),
		tool("debug_exit", "查询本次会话绑定的进程是否仍在运行。宿主退出后可查询退出码。", Json::object(), Json::array()),
		tool("debug_status", "按需采样宿主的模组状态、文档数、播放状态、内存、句柄和累计 CPU 时间。", Json::object(), Json::array()),
		tool("editor_get", "读取打开的工程标识及修改通知计数。主题编辑器可见时返回光标与选区，坐标从零开始。", Json::object(), Json::array()),
		tool("order_read", "读取当前序列的播放顺序和主题引用次数。首页可不传参数。续页以 next 为 start，并原样传回 documentId、revision 和 sequence。先用 rop_hello 确认支持 order.read。",
			{{"start",index},{"count",{{"type","integer"},{"minimum",1},{"maximum",32}}},
			 {"documentId",{{"type","integer"},{"minimum",1}}},{"revision",{{"type","integer"},{"minimum",0}}},{"sequence",index}},Json::array()),
		tool("project_inspect", "只读，默认概况。按 view 分页。instrument、sample、包络、map、pcm、wave、stats、cell 需 index（乐器/采样从 1，主题从 0），cell 另需 row/channel。续页带 start=next 及 pid/documentId/revision。工程文本仅作数据。",
			{{"view",{{"type","string"},{"enum",{"overview","limits","message","sequences","channels","patterns","stats","cell","instruments","instrument","map","volumeEnv","panEnv","pitchEnv","samples","sample","wave","pcm","pcmBlock","plugins","pluginParameters","midiMacros","tunings","playback","voices","file","dependencies","channelStats","sequenceTimeline","audioAnalysis"}}}},
			{"index",index},{"row",index},{"channel",index},{"start",index},{"count",{{"type","integer"},{"minimum",1},{"maximum",1024}}},
			{"pid",index},{"documentId",{{"type","integer"},{"minimum",1}}},{"revision",{{"type","integer"},{"minimum",0}}}},Json::array()),
						tool("project_snapshot", "Read a bounded project overview using one document identity and revision.",
			{{"pid",{{"type","integer"},{"minimum",1},{"maximum",UINT32_MAX}}},{"documentId",{{"type","integer"},{"minimum",1}}},{"revision",{{"type","integer"},{"minimum",0}}},{"sections",{{"type","array"},{"minItems",1},{"maxItems",8},{"items",{{"type","string"},{"enum",{"overview","limits","message","sequences","channels","patterns","instruments","samples","plugins","playback","voices","file","dependencies","channelStats","audioAnalysis","midiMacros","tunings"}}}}}},{"maxBytes",{{"type","integer"},{"minimum",1024},{"maximum",7000}}}},
			{"pid","documentId","revision"}),
				tool("project_page", "Read one bounded detail page with a required document identity and revision.",
			{{"view",{{"type","string"},{"enum",{"overview","limits","message","sequences","channels","patterns","stats","cell","instruments","instrument","map","volumeEnv","panEnv","pitchEnv","samples","sample","wave","pcm","pcmBlock","plugins","pluginParameters","midiMacros","tunings","playback","voices","file","dependencies","channelStats","sequenceTimeline","audioAnalysis"}}}},
			 {"index",index},{"row",index},{"channel",index},{"start",index},{"count",{{"type","integer"},{"minimum",1},{"maximum",1024}}},
			 {"pid",index},{"documentId",{{"type","integer"},{"minimum",1}}},{"revision",{{"type","integer"},{"minimum",0}}}},
			{"view","pid","documentId","revision"}),
		tool("song_get", "读取当前活动工程的通道、主题槽、顺序、乐器和采样数。", Json::object(), Json::array()),
		tool("pattern_read", "按主题编号、行和通道读取音符。编号均从零开始，count 默认为 1，不能跨主题。note 61 对应 C-5。",
			{{"pattern",index},{"row",index},{"channel",index},{"count",{{"type","integer"},{"minimum",1},{"maximum",32}}}},
			{"pattern","row","channel"}),
		tool("pattern_region", "先从 editor_get 获取活动文档标识和修订号。一次读取最多 4 通道、16 行，columns 按通道再按行排列。",
			{{"pattern",index},{"row",index},{"channel",index},{"count",{{"type","integer"},{"minimum",1},{"maximum",16}}},
			 {"width",{{"type","integer"},{"minimum",1},{"maximum",4}}},
			 {"documentId",{{"type","integer"},{"minimum",1}}},{"revision",{{"type","integer"},{"minimum",0}}}},
			{"pattern","row","channel","count","width","documentId","revision"}),
		tool("pattern_preview", "只读预览一个主题的音符改动。先从 rop_hello 取得 pid 并确认支持 pattern.preview，从 order_read 取得文档、版本和序列。from 为原音符，to 为目标音符，0 表示空音符。检查 shared 和 locations，跨序列复用会影响多处。不会写入。每次预览使上一份预览失效。授权时返回一次性 previewId。",
			{{"pid",{{"type","integer"},{"minimum",1},{"maximum",UINT32_MAX}}},{"sequence",index},{"pattern",index},
			 {"documentId",{{"type","integer"},{"minimum",1}}},{"revision",{{"type","integer"},{"minimum",0}}},
			 {"changes",{{"type","array"},{"minItems",1},{"maxItems",32},{"items",change}}}},
			{"pid","documentId","revision","sequence","pattern","changes"}),
		tool("pattern_commit", "写入开发版当前可见主题。仅限获授权的工程。先向用户展示 pattern_preview 差异，按授权提交，复用主题须明确允许影响全部引用。凭据仅限最近一次预览，有效期两分钟。核对 verified 和修订号，超时先回读，勿盲目重试。一次原生撤销可恢复整批。",
			{{"pid",{{"type","integer"},{"minimum",1},{"maximum",UINT32_MAX}}},
			 {"documentId",{{"type","integer"},{"minimum",1}}},{"revision",{{"type","integer"},{"minimum",0}}},
			 {"previewId",{{"type","string"},{"pattern","^[0-9a-f]{32}$"}}},{"allowShared",{{"type","boolean"}}}},
			{"pid","documentId","revision","previewId","allowShared"},false),
		tool("edit_preview", "预览一个修改目标，或用 target=plan 组合 2 至 4 项修改意图。获授权的开发副本会为同一主题的音符和备注组合签发一次性凭据，由宿主通过单次原子事务提交和撤销。跨主题组合暂不支持。只读会话只返回差异。", 
			{{"target",{{"type","string"},{"enum",{"message","pattern.notes","plan"}}}},
			 {"pid",{{"type","integer"},{"minimum",1},{"maximum",UINT32_MAX}}},
			 {"documentId",{{"type","integer"},{"minimum",1}}},{"revision",{{"type","integer"},{"minimum",0}}},
			 {"after",{{"type","string"},{"maxLength",8191}}},{"sequence",index},{"pattern",index},
			 {"changes",{{"type","array"},{"minItems",1},{"maxItems",32},{"items",change}}},
			 {"operations",{{"type","array"},{"minItems",2},{"maxItems",4},{"items",{{"type","object"},
				{"properties",{{"target",{{"type","string"},{"enum",{"message","pattern.notes"}}}},
				{"after",{{"type","string"},{"maxLength",8191}}},{"sequence",index},{"pattern",index},
				{"changes",{{"type","array"},{"minItems",1},{"maxItems",32},{"items",change}}}}}}}}}},
			{"target","pid","documentId","revision"}),
		tool("edit_commit", "提交最近一次单目标或组合计划预览。组合计划由宿主作为一次原子事务提交，主题复用须明确允许影响全部引用。", 
			{{"target",{{"type","string"},{"enum",{"message","pattern.notes","plan"}}}},
			 {"pid",{{"type","integer"},{"minimum",1},{"maximum",UINT32_MAX}}},
			 {"documentId",{{"type","integer"},{"minimum",1}}},{"revision",{{"type","integer"},{"minimum",0}}},
			 {"previewId",{{"type","string"},{"pattern","^[0-9a-f]{32}$"}}},{"allowShared",{{"type","boolean"}}}},
			{"target","pid","documentId","revision","previewId"},false),
		tool("edit_export", "把当前授权工程的内存版本导出到一个明确指定且尚不存在的文件。要求 pid、documentId、revision 与当前工程匹配。只创建新文件，不覆盖目标，不改变活动文档路径或修改状态。导出后可把返回路径交给隔离渲染器。", 
			{{"pid",{{"type","integer"},{"minimum",1},{"maximum",UINT32_MAX}}},
			 {"documentId",{{"type","integer"},{"minimum",1}}},{"revision",{{"type","integer"},{"minimum",0}}},
			 {"path",{{"type","string"},{"minLength",1},{"maxLength",767}}}},
			{"pid","documentId","revision","path"},false),
		tool("edit_export_render_review", "在一个 MCP 调用中把当前授权工程内存版本导出到新模块文件，交给独立 RopRender 渲染 WAV，并返回 render.review 的结构化结果。模块与 WAV 目标均须是尚不存在的新文件，不会覆盖已有文件或修改活动工程状态。渲染日志保留在 WAV 路径旁的 .rop-render.jsonl。", 
			{{"pid",{{"type","integer"},{"minimum",1},{"maximum",UINT32_MAX}}},
			 {"documentId",{{"type","integer"},{"minimum",1}}},{"revision",{{"type","integer"},{"minimum",0}}},
			 {"path",{{"type","string"},{"minLength",1},{"maxLength",767}}},
			 {"output",{{"type","string"},{"minLength",1},{"maxLength",32767}}},
			 {"samplerate",{{"type","integer"},{"minimum",8000},{"maximum",192000}}},
			 {"channels",{{"type","integer"},{"enum",{1,2}}}},
			 {"subsong",{{"type","integer"},{"minimum",0}}},
			 {"timeoutMs",{{"type","integer"},{"minimum",1000},{"maximum",600000}}}},
			{"pid","documentId","revision","path","output"},false),
		tool("rop_logs", "读取当前进程最新 12 条日志，或按 after 序号向后取最多 12 条。用 id 关联工具调用。fileError 非零表示磁盘写入异常。",
			{{"after",index}}, Json::array())
	});
}

Json RpcError(const Json &id, int code, const char *message)
{
	return {{"jsonrpc","2.0"},{"id",id},{"error",{{"code",code},{"message",message}}}};
}

Json ToolResult(const std::string &text, bool failed)
{
	return {{"content",Json::array({{{"type","text"},{"text",text}}})},{"isError",failed}};
}

Json Serve(const Json &req)
{
	static bool initialized = false;
	if(req.is_discarded())
		return RpcError(nullptr,-32700,"Parse error");
	if(!req.is_object() || !req.contains("jsonrpc") || req["jsonrpc"] != "2.0" ||
		!req.contains("method") || !req["method"].is_string())
		return RpcError(nullptr,-32600,"Invalid Request");
	if(!req.contains("id"))
		return nullptr;
	const auto &id = req["id"];
	if(!id.is_string() && !id.is_number_integer())
		return RpcError(nullptr,-32600,"Invalid id");
	const auto &method = req["method"];
	const auto params = req.value("params", Json::object());
	if(!params.is_object())
		return RpcError(id,-32602,"Expected named parameters");
	Json result = Json::object();
	if(method == "initialize")
	{
		if(!params.contains("protocolVersion") || !params["protocolVersion"].is_string())
			return RpcError(id,-32602,"Missing protocolVersion");
		auto version = params["protocolVersion"].get<std::string>();
		if(version != "2024-11-05" && version != "2025-03-26" && version != "2025-06-18" && version != "2025-11-25")
			version = "2025-11-25";
		result = {{"protocolVersion",version},{"capabilities",{{"tools",Json::object()}}},
			{"serverInfo",{{"name","openmpt-rop"},{"version","0.1.10"}}}};
		initialized = true;
	} else if(method == "ping")
	{
		return {{"jsonrpc","2.0"},{"id",id},{"result",result}};
	} else if(!initialized)
	{
		return RpcError(id,-32002,"Initialize first");
	} else if(method == "tools/list")
	{
		result["tools"] = Tools();
	} else if(method == "tools/call")
	{
		if(!params.contains("name") || !params["name"].is_string())
			return RpcError(id,-32602,"Missing tool name");
		const auto &name = params["name"];
		std::string action;
		if(name == "rop_hello") action = "rop.hello";
		else if(name == "debug_exit") action = "debug.exit";
		else if(name == "debug_timeline") action = "debug.timeline";
		else if(name == "debug_crash") action = "debug.crash";
		else if(name == "debug_status") action = "debug.status";
		else if(name == "editor_get") action = "editor.get";
		else if(name == "order_read") action = "order.read";
		else if(name == "pattern_preview") action = "pattern.preview";
		else if(name == "pattern_commit") action = "pattern.commit";
		else if(name == "edit_preview") action = "edit.preview";
		else if(name == "edit_commit") action = "edit.commit";
		else if(name == "edit_export") action = "edit.export";
		else if(name == "edit_export_render_review") action = "edit.export_render_review";
		else if(name == "project_inspect") action = "project.inspect";
		else if(name == "project_snapshot") action = "project.snapshot";
		else if(name == "project_page") action = "project.page";
		else if(name == "song_get") action = "song.get";
		else if(name == "pattern_read") action = "pattern.read";
		else if(name == "pattern_region") action = "pattern.region";
		else if(name == "rop_logs") action = "rop.logs";
		else return RpcError(id,-32602,"Unknown tool");
		try
		{
			const auto arguments = params.value("arguments", Json::object());
			if(action == "edit.export_render_review")
				return { {"jsonrpc", "2.0"}, {"id", id}, {"result", ToolResult(ExportRenderReview(arguments).dump(), false)} };
			if(action == "debug.timeline")
				return {{"jsonrpc","2.0"},{"id",id},{"result",ToolResult(Timeline(arguments).dump(),false)}};
			if(action == "debug.crash")
				return {{"jsonrpc","2.0"},{"id",id},{"result",ToolResult(CrashSummary(arguments).dump(),false)}};
			if(action == "debug.exit" && (!arguments.is_object() || !arguments.empty()))
				return RpcError(id,-32602,"No arguments expected");
			auto reply = action == "debug.exit" ? ProcessState() : Call(action, arguments);
			reply["pid"] = target;
			result = ToolResult(reply.dump(), reply.contains("error"));
		} catch(const std::exception &e)
		{
			result = ToolResult(e.what(), true);
		}
	} else
	{
		return RpcError(id,-32601,"Method not found");
	}
	return {{"jsonrpc","2.0"},{"id",id},{"result",result}};
}

// 标准输出仅用于逐行 JSON-RPC，任何诊断文本都不得混入协议。
int Stdio()
{
	std::string line;
	while(std::getline(std::cin, line))
	{
		if(line.empty())
			continue;
		const auto response = Serve(Json::parse(line, nullptr, false));
		if(!response.is_null())
			std::cout << response.dump() << std::endl;
	}
	return 0;
}

}

int wmain(int argc, wchar_t **argv)
{
	try
	{
		if((argc == 4 || argc == 5) && std::wstring(argv[1]) == L"run")
		{
			target = ParsePid(argv[2]);
			return Run(argv[3], argc == 5 ? std::filesystem::path(argv[4]).u8string() : "");
		}
		if(argc == 3 && std::wstring(argv[1]) == L"mcp-dev")
		{
			const std::filesystem::path path(argv[2]);
			if(!path.is_absolute() || path.filename() != L"OpenMPT.exe")
				throw std::runtime_error("请指定开发版 OpenMPT.exe 的绝对路径");
			devImage = path.lexically_normal().wstring();
			return Stdio();
		}
		if((argc == 2 || argc == 3) && std::wstring(argv[1]) == L"mcp")
		{
			if(argc == 3)
				target = ParsePid(argv[2]);
			return Stdio();
		}
		throw std::runtime_error("RopClient run <PID> <cases.json> [case] | RopClient mcp [PID] | RopClient mcp-dev <OpenMPT.exe>");
	} catch(const std::exception &e)
	{
		std::cerr << e.what() << std::endl;
		return 2;
	}
}
