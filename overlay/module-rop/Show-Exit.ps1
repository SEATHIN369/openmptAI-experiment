# 按进程号和启动时间区分 PID 复用。只读取当前开发副本的日志。
param([int]$ProcessId, [switch]$Abnormal, [switch]$Json, [string]$Created)
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path "$PSScriptRoot\..\..\OpenMPT-ROP-dev\run\Mod").Path
function Read-RopRecords([string]$File) {
    foreach ($candidate in "$File.1",$File) {
        if (Test-Path -LiteralPath $candidate) {
            foreach ($line in [IO.File]::ReadLines($candidate)) {
                try { $line | ConvertFrom-Json } catch { Write-Warning '已跳过不完整日志行' }
            }
        }
    }
}
$exitRecord = Read-RopRecords "$root\ai-debug\exit-log.jsonl" |
    Where-Object { (!$ProcessId -or $_.pid -eq $ProcessId) -and $_.event -in 'exit','abnormal_exit' -and
        (!$Created -or $_.created -eq $Created) -and (!$Abnormal -or $_.event -eq 'abnormal_exit') } | Select-Object -Last 1
if (!$exitRecord) { throw '尚未找到相符的退出记录' }
$from = [DateTime]::FromFileTimeUtc([long]$exitRecord.created)
$to = ([DateTimeOffset]::Parse($exitRecord.time)).UtcDateTime
$trace = @(Read-RopRecords "$root\rop\rop-trace.jsonl" | Where-Object {
    if ($_.pid -eq $exitRecord.pid) {
        $t = ([DateTimeOffset]::Parse($_.time)).UtcDateTime
        $t -ge $from.AddMilliseconds(-1) -and $t -le $to
    }
})
$closed = 'shutdown' -in $trace.event
$tail = @($trace | Select-Object -Last 12)
$crash = $null
$dev = Split-Path (Split-Path $root)
try {
    $timeline = & "$PSScriptRoot\Read-Crash.ps1" "$dev\RopClient.exe" "$dev\run\OpenMPT.exe" @{pid=$exitRecord.pid;created=$exitRecord.created;limit=24} debug_timeline
} catch { $timeline = @{status='unavailable'} }
if ($exitRecord.exitCode) {
    $crash = & "$PSScriptRoot\Read-Crash.ps1" "$dev\RopClient.exe" "$dev\run\OpenMPT.exe" @{pid=$exitRecord.pid;created=$exitRecord.created}
}
if ($Json) {
    [ordered]@{process=$exitRecord; serverShutdown=$closed; recent=$tail;crash=$crash;timeline=$timeline} | ConvertTo-Json -Depth 9
} else {
    "开发进程 $($exitRecord.pid)    $($exitRecord.time)    退出码 $($exitRecord.exitCode) ($($exitRecord.hex))"
    if ($crash.status -eq 'matched') {
        "异常码 $($crash.exception)    线程 $($crash.thread)    符号 $($crash.symbols)"
        foreach ($frame in $crash.frames) {
            $location = if ($frame.file) { "    $($frame.file) 第 $($frame.line) 行" }
            "    $($frame.module)+$($frame.rva)    $($frame.function)$location"
        }
    } elseif ($exitRecord.exitCode) { "未取得匹配的崩溃报告，不能仅凭退出码确定原因。状态 $($crash.status)" }
    if ($timeline.status -eq 'ok') {
        $continuity = if ($timeline.gap) { '序号有缺口' } else { '保留的序号连续' }
        "宿主时间线    警告或顺序提示 $($timeline.warnings)    错误 $($timeline.errors)    $continuity"
        $names = @{
            'session.start'='开始监测'; 'session.stop'='结束监测'; 'document.create'='创建文档'
            'document.open'='开始打开'; 'document.decode'='开始解码'; 'document.new'='新建工程'
            'log.before'='准备显示加载日志'; 'log.after'='加载日志处理完毕'; 'document.ready'='文档就绪'
            'document.modified'='修改标志变化'; 'window.close'='收到关闭请求'; 'window.cancel'='取消关闭'
            'document.close'='关闭文档'; 'document.clear'='清理内容'; 'document.destroy'='开始析构'
            'samples.return'='采样提示已返回'; 'preview.invalid'='预览校验未通过'; 'preview.stale'='预览上下文或原值不符'
            'load.exception'='加载异常'; 'load.out_of_memory'='加载时内存不足'; 'save.failed'='保存失败'
            'file.unavailable'='文件不可用'; 'decode.failed'='解码失败'; 'song.invalid'='工程无效'
            'log.warning'='文档警告'; 'log.error'='文档错误'; 'notification.stale'='文档通知已失效'
        }
        foreach ($entry in $timeline.entries) {
            $state = if ($entry.state) { "    修订 $($entry.state.revision)    已修改 $($entry.state.modified)    通道 $($entry.state.channels)    主题 $($entry.state.patterns)    采样 $($entry.state.samples)" }
            $description = switch ($entry.event) {
                'plugins.missing' { "缺少 $($entry.detail) 种插件" }
                'plugins.return' { if ($entry.detail) { '选择搜索插件' } else { '未选择搜索插件' } }
                'samples.missing' { "第 $($entry.detail) 号外部采样缺失" }
                default { $names[$entry.event] }
            }
            $document = if ($entry.documentId) { "文档 $($entry.documentId)" } else { '宿主' }
            "    +$($entry.elapsedMs) ms    #$($entry.seq)    $document    $description    $($entry.event) $($entry.signal)$state"
        }
    } elseif ($timeline.status -eq 'unavailable') { '时间线暂不可读。' }
    else { '没有匹配的宿主时间线。' }
    if ($closed) { '已找到 ROP 正常关闭记录。' } else { '未找到 ROP 关闭记录。请同时检查模组开关与日志轮换。' }
    foreach ($r in $tail) {
        "$($r.time)    #$($r.seq)    $($r.event) $($r.method)    $($r.error.code)    id=$($r.id)"
    }
}
