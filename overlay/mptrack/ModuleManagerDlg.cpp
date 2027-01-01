/*
 * ModuleManagerDlg.cpp
 * --------------------
 * Purpose: Module management UI (list, enable/disable, import, remove).
 * Notes  : The dialog and its controls are created at runtime, so no dialog
 *          resource needs to exist in the language satellite DLL.
 * Authors: OpenMPT Devs
 * The OpenMPT source code is released under the BSD license. Read LICENSE for more details.
 */


#include "stdafx.h"
#include "ModuleManagerDlg.h"
#include "Localization.h"

#include <shlobj.h>
#include <shellapi.h>
#include <objbase.h>

#include <algorithm>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "ole32.lib")


OPENMPT_NAMESPACE_BEGIN

namespace
{

enum : UINT
{
	IDC_MODULE_LIST = 2201,
	IDC_MODULE_TOGGLE,
	IDC_MODULE_REMOVE,
	IDC_MODULE_IMPORT,
	IDC_MODULE_OPENDIR,
	IDC_MODULE_CLOSE,
	IDC_MODULE_HINT,
	IDC_MODULE_DETAIL,
};

CString C(const mpt::ustring &text)
{
	return CString(text.c_str());
}

mpt::ustring Trim(const mpt::ustring &text)
{
	const auto first = text.find_first_not_of(L" \t\r\n");
	if(first == mpt::ustring::npos)
		return {};
	const auto last = text.find_last_not_of(L" \t\r\n");
	return text.substr(first, last - first + 1);
}

mpt::ustring AsciiUpper(const mpt::ustring &text)
{
	mpt::ustring result = text;
	for(auto &c : result)
	{
		if(c >= L'a' && c <= L'z')
			c = static_cast<mpt::ustring::value_type>(c - L'a' + L'A');
	}
	return result;
}

bool ReadBytes(const mpt::PathString &path, std::string &bytes)
{
	std::ifstream file(path.AsNative().c_str(), std::ios::binary);
	if(!file)
		return false;
	bytes.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
	return true;
}

bool WriteBytes(const mpt::PathString &path, const std::string &bytes)
{
	std::ofstream file(path.AsNative().c_str(), std::ios::binary | std::ios::trunc);
	if(!file)
		return false;
	file.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
	return file.good();
}

bool LoadManifest(const mpt::PathString &directory, std::vector<mpt::ustring> &lines, bool &utf16, bool &utf8BOM, bool &crlf, mpt::ustring &error)
{
	const mpt::PathString file = directory.WithTrailingSlash() + P_("mod.ini");
	std::string bytes;
	if(!ReadBytes(file, bytes))
	{
		error = TrU(L"mod.ini could not be read.");
		return false;
	}

	utf16 = utf8BOM = false;
	mpt::ustring text;
	if(bytes.size() >= 2 && static_cast<uint8>(bytes[0]) == 0xFF && static_cast<uint8>(bytes[1]) == 0xFE)
	{
		utf16 = true;
		std::wstring wide;
		wide.reserve((bytes.size() - 2) / 2);
		for(std::size_t i = 2; i + 1 < bytes.size(); i += 2)
		{
			wide.push_back(static_cast<wchar_t>(static_cast<uint8>(bytes[i]) | (static_cast<uint8>(bytes[i + 1]) << 8)));
		}
		text = std::move(wide);
	} else if(bytes.size() >= 3 && static_cast<uint8>(bytes[0]) == 0xEF && static_cast<uint8>(bytes[1]) == 0xBB && static_cast<uint8>(bytes[2]) == 0xBF)
	{
		utf8BOM = true;
		text = mpt::ToUnicode(mpt::Charset::UTF8, bytes.substr(3));
	} else
	{
		text = mpt::ToUnicode(mpt::Charset::UTF8, bytes);
	}

	crlf = text.find(L"\r\n") != mpt::ustring::npos;
	lines.clear();
	std::size_t start = 0;
	while(start < text.size())
	{
		std::size_t end = text.find(L'\n', start);
		if(end == mpt::ustring::npos)
			end = text.size();
		mpt::ustring line = text.substr(start, end - start);
		if(!line.empty() && line.back() == L'\r')
			line.pop_back();
		lines.push_back(line);
		start = end + 1;
	}
	return true;
}

bool SaveManifest(const mpt::PathString &directory, const std::vector<mpt::ustring> &lines, bool utf16, bool utf8BOM, bool crlf, mpt::ustring &error)
{
	mpt::ustring joined;
	for(std::size_t i = 0; i < lines.size(); i++)
	{
		if(i != 0)
			joined += crlf ? L"\r\n" : L"\n";
		joined += lines[i];
	}
	joined += crlf ? L"\r\n" : L"\n";

	std::string out;
	if(utf16)
	{
		out.push_back(static_cast<char>(0xFF));
		out.push_back(static_cast<char>(0xFE));
		for(const wchar_t c : joined)
		{
			out.push_back(static_cast<char>(static_cast<uint16>(c) & 0xFF));
			out.push_back(static_cast<char>(static_cast<uint16>(c) >> 8));
		}
	} else
	{
		if(utf8BOM)
		{
			out.push_back(static_cast<char>(0xEF));
			out.push_back(static_cast<char>(0xBB));
			out.push_back(static_cast<char>(0xBF));
		}
		out += mpt::ToCharset(mpt::Charset::UTF8, joined);
	}
	const mpt::PathString file = directory.WithTrailingSlash() + P_("mod.ini");
	if(!WriteBytes(file, out))
	{
		error = TrU(L"mod.ini could not be written.");
		return false;
	}
	return true;
}

bool FindEnabled(const std::vector<mpt::ustring> &lines, bool &enabled)
{
	bool inModule = false;
	for(const auto &rawLine : lines)
	{
		const mpt::ustring line = Trim(rawLine);
		if(!line.empty() && line.front() == L'[' && line.back() == L']')
		{
			inModule = (AsciiUpper(line) == L"[MODULE]");
			continue;
		}
		if(!inModule || line.empty() || line[0] == L';' || line[0] == L'#')
			continue;
		const auto eq = line.find(L'=');
		if(eq == mpt::ustring::npos)
			continue;
		if(AsciiUpper(Trim(line.substr(0, eq))) == L"ENABLED")
		{
			enabled = Trim(line.substr(eq + 1)) != L"0";
			return true;
		}
	}
	return false;
}

bool ReadManifestEnabled(const mpt::PathString &directory, bool &enabled)
{
	std::vector<mpt::ustring> lines;
	bool utf16 = false, utf8BOM = false, crlf = false;
	mpt::ustring error;
	if(!LoadManifest(directory, lines, utf16, utf8BOM, crlf, error))
		return false;
	return FindEnabled(lines, enabled);
}

bool SetManifestEnabled(const mpt::PathString &directory, bool enabled, mpt::ustring &error)
{
	std::vector<mpt::ustring> lines;
	bool utf16 = false, utf8BOM = false, crlf = false;
	if(!LoadManifest(directory, lines, utf16, utf8BOM, crlf, error))
		return false;

	bool inModule = false, replaced = false;
	std::size_t moduleHeader = mpt::ustring::npos, insertAt = mpt::ustring::npos;
	for(std::size_t i = 0; i < lines.size(); i++)
	{
		const mpt::ustring line = Trim(lines[i]);
		if(!line.empty() && line.front() == L'[' && line.back() == L']')
		{
			inModule = (AsciiUpper(line) == L"[MODULE]");
			if(inModule)
			{
				moduleHeader = i;
				insertAt = i + 1;
			}
			continue;
		}
		if(!inModule || replaced || line.empty() || line[0] == L';' || line[0] == L'#')
			continue;
		const auto eq = line.find(L'=');
		if(eq == mpt::ustring::npos)
			continue;
		if(AsciiUpper(Trim(line.substr(0, eq))) == L"ENABLED")
		{
			lines[i] = enabled ? L"Enabled=1" : L"Enabled=0";
			replaced = true;
		}
	}
	if(!replaced)
	{
		if(moduleHeader == mpt::ustring::npos)
		{
			lines.push_back(L"[Module]");
			lines.push_back(enabled ? L"Enabled=1" : L"Enabled=0");
		} else
		{
			lines.insert(lines.begin() + static_cast<std::ptrdiff_t>(insertAt), enabled ? L"Enabled=1" : L"Enabled=0");
		}
	}

	return SaveManifest(directory, lines, utf16, utf8BOM, crlf, error);
}

bool DirectoryExists(const mpt::PathString &path)
{
	const DWORD attributes = ::GetFileAttributesW(path.AsNative().c_str());
	return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY);
}

