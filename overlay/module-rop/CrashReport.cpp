#include "CrashReport.h"
#include <dbghelp.h>
#include <algorithm>
#include <array>
#include <cstring>
#include <vector>
#pragma comment(lib, "dbghelp.lib")

namespace crash
{
namespace
{
std::string Hex(uint64_t value)
{
	char buf[24]{};
	sprintf_s(buf,"0x%08llX",value);
	return buf;
}

// 转储来自宿主自身。所有 RVA、长度和结构体先检查边界，不解引用原进程的指针。
struct Dump
{
	std::vector<char> data;
	template<typename T> T Read(uint64_t offset) const
	{
		if(offset > data.size() || sizeof(T) > data.size() - offset)
			throw std::runtime_error("转储结构不完整");
		T result{};
		std::memcpy(&result, data.data() + offset, sizeof(T));
		return result;
	}
	MINIDUMP_LOCATION_DESCRIPTOR Stream(ULONG kind, size_t minimum) const
	{
		const auto header = Read<MINIDUMP_HEADER>(0);
		if(header.Signature != MINIDUMP_SIGNATURE || header.NumberOfStreams > 256)
			throw std::runtime_error("无效转储头");
		for(size_t i = 0; i < header.NumberOfStreams; ++i)
		{
			const auto entry = Read<MINIDUMP_DIRECTORY>(header.StreamDirectoryRva + i * sizeof(MINIDUMP_DIRECTORY));
			const auto loc = entry.Location;
			if(entry.StreamType == kind && loc.DataSize >= minimum && loc.Rva <= data.size() && loc.DataSize <= data.size() - loc.Rva)
				return loc;
		}
		throw std::runtime_error("缺少转储数据流");
	}
	std::wstring Name(ULONG offset) const
	{
		const auto size = Read<ULONG>(offset);
		const uint64_t start = uint64_t(offset) + sizeof(ULONG);
		if(!size || size > 65534 || size % 2 || start + size > data.size())
			throw std::runtime_error("模块名称异常");
		std::wstring name(size / 2, L'\0');
		std::memcpy(name.data(), data.data() + start, size);
		if(name.find(L'\0') != std::wstring::npos)
			throw std::runtime_error("模块名称异常");
		return name;
	}
};

// x64 栈展开需要 PE 的异常表和展开信息。只读映射已核对的本机宿主，不运行其中的代码。
struct ImageView
{
	ImageView() = default;
	ImageView(const ImageView &) = delete;
	ImageView &operator=(const ImageView &) = delete;
	const BYTE *base = nullptr;
	std::vector<RUNTIME_FUNCTION> functions;
	size_t count = 0;
	DWORD size = 0;
	uint64_t address = 0;

