/*
 * ModuleApi.h
 * -----------
 * Purpose: Pure C ABI between OpenMPT (host) and externally installed
 *          functional modules (DLLs below <install>\mod\<id>\).
 * Notes  : No C++ types, no MFC, no STL may cross this boundary. Structures are
 *          versioned by size and passed by pointer; callers only write within
 *          the sizes they know. Strings are NUL-terminated UTF-16.
 *          The ABI is intentionally narrow: the host owns all document state,
 *          modules implement policy and call back into the host for actions.
 * Authors: OpenMPT Devs
 * The OpenMPT source code is released under the BSD license. Read LICENSE for more details.
 */


#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MPTMOD_ABI_VERSION 1

// Events
#define MPTMOD_EVENT_DRAG_QUERY 1u	// Hover: may the drop be accepted at this cell? Return non-zero to accept.
#define MPTMOD_EVENT_DRAG_DROP  2u	// Release: perform the drop. Return non-zero if handled.
#define MPTMOD_EVENT_XDRAG_QUERY  3u	// Cross-window drag: is this payload kind supported? Return non-zero to accept.
#define MPTMOD_EVENT_XDRAG_EXPORT 4u	// Cross-window drag: prepare the clipboard payload. Fill output.
#define MPTMOD_EVENT_XDRAG_IMPORT 5u	// Cross-window drop: turn the payload back into data. Fill output.
#define MPTMOD_EVENT_LIBRARY_QUERY 6u	// Hover over the song's instrument list: may the library preset be added? Return non-zero to accept.
#define MPTMOD_EVENT_LIBRARY_DROP  7u	// Release over the instrument list: add the preset as a new instrument (no note is written).
									// Both use MptModDragEvent with pattern/row/channel/cell_instrument unused.
#define MPTMOD_EVENT_MENU_QUERY   8u	// Host builds a context menu: append commands to MptModMenuEvent::commands.
#define MPTMOD_EVENT_MENU_COMMAND 9u	// The user picked one of the commands offered by MENU_QUERY.

// Context menu targets
#define MPTMOD_MENU_TARGET_INSTRUMENT_MAP 1u	// Note map context menu of the instrument tab.
#define MPTMOD_MENU_TARGET_SONG_TREE_INSTRUMENT 2u	// Context menu of an instrument item in the song tree.

// Pattern cell note values (mirror ModCommand::NOTE_*)
#define MPTMOD_CELL_NOTE_NONE    0u
#define MPTMOD_CELL_NOTE_MIN     1u
#define MPTMOD_CELL_NOTE_MAX     128u
#define MPTMOD_CELL_NOTE_MIDDLEC (5u * 12u + MPTMOD_CELL_NOTE_MIN)
#define MPTMOD_CELL_NOTE_PCS     0xFBu
#define MPTMOD_CELL_NOTE_PC      0xFCu
#define MPTMOD_CELL_NOTE_FADE    0xFDu
#define MPTMOD_CELL_NOTE_NOTECUT 0xFEu
#define MPTMOD_CELL_NOTE_KEYOFF  0xFFu

// Drag payload kinds
#define MPTMOD_DRAG_KIND_DLS_PRESET 1u	// An instrument of an instrument library (DLS / SF2 / SFZ) dragged onto the pattern.
#define MPTMOD_XDRAG_KIND_INSTRUMENT 1u	// Self-contained ITI instrument data.
#define MPTMOD_XDRAG_KIND_NOTES      2u	// Pattern clipboard text, possibly carrying instrument data.

// Services the host provides to a module. The module must only call these
// during a callback; ctx is opaque and belongs to the current event.
typedef struct MptModHostV1
{
	uint32_t size;
	uint32_t version;
	void *ctx;
	// Creates an empty instrument. Returns the instrument number (1-based) or 0 on failure.
	int32_t (*create_instrument)(void *ctx);
	// Loads a library instrument into the given instrument, preparing undo first.
	// Returns non-zero on success.
	int32_t (*extract_preset)(void *ctx, uint32_t instrument, uint32_t bank, uint32_t param);
	// Writes a note (C-5 if the cell is empty) referencing the given instrument
	// into the cell of the current event, with undo and view notifications.
	// Returns non-zero on success.
	int32_t (*write_note)(void *ctx, int32_t instrument);
	// Optional diagnostic sink; the host passes NULL. Callers must test for NULL.
	void (*log)(void *ctx, const wchar_t *text);
	// 可选事务回滚。created_instrument 非零时表示回滚本次新增音色。
	// 字段追加在结构末尾以兼容 size 版本检测。成功时返回非零。
} MptModHostV1;

