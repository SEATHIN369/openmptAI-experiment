#include <windows.h>
#include <psapi.h>
#include <cstdio>
#include <cwchar>
#include "../mptrack/DebugApi.h"
#include "TraceEvents.h"

namespace
{
DWORD uiThread = 0;
ULONGLONG started = 0;
uint32_t events = 0, samples = 0;
uint32_t pendingPrompt = 0, pendingPromptDetail = 0;
HANDLE observer = nullptr;

uint64_t Ticks(FILETIME value)
{
	return (static_cast<uint64_t>(value.dwHighDateTime) << 32) | value.dwLowDateTime;
}


wchar_t tracePath[MAX_PATH]{}, previousPath[MAX_PATH]{};
uint64_t serial = 0, sequence = 0;
HANDLE writer = nullptr;

void InitTrace(const wchar_t *path, uint64_t created)
{
	auto *slash = wcsrchr(path, L'\\');
	if(!slash || slash - path + 19 >= MAX_PATH)
		return;
	const auto length = static_cast<size_t>(slash + 1 - path);
	wcsncpy_s(tracePath, path, length);
	wcscat_s(tracePath, L"timeline.jsonl");
	swprintf_s(previousPath, L"%ls.1", tracePath);
	serial = created;
	sequence = 0;
	writer = CreateMutexW(nullptr, FALSE, L"Local\\OpenMPT-AI-Debug-timeline");
}

// 每行一次追加，两个文件各约 1 MiB。争用或写入失败不阻塞等待，序号缺口可由客户端发现。
void WriteTrace(const TraceSnapshot &event)
{
	if(!writer || event.kind >= TraceKind::Count)
		return;
	const auto &type = timeline::types[static_cast<uint32_t>(event.kind)];
	SYSTEMTIME t{};
	GetSystemTime(&t);
	char state[240]{}, line[768]{};
	if(event.hasState)
		sprintf_s(state,",\"state\":{\"revision\":%llu,\"modified\":%u,\"channels\":%u,\"patterns\":%u,\"samples\":%u,\"instruments\":%u}",
			event.revision,event.modified,event.channels,event.patterns,event.samples,event.instruments);
	const int n = sprintf_s(line,
		"{\"time\":\"%04u-%02u-%02uT%02u:%02u:%02u.%03uZ\",\"pid\":%lu,\"created\":\"%llu\",\"seq\":%llu,"
		"\"thread\":%lu,\"elapsedMs\":%llu,\"event\":\"%s\",\"level\":\"%s\",\"documentId\":%llu,\"detail\":%u%s}\r\n",
		t.wYear,t.wMonth,t.wDay,t.wHour,t.wMinute,t.wSecond,t.wMilliseconds,GetCurrentProcessId(),serial,++sequence,
		uiThread,GetTickCount64()-started,type.name,type.level,event.documentId,event.detail,state);
	if(n <= 0)
		return;
	const auto lock = WaitForSingleObject(writer,0);
	if(lock != WAIT_OBJECT_0 && lock != WAIT_ABANDONED)
		return;
	WIN32_FILE_ATTRIBUTE_DATA info{};
	bool ready = true;
	if(GetFileAttributesExW(tracePath,GetFileExInfoStandard,&info) && (info.nFileSizeHigh || info.nFileSizeLow >= 1024 * 1024))
		ready = MoveFileExW(tracePath,previousPath,MOVEFILE_REPLACE_EXISTING) != FALSE;
	if(ready)
	{
		HANDLE file = CreateFileW(tracePath,FILE_APPEND_DATA,FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
			nullptr,OPEN_ALWAYS,FILE_ATTRIBUTE_NORMAL,nullptr);
		if(file != INVALID_HANDLE_VALUE)
		{
			DWORD written = 0;
			WriteFile(file,line,static_cast<DWORD>(n),&written,nullptr);
			CloseHandle(file);
		}
	}
	ReleaseMutex(writer);
}

// 在初始化回调中启动相邻的独立观察进程。这里不持有加载器锁，也不等待子进程。
HANDLE StartObserver()
{
	HMODULE self = nullptr;
	if(!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
		reinterpret_cast<LPCWSTR>(&uiThread), &self))
		return nullptr;
	wchar_t path[MAX_PATH];
	const auto n = GetModuleFileNameW(self, path, MAX_PATH);
	if(!n || n >= MAX_PATH)
		return nullptr;
	auto *slash = wcsrchr(path, L'\\');
	if(!slash || MAX_PATH - (slash + 1 - path) < 13)
		return nullptr;
	wcscpy_s(slash + 1, MAX_PATH - (slash + 1 - path), L"RopWatch.exe");
	FILETIME created{}, ended{}, kernel{}, user{};
	if(!GetProcessTimes(GetCurrentProcess(), &created, &ended, &kernel, &user))
		return nullptr;
	InitTrace(path,Ticks(created));
	wchar_t command[MAX_PATH + 80];
	swprintf_s(command, L"\"%ls\" %lu %llu", path, GetCurrentProcessId(), Ticks(created));
	STARTUPINFOW startup{};
	startup.cb = sizeof(startup);
	PROCESS_INFORMATION child{};
	if(!CreateProcessW(path, command, nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &child))
		return nullptr;
	CloseHandle(child.hThread);
	return child.hProcess;
}
}

