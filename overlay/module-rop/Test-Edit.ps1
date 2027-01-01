# 由 Test-Instance 创建独立进程和临时工程。所有修改均走 Tracker 界面原有命令。
param([string]$Client,[int]$ProcessId)
$ErrorActionPreference = 'Stop'
. "$PSScriptRoot\McpProbe.ps1"
function Invoke-EditorCommand([int]$Number) {
    [RopTestWindows]::Command($ProcessId,$Number)
    Start-Sleep -Milliseconds 250
    return Invoke-McpProbe editor_get
}
function Read-TestColumn {
    $cells = foreach ($row in 0,32) {
        $part = Invoke-McpProbe pattern_read @{pattern=0;channel=0;row=$row;count=32}
        $part.cells
    }
    if ($cells.Count -ne 64) { throw '回读列长度异常' }
    return $cells
}
$state = Invoke-EditorCommand 32782
$id = $state.active.documentId
$revision = $state.active.revision
if (!$id -or $state.total -ne 1 -or $state.active.modified -or $null -eq $state.grid -or
    $state.grid.pattern -ne 0 -or $state.grid.order -ne 0 -or $state.grid.channel -ne 0) { throw '编辑起点异常' }
$first = Invoke-McpProbe order_read @{count=2}
$cursor = @{start=$first.next;count=2;sequence=$first.sequence;documentId=$id;revision=$revision}
$last = Invoke-McpProbe order_read $cursor
$items = @($first.entries)+@($last.entries)
if ($first.total -ne 4 -or $first.next -ne 2 -or $null -ne $last.next -or $first.documentId -ne $id -or
    $first.revision -ne $revision -or ($items.kind -join ',') -ne 'pattern,skip,stop,pattern' -or
    ($items.order -join ',') -ne '0,1,2,3' -or $null -ne $items[1].pattern -or $null -ne $items[2].pattern) { throw "顺序表异常 $($items | ConvertTo-Json -Compress)" }
foreach ($index in 0,3) {
    if ($items[$index].pattern -ne 0 -or $items[$index].rows -ne 64 -or $items[$index].references -ne 2) { throw '复用判断异常' }
}
foreach ($key in 'documentId','sequence','revision') {
    $bad=$cursor.Clone()
    $bad[$key]++
    $null=Invoke-McpProbe order_read $bad -32003
}
foreach ($bad in @(@{start=1},@{start=-1},@{count=0},@{count=33},@{documentId=$id},@{extra=1})) {
    $null=Invoke-McpProbe order_read $bad -32602
}
$end=$cursor.Clone()
$end.start=4
if ((Invoke-McpProbe order_read $end).entries.Count -ne 0) { throw '顺序表末页异常' }
$end.start=5
$null=Invoke-McpProbe order_read $end -32602
"Edit PASS orders 0 / skip / stop / 0, references=2, paging OK"
# 选择整个主题，再缩小为第一个通道。包含末行、末通道和效果参数子列。
$whole = Invoke-EditorCommand 0xE12A
$one = Invoke-EditorCommand 32799
if (($whole.grid.selection.start -join ',') -ne '0,0,0' -or ($whole.grid.selection.end -join ',') -ne '63,6,4' -or
    ($one.grid.selection.start -join ',') -ne '0,0,0' -or ($one.grid.selection.end -join ',') -ne '63,0,4' -or
    $whole.active.revision -ne $revision -or $one.active.revision -ne $revision) { throw "选区异常 $($whole.grid | ConvertTo-Json -Compress) $($one.grid | ConvertTo-Json -Compress)" }
"Edit PASS selection [0,0,0]..[63,6,4] -> [63,0,4]"
$before = @(Read-TestColumn)
if ($before[0].note -ne 61) { throw '测试工程首格不符' }
$hello=Invoke-McpProbe rop_hello
if ('pattern.preview' -notin $hello.methods -or !$hello.readOnly -or $hello.maxPreviewCells -ne 32) { throw '缺少只读音符提案服务' }
$proposal=@{pid=$ProcessId;documentId=$id;revision=$revision;sequence=$first.sequence;pattern=0;changes=@(
    @{row=0;channel=0;from=61;to=62},@{row=1;channel=0;from=0;to=63})}
$plan=Invoke-McpProbe pattern_preview $proposal
if (!$plan.readOnly -or !$plan.shared -or $plan.references -ne 2 -or ($plan.locations.order -join ',') -ne '0,3' -or
    $plan.truncated -or $plan.diff.Count -ne 2 -or $plan.diff[0].before.note -ne 61 -or $plan.diff[0].after.note -ne 62 -or
    $plan.diff[1].before.note -ne 0 -or $plan.diff[1].after.note -ne 63) { throw '预览差异或引用位置不符' }
foreach ($i in 0,1) {
    foreach ($key in 'instr','volcmd','vol','command','param') {
        if ($plan.diff[$i].before.$key -ne $before[$i].$key -or $plan.diff[$i].after.$key -ne $before[$i].$key) { throw "预览改变了 $key" }
    }
}
$trace=(Invoke-McpProbe rop_logs).entries[-1]
if ($trace.method -ne 'pattern.preview' -or $trace.params.count -ne 2 -or ($trace | ConvertTo-Json -Depth 8) -match '"(changes|from|to|diff)"') { throw '预览日志不符' }
if ($plan.previewId -or 'pattern.commit' -in $hello.methods) { throw '默认只读会话意外获得写权限' }
$null=Invoke-McpProbe pattern_commit @{pid=$ProcessId;documentId=$id;revision=$revision;previewId=('0'*32);allowShared=$true} -32004
$editHello=Invoke-McpProbe rop_hello
if ($editHello.editPlanMaxOperations -ne 4 -or $editHello.editPlanCommittable -ne $false) { throw '统一计划能力声明异常' }
$editPlan=@{target='plan';pid=$ProcessId;documentId=$id;revision=$revision;operations=@(
    @{target='pattern.notes';sequence=$first.sequence;pattern=0;changes=@(@{row=0;channel=0;from=61;to=62})},
    @{target='message';after='plan preview'})}
