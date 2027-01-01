param([string]$Renderer)
$ErrorActionPreference = 'Stop'
if (!$Renderer) { $Renderer = Join-Path (& "$PSScriptRoot\Resolve-Dev.ps1") 'RopRender.exe' }
$dev = (& "$PSScriptRoot\Resolve-Dev.ps1")
& "$PSScriptRoot\Initialize-TestFixtures.ps1" -Directory $dev
$output = Join-Path $dev 'rop-render-test.wav'
$log = Join-Path $dev 'rop-render-test.jsonl'
$cancelOutput = Join-Path $dev 'rop-render-cancel.wav'
Remove-Item -LiteralPath $output,$log,$cancelOutput -ErrorAction SilentlyContinue

$rendererPath = (Resolve-Path $Renderer).Path
$renderRoot = Split-Path -Parent $rendererPath
foreach ($dependency in @('openmpt123.exe','openmpt-mpg123.dll','openmpt-lame.dll')) {
    if (!(Test-Path -LiteralPath (Join-Path $renderRoot $dependency))) { throw "渲染测试目录缺少 $dependency" }
}
$startInfo = [Diagnostics.ProcessStartInfo]::new()
$startInfo.FileName = $rendererPath
$startInfo.Arguments = '"' + $log + '"'
$startInfo.WorkingDirectory = (Split-Path -Parent $rendererPath)
$startInfo.UseShellExecute = $false
$startInfo.CreateNoWindow = $true
$startInfo.RedirectStandardInput = $true
$startInfo.RedirectStandardOutput = $true
$startInfo.RedirectStandardError = $true
$startInfo.StandardOutputEncoding = [Text.UTF8Encoding]::new($false)
$process = [Diagnostics.Process]::new()
$process.StartInfo = $startInfo

function Send-RopRequest([hashtable]$Request) {
    $line = $Request | ConvertTo-Json -Compress -Depth 8
    $bytes = [Text.Encoding]::UTF8.GetBytes($line + "`n")
    $process.StandardInput.BaseStream.Write($bytes,0,$bytes.Length)
    $process.StandardInput.BaseStream.Flush()
    $responseLine = $process.StandardOutput.ReadLine()
    if ($null -eq $responseLine) {
        $errorText = $process.StandardError.ReadToEnd()
        throw "RopRender 提前退出 $errorText"
    }
    return $responseLine | ConvertFrom-Json
}

function Wait-RopJob([string]$JobId,[string]$ExpectedStatus) {
    for ($attempt = 0; $attempt -lt 240; $attempt++) {
        $response = Send-RopRequest @{ jsonrpc='2.0'; id=(1000 + $attempt); method='render.status'; params=@{ jobId=$JobId } }
        if ($response.error) { throw "status 查询失败 $($response.error.message)" }
        if ($response.result.status -in @('completed','failed','timed_out','cancelled')) {
            if ($response.result.status -ne $ExpectedStatus) { throw "任务 $JobId 状态为 $($response.result.status)，预期 $ExpectedStatus。$($response.result.error.message)" }
            return $response.result
        }
        Start-Sleep -Milliseconds 250
    }
    throw "任务 $JobId 状态轮询超时"
}

