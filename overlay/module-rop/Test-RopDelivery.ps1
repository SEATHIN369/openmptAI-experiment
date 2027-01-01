$ErrorActionPreference = 'Stop'
$dev = (& "$PSScriptRoot\Resolve-Dev.ps1")
& "$PSScriptRoot\Initialize-TestFixtures.ps1" -Directory $dev
$destination = Join-Path $dev ('delivery-test-' + [guid]::NewGuid().ToString('N'))
$module = Join-Path $dev 'fixture.it'
try {
    $output = @(powershell.exe -NoProfile -ExecutionPolicy Bypass -File "$PSScriptRoot\Deliver-RopAudio.ps1" `
        -ModulePath $module -Destination $destination -FormatsCsv 'flac,opus' -Title '交付测试' -Comment '自动归档' -Zip 2>&1)
    if ($LASTEXITCODE) { throw ($output -join "`n") }
    $jsonStart = [Array]::FindIndex([string[]]$output, [Predicate[string]]{ param($line) $line.TrimStart().StartsWith('{') })
    if ($jsonStart -lt 0) { throw ($output -join "`n") }
    $result = ($output[$jsonStart..($output.Count - 1)] -join "`n") | ConvertFrom-Json
    if ($result.files -ne 2 -or $result.reviewScore -lt 0 -or !(Test-Path -LiteralPath $result.manifest) -or !(Test-Path -LiteralPath $result.checksums) -or !(Test-Path -LiteralPath $result.archive)) { throw '交付结果摘要不完整' }
    $manifest = Get-Content -LiteralPath $result.manifest -Raw -Encoding UTF8 | ConvertFrom-Json
    if ($manifest.schema -ne 'rop.delivery.v1' -or $manifest.outputs.Count -ne 2 -or $manifest.review.passed -ne $true) { throw 'manifest 内容不完整' }
    $sumLines = Get-Content -LiteralPath $result.checksums -Encoding UTF8
    foreach ($line in $sumLines) {
        if ($line -notmatch '^([0-9A-Fa-f]{64})  (.+)$') { throw "SHA256 行格式错误 $line" }
        $file = Join-Path $destination $Matches[2]
        if (!(Test-Path -LiteralPath $file) -or (Get-FileHash -LiteralPath $file).Hash -ne $Matches[1].ToUpperInvariant()) { throw "SHA256 校验失败 $file" }
    }
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $archiveEntries = [IO.Compression.ZipFile]::OpenRead($result.archive).Entries | Select-Object -ExpandProperty FullName
    foreach ($name in @('report.json','manifest.json','SHA256SUMS.txt','fixture.flac','fixture.opus')) {
        if ($name -notin $archiveEntries) { throw "ZIP 缺少 $name" }
    }
    "RopDelivery PASS $($manifest.outputs.Count) manifest entries, $($sumLines.Count) checksums, ZIP archive, score $($result.reviewScore)"
} finally {
    if (Test-Path -LiteralPath $destination) { Remove-Item -LiteralPath $destination -Recurse -Force -ErrorAction SilentlyContinue }
    if (Test-Path -LiteralPath "$destination.zip") { Remove-Item -LiteralPath "$destination.zip" -Force -ErrorAction SilentlyContinue }
}
