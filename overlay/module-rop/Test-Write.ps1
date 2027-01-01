# 写入隔离测试。只操作本次启动的临时副本，另一个工程用于验证授权隔离。
param([string]$Client,[int]$ProcessId)
$ErrorActionPreference = 'Stop'
. "$PSScriptRoot\McpProbe.ps1"
function Invoke-GridCommand([int]$Number) {
    [RopTestWindows]::Command($ProcessId,$Number)
    Start-Sleep -Milliseconds 250
    return Invoke-McpProbe editor_get
}
function Read-Grid([long]$Revision) {
    return Invoke-McpProbe pattern_region @{documentId=$doc;revision=$Revision;pattern=0;row=0;channel=0;count=16;width=4}
}
function Assert-Grid($State,$Expected) {
    if ($State.active.documentId -ne $doc) { throw '文档已切换' }
    $actual = Read-Grid $State.active.revision
    if ((ConvertTo-Json -InputObject $actual.columns -Depth 6 -Compress) -ne
        (ConvertTo-Json -InputObject $Expected.columns -Depth 6 -Compress)) { throw "区域回读不符，修订 $($State.active.revision)" }
}
function New-CommitRequest {
    $preview = Invoke-McpProbe pattern_preview $proposal
    if ($preview.previewId -notmatch '^[0-9a-f]{32}$' -or $preview.expiresInMs -ne 120000 -or !$preview.shared -or
        $preview.references -ne 2 -or $preview.diff.Count -ne 32) { throw '预览授权或复用信息异常' }
    return @{pid=$ProcessId;documentId=$doc;revision=$proposal.revision;previewId=$preview.previewId;allowShared=$true}
}
$start = Invoke-GridCommand 32782
$doc = $start.active.documentId
$hello = Invoke-McpProbe rop_hello
if ($start.total -ne 2 -or $null -eq $start.grid -or $start.grid.pattern -ne 0 -or $hello.readOnly -or
    'pattern.commit' -notin $hello.methods -or !$hello.editPlanCommittable -or (Invoke-McpProbe order_read).entries[0].references -ne 2) { throw '授权副本或主题不符' }
$before = Read-Grid $start.active.revision
$expected = $before | ConvertTo-Json -Depth 8 | ConvertFrom-Json
# 四个通道间隔取格，未选中的 32 格和所有非音符字段都必须保持原状。
$changes = @(foreach ($row in 0..15) {
    foreach ($channel in 0..3) {
        if (($row+$channel)%2) { continue }
        $old = $before.columns[$channel][$row].note
        $new = if ($old) { 0 } else { 62 }
        $expected.columns[$channel][$row].note = $new
        @{row=$row;channel=$channel;from=$old;to=$new}
    }
})
$proposal = @{pid=$ProcessId;documentId=$doc;revision=$start.active.revision;sequence=0;pattern=0;changes=$changes}
$request = New-CommitRequest
[RopTestWindows]::NextDocument($ProcessId)
Start-Sleep -Milliseconds 250
if (!(Invoke-McpProbe rop_hello).readOnly -or (Invoke-McpProbe editor_get).active.documentId -eq $doc) { throw '跨工程继承了权限' }
$null = Invoke-McpProbe pattern_commit $request -32004
[RopTestWindows]::NextDocument($ProcessId)
Start-Sleep -Milliseconds 250
$again = Invoke-GridCommand 32782
Assert-Grid $again $before
$bad = $proposal.Clone()
$bad.changes = @($changes[0..30]) + @(@{row=64;channel=0;from=0;to=60})
$null = Invoke-McpProbe pattern_preview $bad -32602
$null = Invoke-McpProbe pattern_commit $request -32003
$request = New-CommitRequest
$request.allowShared = $false
$null = Invoke-McpProbe pattern_commit $request -32004
$request.allowShared = $true
$null = Invoke-McpProbe pattern_commit $request -32003
foreach ($key in 'pid','documentId','revision') {
    $bad = New-CommitRequest
    $bad[$key]++
    $null = Invoke-McpProbe pattern_commit $bad -32003
}
$bad = New-CommitRequest
$bad.changes = $changes
$null = Invoke-McpProbe pattern_commit $bad -32602
$oldRequest = New-CommitRequest
$request = New-CommitRequest
$null = Invoke-McpProbe pattern_commit $oldRequest -32003
$clean = Invoke-McpProbe editor_get
Assert-Grid $clean $before
if ($clean.active.modified -or $clean.active.revision -ne $start.active.revision) { throw '拒绝路径改变了工程' }
'Write PASS scope, invalid last cell, shared guard, wrong identity, altered and replaced preview rejected'
$result = Invoke-McpProbe pattern_commit $request
if (!$result.verified -or $result.count -ne 32 -or $result.cells.Count -ne 32 -or $result.previousRevision -ne $proposal.revision -or
    $result.revision -le $result.previousRevision -or $result.documentId -ne $doc) { throw '提交结果不完整' }
for ($i=0; $i -lt 32; $i++) {
    $cell = $result.cells[$i]
    $c = $changes[$i]
    if (!$cell.verified -or $cell.row -ne $c.row -or $cell.channel -ne $c.channel -or
        ($cell.after | ConvertTo-Json -Compress) -ne ($expected.columns[$c.channel][$c.row] | ConvertTo-Json -Compress)) { throw "第 $i 格回读失败" }
}
$trace = (Invoke-McpProbe rop_logs).entries
if ($trace[-1].method -ne 'pattern.commit' -or !$trace[-1].params.verified -or $trace[-1].params.count -ne 32 -or
    $trace[-1].newRevision -ne $result.revision -or ($trace | ConvertTo-Json -Depth 8) -match '"(changes|previewId|diff|cells|note|from|to)"') { throw '提交日志内容异常' }
