# 只更新已经准备完毕的便携开发副本。回归失败时恢复本次替换过的文件。
$ErrorActionPreference = 'Stop'
$dev = (Resolve-Path "$PSScriptRoot\..\..\OpenMPT-ROP-dev").Path
$out = "$PSScriptRoot\out\x64\Release"
$artifacts = [ordered]@{
    'run\OpenMPT.exe' = "$PSScriptRoot\..\bin\release\vs2026-win11-static\amd64-rop\OpenMPT.exe"
    'run\OpenMPT.pdb' = "$PSScriptRoot\..\bin\release\vs2026-win11-static\amd64-rop\OpenMPT.pdb"
    'run\OpenMPT-zh-CN.dll' = "$PSScriptRoot\..\bin\release\vs2026-win11-static\amd64\OpenMPT-zh-CN.dll"
    'RopClient.exe' = "$out\RopClient.exe"
    'RopSession.exe' = "$out\RopSession.exe"
    'RopRender.exe' = "$out\RopRender.exe"
    'run\Mod\rop\RopServer.dll' = "$out\RopServer.dll"
    'run\Mod\ai-debug\AI-Debug.dll' = "$out\AI-Debug.dll"
    'run\Mod\ai-debug\RopWatch.exe' = "$out\RopWatch.exe"
    'run\Mod\pattern-drop\PatternDrop.dll' = "$PSScriptRoot\..\module-patterndrop\out\x64\Release\PatternDrop.dll"
    'run\Mod\cross-drag\CrossDrag.dll' = "$PSScriptRoot\..\module-crossdrag\out\x64\Release\CrossDrag.dll"
    'run\Mod\collector\Collector.dll' = "$PSScriptRoot\..\module-favorites\out\x64\Release\Collector.dll"
    'run\Mod\score-export\ScoreExport.dll' = "$PSScriptRoot\..\module-scoreexport\out\x64\Release\ScoreExport.dll"
}
# Qoder 可能一直持有旧客户端映像。先在同一卷准备新文件，再更名切换，不结束用户会话。
function Install-DevArtifact([string]$Source,[string]$Item) {
    $target = Join-Path $dev $Item
    if ($Item -ne 'RopClient.exe') {
        Copy-Item -LiteralPath $Source -Destination $target
        return
    }
    $slot = Join-Path $archive ([guid]::NewGuid().ToString('N'))
    [IO.File]::Copy($Source,"$slot.new")
    if ((Get-FileHash -LiteralPath "$slot.new").Hash -ne (Get-FileHash -LiteralPath $Source).Hash) { throw '客户端暂存校验失败' }
    [IO.File]::Move($target,"$slot.previous")
    try { [IO.File]::Move("$slot.new",$target) }
    catch {
        [IO.File]::Move("$slot.previous",$target)
        throw
    }
}
function Assert-DevIdle {
    $busy = @(Get-Process -Name OpenMPT,RopWatch -ErrorAction SilentlyContinue |
        Where-Object { $_.Path -and $_.Path.StartsWith("$dev\",[StringComparison]::OrdinalIgnoreCase) })
    if ($busy.Count) { throw "请先关闭开发实例及调试会话。占用进程 $($busy.Id -join ', ')" }
}
$gate = [Threading.Mutex]::new($false,'Local\OpenMPT-ROP-dev-test')
$locked = $false
try {
    try { $locked = $gate.WaitOne(0) } catch [Threading.AbandonedMutexException] { $locked = $true }
    if (!$locked) { throw '已有构建或回归正在运行' }
    Assert-DevIdle
    if (!(Test-Path -LiteralPath "$dev\run\OpenMPT.portable")) { throw '缺少便携开发版标记' }
    if (!(Test-Path -LiteralPath "$dev\openmpt123.exe")) { throw '缺少独立渲染依赖 openmpt123.exe' }
    $archive = [IO.Directory]::CreateDirectory("$dev\History\$(Get-Date -Format yyyyMMdd-HHmmss-fff)-$PID").FullName
    "构建记录    $archive"
    & "$PSScriptRoot\Build.ps1" | Out-File "$archive\build.log" -Encoding utf8
    Assert-DevIdle
    # 只更新标准开发副本的清单，保留原开关和自定义配置。
    $manifest = 'run\Mod\ai-debug\mod.ini'
    $content = [IO.File]::ReadAllText("$dev\$manifest")
    if ($content -match '(?m)^Id=ai-debug\r?$' -and $content -match '(?m)^Version=(0\.1|2\.0)\r?$') {
        $new = $content -replace '(?m)^Version=(0\.1|2\.0)(?=\r?$)','Version=2.1'
        $new = $new.Replace('为本机 ROP 提供进程资源及宿主状态采样。默认关闭。','为本机 ROP 提供状态采样和独立退出监测，异常退出后分析匹配的宿主小型转储。默认关闭。')
        $new = $new.Replace('为本机 ROP 提供状态采样和独立退出监测，异常退出后分析匹配的宿主小型转储。默认关闭。','提供文档事件、状态快照、非致命错误与离线崩溃诊断。默认关闭。')
        [IO.File]::WriteAllText("$archive\ai-debug.ini",$new,[Text.UTF8Encoding]::new($true))
        $artifacts[$manifest] = "$archive\ai-debug.ini"
    }
    foreach ($item in $artifacts.Keys) {
        if ($item -eq 'run\OpenMPT.pdb' -and !(Test-Path -LiteralPath "$dev\$item")) { continue }
        $backup = Join-Path $archive "backup\$item"
        [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($backup))
        if (Test-Path -LiteralPath "$dev\$item") {
            Copy-Item -LiteralPath "$dev\$item" -Destination $backup
            if ((Get-FileHash -LiteralPath "$dev\$item").Hash -ne (Get-FileHash -LiteralPath $backup).Hash) { throw "备份校验失败 $item" }
        } else {
            "部署前不存在。$item" | Set-Content -LiteralPath "$backup.missing.txt" -Encoding UTF8
        }
    }
    $changed = @()
    try {
        foreach ($item in $artifacts.Keys) {
            $digest = (Get-FileHash -LiteralPath $artifacts[$item]).Hash
            if (!(Test-Path -LiteralPath "$dev\$item") -or (Get-FileHash -LiteralPath "$dev\$item").Hash -ne $digest) {
                $changed += $item
                Install-DevArtifact $artifacts[$item] $item
                if ((Get-FileHash -LiteralPath "$dev\$item").Hash -ne $digest) { throw "部署校验失败 $item" }
            }
        }
        "$($artifacts.Count) 个构建产物已核对，更新 $($changed.Count) 个。"
        $renderCheck = & "$PSScriptRoot\Test-RopRender.ps1" -Renderer "$dev\RopRender.exe"
        $renderCheck
        $renderCheck | Add-Content $archive\render.log -Encoding UTF8
        $stemCheck = & "$PSScriptRoot\Test-RopStems.ps1" -Renderer "$dev\RopRender.exe"
        $stemCheck
        $stemCheck | Add-Content $archive\stems.log -Encoding UTF8
        $patternDropCheck = & "$PSScriptRoot\..\module-patterndrop\Test-PatternDrop.ps1" -Module "$dev\run\Mod\pattern-drop\PatternDrop.dll"
        $patternDropCheck
        $patternDropCheck | Add-Content $archive\pattern-drop.log -Encoding UTF8
        $collectorCheck = & "$PSScriptRoot\..\module-favorites\Test-Collector.ps1" -Module "$dev\run\Mod\collector\Collector.dll"
        $collectorCheck
        $collectorCheck | Add-Content $archive\collector.log -Encoding UTF8
        $crossDragCheck = & "$PSScriptRoot\..\module-crossdrag\Test-CrossDrag.ps1" -Module "$dev\run\Mod\cross-drag\CrossDrag.dll"
        $crossDragCheck
        $crossDragCheck | Add-Content $archive\cross-drag.log -Encoding UTF8
        $scoreExportCheck = & "$PSScriptRoot\..\module-scoreexport\Test-ScoreExport.ps1" -Module "$dev\run\Mod\score-export\ScoreExport.dll"
        $scoreExportCheck
        $scoreExportCheck | Add-Content $archive\score-export.log -Encoding UTF8
        & python "$PSScriptRoot\..\module-scoreexport\Test-ScoreExport.py" "$dev\run\Mod\score-export\ScoreExport.dll" |
            Tee-Object -Variable midiCheck
        if ($LASTEXITCODE) { throw 'MIDI 导出时序测试失败' }
        $midiCheck | Add-Content $archive\score-export.log -Encoding UTF8
        & "$PSScriptRoot\Test-All.ps1" -HistoryPath $archive
    } catch {
        $failure = $_
        foreach ($item in $changed) {
            try {
                if ($item -eq 'run\OpenMPT.pdb' -and !(Test-Path -LiteralPath "$archive\backup\$item")) {
                    Remove-Item -LiteralPath "$dev\run\OpenMPT.pdb" -ErrorAction Stop
                    continue
                }
                if (!(Test-Path -LiteralPath "$archive\backup\$item")) {
                    Remove-Item -LiteralPath (Join-Path $dev $item) -ErrorAction Stop
                    "已移除原先不存在的 $item"
                    continue
                }
                Install-DevArtifact "$archive\backup\$item" $item
                if ((Get-FileHash -LiteralPath "$dev\$item").Hash -ne (Get-FileHash -LiteralPath "$archive\backup\$item").Hash) { throw '校验失败' }
                "已恢复 $item"
            } catch { Write-Warning "恢复 $item 失败，请保留 $archive\backup。$_" }
        }
        throw $failure
    }
} finally {
    if ($locked) { $gate.ReleaseMutex() }
    $gate.Dispose()
}
