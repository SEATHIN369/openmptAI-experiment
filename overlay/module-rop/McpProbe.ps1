# 复用本地测试客户端，调用方提供 Client 和 ProcessId。
function Invoke-McpProbe([string]$Tool,[hashtable]$Arguments=@{},[int]$Expected=0) {
    $request = @{jsonrpc='2.0';id=2;method='tools/call';params=@{name=$Tool;arguments=$Arguments}}
    $messages = @(
        '{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-06-18","capabilities":{},"clientInfo":{"name":"multi","version":"1"}}}'
        '{"jsonrpc":"2.0","method":"notifications/initialized"}'
        ($request | ConvertTo-Json -Depth 6 -Compress)
    )
    $reply = @($messages | & $Client mcp $ProcessId | ForEach-Object { $_ | ConvertFrom-Json })
    if ($LASTEXITCODE -or $reply.Count -ne 2 -or $reply[1].id -ne 2) { throw "MCP 无响应 $Tool" }
    $text = $reply[1].result.content[0].text
    try { $body = $text | ConvertFrom-Json } catch { throw "MCP 工具返回非 JSON 内容 $Tool PID=$ProcessId 内容=$text" }
    if ($body.pid -ne $ProcessId -or $reply[1].result.isError -ne ($Expected -ne 0) -or [int]$body.error.code -ne $Expected) {
        throw "请求异常 $Tool $($reply[1].result.content[0].text)"
    }
    if ($Expected -and $null -ne $body.result) { throw '拒绝的请求仍返回了数据' }
    return $body.result
}
