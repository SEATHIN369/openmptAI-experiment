#include <windows.h>
#include <cstdio>
#include <string>
#include "CrashReport.h"

// 仅等待启动者给出的进程，不注入宿主，不读取进程内存。
namespace
{
uint64_t Ticks(FILETIME value)
{
	return (static_cast<uint64_t>(value.dwHighDateTime) << 32) | value.dwLowDateTime;
}

bool Record(const std::wstring &file, DWORD pid, uint64_t created, const char *event, DWORD code)
{
	SYSTEMTIME t{};
	GetSystemTime(&t);
	char line[512];
	const int n = sprintf_s(line,
		"{\"time\":\"%04u-%02u-%02uT%02u:%02u:%02u.%03uZ\",\"pid\":%lu,\"created\":\"%llu\",\"event\":\"%s\",\"exitCode\":%lu,\"hex\":\"0x%08lX\"}\r\n",
		t.wYear,t.wMonth,t.wDay,t.wHour,t.wMinute,t.wSecond,t.wMilliseconds,pid,created,event,code,code);
	if(n <= 0)
		return false;
	WIN32_FILE_ATTRIBUTE_DATA info{};
	if(GetFileAttributesExW(file.c_str(), GetFileExInfoStandard, &info)
		&& (info.nFileSizeHigh || info.nFileSizeLow >= 1024 * 1024))
		MoveFileExW(file.c_str(), (file + L".1").c_str(), MOVEFILE_REPLACE_EXISTING);
	HANDLE out = CreateFileW(file.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
		nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
	if(out == INVALID_HANDLE_VALUE)
		return false;
	DWORD bytes = 0;
	const BOOL ok = WriteFile(out, line, static_cast<DWORD>(n), &bytes, nullptr);
	CloseHandle(out);
	return ok && bytes == static_cast<DWORD>(n);
}
}

int wmain(int argc, wchar_t **argv)
{
	namespace fs = std::filesystem;
	wchar_t exe[MAX_PATH]{};
	const DWORD length = GetModuleFileNameW(nullptr,exe,MAX_PATH);
	if(!length || length >= MAX_PATH)
		return 3;
	const auto folder = fs::path(exe).parent_path();
	const auto symbols = folder.parent_path().parent_path();
	if(argc == 5 && std::wstring(argv[1]) == L"--replay")
	{
		try
		{
			const auto run = fs::absolute(argv[2]).lexically_normal();
			const auto pid = wcstoul(argv[3],nullptr,10);
			const auto stamp = _wcstoui64(argv[4],nullptr,10);
			if(!pid || !stamp || std::to_wstring(pid) != argv[3] || std::to_wstring(stamp) != argv[4])
				return 2;
			const auto record = crash::FindExit(run / L"Mod" / L"ai-debug",pid,std::to_string(stamp));
			if(record.is_null())
				return 8;
			const auto report = crash::Analyze(run,symbols,record);
			std::puts(report.dump().c_str());
			return report.at("status") == "matched" ? 0 : 9;
		} catch(const std::exception &) { return 10; }
	}
	if(argc != 3)
		return 2;
	DWORD pid = wcstoul(argv[1], nullptr, 10);
	const uint64_t created = _wcstoui64(argv[2], nullptr, 10);
	if(!pid || !created)
		return 2;
	const auto log = (folder / L"exit-log.jsonl").wstring();
	HANDLE process = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
	if(!process)
		return 4;
	FILETIME start{}, exit{}, kernel{}, user{};
	if(!GetProcessTimes(process, &start, &exit, &kernel, &user) || Ticks(start) != created)
	{
		CloseHandle(process);
		return 5;
	}
	wchar_t path[MAX_PATH]{};
	DWORD size = MAX_PATH;
	const bool ownHost = QueryFullProcessImageNameW(process,0,path,&size)
		&& CompareStringOrdinal(path,-1,(symbols / L"OpenMPT.exe").c_str(),-1,TRUE) == CSTR_EQUAL;
	Record(log, pid, created, "attached", 0);
	DWORD code = 0;
	const bool ok = WaitForSingleObject(process, INFINITE) == WAIT_OBJECT_0 && GetExitCodeProcess(process, &code);
	CloseHandle(process);
	if(!ok)
		return 6;
	if(!Record(log, pid, created, code == 0 ? "exit" : "abnormal_exit", code))
		return 7;
	// 先落盘退出事件。符号缺失、转储损坏或分析失败均不影响原有退出记录。
	if(code && ownHost)
	{
		try
		{
			const auto record = crash::FindExit(folder,pid,std::to_string(created));
			if(record.is_null() || !crash::Publish(folder,crash::Analyze(symbols,symbols,record)))
				return 10;
		} catch(const std::exception &) { return 10; }
	}
	return 0;
}
