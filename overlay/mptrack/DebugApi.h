#pragma once
#include "RopApi.h"

// 初始化表只追加字段，保持旧表布局。所有回调限定在主线程。
#define MPTMOD_EVENT_DEBUG_SAMPLE 0x524f5001u
#define ROP_DEBUG_UNAVAILABLE 3
#define ROP_MAX_DOCUMENTS 32u

typedef struct RopDebugSample
{
	uint32_t size;
	uint32_t ui_thread, handles, events, samples;
	uint64_t uptime_ms, working_set, cpu_us;
	uint32_t documents, active, modified, playing, playing_active;
	uint32_t modules, enabled, loaded, failed, warnings;
	// 界面线程当前阻塞的可处理提示。0 表示没有提示，1 表示缺失插件提示。
	uint32_t pending_prompt, pending_prompt_detail;
} RopDebugSample;

typedef struct RopDocument
{
	uint64_t id, revision;
	uint32_t modified;
} RopDocument;

typedef struct RopEditor
{
	uint32_t size, total, returned;
	RopDocument documents[ROP_MAX_DOCUMENTS];
	RopDocument active;
	uint32_t visible, pattern, order, row, channel, column;
	uint32_t first_row, first_channel, first_column, last_row, last_channel, last_column;
} RopEditor;

typedef struct MptDebugInitHost
{
	MptModInitHost base;
	int32_t (*sample)(RopDebugSample *output);
	int32_t (*editor)(RopEditor *output);
} MptDebugInitHost;

// 保留上版初始化表的大小和布局。顺序页包含当前序列中的引用总数。
#define ROP_ORDER_LIMIT 32u
enum RopOrderKind { ROP_PATTERN, ROP_SKIP, ROP_STOP, ROP_MISSING };

typedef struct RopOrderEntry
{
	uint32_t kind, pattern, rows, references;
} RopOrderEntry;

typedef struct RopOrderPage
{
	uint32_t size, sequence, sequences, total, returned;
	RopDocument active;
	RopOrderEntry entries[ROP_ORDER_LIMIT];
} RopOrderPage;

typedef struct MptOrderInitHost
{
	MptDebugInitHost base;
	int32_t (*orders)(uint32_t start, uint32_t count, RopOrderPage *page);
} MptOrderInitHost;

// 音符预览只返回值副本。保留旧宿主前缀，避免传递编辑器对象。
#define ROP_STALE 4
#define ROP_PREVIEW_LIMIT 32u
#define ROP_LOCATION_LIMIT 32u

typedef struct RopNoteChange
{
	uint32_t row, channel, from, to;
} RopNoteChange;

typedef struct RopPatternLocation
{
	uint32_t sequence, order;
} RopPatternLocation;

typedef struct RopNotePreview
{
	uint32_t size, pid, sequence, pattern, count;
	uint64_t document_id, revision;
	RopNoteChange changes[ROP_PREVIEW_LIMIT];
	RopCellV1 before[ROP_PREVIEW_LIMIT];
	uint32_t references;
	RopPatternLocation locations[ROP_LOCATION_LIMIT];
} RopNotePreview;

typedef struct MptPreviewInitHost
{
	MptOrderInitHost base;
	int32_t (*preview)(RopNotePreview *plan);
} MptPreviewInitHost;

// 写入入口追加在预览表之后。提交回读使用宿主真实格子，保留预览快照供比较。
#define ROP_DENIED 5
#define ROP_UNDO_FAILED 6
#define ROP_WRITE_EXCEPTION 7
typedef struct RopNoteCommit
{
	uint32_t size;
	RopNotePreview plan;
	uint64_t revision;
	RopCellV1 after[ROP_PREVIEW_LIMIT];
} RopNoteCommit;

typedef struct MptWriteInitHost
{
	MptPreviewInitHost base;
	int32_t (*write_access)();
	int32_t (*commit)(RopNoteCommit *batch);
} MptWriteInitHost;

