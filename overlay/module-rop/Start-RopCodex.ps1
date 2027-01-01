# 仅给此会话添加本地工具。使用固定进程号，避免切换到其他实例。
param([int]$ProcessId, [switch]$Check)
$ErrorActionPreference = 'Stop'
$dev = (Resolve-Path "$PSScriptRoot\..\..\OpenMPT-ROP-dev").Path
$client = (Resolve-Path "$dev\RopClient.exe").Path.Replace('\','/')
$instances = @(Get-Process -Name OpenMPT -ErrorAction SilentlyContinue | Where-Object {
    $_.Path -eq "$dev\run\OpenMPT.exe" -and (!$ProcessId -or $_.Id -eq $ProcessId)
})
if ($instances.Count -ne 1) { throw "请先打开一个开发版 $dev\run\OpenMPT.exe。多实例时请指定 -ProcessId。" }
$ProcessId = $instances[0].Id
$guide = (Resolve-Path "$PSScriptRoot\DEVELOPMENT.md").Path
"共享开发档案    $guide"
if ('RopServer.dll' -notin $instances[0].Modules.ModuleName) { throw '开发版未加载 ROP，请检查模组开关或安全模式。' }
$settings = @('-c',"mcp_servers.openmpt_rop.command='$client'",'-c',"mcp_servers.openmpt_rop.args=['mcp','$ProcessId']")
if ($Check) {
    $entry = & codex @settings mcp get openmpt_rop --json | ConvertFrom-Json
    if ($LASTEXITCODE -or !$entry.enabled -or $entry.transport.command -ne $client -or ($entry.transport.args -join ' ') -ne "mcp $ProcessId") {
        throw 'Codex 未能识别本次配置'
    }
    "Codex MCP OK PID $ProcessId"
} else {
    & codex @settings
    if ($LASTEXITCODE) { throw "Codex 退出码 $LASTEXITCODE" }
}
