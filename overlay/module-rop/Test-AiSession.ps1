# 1G-6.1 AI 会话代理专项验证。只读取当前开发副本，不执行写入。
param([Parameter(Mandatory=$true)][string]$Session,[Parameter(Mandatory=$true)][int]$ProcessId,[object]$Snapshot)
$ErrorActionPreference = 'Stop'
[Console]::OutputEncoding = [Text.UTF8Encoding]::new($false)

$psi = [Diagnostics.ProcessStartInfo]::new()
$psi.FileName = (Resolve-Path $Session).Path
$psi.UseShellExecute = $false
$psi.CreateNoWindow = $true
$psi.RedirectStandardInput = $true
$psi.RedirectStandardOutput = $true
$psi.RedirectStandardError = $true
$psi.StandardOutputEncoding = [Text.UTF8Encoding]::new($false)
$proxy = [Diagnostics.Process]::Start($psi)
$requestId = 0
function Invoke-Session([string]$Method,[hashtable]$Params=@{}) {
    $script:requestId++
    $request = @{protocol='1G-6.1';requestId=$script:requestId;method=$Method}
    foreach($key in $Params.Keys) { $request[$key] = $Params[$key] }
    $proxy.StandardInput.WriteLine(($request | ConvertTo-Json -Depth 8 -Compress))
    $proxy.StandardInput.Flush()
    $line = $proxy.StandardOutput.ReadLine()
    if ([string]::IsNullOrEmpty($line)) { throw "会话代理没有响应 $Method" }
    $reply = $line | ConvertFrom-Json
    if ($reply.requestId -ne $script:requestId) { throw "会话响应编号异常 $Method" }
    return $reply
}
try {
    $start = Invoke-Session session.start @{targetPid=$ProcessId;client='OpenMPT AI Panel'}
    if (!$start.ok -or $start.state -ne 'active' -or !$start.readOnly -or !$start.sessionId) { throw '会话启动结果异常' }
    $sid = $start.sessionId
    $beat = Invoke-Session session.heartbeat @{sessionId=$sid}
    if (!$beat.ok -or $beat.sessionId -ne $sid -or $beat.targetPid -ne $ProcessId) { throw '心跳结果异常' }
    $context = Invoke-Session context.read @{sessionId=$sid}
    if (!$context.ok -or $context.context.sessionId -ne $sid -or !$context.context.documentId -or
        $null -eq $context.context.revision -or $null -eq $context.context.views.overview -or
        $null -eq $context.context.views.message -or $null -eq $context.context.views.orders) {
        throw '只读工程上下文不完整'
    }
    if ($Snapshot -and ($Snapshot.pid -ne $beat.targetPid -or $Snapshot.documentId -ne $context.context.documentId -or
        $Snapshot.revision -ne $context.context.revision)) { throw '会话上下文与 MCP 快照身份或修订号不一致' }
    $bad = Invoke-Session session.heartbeat @{sessionId=('0' * 32)}
    if ($bad.ok -or $bad.error.code -ne -32003) { throw '错误会话身份未被拒绝' }
    $status = Invoke-Session session.status
    if (!$status.ok -or $status.state -ne 'active') { throw '活动状态异常' }
    $stop = Invoke-Session session.stop @{sessionId=$sid}
    if (!$stop.ok -or $stop.state -ne 'stopped') { throw '会话停止结果异常' }
    $after = Invoke-Session session.status
    if (!$after.ok -or $after.state -ne 'stopped') { throw '停止后状态异常' }
    "AiSession PASS protocol=1G-6.1 document=$($context.context.documentId) revision=$($context.context.revision) views=overview,message,orders heartbeat/identity/stop verified"
} finally {
    if ($proxy -and !$proxy.HasExited) {
        $proxy.StandardInput.Close()
        if (!$proxy.WaitForExit(3000)) { $proxy.Kill() }
    }
    if ($proxy) { $proxy.Dispose() }
}
