param(
    [Parameter(Mandatory=$true)][string]$ModulePath,
    [Parameter(Mandatory=$true)][string]$Destination,
    [ValidateSet('wav','flac','mp3','ogg','opus')][string[]]$Formats = @('wav','flac','mp3','ogg','opus'),
    [string]$Title, [string]$Artist, [string]$Album, [string]$Comment,
    [int]$Subsong = 0,
    [string]$Renderer
)
$ErrorActionPreference = 'Stop'
if (!$Renderer) { $Renderer = Join-Path (& "$PSScriptRoot\Resolve-Dev.ps1") 'RopRender.exe' }
$module = Get-Item -LiteralPath $ModulePath
if ($module.PSIsContainer) { throw '请提供已保存的工程文件' }
$exe = (Resolve-Path -LiteralPath $Renderer).Path
$folder = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Destination)
if (Test-Path -LiteralPath $folder) { throw '为保留已有文件，请指定新的输出目录' }
if (!$Title) { $Title = $module.BaseName }
$tags = @{title=$Title}
if ($Artist) { $tags.artist = $Artist }
if ($Album) { $tags.album = $Album }
if ($Comment) { $tags.comment = $Comment }
$targets = @(foreach ($format in $Formats) {
    $type = $format.ToLowerInvariant()
    $target = @{format=$type;output=(Join-Path $folder ($module.BaseName + '.' + $type))}
    switch ($type) {
        'flac' { $target.bitDepth = 24; $target.compressionLevel = 8 }
        'mp3'  { $target.bitrateKbps = 192 }
        'ogg'  { $target.quality = 6 }
        'opus' { $target.bitrateKbps = 128 }
    }
    $target
})
$settings = @{input=$module.FullName;samplerate=48000;channels=2;subsong=$Subsong;metadata=$tags;outputs=$targets}
[void][IO.Directory]::CreateDirectory($folder)
$start = [Diagnostics.ProcessStartInfo]::new($exe,('"' + (Join-Path $folder 'render.jsonl') + '"'))
$start.UseShellExecute = $false
$start.CreateNoWindow = $true
$start.RedirectStandardInput = $true
$start.RedirectStandardOutput = $true
$start.StandardOutputEncoding = [Text.UTF8Encoding]::new($false)
$process = [Diagnostics.Process]::Start($start)

function Invoke-RopExportRequest([string]$Method,[hashtable]$Data) {
    $request = @{jsonrpc='2.0';id=1;method=$Method;params=$Data} | ConvertTo-Json -Compress -Depth 10
    $bytes = [Text.Encoding]::UTF8.GetBytes($request + [char]10)
    $process.StandardInput.BaseStream.Write($bytes,0,$bytes.Length)
    $process.StandardInput.BaseStream.Flush()
    $line = $process.StandardOutput.ReadLine()
    if (!$line) { throw '渲染器提前退出' }
    $reply = $line | ConvertFrom-Json
    if ($reply.error) { throw $reply.error.message }
    $reply.result
}

$jobId = $null
try {
    $jobId = (Invoke-RopExportRequest 'render' $settings).jobId
    do {
        Start-Sleep -Milliseconds 200
        $state = Invoke-RopExportRequest 'render.status' @{jobId=$jobId}
    } while ($state.status -in @('queued','running'))
    if ($state.status -ne 'completed') { throw "$($state.status) $($state.error.message)" }
    $review = Invoke-RopExportRequest 'render.review' @{jobId=$jobId}
    $jobId = $null
    $report = [ordered]@{request=$settings;result=$state.output;review=$review}
    $report | ConvertTo-Json -Depth 16 | Set-Content -LiteralPath (Join-Path $folder 'report.json') -Encoding UTF8
    $state.output.outputs | Select-Object format,bytes,frames,output
} finally {
    if (!$process.HasExited) {
        try {
            if ($jobId) { $null = Invoke-RopExportRequest 'render.cancel' @{jobId=$jobId} }
        } finally {
            $process.StandardInput.Close()
            [void]$process.WaitForExit(10000)
        }
    }
    $process.Dispose()
}