try {
    if (!$process.Start()) { throw '无法启动 RopRender' }

    $request = @{ jsonrpc='2.0'; id=1; method='render'; params=@{ input=(Join-Path $dev 'fixture.it'); output=$output; samplerate=48000; channels=2; subsong=0 } }
    $queued = Send-RopRequest $request
    if ($queued.result.status -ne 'queued' -or $queued.result.jobId -ne 'render-1') { throw 'render 未返回 queued 基线' }
    $completed = Wait-RopJob $queued.result.jobId 'completed'
    $analysis = $completed.output.analysis
    if ($completed.progress -ne 1 -or $completed.output.sampleRate -ne 48000 -or $completed.output.channels -ne 2 -or $completed.output.bits -ne 32 -or $completed.output.frames -le 0 -or !(Test-Path -LiteralPath $output)) { throw 'WAV 或 completed 状态无效' }
    if ($null -eq $analysis -or $analysis.peak.linear -le 0 -or $analysis.rms.linear -le 0 -or $analysis.peak.perChannel.Count -ne 2 -or $analysis.rms.perChannel.Count -ne 2 -or $analysis.clipping.samples -lt 0 -or $analysis.silence.frames -lt 0 -or $null -eq $analysis.channelBalance.differenceDb -or $analysis.spectrum.bands.Count -le 0 -or $analysis.spectrum.dominantFrequencyHz -le 0 -or $analysis.spectrum.centroidHz -le 0 -or $analysis.loudness.method -ne 'rms_dbfs' -or $analysis.loudness.integratedDbfs -ge 0 -or $analysis.loudness.momentary.windows -le 0 -or $analysis.loudness.shortTerm.windows -le 0) { throw 'WAV 音频分析摘要无效' }
    $successLogs = Send-RopRequest @{ jsonrpc='2.0'; id=2; method='render.logs'; params=@{ jobId='render-1'; limit=10 } }
    if ($successLogs.result.events.Count -ne 2 -or $successLogs.result.events[0].event -ne 'start' -or $successLogs.result.events[1].event -ne 'complete' -or $successLogs.result.hasMore) { throw 'render.logs 成功任务筛选无效' }
    $startPage = Send-RopRequest @{ jsonrpc='2.0'; id=3; method='render.logs'; params=@{ jobId='render-1'; event='start'; limit=1 } }
    if ($startPage.result.events.Count -ne 1 -or $startPage.result.events[0].event -ne 'start') { throw 'render.logs 事件筛选无效' }
    $review = Send-RopRequest @{ jsonrpc='2.0'; id=4; method='render.review'; params=@{ jobId='render-1' } }
    if ($review.result.status -ne 'reviewed' -or $review.result.checks.Count -lt 6 -or $review.result.score -lt 0 -or $review.result.score -gt 100 -or $null -eq $review.result.passed) { throw 'render.review 成功结果无效' }

    $bad = Send-RopRequest @{ jsonrpc='2.0'; id=5; method='render'; params=@{ input=(Join-Path $dev 'missing.it'); output=$output } }
    if ($bad.result.status -ne 'queued' -or $bad.result.jobId -ne 'render-2') { throw '失败任务未返回 queued' }
    $failed = Wait-RopJob $bad.result.jobId 'failed'
    if ($failed.error.code -ne -32001) { throw 'failed 状态错误信息无效' }
    $failedLogs = Send-RopRequest @{ jsonrpc='2.0'; id=6; method='render.logs'; params=@{ jobId='render-2'; event='failed'; limit=10 } }
    if ($failedLogs.result.events.Count -ne 1 -or $failedLogs.result.events[0].event -ne 'failed') { throw 'render.logs 失败任务筛选无效' }
    $failedReview = Send-RopRequest @{ jsonrpc='2.0'; id=7; method='render.review'; params=@{ jobId='render-2' } }
    if ($failedReview.error.code -ne -32001) { throw 'render.review 未拒绝失败任务' }

    $timeout = Send-RopRequest @{ jsonrpc='2.0'; id=8; method='render'; params=@{ input=(Join-Path $dev 'fixture.it'); output=$cancelOutput; samplerate=48000; channels=2; subsong=0; timeoutMs=1 } }
    if ($timeout.result.status -ne 'queued' -or $timeout.result.jobId -ne 'render-3') { throw '超时任务未返回 queued' }
    $timedOut = Wait-RopJob $timeout.result.jobId 'timed_out'
    if ($timedOut.error.code -ne -32001) { throw 'timed_out 状态错误信息无效' }

    $cancel = Send-RopRequest @{ jsonrpc='2.0'; id=9; method='render'; params=@{ input=(Join-Path $dev 'fixture.it'); output=$cancelOutput; samplerate=48000; channels=2; subsong=0 } }
    if ($cancel.result.status -ne 'queued' -or $cancel.result.jobId -ne 'render-4') { throw '取消任务未返回 queued' }
    $cancelResponse = Send-RopRequest @{ jsonrpc='2.0'; id=10; method='render.cancel'; params=@{ jobId=$cancel.result.jobId } }
    if (!$cancelResponse.result.cancelled) { throw 'render.cancel 未接受活动任务' }
    $cancelled = Wait-RopJob $cancel.result.jobId 'cancelled'
    if ($cancelled.error.code -ne -32002) { throw 'cancelled 状态错误信息无效' }

    $unknownStatus = Send-RopRequest @{ jsonrpc='2.0'; id=11; method='render.status'; params=@{ jobId='render-999' } }
    if ($unknownStatus.error.code -ne -32004) { throw '未知 jobId 错误无效' }
    $invalid = Send-RopRequest @{ jsonrpc='2.0'; id=12; method='unknown'; params=@{} }
    if ($invalid.error.code -ne -32001) { throw '未知方法错误无效' }

    $events = @(Get-Content -LiteralPath $log -Encoding UTF8 | ForEach-Object { $_ | ConvertFrom-Json })
    $eventNames = $events.event -join ','
    # 取消可发生在工作线程开始渲染之前。
    if ($eventNames -notin @('start,complete,failed,start,timeout,start,cancelled','start,complete,failed,start,timeout,cancelled')) { throw "异步日志无效 $eventNames" }
    "RopRender PASS $($completed.output.frames) frames, review/queued/status/cancelled, $($events.Count) log events, error paths"

    $flacDir = [IO.Directory]::CreateDirectory((Join-Path $dev ('rop-flac-' + [guid]::NewGuid().ToString('N')))).FullName
    $target = Join-Path $flacDir '出口 加工.FLAC'
    $base = @{ input=(Join-Path $dev 'fixture.it'); output=$target; subsong=0 }
    foreach ($case in @(
        @{ options=@{}; bits=24; level=5; channels=2 },
        @{ options=@{format='flac';bitDepth=16;compressionLevel=0;channels=1}; bits=16; level=0; channels=1 },
        @{ options=@{format='flac';bitDepth=24;compressionLevel=8;channels=4}; bits=24; level=8; channels=4 }
    )) {
        $queued = Send-RopRequest @{ jsonrpc='2.0'; id=13; method='render'; params=($base + $case.options) }
        $jobId = $queued.result.jobId
        $export = (Wait-RopJob $jobId 'completed').output
        if ($export.format -ne 'flac' -or $export.bits -ne $case.bits -or $export.compressionLevel -ne $case.level -or $export.channels -ne $case.channels -or $export.frames -ne $completed.output.frames -or $export.output -cne $target) { throw 'FLAC 参数或帧数不符' }
        if ($export.verification.passed -ne $true -or $export.verification.method -ne 'decoded_pcm' -or $export.verification.samplesCompared -ne $export.frames * $case.channels -or $export.analysis.peak.linear -le 0) { throw '逐样本比对或音频分析缺失' }
        $stream = [IO.File]::OpenRead($target)
        try {
            $header = [byte[]]::new(26)
            if ($stream.Read($header,0,26) -ne 26 -or $stream.Length -ne $export.bytes -or [Text.Encoding]::ASCII.GetString($header,0,4) -cne 'fLaC') { throw 'FLAC 文件标识或长度不符' }
            $bits = 1 + (($header[20] -band 1) * 16) + ($header[21] -shr 4)
            $channels = 1 + (($header[20] -shr 1) -band 7)
            $rate = $header[18] * 4096 + $header[19] * 16 + ($header[20] -shr 4)
            if ($bits -ne $case.bits -or $channels -ne $case.channels -or $rate -ne 48000) { throw 'FLAC STREAMINFO 与请求不符' }
        } finally { $stream.Dispose() }
        $review = Send-RopRequest @{ jsonrpc='2.0'; id=14; method='render.review'; params=@{jobId=$jobId} }
        $records = Send-RopRequest @{ jsonrpc='2.0'; id=15; method='render.logs'; params=@{jobId=$jobId;event='complete'} }
        if ($review.result.status -ne 'reviewed' -or $records.result.events[0].verification.samplesCompared -ne $export.verification.samplesCompared) { throw 'FLAC 复核或日志缺失' }
        "FLAC PASS $bits bit, level $($case.level), $channels channels, $($export.verification.samplesCompared) samples"
    }

    $before = (Get-FileHash -LiteralPath $target).Hash
    foreach ($options in @(@{bitDepth=32},@{bitDepth='16'},@{compressionLevel=-1},@{compressionLevel=9},@{compressionLevel=2.5},@{format='wav'})) {
        $queued = Send-RopRequest @{ jsonrpc='2.0'; id=16; method='render'; params=($base + $options) }
        $failed = Wait-RopJob $queued.result.jobId 'failed'
        if (!$failed.error.message -or $failed.output) { throw '非法 FLAC 参数没有正确报错' }
    }
    $queued = Send-RopRequest @{ jsonrpc='2.0'; id=17; method='render'; params=($base + @{timeoutMs=1}) }
    $null = Wait-RopJob $queued.result.jobId 'timed_out'
    $queued = Send-RopRequest @{ jsonrpc='2.0'; id=18; method='render'; params=$base }
    $null = Send-RopRequest @{ jsonrpc='2.0'; id=19; method='render.cancel'; params=@{jobId=$queued.result.jobId} }
    $null = Wait-RopJob $queued.result.jobId 'cancelled'
    $batchDir = [IO.Directory]::CreateDirectory((Join-Path $flacDir '批量 交付')).FullName
    $tags = @{title='测试曲目';artist='测试作者';album='测试专辑';comment='这是中文备注 🎹'}
    $targets = @(
        @{output="$batchDir\音频.wav"},
        @{output="$batchDir\音频.flac";bitDepth=24;compressionLevel=7},
        @{output="$batchDir\音频.mp3";bitrateKbps=256;metadata=@{title='试听版'}},
        @{output="$batchDir\音频.ogg";quality=5},
        @{output="$batchDir\音频.opus";bitrateKbps=96}
    )
    $common = @{input=$base.input;subsong=0}
    $queued = Send-RopRequest @{jsonrpc='2.0';id=20;method='render';params=($common + @{outputs=$targets;metadata=$tags})}
    $batch = (Wait-RopJob $queued.result.jobId 'completed').output
    if ($batch.format -ne 'batch' -or $batch.outputs.Count -ne 5 -or $batch.analysisSource -ne 'float_mix' -or $batch.analysis.peak.linear -le 0) { throw '批量渲染结果不完整' }
    if ($batch.outputs[1].verification.passed -ne $true -or $batch.outputs[2].bitrateKbps -ne 256 -or $batch.outputs[3].quality -ne 5 -or $batch.outputs[4].bitrateKbps -ne 96) { throw '编码配置错误' }
    $batchReview = Send-RopRequest @{jsonrpc='2.0';id=21;method='render.review';params=@{jobId=$batch.jobId}}
    $batchLog = Send-RopRequest @{jsonrpc='2.0';id=22;method='render.logs';params=@{jobId=$batch.jobId}}
    if ($batchReview.result.status -ne 'reviewed' -or $batchLog.result.events.Count -ne 2 -or $batchLog.result.events[1].outputs.Count -ne 5) { throw '批量复核或日志不完整' }
    $expectedCodecs = @('pcm_f32le','flac','mp3','vorbis','opus')
    $canDecode = (Get-Command ffprobe.exe -ErrorAction SilentlyContinue) -and (Get-Command ffmpeg.exe -ErrorAction SilentlyContinue)
    $savedEncoding = [Console]::OutputEncoding
    try {
        [Console]::OutputEncoding = [Text.UTF8Encoding]::new($false)
        for ($i=0; $i -lt $targets.Count; $i++) {
            $item = $batch.outputs[$i]
            $file = $targets[$i].output
            if ($item.output -ne $file -or (Get-Item -LiteralPath $file).Length -ne $item.bytes -or $item.bytes -le 0 -or $item.frames -ne $completed.output.frames) { throw "输出元信息错误 $file" }
            $title = if ($i -eq 2) { '试听版' } else { $tags.title }
            if ($item.metadata.title -cne $title -or $item.metadata.comment -cne $tags.comment) { throw '元数据继承失败' }
            if ($canDecode) {
                $probe = (& ffprobe.exe -v error -show_entries 'stream=codec_name,sample_rate,channels:format_tags:stream_tags' -of json $file | Out-String) | ConvertFrom-Json
                $stream = $probe.streams[0]
                if ($LASTEXITCODE -or $stream.codec_name -ne $expectedCodecs[$i] -or $stream.channels -ne 2 -or $stream.sample_rate -ne 48000) { throw "文件编码错误 $file" }
                $readTags = if ($stream.tags.title) { $stream.tags } else { $probe.format.tags }
                if ($readTags.title -cne $title -or $readTags.artist -cne $tags.artist -or $readTags.album -cne $tags.album -or $readTags.comment -cne $tags.comment) { throw "无法回读中文标签 $file" }
                $decoded = Join-Path $batchDir 'decoded.pcm'
                & ffmpeg.exe -v error -xerror -i $file -f s16le $decoded
                if ($LASTEXITCODE -or (Get-Item -LiteralPath $decoded).Length -ne $item.frames * 4) { throw "解码帧数错误 $file" }
                Remove-Item -LiteralPath $decoded
            }
        }
    } finally { [Console]::OutputEncoding = $savedEncoding }
    "Batch PASS WAV/FLAC/MP3/Vorbis/Opus, metadata, review, logs. Independent decode and tag readback = $canDecode"

    foreach ($extension in @('mp3','ogg','opus')) {
        $file = "$batchDir\单声道.$extension"
        $queued = Send-RopRequest @{jsonrpc='2.0';id=23;method='render';params=($common + @{output=$file;format=$extension;samplerate=44100;channels=1})}
        $one = (Wait-RopJob $queued.result.jobId 'completed').output
        $expectedRate = if ($extension -eq 'opus') {48000} else {44100}
        if ($one.format -ne $extension -or $one.channels -ne 1 -or $one.sampleRate -ne $expectedRate -or $one.mixSampleRate -ne 44100 -or $one.verification -or $one.bits -or $one.analysisSource -ne 'float_mix') { throw "单文件渲染错误 $extension" }
        Remove-Item -LiteralPath $file
    }
    $first = $targets[0].output
    $second = $targets[1].output
    $hash1 = (Get-FileHash -LiteralPath $first).Hash
    $hash2 = (Get-FileHash -LiteralPath $second).Hash
    $newFile = "$batchDir\不应发布.wav"
    foreach ($badOptions in @(
        @{outputs=@()}, @{output=$first;outputs=$targets}, @{outputs=@($targets[0],@{output=$first.ToUpperInvariant()})},
        @{outputs=@($targets[0],@{output=$second;quality=2})}, @{outputs=@(@{output=$first;samplerate=96000})},
        @{output=$first;metadata=@{title=123}}, @{output=$first;metadata=@{typo='错误'}},
        @{output=$targets[2].output;bitrateKbps=123}, @{output=$targets[2].output;channels=4},
        @{output=$targets[3].output;quality=11}, @{output=$targets[4].output;bitrateKbps=0}
    )) {
        $queued = Send-RopRequest @{jsonrpc='2.0';id=24;method='render';params=($common + $badOptions)}
        $failed = Wait-RopJob $queued.result.jobId 'failed'
        if (!$failed.error.message) { throw '未报告批量或编码参数错误' }
    }
    # 让最后一个目标拒绝替换，测试已发布文件回滚和新文件清理。
    $lock = [IO.File]::Open($second,'Open','Read','Read')
    try {
        $rollback = @(@{output=$first;metadata=@{title='应被回滚'}},@{output=$newFile},@{output=$second})
        $queued = Send-RopRequest @{jsonrpc='2.0';id=25;method='render';params=($common + @{outputs=$rollback})}
        $failed = Wait-RopJob $queued.result.jobId 'failed'
        if ($failed.error.message -notlike 'cannot back up*') { throw "未触发预期回滚 $($failed.error.message)" }
    } finally { $lock.Dispose() }
    if ((Test-Path -LiteralPath $newFile) -or (Get-FileHash -LiteralPath $first).Hash -ne $hash1 -or (Get-FileHash -LiteralPath $second).Hash -ne $hash2) { throw '批量回滚后文件状态不一致' }
    foreach ($item in $targets) { Remove-Item -LiteralPath $item.output }
    [IO.Directory]::Delete($batchDir)
    'Batch PASS mono, invalid options, duplicate paths and rollback on locked target'
    $process.StandardInput.Close()
    if (!$process.WaitForExit(10000)) { throw 'RopRender 未在任务结束后退出' }
    if ($process.ExitCode -ne 0) { throw "RopRender 退出码 $($process.ExitCode)" }
    if ((Get-FileHash -LiteralPath $target).Hash -ne $before -or @(Get-ChildItem -LiteralPath $flacDir -Force).Count -ne 1) { throw '失败后成品改变或残留暂存文件' }
    Remove-Item -LiteralPath $target
    [IO.Directory]::Delete($flacDir)
    'FLAC PASS invalid parameters, timeout, cancellation, previous output preserved'
} finally {
    if ($process -and !$process.HasExited) { $process.Kill(); $process.WaitForExit() }
    if ($process) { $process.Dispose() }
}
