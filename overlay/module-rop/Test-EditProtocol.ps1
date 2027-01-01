# 1G-5 统一快速写入协议专项验证。只操作 Start-WriteSandbox 创建的临时副本。
param([string]$Client,[int]$ProcessId)
$ErrorActionPreference = 'Stop'
[Console]::OutputEncoding = [Text.UTF8Encoding]::new($false)
$OutputEncoding = [Text.UTF8Encoding]::new($false)
. "$PSScriptRoot\McpProbe.ps1"

function Assert-Equal($Actual, $Expected, [string]$Message) {
    if ($Actual -ne $Expected) { throw "$Message。实际=$Actual，期望=$Expected" }
}
function Normalize-LineEndings([string]$Text) {
    return ($Text -replace "`r`n", "`n" -replace "`r", "`n")
}

$hello = Invoke-McpProbe rop_hello
if ('edit.preview' -notin $hello.methods -or 'edit.commit' -notin $hello.methods -or
    'message' -notin $hello.editTargets -or 'pattern.notes' -notin $hello.editTargets) {
    throw '统一编辑入口未在 rop.hello 中声明'
}

$state = Invoke-McpProbe editor_get
if ($null -eq $state.active) { throw '没有活动工程' }
$doc = $state.active.documentId
$revision = $state.active.revision

$beforePage = Invoke-McpProbe project_inspect @{view='message'}
$beforeText = [string]$beforePage.text
$marker = "1G-5 中文快速写入 $([DateTime]::Now.ToString('HHmmssfff'))`n第二行：统一编辑入口"
$preview = Invoke-McpProbe edit_preview @{target='message';pid=$ProcessId;documentId=$doc;revision=$revision;after=$marker}
if ($preview.target -ne 'message' -or $preview.readOnly -ne $true -or
    (Normalize-LineEndings $preview.before) -cne (Normalize-LineEndings $beforeText) -or $preview.after -ne $marker -or
    $preview.previewId -notmatch '^[0-9a-f]{32}$') { throw '备注预览结果不完整' }

$commit = Invoke-McpProbe edit_commit @{target='message';pid=$ProcessId;documentId=$doc;revision=$revision;previewId=$preview.previewId}
if ($commit.target -ne 'message' -or !$commit.verified -or $commit.previousRevision -ne $revision -or
    $commit.revision -le $revision -or $commit.after -ne $marker) { throw '备注提交或立即回读失败' }
$readPage = Invoke-McpProbe project_inspect @{view='message'}
Assert-Equal (Normalize-LineEndings ([string]$readPage.text)) (Normalize-LineEndings $marker) '备注回读内容不符'

$null = Invoke-McpProbe edit_commit @{target='message';pid=$ProcessId;documentId=$doc;revision=$revision;previewId=$preview.previewId} -32003
$null = Invoke-McpProbe edit_preview @{target='message';pid=$ProcessId;documentId=$doc;revision=($commit.revision + 1);after=$marker} -32003
$bad = Invoke-McpProbe edit_preview @{target='message';pid=$ProcessId;documentId=$doc;revision=$commit.revision;after=@('x')} -32602

$region = Invoke-McpProbe pattern_region @{documentId=$doc;revision=$commit.revision;pattern=0;row=0;channel=0;count=1;width=1}
$oldNote = [int]$region.columns[0][0].note
$newNote = if ($oldNote -eq 0) { 62 } else { 0 }
$noteProposal = @{target='pattern.notes';pid=$ProcessId;documentId=$doc;revision=$commit.revision;sequence=0;pattern=0;changes=@(@{row=0;channel=0;from=$oldNote;to=$newNote})}
$notePreview = Invoke-McpProbe edit_preview $noteProposal
if ($notePreview.target -ne 'pattern.notes' -or $notePreview.diff.Count -ne 1 -or
    $notePreview.diff[0].before.note -ne $oldNote -or $notePreview.diff[0].after.note -ne $newNote) { throw '主题音符统一预览失败' }
$noteCommit = Invoke-McpProbe edit_commit (@{target='pattern.notes';pid=$ProcessId;documentId=$doc;revision=$commit.revision;previewId=$notePreview.previewId;allowShared=$true})
if ($noteCommit.target -ne 'pattern.notes' -or !$noteCommit.verified -or $noteCommit.revision -le $commit.revision) {
    throw '主题音符统一提交失败'
}
$afterRegion = Invoke-McpProbe pattern_region @{documentId=$doc;revision=$noteCommit.revision;pattern=0;row=0;channel=0;count=1;width=1}
Assert-Equal ([int]$afterRegion.columns[0][0].note) $newNote '主题音符回读内容不符'

