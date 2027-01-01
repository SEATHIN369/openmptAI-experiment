# 同一份配置用作本次 CLI 会话的 MCP 配置，并通过项目配置解析器验证。
param([int]$ProcessId, [switch]$Check)
$ErrorActionPreference = 'Stop'
$dev = (Resolve-Path "$PSScriptRoot\..\..\OpenMPT-ROP-dev").Path
$client = (Resolve-Path "$dev\RopClient.exe").Path.Replace('\','/')
$instances = @(Get-Process -Name OpenMPT -ErrorAction SilentlyContinue | Where-Object {
    $_.Path -eq "$dev\run\OpenMPT.exe" -and (!$ProcessId -or $_.Id -eq $ProcessId)
})
if ($instances.Count -ne 1) { throw '请先打开一个开发版。多实例时请指定 -ProcessId。' }
$ProcessId = $instances[0].Id
$guide = (Resolve-Path "$PSScriptRoot\DEVELOPMENT.md").Path
"共享开发档案    $guide"
if ('RopServer.dll' -notin $instances[0].Modules.ModuleName) { throw '开发版未加载 ROP' }
$folder = [IO.Directory]::CreateDirectory("$dev\Qoder\session-$PID")
$config = Join-Path $folder.FullName '.mcp.json'
$entry = @{type='stdio'; command=$client; args=@('mcp',"$ProcessId")}
$settings = @{mcpServers=@{openmpt_rop=$entry}} | ConvertTo-Json -Depth 5
try {
    [IO.File]::WriteAllText($config, $settings, [Text.UTF8Encoding]::new($false))
    if ($Check) {
        Push-Location $folder.FullName
        try {
            $parsed = & qodercli mcp get openmpt_rop --scope project --json | ConvertFrom-Json
            if ($LASTEXITCODE -or $parsed.openmpt_rop.command -ne $client -or
                ($parsed.openmpt_rop.args -join ' ') -ne "mcp $ProcessId") { throw 'Qoder CLI 未识别项目配置' }
            "Qoder MCP OK PID $ProcessId"
        } finally { Pop-Location }
    } else {
        & qodercli --mcp-config $config
        if ($LASTEXITCODE) { throw "Qoder CLI 退出码 $LASTEXITCODE" }
    }
} finally {
    if (Test-Path -LiteralPath $config) { Remove-Item -LiteralPath $config }
    if ($folder.GetFileSystemInfos().Count -eq 0) { $folder.Delete() }
}
