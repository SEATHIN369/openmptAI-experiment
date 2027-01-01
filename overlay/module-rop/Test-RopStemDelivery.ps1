$ErrorActionPreference = 'Stop'
$dev=(& "$PSScriptRoot\Resolve-Dev.ps1")
& "$PSScriptRoot\Initialize-TestFixtures.ps1" -Directory $dev
$destination=Join-Path $dev ('stem-delivery-test-' + [guid]::NewGuid().ToString('N'))
$subsetDestination=Join-Path $dev ('stem-delivery-subset-test-' + [guid]::NewGuid().ToString('N'))
$mergedDestination=Join-Path $dev ('stem-delivery-merged-test-' + [guid]::NewGuid().ToString('N'))
try {
    $output=@(powershell.exe -NoProfile -ExecutionPolicy Bypass -File "$PSScriptRoot\Deliver-RopStems.ps1" -ModulePath (Join-Path $dev 'fixture.it') -Destination $destination -FormatsCsv 'wav,flac' -Renderer (Join-Path $dev 'RopRender.exe') 2>&1)
    if($LASTEXITCODE){throw ($output -join "`n")}
    $start=[Array]::FindIndex([string[]]$output,[Predicate[string]]{param($line)$line.TrimStart().StartsWith('{')})
    if($start -lt 0){throw ($output -join "`n")}
    $result=($output[$start..($output.Count-1)] -join "`n")|ConvertFrom-Json
    if($result.stems -ne 7 -or $result.files -ne 14 -or !(Test-Path $result.report) -or !(Test-Path $result.archive)){throw '交付摘要不完整'}
    $report=Get-Content $result.report -Raw -Encoding UTF8|ConvertFrom-Json
    if($report.schema -ne 'rop.stems.v1' -or $report.files.Count -ne 14 -or $report.result.engine -ne 'libopenmpt'){throw '分轨清单不完整'}
    $lines=Get-Content $result.checksums -Encoding UTF8
    foreach($line in $lines){if($line -notmatch '^([0-9A-F]{64})  (.+)$'){throw '哈希格式错误'};$file=Join-Path $destination $Matches[2];if(!(Test-Path $file) -or (Get-FileHash $file).Hash -ne $Matches[1]){throw "哈希失败 $file"}}
    $subsetOutput=@(powershell.exe -NoProfile -ExecutionPolicy Bypass -File "$PSScriptRoot\Deliver-RopStems.ps1" -ModulePath (Join-Path $dev 'fixture.it') -Destination $subsetDestination -FormatsCsv 'wav' -ChannelsCsv '1,3' -Renderer (Join-Path $dev 'RopRender.exe') 2>&1)
    if($LASTEXITCODE){throw ($subsetOutput -join "`n")}
    $subsetStart=[Array]::FindIndex([string[]]$subsetOutput,[Predicate[string]]{param($line)$line.TrimStart().StartsWith('{')})
    if($subsetStart -lt 0){throw ($subsetOutput -join "`n")}
    $subset=($subsetOutput[$subsetStart..($subsetOutput.Count-1)] -join "`n")|ConvertFrom-Json
    if($subset.stems -ne 2 -or $subset.files -ne 2 -or (@($subset.channels) -join ',') -ne '1,3'){throw '指定通道交付摘要不完整'}
    $subsetReport=Get-Content $subset.report -Raw -Encoding UTF8|ConvertFrom-Json
    if($subsetReport.result.selectedChannels.Count -ne 2 -or (@($subsetReport.result.selectedChannels) -join ',') -ne '1,3'){throw '指定通道清单不完整'}
    $mergeOutput=@(powershell.exe -NoProfile -ExecutionPolicy Bypass -File "$PSScriptRoot\Merge-RopStems.ps1" -BaseDelivery $destination -PatchDelivery $subsetDestination -Destination $mergedDestination 2>&1)
    if($LASTEXITCODE){throw ($mergeOutput -join "`n")}
    $mergeStart=[Array]::FindIndex([string[]]$mergeOutput,[Predicate[string]]{param($line)$line.TrimStart().StartsWith('{')})
    if($mergeStart -lt 0){throw ($mergeOutput -join "`n")}
    $merged=($mergeOutput[$mergeStart..($mergeOutput.Count-1)] -join "`n")|ConvertFrom-Json
    if($merged.stems -ne 7 -or $merged.files -ne 14 -or (@($merged.replacedChannels) -join ',') -ne '1,3' -or !(Test-Path $merged.archive)){throw '合并交付摘要不完整'}
    $mergedReport=Get-Content $merged.report -Raw -Encoding UTF8|ConvertFrom-Json
    if($mergedReport.merge.schema -ne 'rop.stems.merge.v1' -or $mergedReport.files.Count -ne 14){throw '合并清单不完整'}
    "RopStemDelivery PASS stems=$($result.stems) files=$($result.files) checksums=$($lines.Count) subset=$($subset.stems) merged=$($merged.stems)"
}finally{
    if(Test-Path $destination){Remove-Item $destination -Recurse -Force -ErrorAction SilentlyContinue}
    if(Test-Path "$destination.zip"){Remove-Item "$destination.zip" -Force -ErrorAction SilentlyContinue}
    if(Test-Path $subsetDestination){Remove-Item $subsetDestination -Recurse -Force -ErrorAction SilentlyContinue}
    if(Test-Path "$subsetDestination.zip"){Remove-Item "$subsetDestination.zip" -Force -ErrorAction SilentlyContinue}
    if(Test-Path $mergedDestination){Remove-Item $mergedDestination -Recurse -Force -ErrorAction SilentlyContinue}
    if(Test-Path "$mergedDestination.zip"){Remove-Item "$mergedDestination.zip" -Force -ErrorAction SilentlyContinue}
}
