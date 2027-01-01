param(
    [Parameter(Mandatory=$true)][string]$Client,
    [Parameter(Mandatory=$true)][int]$ProcessId,
    [Parameter(Mandatory=$true)][string]$Trace
)
$ErrorActionPreference = 'Stop'
# 使用标准输入输出模拟工具客户端，在宿主退出前核对服务和磁盘中的同一条请求。
$messages = @(
    '{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-06-18","capabilities":{},"clientInfo":{"name":"rop-test","version":"1"}}}'
    '{"jsonrpc":"2.0","method":"notifications/initialized"}'
    '{"jsonrpc":"2.0","id":2,"method":"tools/list"}'
    '{"jsonrpc":"2.0","id":3,"method":"tools/call","params":{"name":"rop_hello"}}'
    '{"jsonrpc":"2.0","id":4,"method":"tools/call","params":{"name":"song_get"}}'
    '{"jsonrpc":"2.0","id":5,"method":"tools/call","params":{"name":"pattern_read","arguments":{"pattern":0,"channel":0,"row":63,"count":32}}}'
    '{"jsonrpc":"2.0","id":6,"method":"tools/call","params":{"name":"rop_logs"}}'
    '{"jsonrpc":"2.0","id":7,"method":"tools/call","params":{"name":"pattern_read","arguments":{"pattern":0,"channel":0,"row":63,"count":1}}}'
    '{"jsonrpc":"2.0","id":8,"method":"tools/call","params":{"name":"rop_logs"}}'
    '{"jsonrpc":"2.0","id":9,"method":"tools/call","params":{"name":"pattern_write"}}'
)
$oldEncoding = [Console]::OutputEncoding
try {
    [Console]::OutputEncoding = [Text.UTF8Encoding]::new($false)
    $answers = @($messages | & $Client mcp $ProcessId | ForEach-Object { $_ | ConvertFrom-Json })
    if ($LASTEXITCODE -or $answers.Count -ne 9) { throw 'MCP 消息数量异常' }
} finally { [Console]::OutputEncoding = $oldEncoding }
for ($i = 0; $i -lt $answers.Count; $i++) {
    if ($answers[$i].id -ne $i + 1 -or $answers[$i].jsonrpc -ne '2.0') { throw 'MCP 响应编号异常' }
}
if ($answers[0].result.protocolVersion -ne '2025-06-18' -or $answers[1].result.tools.Count -ne 20 -or 'project_inspect' -notin $answers[1].result.tools.name -or 'project_snapshot' -notin $answers[1].result.tools.name -or 'project_page' -notin $answers[1].result.tools.name -or 'debug_timeline' -notin $answers[1].result.tools.name -or 'debug_crash' -notin $answers[1].result.tools.name -or 'pattern_preview' -notin $answers[1].result.tools.name -or 'edit_preview' -notin $answers[1].result.tools.name -or 'edit_commit' -notin $answers[1].result.tools.name -or 'edit_export' -notin $answers[1].result.tools.name -or 'edit_export_render_review' -notin $answers[1].result.tools.name -or 'order_read' -notin $answers[1].result.tools.name -or 'pattern_region' -notin $answers[1].result.tools.name) { throw 'MCP 握手或工具清单异常' }
$writers = @($answers[1].result.tools | Where-Object { $_.annotations.readOnlyHint -ne $true })
$badWriters = @($writers | Where-Object { $_.annotations.readOnlyHint -ne $false })
if ($writers.Count -ne 4 -or 'pattern_commit' -notin $writers.name -or 'edit_commit' -notin $writers.name -or 'edit_export' -notin $writers.name -or 'edit_export_render_review' -notin $writers.name -or
    $badWriters.Count) { throw 'MCP 写操作标注异常' }
if (!$answers[4].result.isError -or $answers[6].result.isError -or $answers[8].error.code -ne -32602) { throw 'MCP 错误映射或只读限制异常' }
$items = @(2..7 | ForEach-Object { $answers[$_].result.content[0].text | ConvertFrom-Json })
if ($items[0].result.pid -ne $ProcessId -or !$items[0].result.readOnly -or $items[1].result.channels -ne 7) { throw 'MCP 工程不符' }
$bad = $items[2]
$good = $items[4]
if ($bad.error.code -ne -32602 -or $good.result.cells.Count -ne 1 -or $good.result.row -ne 63) { throw '越界诊断异常' }
$before = $items[3].result
$after = $items[5].result
$failure = $before.entries[-1]
$fix = $after.entries[-1]
if ($failure.id -ne $bad.id -or $failure.error.code -ne -32602 -or $failure.params.row -ne 63 -or
    $failure.params.count -ne 32 -or $fix.id -ne $good.id -or !$fix.ok -or $after.latest -ne ($before.latest + 1) -or $after.fileError) {
    throw '请求与实时日志不一致'
}
$disk = @(Get-Content -LiteralPath $Trace -Tail 2 -Encoding UTF8 | ForEach-Object { $_ | ConvertFrom-Json })
if ($disk.Count -ne 2 -or $disk[0].id -ne $bad.id -or $disk[1].id -ne $good.id -or $disk[1].pid -ne $ProcessId) {
    throw '磁盘记录与调用编号不一致'
}
$checks = @(
    $messages[0]
    $messages[1]
    '{"jsonrpc":"2.0","id":10,"method":"tools/call","params":{"name":"debug_status"}}'
    '{"jsonrpc":"2.0","id":11,"method":"tools/call","params":{"name":"editor_get"}}'
    '{"jsonrpc":"2.0","id":12,"method":"tools/call","params":{"name":"debug_status"}}'
    '{"jsonrpc":"2.0","id":13,"method":"tools/call","params":{"name":"debug_timeline"}}'
)
$raw = @($checks | & $Client mcp $ProcessId | ForEach-Object { $_ | ConvertFrom-Json })
$status = ($raw[1].result.content[0].text | ConvertFrom-Json).result
$editor = ($raw[2].result.content[0].text | ConvertFrom-Json).result
$later = ($raw[3].result.content[0].text | ConvertFrom-Json).result
if ($status.modules.loaded -ne 6 -or $status.modules.failed -ne 0 -or $status.documents -ne 1 -or
    !$status.active -or $status.handles -le 0 -or $status.workingSetBytes -le 0 -or $later.sample -le $status.sample -or
    $later.cpuUs -lt $status.cpuUs -or $status.uiThread -le 0) { throw '宿主诊断值异常' }
if ($editor.total -ne 1 -or !$editor.active.documentId -or $editor.active.documentId -ne $editor.documents[0].documentId -or
    $null -eq $editor.grid -or $null -eq $editor.grid.selection.start -or $editor.grid.selection.end.Count -ne 3) { throw '工程或主题视图信息异常' }
$timeline = $raw[4].result.content[0].text | ConvertFrom-Json
$ready = $timeline.entries | Where-Object event -eq 'document.ready'
if ($timeline.pid -ne $ProcessId -or $ready.documentId -ne $editor.active.documentId -or $ready.thread -ne $status.uiThread -or
    $ready.state.revision -ne $editor.active.revision) { throw '时间线与编辑器或宿主线程不符' }
$status | ConvertTo-Json -Depth 5 -Compress
$editor | ConvertTo-Json -Depth 6 -Compress
"MCP PASS PID $ProcessId, -32602 id $($bad.id) -> OK id $($good.id)"
