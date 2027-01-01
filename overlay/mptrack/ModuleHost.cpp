/*
 * ModuleHost.cpp
 * --------------
 * Purpose: Discovery of externally installed modules and binding of the
 *          resources they provide.
 * Notes  : Manifests are plain INI files (mod.ini) so that they can be
 *          created and edited without any tooling. Supported encodings are
 *          UTF-8 (with or without BOM) and UTF-16LE with BOM.
 * Authors: OpenMPT Devs
 * The OpenMPT source code is released under the BSD license. Read LICENSE for more details.
 */


#include "stdafx.h"
#include "ModuleHost.h"
#include "Mainfrm.h"
#include "Moddoc.h"
#include "DebugApi.h"
#include "DocumentTrace.h"
#include "Mptrack.h"
#include "Childfrm.h"
#include "View_pat.h"
#include "UpdateHints.h"
#include "EffectInfo.h"
#include "../soundlib/plugins/PlugInterface.h"
#include "../soundlib/AudioCriticalSection.h"
#include "../soundlib/tuning.h"
#include "../soundlib/tuningcollection.h"
#include <nlohmann/json.hpp>
#include <cstring>
#include <cmath>

#include "../common/version.h"
#include "../soundlib/mod_specifications.h"

#include <fstream>
#include <algorithm>
#include <array>
#include <atomic>
#include <iterator>
#include <map>
#include <string>
#include <vector>


OPENMPT_NAMESPACE_BEGIN

