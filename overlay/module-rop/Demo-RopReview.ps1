param([string]$Renderer = "$PSScriptRoot\..\..\OpenMPT-ROP-dev\RopRender.exe")
$ErrorActionPreference = 'Stop'
$dev = (Resolve-Path "$PSScriptRoot\..\..\OpenMPT-ROP-dev").Path
$rendererPath = (Resolve-Path $Renderer).Path
$input = Join-Path $dev 'fixture.it'
$output = Join-Path $dev 'rop-review-demo.wav'
$log = Join-Path $dev 'rop-review-demo.jsonl'
$report = Join-Path $dev 'rop-review-demo.json'
Remove-Item -LiteralPath $output,$log,$report -ErrorAction SilentlyContinue

$startInfo = [Diagnostics.ProcessStartInfo]::new()
$startInfo.FileName = $rendererPath
$startInfo.Arguments = '"' + $log + '"'
$startInfo.WorkingDirectory = Split-Path -Parent $rendererPath
$startInfo.UseShellExecute = $false
$startInfo.CreateNoWindow = $true
$startInfo.RedirectStandardInput = $true
$startInfo.RedirectStandardOutput = $true
$startInfo.RedirectStandardError = $true
$process = [Diagnostics.Process]::new()
$process.StartInfo = $startInfo

function Send-DemoRequest([hashtable]$Request) {
    $process.StandardInput.WriteLine(($Request | ConvertTo-Json -Compress -Depth 10))
    $process.StandardInput.Flush()
    $line = $process.StandardOutput.ReadLine()
    if ($null -eq $line) { throw "RopRender 提前退出 $($process.StandardError.ReadToEnd())" }
    return $line | ConvertFrom-Json
}

try {
    if (!$process.Start()) { throw '无法启动 RopRender' }
    $queued = Send-DemoRequest @{ jsonrpc='2.0'; id=1; method='render'; params=@{ input=$input; output=$output; samplerate=48000; channels=2; subsong=0 } }
    $jobId = $queued.result.jobId
    if (!$jobId) { throw 'render 没有返回 jobId' }
    $status = $null
    for ($attempt = 0; $attempt -lt 240; $attempt++) {
        $status = Send-DemoRequest @{ jsonrpc='2.0'; id=(100 + $attempt); method='render.status'; params=@{ jobId=$jobId } }
        if ($status.result.status -in @('completed','failed','timed_out','cancelled')) { break }
        Start-Sleep -Milliseconds 250
    }
    if ($status.result.status -ne 'completed') { throw "渲染结束状态为 $($status.result.status)" }
    $reviewResponse = Send-DemoRequest @{ jsonrpc='2.0'; id=500; method='render.review'; params=@{ jobId=$jobId } }
    if ($reviewResponse.error) { throw $reviewResponse.error.message }
    $reportObject = [ordered]@{ jobId=$jobId; render=$status.result.output; review=$reviewResponse.result; log=$log }
    $reportObject | ConvertTo-Json -Depth 12 | Set-Content -LiteralPath $report -Encoding UTF8
    $process.StandardInput.Close()
    if (!$process.WaitForExit(10000)) { throw 'RopRender 未退出' }
    [ordered]@{ jobId=$jobId; status=$status.result.status; score=$reviewResponse.result.score; passed=$reviewResponse.result.passed; warnings=$reviewResponse.result.warnings; failures=$reviewResponse.result.failures; report=$report }
} finally {
    if ($process -and !$process.HasExited) { $process.Kill(); $process.WaitForExit() }
    if ($process) { $process.Dispose() }
}
