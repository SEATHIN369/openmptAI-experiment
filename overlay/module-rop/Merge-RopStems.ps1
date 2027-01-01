param(
    [Parameter(Mandatory=$true)][string]$BaseDelivery,
    [Parameter(Mandatory=$true)][string]$PatchDelivery,
    [Parameter(Mandatory=$true)][string]$Destination
)
$ErrorActionPreference = 'Stop'

function Resolve-Directory([string]$Path,[string]$Name) {
    $resolved = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Path)
    if (!(Test-Path -LiteralPath $resolved -PathType Container)) { throw "$Name must be an existing directory" }
    $resolved
}
function Read-Report([string]$Folder,[string]$Name) {
    $path = Join-Path $Folder 'stem-report.json'
    if (!(Test-Path -LiteralPath $path -PathType Leaf)) { throw "$Name 缂哄皯 stem-report.json" }
    Get-Content -LiteralPath $path -Raw -Encoding UTF8 | ConvertFrom-Json
}
function Get-OutputKey($Stem,$File) { "$($Stem.channel):$($File.format)" }
function Copy-DeliveryFiles([string]$Source,[string]$Target) {
    Get-ChildItem -LiteralPath $Source -File -Recurse | Where-Object { $_.Name -notin @('stem-report.json','SHA256SUMS.txt','render.jsonl') } | ForEach-Object {
        $relative = $_.FullName.Substring($Source.Length + 1)
        $destinationPath = Join-Path $Target $relative
        $parent = Split-Path -Parent $destinationPath
        if (!(Test-Path -LiteralPath $parent)) { New-Item -ItemType Directory -Path $parent -Force | Out-Null }
        Copy-Item -LiteralPath $_.FullName -Destination $destinationPath -Force
    }
}

$base = Resolve-Directory $BaseDelivery 'BaseDelivery'
$patch = Resolve-Directory $PatchDelivery 'PatchDelivery'
$destination = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Destination)
if (Test-Path -LiteralPath $destination) { throw '鍚堝苟鐩爣鐩綍蹇呴』鏄柊鐩綍' }
$baseReport = Read-Report $base 'BaseDelivery'
$patchReport = Read-Report $patch 'PatchDelivery'
if ($baseReport.schema -ne 'rop.stems.v1' -or $patchReport.schema -ne 'rop.stems.v1') { throw '鍙敮鎸?rop.stems.v1 鍒嗚建娓呭崟' }
if ($baseReport.source.sha256 -ne $patchReport.source.sha256) { throw 'base and patch source SHA256 differ' }
if ($baseReport.result.engine -ne $patchReport.result.engine) { throw 'base and patch render engines differ' }
$baseFiles = @($baseReport.files)
$patchFiles = @($patchReport.files)
if (!$patchFiles.Count) { throw 'patch delivery has no media files' }

New-Item -ItemType Directory -Path $destination -Force | Out-Null
try {
    Copy-DeliveryFiles $base $destination
    Copy-DeliveryFiles $patch $destination
    $baseLog = Join-Path $base 'render.jsonl'
    $patchLog = Join-Path $patch 'render.jsonl'
    $mergedLog = Join-Path $destination 'render.jsonl'
    if (Test-Path -LiteralPath $baseLog) { Get-Content -LiteralPath $baseLog -Encoding UTF8 | Set-Content -LiteralPath $mergedLog -Encoding UTF8 }
    if (Test-Path -LiteralPath $patchLog) { Get-Content -LiteralPath $patchLog -Encoding UTF8 | Add-Content -LiteralPath $mergedLog -Encoding UTF8 }

    $stems = @{}
    foreach ($stem in @($baseReport.result.outputs)) { $stems[[string]$stem.channel] = $stem }
    foreach ($stem in @($patchReport.result.outputs)) { $stems[[string]$stem.channel] = $stem }
    $mergedOutputs = @($stems.Values | Sort-Object channel)
    $filesByKey = @{}
    foreach ($file in $baseFiles) { $filesByKey["$($file.channel):$($file.format)"] = $file }
    foreach ($file in $patchFiles) { $filesByKey["$($file.channel):$($file.format)"] = $file }
    $mergedFiles = @()
    foreach ($file in @($filesByKey.Values | Sort-Object channel,format)) {
        $relative = Join-Path 'stems' ([IO.Path]::GetFileName([string]$file.path))
        $target = Join-Path $destination $relative
        if (!(Test-Path -LiteralPath $target -PathType Leaf)) { throw "merged media file is missing $relative" }
        $verification = if ($file.PSObject.Properties.Name -contains 'verification') { $file.verification } else { $null }
        $mergedFiles += [ordered]@{channel=$file.channel;name=$file.name;format=$file.format;path=$relative;bytes=(Get-Item -LiteralPath $target).Length;sha256=(Get-FileHash -Algorithm SHA256 -LiteralPath $target).Hash;verification=$verification}
    }
    foreach ($stem in $mergedOutputs) {
        $first = @($stem.files | Select-Object -First 1)
        if ($first.Count) { $stem.output = Join-Path $destination ([IO.Path]::GetFileName([string]$first[0].output)) }
        foreach ($file in @($stem.files)) {
            $file.output = Join-Path $destination ([IO.Path]::GetFileName([string]$file.output))
        }
    }
    $report = [ordered]@{
        schema='rop.stems.v1'
        createdAt=(Get-Date).ToUniversalTime().ToString('o')
        source=$baseReport.source
        result=$baseReport.result
        files=$mergedFiles
        merge=[ordered]@{schema='rop.stems.merge.v1';baseDelivery=(Split-Path -Leaf $base);patchDelivery=(Split-Path -Leaf $patch);replacedChannels=@($patchReport.result.selectedChannels);createdAt=(Get-Date).ToUniversalTime().ToString('o')}
    }
    $report.result.outputs = $mergedOutputs
    $report.result.selectedChannels = @($mergedOutputs | ForEach-Object channel)
    $report.result.channelCount = $mergedOutputs.Count
    $report | ConvertTo-Json -Depth 30 | Set-Content -LiteralPath (Join-Path $destination 'stem-report.json') -Encoding UTF8
    $sumLines = @(Get-ChildItem -LiteralPath $destination -File -Recurse | Where-Object Name -ne 'SHA256SUMS.txt' | ForEach-Object { $hash=(Get-FileHash -Algorithm SHA256 -LiteralPath $_.FullName).Hash; $relative=$_.FullName.Substring($destination.Length+1); "$hash  $relative" })
    $sumLines | Set-Content -LiteralPath (Join-Path $destination 'SHA256SUMS.txt') -Encoding UTF8
    $archive = "$destination.zip"
    Compress-Archive -Path (Join-Path $destination '*') -DestinationPath $archive -CompressionLevel Optimal
    [ordered]@{delivery=$destination;report=(Join-Path $destination 'stem-report.json');checksums=(Join-Path $destination 'SHA256SUMS.txt');archive=$archive;stems=$mergedOutputs.Count;files=$mergedFiles.Count;replacedChannels=$patchReport.result.selectedChannels} | ConvertTo-Json -Depth 10
} catch {
    if (Test-Path -LiteralPath $destination) { Remove-Item -LiteralPath $destination -Recurse -Force -ErrorAction SilentlyContinue }
    throw
}