typedef struct MptModDragEvent
{
	uint32_t size;
	uint32_t kind;				// MPTMOD_DRAG_KIND_*
	uint32_t pattern;
	uint32_t row;
	uint32_t channel;
	uint32_t cell_instrument;	// Instrument referenced by the target cell, 0 if none.
	uint32_t num_instruments;
	uint32_t max_instruments;
	uint32_t num_channels;
	uint32_t num_banks;
	uint32_t bank;				// Library index of the dragged item.
	uint32_t param;				// Library-specific preset parameter (see DRAGONDROP::dropParam).
	const MptModHostV1 *host;	// Host services for this event; NULL if not available.
	// 可选事务回滚回调。放在事件末尾以保持宿主扩展表原有偏移。
	int32_t (*rollback_instrument)(void *ctx, uint32_t instrument, int32_t created_instrument);
} MptModDragEvent;

typedef struct MptModInfo
{
	uint32_t size;
	uint32_t abi_version;		// Must be MPTMOD_ABI_VERSION.
	const wchar_t *id;
	const wchar_t *name;
	const wchar_t *version;
	const wchar_t *exe_min;		// Optional minimum OpenMPT version, e.g. L"1.33.00.27".
	const wchar_t *exe_max;		// Optional maximum OpenMPT version.
} MptModInfo;

// Host services for cross-window drag payload events. The module never owns
// document state; all data is read and written through these callbacks.
// Output buffers are obtained with buffer_alloc; the host releases them after
// the event returns, so the module must not free them or keep the pointer.
typedef struct MptModHostV2
{
	uint32_t size;
	uint32_t version;			// 2
	void *ctx;
	// Allocates host-owned memory for the event output. Returns NULL on failure.
	void *(*buffer_alloc)(void *ctx, uint32_t size);
	// Releases a block previously obtained from buffer_alloc.
	void (*buffer_free)(void *ctx, void *buffer);
	// Serializes an instrument into self-contained ITI data. Call with
	// buffer == NULL to query the required size; returns non-zero when a size
	// is known or the data was written.
	int32_t (*instrument_serialize)(void *ctx, uint32_t instrument, void *buffer, uint32_t capacity, uint32_t *size);
	// Imports self-contained ITI data as a new instrument (deduplicating
	// identical instruments). Returns the instrument number (1-based) or 0.
	int32_t (*instrument_import)(void *ctx, const void *data, uint32_t size);
	// Number of instruments referenced by the exported pattern selection.
	uint32_t (*used_instrument_count)(void *ctx);
	// Instrument referenced by the exported selection; -1 when out of range.
	int32_t (*used_instrument_at)(void *ctx, uint32_t index);
	// Total number of instruments in the current module (for deduplication).
	uint32_t (*instrument_count)(void *ctx);
	// Rewrites instrument numbers in pattern clipboard text for one mapping.
	void (*notes_remap_instrument)(void *ctx, void *text, uint32_t size, uint32_t old_instrument, uint32_t new_instrument);
	// Optional diagnostic sink; the host passes NULL. Callers must test for NULL.
	void (*log)(void *ctx, const wchar_t *text);
	// 回滚本次导入创建的音色，此字段追加于结构末尾。
	int32_t (*instrument_rollback)(void *ctx, uint32_t instrument);
} MptModHostV2;

typedef struct MptModPayloadEvent
{
	uint32_t size;
	uint32_t kind;				// MPTMOD_XDRAG_KIND_*
	const void *input;			// Event input (read-only, host-owned).
	uint32_t input_size;
	const void *output;			// Event output (module allocates with host->buffer_alloc).
	uint32_t output_size;
	const MptModHostV2 *host;	// Host services for this event; NULL for QUERY.
} MptModPayloadEvent;

