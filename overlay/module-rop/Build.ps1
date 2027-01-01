# 在已还原的上游树中构建。外部库和宿主按项目引用顺序增量编译。
param(
    [string]$MSBuild,
    [string]$Toolset,
    [ValidateRange(1,32)][int]$Jobs = 5,
    [switch]$CheckOnly
)
$ErrorActionPreference = 'Stop'

$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
if (!$MSBuild) {
    if (!(Test-Path -LiteralPath $vswhere)) { throw '请先安装 Visual Studio 2026 或 Build Tools 及 C++ 桌面开发组件。' }
    $installs = & $vswhere -products '*' -version '[18.0,19.0)' -requires Microsoft.Component.MSBuild Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
} else {
    $MSBuild = (Resolve-Path -LiteralPath $MSBuild).Path
    $installs = [IO.Path]::GetFullPath((Join-Path (Split-Path $MSBuild) '..\..\..'))
}
foreach ($install in $installs) {
    $tools = Join-Path $install 'VC\Tools\MSVC'
    if (!(Test-Path -LiteralPath $tools)) { continue }
    $found = Get-ChildItem -LiteralPath $tools -Directory | Where-Object {
        $_.Name -match '^14\.5\d\.\d+$' -and (!$Toolset -or $_.Name -eq $Toolset) -and
        (Test-Path "$($_.FullName)\bin\Hostx64\x64\cl.exe") -and
        (Test-Path "$($_.FullName)\atlmfc\include\afxwin.h") -and
        (Test-Path "$($_.FullName)\atlmfc\lib\x64\uafxcw.lib") -and
        (Test-Path "$($_.FullName)\lib\spectre\x64\libcmt.lib") -and
        (Test-Path "$($_.FullName)\atlmfc\lib\spectre\x64\atls.lib") -and
        (Test-Path "$($_.FullName)\atlmfc\lib\spectre\x64\uafxcw.lib")
    } | Sort-Object { [version]$_.Name } -Descending | Select-Object -First 1
    if ($found) {
        $Toolset = $found.Name
        if (!$MSBuild) { $MSBuild = Join-Path $install 'MSBuild\Current\Bin\MSBuild.exe' }
        break
    }
}
if (!$found -or !(Test-Path -LiteralPath $MSBuild)) { throw '请在 VS Installer 中检查 MSBuild、MSVC v145 x64 和 MFC，并为同一工具集安装支持 Spectre 缓解的 C++、ATL 和 MFC 库。' }
$kits = Get-ItemPropertyValue -LiteralPath 'HKLM:\SOFTWARE\Microsoft\Windows Kits\Installed Roots' -Name KitsRoot10
$sdk = '10.0.28000.0'
foreach ($file in "Include\$sdk\um\Windows.h","Lib\$sdk\um\x64\kernel32.lib","bin\$sdk\x64\rc.exe") {
    if (!(Test-Path -LiteralPath (Join-Path $kits $file))) { throw "缺少 Windows SDK $sdk，请在 VS Installer 中安装。" }
}
$python = (Get-Command python.exe -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1).Source
if (!$python) { throw '请安装 Python 3 并将 python.exe 加入 PATH。' }
& $python -c 'import sys; sys.exit(sys.version_info.major != 3)'
if ($LASTEXITCODE) { throw '中文资源生成需要 Python 3。' }
Write-Host "MSBuild $MSBuild / MSVC $Toolset / SDK $sdk / Python $python"
if ($CheckOnly) { return }

$previousCount = $env:CL_MPCount
Push-Location "$PSScriptRoot\.."
try {
    $env:CL_MPCount = "$Jobs"
    $options = @('/p:Configuration=Release','/p:Platform=x64',"/p:VCToolsVersion=$Toolset",
        '/v:minimal','/nologo','/m:1','/nr:false',"/p:ForceImportBeforeCppTargets=$PSScriptRoot\Msvc.targets")
    & $python .\mptrack\res\make_zh_rc.py --variant=magic
    if ($LASTEXITCODE) { throw '简体中文资源生成失败' }

    # 由 MSBuild 编译上游引用的编解码器、音频设备库及 libopenmpt。
    & $MSBuild build\vs2026win11\OpenMPT.vcxproj @options /p:MptVariant=magic /p:MptVariantSuffix=-rop
    if ($LASTEXITCODE) { throw '宿主或其依赖构建失败' }
    & $MSBuild build\vs2026win11\openmpt123.vcxproj @options
    if ($LASTEXITCODE) { throw 'openmpt123 或其依赖构建失败' }
    & $MSBuild module-rop\RopWatch.vcxproj @options
    if ($LASTEXITCODE) { throw '退出监测构建失败' }
    & $MSBuild module-rop\AiDebug.vcxproj @options
    if ($LASTEXITCODE) { throw '诊断模组构建失败' }
    & $MSBuild module-rop\RopServer.vcxproj @options
    if ($LASTEXITCODE) { throw 'ROP 构建失败' }

    & $MSBuild module-rop\RopClient.vcxproj @options
    if ($LASTEXITCODE) { throw '自动化客户端构建失败' }
    & $MSBuild module-rop\RopSession.vcxproj @options
    if ($LASTEXITCODE) { throw 'AI 会话代理构建失败' }
    & $MSBuild module-rop\RopRender.vcxproj @options
    if ($LASTEXITCODE) { throw '独立渲染器构建失败' }
    foreach ($module in @(
        @{ Project='module-patterndrop\PatternDrop.vcxproj'; Name='音色包拖放模块' },
        @{ Project='module-crossdrag\CrossDrag.vcxproj'; Name='跨实例拖放模块' },
        @{ Project='module-favorites\Collector.vcxproj'; Name='收藏夹模块' },
        @{ Project='module-scoreexport\ScoreExport.vcxproj'; Name='乐谱导出模块' }
    )) {
        & $MSBuild $module.Project @options
        if ($LASTEXITCODE) { throw "$($module.Name)构建失败" }
    }

    # MSVC 14.51 增量链接纯资源 DLL 会触发 LNK1000，只对此项目禁用增量链接。
    & $MSBuild build\vs2026win11\OpenMPT-Language-zh-CN\OpenMPT-Language-zh-CN.vcxproj @options /p:LinkIncremental=false
    if ($LASTEXITCODE) { throw '简体中文资源构建失败' }
    Get-Item bin\release\vs2026-win11-static\amd64\openmpt123.exe, bin\release\vs2026-win11-static\amd64\openmpt-lame.dll, bin\release\vs2026-win11-static\amd64\openmpt-mpg123.dll
    Get-Item bin\release\vs2026-win11-static\amd64-rop\OpenMPT.exe, bin\release\vs2026-win11-static\amd64-rop\OpenMPT.pdb, bin\release\vs2026-win11-static\amd64\OpenMPT-zh-CN.dll, module-rop\out\x64\Release\RopServer.dll, module-rop\out\x64\Release\RopClient.exe, module-rop\out\x64\Release\RopSession.exe, module-rop\out\x64\Release\RopRender.exe, module-rop\out\x64\Release\AI-Debug.dll, module-rop\out\x64\Release\RopWatch.exe, module-patterndrop\out\x64\Release\PatternDrop.dll, module-crossdrag\out\x64\Release\CrossDrag.dll, module-favorites\out\x64\Release\Collector.dll, module-scoreexport\out\x64\Release\ScoreExport.dll
} finally {
    $env:CL_MPCount = $previousCount
    Pop-Location
}