bool FileExists(const mpt::PathString &path)
{
	return ::GetFileAttributesW(path.AsNative().c_str()) != INVALID_FILE_ATTRIBUTES;
}

std::vector<BYTE> MakeDialogTemplate()
{
	std::vector<BYTE> bytes;
	const auto align = [&bytes]()
	{
		while(bytes.size() % 4 != 0)
			bytes.push_back(0);
	};
	const auto put16 = [&bytes](WORD value)
	{
		bytes.push_back(static_cast<BYTE>(value & 0xFF));
		bytes.push_back(static_cast<BYTE>(value >> 8));
	};
	const auto put32 = [&bytes](DWORD value)
	{
		for(int i = 0; i < 4; i++)
			bytes.push_back(static_cast<BYTE>((value >> (8 * i)) & 0xFF));
	};
	const auto putString = [&put16](const wchar_t *text)
	{
		while(*text != L'\0')
			put16(static_cast<WORD>(*text++));
		put16(0);
	};

	align();
	put32(WS_POPUP | WS_CAPTION | WS_SYSMENU | DS_MODALFRAME | DS_SETFONT);
	put32(WS_EX_DLGMODALFRAME);
	put16(0);	// no controls: everything is created in OnInitDialog
	put16(0);
	put16(0);
	put16(430);
	put16(300);
	put16(0);	// no menu
	put16(0);	// default dialog class
	const std::wstring title = TrU(L"Module Manager");
	putString(title.c_str());
	put16(9);	// font size
	const mpt::ustring fontName = ModuleHost::GetFontName();
	putString(fontName.empty() ? L"MS Shell Dlg" : fontName.c_str());
	return bytes;
}

}  // namespace