	~ImageView() { if(base) UnmapViewOfFile(base); }
	bool Load(const fs::path &image, const MINIDUMP_MODULE &module)
	{
		HANDLE file = CreateFileW(image.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,0,nullptr);
		if(file == INVALID_HANDLE_VALUE)
			return false;
		HANDLE mapping = CreateFileMappingW(file,nullptr,PAGE_READONLY | SEC_IMAGE_NO_EXECUTE,0,0,nullptr);
		CloseHandle(file);
		if(!mapping)
			return false;
		base = static_cast<const BYTE *>(MapViewOfFile(mapping,FILE_MAP_READ,0,0,0));
		CloseHandle(mapping);
		if(!base)
			return false;
		const auto *dos = reinterpret_cast<const IMAGE_DOS_HEADER *>(base);
		const auto *nt = reinterpret_cast<const IMAGE_NT_HEADERS64 *>(base + dos->e_lfanew);
		if(nt->FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64 || nt->FileHeader.TimeDateStamp != module.TimeDateStamp
			|| nt->OptionalHeader.SizeOfImage != module.SizeOfImage)
			return false;
		const auto &dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION];
		if(!dir.Size || dir.VirtualAddress >= module.SizeOfImage || dir.Size > module.SizeOfImage - dir.VirtualAddress)
			return false;
		count = dir.Size / sizeof(RUNTIME_FUNCTION);
		functions.resize(count);
		std::memcpy(functions.data(),base + dir.VirtualAddress,count * sizeof(RUNTIME_FUNCTION));
		size = module.SizeOfImage;
		address = module.BaseOfImage;
		return true;
	}
};
struct StackMemory
{
	uint64_t address;
	const char *data;
	size_t size;
	ImageView *image;
};

PVOID CALLBACK LookupFunction(HANDLE handle, DWORD64 pc)
{
	auto &view = *static_cast<StackMemory *>(handle)->image;
	if(pc < view.address || pc - view.address >= view.size)
		return nullptr;
	const auto rva = pc - view.address;
	auto it = std::lower_bound(view.functions.begin(),view.functions.end(),rva,[](const RUNTIME_FUNCTION &fn, uint64_t offset) {
		return fn.EndAddress <= offset;
	});
	return it != view.functions.end() && it->BeginAddress <= rva ? &*it : nullptr;
}

BOOL CALLBACK ReadStack(HANDLE handle, DWORD64 address, PVOID buffer, DWORD bytes, LPDWORD read)
{
	const auto &stack = *static_cast<StackMemory *>(handle);
	if(read) *read = 0;
	if(address < stack.address || address - stack.address >= stack.size)
	{
		const auto &view = *stack.image;
		if(address < view.address || address - view.address >= view.size || bytes > view.size - (address - view.address))
			return FALSE;
		const auto *source = view.base + (address - view.address);
		MEMORY_BASIC_INFORMATION page{};
		if(!VirtualQuery(source,&page,sizeof(page)) || page.State != MEM_COMMIT || (page.Protect & (PAGE_GUARD | PAGE_NOACCESS))
			|| bytes > page.RegionSize - (source - static_cast<const BYTE *>(page.BaseAddress)))
			return FALSE;
		std::memcpy(buffer,source,bytes);
		if(read) *read = bytes;
		return TRUE;
	}
	const auto offset = static_cast<size_t>(address - stack.address);
	const DWORD count = static_cast<DWORD>(std::min<size_t>(bytes, stack.size - offset));
	std::memcpy(buffer, stack.data + offset, count);
	if(read) *read = count;
	return count == bytes;
}

struct SymbolSession
{
	HANDLE key;
	~SymbolSession() { SymCleanup(key); }
};

bool MatchCodeView(const Dump &dump, const MINIDUMP_MODULE &module, const fs::path &file)
{
	const auto cv = module.CvRecord;
	if(cv.DataSize < 24 || dump.Read<DWORD>(cv.Rva) != 0x53445352)
		return false;
	const auto guid = dump.Read<GUID>(uint64_t(cv.Rva) + 4);
	const auto age = dump.Read<DWORD>(uint64_t(cv.Rva) + 20);
	SYMSRV_INDEX_INFOW info{};
	info.sizeofstruct = sizeof(info);
	return SymSrvGetFileIndexInfoW(file.c_str(), &info, 0) && info.guid == guid && info.age == age;
}

void AddSymbol(Json &frame, HANDLE key, DWORD64 address)
{
	alignas(SYMBOL_INFOW) std::array<unsigned char, sizeof(SYMBOL_INFOW) + 1024 * sizeof(wchar_t)> buffer{};
	auto *symbol = reinterpret_cast<SYMBOL_INFOW *>(buffer.data());
	symbol->SizeOfStruct = sizeof(SYMBOL_INFOW);
	symbol->MaxNameLen = 1024;
	DWORD64 delta = 0;
	if(SymFromAddrW(key,address,&delta,symbol))
	{
		frame["function"] = fs::path(std::wstring(symbol->Name,symbol->NameLen)).u8string();
		frame["displacement"] = delta;
	}
	IMAGEHLP_LINEW64 line{};
	line.SizeOfStruct = sizeof(line);
	DWORD displacement = 0;
	if(SymGetLineFromAddrW64(key,address,&displacement,&line) && line.FileName)
	{
		frame["file"] = fs::path(line.FileName).filename().u8string();
		frame["line"] = line.LineNumber;
	}
}

void Walk(const Dump &dump, const fs::path &image, const fs::path &symbols,
	const MINIDUMP_EXCEPTION_STREAM &exception, const std::vector<MINIDUMP_MODULE> &modules, Json &report)
{
	const auto &host = modules.front();
	const auto threads = dump.Stream(ThreadListStream,sizeof(ULONG));
	const auto count = dump.Read<ULONG>(threads.Rva);
	if(count > (threads.DataSize - sizeof(ULONG)) / sizeof(MINIDUMP_THREAD))
		return;
	StackMemory stack{};
	for(size_t i = 0; i < count; ++i)
	{
		const auto thread = dump.Read<MINIDUMP_THREAD>(threads.Rva + sizeof(ULONG) + i * sizeof(MINIDUMP_THREAD));
		const auto loc = thread.Stack.Memory;
		if(thread.ThreadId == exception.ThreadId && loc.Rva <= dump.data.size() && loc.DataSize <= dump.data.size() - loc.Rva)
			stack = {thread.Stack.StartOfMemoryRange, dump.data.data() + loc.Rva, loc.DataSize};
	}
	if(!stack.size || exception.ThreadContext.DataSize < sizeof(CONTEXT))
		return;
	auto context = dump.Read<CONTEXT>(exception.ThreadContext.Rva);
	if((context.ContextFlags & CONTEXT_CONTROL) != CONTEXT_CONTROL)
		return;
	const auto key = static_cast<HANDLE>(&stack);
	SymSetOptions(SYMOPT_UNDNAME | SYMOPT_LOAD_LINES | SYMOPT_FAIL_CRITICAL_ERRORS | SYMOPT_NO_PROMPTS
		| SYMOPT_EXACT_SYMBOLS | SYMOPT_DISABLE_SYMSRV_AUTODETECT | SYMOPT_IGNORE_NT_SYMPATH);
	if(!SymInitializeW(key,symbols.c_str(),FALSE))
		return;
	SymbolSession session{key};
	const auto pdb = symbols / L"OpenMPT.pdb";
	const bool matched = MatchCodeView(dump,host,image) && MatchCodeView(dump,host,pdb);
	ImageView view;
	stack.image = &view;
	const bool loaded = matched && view.Load(image,host) && SymLoadModuleExW(key,nullptr,image.c_str(),nullptr,host.BaseOfImage,host.SizeOfImage,nullptr,0);
	IMAGEHLP_MODULEW64 info{};
	info.SizeOfStruct = sizeof(info);
	const bool resolved = loaded && SymGetModuleInfoW64(key,host.BaseOfImage,&info) && info.SymType == SymPdb && !info.PdbUnmatched;
	report["symbols"] = resolved ? "matched" : (matched ? "unavailable" : "missing_or_mismatched");
	STACKFRAME64 frame{};
	frame.AddrPC = {context.Rip,0,AddrModeFlat};
	frame.AddrStack = {context.Rsp,0,AddrModeFlat};
	frame.AddrFrame = {context.Rbp,0,AddrModeFlat};
	uint64_t lastPC = 0, lastSP = 0;
	for(unsigned step = 0; step < 33 && frame.AddrPC.Offset; ++step)
	{
		const auto pc = frame.AddrPC.Offset;
		if(step > 1 && pc == lastPC && frame.AddrStack.Offset == lastSP)
			break;
		if(step != 1 || pc != lastPC)
		{
			const auto mod = std::find_if(modules.begin(),modules.end(),[pc](const auto &m) {
				return pc >= m.BaseOfImage && pc - m.BaseOfImage < m.SizeOfImage;
			});
			if(mod == modules.end() || report["frames"].size() >= 32)
				break;
			Json entry = {{"module",fs::path(dump.Name(mod->ModuleNameRva)).filename().u8string()},{"rva",Hex(pc - mod->BaseOfImage)}};
			if(resolved && mod == modules.begin())
				AddSymbol(entry,key,pc);
			report["frames"].push_back(std::move(entry));
			// 未加载匹配的展开信息时只保存可核实的当前帧。
			if(!loaded || mod != modules.begin())
				break;
		}
		lastPC = pc;
		lastSP = frame.AddrStack.Offset;
		if(!StackWalk64(IMAGE_FILE_MACHINE_AMD64,key,nullptr,&frame,&context,ReadStack,
			LookupFunction,SymGetModuleBase64,nullptr))
			break;
	}
}

uint64_t UnixTime(uint64_t ticks)
{
	return ticks / 10000000 - 11644473600ULL;
}

uint64_t ExitTime(const std::string &time)
{
	SYSTEMTIME t{};
	if(sscanf_s(time.c_str(),"%hu-%hu-%huT%hu:%hu:%hu.%huZ",&t.wYear,&t.wMonth,&t.wDay,&t.wHour,&t.wMinute,&t.wSecond,&t.wMilliseconds) != 7)
		throw std::runtime_error("退出时间无效");
	FILETIME ft{};
	if(!SystemTimeToFileTime(&t,&ft))
		throw std::runtime_error("退出时间无效");
	return UnixTime((uint64_t(ft.dwHighDateTime) << 32) | ft.dwLowDateTime);
}
}

