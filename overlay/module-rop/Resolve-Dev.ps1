# 兼容已同步的源码树和仓库内的 overlay 入口。
$root = [IO.Path]::GetFullPath("$PSScriptRoot\..\..")
foreach ($candidate in "$root\OpenMPT-ROP-dev","$root\.build\OpenMPT-ROP-dev") {
    if (Test-Path -LiteralPath "$candidate\run\OpenMPT.exe" -PathType Leaf) { return $candidate }
}
throw '找不到便携开发版的 run\OpenMPT.exe。请先在仓库根目录运行 Build-Local.ps1。'
