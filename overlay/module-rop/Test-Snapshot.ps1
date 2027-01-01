param(
    [Parameter(Mandatory=$true)][string]$Client,
    [Parameter(Mandatory=$true)][int]$ProcessId,
    [string]$Session
)
$ErrorActionPreference = 'Stop'
function Invoke-Mcp([object[]]$Messages) {
    @($Messages | & $Client mcp $ProcessId | ForEach-Object { $_ | ConvertFrom-Json })
    if ($LASTEXITCODE) { throw 'MCP 客户端失败' }
}
$init = @(
    '{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-06-18","capabilities":{},"clientInfo":{"name":"snapshot-test","version":"1"}}}'
    '{"jsonrpc":"2.0","method":"notifications/initialized"}'
)
$editorReply = Invoke-Mcp ($init + '{"jsonrpc":"2.0","id":2,"method":"tools/call","params":{"name":"editor_get"}}')
if ($editorReply.Count -ne 2 -or $editorReply[1].result.isError) { throw 'editor_get 失败' }
$editor = $editorReply[1].result.content[0].text | ConvertFrom-Json
$active = $editor.result.active
if (!$active.documentId) { throw '没有活动文档' }
$request = @{
    jsonrpc = '2.0'
    id = 3
    method = 'tools/call'
    params = @{
        name = 'project_snapshot'
        arguments = @{
            pid = $ProcessId
            documentId = [uint64]$active.documentId
            revision = [uint64]$active.revision
        }
    }
} | ConvertTo-Json -Depth 8 -Compress
$snapshotReply = Invoke-Mcp ($init + $request)
if ($snapshotReply.Count -ne 2 -or $snapshotReply[1].result.isError) { throw "project_snapshot 失败 $($snapshotReply[1] | ConvertTo-Json -Depth 6 -Compress)" }
$snapshot = $snapshotReply[1].result.content[0].text | ConvertFrom-Json
$result = $snapshot.result
$required = 'overview','sequences','channels','instruments','samples','plugins','playback'
foreach ($name in $required) {
    if ($null -eq $result.sections.$name) { throw "快照缺少 $name" }
}
if ([uint32]$result.pid -ne $ProcessId -or [uint64]$result.documentId -ne [uint64]$active.documentId -or [uint64]$result.revision -ne [uint64]$active.revision) {
    throw '快照身份或修订号不一致'
}
if ([Text.Encoding]::UTF8.GetByteCount(($result | ConvertTo-Json -Depth 30 -Compress)) -gt [int]$result.maxBytes) {
    throw '快照超过声明的字节预算'
}
"Snapshot PASS PID $ProcessId sections=$($required.Count) document=$($result.documentId) revision=$($result.revision)"
if ($Session) {
    & "$PSScriptRoot\Test-AiSession.ps1" -Session $Session -ProcessId $ProcessId -Snapshot $result
}
$requestObject = $request | ConvertFrom-Json
$requestObject.id = 4
Add-Member -InputObject $requestObject.params.arguments -MemberType NoteProperty -Name sections -Value @('overview','instruments','plugins')
$selectedReply = Invoke-Mcp ($init + (($requestObject | ConvertTo-Json -Depth 8 -Compress)))
if ($selectedReply.Count -ne 2 -or $selectedReply[1].result.isError) { throw 'project_snapshot 分区筛选失败' }
$selected = ($selectedReply[1].result.content[0].text | ConvertFrom-Json).result
if ($selected.sections.PSObject.Properties.Name.Count -ne 3 -or $selected.sections.overview -eq $null -or $selected.sections.instruments -eq $null -or $selected.sections.plugins -eq $null) {
    throw 'project_snapshot 分区筛选结果异常'
}
"Snapshot SELECT PASS PID $ProcessId sections=3"
$pageObject = @{
    jsonrpc = '2.0'
    id = 5
    method = 'tools/call'
    params = @{
        name = 'project_page'
        arguments = @{
            view = 'sequences'
            start = 0
            count = 1
            pid = $ProcessId
            documentId = [uint64]$active.documentId
            revision = [uint64]$active.revision
        }
    }
} | ConvertTo-Json -Depth 8 -Compress
$pageReply = Invoke-Mcp ($init + $pageObject)
if ($pageReply.Count -ne 2 -or $pageReply[1].result.isError) { throw 'project_page 失败' }
$page = ($pageReply[1].result.content[0].text | ConvertFrom-Json).result
if ($page.items.Count -ne 1 -or $page.start -ne 0 -or $null -eq $page.total) { throw 'project_page 分页结果异常' }
"Snapshot PAGE PASS PID $ProcessId view=sequences count=1"
$pageArgs = @{
    view = 'channels'
    start = 0
    count = 3
    pid = $ProcessId
    documentId = [uint64]$active.documentId
    revision = [uint64]$active.revision
}
$pageResults = @()
for ($pageIndex = 0; $pageIndex -lt 3; $pageIndex++) {
    $pageRequest = @{
        jsonrpc = '2.0'
        id = 10 + $pageIndex
        method = 'tools/call'
        params = @{ name = 'project_page'; arguments = $pageArgs }
    } | ConvertTo-Json -Depth 8 -Compress
    $pageResponse = Invoke-Mcp ($init + $pageRequest)
    if ($pageResponse.Count -ne 2 -or $pageResponse[1].result.isError) { throw "project_page 连续读取失败 page=$pageIndex" }
    $pageResults += ($pageResponse[1].result.content[0].text | ConvertFrom-Json).result
    if ($pageIndex -lt 2) { $pageArgs.start = [uint32]$pageResults[$pageIndex].next }
}
$allChannels = @($pageResults | ForEach-Object { $_.items })
if ($pageResults[0].total -ne 7 -or $pageResults[1].total -ne 7 -or $pageResults[2].total -ne 7 -or
    $allChannels.Count -ne 7 -or $allChannels[0].index -ne 0 -or $allChannels[6].index -ne 6 -or $null -ne $pageResults[2].next) {
    throw 'project_page 连续分页存在缺口、重复或游标错误'
}
"Snapshot CONTINUATION PASS PID $ProcessId pages=3 items=7"
$pageArgs.revision = [uint64]$active.revision + 1
$staleRequest = @{
    jsonrpc = '2.0'
    id = 20
    method = 'tools/call'
    params = @{ name = 'project_page'; arguments = $pageArgs }
} | ConvertTo-Json -Depth 8 -Compress
$staleReply = Invoke-Mcp ($init + $staleRequest)
$staleBody = ($staleReply[1].result.content[0].text | ConvertFrom-Json)
if (!$staleReply[1].result.isError -or $staleBody.error.code -ne -32003) { throw 'project_page 未拒绝过期修订号' }
"Snapshot STALE PASS PID $ProcessId revisionRejected=true"
$requestObject.id = 6
Add-Member -InputObject $requestObject.params.arguments -MemberType NoteProperty -Name maxBytes -Value 7001
$invalidBudgetReply = Invoke-Mcp ($init + (($requestObject | ConvertTo-Json -Depth 8 -Compress)))
$invalidBudget = ($invalidBudgetReply[1].result.content[0].text | ConvertFrom-Json)
if (!$invalidBudgetReply[1].result.isError -or $invalidBudget.error.code -ne -32602) { throw 'project_snapshot 未拒绝超出范围的预算' }
"Snapshot BUDGET PASS PID $ProcessId invalidBudgetRejected=true"
