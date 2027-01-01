/*
 * Localization.cpp
 * ----------------
 * Purpose: Runtime translation lookup for UI strings that are generated in code.
 * Notes  : See Localization.h.
 */


#include "stdafx.h"
#include "Localization.h"
#include "resource.h"

#include <algorithm>
#include <map>
#include <vector>


OPENMPT_NAMESPACE_BEGIN


namespace
{

bool g_langChecked = false;
bool g_chinese = false;
bool g_mapLoaded = false;
std::map<std::wstring, std::wstring> g_translations;
std::vector<std::pair<std::wstring, std::wstring>> g_phrases;


bool IsChinese()
{
	if(!g_langChecked)
	{
		g_langChecked = true;
		g_chinese = PRIMARYLANGID(::GetUserDefaultUILanguage()) == LANG_CHINESE;
	}
	return g_chinese;
}


std::wstring FromUtf8(const std::string &str)
{
	if(str.empty())
	{
		return std::wstring();
	}
	const int len = ::MultiByteToWideChar(CP_UTF8, 0, str.data(), static_cast<int>(str.size()), nullptr, 0);
	std::wstring result(static_cast<size_t>(len), L'\0');
	::MultiByteToWideChar(CP_UTF8, 0, str.data(), static_cast<int>(str.size()), &result[0], len);
	return result;
}


std::string ToUtf8(const std::wstring &str)
{
	if(str.empty())
	{
		return std::string();
	}
	const int len = ::WideCharToMultiByte(CP_UTF8, 0, str.data(), static_cast<int>(str.size()), nullptr, 0, nullptr, nullptr);
	std::string result(static_cast<size_t>(len), '\0');
	::WideCharToMultiByte(CP_UTF8, 0, str.data(), static_cast<int>(str.size()), &result[0], len, nullptr, nullptr);
	return result;
}


std::string Unescape(std::string str)
{
	std::string result;
	result.reserve(str.size());
	for(size_t i = 0; i < str.size(); i++)
	{
		if(str[i] == '\\' && i + 1 < str.size())
		{
			const char c = str[i + 1];
			if(c == 'n')
			{
				result += '\n';
				i++;
				continue;
			} else if(c == 'r')
			{
				result += '\r';
				i++;
				continue;
			} else if(c == 't')
			{
				result += '\t';
				i++;
				continue;
			} else if(c == '\\')
			{
				result += '\\';
				i++;
				continue;
			}
		}
		result += str[i];
	}
	return result;
}


void LoadTranslations()
{
	if(g_mapLoaded)
	{
		return;
	}

	HINSTANCE hRes = AfxGetResourceHandle();
	HRSRC hResInfo = ::FindResourceW(hRes, MAKEINTRESOURCEW(IDR_ZH_CN_STRINGS), RT_RCDATA);
	if(hResInfo == nullptr)
	{
		// Resource not reachable with the current handle (e.g. very early
		// static initialization before the language DLL is loaded), retry later.
		return;
	}
	g_mapLoaded = true;
	const DWORD size = ::SizeofResource(hRes, hResInfo);
	HGLOBAL hData = ::LoadResource(hRes, hResInfo);
	const char *data = hData ? static_cast<const char *>(::LockResource(hData)) : nullptr;
	if(data == nullptr)
	{
		return;
	}

	const std::string text(data, size);
	size_t pos = 0;
	while(pos < text.size())
	{
		size_t end = text.find('\n', pos);
		if(end == std::string::npos)
		{
			end = text.size();
		}
		std::string line = text.substr(pos, end - pos);
		pos = end + 1;
		if(!line.empty() && line.back() == '\r')
		{
			line.pop_back();
		}
		if(line.empty() || line[0] == '#' || line[0] == ';')
		{
			continue;
		}
		const size_t tab = line.find('\t');
		if(tab == std::string::npos)
		{
			continue;
		}
		std::wstring key = FromUtf8(Unescape(line.substr(0, tab)));
		const std::wstring value = FromUtf8(Unescape(line.substr(tab + 1)));
		if(key.empty() || value.empty())
		{
			continue;
		}
		if(key[0] == L'~')
		{
			// Phrase replacement rule, applied to strings without an exact match
			g_phrases.emplace_back(key.substr(1), value);
		} else
		{
			g_translations[key] = value;
		}
	}
	std::stable_sort(g_phrases.begin(), g_phrases.end(),
		[](const auto &a, const auto &b) { return a.first.size() > b.first.size(); });
}


std::wstring ApplyPhrases(std::wstring text)
{
	for(const auto &rule : g_phrases)
	{
		size_t pos = 0;
		while((pos = text.find(rule.first, pos)) != std::wstring::npos)
		{
			text.replace(pos, rule.first.size(), rule.second);
			pos += rule.second.size();
		}
	}
	return text;
}

} // namespace


