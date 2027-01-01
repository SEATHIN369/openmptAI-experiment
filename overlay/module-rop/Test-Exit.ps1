# 用可控退出码的独立子进程检验监测器与长连接，不干预任何使用中的 OpenMPT。
$ErrorActionPreference = 'Stop'
$dev = (Resolve-Path "$PSScriptRoot\..\..\OpenMPT-ROP-dev").Path
$folder = [IO.Directory]::CreateDirectory("$dev\watch-test").FullName
Copy-Item -LiteralPath "$dev\run\Mod\ai-debug\RopWatch.exe" -Destination $folder
$sample = Start-Process powershell.exe -ArgumentList '-NoProfile -Command "Start-Sleep -Seconds 3; exit 23"' -WindowStyle Hidden -PassThru
$serial = $sample.StartTime.ToFileTimeUtc()
$watch = Start-Process "$folder\RopWatch.exe" -ArgumentList "$($sample.Id) $serial" -WindowStyle Hidden -PassThru
$mcp = [Diagnostics.Process]::new()
$mcp.StartInfo.FileName = "$dev\RopClient.exe"
$mcp.StartInfo.Arguments = "mcp $($sample.Id)"
$mcp.StartInfo.UseShellExecute = $false
$mcp.StartInfo.CreateNoWindow = $true
$mcp.StartInfo.RedirectStandardInput = $true
$mcp.StartInfo.RedirectStandardOutput = $true
function Read-ExitReply {
    $line = $mcp.StandardOutput.ReadLineAsync()
    if (!$line.Wait(4000) -or !$line.Result) { throw '读取 MCP 响应失败' }
    return ($line.Result | ConvertFrom-Json)
}
function Get-ExitSample([int]$Number) {
    $mcp.StandardInput.WriteLine(('{"jsonrpc":"2.0","id":' + $Number + ',"method":"tools/call","params":{"name":"debug_exit"}}'))
    $answer = Read-ExitReply
    if ($answer.result.isError) { throw '读取进程状态失败' }
    return ($answer.result.content[0].text | ConvertFrom-Json)
}
try {
    [void]$mcp.Start()
    $mcp.StandardInput.WriteLine('{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-06-18","capabilities":{},"clientInfo":{"name":"exit-test","version":"1"}}}')
    [void](Read-ExitReply)
    $mcp.StandardInput.WriteLine('{"jsonrpc":"2.0","method":"notifications/initialized"}')
    $before = Get-ExitSample 2
    if (!$before.running -or $before.pid -ne $sample.Id) { throw '未绑定测试进程' }
    if (!$sample.WaitForExit(6500) -or !$watch.WaitForExit(3000) -or $watch.ExitCode) { throw '监测进程未正常完成' }
    $after = Get-ExitSample 3
    $log = Get-Content -LiteralPath "$folder\exit-log.jsonl" -Tail 1 -Encoding UTF8 | ConvertFrom-Json
    if ($after.running -or $after.exitCode -ne 23 -or !$after.abnormal -or $log.event -ne 'abnormal_exit' -or
        $log.pid -ne $sample.Id -or $log.created -ne "$serial" -or $log.exitCode -ne 23) { throw '异常退出码不一致' }
    "通过    模拟非零退出    PID $($sample.Id)    MCP 与独立进程均记录退出码 23"
} finally {
    if ($mcp.StartInfo.RedirectStandardInput -and $mcp.Id) {
        $mcp.StandardInput.Close()
        [void]$mcp.WaitForExit(2000)
    }
    $mcp.Dispose()
}
