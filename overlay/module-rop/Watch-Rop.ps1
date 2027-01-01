# 每次读取后释放文件，允许 DLL 在查看期间轮换日志。
param(
    [string]$Path = "$PSScriptRoot\..\..\OpenMPT-ROP-dev\run\Mod\rop\rop-trace.jsonl",
    [int]$ProcessId,
    [ValidateRange(1,1000)][int]$Tail = 15,
    [switch]$Once
)
$ErrorActionPreference = 'Stop'
function Show-RopLine([string]$Line) {
    try { $r = $Line | ConvertFrom-Json } catch { Write-Warning '跳过不完整日志'; return }
    if ($ProcessId -and $r.pid -ne $ProcessId) { return }
    $time = ([datetimeoffset]::Parse($r.time)).ToLocalTime().ToString('HH:mm:ss.fff')
    $status = switch ($r.event) {
        'init' { '启动' }
        'shutdown' { '退出' }
        'notification' { '通知' }
        'request' { if ($r.error) { "失败 $($r.error.code) $($r.error.message)" } else { '成功' } }
        default { "$($r.event) Win32=$($r.win32)" }
    }
    $details = ''
    if ($r.method -eq 'order.read') { $details = " 顺序起点 $([int]$r.params.start) 数量 $(if (!$r.params -or !$r.params.PSObject.Properties['count']) {32} else {$r.params.count})" }
    elseif ($r.method -eq 'pattern.commit') { $details = " 工程 $($r.params.documentId) 修订 $($r.params.revision) -> $($r.newRevision) 主题 $($r.params.pattern) 提交 $($r.params.count) 格 回读 $($r.params.verified)" }
    elseif ($r.method -eq 'pattern.preview') { $details = " 工程 $($r.params.documentId) 修订 $($r.params.revision) 序列 $($r.params.sequence) 主题 $($r.params.pattern) 预览 $($r.params.count) 格" }
    elseif ($r.params) { $details = " 主题 $($r.params.pattern) 行 $($r.params.row) 通道 $($r.params.channel) 长度 $(if ($null -eq $r.params.count) {1} else {$r.params.count})" }
    if ($null -ne $r.params.width) { $details += " 宽度 $($r.params.width) 工程 $($r.params.documentId) 修订 $($r.params.revision)" }
    if ($null -ne $r.id) { $details += " id=$($r.id)" }
    if ($null -ne $r.elapsedUs) { $details += " $($r.elapsedUs)μs" }
    "$time [$($r.pid)/$($r.seq)] $($r.method)$details $status"
}
$offset = 0L
$first = $true
$created = $null
$pending = ''
do {
    if (Test-Path -LiteralPath $Path) {
        $file = Get-Item -LiteralPath $Path
        if ($file.Length -lt $offset -or $created -ne $file.CreationTimeUtc) {
            $offset = 0L
            $pending = ''
            $created = $file.CreationTimeUtc
        }
        if ($file.Length -gt $offset) {
            $stream = [IO.File]::Open($file.FullName,'Open','Read',([IO.FileShare]::ReadWrite -bor [IO.FileShare]::Delete))
            try {
                $stream.Position = $offset
                $reader = [IO.StreamReader]::new($stream, [Text.Encoding]::UTF8)
                $chunk = $reader.ReadToEnd()
                $offset = $stream.Position
            } finally { $stream.Dispose() }
            $lines = ($pending + $chunk) -split "\r?\n"
            $pending = $lines[-1]
            $start = if ($first) { [Math]::Max(0,$lines.Count-1-$Tail) } else { 0 }
            for ($i=$start; $i -lt $lines.Count-1; $i++) { Show-RopLine $lines[$i] }
        }
    } elseif ($Once) { throw '还没有请求日志，请先启动开发副本。' }
    $first = $false
    if (!$Once) { Start-Sleep -Milliseconds 300 }
} while (!$Once)
