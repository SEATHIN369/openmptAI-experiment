# 只组装本次源码构建的便携副本，不复制本机配置、图片、音源或测试作品。
$ErrorActionPreference = 'Stop'
$src = (Resolve-Path "$PSScriptRoot\..").Path
$dev = Join-Path (Split-Path $src) 'OpenMPT-ROP-dev'
$run = Join-Path $dev 'run'
$marker = Join-Path $dev '.openmptAI-portable'
if (!(Test-Path -LiteralPath $dev)) {
    [void][IO.Directory]::CreateDirectory($dev)
    New-Item -Path $marker -ItemType File | Out-Null
}
if (!(Test-Path -LiteralPath $marker -PathType Leaf)) { throw "已有其他开发目录，保留原样。$dev" }
$busy = Get-Process -Name OpenMPT,RopClient,RopRender,RopWatch,RopSession,openmpt123 -ErrorAction SilentlyContinue |
    Where-Object { $_.Path -and $_.Path.StartsWith("$dev\",[StringComparison]::OrdinalIgnoreCase) }
if ($busy) { throw '请先关闭此构建目录中的宿主和调试工具，再重新运行构建。' }

$bin = "$src\bin\release\vs2026-win11-static\amd64"
$out = 'out\x64\Release'
[void][IO.Directory]::CreateDirectory($run)
foreach ($file in 'OpenMPT.exe','OpenMPT.pdb') {
    Copy-Item -LiteralPath "$bin-rop\$file" -Destination $run -Force
}
Copy-Item -LiteralPath "$bin\OpenMPT-zh-CN.dll" -Destination $run -Force
Copy-Item -LiteralPath "$src\LICENSE" -Destination $dev -Force
Copy-Item -LiteralPath "$bin\openmpt123.exe" -Destination $dev -Force
foreach ($codec in 'openmpt-mpg123.dll','openmpt-lame.dll') {
    foreach ($dir in $run,$dev) { Copy-Item -LiteralPath "$bin\$codec" -Destination $dir -Force }
}
foreach ($tool in 'RopClient','RopSession','RopRender') {
    Copy-Item -LiteralPath "$PSScriptRoot\$out\$tool.exe" -Destination $dev -Force
}
foreach ($module in @(
    @{ Id='rop'; Source='rop'; Dll='RopServer.dll'; Manifest='mod.ini' },
    @{ Id='ai-debug'; Source='rop'; Dll='AI-Debug.dll'; Manifest='debug\mod.ini' },
    @{ Id='collector'; Source='favorites'; Dll='Collector.dll'; Manifest='mod.ini' },
    @{ Id='pattern-drop'; Source='patterndrop'; Dll='PatternDrop.dll'; Name='音色包拖放'; Version='1.1' },
    @{ Id='cross-drag'; Source='crossdrag'; Dll='CrossDrag.dll'; Name='跨实例拖放'; Version='1.0' },
    @{ Id='score-export'; Source='scoreexport'; Dll='ScoreExport.dll'; Name='曲谱导出'; Version='1.0' }
)) {
    $folder = "$run\Mod\$($module.Id)"
    $project = "$src\module-$($module.Source)"
    [void][IO.Directory]::CreateDirectory($folder)
    Copy-Item -LiteralPath "$project\$out\$($module.Dll)" -Destination $folder -Force
    $ini = "$folder\mod.ini"
    if (!(Test-Path -LiteralPath $ini)) {
        if ($module.Manifest) {
            Copy-Item -LiteralPath "$project\$($module.Manifest)" -Destination $ini
        } else {
            @('[Module]',"Id=$($module.Id)","Name=$($module.Name)","Version=$($module.Version)",
              'Type=native',"Dll=$($module.Dll)",'Enabled=1') | Set-Content -LiteralPath $ini -Encoding UTF8
        }
    }
}
Copy-Item -LiteralPath "$PSScriptRoot\$out\RopWatch.exe" -Destination "$run\Mod\ai-debug" -Force
if (!(Test-Path -LiteralPath "$run\OpenMPT.portable")) { New-Item -ItemType File -Path "$run\OpenMPT.portable" | Out-Null }
if (!(Test-Path -LiteralPath "$run\mptrack.ini")) {
    @('[Version]','Version=1.33.00.27','[Misc]','UseSingleInstance=0','[Update]','Enabled=0') |
        Set-Content -LiteralPath "$run\mptrack.ini" -Encoding Unicode
}
Write-Host "便携开发版已就绪 $run\OpenMPT.exe"
