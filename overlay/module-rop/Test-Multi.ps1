# 对测试进程发送窗口消息。MCP 只观察，不提供改变活动文档的指令。
param([string]$Client,[int]$ProcessId)
$ErrorActionPreference = 'Stop'
. "$PSScriptRoot\McpProbe.ps1"
function Get-TestEditor {
    [RopTestWindows]::Patterns($ProcessId)
    Start-Sleep -Milliseconds 300
    $state = Invoke-McpProbe editor_get
    if ($state.total -ne 2 -or !$state.active.documentId -or $null -eq $state.grid -or
        $state.grid.selection.start.Count -ne 3 -or $state.grid.selection.end.Count -ne 3 -or
        $state.active.documentId -notin $state.documents.documentId -or
        $state.documents[0].documentId -eq $state.documents[1].documentId) { throw "双文档或选区异常 $($state | ConvertTo-Json -Depth 5 -Compress)" }
    return $state
}
$first = Get-TestEditor
$proposal=@{pid=$ProcessId;documentId=$first.active.documentId;revision=$first.active.revision;sequence=0;pattern=0;changes=@(@{row=0;channel=0;from=61;to=62})}
[RopTestWindows]::NextDocument($ProcessId)
Start-Sleep -Milliseconds 250
$second = Get-TestEditor
if ($first.active.documentId -eq $second.active.documentId -or $second.active.documentId -notin $first.documents.documentId) { throw '活动文档没有切换' }
$region = @{documentId=$first.active.documentId;revision=$first.active.revision;pattern=0;row=0;channel=0;count=16;width=4}
$null = Invoke-McpProbe pattern_region $region -32003
$null = Invoke-McpProbe pattern_preview $proposal -32003
[RopTestWindows]::NextDocument($ProcessId)
Start-Sleep -Milliseconds 250
$again = Get-TestEditor
if ($again.active.documentId -ne $first.active.documentId -or $again.active.revision -ne $first.active.revision) { throw '切回文档后标识或修订号不一致' }
$plan=Invoke-McpProbe pattern_preview $proposal
if ($plan.shared -or $plan.references -ne 1 -or $plan.locations[0].order -ne 0 -or $plan.diff[0].before.note -ne 61) { throw '切回原文档预览异常' }
$data = Invoke-McpProbe pattern_region $region
if ($data.columns.Count -ne 4 -or $data.patternRows -ne 64 -or $data.columns[0][0].note -ne 61) { throw '矩形区域数据不符' }
for ($channel=0; $channel -lt 4; $channel++) {
    $single = Invoke-McpProbe pattern_read @{pattern=0;row=0;channel=$channel;count=16}
    if ($single.cells.Count -ne 16 -or (ConvertTo-Json -InputObject $data.columns[$channel] -Compress) -ne (ConvertTo-Json -InputObject $single.cells -Compress)) { throw "通道 $channel 回读不一致" }
}
$invalid = $region.Clone()
$invalid.revision++
$null = Invoke-McpProbe pattern_region $invalid -32003
foreach ($change in @(@{width=5},@{count=17},@{channel=6},@{row=63},@{width=0},@{unexpected=1})) {
    $invalid = $region.Clone()
    foreach ($key in $change.Keys) { $invalid[$key]=$change[$key] }
    $null = Invoke-McpProbe pattern_region $invalid -32602
}
"Multi PASS PID $ProcessId docs $($first.active.documentId) -> $($second.active.documentId) -> $($again.active.documentId), 4 x 16, -32003, -32602"
