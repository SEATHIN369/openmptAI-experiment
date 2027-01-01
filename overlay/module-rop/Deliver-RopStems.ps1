param(
    [Parameter(Mandatory=$true)][string]$ModulePath,
    [Parameter(Mandatory=$true)][string]$Destination,
    [string]$FormatsCsv = 'wav,flac',
    [int]$Subsong = 0,
    [string]$ChannelsCsv = '',
    [string]$Renderer
)
$ErrorActionPreference = 'Stop'
if (!$Renderer) { $Renderer = Join-Path $PSScriptRoot '..\..\OpenMPT-ROP-dev\RopRender.exe' }
$module = Get-Item -LiteralPath $ModulePath
if ($module.PSIsContainer) { throw '请提供已保存的工程文件' }
$formats = @($FormatsCsv -split '[,; ]+' | Where-Object { $_ } | ForEach-Object { $_.ToLowerInvariant() })
if (!$formats.Count -or @($formats | Where-Object { $_ -notin @('wav','flac') }).Count) { throw 'FormatsCsv 只支持 wav 和 flac' }
$channels = $null
if ($ChannelsCsv.Trim()) {
    $channels = @($ChannelsCsv -split '[,; ]+' | Where-Object { $_ } | ForEach-Object {
        $channel = 0
        if (![int]::TryParse($_, [ref]$channel) -or $channel -lt 0) { throw 'ChannelsCsv 只支持从 0 开始的非负整数' }
        $channel
    })
    if (!$channels.Count -or $channels.Count -ne @($channels | Select-Object -Unique).Count) { throw 'ChannelsCsv 不能包含重复通道' }
}
$folder = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Destination)
if (Test-Path -LiteralPath $folder) { throw '分轨交付目录必须是新目录' }
$exe = (Resolve-Path -LiteralPath $Renderer).Path
$log = Join-Path $folder 'render.jsonl'
$stemsDirectory = Join-Path $folder 'stems'
$start = [Diagnostics.ProcessStartInfo]::new($exe, ('"' + $log + '"'))
$start.UseShellExecute = $false; $start.CreateNoWindow = $true
$start.RedirectStandardInput = $true; $start.RedirectStandardOutput = $true; $start.RedirectStandardError = $true
$start.StandardOutputEncoding = [Text.UTF8Encoding]::new($false)
$process = [Diagnostics.Process]::Start($start)
function Send-StemDeliveryRequest([string]$Method,[hashtable]$Params) {
    $request = @{jsonrpc='2.0';id=1;method=$Method;params=$Params} | ConvertTo-Json -Compress -Depth 12
    $bytes = [Text.Encoding]::UTF8.GetBytes($request + [char]10)
    $process.StandardInput.BaseStream.Write($bytes,0,$bytes.Length); $process.StandardInput.BaseStream.Flush()
    $line = $process.StandardOutput.ReadLine()
    if (!$line) { throw "渲染器提前退出 $($process.StandardError.ReadToEnd())" }
    $reply = $line | ConvertFrom-Json
    if ($reply.error) { throw $reply.error.message }
    $reply.result
}
$jobId = $null
try {
    $renderChannels = if ($null -eq $channels) { 'all' } else { $channels }
    $job = Send-StemDeliveryRequest 'render.stems' @{input=$module.FullName;outputDirectory=$stemsDirectory;samplerate=48000;subsong=$Subsong;channels=$renderChannels;formats=$formats}
    $jobId = $job.jobId
    do { Start-Sleep -Milliseconds 100; $state = Send-StemDeliveryRequest 'render.status' @{jobId=$jobId} } while ($state.status -in @('queued','running'))
    if ($state.status -ne 'completed') { throw "$($state.status) $($state.error.message)" }
    $process.StandardInput.Close(); [void]$process.WaitForExit(10000)
    if ($process.ExitCode -ne 0) { throw "渲染器退出码 $($process.ExitCode)" }
    $files = @()
    foreach ($stem in $state.output.outputs) {
        foreach ($file in $stem.files) {
            $item = Get-Item -LiteralPath $file.output
            $files += [ordered]@{channel=$stem.channel;name=$stem.name;format=$file.format;path=$item.Name;bytes=$item.Length;sha256=(Get-FileHash -LiteralPath $item.FullName).Hash;verification=$file.verification}
        }
    }
    $report = [ordered]@{schema='rop.stems.v1';createdAt=(Get-Date).ToUniversalTime().ToString('o');source=[ordered]@{path=$module.FullName;bytes=$module.Length;sha256=(Get-FileHash -LiteralPath $module.FullName).Hash};result=$state.output;files=$files}
    $reportPath = Join-Path $folder 'stem-report.json'
    $report | ConvertTo-Json -Depth 20 | Set-Content -LiteralPath $reportPath -Encoding UTF8
    $sumLines = @(Get-ChildItem -LiteralPath $folder -File -Recurse | Where-Object Name -ne 'SHA256SUMS.txt' | ForEach-Object { $hash=(Get-FileHash -LiteralPath $_.FullName).Hash; $relative=$_.FullName.Substring($folder.Length+1); "$hash  $relative" })
    $sumLines | Set-Content -LiteralPath (Join-Path $folder 'SHA256SUMS.txt') -Encoding UTF8
    $archive = "$folder.zip"
    Compress-Archive -Path (Join-Path $folder '*') -DestinationPath $archive -CompressionLevel Optimal
    [ordered]@{delivery=$folder;report=$reportPath;checksums=(Join-Path $folder 'SHA256SUMS.txt');archive=$archive;stems=$state.output.outputs.Count;files=$files.Count;channels=$state.output.selectedChannels} | ConvertTo-Json -Depth 8
} catch {
    if (Test-Path -LiteralPath $folder) { Remove-Item -LiteralPath $folder -Recurse -Force -ErrorAction SilentlyContinue }
    throw
} finally {
    if ($process -and !$process.HasExited) { try { if ($jobId) { $null=Send-StemDeliveryRequest 'render.cancel' @{jobId=$jobId} } } catch {} ; $process.StandardInput.Close(); [void]$process.WaitForExit(10000) }
    if ($process) { $process.Dispose() }
}
