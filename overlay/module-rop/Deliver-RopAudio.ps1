param(
    [Parameter(Mandatory=$true)][string]$ModulePath,
    [Parameter(Mandatory=$true)][string]$Destination,
    [ValidateSet('wav','flac','mp3','ogg','opus')][string[]]$Formats = @('wav','flac','mp3','ogg','opus'),
    [string]$FormatsCsv,
    [string]$Title, [string]$Artist, [string]$Album, [string]$Comment,
    [int]$Subsong = 0,
    [switch]$Zip,
    [string]$Renderer
)
$ErrorActionPreference = 'Stop'
if (!$Renderer) { $Renderer = Join-Path $PSScriptRoot '..\..\OpenMPT-ROP-dev\RopRender.exe' }
if ($FormatsCsv) { $Formats = @($FormatsCsv -split '[,; ]+' | Where-Object { $_ }) }
foreach ($format in $Formats) { if ($format -notin @('wav','flac','mp3','ogg','opus')) { throw "不支持格式 $format" } }
$module = Get-Item -LiteralPath $ModulePath
if ($module.PSIsContainer) { throw '请提供已保存的工程文件' }
$folder = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Destination)
if (Test-Path -LiteralPath $folder) { throw '交付目录必须是新目录' }
$exportArgs = @{
    ModulePath = $module.FullName
    Destination = $folder
    Formats = $Formats
    Subsong = $Subsong
    Renderer = $Renderer
}
foreach ($name in @('Title','Artist','Album','Comment')) {
    if (Get-Variable -Name $name -ValueOnly) { $exportArgs[$name] = Get-Variable -Name $name -ValueOnly }
}
try {
    & (Join-Path $PSScriptRoot 'Export-RopAudio.ps1') @exportArgs
    if ($LASTEXITCODE) { throw "批量导出脚本退出码 $LASTEXITCODE" }
    $reportPath = Join-Path $folder 'report.json'
    if (!(Test-Path -LiteralPath $reportPath)) { throw '缺少 report.json' }
    $report = Get-Content -LiteralPath $reportPath -Raw -Encoding UTF8 | ConvertFrom-Json
    if ($report.review.status -ne 'reviewed' -or $report.review.failures -ne 0 -or $report.review.passed -ne $true) {
        throw "技术复核未通过，score=$($report.review.score) failures=$($report.review.failures)"
    }
    $entries = @()
    foreach ($output in @($report.result.outputs)) {
        $file = Get-Item -LiteralPath $output.output
        $entries += [ordered]@{
            path = $file.Name
            bytes = $file.Length
            sha256 = (Get-FileHash -LiteralPath $file.FullName -Algorithm SHA256).Hash
        }
    }
    $manifest = [ordered]@{
        schema = 'rop.delivery.v1'
        createdAt = (Get-Date).ToUniversalTime().ToString('o')
        source = [ordered]@{
            path = $module.FullName
            bytes = $module.Length
            sha256 = (Get-FileHash -LiteralPath $module.FullName -Algorithm SHA256).Hash
        }
        request = $report.request
        review = $report.review
        outputs = $entries
    }
    $manifestPath = Join-Path $folder 'manifest.json'
    $manifest | ConvertTo-Json -Depth 20 | Set-Content -LiteralPath $manifestPath -Encoding UTF8
    $sumLines = @(Get-ChildItem -LiteralPath $folder -File | Where-Object Name -ne 'SHA256SUMS.txt' |
        ForEach-Object {
            $digest = (Get-FileHash -LiteralPath $_.FullName -Algorithm SHA256).Hash
            "$digest  $($_.Name)"
        })
    $sumLines | Set-Content -LiteralPath (Join-Path $folder 'SHA256SUMS.txt') -Encoding UTF8
    $archive = $null
    if ($Zip) {
        $archive = "$folder.zip"
        Compress-Archive -Path (Join-Path $folder '*') -DestinationPath $archive -CompressionLevel Optimal
    }
    [ordered]@{
        delivery = $folder
        manifest = $manifestPath
        checksums = (Join-Path $folder 'SHA256SUMS.txt')
        archive = $archive
        files = $entries.Count
        reviewScore = $report.review.score
    } | ConvertTo-Json -Depth 8
} catch {
    if (Test-Path -LiteralPath $folder) {
        Remove-Item -LiteralPath $folder -Recurse -Force -ErrorAction SilentlyContinue
    }
    throw
}
