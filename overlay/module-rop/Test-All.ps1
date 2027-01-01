# 每个场景在独立的 PowerShell 进程中执行，隔离窗口辅助类和测试状态。
param([string]$HistoryPath,[switch]$CheckClients)
$ErrorActionPreference = 'Stop'
$gate = [Threading.Mutex]::new($false,'Local\OpenMPT-ROP-dev-test')
$locked = $false
try {
try { $locked = $gate.WaitOne(0) } catch [Threading.AbandonedMutexException] { $locked = $true }
if (!$locked) { throw '已有构建或回归正在运行' }
$dev = (& "$PSScriptRoot\Resolve-Dev.ps1")
$report = "$dev\回归报告.txt"
$details = "$dev\automation.log"
if (Get-Process -Name OpenMPT -ErrorAction SilentlyContinue | Where-Object Path -eq "$dev\run\OpenMPT.exe") {
    throw '请先关闭正在使用的开发副本。测试不会关闭已有工程。'
}
& "$PSScriptRoot\Initialize-TestFixtures.ps1" -Directory $dev
$before = (Get-FileHash -LiteralPath "$dev\fixture.it").Hash
if (!$HistoryPath) { $HistoryPath = [IO.Directory]::CreateDirectory("$dev\History\$(Get-Date -Format yyyyMMdd-HHmmss-fff)-$PID").FullName }
$files = 'run\OpenMPT.exe','run\OpenMPT.pdb','run\OpenMPT-zh-CN.dll','RopClient.exe','RopSession.exe','RopRender.exe','run\Mod\rop\RopServer.dll','run\Mod\ai-debug\AI-Debug.dll','run\Mod\ai-debug\RopWatch.exe','run\Mod\rop\mod.ini','run\Mod\ai-debug\mod.ini','run\Mod\pattern-drop\PatternDrop.dll','run\Mod\cross-drag\CrossDrag.dll','run\Mod\collector\Collector.dll','run\Mod\score-export\ScoreExport.dll','fixture.it','test-grid.it','shared.mptm'
$hashes = foreach ($file in $files) { "$((Get-FileHash -LiteralPath "$dev\$file").Hash)  $file" }
$hashes | Set-Content "$HistoryPath\SHA256.txt" -Encoding UTF8
$names = [ordered]@{ Fixture='固定工程与 MCP 调试'; Grid='逐音符工程、采样与只读校验'; Multi='双工程切换与跨通道读取'; Edit='顺序复用、只读预览、选区与撤销重做'; Write='测试副本授权、整批写入、逐格回读与原生撤销重做'; Shared='跨序列复用主题'; Preview='双序列引用、格式音域与插件控制格'; Empty='空窗口'; NoDebug='单独禁用诊断模组'; Disabled='禁用 ROP 与诊断模组'; Safe='安全模式' }
"ROP 自动化回归    $(Get-Date -Format 'yyyy-MM-dd HH:mm:ss zzz')" | Set-Content $report -Encoding UTF8
"测试工程 SHA256  $before" | Add-Content $report -Encoding UTF8
"$(Get-Date -Format o)  ROP" | Set-Content $details -Encoding UTF8
try {
foreach ($mode in $names.Keys) {
    try {
        $ErrorActionPreference = 'Continue'
        $options = @()
        if ($mode -eq 'Fixture' -and $CheckClients) { $options += '-CheckClients' }
        $output = @(powershell.exe -NoProfile -ExecutionPolicy Bypass -File "$PSScriptRoot\Test-Instance.ps1" -Mode $mode @options 2>&1 | ForEach-Object { "$_" })
        $ErrorActionPreference = 'Stop'
        $output | Add-Content $details -Encoding UTF8
        if ($mode -eq 'Fixture') {
            $output | Where-Object { $_ -match '^(Client |Snapshot PASS|AiSession PASS)' } | Add-Content $report -Encoding UTF8
        }
        if ($LASTEXITCODE -or "PASS $mode" -notin $output) { throw "测试未通过，详见 $details" }
        $summary = "通过    $($names[$mode])    $($output[0])"
        $summary
        $summary | Add-Content $report -Encoding UTF8
        foreach ($line in $output) {
            if ($line.StartsWith('{"case"')) {
                $item = $line | ConvertFrom-Json
                $text = "    $($item.case)    $($item.method)    id=$($item.id)"
                if ($item.expectedError) { $text += "    预期错误 $($item.expectedError)" }
                $text | Add-Content $report -Encoding UTF8
            } elseif ($line.StartsWith('Write PASS') -or $line.StartsWith('Edit PASS') -or $line.StartsWith('Multi PASS') -or $line.StartsWith('Watch PASS') -or $line.StartsWith('Timeline PASS') -or $line.StartsWith('MCP PASS') -or $line.StartsWith('Codex MCP OK') -or $line.StartsWith('Qoder MCP OK')) { "    $line" | Add-Content $report -Encoding UTF8 }
        }
    } catch {
        "$_" | Add-Content $details -Encoding UTF8
        "失败    $($names[$mode])    $_" | Add-Content $report -Encoding UTF8
        throw
    }
}
if ((Get-FileHash -LiteralPath "$dev\fixture.it").Hash -ne $before) {
    '失败    测试工程内容发生变化' | Add-Content $report -Encoding UTF8
    throw '测试工程内容发生变化'
}
$mainCheck = & "$PSScriptRoot\Test-Main.ps1"
$mainCheck
$mainCheck | Add-Content $report -Encoding UTF8
$mainCheck | Add-Content $details -Encoding UTF8
$exitCheck = & "$PSScriptRoot\Test-Exit.ps1"
$exitCheck
$exitCheck | Add-Content $report -Encoding UTF8
$exitCheck | Add-Content $details -Encoding UTF8
$crashCheck = & "$PSScriptRoot\Test-Crash.ps1" -HistoryPath $HistoryPath
$crashCheck
$crashCheck | Add-Content $report -Encoding UTF8
$crashCheck | Add-Content $details -Encoding UTF8
$timelineCheck = & "$PSScriptRoot\Test-Timeline.ps1" -HistoryPath $HistoryPath
$timelineCheck
$timelineCheck | Add-Content $report -Encoding UTF8
$timelineCheck | Add-Content $details -Encoding UTF8
$after = foreach ($file in $files) { "$((Get-FileHash -LiteralPath "$dev\$file").Hash)  $file" }
if (Compare-Object $hashes $after) { throw '工程、清单或构建产物在测试中发生变化' }
'全部通过。工程、清单与构建产物哈希未变。MCP 使用本地测试客户端，未向模型发送工程。' | Add-Content $report -Encoding UTF8
"报告    $report"
} catch {
    "回归中止    $_" | Add-Content $report -Encoding UTF8
    throw
} finally {
    Copy-Item -LiteralPath $report,$details -Destination $HistoryPath
    "本次存档    $HistoryPath"
}
} finally {
    if ($locked) { $gate.ReleaseMutex() }
    $gate.Dispose()
}
