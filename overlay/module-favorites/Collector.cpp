/*
 * Collector.cpp
 * -------------
 * Purpose: OpenMPT functional module "收藏家": save the current instrument as a
 *          self-contained ITI into a per-module 收藏夹 folder, and import ITI
 *          files from that folder back as new instruments. Exposed as context
 *          menu commands on the instrument note map (MPTMOD_EVENT_MENU_*).
 * Notes  : Built as an independent DLL without MFC; all document access goes
 *          through the MptModHostV3 callbacks.
 * Authors: OpenMPT Devs
 * The OpenMPT source code is released under the BSD license. Read LICENSE for more details.
 */

#include "../mptrack/ModuleApi.h"

#include <windows.h>
#include <commdlg.h>
#include <algorithm>
#include <string>
#include <vector>


static const MptModHostV1 *g_host = nullptr;


static bool MenuHostUsable(const MptModHostV3 *host)
{
	return host != nullptr
		&& host->size >= sizeof(MptModHostV3)
		&& host->version == 3
		&& host->instrument_serialize != nullptr
		&& host->instrument_import != nullptr;
}


static std::wstring FavoritesDir()
{
	HMODULE mod = nullptr;
	if(!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
		reinterpret_cast<LPCWSTR>(&FavoritesDir), &mod))
		return {};
	wchar_t path[MAX_PATH] = {};
	const DWORD length = GetModuleFileNameW(mod, path, MAX_PATH);
	if(length == 0 || length >= MAX_PATH)
		return {};
	wchar_t *slash = wcsrchr(path, L'\\');
	if(slash != nullptr)
		*slash = L'\0';
	std::wstring dir = path;
	// dll lives in <install>\Mod\collector; go up two levels to the install root
	for(int k = 0; k < 2; k++)
	{
		const size_t p = dir.find_last_of(L'\\');
		if(p != std::wstring::npos)
			dir.resize(p);
	}
	dir += L"\\收藏夹";
	if(!CreateDirectoryW(dir.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS)
		return {};
	const DWORD attributes = GetFileAttributesW(dir.c_str());
	if(attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0)
		return {};
	return dir;
}


enum class WriteResult
{
	Success,
	AlreadyExists,
	Failure,
};


static WriteResult WriteFileBytes(const wchar_t *path, const void *data, uint32_t size)
{
	HANDLE handle = CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
	if(handle == INVALID_HANDLE_VALUE)
		return GetLastError() == ERROR_FILE_EXISTS || GetLastError() == ERROR_ALREADY_EXISTS ? WriteResult::AlreadyExists : WriteResult::Failure;
	const auto *bytes = static_cast<const uint8_t *>(data);
	uint32_t offset = 0;
	while(offset < size)
	{
		DWORD written = 0;
		if(!WriteFile(handle, bytes + offset, size - offset, &written, nullptr) || written == 0)
		{
			CloseHandle(handle);
			DeleteFileW(path);
			return WriteResult::Failure;
		}
		offset += written;
	}
	CloseHandle(handle);
	return WriteResult::Success;
}


static bool ReadFileBytes(const wchar_t *path, std::vector<char> &out)
{
	HANDLE handle = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
	if(handle == INVALID_HANDLE_VALUE)
		return false;
	LARGE_INTEGER fileSize{};
	constexpr uint64_t maxFavoriteSize = 128ull * 1024ull * 1024ull;
	if(!GetFileSizeEx(handle, &fileSize) || fileSize.QuadPart <= 0 || static_cast<uint64_t>(fileSize.QuadPart) > maxFavoriteSize)
	{
		CloseHandle(handle);
		return false;
	}
	const size_t size = static_cast<size_t>(fileSize.QuadPart);
	try
	{
		out.resize(size);
	} catch(...)
	{
		CloseHandle(handle);
		return false;
	}
	size_t offset = 0;
	while(offset < size)
	{
		DWORD read = 0;
		const DWORD request = static_cast<DWORD>(std::min<size_t>(size - offset, MAXDWORD));
		if(!ReadFile(handle, out.data() + offset, request, &read, nullptr) || read == 0)
		{
			out.clear();
			CloseHandle(handle);
			return false;
		}
		offset += read;
	}
	CloseHandle(handle);
	return true;
}


static bool IsFavTarget(uint32_t target)
{
	return target == MPTMOD_MENU_TARGET_INSTRUMENT_MAP || target == MPTMOD_MENU_TARGET_SONG_TREE_INSTRUMENT;
}


static int32_t OnMenuQuery(MptModMenuEvent &ev)
{
	if(!IsFavTarget(ev.target) || ev.commands == nullptr)
		return 0;
	uint32_t n = 0;
	if(n < ev.num_commands)
	{
		ev.commands[n].id = L"fav_save";
		ev.commands[n].label = L"★ 存入收藏夹…";
		n++;
	}
	if(n < ev.num_commands)
	{
		ev.commands[n].id = L"fav_load";
		ev.commands[n].label = L"★ 从收藏夹导入…";
		n++;
	}
	ev.num_commands = n;
	return static_cast<int32_t>(n);
}


