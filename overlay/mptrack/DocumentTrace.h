#pragma once

#include "DebugTrace.h"

OPENMPT_NAMESPACE_BEGIN
class CModDoc;
namespace ModuleHost
{
// 返回弹窗后只传预先取得的编号，避免额外解引用可能已经关闭的文档。
void Trace(TraceKind kind, uint64_t documentId = 0, uint32_t detail = 0) noexcept;
void TraceState(TraceKind kind, const CModDoc &doc, uint32_t detail = 0) noexcept;
}
OPENMPT_NAMESPACE_END