// 1E 只读扩展。跨模组传递定长请求和有界 UTF-8 结果，不共享 STL 对象或工程指针。
#define ROP_INSPECT_BYTES 12000u
#define ROP_INSPECT_FAILED 8
enum RopView
{
	ROP_VIEW_OVERVIEW = 0,
	ROP_VIEW_LIMITS = 1,
	ROP_VIEW_MESSAGE = 2,
	ROP_VIEW_SEQUENCES = 3,
	ROP_VIEW_CHANNELS = 4,
	ROP_VIEW_PATTERNS = 5,
	ROP_VIEW_STATS = 6,
	ROP_VIEW_CELL = 7,
	ROP_VIEW_INSTRUMENTS = 8,
	ROP_VIEW_INSTRUMENT = 9,
	ROP_VIEW_MAP = 10,
	ROP_VIEW_VOLUMEENV = 11,
	ROP_VIEW_PANENV = 12,
	ROP_VIEW_PITCHENV = 13,
	ROP_VIEW_SAMPLES = 14,
	ROP_VIEW_SAMPLE = 15,
	ROP_VIEW_WAVE = 16,
	ROP_VIEW_PCM = 17,
	ROP_VIEW_PLUGINS = 18,
	ROP_VIEW_PLAYBACK = 19,
	ROP_VIEW_VOICES = 20,
	ROP_VIEW_FILE = 21,
	ROP_VIEW_DEPENDENCIES = 22,
	ROP_VIEW_CHANNEL_STATS = 23,
	ROP_VIEW_SEQUENCE_TIMELINE = 24,
	ROP_VIEW_AUDIO_ANALYSIS = 25,
	ROP_VIEW_PLUGIN_PARAMETERS = 26,
	ROP_VIEW_PCM_BLOCK = 27,
	ROP_VIEW_MIDI_MACROS = 28,
	ROP_VIEW_TUNINGS = 29,
};
typedef struct RopInspection
{
	uint32_t size, view, index, start, count, row, channel, pid;
	uint64_t document, revision;
	char json[ROP_INSPECT_BYTES];
} RopInspection;

typedef struct MptInspectInitHost
{
	MptWriteInitHost base;
	int32_t (*inspect)(RopInspection *page);
} MptInspectInitHost;

// 统一快速写入协议的备注适配器。text 使用 UTF-8，提交只修改宿主内存并立即回读。
#define ROP_EDIT_TEXT_BYTES 8192u
typedef struct RopMessageEdit
{
	uint32_t size, pid, bytes;
	uint64_t document_id, revision;
	char text[ROP_EDIT_TEXT_BYTES];
} RopMessageEdit;

// 音符与备注联合事务。单次主线程调用完成身份/快照校验、一次撤销快照和整批修改。
typedef struct RopAtomicEdit
{
	uint32_t size, pid, has_notes, has_message, allow_shared, message_bytes;
	uint64_t document_id, revision, result_revision;
	RopNotePreview notes;
	char message[ROP_EDIT_TEXT_BYTES];
	uint32_t verified, message_verified;
	RopCellV1 after[ROP_PREVIEW_LIMIT];
} RopAtomicEdit;

#define ROP_EXPORT_PATH_BYTES 768u
#define ROP_EXPORT_EXISTS 9
#define ROP_EXPORT_FAILED 10
typedef struct RopModuleExport
{
	uint32_t size, pid, path_bytes, win32_error, document_modified;
	uint64_t document_id, revision, output_bytes;
	char path[ROP_EXPORT_PATH_BYTES];
} RopModuleExport;

typedef struct MptEditInitHost
{
	MptInspectInitHost base;
	int32_t (*read_message)(RopMessageEdit *edit);
	int32_t (*write_message)(RopMessageEdit *edit);
	int32_t (*commit_plan)(RopAtomicEdit *edit);
	int32_t (*export_module)(struct RopModuleExport *export_request);
} MptEditInitHost;