INT_PTR CModuleManagerDlg::Show(CWnd *parent)
{
	std::vector<BYTE> dialogTemplate = MakeDialogTemplate();
	if(!InitModalIndirect(reinterpret_cast<LPCDLGTEMPLATE>(dialogTemplate.data()), parent))
		return -1;
	return DoModal();
}


BOOL CModuleManagerDlg::OnInitDialog()
{
	CDialog::OnInitDialog();

	CRect client;
	GetClientRect(&client);
	const int margin = 10;
	const int buttonWidth = 130;
	const int gap = 8;
	const int buttonHeight = 26;
	const int hintHeight = 18;
	const int listWidth = client.Width() - 2 * margin - buttonWidth - gap;
	const int listHeight = client.Height() - margin - 24 - (2 * hintHeight + 12) - margin;

	m_list.Create(WS_CHILD | WS_VISIBLE | WS_BORDER | WS_TABSTOP | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS,
	              CRect(margin, margin + 24, margin + listWidth, margin + 24 + listHeight), this, IDC_MODULE_LIST);
	m_list.SetExtendedStyle(LVS_EX_FULLROWSELECT | LVS_EX_LABELTIP);
	m_list.InsertColumn(0, Tr(L"Status"), LVCFMT_LEFT, 170);
	m_list.InsertColumn(1, Tr(L"Name"), LVCFMT_LEFT, 150);
	m_list.InsertColumn(2, Tr(L"Version"), LVCFMT_LEFT, 55);
	m_list.InsertColumn(3, Tr(L"Type"), LVCFMT_LEFT, 85);
	m_list.InsertColumn(4, Tr(L"Path"), LVCFMT_LEFT, 260);

	const int x = client.Width() - margin - buttonWidth;
	int y = margin + 24;
	m_toggle.Create(Tr(L"Disable"), WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, CRect(x, y, x + buttonWidth, y + buttonHeight), this, IDC_MODULE_TOGGLE);
	y += buttonHeight + gap;
	m_remove.Create(Tr(L"Remove..."), WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, CRect(x, y, x + buttonWidth, y + buttonHeight), this, IDC_MODULE_REMOVE);
	y += buttonHeight + gap * 2;
	m_import.Create(Tr(L"Import Module..."), WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, CRect(x, y, x + buttonWidth, y + buttonHeight), this, IDC_MODULE_IMPORT);
	y += buttonHeight + gap;
	m_openDir.Create(Tr(L"Open Modules Folder"), WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, CRect(x, y, x + buttonWidth, y + buttonHeight), this, IDC_MODULE_OPENDIR);
	m_close.Create(Tr(L"Close"), WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON, CRect(x, client.Height() - margin - buttonHeight, x + buttonWidth, client.Height() - margin), this, IDC_MODULE_CLOSE);

	const int hintY = client.Height() - margin - 2 * hintHeight - 4;
	m_hint.Create(Tr(L"Modules are loaded at startup: enabling, disabling, importing and removing take effect after the next OpenMPT restart."),
	              WS_CHILD | WS_VISIBLE | SS_LEFT | SS_NOPREFIX, CRect(margin, hintY, margin + listWidth, hintY + hintHeight), this, IDC_MODULE_HINT);
	m_detail.Create(L"", WS_CHILD | WS_VISIBLE | SS_LEFT | SS_NOPREFIX, CRect(margin, hintY + hintHeight, margin + listWidth, hintY + 2 * hintHeight), this, IDC_MODULE_DETAIL);

	if(CFont *font = GetFont())
	{
		m_list.SetFont(font);
		m_toggle.SetFont(font);
		m_remove.SetFont(font);
		m_import.SetFont(font);
		m_openDir.SetFont(font);
		m_close.SetFont(font);
		m_hint.SetFont(font);
		m_detail.SetFont(font);
	}

	if(ModuleHost::IsSafeMode())
	{
		CString text = Tr(L"Safe Mode: no modules were loaded for this launch (");
		text += (ModuleHost::GetSafeModeReason() == ModuleHost::SafeModeReason::PreviousBootFailed) ? Tr(L"the previous launch did not finish") : Tr(L"requested manually");
		text += Tr(L"). Modules are restored after a normal exit and restart.");
		m_hint.SetWindowText(text);
	}

	ReloadList();
	UpdateButtons();
	return TRUE;
}