extern "C" MPTMOD_EXPORT int32_t __cdecl MptModQueryInfo(MptModInfo *info)
{
	if(!info || info->size < sizeof(*info))
		return 0;
	*info = {sizeof(*info), MPTMOD_ABI_VERSION, L"ai-debug", L"AI-Debug", L"2.1", nullptr, nullptr};
	return 1;
}

extern "C" MPTMOD_EXPORT int32_t __cdecl MptModInit(const MptModHostV1 *base)
{
	if(!base || base->version != MPTMOD_ABI_VERSION || base->size < sizeof(MptDebugInitHost) || uiThread)
		return 0;
	uiThread = GetCurrentThreadId();
	started = GetTickCount64();
	observer = StartObserver();
	return 1;
}

extern "C" MPTMOD_EXPORT int32_t __cdecl MptModOnEvent(uint32_t event, const void *payload)
{
	if(GetCurrentThreadId() != uiThread)
		return 0;
	if(event == MPTMOD_EVENT_DEBUG_TRACE)
	{
		const auto *trace = static_cast<const TraceSnapshot *>(payload);
		if(!trace || trace->size != sizeof(*trace))
			return 0;
		WriteTrace(*trace);
		if(trace->kind == TraceKind::PluginsMissing)
		{
			pendingPrompt = 1;
			pendingPromptDetail = trace->detail;
		} else if(trace->kind == TraceKind::PluginsReturned)
		{
			pendingPrompt = 0;
			pendingPromptDetail = 0;
		}
		++events;
		return 1;
	}
	if(event != MPTMOD_EVENT_DEBUG_SAMPLE)
	{
		++events;
		return 0;
	}
	// 宿主为此专用事件提供可写结构。只查询当前进程，不保留工程指针。
	auto *sample = static_cast<RopDebugSample *>(const_cast<void *>(payload));
	if(!sample || sample->size != sizeof(*sample))
		return 0;
	PROCESS_MEMORY_COUNTERS memory{};
	DWORD handles = 0;
	FILETIME created{}, ended{}, kernel{}, user{};
	const auto process = GetCurrentProcess();
	if(!GetProcessMemoryInfo(process, &memory, sizeof(memory)) || !GetProcessHandleCount(process, &handles)
		|| !GetProcessTimes(process, &created, &ended, &kernel, &user))
		return 0;
	sample->ui_thread = uiThread;
	sample->uptime_ms = GetTickCount64() - started;
	sample->events = events;
	sample->samples = ++samples;
	sample->handles = handles;
	sample->working_set = memory.WorkingSetSize;
	sample->cpu_us = (Ticks(kernel) + Ticks(user)) / 10;
	sample->pending_prompt = pendingPrompt;
	sample->pending_prompt_detail = pendingPromptDetail;
	return 1;
}

extern "C" MPTMOD_EXPORT void __cdecl MptModShutdown()
{
	if(writer)
		CloseHandle(writer);
	writer = nullptr;
	if(observer)
		CloseHandle(observer);
	observer = nullptr;
	uiThread = 0;
	events = samples = 0;
	pendingPrompt = pendingPromptDetail = 0;
}
