# 构建目录由此脚本管理。只修改 overlay 内的源码，避免下次同步时丢失更改。
[CmdletBinding()]
param(
    [string]$Upstream,
    [string]$MSBuild,
    [string]$Toolset,
    [ValidateRange(1,32)][int]$Jobs = 5,
    [switch]$PrepareOnly
)
$ErrorActionPreference = 'Stop'
$base = '8ec17a9c2084ac43720fec0f5c973cb7a9ab3b53'
$work = Join-Path $PSScriptRoot '.build'
$src = Join-Path $work 'OpenMPT-src'
$marker = Join-Path $src '.git\openmptAI-base'
$options = @{ MSBuild=$MSBuild; Toolset=$Toolset; Jobs=$Jobs }

function Invoke-BuildGit {
    & git.exe @args
    if ($LASTEXITCODE) { throw "Git 命令失败，退出码 $LASTEXITCODE" }
}
$files = @(Invoke-BuildGit -C $PSScriptRoot -c core.quotepath=false ls-files -- overlay/)
if ('overlay/module-rop/Build.ps1' -notin $files) { throw '请从 Git 克隆的协作仓库运行此脚本。' }
& "$PSScriptRoot\overlay\module-rop\Build.ps1" @options -CheckOnly

if (!(Test-Path -LiteralPath $src)) {
    Invoke-BuildGit init --quiet $src
    Set-Content -LiteralPath $marker -Value $base -Encoding ascii
}
if (!(Test-Path -LiteralPath $marker) -or (Get-Content -LiteralPath $marker -Raw).Trim() -ne $base) {
    throw "构建目录不属于当前基线。请保留原目录，改用新的克隆。$src"
}
if (!(Test-Path -LiteralPath "$src\.git\openmptAI-ready")) {
    # 只检出指定提交，不读取本地上游仓库的工作树、配置或未提交文件。
    $source = if ($Upstream) { (Resolve-Path -LiteralPath $Upstream).Path } else { 'https://github.com/OpenMPT/OpenMPT.git' }
    Invoke-BuildGit -C $src fetch --depth=1 --no-tags $source $base
    Invoke-BuildGit -C $src checkout --quiet --detach $base
    Set-Content -LiteralPath "$src\.git\openmptAI-ready" -Value $base -Encoding ascii
}
if ((Invoke-BuildGit -C $src rev-parse HEAD) -ne $base) { throw '上游版本不一致，已停止。' }

# 只同步仓库跟踪的定制文件，跳过内容未变的文件以保留增量编译结果。
foreach ($item in $files) {
    $from = Join-Path $PSScriptRoot $item
    $to = Join-Path $src $item.Substring('overlay/'.Length)
    if ((Test-Path -LiteralPath $to) -and (Get-FileHash -LiteralPath $from).Hash -eq (Get-FileHash -LiteralPath $to).Hash) { continue }
    [void][IO.Directory]::CreateDirectory((Split-Path $to))
    Copy-Item -LiteralPath $from -Destination $to -Force
}
Write-Host "上游 $base，已同步 $($files.Count) 个定制文件至 $src"
if ($PrepareOnly) { return }
& "$src\module-rop\Build.ps1" @options
& "$src\module-rop\New-Portable.ps1"