$null = Invoke-McpProbe pattern_commit $request -32003
$written = Invoke-McpProbe editor_get
if (!$written.active.modified -or $written.active.revision -ne $result.revision) { throw '写入后编辑器状态异常' }
Assert-Grid $written $expected
"Write PASS PID $ProcessId document $doc, 32 changes in 4 channels, 64 cells checked, replay rejected"
# 反向预览后先执行一次原生撤销，检验已签发的提案也会被宿主拒绝。
$proposal.revision = $written.active.revision
foreach ($c in $changes) { $old=$c.from; $c.from=$c.to; $c.to=$old }
$stale = New-CommitRequest
$undo = Invoke-GridCommand 0xE12B
$null = Invoke-McpProbe pattern_commit $stale -32003
Assert-Grid $undo $before
$redo = Invoke-GridCommand 0xE12C
Assert-Grid $redo $expected
$last = Invoke-GridCommand 0xE12B
Assert-Grid $last $before
if ($undo.active.revision -le $written.active.revision -or $redo.active.revision -le $undo.active.revision -or
    $last.active.revision -le $redo.active.revision) { throw '撤销重做修订号异常' }
"Write PASS commit / undo / redo / undo, stale rejected, revisions $($start.active.revision) -> $($written.active.revision) -> $($undo.active.revision) -> $($redo.active.revision) -> $($last.active.revision)"

function New-AtomicPlanPreview {
    $state=Invoke-McpProbe editor_get
    $message=Invoke-McpProbe edit_preview @{target='message';pid=$ProcessId;documentId=$doc;revision=$state.active.revision;after='atomic-plan'}
    $afterMessage=$message.before + ' atomic-plan'
    $from=$before.columns[0][0].note
    $to=if($from -eq 62){63}else{62}
    $operations=@(
        @{target='pattern.notes';sequence=0;pattern=0;changes=@(@{row=0;channel=0;from=$from;to=$to})},
        @{target='message';after=$afterMessage}
    )
    $preview=Invoke-McpProbe edit_preview @{target='plan';pid=$ProcessId;documentId=$doc;revision=$state.active.revision;operations=$operations}
    if (!$preview.committable -or $preview.previewId -notmatch '^[0-9a-f]{32}$' -or $preview.operationCount -ne 2) { throw '原子计划没有签发有效预览凭据' }
    return @{preview=$preview;beforeMessage=$message.before;afterMessage=$afterMessage;from=$from;to=$to;revision=$state.active.revision}
}
$atomic=New-AtomicPlanPreview
$atomicRequest=@{target='plan';pid=$ProcessId;documentId=$doc;revision=$atomic.revision;previewId=$atomic.preview.previewId;allowShared=$false}
$null=Invoke-McpProbe edit_commit $atomicRequest -32004
$atomic=New-AtomicPlanPreview
$atomicRequest=@{target='plan';pid=$ProcessId;documentId=$doc;revision=$atomic.revision;previewId=$atomic.preview.previewId;allowShared=$true}
$atomicResult=Invoke-McpProbe edit_commit $atomicRequest
$atomicExpected=$before | ConvertTo-Json -Depth 8 | ConvertFrom-Json
$atomicExpected.columns[0][0].note=$atomic.to
if (!$atomicResult.verified -or !$atomicResult.messageVerified -or $atomicResult.count -ne 1 -or
    $atomicResult.cells[0].after.note -ne $atomic.to -or $atomicResult.message -ne $atomic.afterMessage) { throw '联合事务提交回读不符' }
$atomicWritten=Invoke-McpProbe editor_get
Assert-Grid $atomicWritten $atomicExpected
$messageCheck=Invoke-McpProbe edit_preview @{target='message';pid=$ProcessId;documentId=$doc;revision=$atomicWritten.active.revision;after=$atomic.afterMessage}
if ($messageCheck.before -ne $atomic.afterMessage) { throw '联合事务备注回读不符' }
$atomicUndo=Invoke-GridCommand 0xE12B
Assert-Grid $atomicUndo $before
$messageCheck=Invoke-McpProbe edit_preview @{target='message';pid=$ProcessId;documentId=$doc;revision=$atomicUndo.active.revision;after=$atomic.afterMessage}
if ($messageCheck.before -ne $atomic.beforeMessage) { throw '单次撤销没有同时恢复备注' }
$atomicRedo=Invoke-GridCommand 0xE12C
Assert-Grid $atomicRedo $atomicExpected
$messageCheck=Invoke-McpProbe edit_preview @{target='message';pid=$ProcessId;documentId=$doc;revision=$atomicRedo.active.revision;after=$atomic.afterMessage}
if ($messageCheck.before -ne $atomic.afterMessage) { throw '单次重做没有同时恢复备注' }
"Write PASS atomic plan, shared guard, note/message commit, one-step undo and redo, revision $($atomic.revision) -> $($atomicResult.revision) -> $($atomicUndo.active.revision) -> $($atomicRedo.active.revision)"
