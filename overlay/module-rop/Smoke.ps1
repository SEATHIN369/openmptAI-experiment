# 直接连接运行中的 ROP。仅发送只读测试请求，不启动或关闭宿主。
param(
    [Parameter(Mandatory=$true)][int]$ProcessId,
    [switch]$Empty,
    [switch]$CheckFixture
)
$ErrorActionPreference = 'Stop'
$pipeName = "OpenMPT.ROP.$ProcessId"
function Open-RopPipe {
    $client = [IO.Pipes.NamedPipeClientStream]::new('.', $pipeName, 'InOut', 'Asynchronous')
    try {
        $client.Connect(4000)
        $client.ReadMode = 'Message'
        return $client
    } catch {
        $client.Dispose()
        throw
    }
}
function Send-RopRequest([string]$Message, [switch]$Notification) {
    $bytes = [Text.Encoding]::UTF8.GetBytes($Message)
    $write = $pipe.WriteAsync($bytes, 0, $bytes.Length)
    if (!$write.Wait(3000)) { throw '发送超时' }
    if ($Notification) { return }
    $buffer = [byte[]]::new(16384)
    $read = $pipe.ReadAsync($buffer, 0, $buffer.Length)
    if (!$read.Wait(3000)) { throw '读取超时' }
    if (!$read.Result -or !$pipe.IsMessageComplete) { throw '响应不完整' }
    $response = [Text.Encoding]::UTF8.GetString($buffer, 0, $read.Result) | ConvertFrom-Json
    if ($response.jsonrpc -ne '2.0') { throw '响应版本异常' }
    return $response
}
function Assert-RopError([string]$Message, [int]$Code) {
    $response = Send-RopRequest $Message
    if ($response.error.code -ne $Code) { throw "预期错误 $Code，实际收到 $($response | ConvertTo-Json -Compress)" }
}
$pipe = Open-RopPipe
try {
    Send-RopRequest '{"jsonrpc":"2.0","method":"rop.hello"}' -Notification
    $hello = Send-RopRequest '{"jsonrpc":"2.0","id":"测试","method":"rop.hello"}'
    if ($hello.id -ne '测试' -or $hello.result.version -ne '0.1' -or !$hello.result.readOnly -or $hello.result.pid -ne $ProcessId) { throw '握手失败' }
    $hello.result | ConvertTo-Json -Compress
    Assert-RopError '{' -32700
    Assert-RopError '{}' -32600
    Assert-RopError '{"jsonrpc":"2.0","id":2,"method":"pattern.write"}' -32601
    foreach ($v in '-1', '1.2', '4294967296', 'null', '"0"') {
        Assert-RopError ('{"jsonrpc":"2.0","id":3,"method":"pattern.read","params":{"pattern":0,"row":' + $v + ',"channel":0}}') -32602
    }
    foreach ($count in 0, 33) {
        Assert-RopError ('{"jsonrpc":"2.0","id":4,"method":"pattern.read","params":{"pattern":0,"row":0,"channel":0,"count":' + $count + '}}') -32602
    }
    $logCheck = Send-RopRequest '{"jsonrpc":"2.0","id":81,"method":"rop.logs"}'
    $cursor = $logCheck.result.latest
    Assert-RopError '{"jsonrpc":"2.0","id":"private-test-id","method":"pattern.read","params":{"row":"private-test-value"}}' -32602
    $page = Send-RopRequest ('{"jsonrpc":"2.0","id":82,"method":"rop.logs","params":{"after":' + $cursor + '}}')
    if ($page.result.entries.Count -ne 1 -or $page.result.entries[0].error.code -ne -32602 -or
        ($page.result | ConvertTo-Json -Depth 8) -match 'private-test') { throw '增量日志或字段过滤异常' }
    $songRequest = '{"jsonrpc":"2.0","id":5,"method":"song.get"}'
    $patternRequest = '{"jsonrpc":"2.0","id":6,"method":"pattern.read","params":{"pattern":0,"row":0,"channel":0,"count":32}}'
    if ($Empty) {
        Assert-RopError $songRequest -32001
        Assert-RopError $patternRequest -32001
    } else {
        $song = (Send-RopRequest $songRequest).result
        if ($song.channels -lt 1) { throw '缺少工程数据' }
        $song | ConvertTo-Json -Compress
        foreach ($key in 'channel', 'pattern', 'row') {
            Assert-RopError ($patternRequest.Replace(('"' + $key + '":0'), ('"' + $key + '":4294967295'))) -32602
        }
        if ($CheckFixture) {
            $pattern = (Send-RopRequest $patternRequest).result
            $first = $pattern.cells[0]
            $first | ConvertTo-Json -Compress
            if ($song.samples -ne 28 -or $song.patternSlots -ne 4 -or $pattern.patternRows -ne 64 -or
                $pattern.cells.Count -ne 32 -or $first.note -ne 61 -or $first.instr -ne 1 -or $first.vol -ne 51 -or
                $pattern.cells[1].note -ne 0) { throw '与测试工程 D 的原始数据不符' }
            Assert-RopError ($patternRequest.Replace('"row":0', '"row":63')) -32602
        }
    }
} finally { $pipe.Dispose() }
$pipe = Open-RopPipe
try {
    $again = Send-RopRequest '{"jsonrpc":"2.0","id":7,"method":"rop.hello"}'
    if ($again.id -ne 7 -or $again.result.pid -ne $ProcessId) { throw '重连失败' }
} finally { $pipe.Dispose() }
'ROP PASS'
