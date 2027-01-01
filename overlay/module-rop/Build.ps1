# 构建独立开发版本，复用已有依赖。不安装，也不切换现有模组状态。
param(
    [string]$MSBuild = 'C:\Program Files\Microsoft Visual Studio\18\Community\MSBuild\Current\Bin\MSBuild.exe',
    [string]$Toolset = '14.51.36231'
)
$ErrorActionPreference = 'Stop'
$previous = $env:_CL_
$previousCount = $env:CL_MPCount
Push-Location "$PSScriptRoot\.."
try {
    $options = @('/p:Configuration=Release', '/p:Platform=x64', "/p:VCToolsVersion=$Toolset", '/v:minimal', '/nologo')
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

    # 该版本编译器使用 C++23 预览开关。限制并行数以控制内存占用。
    $env:_CL_ = '/std:c++23preview /MP5'
    $env:CL_MPCount = '5'
    & $MSBuild build\vs2026win11\OpenMPT.vcxproj @options /p:MptVariant=magic /p:MptVariantSuffix=-rop /p:BuildProjectReferences=false /m:2
    if ($LASTEXITCODE) { throw '宿主构建失败' }
    & $MSBuild build\vs2026win11\OpenMPT-Language-zh-CN\OpenMPT-Language-zh-CN.vcxproj @options /p:BuildProjectReferences=false
    if ($LASTEXITCODE) { throw '简体中文资源构建失败' }
    Get-Item bin\release\vs2026-win11-static\amd64-rop\OpenMPT.exe, bin\release\vs2026-win11-static\amd64-rop\OpenMPT.pdb, bin\release\vs2026-win11-static\amd64\OpenMPT-zh-CN.dll, module-rop\out\x64\Release\RopServer.dll, module-rop\out\x64\Release\RopClient.exe, module-rop\out\x64\Release\RopSession.exe, module-rop\out\x64\Release\RopRender.exe, module-rop\out\x64\Release\AI-Debug.dll, module-rop\out\x64\Release\RopWatch.exe, module-patterndrop\out\x64\Release\PatternDrop.dll, module-crossdrag\out\x64\Release\CrossDrag.dll, module-favorites\out\x64\Release\Collector.dll, module-scoreexport\out\x64\Release\ScoreExport.dll
} finally {
    $env:_CL_ = $previous
    $env:CL_MPCount = $previousCount
    Pop-Location
}
