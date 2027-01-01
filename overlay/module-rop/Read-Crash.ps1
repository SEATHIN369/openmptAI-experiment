# 复用主窗口的报告校验及字段筛选。离线查询不会启动 OpenMPT。
param(
    [Parameter(Mandatory=$true)][string]$Client,
    [Parameter(Mandatory=$true)][string]$Image,
    [hashtable]$Query = @{},
    [ValidateSet('debug_crash','debug_timeline')][string]$Tool = 'debug_crash'
)
$ErrorActionPreference = 'Stop'
$requests = @(
    '{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-06-18","capabilities":{},"clientInfo":{"name":"exit-report","version":"1"}}}'
    '{"jsonrpc":"2.0","method":"notifications/initialized"}'
    (@{jsonrpc='2.0';id=2;method='tools/call';params=@{name=$Tool;arguments=$Query}} | ConvertTo-Json -Depth 5 -Compress)
)
$oldEncoding = [Console]::OutputEncoding
try {
    [Console]::OutputEncoding = [Text.UTF8Encoding]::new($false)
    $answers = @($requests | & $Client mcp-dev $Image | ForEach-Object { $_ | ConvertFrom-Json })
    if ($LASTEXITCODE -or $answers.Count -ne 2 -or $answers[1].id -ne 2 -or $answers[1].error) { throw '离线查询协议异常' }
    if ($answers[1].result.isError) { throw "查询被拒绝 $($answers[1].result.content[0].text)" }
    $answers[1].result.content[0].text | ConvertFrom-Json
} finally { [Console]::OutputEncoding = $oldEncoding }
