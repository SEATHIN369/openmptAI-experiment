/*
 * ModuleHost.h
 * ------------
 * Purpose: Discovery of externally installed modules and binding of the
 *          resources they provide (language DLL, manual, splash image, font,
 *          default theme).
 * Notes  : A module is a self-contained directory below <install>\Mod\ with
 *          a mod.ini manifest. Modules are not built into the executable;
 *          copying the directory in installs them, deleting it removes them.
 *          扫描只解析清单和资源，功能模组随主窗口单独启动。
 * Authors: OpenMPT Devs
 * The OpenMPT source code is released under the BSD license. Read LICENSE for more details.
 */


#pragma once

#include "openmpt/all/BuildSettings.hpp"

#include "ModuleApi.h"
#include "mptPathString.h"
#include "mptString.h"

#include <vector>


OPENMPT_NAMESPACE_BEGIN

namespace ModuleHost
{

enum class ModuleType
{
	Pack,
	Native,
};

struct ModuleInfo
{
	mpt::PathString directory;
	mpt::ustring id;
	mpt::ustring name;
	mpt::ustring version;
	mpt::ustring description;
	ModuleType type = ModuleType::Pack;
	bool enabled = false;
	mpt::ustring error;	// Non-empty if the module is installed but cannot be used.
	mpt::ustring warning;	// Non-empty if the module is usable but a resource it provides is ignored.

	// Resources provided by an enabled resource pack.
	mpt::PathString languageDLL;
	mpt::PathString helpFile;
	mpt::PathString splashImage;
	mpt::ustring fontName;

	// Functional module (DLL) state, valid while the module is loaded.
	mpt::PathString dllPath;
	void *hModule = nullptr;
	MptModOnEventFn onEvent = nullptr;
};

// 启动功能模组前可重复扫描 Mod 目录。启动后的扫描请求会被忽略。
void Scan(const mpt::PathString &baseDirectory);
void StartNativeModules();
void ShutdownNativeModules();

enum class SafeModeReason
{
	None,
	PreviousBootFailed,	// The previous process did not reach a running main window.
	UserRequest,		// Shift held during startup or --safe-mode on the command line.
};

// Starts the boot watchdog. Must be called once, before the first Scan.
// userRequested forces safe mode; otherwise safe mode is entered when the
// previous launch did not finish booting. The boot flag is written to
// <baseDirectory>\Mod\.lastboot.
void BeginBoot(const mpt::PathString &baseDirectory, bool userRequested);
// Marks the current launch as booted. Called once the main window is up.
void EndBoot();
bool IsSafeMode();
SafeModeReason GetSafeModeReason();

// LoadLibraryW with SEH isolation: a DLL that faults in DllMain is reported as
// a failure instead of taking the process down. Returns nullptr on failure.
HMODULE LoadLibraryIsolated(const mpt::PathString &path);

const std::vector<ModuleInfo> &GetModules();
const mpt::PathString &GetModulesDirectory();

// Resource bindings of the highest-priority enabled module that provides them.
// Empty if no module provides the resource.
const mpt::PathString &GetLanguageDLL();
const mpt::PathString &GetHelpFile();
const mpt::PathString &GetSplashImage();
const mpt::ustring &GetFontName();

// Offers an event to all loaded functional modules in scan order. Modules that
// are not interested return 0. Returns true if any module handled the event.
// The event's host table must be filled in by the caller.
bool DispatchDragEvent(uint32_t event, MptModDragEvent &ev);

// Offers a cross-window drag payload event to all loaded functional modules in
// scan order. Same calling convention as DispatchDragEvent.
bool DispatchPayloadEvent(uint32_t event, MptModPayloadEvent &ev);

// Asks all loaded functional modules for context menu commands. The caller
// provides the command array; the event's num_commands holds its capacity on
// input, and the returned value is the total number of commands filled in.
uint32_t DispatchMenuQuery(MptModMenuEvent &ev);

// Offers a chosen menu command to the modules in scan order. The first module
// that handles it wins.
bool DispatchMenuCommand(MptModMenuEvent &ev);

}	// namespace ModuleHost

OPENMPT_NAMESPACE_END