static int32_t OnMenuCommand(MptModMenuEvent &ev)
{
	if(!IsFavTarget(ev.target) || ev.command == nullptr || !MenuHostUsable(ev.host))
		return 0;
	const MptModHostV3 *host = ev.host;

	if(wcscmp(ev.command, L"fav_save") == 0)
	{
		if(ev.instrument == 0)
		{
			if(host->report_error != nullptr)
				host->report_error(host->ctx, L"收藏家", L"当前没有可收藏的乐器。");
			return 1;
		}
		uint32_t size = 0;
		if(!host->instrument_serialize(host->ctx, ev.instrument, nullptr, 0, &size) || size == 0)
		{
			if(host->report_error != nullptr)
				host->report_error(host->ctx, L"收藏家", L"序列化乐器失败。");
			return 1;
		}
		constexpr uint32_t maxFavoriteSize = 128u * 1024u * 1024u;
		if(size > maxFavoriteSize)
		{
			if(host->report_error != nullptr)
				host->report_error(host->ctx, L"收藏家", L"乐器文件超过收藏夹大小限制。");
			return 1;
		}
		std::vector<char> data;
		try
		{
			data.resize(size);
		} catch(...)
		{
			if(host->report_error != nullptr)
				host->report_error(host->ctx, L"收藏家", L"分配收藏文件缓冲区失败。");
			return 1;
		}
		uint32_t written = 0;
		if(!host->instrument_serialize(host->ctx, ev.instrument, data.data(), size, &written) || written != size)
		{
			if(host->report_error != nullptr)
				host->report_error(host->ctx, L"收藏家", L"序列化乐器数据不完整。");
			return 1;
		}
		const std::wstring dir = FavoritesDir();
		if(dir.empty())
		{
			if(host->report_error != nullptr)
				host->report_error(host->ctx, L"收藏家", L"无法创建或访问收藏夹目录。");
			return 1;
		}
		SYSTEMTIME st = {};
		GetLocalTime(&st);
		bool saved = false;
		for(uint32_t suffix = 0; suffix < 1000; ++suffix)
		{
			wchar_t name[80] = {};
			swprintf_s(name, L"\\收藏_%04d%02d%02d-%02d%02d%02d-%03d.iti",
				st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, suffix);
			const std::wstring full = dir + name;
			const WriteResult result = WriteFileBytes(full.c_str(), data.data(), size);
			if(result == WriteResult::Success)
			{
				saved = true;
				break;
			}
			if(result == WriteResult::Failure)
				break;
		}
		if(!saved && host->report_error != nullptr)
			host->report_error(host->ctx, L"收藏家", L"写入收藏夹失败，原有收藏未覆盖。");
		return 1;
	}

	if(wcscmp(ev.command, L"fav_load") == 0)
	{
		const std::wstring dir = FavoritesDir();
		wchar_t file[MAX_PATH] = {};
		wchar_t filter[] = L"乐器文件 (*.iti)\0*.iti\0所有文件 (*.*)\0*.*\0";
		OPENFILENAMEW ofn = {};
		ofn.lStructSize = sizeof(ofn);
		ofn.lpstrFilter = filter;
		ofn.lpstrFile = file;
		ofn.nMaxFile = MAX_PATH;
		ofn.lpstrInitialDir = dir.c_str();
		ofn.lpstrTitle = L"从收藏夹导入";
		ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
		if(!GetOpenFileNameW(&ofn))
			return 1;
		std::vector<char> data;
		if(!ReadFileBytes(file, data))
		{
			if(host->report_error != nullptr)
				host->report_error(host->ctx, L"收藏家", L"读取乐器文件失败。");
			return 1;
		}
		if(host->instrument_import(host->ctx, data.data(), static_cast<uint32_t>(data.size())) == 0)
		{
			if(host->report_error != nullptr)
				host->report_error(host->ctx, L"收藏家", L"导入乐器失败。");
		}
		return 1;
	}

	return 0;
}


extern "C" MPTMOD_EXPORT int32_t __cdecl MptModQueryInfo(MptModInfo *info)
{
	if(info == nullptr || info->size < sizeof(MptModInfo))
		return 0;
	info->abi_version = MPTMOD_ABI_VERSION;
	info->id = L"collector";
	info->name = L"收藏家";
	info->version = L"1.0";
	info->exe_min = nullptr;
	info->exe_max = nullptr;
	return 1;
}


extern "C" MPTMOD_EXPORT int32_t __cdecl MptModInit(const MptModHostV1 *host)
{
	g_host = host;
	return 1;
}


extern "C" MPTMOD_EXPORT void __cdecl MptModShutdown(void)
{
	g_host = nullptr;
}


extern "C" MPTMOD_EXPORT int32_t __cdecl MptModOnEvent(uint32_t event, const void *payload)
{
	if(payload == nullptr)
		return 0;
	switch(event)
	{
	case MPTMOD_EVENT_MENU_QUERY:
		return OnMenuQuery(*const_cast<MptModMenuEvent *>(static_cast<const MptModMenuEvent *>(payload)));
	case MPTMOD_EVENT_MENU_COMMAND:
		return OnMenuCommand(*const_cast<MptModMenuEvent *>(static_cast<const MptModMenuEvent *>(payload)));
	}
	return 0;
}