Json Analyze(const fs::path &run, const fs::path &symbols, const Json &record)
{
	const auto id = record.at("pid").get<DWORD>();
	const auto start = UnixTime(std::stoull(record.at("created").get<std::string>()));
	const auto end = ExitTime(record.at("time").get<std::string>());
	const auto image = run / L"OpenMPT.exe";
	Json report = {{"pid",id},{"created",record.at("created")},{"time",record.at("time")},
		{"exitCode",record.at("exitCode")},{"status","no_matching_dump"},{"frames",Json::array()},{"symbols","unavailable"}};
	const auto root = fs::temp_directory_path() / L"OpenMPT Crash Files";
	if(!fs::is_directory(root))
		return report;
	// 只考虑该进程存活期间产生的小型转储。按时间倒序，过滤不同副本和 PID 复用。
	std::vector<fs::path> candidates;
	for(const auto &dir : fs::directory_iterator(root))
	{
		const auto path = dir.path() / L"crash.dmp";
		WIN32_FILE_ATTRIBUTE_DATA attr{};
		if((GetFileAttributesW(dir.path().c_str()) & FILE_ATTRIBUTE_REPARSE_POINT)
			|| !GetFileAttributesExW(path.c_str(),GetFileExInfoStandard,&attr)
			|| (attr.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))
			|| attr.nFileSizeHigh || attr.nFileSizeLow > 32 * 1024 * 1024)
			continue;
		const auto stamp = UnixTime((uint64_t(attr.ftLastWriteTime.dwHighDateTime) << 32) | attr.ftLastWriteTime.dwLowDateTime);
		if(stamp >= start && stamp <= end + 1)
			candidates.push_back(path);
	}
	std::sort(candidates.rbegin(),candidates.rend());
	for(const auto &file : candidates)
	{
		try
		{
			std::ifstream stream(file,std::ios::binary | std::ios::ate);
			const auto size = stream.tellg();
			if(size <= 0 || size > 32 * 1024 * 1024)
				continue;
			Dump dump;
			dump.data.resize(static_cast<size_t>(size));
			if(!stream.seekg(0).read(dump.data.data(),size))
				continue;
			const auto misc = dump.Read<MINIDUMP_MISC_INFO>(dump.Stream(MiscInfoStream,sizeof(MINIDUMP_MISC_INFO)).Rva);
			const auto stamp = dump.Read<MINIDUMP_HEADER>(0).TimeDateStamp;
			if((misc.Flags1 & 3) != 3 || misc.ProcessId != id || misc.ProcessCreateTime != start || stamp < start || stamp > end + 1)
				continue;
			const auto system = dump.Read<MINIDUMP_SYSTEM_INFO>(dump.Stream(SystemInfoStream,sizeof(MINIDUMP_SYSTEM_INFO)).Rva);
			if(system.ProcessorArchitecture != PROCESSOR_ARCHITECTURE_AMD64)
				continue;
			const auto list = dump.Stream(ModuleListStream,sizeof(ULONG));
			const auto count = dump.Read<ULONG>(list.Rva);
			if(!count || count > (list.DataSize - sizeof(ULONG)) / sizeof(MINIDUMP_MODULE))
				continue;
			std::vector<MINIDUMP_MODULE> modules(count);
			std::memcpy(modules.data(),dump.data.data()+list.Rva+sizeof(ULONG),count*sizeof(MINIDUMP_MODULE));
			const auto path = dump.Name(modules.front().ModuleNameRva);
			if(CompareStringOrdinal(path.c_str(),-1,image.c_str(),-1,TRUE) != CSTR_EQUAL)
				continue;
			const auto ex = dump.Read<MINIDUMP_EXCEPTION_STREAM>(dump.Stream(ExceptionStream,sizeof(MINIDUMP_EXCEPTION_STREAM)).Rva);
			report["status"] = "matched";
			report["exception"] = Hex(ex.ExceptionRecord.ExceptionCode);
			report["thread"] = ex.ThreadId;
			report["dumpTime"] = stamp;
			Walk(dump,symbols / L"OpenMPT.exe",symbols,ex,modules,report);
			return report;
		} catch(const std::exception &)
		{
			if(report["status"] == "matched")
				return report;
		}
	}
	return report;
}

bool Publish(const fs::path &folder, const Json &report)
{
	const auto file = ReportPath(folder,report);
	fs::create_directories(file.parent_path());
	auto tmp = file;
	tmp += L".tmp";
	std::ofstream out(tmp,std::ios::binary);
	out << report.dump() << "\n";
	out.close();
	return out && MoveFileExW(tmp.c_str(),file.c_str(),MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
}
}
