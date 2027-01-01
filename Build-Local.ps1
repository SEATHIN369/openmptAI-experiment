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

# 清单只记录本脚本管理的相对路径，不扫描或删除未登记的构建产物。
$manifest = Join-Path $src '.git\openmptAI-overlay-manifest'
function Get-OverlayTarget([string]$item) {
    if (!$item.StartsWith('overlay/') -or $item -match '[:\\*?"<>|~]' -or
        $item -match '(^|/)(\.git|[^/]*[. ]|)(/|$)') { throw "非法覆盖路径 $item" }
    $path = $src
    foreach ($part in $item.Substring(8).Split('/')) {
        $path = [IO.Path]::GetFullPath((Join-Path $path $part))
        if (!$path.StartsWith("$src\",[StringComparison]::OrdinalIgnoreCase)) { throw "路径越界 $item" }
        if ((Test-Path -LiteralPath $path) -and
            ((Get-Item -Force -LiteralPath $path).Attributes -band [IO.FileAttributes]::ReparsePoint)) {
            throw "覆盖路径包含重解析点 $item"
        }
    }
    return $path
}
foreach ($dir in $work,$src,"$src\.git") {
    if ((Get-Item -LiteralPath $dir -Force).Attributes -band [IO.FileAttributes]::ReparsePoint) { throw "构建路径包含重解析点 $dir" }
}
$stale = @()
if (Test-Path -LiteralPath $manifest) {
    $stale = @(Get-Content -LiteralPath $manifest -Encoding UTF8 | Where-Object { $_ -notin $files })
}

# 只同步仓库跟踪的定制文件，跳过内容未变的文件以保留增量编译结果。
foreach ($item in $files) {
    $from = Join-Path $PSScriptRoot $item
    $to = Get-OverlayTarget $item
    if ((Test-Path -LiteralPath $to) -and (Get-FileHash -LiteralPath $from).Hash -eq (Get-FileHash -LiteralPath $to).Hash) { continue }
    [void][IO.Directory]::CreateDirectory((Split-Path $to))
    Copy-Item -LiteralPath $from -Destination $to -Force
}
if ($stale.Count) {
    $upstreamFiles = @(Invoke-BuildGit -C $src -c core.quotepath=false ls-tree -r --name-only $base)
    foreach ($item in $stale) {
        $path = Get-OverlayTarget $item
        $relative = $item.Substring(8)
        if ($relative -in $upstreamFiles) {
            # 取消对原生文件的覆盖时恢复固定基线，不能留下旧版定制内容。
            Invoke-BuildGit -C $src --literal-pathspecs restore "--source=$base" --worktree -- $relative
            continue
        }
        if (Test-Path -LiteralPath $path -PathType Leaf) { Remove-Item -LiteralPath $path -Force }
        $dir = Split-Path $path
        while ($dir -ne $src -and [IO.Directory]::Exists($dir) -and ![IO.Directory]::GetFileSystemEntries($dir).Length) {
            [IO.Directory]::Delete($dir, $false)
            $dir = Split-Path $dir
        }
    }
}
$files | Set-Content -LiteralPath "$manifest.tmp" -Encoding UTF8
Move-Item -LiteralPath "$manifest.tmp" -Destination $manifest -Force
Write-Host "上游 $base，已同步 $($files.Count) 个定制文件至 $src"
if ($PrepareOnly) { return }
& "$src\module-rop\Build.ps1" @options
& "$src\module-rop\New-Portable.ps1"