$combined=Invoke-McpProbe edit_preview $editPlan
if (!$combined.readOnly -or $combined.target -ne 'plan' -or $combined.operationCount -ne 2 -or $combined.committable -or
    $combined.items.Count -ne 2 -or $combined.items[0].diff[0].before.note -ne 61 -or
    $combined.items[0].diff[0].after.note -ne 62 -or $combined.items[1].after -ne 'plan preview' -or
    $combined.previewId -or $combined.items[0].previewId) { throw "统一计划预览内容或只读保护异常 $($combined | ConvertTo-Json -Depth 12 -Compress)" }
$badPlan=$editPlan.Clone()
$badPlan.revision++
$null=Invoke-McpProbe edit_preview $badPlan -32003
$badPlan=$editPlan.Clone()
$badPlan.operations=@($editPlan.operations[0],@{target='pattern.notes';sequence=$first.sequence;pattern=0;changes=@(@{row=0;channel=0;from=61;to=63})})
$null=Invoke-McpProbe edit_preview $badPlan -32602
$badPlan=$editPlan.Clone()
$badPlan.operations=@($editPlan.operations[0],$editPlan.operations[1],@{target='message';after='second message'})
$null=Invoke-McpProbe edit_preview $badPlan -32602
$afterPlan=Invoke-McpProbe editor_get
if ($afterPlan.active.revision -ne $revision -or $afterPlan.active.modified -or
    ((Read-TestColumn) | ConvertTo-Json -Compress) -ne ($before | ConvertTo-Json -Compress)) { throw '统一计划预览改变了工程' }
'Edit PASS unified plan preview, stale identity, duplicate target and overlapping notes rejected, no writes'
foreach ($key in 'pid','documentId','revision','sequence') {
    $bad=$proposal.Clone()
    $bad[$key]++
    $null=Invoke-McpProbe pattern_preview $bad -32003
}
$bad=$proposal.Clone()
$bad.changes=@($proposal.changes[0],@{row=1;channel=0;from=61;to=62})
$null=Invoke-McpProbe pattern_preview $bad -32003
foreach ($change in @(@{row=0;channel=0;from=61;to=64},@{row=64;channel=0;from=0;to=62},
    @{row=1;channel=7;from=0;to=62},@{row=1;channel=0;from=0;to=255},@{row=1;channel=0;from=0;to=62;instr=2},
    @{row=1;channel=0;from=0;to=0},@{row=1;channel=0;from=0;to=-1})) {
    $bad.changes=@($proposal.changes[0],$change)
    $null=Invoke-McpProbe pattern_preview $bad -32602
}
$bad.changes=@()
$null=Invoke-McpProbe pattern_preview $bad -32602
$bad.changes=@(foreach ($row in 0..31) {
    $old=$before[$row].note
    $new=if ($old -eq 0) { 61 } else { 0 }
    @{row=$row;channel=0;from=$old;to=$new}
})
$full=Invoke-McpProbe pattern_preview $bad
if ($full.diff.Count -ne 32 -or $full.diff[0].after.note -ne 0 -or $full.diff[31].row -ne 31) { throw '满批预览不完整' }
$bad.changes+=@{row=32;channel=0;from=0;to=62}
$null=Invoke-McpProbe pattern_preview $bad -32602
$now=Invoke-McpProbe editor_get
if ($now.active.revision -ne $revision -or $now.active.modified -or
    ((Read-TestColumn) | ConvertTo-Json -Compress) -ne ($before | ConvertTo-Json -Compress)) { throw '预览改动了工程' }
"Edit PASS preview 61->62 and 0->63, references=2, rejected stale and invalid batches, unchanged"
$transposed = $before | ConvertTo-Json -Depth 5 | ConvertFrom-Json
foreach ($cell in $transposed) {
    if ($cell.note -ge 1 -and $cell.note -lt 120) { $cell.note++ }
}
$revisions=@($revision)
$notes=@($before[0].note)
foreach ($step in @(@{cmd=32840;up=$true},@{cmd=0xE12B;up=$false},@{cmd=0xE12C;up=$true},@{cmd=0xE12B;up=$false})) {
    $next = Invoke-EditorCommand $step.cmd
    $actual = @(Read-TestColumn)
    $expected = if ($step.up) { $transposed } else { $before }
    "命令 $($step.cmd) 修订 $($next.active.revision) 首音 $($actual[0].note)"
    if ($next.active.documentId -ne $id -or $next.active.revision -le $revision -or
        ($actual | ConvertTo-Json -Compress) -ne ($expected | ConvertTo-Json -Compress)) { throw '编辑或撤销后整列内容或修订号异常' }
    $null=Invoke-McpProbe order_read $cursor -32003
    $null=Invoke-McpProbe pattern_region @{documentId=$id;revision=$revision;row=0;channel=0;pattern=0;count=1;width=1} -32003
    $null=Invoke-McpProbe pattern_preview $proposal -32003
    $revision=$next.active.revision
    $cursor.revision=$revision
    $page=Invoke-McpProbe order_read $cursor
    if ($page.entries[1].pattern -ne 0 -or $page.entries[1].references -ne 2) { throw '编辑后引用关系异常' }
    $revisions+=$revision
    $notes+=$actual[0].note
}
"Edit PASS 64 cells, revision $($revisions -join ' -> '), note $($notes -join ' -> '), stale=-32003"
