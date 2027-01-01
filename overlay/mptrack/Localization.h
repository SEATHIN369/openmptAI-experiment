/*
 * Localization.h
 * --------------
 * Purpose: Runtime translation lookup for UI strings that are generated in code
 *          instead of being stored in the resource file.
 * Notes  : Translations are loaded from the satellite DLL (RCDATA resource
 *          IDR_ZH_CN_STRINGS, tab-separated UTF-8 lines). Without a satellite
 *          DLL or with a non-Chinese UI language, the original English text is
 *          returned unchanged.
 */


#pragma once

#include "openmpt/all/BuildSettings.hpp"

#include "mpt/format/default_formatter.hpp"
#include "mpt/format/message.hpp"

#include <string>
#include <utility>


OPENMPT_NAMESPACE_BEGIN


// True if the user's UI language is Chinese.
bool IsChineseUI();

// Translate an Unicode string. Returns the input when no translation exists.
std::wstring TrU(const std::wstring &en);

// Translate a Win32/MFC string literal.
CString Tr(const CString &en);

// Translate a narrow (ASCII) string; result is UTF-8 encoded.
std::string TrA(const char *en);

// Load a cursor from the main executable's resources. While a satellite
// language DLL is active it becomes the resource handle, but it does not
// contain cursors, so CWinApp::LoadCursor would return NULL.
HCURSOR LoadAppCursor(UINT nIDResource);

// Translate the item texts of all combo boxes below the given window.
// Intended for combo boxes populated from the resource file (DLGINIT),
// which cannot be translated by make_zh_rc.py.
void LocalizeComboItems(HWND hwnd);

// Translate a format string with {}-placeholders and format its arguments.
template <typename... Ts>
mpt::ustring TrFormat(const std::wstring &en, Ts &&... args)
{
	return mpt::message_formatter<mpt::default_formatter, mpt::ustring>(TrU(en))(std::forward<Ts>(args)...);
}


OPENMPT_NAMESPACE_END