$dev = Split-Path -Parent $Client
$exportPath = Join-Path $dev ("AI导出-{0}-{1}.it" -f $ProcessId,[guid]::NewGuid().ToString('N'))
try {
    $export = Invoke-McpProbe edit_export @{pid=$ProcessId;documentId=$doc;revision=$noteCommit.revision;path=$exportPath}
    if ($export.path -ne $exportPath -or $export.bytes -le 4 -or !$export.activeDocumentModified -or !(Test-Path -LiteralPath $exportPath)) {
        throw '内存工程导出结果不完整或活动工程状态被改变'
    }
    $signature = [Text.Encoding]::ASCII.GetString([IO.File]::ReadAllBytes($exportPath)[0..3])
    Assert-Equal $signature 'IMPM' '导出文件不是可识别的 IT 模块'
    $exportHash = (Get-FileHash -LiteralPath $exportPath).Hash
    $null = Invoke-McpProbe edit_export @{pid=$ProcessId;documentId=$doc;revision=$noteCommit.revision;path=$exportPath} -32007
    Assert-Equal (Get-FileHash -LiteralPath $exportPath).Hash $exportHash '拒绝覆盖后目标文件发生变化'
    $afterExportState = Invoke-McpProbe editor_get
    Assert-Equal ([uint64]$afterExportState.active.revision) ([uint64]$noteCommit.revision) '导出后文档修订号变化'

    $workflowModulePath = Join-Path $dev ("AI工作流导出-{0}-{1}.it" -f $ProcessId,[guid]::NewGuid().ToString('N'))
    $renderOutput = Join-Path $dev ("AI导出试听-{0}-{1}.wav" -f $ProcessId,[guid]::NewGuid().ToString('N'))
    $renderLog = "$renderOutput.rop-render.jsonl"
    try {
        $arguments = @{pid=$ProcessId;documentId=$doc;revision=$noteCommit.revision;path=$workflowModulePath;output=$renderOutput;samplerate=48000;channels=2;subsong=0;timeoutMs=120000}
        $messages = @(
            '{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-06-18","capabilities":{},"clientInfo":{"name":"edit-export-test","version":"1"}}}'
            '{"jsonrpc":"2.0","method":"notifications/initialized"}'
            (@{jsonrpc='2.0';id=2;method='tools/call';params=@{name='edit_export_render_review';arguments=$arguments}} | ConvertTo-Json -Depth 8 -Compress)
        )
        $responses = @($messages | & $Client mcp $ProcessId | ForEach-Object { $_ | ConvertFrom-Json })
        if ($LASTEXITCODE -or $responses.Count -ne 2 -or $responses[1].result.isError) {
            throw "MCP 导出试听流程调用失败 $($responses | ConvertTo-Json -Depth 8 -Compress)"
        }
        $workflow = $responses[1].result.content[0].text | ConvertFrom-Json
        if ($workflow.export.path -ne $workflowModulePath -or $workflow.render.status -ne 'completed' -or $workflow.render.output.frames -le 0 -or
            $workflow.render.output.sampleRate -ne 48000 -or $workflow.render.output.channels -ne 2 -or !(Test-Path -LiteralPath $renderOutput) -or
            $workflow.review.status -ne 'reviewed' -or $workflow.review.checks.Count -lt 6 -or $workflow.review.score -lt 0 -or
            $workflow.review.score -gt 100 -or $null -eq $workflow.review.passed -or !(Test-Path -LiteralPath $renderLog)) {
            throw '单次 MCP 导出、渲染和复核结果不完整'
        }
    } finally {
        foreach ($file in @($workflowModulePath,$renderOutput,$renderLog)) {
            if ($file -and (Test-Path -LiteralPath $file)) { Remove-Item -LiteralPath $file -Force }
        }
    }
} finally {
    if (Test-Path -LiteralPath $exportPath) { Remove-Item -LiteralPath $exportPath -Force }
}

$trace = @(Invoke-McpProbe rop_logs).entries
if ($trace.Count -lt 2 -or ($trace.method -notcontains 'edit.preview') -or ($trace.method -notcontains 'edit.commit') -or ($trace.method -notcontains 'edit.export')) {
    throw 'ROP 日志没有记录统一编辑调用'
}
"EditProtocol PASS message UTF-8/multiline verified, stale replay rejected, pattern.notes verified, safe export verified, revisions $revision -> $($commit.revision) -> $($noteCommit.revision)"