bool IsChineseUI()
{
	return IsChinese();
}


std::wstring TrU(const std::wstring &en)
{
	if(!IsChinese())
	{
		return en;
	}
	LoadTranslations();
	const auto it = g_translations.find(en);
	if(it != g_translations.end())
	{
		return it->second;
	}
	if(g_phrases.empty())
	{
		return en;
	}
	return ApplyPhrases(en);
}


CString Tr(const CString &en)
{
	if(!IsChinese())
	{
		return en;
	}
	LoadTranslations();
	const auto it = g_translations.find(std::wstring(en.GetString()));
	if(it != g_translations.end())
	{
		return CString(it->second.c_str());
	}
	if(g_phrases.empty())
	{
		return en;
	}
	return CString(ApplyPhrases(std::wstring(en.GetString())).c_str());
}


std::string TrA(const char *en)
{
	if(!IsChinese())
	{
		return std::string(en);
	}
	LoadTranslations();
	const auto it = g_translations.find(mpt::ToWide(mpt::Charset::ASCII, std::string(en)));
	if(it != g_translations.end())
	{
		return ToUtf8(it->second);
	}
	if(g_phrases.empty())
	{
		return std::string(en);
	}
	return ToUtf8(ApplyPhrases(mpt::ToWide(mpt::Charset::ASCII, std::string(en))));
}


HCURSOR LoadAppCursor(UINT nIDResource)
{
	HINSTANCE hInstance = ::GetModuleHandleW(nullptr);
	HCURSOR cursor = hInstance ? ::LoadCursorW(hInstance, MAKEINTRESOURCEW(nIDResource)) : nullptr;
	if(cursor == nullptr)
	{
		if(nIDResource == AFX_IDC_HSPLITBAR)
		{
			cursor = ::LoadCursorW(nullptr, IDC_SIZEWE);
		} else if(nIDResource == AFX_IDC_VSPLITBAR)
		{
			cursor = ::LoadCursorW(nullptr, IDC_SIZENS);
		}
	}
	return cursor;
}


void LocalizeComboItems(HWND hwnd)
{
	if(!IsChinese())
	{
		return;
	}
	LoadTranslations();
	if(g_translations.empty())
	{
		return;
	}
	::EnumChildWindows(hwnd, [](HWND child, LPARAM) -> BOOL {
		TCHAR className[64] = {};
		if(::GetClassName(child, className, 64) == 0 || _tcscmp(className, _T("ComboBox")) != 0)
		{
			return TRUE;
		}
		const int count = static_cast<int>(::SendMessage(child, CB_GETCOUNT, 0, 0));
		if(count <= 0 || count > 4096)
		{
			return TRUE;
		}
		struct Item { CString text; LPARAM data; };
		std::vector<Item> items(static_cast<size_t>(count));
		bool changed = false;
		for(int i = 0; i < count; i++)
		{
			const int len = static_cast<int>(::SendMessage(child, CB_GETLBTEXTLEN, i, 0));
			if(len <= 0)
			{
				return TRUE;
			}
			std::vector<TCHAR> buf(static_cast<size_t>(len) + 1);
			::SendMessage(child, CB_GETLBTEXT, i, reinterpret_cast<LPARAM>(buf.data()));
			items[i].text = buf.data();
			items[i].data = static_cast<LPARAM>(::SendMessage(child, CB_GETITEMDATA, i, 0));
			const CString translated = Tr(items[i].text);
			if(translated != items[i].text)
			{
				items[i].text = translated;
				changed = true;
			}
		}
		if(!changed)
		{
			return TRUE;
		}
		const int sel = static_cast<int>(::SendMessage(child, CB_GETCURSEL, 0, 0));
		::SendMessage(child, CB_RESETCONTENT, 0, 0);
		for(const auto &item : items)
		{
			const int idx = static_cast<int>(::SendMessage(child, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(item.text.GetString())));
			if(idx >= 0)
			{
				::SendMessage(child, CB_SETITEMDATA, idx, item.data);
			}
		}
		::SendMessage(child, CB_SETCURSEL, sel, 0);
		return TRUE;
	}, 0);
}


OPENMPT_NAMESPACE_END