namespace ModuleHost
{

namespace
{

// 仅在主线程设置和清空，工作线程不会触发诊断回调。
thread_local MptModOnEventFn traceProvider = nullptr;

struct State
{
	mpt::PathString modulesDirectory;
	std::vector<ModuleInfo> modules;
	mpt::PathString languageDLL;
	mpt::PathString helpFile;
	mpt::PathString splashImage;
	mpt::ustring fontName;
	mpt::PathString bootFile;
	bool nativeStarted = false;
	bool safeMode = false;
	SafeModeReason safeModeReason = SafeModeReason::None;
};

State &GetState()
{
	static State state;
	return state;
}


// The boot flag records whether the previous launch reached a running main
// window. "starting" is written before modules are scanned and replaced with
// "ok" once the main window exists, so a crash during module loading is
// detected on the next start. A missing or unwritable flag never forces safe
// mode; the watchdog simply stays inactive.
bool ReadBootFlag(const mpt::PathString &file)
{
	if(file.empty())
	{
		return false;
	}
	std::ifstream stream(file.AsNative().c_str(), std::ios::binary);
	if(!stream)
	{
		return false;
	}
	const std::string content((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
	return content.compare(0, 8, "starting") == 0;
}


void WriteBootFlag(const mpt::PathString &file, const char *text)
{
	if(file.empty())
	{
		return;
	}
	std::ofstream stream(file.AsNative().c_str(), std::ios::binary | std::ios::trunc);
	if(stream)
	{
		stream << text;
	}
}


HMODULE LoadLibraryGuarded(const wchar_t *path, bool &crashed)
{
	crashed = false;
	__try
	{
		return ::LoadLibraryW(path);
	} __except(EXCEPTION_EXECUTE_HANDLER)
	{
		crashed = true;
		return nullptr;
	}
}


void FreeLibraryGuarded(HMODULE hModule)
{
	__try
	{
		::FreeLibrary(hModule);
	} __except(EXCEPTION_EXECUTE_HANDLER)
	{
	}
}


bool FileExists(const mpt::PathString &path)
{
	return !path.empty() && ::GetFileAttributesW(path.AsNative().c_str()) != INVALID_FILE_ATTRIBUTES;
}


mpt::ustring Trim(const mpt::ustring &text)
{
	const auto first = text.find_first_not_of(L" \t\r\n");
	if(first == mpt::ustring::npos)
	{
		return {};
	}
	const auto last = text.find_last_not_of(L" \t\r\n");
	return text.substr(first, last - first + 1);
}


mpt::ustring AsciiUpper(const mpt::ustring &text)
{
	mpt::ustring result = text;
	for(auto &c : result)
	{
		if(c >= L'a' && c <= L'z')
		{
			c = static_cast<mpt::ustring::value_type>(c - L'a' + L'A');
		}
	}
	return result;
}


bool DecodeText(const std::string &bytes, mpt::ustring &out)
{
	if(bytes.size() >= 3 && static_cast<uint8>(bytes[0]) == 0xEF && static_cast<uint8>(bytes[1]) == 0xBB && static_cast<uint8>(bytes[2]) == 0xBF)
	{
		out = mpt::ToUnicode(mpt::Charset::UTF8, bytes.substr(3));
		return true;
	}
	if(bytes.size() >= 2 && static_cast<uint8>(bytes[0]) == 0xFF && static_cast<uint8>(bytes[1]) == 0xFE)
	{
		std::wstring wide;
		wide.reserve((bytes.size() - 2) / 2);
		for(std::size_t i = 2; i + 1 < bytes.size(); i += 2)
		{
			wide.push_back(static_cast<wchar_t>(static_cast<uint8>(bytes[i]) | (static_cast<uint8>(bytes[i + 1]) << 8)));
		}
		out = mpt::ToUnicode(wide);
		return true;
	}
	// No BOM: assume UTF-8. Manifests are expected to be authored in UTF-8.
	out = mpt::ToUnicode(mpt::Charset::UTF8, bytes);
	return true;
}


class Manifest
{
private:
	std::map<mpt::ustring, mpt::ustring> values;

public:
	bool Read(const mpt::PathString &path)
	{
		std::ifstream file(path.AsNative().c_str(), std::ios::binary);
		if(!file)
		{
			return false;
		}
		const std::string bytes((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
		mpt::ustring text;
		if(!DecodeText(bytes, text))
		{
			return false;
		}
		mpt::ustring section;
		std::size_t start = 0;
		while(start <= text.size())
		{
			std::size_t end = text.find(L'\n', start);
			if(end == mpt::ustring::npos)
			{
				end = text.size();
			}
			const mpt::ustring line = Trim(text.substr(start, end - start));
			start = end + 1;
			if(line.empty() || line[0] == L';' || line[0] == L'#')
			{
				continue;
			}
			if(line.front() == L'[' && line.back() == L']')
			{
				section = AsciiUpper(Trim(line.substr(1, line.size() - 2)));
				continue;
			}
			const auto eq = line.find(L'=');
			if(eq == mpt::ustring::npos)
			{
				continue;
			}
			const mpt::ustring key = AsciiUpper(Trim(line.substr(0, eq)));
			mpt::ustring value = Trim(line.substr(eq + 1));
			if(value.size() >= 2 && (value.front() == L'"' || value.front() == L'\'') && value.back() == value.front())
			{
				value = value.substr(1, value.size() - 2);
			}
			values[section + L"/" + key] = value;
		}
		return true;
	}

	mpt::ustring Get(const mpt::ustring &section, const mpt::ustring &key, const mpt::ustring &def = {}) const
	{
		const auto it = values.find(AsciiUpper(section) + L"/" + AsciiUpper(key));
		return it != values.end() ? it->second : def;
	}
};


mpt::PathString ResolveResource(const ModuleInfo &info, const Manifest &manifest, const mpt::ustring &key)
{
	const mpt::ustring value = manifest.Get(L"Resources", key);
	if(value.empty())
	{
		return {};
	}
	const mpt::PathString file = info.directory.WithTrailingSlash() + mpt::PathString::FromUnicode(value);
	if(!FileExists(file))
	{
		return {};
	}
	return file;
}


void ReadModule(ModuleInfo &info)
{
	info.id = info.directory.GetFilename().ToUnicode();
	info.name = info.id;
	info.enabled = true;

	Manifest manifest;
	const mpt::PathString manifestFile = info.directory.WithTrailingSlash() + P_("mod.ini");
	if(!manifest.Read(manifestFile))
	{
		info.error = U_("mod.ini could not be read.");
		return;
	}

	info.id = manifest.Get(L"Module", L"Id", info.id);
	info.name = manifest.Get(L"Module", L"Name", info.id);
	info.version = manifest.Get(L"Module", L"Version");
	info.description = manifest.Get(L"Module", L"Description");
	info.enabled = manifest.Get(L"Module", L"Enabled", U_("1")) != U_("0");

	const mpt::ustring type = AsciiUpper(manifest.Get(L"Module", L"Type", U_("pack")));
	if(type == U_("PACK"))
	{
		info.type = ModuleType::Pack;
	} else if(type == U_("NATIVE"))
	{
		info.type = ModuleType::Native;
	} else
	{
		info.error = U_("Unsupported module type '") + type + U_("'.");
	}

	const Version currentApp = Version::Current();
	const mpt::ustring minApp = manifest.Get(L"Module", L"MinApp");
	if(!minApp.empty() && currentApp)
	{
		const Version minimum = Version::Parse(minApp);
		if(minimum && currentApp < minimum)
		{
			info.error = U_("Requires OpenMPT ") + minimum.ToUString() + U_(" or newer.");
		}
	}
	const mpt::ustring maxApp = manifest.Get(L"Module", L"MaxApp");
	if(!maxApp.empty() && currentApp)
	{
		const Version maximum = Version::Parse(maxApp);
		if(maximum && currentApp > maximum)
		{
			info.error = U_("Requires OpenMPT ") + maximum.ToUString() + U_(" or older.");
		}
	}

	if(!info.error.empty())
	{
		return;
	}

	if(info.type == ModuleType::Pack)
	{
		info.languageDLL = ResolveResource(info, manifest, L"LanguageDLL");
		info.helpFile = ResolveResource(info, manifest, L"HelpFile");
		info.splashImage = ResolveResource(info, manifest, L"Splash");
		info.fontName = manifest.Get(L"Resources", L"Font");
	} else
	{
		const mpt::ustring dllName = manifest.Get(L"Module", L"Dll");
		if(dllName.empty())
		{
			info.error = U_("Native module does not name a Dll.");
		} else
		{
			info.dllPath = info.directory.WithTrailingSlash() + mpt::PathString::FromUnicode(dllName);
		}
	}

	if(!info.error.empty())
	{
		return;
	}
}


CModDoc *ActiveDocument()
{
	auto *frame = CMainFrame::GetMainFrame();
	return frame && frame->GetSafeHwnd() ? frame->GetActiveDoc() : nullptr;
}


int32_t ReadSong(RopSongV1 *song)
{
	const auto *doc = ActiveDocument();
	if(!doc)
		return ROP_NO_DOCUMENT;
	if(!song)
		return ROP_INVALID_RANGE;
	const auto &snd = doc->GetSoundFile();
	*song = {snd.GetNumChannels(), snd.Patterns.GetNumPatterns(), snd.Order().GetLengthTailTrimmed(), snd.GetNumInstruments(), snd.GetNumSamples()};
	return ROP_OK;
}


int32_t ReadPattern(uint32_t pattern, uint32_t row, uint32_t channel, uint32_t count, RopCellV1 *cells, uint32_t *rows)
{
	const auto *doc = ActiveDocument();
	if(!doc)
		return ROP_NO_DOCUMENT;
	const auto &snd = doc->GetSoundFile();
	if(!cells || !rows || !count || pattern >= snd.Patterns.Size() || channel >= snd.GetNumChannels())
		return ROP_INVALID_RANGE;
	const auto index = static_cast<PATTERNINDEX>(pattern);
	if(!snd.Patterns.IsValidPat(index))
		return ROP_INVALID_RANGE;
	const auto &pat = snd.Patterns[index];
	if(row >= pat.GetNumRows() || count > pat.GetNumRows() - row)
		return ROP_INVALID_RANGE;
	*rows = pat.GetNumRows();
	for(uint32_t i = 0; i < count; ++i)
	{
		const auto &cell = *pat.GetpModCommand(static_cast<ROWINDEX>(row + i), static_cast<CHANNELINDEX>(channel));
		cells[i] = {cell.note, cell.instr, static_cast<uint8_t>(cell.volcmd), cell.vol, static_cast<uint8_t>(cell.command), cell.param};
	}
	return ROP_OK;
}


const RopHostV1 g_ropHost = {sizeof(RopHostV1), ROP_HOST_VERSION, ReadSong, ReadPattern};
int32_t ReadEditor(RopEditor *out)
{
	if(!out || out->size != sizeof(*out))
		return ROP_INVALID_RANGE;
	*out = {};
	out->size = sizeof(*out);
	auto *frame = CMainFrame::GetMainFrame();
	if(!frame || !frame->GetSafeHwnd())
		return ROP_NO_DOCUMENT;
	const auto *active = ActiveDocument();
	const auto describe = [](const CModDoc &doc) {
		return RopDocument{doc.RopId(), doc.RopRevision(), doc.IsModified() ? 1u : 0u};
	};
	for(const auto *doc : theApp.GetOpenDocuments())
	{
		if(!doc)
			continue;
		++out->total;
		if(out->returned < ROP_MAX_DOCUMENTS)
			out->documents[out->returned++] = describe(*doc);
	}
	if(!active)
		return ROP_OK;
	out->active = describe(*active);
	auto *child = dynamic_cast<CChildFrame *>(frame->MDIGetActive());
	if(!child || !child->GetHwndView())
		return ROP_OK;
	auto *view = dynamic_cast<CViewPattern *>(CWnd::FromHandlePermanent(child->GetHwndView()));
	if(!view || view->GetDocument() != active)
		return ROP_OK;
	out->visible = 1;
	out->pattern = view->GetCurrentPattern();
	out->order = view->GetCurrentOrder();
	out->row = view->GetCurrentRow();
	out->channel = view->GetCurrentChannel();
	out->column = static_cast<uint32_t>(view->RopColumn());
	const auto &rect = view->RopSelection();
	out->first_row = rect.GetStartRow();
	out->first_channel = rect.GetStartChannel();
	out->first_column = static_cast<uint32_t>(rect.GetStartColumn());
	out->last_row = rect.GetEndRow();
	out->last_channel = rect.GetEndChannel();
	out->last_column = static_cast<uint32_t>(rect.GetEndColumn());
	return ROP_OK;
}


int32_t ReadOrders(uint32_t start, uint32_t count, RopOrderPage *page)
{
	const auto *doc = ActiveDocument();
	if(!doc)
		return ROP_NO_DOCUMENT;
	const auto &snd = doc->GetSoundFile();
	const auto &orders = snd.Order();
	const uint32_t total = orders.GetLengthTailTrimmed();
	if(!page || page->size != sizeof(*page) || !count || count > ROP_ORDER_LIMIT || start > total)
		return ROP_INVALID_RANGE;
	*page = {};
	page->size = sizeof(*page);
	page->active = {doc->RopId(), doc->RopRevision(), doc->IsModified() ? 1u : 0u};
	page->sequence = snd.Order.GetCurrentSequenceIndex();
	page->sequences = snd.Order.GetNumSequences();
	page->total = total;
	page->returned = std::min(count, total - start);
	// 统计范围是当前序列全长，含其他页的重复引用，不模拟播放跳转。
	for(uint32_t i = 0; i < page->returned; ++i)
	{
		auto &entry = page->entries[i];
		const auto pat = orders[start + i];
		if(pat == PATTERNINDEX_SKIP)
			entry.kind = ROP_SKIP;
		else if(pat == PATTERNINDEX_INVALID)
			entry.kind = ROP_STOP;
		else
		{
			entry.pattern = pat;
			entry.kind = snd.Patterns.IsValidPat(pat) ? ROP_PATTERN : ROP_MISSING;
			if(entry.kind == ROP_PATTERN)
				entry.rows = snd.Patterns[pat].GetNumRows();
			entry.references = static_cast<uint32_t>(std::count(orders.begin(), orders.begin() + total, pat));
		}
	}
	return ROP_OK;
}


// 一次主线程调用完成校验与快照。预览不创建撤销记录，也不持有文档指针。
int32_t ValidateNotes(RopNotePreview *plan)
{
	if(!plan || plan->size != sizeof(*plan) || !plan->count || plan->count > ROP_PREVIEW_LIMIT)
		return ROP_INVALID_RANGE;
	const auto *doc = ActiveDocument();
	if(!doc)
		return ROP_NO_DOCUMENT;
	const auto &snd = doc->GetSoundFile();
	if(plan->pid != GetCurrentProcessId() || plan->document_id != doc->RopId() || plan->revision != doc->RopRevision()
		|| plan->sequence != snd.Order.GetCurrentSequenceIndex())
		return ROP_STALE;
	const auto &spec = snd.GetModSpecifications();
	for(uint32_t i = 0; i < plan->count; ++i)
	{
		const auto &change = plan->changes[i];
		if(change.from > NOTE_MAX || change.to > NOTE_MAX || change.from == change.to
			|| (change.to != NOTE_NONE && (change.to < spec.noteMin || change.to > spec.noteMax)))
			return ROP_INVALID_RANGE;
		for(uint32_t j = 0; j < i; ++j)
		{
			if(change.row == plan->changes[j].row && change.channel == plan->changes[j].channel)
				return ROP_INVALID_RANGE;
		}
		uint32_t rows = 0;
		auto &cell = plan->before[i];
		if(ReadPattern(plan->pattern, change.row, change.channel, 1, &cell, &rows) != ROP_OK || !ModCommand::IsNoteOrEmpty(cell.note))
			return ROP_INVALID_RANGE;
		if(cell.note != change.from)
			return ROP_STALE;
	}
	// 同一主题可能被其他序列使用。统计全部引用，限制返回的位置个数。
	plan->references = 0;
	for(SEQUENCEINDEX seq = 0; seq < snd.Order.GetNumSequences(); ++seq)
	{
		const auto &orders = snd.Order(seq);
		const uint32_t total = orders.GetLengthTailTrimmed();
		for(uint32_t i = 0; i < total; ++i)
		{
			if(orders[i] != plan->pattern)
				continue;
			if(plan->references < ROP_LOCATION_LIMIT)
				plan->locations[plan->references] = {seq, i};
			++plan->references;
		}
	}
	return ROP_OK;
}


int32_t PreviewNotes(RopNotePreview *plan)
{
	const auto result = ValidateNotes(plan);
	if(result == ROP_STALE || result == ROP_INVALID_RANGE)
	{
		if(const auto *doc = ActiveDocument())
			TraceState(result == ROP_STALE ? TraceKind::PreviewStale : TraceKind::PreviewInvalid, *doc);
	}
	return result;
}

// 仅接受本进程启动时指定的工程。首次匹配后绑定文档编号，重开同路径也不能继承授权。
wchar_t writePath[32768]{};
uint64_t writeDocument = 0;

int32_t WriteAccess()
{
	const auto *doc = ActiveDocument();
	if(!writePath[0] || !doc || doc->GetPathName().Compare(writePath) != 0)
		return ROP_DENIED;
	if(!writeDocument)
		writeDocument = doc->RopId();
	return writeDocument == doc->RopId() ? ROP_OK : ROP_DENIED;
}

std::string NormalizeMessageLineEndings(std::string text)
{
	std::string normalized;
	normalized.reserve(text.size() + 8);
	for(size_t i = 0; i < text.size(); ++i)
	{
		if(text[i] == '\r')
		{
			normalized.push_back('\r');
			if(i + 1 < text.size() && text[i + 1] == '\n')
				normalized.push_back('\n'), ++i;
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

int32_t ReadMessage(RopMessageEdit *edit)
{
	if(!edit || edit->size != sizeof(*edit))
		return ROP_INVALID_RANGE;
	const auto *doc = ActiveDocument();
	if(!doc)
		return ROP_NO_DOCUMENT;
	const auto &snd = doc->GetSoundFile();
	const auto text = mpt::ToCharset(mpt::Charset::UTF8,
		mpt::ToUnicode(snd.GetCharsetInternal(), snd.m_songMessage.GetFormatted(SongMessage::leCRLF)));
	if(text.size() >= ROP_EDIT_TEXT_BYTES)
		return ROP_INVALID_RANGE;
	*edit = {};
	edit->size = sizeof(*edit);
	edit->pid = GetCurrentProcessId();
	edit->document_id = doc->RopId();
	edit->revision = doc->RopRevision();
	edit->bytes = static_cast<uint32_t>(text.size());
	std::memcpy(edit->text, text.data(), text.size());
	return ROP_OK;
}

int32_t WriteMessage(RopMessageEdit *edit)
{
	if(!edit || edit->size != sizeof(*edit) || edit->bytes >= ROP_EDIT_TEXT_BYTES || edit->text[edit->bytes] != '\0')
		return ROP_INVALID_RANGE;
	if(WriteAccess() != ROP_OK)
		return ROP_DENIED;
	auto *doc = ActiveDocument();
	if(!doc)
		return ROP_NO_DOCUMENT;
	if(edit->pid != GetCurrentProcessId() || edit->document_id != doc->RopId() || edit->revision != doc->RopRevision())
		return ROP_STALE;
	const auto utf8 = std::string(edit->text, edit->bytes);
	const auto unicode = mpt::ToUnicode(mpt::Charset::UTF8, utf8);
	const auto encoded = mpt::ToCharset(doc->GetSoundFile().GetCharsetInternal(), unicode);
	const auto normalized = NormalizeMessageLineEndings(encoded);
	if(doc->GetSoundFile().m_songMessage.SetFormatted(normalized, SongMessage::leCRLF))
	{
		doc->SetModified();
		doc->UpdateAllViews(nullptr, CommentHint());
	}
	edit->revision = doc->RopRevision();
	return ROP_OK;
}


int32_t ExportModuleCopy(RopModuleExport *request) noexcept
{
	if(!request || request->size != sizeof(*request) || !request->path_bytes || request->path_bytes >= ROP_EXPORT_PATH_BYTES || request->path[request->path_bytes] != '\0')
		return ROP_INVALID_RANGE;
	if(WriteAccess() != ROP_OK)
		return ROP_DENIED;
	auto *doc = ActiveDocument();
	if(!doc)
		return ROP_NO_DOCUMENT;
	if(request->pid != GetCurrentProcessId() || request->document_id != doc->RopId() || request->revision != doc->RopRevision())
		return ROP_STALE;

	const auto unicode = mpt::ToUnicode(mpt::Charset::UTF8, std::string(request->path, request->path_bytes));
	auto target = mpt::PathString::FromUnicode(unicode);
	if(target.empty())
		return ROP_INVALID_RANGE;

	// Resolve relative input once and keep the temporary file beside its destination.
	wchar_t fullPath[32768]{};
	const DWORD fullLength = GetFullPathNameW(target.AsNative().c_str(), static_cast<DWORD>(std::size(fullPath)), fullPath, nullptr);
	if(!fullLength || fullLength >= std::size(fullPath))
	{
		request->win32_error = GetLastError();
		return ROP_EXPORT_FAILED;
	}
	const std::wstring destination(fullPath, fullLength);
	const DWORD attributes = GetFileAttributesW(destination.c_str());
	if(attributes != INVALID_FILE_ATTRIBUTES)
		return ROP_EXPORT_EXISTS;
	if(GetLastError() != ERROR_FILE_NOT_FOUND && GetLastError() != ERROR_PATH_NOT_FOUND)
	{
		request->win32_error = GetLastError();
		return ROP_EXPORT_FAILED;
	}

	const std::wstring extension = L"." + std::wstring(doc->GetSoundFile().GetModSpecifications().GetFileExtension());
	if(destination.size() < extension.size() || _wcsicmp(destination.c_str() + destination.size() - extension.size(), extension.c_str()) != 0)
		return ROP_INVALID_RANGE;

	static std::atomic<uint64_t> tempSequence{0};
	std::wstring temporary;
	HANDLE reservation = INVALID_HANDLE_VALUE;
	for(uint32_t attempt = 0; attempt < 16; ++attempt)
	{
		temporary = destination + L".rop-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(++tempSequence) + L".tmp";
		reservation = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_TEMPORARY, nullptr);
		if(reservation != INVALID_HANDLE_VALUE)
			break;
		if(GetLastError() != ERROR_FILE_EXISTS && GetLastError() != ERROR_ALREADY_EXISTS)
		{
			request->win32_error = GetLastError();
			return ROP_EXPORT_FAILED;
		}
	}
	if(reservation == INVALID_HANDLE_VALUE)
	{
		request->win32_error = ERROR_FILE_EXISTS;
		return ROP_EXPORT_FAILED;
	}
	CloseHandle(reservation);

	const auto temporaryPath = mpt::PathString::FromUnicode(temporary);
	if(!doc->SaveFile(temporaryPath, true))
	{
		DeleteFileW(temporary.c_str());
		return ROP_EXPORT_FAILED;
	}
	// No REPLACE_EXISTING flag: a concurrent file creation is rejected safely.
	if(!MoveFileExW(temporary.c_str(), destination.c_str(), MOVEFILE_WRITE_THROUGH))
	{
		request->win32_error = GetLastError();
		DeleteFileW(temporary.c_str());
		return ROP_EXPORT_FAILED;
	}

	WIN32_FILE_ATTRIBUTE_DATA info{};
	if(GetFileAttributesExW(destination.c_str(), GetFileExInfoStandard, &info))
		request->output_bytes = (static_cast<uint64_t>(info.nFileSizeHigh) << 32) | info.nFileSizeLow;
	request->document_modified = doc->IsModified() ? 1u : 0u;
	return ROP_OK;
}


int32_t CommitAtomicEdit(RopAtomicEdit *edit) noexcept
{
	if(!edit || edit->size != sizeof(*edit) || edit->has_notes != 1 || edit->has_message > 1 || edit->allow_shared > 1
		|| !edit->notes.count || edit->notes.count > ROP_PREVIEW_LIMIT
		|| (edit->has_message && (edit->message_bytes >= ROP_EDIT_TEXT_BYTES || edit->message[edit->message_bytes] != '\0')))
		return ROP_INVALID_RANGE;
	if(WriteAccess() != ROP_OK)
		return ROP_DENIED;
	auto *doc = ActiveDocument();
	if(!doc)
		return ROP_NO_DOCUMENT;
	if(edit->pid != GetCurrentProcessId() || edit->document_id != doc->RopId() || edit->revision != doc->RopRevision())
		return ROP_STALE;
	const auto validation = ValidateNotes(&edit->notes);
	if(validation != ROP_OK)
		return validation;
	if(edit->notes.references > 1 && !edit->allow_shared)
		return ROP_DENIED;

	RopEditor editor{};
	editor.size = sizeof(editor);
	if(!CMainFrame::GetMainFrame()->IsWindowEnabled() || ReadEditor(&editor) != ROP_OK || !editor.visible || editor.pattern != edit->notes.pattern)
		return ROP_DENIED;

	std::array<ModCommand *, ROP_PREVIEW_LIMIT> cells{};
	uint32_t top = edit->notes.changes[0].row, bottom = top;
	uint32_t left = edit->notes.changes[0].channel, right = left;
	auto &snd = doc->GetSoundFile();
	for(uint32_t i = 0; i < edit->notes.count; ++i)
	{
		if(!ModCommand::IsNoteOrEmpty(edit->notes.before[i].note))
			return ROP_STALE;
		top = std::min(top, edit->notes.changes[i].row);
		bottom = std::max(bottom, edit->notes.changes[i].row);
		left = std::min(left, edit->notes.changes[i].channel);
		right = std::max(right, edit->notes.changes[i].channel);
		cells[i] = snd.Patterns[edit->notes.pattern].GetpModCommand(
			static_cast<ROWINDEX>(edit->notes.changes[i].row), static_cast<CHANNELINDEX>(edit->notes.changes[i].channel));
	}

	SongMessage preparedMessage;
	std::string expectedMessage;
	if(edit->has_message)
	{
		const auto utf8 = std::string(edit->message, edit->message_bytes);
		const auto unicode = mpt::ToUnicode(mpt::Charset::UTF8, utf8);
		const auto encoded = mpt::ToCharset(snd.GetCharsetInternal(), unicode);
		if(!preparedMessage.SetFormatted(NormalizeMessageLineEndings(encoded), SongMessage::leCRLF))
			preparedMessage = snd.m_songMessage;
		expectedMessage = preparedMessage.GetString();
	}

	if(edit->has_message)
	{
		if(!doc->GetPatternUndo().PrepareUndoWithMessage(static_cast<PATTERNINDEX>(edit->notes.pattern),
			static_cast<CHANNELINDEX>(left), static_cast<ROWINDEX>(top), static_cast<CHANNELINDEX>(right - left + 1),
			static_cast<ROWINDEX>(bottom - top + 1), "ROP Edit Plan"))
			return ROP_UNDO_FAILED;
	} else if(!doc->GetPatternUndo().PrepareUndo(static_cast<PATTERNINDEX>(edit->notes.pattern),
		static_cast<CHANNELINDEX>(left), static_cast<ROWINDEX>(top), static_cast<CHANNELINDEX>(right - left + 1),
		static_cast<ROWINDEX>(bottom - top + 1), "ROP Edit Plan"))
	{
		return ROP_UNDO_FAILED;
	}

	TraceState(TraceKind::WriteBefore, *doc, edit->notes.count);
	{
		CriticalSection cs;
		for(uint32_t i = 0; i < edit->notes.count; ++i)
			cells[i]->note = static_cast<ModCommand::NOTE>(edit->notes.changes[i].to);
		if(edit->has_message)
			snd.m_songMessage = std::move(preparedMessage);
		for(uint32_t i = 0; i < edit->notes.count; ++i)
		{
			const auto &cell = *cells[i];
			edit->after[i] = {cell.note, cell.instr, static_cast<uint8_t>(cell.volcmd), cell.vol,
				static_cast<uint8_t>(cell.command), cell.param};
		}
	}
	bool notesVerified = true;
	for(uint32_t i = 0; i < edit->notes.count; ++i)
		notesVerified &= edit->after[i].note == edit->notes.changes[i].to;
	edit->message_verified = edit->has_message ? (snd.m_songMessage == expectedMessage ? 1u : 0u) : 1u;
	edit->verified = notesVerified && edit->message_verified ? 1u : 0u;
	doc->SetModified();
	edit->result_revision = doc->RopRevision();
	TraceState(TraceKind::WriteApplied, *doc, edit->notes.count);
	doc->UpdateAllViews(nullptr, PatternHint(static_cast<PATTERNINDEX>(edit->notes.pattern)).Data());
	if(edit->has_message)
		doc->UpdateAllViews(nullptr, CommentHint());
	return edit->verified ? ROP_OK : ROP_WRITE_EXCEPTION;
}


int32_t ApplyNotes(RopNoteCommit &batch)
{
	auto &plan = batch.plan;
	if(WriteAccess() != ROP_OK)
		return ROP_DENIED;
	const auto saved = plan;
	const auto status = ValidateNotes(&plan);
	if(status != ROP_OK)
		return status;
	if(saved.references != plan.references)
		return ROP_STALE;
	for(uint32_t i = 0; i < std::min(plan.references, ROP_LOCATION_LIMIT); ++i)
		if(saved.locations[i].sequence != plan.locations[i].sequence || saved.locations[i].order != plan.locations[i].order)
			return ROP_STALE;

	RopEditor editor{};
	editor.size = sizeof(editor);
	if(!CMainFrame::GetMainFrame()->IsWindowEnabled() || ReadEditor(&editor) != ROP_OK || !editor.visible || editor.pattern != plan.pattern)
		return ROP_DENIED;

	auto *doc = ActiveDocument();
	const auto index = static_cast<PATTERNINDEX>(plan.pattern);
	auto &pat = doc->GetSoundFile().Patterns[index];
	uint32_t top = plan.changes[0].row, bottom = top;
	uint32_t left = plan.changes[0].channel, right = left;
	ModCommand *cells[ROP_PREVIEW_LIMIT]{};
	for(uint32_t i = 0; i < plan.count; ++i)
	{
		const auto &c = plan.changes[i];
		if(std::memcmp(&saved.before[i], &plan.before[i], sizeof(RopCellV1)) != 0)
			return ROP_STALE;
		top = std::min(top, c.row);
		bottom = std::max(bottom, c.row);
		left = std::min(left, c.channel);
		right = std::max(right, c.channel);
		cells[i] = pat.GetpModCommand(static_cast<ROWINDEX>(c.row), static_cast<CHANNELINDEX>(c.channel));
	}

	// 撤销快照覆盖最小外接矩形。所有可能失败的分配先完成，再一次性修改音符列。
	TraceState(TraceKind::WriteBefore, *doc, plan.count);
	if(!doc->GetPatternUndo().PrepareUndo(index, static_cast<CHANNELINDEX>(left), static_cast<ROWINDEX>(top),
		static_cast<CHANNELINDEX>(right - left + 1), static_cast<ROWINDEX>(bottom - top + 1), "ROP Batch Notes"))
		return ROP_UNDO_FAILED;
	{
		CriticalSection cs;
		for(uint32_t i = 0; i < plan.count; ++i)
			cells[i]->note = static_cast<ModCommand::NOTE>(plan.changes[i].to);
		for(uint32_t i = 0; i < plan.count; ++i)
		{
			const auto &cell = *cells[i];
			batch.after[i] = {cell.note, cell.instr, static_cast<uint8_t>(cell.volcmd), cell.vol, static_cast<uint8_t>(cell.command), cell.param};
		}
	}
	doc->SetModified();
	batch.revision = doc->RopRevision();
	TraceState(TraceKind::WriteApplied, *doc, plan.count);
	doc->UpdateAllViews(nullptr, PatternHint(index).Data());
	return ROP_OK;
}


int32_t CommitNotes(RopNoteCommit *batch) noexcept
{
	if(!batch || batch->size != sizeof(*batch))
		return ROP_INVALID_RANGE;
	int32_t status;
	try
	{
		status = ApplyNotes(*batch);
	} catch(CException *e)
	{
		e->Delete();
		status = ROP_WRITE_EXCEPTION;
	} catch(...)
	{
		status = ROP_WRITE_EXCEPTION;
	}
	if(status != ROP_OK)
	{
		if(const auto *doc = ActiveDocument())
			TraceState(status == ROP_STALE ? TraceKind::WriteStale : status == ROP_UNDO_FAILED ? TraceKind::WriteUndoFailed
				: status == ROP_WRITE_EXCEPTION ? TraceKind::WriteException : TraceKind::WriteRejected, *doc, status);
	}
	return status;
}


int32_t ReadDebug(RopDebugSample *out);
#include "RopInspection.inc"

const MptEditInitHost g_moduleHost = {
	{{{{{{{sizeof(MptEditInitHost), MPTMOD_ABI_VERSION, nullptr, nullptr, nullptr, nullptr, nullptr}, &g_ropHost}, ReadDebug, ReadEditor},
		ReadOrders},
		PreviewNotes}, WriteAccess, CommitNotes}, InspectProject}, ReadMessage, WriteMessage, CommitAtomicEdit, ExportModuleCopy};


int32 CallQueryInfo(MptModQueryInfoFn fn, MptModInfo *info, bool &crashed)
{
	__try
	{
		return fn(info);
	} __except(EXCEPTION_EXECUTE_HANDLER)
	{
		crashed = true;
		return 0;
	}
}


int32 CallModuleInit(MptModInitFn fn, const MptModHostV1 *host, bool &crashed)
{
	__try
	{
		return fn(host);
	} __except(EXCEPTION_EXECUTE_HANDLER)
	{
		crashed = true;
		return 0;
	}
}


int32 CallModuleEvent(MptModOnEventFn fn, uint32_t event, const void *payload)
{
	__try
	{
		return fn(event, payload);
	} __except(EXCEPTION_EXECUTE_HANDLER)
	{
		return 0;
	}
}


int32_t ReadDebug(RopDebugSample *out)
{
	if(!out || out->size != sizeof(*out))
		return ROP_INVALID_RANGE;
	*out = {};
	out->size = sizeof(*out);
	auto *frame = CMainFrame::GetMainFrame();
	if(!frame || !frame->GetSafeHwnd())
		return ROP_DEBUG_UNAVAILABLE;
	const auto *doc = ActiveDocument();
	out->documents = static_cast<uint32_t>(theApp.GetOpenDocumentCount());
	out->active = doc != nullptr;
	out->modified = doc && doc->IsModified();
	out->playing = frame->IsPlaying();
	out->playing_active = doc && frame->GetModPlaying() == doc;
	MptModOnEventFn provider = nullptr;
	for(const auto &mod : GetState().modules)
	{
		if(mod.type != ModuleType::Native)
			continue;
		++out->modules;
		out->enabled += mod.enabled ? 1u : 0u;
		out->loaded += mod.hModule ? 1u : 0u;
		out->failed += !mod.error.empty() ? 1u : 0u;
		out->warnings += !mod.warning.empty() ? 1u : 0u;
		if(mod.hModule && mod.id == U_("ai-debug"))
			provider = mod.onEvent;
	}
	return provider && CallModuleEvent(provider, MPTMOD_EVENT_DEBUG_SAMPLE, out) ? ROP_OK : ROP_DEBUG_UNAVAILABLE;
}


void CallModuleShutdown(MptModShutdownFn fn)
{
	__try
	{
		fn();
	} __except(EXCEPTION_EXECUTE_HANDLER)
	{
	}
}


bool VersionInRange(const wchar_t *minText, const wchar_t *maxText)
{
	const Version current = Version::Current();
	if(minText != nullptr && minText[0] != L'\0')
	{
		const Version minimum = Version::Parse(minText);
		if(minimum && current < minimum)
		{
			return false;
		}
	}
	if(maxText != nullptr && maxText[0] != L'\0')
	{
		const Version maximum = Version::Parse(maxText);
		if(maximum && current > maximum)
		{
			return false;
		}
	}
	return true;
}


void UnloadNativeModules(State &state)
{
	for(ModuleInfo &module : state.modules)
	{
		if(module.hModule == nullptr)
		{
			continue;
		}
		HMODULE hModule = static_cast<HMODULE>(module.hModule);
		if(auto shutdown = reinterpret_cast<MptModShutdownFn>(::GetProcAddress(hModule, "MptModShutdown")))
		{
			CallModuleShutdown(shutdown);
		}
		FreeLibraryGuarded(hModule);
		module.hModule = nullptr;
		module.onEvent = nullptr;
	}
}


void LoadNativeModules(State &state)
{
	if(state.safeMode)
	{
		return;
	}

	for(ModuleInfo &module : state.modules)
	{
		if(module.type != ModuleType::Native || !module.enabled || !module.error.empty())
		{
			continue;
		}
		if(!FileExists(module.dllPath))
		{
			module.error = U_("Dll not found: ") + module.dllPath.GetFilename().ToUnicode();
			continue;
		}
		bool crashed = false;
		HMODULE hModule = LoadLibraryGuarded(module.dllPath.AsNative().c_str(), crashed);
		if(crashed)
		{
			module.error = U_("Dll crashed while loading.");
			continue;
		}
		if(hModule == nullptr)
		{
			module.error = U_("Dll could not be loaded.");
			continue;
		}
		auto queryInfo = reinterpret_cast<MptModQueryInfoFn>(::GetProcAddress(hModule, "MptModQueryInfo"));
		auto init = reinterpret_cast<MptModInitFn>(::GetProcAddress(hModule, "MptModInit"));
		auto onEvent = reinterpret_cast<MptModOnEventFn>(::GetProcAddress(hModule, "MptModOnEvent"));
		if(queryInfo == nullptr || init == nullptr || onEvent == nullptr)
		{
			module.error = U_("Dll is missing required exports.");
			FreeLibraryGuarded(hModule);
			continue;
		}
		MptModInfo info = {};
		info.size = sizeof(info);
		crashed = false;
		const int32 infoResult = CallQueryInfo(queryInfo, &info, crashed);
		if(crashed || infoResult == 0 || info.abi_version != MPTMOD_ABI_VERSION)
		{
			module.error = U_("Module ABI version mismatch.");
		} else if(!VersionInRange(info.exe_min, info.exe_max))
		{
			module.error = U_("Module does not support this OpenMPT version.");
		} else
		{
			const int32 initResult = CallModuleInit(init, reinterpret_cast<const MptModHostV1 *>(&g_moduleHost), crashed);
			if(crashed || initResult == 0)
			{
				module.error = U_("Module initialization failed.");
			}
		}
		if(!module.error.empty())
		{
			FreeLibraryGuarded(hModule);
			continue;
		}
		module.hModule = hModule;
		module.onEvent = onEvent;
		if(info.id != nullptr)
		{
			module.id = info.id;
		}
		if(info.name != nullptr)
		{
			module.name = info.name;
		}
		if(info.version != nullptr)
		{
			module.version = info.version;
		}
	}
}

}	// namespace


void Scan(const mpt::PathString &baseDirectory)
{
	State &state = GetState();
	if(state.nativeStarted)
		return;
	// Safe mode and the boot flag are decisions of the current launch and must
	// survive the two scans performed during startup.
	const bool safeMode = state.safeMode;
	const SafeModeReason safeModeReason = state.safeModeReason;
	const mpt::PathString bootFile = state.bootFile;
	state = State();
	state.safeMode = safeMode;
	state.safeModeReason = safeModeReason;
	state.bootFile = bootFile;
	state.modulesDirectory = baseDirectory.WithTrailingSlash() + P_("Mod") + P_("\\");

	WIN32_FIND_DATAW findData;
	HANDLE find = ::FindFirstFileW((state.modulesDirectory + P_("*")).AsNative().c_str(), &findData);
	if(find == INVALID_HANDLE_VALUE)
	{
		return;
	}

	do
	{
		if(!(findData.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
		{
			continue;
		}
		if(wcscmp(findData.cFileName, L".") == 0 || wcscmp(findData.cFileName, L"..") == 0)
		{
			continue;
		}
		ModuleInfo info;
		info.directory = state.modulesDirectory + mpt::PathString::FromNative(std::wstring(findData.cFileName));
		if(!FileExists(info.directory.WithTrailingSlash() + P_("mod.ini")))
		{
			continue;
		}
		ReadModule(info);
		state.modules.push_back(info);
	} while(::FindNextFileW(find, &findData) != FALSE);
	::FindClose(find);

	// Bind resources from the first enabled module that provides them. Later
	// providers are recorded as a conflict so that "模组管理" can point out
	// which module actually wins, instead of silently ignoring the other one.
	if(!state.safeMode)
	{
		mpt::ustring languageOwner, helpOwner, splashOwner, fontOwner;
		for(ModuleInfo &module : state.modules)
		{
			if(!module.enabled || !module.error.empty())
			{
				continue;
			}
			const mpt::ustring displayName = module.name.empty() ? module.id : module.name;
			const auto conflict = [&module](const mpt::ustring &owner, const mpt::ustring &kind)
			{
				if(!module.warning.empty())
				{
					module.warning += U_("；");
				}
				module.warning += U_("与「") + owner + U_("」重复提供") + kind + U_("，本模组该项未生效");
			};
			if(!module.languageDLL.empty())
			{
				if(state.languageDLL.empty())
				{
					state.languageDLL = module.languageDLL;
					languageOwner = displayName;
				} else
				{
					conflict(languageOwner, U_("语言包"));
				}
			}
			if(!module.helpFile.empty())
			{
				if(state.helpFile.empty())
				{
					state.helpFile = module.helpFile;
					helpOwner = displayName;
				} else
				{
					conflict(helpOwner, U_("帮助手册"));
				}
			}
			if(!module.splashImage.empty())
			{
				if(state.splashImage.empty())
				{
					state.splashImage = module.splashImage;
					splashOwner = displayName;
				} else
				{
					conflict(splashOwner, U_("启动画面"));
				}
			}
			if(!module.fontName.empty())
			{
				if(state.fontName.empty())
				{
					state.fontName = module.fontName;
					fontOwner = displayName;
				} else
				{
					conflict(fontOwner, U_("界面字体"));
				}
			}
		}
	}

}


void Trace(TraceKind kind, uint64_t documentId, uint32_t detail) noexcept
{
	if(!traceProvider)
		return;
	TraceSnapshot event{};
	event.size = sizeof(event);
	event.kind = kind;
	event.documentId = documentId;
	event.detail = detail;
	CallModuleEvent(traceProvider, MPTMOD_EVENT_DEBUG_TRACE, &event);
}


void TraceState(TraceKind kind, const CModDoc &doc, uint32_t detail) noexcept
{
	if(!traceProvider)
		return;
	const auto &snd = doc.GetSoundFile();
	const TraceSnapshot event{sizeof(TraceSnapshot), kind, doc.RopId(), doc.RopRevision(),
		doc.IsModified() ? 1u : 0u, snd.GetNumChannels(), snd.Patterns.GetNumPatterns(),
		snd.GetNumSamples(), snd.GetNumInstruments(), detail, 1};
	CallModuleEvent(traceProvider, MPTMOD_EVENT_DEBUG_TRACE, &event);
}


void StartNativeModules()
{
	State &state = GetState();
	if(state.nativeStarted || state.safeMode)
		return;
	state.nativeStarted = true;
	const auto length = GetEnvironmentVariableW(L"OPENMPT_ROP_WRITE_FILE", writePath, static_cast<DWORD>(std::size(writePath)));
	if(!length || length >= std::size(writePath))
		writePath[0] = 0;
	SetEnvironmentVariableW(L"OPENMPT_ROP_WRITE_FILE", nullptr);
	LoadNativeModules(state);
	for(const auto &mod : state.modules)
		if(mod.hModule && mod.id == U_("ai-debug"))
			traceProvider = mod.onEvent;
	Trace(TraceKind::Start);
}


void ShutdownNativeModules()
{
	State &state = GetState();
	if(!state.nativeStarted)
		return;
	Trace(TraceKind::Stop);
	traceProvider = nullptr;
	state.nativeStarted = false;
	writePath[0] = 0;
	UnloadNativeModules(state);
}


const std::vector<ModuleInfo> &GetModules()
{
	return GetState().modules;
}

const mpt::PathString &GetModulesDirectory()
{
	return GetState().modulesDirectory;
}

const mpt::PathString &GetLanguageDLL()
{
	return GetState().languageDLL;
}

const mpt::PathString &GetHelpFile()
{
	return GetState().helpFile;
}

const mpt::PathString &GetSplashImage()
{
	return GetState().splashImage;
}

const mpt::ustring &GetFontName()
{
	return GetState().fontName;
}


void BeginBoot(const mpt::PathString &baseDirectory, bool userRequested)
{
	State &state = GetState();
	state.bootFile = baseDirectory.WithTrailingSlash() + P_("mod") + P_("\\.lastboot");
	const bool previousBootFailed = ReadBootFlag(state.bootFile);
	state.safeMode = userRequested || previousBootFailed;
	if(userRequested)
	{
		state.safeModeReason = SafeModeReason::UserRequest;
	} else if(previousBootFailed)
	{
		state.safeModeReason = SafeModeReason::PreviousBootFailed;
	} else
	{
		state.safeModeReason = SafeModeReason::None;
	}
	WriteBootFlag(state.bootFile, "starting");
}


void EndBoot()
{
	WriteBootFlag(GetState().bootFile, "ok");
}


bool IsSafeMode()
{
	return GetState().safeMode;
}


SafeModeReason GetSafeModeReason()
{
	return GetState().safeModeReason;
}


HMODULE LoadLibraryIsolated(const mpt::PathString &path)
{
	const std::wstring nativePath = path.AsNative();
	bool crashed = false;
	return LoadLibraryGuarded(nativePath.c_str(), crashed);
}

bool DispatchDragEvent(uint32_t event, MptModDragEvent &ev)
{
	State &state = GetState();
	for(const ModuleInfo &module : state.modules)
	{
		if(!module.enabled || !module.error.empty() || module.hModule == nullptr || module.onEvent == nullptr)
		{
			continue;
		}
		const int32 result = CallModuleEvent(module.onEvent, event, &ev);
		if(result != 0)
		{
			return true;
		}
	}
	return false;
}

bool DispatchPayloadEvent(uint32_t event, MptModPayloadEvent &ev)
{
	State &state = GetState();
	for(const ModuleInfo &module : state.modules)
	{
		if(!module.enabled || !module.error.empty() || module.hModule == nullptr || module.onEvent == nullptr)
		{
			continue;
		}
		const int32 result = CallModuleEvent(module.onEvent, event, &ev);
		if(result != 0)
		{
			return true;
		}
	}
	return false;
}


uint32_t DispatchMenuQuery(MptModMenuEvent &ev)
{
	if(ev.commands == nullptr || ev.num_commands == 0)
	{
		ev.num_commands = 0;
		return 0;
	}
	State &state = GetState();
	uint32_t total = 0;
	const uint32_t capacity = std::min(ev.num_commands, MPTMOD_MENU_MAX_COMMANDS);
	for(const ModuleInfo &module : state.modules)
	{
		if(!module.enabled || !module.error.empty() || module.hModule == nullptr || module.onEvent == nullptr)
		{
			continue;
		}
		if(total >= capacity)
		{
			break;
		}
		MptModMenuEvent moduleEvent = ev;
		moduleEvent.commands = ev.commands + total;
		moduleEvent.num_commands = capacity - total;
		const int32 result = CallModuleEvent(module.onEvent, MPTMOD_EVENT_MENU_QUERY, &moduleEvent);
		if(result > 0)
		{
			const uint32_t returned = std::min<uint32_t>(moduleEvent.num_commands, capacity - total);
			total += std::min<uint32_t>(static_cast<uint32_t>(result), returned);
		}
	}
	ev.num_commands = total;
	return total;
}


bool DispatchMenuCommand(MptModMenuEvent &ev)
{
	State &state = GetState();
	for(const ModuleInfo &module : state.modules)
	{
		if(!module.enabled || !module.error.empty() || module.hModule == nullptr || module.onEvent == nullptr)
		{
			continue;
		}
		const int32 result = CallModuleEvent(module.onEvent, MPTMOD_EVENT_MENU_COMMAND, &ev);
		if(result != 0)
		{
			return true;
		}
	}
	return false;
}

}	// namespace ModuleHost

OPENMPT_NAMESPACE_END
