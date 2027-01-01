# 在单独的临时仓库测试同步，不改当前工作树和已有构建结果。
param([string]$Upstream)
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path "$PSScriptRoot\..\..").Path
if (!$Upstream) { $Upstream = "$root\.build\OpenMPT-src" }
$upstreamPath = (Resolve-Path -LiteralPath $Upstream).Path
$work = Join-Path ([IO.Path]::GetTempPath()) ("mpt-sync-" + [guid]::NewGuid().ToString('N'))
$build = "$work\.build\OpenMPT-src"
function Sync-TestTree {
    & "$work\Build-Local.ps1" -PrepareOnly -Upstream $upstreamPath
}
try {
    [void][IO.Directory]::CreateDirectory("$work\overlay\module-rop")
    [void][IO.Directory]::CreateDirectory("$work\overlay\old-dir")
    Copy-Item "$root\Build-Local.ps1" $work
    Copy-Item "$PSScriptRoot\Build.ps1" "$work\overlay\module-rop"
    Set-Content "$work\overlay\old-dir\old.h" 'test'
    Set-Content "$work\overlay\LICENSE" 'test'
    & git.exe -C $work init -q
    & git.exe -C $work add overlay
    if ($LASTEXITCODE) { throw '建立测试仓库失败' }
    Sync-TestTree
    if (!(Test-Path "$build\old-dir\old.h") -or (Get-Content "$build\LICENSE") -ne 'test') { throw '首次覆盖失败' }
    Set-Content "$build\keep.txt" 'keep'
    & git.exe -C $work mv overlay/old-dir/old.h overlay/new.h
    & git.exe -C $work rm -q -f overlay/LICENSE
    if ($LASTEXITCODE) { throw '准备移除失败' }
    Sync-TestTree
    if ((Test-Path "$build\old-dir") -or !(Test-Path "$build\new.h") -or !(Test-Path "$build\keep.txt")) { throw '清理范围错误' }
    & git.exe -C $build diff --quiet HEAD -- LICENSE
    if ($LASTEXITCODE) { throw '未还原上游文件' }
    Add-Content "$build\.git\openmptAI-overlay-manifest" 'overlay/../../Build-Local.ps1' -Encoding UTF8
    $rejected = $false
    try { Sync-TestTree } catch { if ($_.Exception.Message -notlike '非法覆盖路径*') { throw }; $rejected = $true }
    if (!$rejected -or !(Test-Path "$work\Build-Local.ps1")) { throw '未拒绝越界路径' }
    'Overlay PASS'
} finally {
    if ((Test-Path -LiteralPath $work) -and (Resolve-Path -LiteralPath $work).Path -eq $work) {
        Remove-Item -LiteralPath $work -Recurse -Force
    }
}
