param([string]$Renderer)
$ErrorActionPreference = 'Stop'
$dev = (& "$PSScriptRoot\Resolve-Dev.ps1")
& "$PSScriptRoot\Initialize-TestFixtures.ps1" -Directory $dev
if (!$Renderer) { $Renderer = Join-Path $dev 'RopRender.exe' }
$rendererPath = (Resolve-Path $Renderer).Path
$destination = Join-Path $dev ('stem-regression-' + [guid]::NewGuid().ToString('N'))
$log = Join-Path $dev ('stem-regression-' + [guid]::NewGuid().ToString('N') + '.jsonl')
$start = [Diagnostics.ProcessStartInfo]::new($rendererPath, ('"' + $log + '"'))
$start.UseShellExecute = $false
$start.CreateNoWindow = $true
$start.RedirectStandardInput = $true
$start.RedirectStandardOutput = $true
$start.RedirectStandardError = $true
$start.StandardOutputEncoding = [Text.UTF8Encoding]::new($false)
$process = [Diagnostics.Process]::Start($start)
function Send-StemRequest([hashtable]$Request) {
    $line = $Request | ConvertTo-Json -Compress -Depth 12
    $bytes = [Text.Encoding]::UTF8.GetBytes($line + [char]10)
    $process.StandardInput.BaseStream.Write($bytes,0,$bytes.Length)
    $process.StandardInput.BaseStream.Flush()
    $response = $process.StandardOutput.ReadLine()
    if (!$response) { throw "RopRender 提前退出 $($process.StandardError.ReadToEnd())" }
    $response | ConvertFrom-Json
}
try {
    $queued = Send-StemRequest @{jsonrpc='2.0';id=1;method='render.stems';params=@{input=(Join-Path $dev 'fixture.it');outputDirectory=$destination;samplerate=48000;subsong=0;channels='all';formats=@('wav','flac')}}
    if ($queued.result.status -ne 'queued') { throw 'render.stems 未返回 queued' }
    for ($attempt=0; $attempt -lt 600; $attempt++) {
        Start-Sleep -Milliseconds 100
        $status = Send-StemRequest @{jsonrpc='2.0';id=(100+$attempt);method='render.status';params=@{jobId=$queued.result.jobId}}
        if ($status.result.status -notin @('queued','running')) { break }
    }
    if ($status.result.status -ne 'completed') { throw "分轨状态为 $($status.result.status)，$($status.result.error.message)" }
    $output = $status.result.output
    if ($output.engine -ne 'libopenmpt' -or $output.channelCount -ne 7 -or $output.outputs.Count -ne 7 -or $output.selectedChannels.Count -ne 7) { throw '全通道分轨摘要错误' }
    $channels = @()
    foreach ($item in $output.outputs) {
        if (!(Test-Path -LiteralPath $item.output) -or $item.frames -ne 1255800 -or $item.sampleRate -ne 48000 -or $item.channels -ne 2 -or $item.files.Count -ne 2) { throw "分轨文件摘要错误 $($item.output)" }
        $channels += $item.channel
        $probe = (ffprobe -v error -show_entries stream=codec_name,sample_rate,channels,nb_frames -of json $item.output | Out-String) | ConvertFrom-Json
        if ($LASTEXITCODE -or $probe.streams[0].codec_name -ne 'pcm_f32le' -or $probe.streams[0].sample_rate -ne 48000 -or $probe.streams[0].channels -ne 2) { throw "独立读取失败 $($item.output)" }
        $flac = $item.files | Where-Object format -eq 'flac'
        if (!$flac -or !$flac.verification.passed -or !(Test-Path -LiteralPath $flac.output)) { throw "FLAC 分轨缺失 $($item.channel)" }
        $flacProbe = (ffprobe -v error -show_entries stream=codec_name,sample_rate,channels -of json $flac.output | Out-String) | ConvertFrom-Json
        if ($LASTEXITCODE -or $flacProbe.streams[0].codec_name -ne 'flac' -or $flacProbe.streams[0].sample_rate -ne 48000 -or $flacProbe.streams[0].channels -ne 2) { throw "FLAC 分轨读取失败 $($item.channel)" }
    }
    if (($channels | Sort-Object) -join ',' -ne '0,1,2,3,4,5,6') { throw '分轨通道编号不完整' }
    $existing = Send-StemRequest @{jsonrpc='2.0';id=900;method='render.stems';params=@{input=(Join-Path $dev 'fixture.it');outputDirectory=$destination;channels=@(0)}}
    for ($attempt=0; $attempt -lt 100; $attempt++) {
        Start-Sleep -Milliseconds 50
        $existingStatus = Send-StemRequest @{jsonrpc='2.0';id=(900+$attempt);method='render.status';params=@{jobId=$existing.result.jobId}}
        if ($existingStatus.result.status -notin @('queued','running')) { break }
    }
    if ($existingStatus.result.status -ne 'failed' -or $existingStatus.result.error.message -notlike '*must be new*') { throw '已有输出目录没有被拒绝' }
    $duplicate = Send-StemRequest @{jsonrpc='2.0';id=901;method='render.stems';params=@{input=(Join-Path $dev 'fixture.it');outputDirectory=(Join-Path $dev ('stem-invalid-' + [guid]::NewGuid().ToString('N')));channels=@(0,0)}}
    if ($duplicate.result.status -ne 'queued') { throw '非法通道请求没有排队' }
    for ($attempt=0; $attempt -lt 100; $attempt++) {
        Start-Sleep -Milliseconds 50
        $bad = Send-StemRequest @{jsonrpc='2.0';id=(1000+$attempt);method='render.status';params=@{jobId=$duplicate.result.jobId}}
        if ($bad.result.status -notin @('queued','running')) { break }
    }
    if ($bad.result.status -ne 'failed' -or $bad.result.error.message -notlike '*duplicate*') { throw '重复通道错误不正确' }
    "RopStem PASS libopenmpt, $($output.outputs.Count) channels, $($output.outputs[0].frames) frames each, independent WAV decode"
} finally {
    if ($process -and !$process.HasExited) { $process.Kill(); $process.WaitForExit() }
    if ($process) { $process.Dispose() }
    if (Test-Path -LiteralPath $destination) { Remove-Item -LiteralPath $destination -Recurse -Force -ErrorAction SilentlyContinue }
    if (Test-Path -LiteralPath $log) { Remove-Item -LiteralPath $log -Force -ErrorAction SilentlyContinue }
}
