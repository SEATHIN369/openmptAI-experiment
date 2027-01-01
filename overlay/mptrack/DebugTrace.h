#pragma once

#include <stdint.h>

// 仅传递定长数值副本，不跨 DLL 保留文档、字符串或控件的地址。
constexpr uint32_t MPTMOD_EVENT_DEBUG_TRACE = 0x524f5002u;
enum class TraceKind : uint32_t
{
	Start, Stop, Create, New, Open, Decode, PluginsMissing, PluginsReturned,
	BeforeLog, AfterLog, SamplesMissing, SamplesReturned, Ready, Modified,
	CloseRequest, CloseCancelled, Close, Clear, Destroy,
	LogWarning, LogError, FileUnavailable, DecodeFailed, OutOfMemory,
	LoadException, InvalidSong, SaveFailed, StaleNotification,
	PreviewStale, PreviewInvalid,
	WriteBefore, WriteApplied, WriteStale, WriteRejected, WriteUndoFailed, WriteException, Count
};

struct TraceSnapshot
{
	uint32_t size;
	TraceKind kind;
	uint64_t documentId, revision;
	uint32_t modified, channels, patterns, samples, instruments, detail, hasState;
};
