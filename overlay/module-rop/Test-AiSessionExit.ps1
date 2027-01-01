# 1G-6.1 宿主退出边界验证。
param([Parameter(Mandatory=$true)][string]$Session,[Parameter(Mandatory=$true)][int]$ProcessId)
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
$id = 0
function Invoke-Session([string]$Method,[hashtable]$Params=@{}) {
    $script:id++
    $request=@{protocol='1G-6.1';requestId=$script:id;method=$Method}
    foreach($key in $Params.Keys){$request[$key]=$Params[$key]}
    $proxy.StandardInput.WriteLine(($request|ConvertTo-Json -Compress));$proxy.StandardInput.Flush()
    $line=$proxy.StandardOutput.ReadLine()
    if([string]::IsNullOrEmpty($line)){throw '会话代理没有响应'}
    $line|ConvertFrom-Json
}
try {
    $start=Invoke-Session session.start @{targetPid=$ProcessId}
    if(!$start.ok){throw '会话未启动'}
    Stop-Process -Id $ProcessId -Force
    Start-Sleep -Milliseconds 300
    $reply=Invoke-Session session.heartbeat @{sessionId=$start.sessionId}
    if($reply.ok -or $reply.error.code -ne -32003 -and $reply.error.code -ne -32004){throw '宿主退出没有返回结构化错误'}
    "AiSessionExit PASS code=$($reply.error.code) proxyAlive=$(!$proxy.HasExited)"
} finally {
    if($proxy -and !$proxy.HasExited){$proxy.StandardInput.Close();if(!$proxy.WaitForExit(3000)){$proxy.Kill()}}
    if($proxy){$proxy.Dispose()}
}
