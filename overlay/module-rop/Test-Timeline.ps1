# 人工构造的事件只放在隔离目录，用于验证缺口、筛选和排序，不让宿主重现历史崩溃。
param([Parameter(Mandatory=$true)][string]$HistoryPath,[string]$Client)
$ErrorActionPreference = 'Stop'
if (!$Client) { $Client = (Resolve-Path "$PSScriptRoot\..\..\OpenMPT-ROP-dev\RopClient.exe").Path }
$run = "$HistoryPath\timeline-test\run"
$folder = [IO.Directory]::CreateDirectory("$run\Mod\ai-debug").FullName
$file = "$folder\timeline.jsonl"
$reader = "$PSScriptRoot\Read-Crash.ps1"
$stamp = '134427364652106733'
function New-TestEvent([int]$Sequence,[string]$Name,[string]$Created=$stamp) {
    @{time='2026-12-26T05:28:06.123Z';pid=42;created=$Created;thread=123;elapsedMs=5;seq=$Sequence;
        event=$Name;documentId=7;detail=0;extra='private';level='private'} | ConvertTo-Json -Compress
}
function Get-TestEvents([hashtable]$Query) {
    & $reader $Client "$run\OpenMPT.exe" $Query debug_timeline
}
$before = @(
    (New-TestEvent 1 'session.start')
    (New-TestEvent 2 'document.open')
    (New-TestEvent 3 'plugins.missing')
    (New-TestEvent 4 'window.close')
)
$after = @(
    (New-TestEvent 5 'document.destroy')
    (New-TestEvent 6 'plugins.return')
    (New-TestEvent 7 'load.exception')
    (New-TestEvent 1 'session.start' '134427364652106734')
    '{'
)
[IO.File]::WriteAllLines("$file.1",[string[]]$before)
[IO.File]::WriteAllLines($file,[string[]]$after)
if ((Get-TestEvents @{}).created -ne '134427364652106734') { throw '误选旧进程' }
$query = @{pid=42;created=$stamp}
$r = Get-TestEvents $query
if ($r.entries.Count -ne 7 -or $r.gap -or $r.skippedLines -ne 1 -or $r.errors -ne 1 -or
    $r.entries[3].signal -ne 'close_during_open' -or $r.entries[4].signal -ne 'destroy_before_ready' -or
    $r.entries[5].signal -ne 'event_after_destroy' -or ($r | ConvertTo-Json -Depth 6) -match 'private') { throw '事件筛选或顺序分析错误' }
$r = Get-TestEvents ($query + @{after=0;limit=2;issuesOnly=$true})
if ($r.entries.Count -ne 2 -or $r.next -ne 4 -or !$r.more) { throw '警告分页错误' }
$r = Get-TestEvents ($query + @{after=$r.next;limit=4;issuesOnly=$true})
if ($r.entries[0].seq -ne 5 -or $r.more -or $r.next -ne 7) { throw '续页错位' }
$r = Get-TestEvents ($query + @{limit=1})
if ($r.entries[0].seq -ne 7 -or !$r.earlier) { throw '尾页错位' }
# 独立测试目录的模拟退出只能关联同一进程的事件。
$record = @{pid=42;created=$stamp;time='2026-12-26T05:28:06.999Z';event='abnormal_exit';exitCode=23}
[IO.File]::WriteAllText("$folder\exit-log.jsonl",($record | ConvertTo-Json -Compress))
$crash = & $reader $Client "$run\OpenMPT.exe" $query
if ($crash.status -ne 'report_unavailable' -or $crash.timeline.entries.Count -ne 7 -or $crash.timeline.created -ne $stamp) { throw '退出记录和时间线关联失败' }
[IO.File]::WriteAllLines($file,[string[]]@((New-TestEvent 7 'window.close')))
$r = Get-TestEvents $query
if (!$r.gap -or $r.entries[-1].signal) { throw '未正确识别日志缺口' }
foreach ($bad in @(@{path='x'},@{after=1},@{pid=42;created='../'},@{limit=65},@{issuesOnly=2})) {
    try { Get-TestEvents $bad | Out-Null; throw '意外接受了无效查询' }
    catch { if ($_.Exception.Message -notlike '查询被拒绝*') { throw } }
}
'通过    时间线离线模拟    进程号复用、轮换、损坏行、缺口、异常顺序、分页与字段过滤'