void CModuleManagerDlg::OnCancel()
{
	CDialog::OnCancel();
}


void CModuleManagerDlg::ReloadList()
{
	mpt::ustring keepId;
	if(const int selected = SelectedRow(); selected >= 0)
		keepId = m_rows[static_cast<std::size_t>(selected)].id;

	m_list.DeleteAllItems();
	m_rows.clear();

	for(const auto &module : ModuleHost::GetModules())
	{
		if(m_removed.count(module.id) != 0)
			continue;
		Row row = BuildRow(module);
		if(const auto it = m_pendingEnabled.find(module.id); it != m_pendingEnabled.end())
		{
			row.enabled = it->second;
			row.pending = it->second != module.enabled;
			if(row.pending)
				row.state = it->second ? TrU(L"Enabled (pending restart)") : TrU(L"Disabled (pending restart)");
			else if(module.error.empty())
				row.state = it->second ? TrU(L"Enabled") : TrU(L"Disabled");
		}
		m_rows.push_back(std::move(row));
	}
	for(const auto &row : m_pendingImports)
		m_rows.push_back(row);

	for(std::size_t i = 0; i < m_rows.size(); i++)
	{
		const Row &row = m_rows[i];
		const int item = m_list.InsertItem(static_cast<int>(i), C(row.state));
		m_list.SetItemText(item, 1, C(row.name));
		m_list.SetItemText(item, 2, C(row.version));
		m_list.SetItemText(item, 3, C(row.type));
		m_list.SetItemText(item, 4, C(row.path));
		m_list.SetItemData(item, static_cast<DWORD_PTR>(i));
	}

	if(!keepId.empty())
	{
		for(std::size_t i = 0; i < m_rows.size(); i++)
		{
			if(m_rows[i].id == keepId)
			{
				m_list.SetItemState(static_cast<int>(i), LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
				break;
			}
		}
	}
}


CModuleManagerDlg::Row CModuleManagerDlg::BuildRow(const ModuleHost::ModuleInfo &module) const
{
	Row row;
	row.id = module.id;
	row.name = module.name.empty() ? module.id : module.name;
	row.version = module.version;
	row.type = (module.type == ModuleHost::ModuleType::Native) ? TrU(L"Feature module") : TrU(L"Resource module");
	row.path = module.directory.ToUnicode();
	row.enabled = module.enabled;
	row.loaded = module.hModule != nullptr;
	ReadManifestEnabled(module.directory, row.enabled);
	if(!module.error.empty())
	{
		row.state = TrU(L"Error");
		row.detail = module.error;
	} else if(!module.warning.empty())
	{
		row.state = row.enabled ? TrU(L"Enabled (resource conflict)") : TrU(L"Disabled (resource conflict)");
		row.detail = module.warning;
	} else
	{
		row.state = row.enabled ? TrU(L"Enabled") : TrU(L"Disabled");
		row.detail = module.description;
	}
	return row;
}


int CModuleManagerDlg::SelectedRow() const
{
	const int item = m_list.GetNextItem(-1, LVNI_SELECTED);
	if(item < 0)
		return -1;
	const auto index = static_cast<std::size_t>(m_list.GetItemData(item));
	return index < m_rows.size() ? static_cast<int>(index) : -1;
}


void CModuleManagerDlg::UpdateButtons()
{
	const int index = SelectedRow();
	const bool hasSelection = index >= 0;
	m_toggle.EnableWindow(hasSelection);
	m_remove.EnableWindow(hasSelection);
	if(!hasSelection)
	{
		m_toggle.SetWindowText(Tr(L"Disable"));
		m_detail.SetWindowText(L"");
		return;
	}
	const Row &row = m_rows[static_cast<std::size_t>(index)];
	m_toggle.SetWindowText(row.enabled ? Tr(L"Disable") : Tr(L"Enable"));
	m_detail.SetWindowText(C(row.detail));
}


void CModuleManagerDlg::OnListItemChanged(NMHDR *pNMHDR, LRESULT *pResult)
{
	const auto *notification = reinterpret_cast<LPNMLISTVIEW>(pNMHDR);
	if((notification->uChanged & LVIF_STATE) != 0)
		UpdateButtons();
	*pResult = 0;
}


void CModuleManagerDlg::OnToggleModule()
{
	const int index = SelectedRow();
	if(index < 0)
		return;
	const Row row = m_rows[static_cast<std::size_t>(index)];
	const bool enabled = !row.enabled;
	mpt::ustring error;
	if(!SetManifestEnabled(mpt::PathString::FromUnicode(row.path), enabled, error))
	{
		MessageBox(C(error), Tr(L"Module Manager"), MB_ICONERROR);
		return;
	}
	m_pendingEnabled[row.id] = enabled;
	bool pendingImport = false;
	for(auto &imported : m_pendingImports)
	{
		if(imported.id == row.id)
		{
			imported.enabled = enabled;
			imported.state = enabled ? TrU(L"Imported (pending restart)") : TrU(L"Imported (disabled, pending restart)");
			pendingImport = true;
		}
	}
	if(pendingImport)
		m_pendingEnabled.erase(row.id);
	ReloadList();
	UpdateButtons();
}


void CModuleManagerDlg::OnRemoveModule()
{
	const int index = SelectedRow();
	if(index < 0)
		return;
	const Row row = m_rows[static_cast<std::size_t>(index)];
	if(row.loaded)
	{
		MessageBox(Tr(L"This feature module is already loaded in memory and cannot be removed while OpenMPT is running.\n"
		              L"Close OpenMPT first, then delete the corresponding folder in the Mod directory (or disable it and remove it after a restart)."),
		           Tr(L"Remove Module"), MB_ICONINFORMATION);
		return;
	}

	if(MessageBox(C(TrFormat(L"Really remove module \"{}\"?\nThe module folder will be moved to the Recycle Bin; it takes effect after OpenMPT restarts.", row.name)),
	              Tr(L"Remove Module"), MB_YESNO | MB_ICONWARNING) != IDYES)
		return;

	std::wstring path = row.path;
	path.push_back(L'\0');
	SHFILEOPSTRUCTW op{};
	op.wFunc = FO_DELETE;
	op.pFrom = path.c_str();
	op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI;
	if(::SHFileOperationW(&op) != 0 || op.fAnyOperationsAborted)
	{
		MessageBox(Tr(L"The module folder could not be removed because it may be in use."), Tr(L"Remove Module"), MB_ICONERROR);
		return;
	}
	m_pendingEnabled.erase(row.id);
	m_removed.insert(row.id);
	m_pendingImports.erase(std::remove_if(m_pendingImports.begin(), m_pendingImports.end(),
	                                      [&row](const Row &imported) { return imported.id == row.id; }),
	                       m_pendingImports.end());
	ReloadList();
	UpdateButtons();
}


void CModuleManagerDlg::OnImportModule()
{
	wchar_t selected[MAX_PATH] = {};
	BROWSEINFOW info{};
	info.hwndOwner = m_hWnd;
	const CString browseTitle = Tr(L"Select the module folder to import (it must contain mod.ini)");
	info.lpszTitle = browseTitle;
	info.ulFlags = BIF_RETURNONLYFSDIRS | BIF_EDITBOX;
	PIDLIST_ABSOLUTE idList = ::SHBrowseForFolderW(&info);
	if(idList == nullptr)
		return;
	const BOOL ok = ::SHGetPathFromIDListW(idList, selected);
	::CoTaskMemFree(idList);
	if(!ok)
		return;

	const mpt::PathString source = mpt::PathString::FromNative(std::wstring(selected));
	const mpt::PathString manifest = source.WithTrailingSlash() + P_("mod.ini");
	if(!FileExists(manifest))
	{
		MessageBox(Tr(L"The selected folder does not contain mod.ini and is not a valid module."), Tr(L"Import Module"), MB_ICONERROR);
		return;
	}

	const mpt::PathString destination = ModuleHost::GetModulesDirectory().WithTrailingSlash() + mpt::PathString::FromUnicode(source.GetFilename().ToUnicode());
	if(DirectoryExists(destination) || FileExists(destination))
	{
		MessageBox(C(TrU(L"A module folder with the same name already exists:\n") + destination.ToUnicode()), Tr(L"Import Module"), MB_ICONERROR);
		return;
	}

	std::wstring from = source.AsNative();
	from.push_back(L'\0');
	std::wstring to = destination.AsNative();
	to.push_back(L'\0');
	SHFILEOPSTRUCTW op{};
	op.wFunc = FO_COPY;
	op.pFrom = from.c_str();
	op.pTo = to.c_str();
	op.fFlags = FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI;
	if(::SHFileOperationW(&op) != 0 || op.fAnyOperationsAborted)
	{
		MessageBox(Tr(L"The module folder could not be copied to the Mod directory."), Tr(L"Import Module"), MB_ICONERROR);
		return;
	}

	Row row;
	row.id = source.GetFilename().ToUnicode();
	row.name = row.id;
	row.version = L"-";
	row.type = TrU(L"Pending load");
	row.state = TrU(L"Imported (pending restart)");
	row.path = destination.ToUnicode();
	row.pending = true;
	m_pendingImports.push_back(row);
	ReloadList();
}


void CModuleManagerDlg::OnOpenModuleDirectory()
{
	const mpt::PathString &directory = ModuleHost::GetModulesDirectory();
	::ShellExecuteW(m_hWnd, L"open", directory.AsNative().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}


BEGIN_MESSAGE_MAP(CModuleManagerDlg, CDialog)
	ON_BN_CLICKED(IDC_MODULE_TOGGLE, &CModuleManagerDlg::OnToggleModule)
	ON_BN_CLICKED(IDC_MODULE_REMOVE, &CModuleManagerDlg::OnRemoveModule)
	ON_BN_CLICKED(IDC_MODULE_IMPORT, &CModuleManagerDlg::OnImportModule)
	ON_BN_CLICKED(IDC_MODULE_OPENDIR, &CModuleManagerDlg::OnOpenModuleDirectory)
	ON_BN_CLICKED(IDC_MODULE_CLOSE, &CModuleManagerDlg::OnCancel)
	ON_NOTIFY(LVN_ITEMCHANGED, IDC_MODULE_LIST, &CModuleManagerDlg::OnListItemChanged)
END_MESSAGE_MAP()

OPENMPT_NAMESPACE_END