// Host services for context menu events. The host owns the document; modules
// read it through these callbacks and act with the offered dialogs.
typedef struct MptModHostV3
{
	uint32_t size;
	uint32_t version;			// 3
	void *ctx;
	uint32_t (*num_channels)(void *ctx);
	uint32_t (*num_instruments)(void *ctx);
	uint32_t (*num_patterns)(void *ctx);
	// Row count of a pattern, 0 if the pattern does not exist.
	uint32_t (*pattern_rows)(void *ctx, uint32_t pattern);
	// Length of the current order list with trailing stop patterns trimmed.
	uint32_t (*order_count)(void *ctx);
	// Pattern at the given order position, 0xFFFFFFFF when out of range.
	uint32_t (*order_at)(void *ctx, uint32_t index);
	// Cell contents. Out-of-range coordinates read as empty (0).
	uint32_t (*cell_note)(void *ctx, uint32_t pattern, uint32_t row, uint32_t channel);
	uint32_t (*cell_instrument)(void *ctx, uint32_t pattern, uint32_t row, uint32_t channel);
	// Shows the host's save dialog. Returns a host-owned UTF-16 path that is
	// only valid during the callback, or NULL if the user cancelled.
	const wchar_t *(*ask_save_path)(void *ctx, const wchar_t *caption, const wchar_t *default_extension, const wchar_t *extension_filter);
	// Shows an error message box owned by the host.
	void (*report_error)(void *ctx, const wchar_t *title, const wchar_t *text);
	// Duration of one pattern row in milliseconds and the song's current BPM.
	// Used to convert rows into MIDI ticks without assuming a fixed row length.
	// Both return 0.0 when unavailable.
	double (*row_duration_ms)(void *ctx);
	double (*current_bpm)(void *ctx);
	// Serializes an instrument into self-contained ITI data. Call with
	// buffer == NULL to query the required size; returns non-zero on success.
	int32_t (*instrument_serialize)(void *ctx, uint32_t instrument, void *buffer, uint32_t capacity, uint32_t *size);
	// Imports self-contained ITI data as a new instrument. Returns the
	// instrument number (1-based) or 0 on failure.
	int32_t (*instrument_import)(void *ctx, const void *data, uint32_t size);
} MptModHostV3;

#define MPTMOD_MENU_MAX_COMMANDS 8u

typedef struct MptModMenuCommand
{
	const wchar_t *id;			// Stable identifier, at most 31 characters.
	const wchar_t *label;		// Menu text shown to the user.
} MptModMenuCommand;

typedef struct MptModMenuEvent
{
	uint32_t size;
	uint32_t target;					// MPTMOD_MENU_TARGET_*
	const wchar_t *command;				// MENU_COMMAND: id chosen by the user; NULL for MENU_QUERY.
	uint32_t instrument;				// Instrument the host is showing (1-based), 0 if none.
	uint32_t num_commands;				// MENU_QUERY: capacity on input, count written on output.
	MptModMenuCommand *commands;		// MENU_QUERY: host-owned array of MPTMOD_MENU_MAX_COMMANDS entries.
	const MptModHostV3 *host;			// Host services for this event; NULL if not available.
} MptModMenuEvent;

// Shared wire format for notes payloads carrying instruments:
//   char magic[8] = "OMCDNT01"
//   uint32 version = 1
//   uint32 count
//   { uint32 old_instrument; uint32 size; bytes[size]; } * count
//   uint32 text_size
//   char text[text_size]
#define MPTMOD_XDRAG_NOTES_MAGIC "OMCDNT01"
#define MPTMOD_XDRAG_NOTES_VERSION 1u

typedef int32_t (__cdecl *MptModQueryInfoFn)(MptModInfo *info);
typedef int32_t (__cdecl *MptModInitFn)(const MptModHostV1 *host);
typedef void (__cdecl *MptModShutdownFn)(void);
typedef int32_t (__cdecl *MptModOnEventFn)(uint32_t event, const void *payload);

#define MPTMOD_EXPORT __declspec(dllexport)

#ifdef __cplusplus
}
#endif
