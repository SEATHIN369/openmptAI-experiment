#pragma once
#include "../mptrack/DebugTrace.h"

namespace timeline
{
struct EventType
{
	const char *name;
	const char *level;
};

// 诊断文件只使用固定事件名。警告与错误不含文件名、插件名或宿主日志正文。
inline constexpr EventType types[] = {
	{"session.start","info"}, {"session.stop","info"}, {"document.create","info"},
	{"document.new","info"}, {"document.open","info"}, {"document.decode","info"},
	{"plugins.missing","warning"}, {"plugins.return","info"}, {"log.before","info"},
	{"log.after","info"}, {"samples.missing","warning"}, {"samples.return","info"},
	{"document.ready","info"}, {"document.modified","info"}, {"window.close","info"},
	{"window.cancel","info"}, {"document.close","info"}, {"document.clear","info"},
	{"document.destroy","info"}, {"log.warning","warning"}, {"log.error","error"},
	{"file.unavailable","error"}, {"decode.failed","error"}, {"load.out_of_memory","error"},
	{"load.exception","error"}, {"song.invalid","error"}, {"save.failed","error"},
	{"notification.stale","warning"}, {"preview.stale","warning"}, {"preview.invalid","warning"},
	{"write.before","info"}, {"write.applied","info"}, {"write.stale","warning"},
	{"write.rejected","warning"}, {"write.undo_failed","error"}, {"write.exception","error"}
};
static_assert(sizeof(types) / sizeof(types[0]) == static_cast<uint32_t>(TraceKind::Count));
}
