# 在独立目录生成一个受控退出的测试程序。无需用户工程、调试器或历史转储。
param([Parameter(Mandatory=$true)][string]$HistoryPath)
$ErrorActionPreference = 'Stop'
$dev = (Resolve-Path "$PSScriptRoot\..\..\OpenMPT-ROP-dev").Path
$run = "$HistoryPath\crash-test\run"
$folder = [IO.Directory]::CreateDirectory("$run\Mod\ai-debug").FullName
$client = "$dev\RopClient.exe"
$reader = "$PSScriptRoot\Read-Crash.ps1"
$image = "$run\OpenMPT.exe"
[IO.File]::Copy("$dev\run\Mod\ai-debug\RopWatch.exe","$folder\RopWatch.exe")
Add-Type -Language CSharp -OutputAssembly $image -OutputType ConsoleApplication -TypeDefinition @'
public static class ExitSample {
    public static int Main() { System.Threading.Thread.Sleep(2200); return 23; }
}
'@
$sample = Start-Process -FilePath $image -WindowStyle Hidden -PassThru
$number = $sample.Id
$stamp = $sample.StartTime.ToFileTimeUtc()
$watch = Start-Process -FilePath "$folder\RopWatch.exe" -ArgumentList "$number $stamp" -WindowStyle Hidden -PassThru
if (!$sample.WaitForExit(8000) -or !$watch.WaitForExit(5000) -or $watch.ExitCode) { throw '独立监测器未正常完成' }
$query = @{pid=$number;created="$stamp"}
$record = & $reader $client $image $query
if ($record.status -ne 'no_matching_dump' -or $record.pid -ne $number -or $record.created -ne "$stamp" -or
    $record.exitCode -ne 23 -or $record.timeline.status -ne 'no_events' -or $record.exception -or $record.frames.Count) { throw '缺少转储时的诊断不符' }
$log = "$folder\exit-log.jsonl"
[IO.File]::Move($log,"$log.1")
[IO.File]::WriteAllText($log,'{')
if ((& $reader $client $image).status -ne 'no_matching_dump') { throw '未找到轮换日志' }
if ((& $reader $client $image @{pid=$number;created="$($stamp+1)"}).status -ne 'no_abnormal_exit') { throw '错误关联了同号进程' }
foreach ($bad in @(@{path='report.json'},@{created="$stamp"},@{pid=$number;created='../'})) {
    try { & $reader $client $image $bad | Out-Null; throw '意外接受了无效查询' }
    catch { if ($_.Exception.Message -notlike '查询被拒绝*') { throw } }
}
$report = "$folder\reports\$number-$stamp.json"
$original = [IO.File]::ReadAllText($report)
try {
    foreach ($invalid in @('{',$original.Replace("$stamp","$($stamp+1)"))) {
        [IO.File]::WriteAllText($report,$invalid)
        if ((& $reader $client $image $query).status -ne 'report_unavailable') { throw '未拒绝损坏或错配的报告' }
    }
} finally { [IO.File]::WriteAllText($report,$original) }
"通过    离线诊断    PID $number    自动生成、无转储、日志轮换、进程身份、无效参数与损坏报告"
