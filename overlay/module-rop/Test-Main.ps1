# 单独的便携副本连续启动两次。不会操作已有的开发版窗口。
$ErrorActionPreference = 'Stop'
$dev = (& "$PSScriptRoot\Resolve-Dev.ps1")
$folder = [IO.Directory]::CreateDirectory("$dev\History\$(Get-Date -Format yyyyMMdd-HHmmss-fff)-reconnect-$PID").FullName
$exe = "$folder\OpenMPT.exe"
$files = 'OpenMPT.exe','OpenMPT.portable','mptrack.ini','openmpt-lame.dll','openmpt-mpg123.dll',
    'Mod\rop\mod.ini','Mod\rop\RopServer.dll','Mod\ai-debug\mod.ini','Mod\ai-debug\AI-Debug.dll','Mod\ai-debug\RopWatch.exe'
foreach ($file in $files) {
    [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName("$folder\$file"))
    [IO.File]::Copy("$dev\run\$file","$folder\$file")
}
if (Select-String -LiteralPath "$folder\mptrack.ini" -Pattern '^UseSingleInstance=1') { throw '测试副本要求关闭单实例模式' }
Add-Type -TypeDefinition @"
using System;
using System.Runtime.InteropServices;
using System.Text;
public static class RopMainWindows {
    delegate bool Callback(IntPtr hwnd, IntPtr data);
    [DllImport("user32.dll")] static extern bool EnumWindows(Callback cb, IntPtr data);
    [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr hwnd, out int pid);
    [DllImport("user32.dll", CharSet=CharSet.Unicode)] static extern int GetWindowText(IntPtr hwnd, StringBuilder text, int count);
    [DllImport("user32.dll", CharSet=CharSet.Unicode)] static extern int GetClassName(IntPtr hwnd, StringBuilder text, int count);
    [DllImport("user32.dll")] static extern bool PostMessage(IntPtr hwnd, int m, IntPtr wp, IntPtr lp);
    public static void Close(int target) {
        EnumWindows(delegate(IntPtr hwnd, IntPtr data) {
            int pid;
            GetWindowThreadProcessId(hwnd, out pid);
            if(pid != target) return true;
            var name = new StringBuilder(128);
            var title = new StringBuilder(256);
            GetClassName(hwnd,name,name.Capacity);
            GetWindowText(hwnd,title,title.Capacity);
            if((name.ToString().StartsWith("Afx:") && title.ToString().StartsWith("OpenMPT 1.")) ||
               (name.ToString()=="#32770" && (title.ToString()=="OpenMPT Safe Mode" || title.ToString()=="OpenMPT 安全模式")))
                PostMessage(hwnd,0x10,IntPtr.Zero,IntPtr.Zero);
            return true;
        },IntPtr.Zero);
    }
}
"@
$mcp = [Diagnostics.Process]::new()
$mcp.StartInfo.FileName = "$dev\RopClient.exe"
$mcp.StartInfo.Arguments = 'mcp-dev "' + $exe + '"'
$mcp.StartInfo.UseShellExecute = $false
$mcp.StartInfo.CreateNoWindow = $true
$mcp.StartInfo.RedirectStandardInput = $true
$mcp.StartInfo.RedirectStandardOutput = $true
$mcp.StartInfo.StandardOutputEncoding = [Text.UTF8Encoding]::new($false)
function Invoke-RopCheck([int]$Number,[string]$Method,[hashtable]$Params) {
    $mcp.StandardInput.WriteLine((@{jsonrpc='2.0';id=$Number;method=$Method;params=$Params}|ConvertTo-Json -Depth 6 -Compress))
    $line = $mcp.StandardOutput.ReadLineAsync()
    if (!$line.Wait(5000) -or !$line.Result) { throw 'MCP 响应超时' }
    $reply = $line.Result | ConvertFrom-Json
    if ($reply.error -or $reply.id -ne $Number) { throw 'MCP 响应异常' }
    return $reply.result
}
[void]$mcp.Start()
try {
    $original = @{}
    foreach ($name in 'rop','ai-debug') {
        $ini = "$folder\Mod\$name\mod.ini"
        $original[$ini] = [IO.File]::ReadAllBytes($ini)
        [IO.File]::WriteAllText($ini,[IO.File]::ReadAllText($ini).Replace('Enabled=0','Enabled=1'))
    }
    $null = Invoke-RopCheck 1 initialize @{protocolVersion='2025-06-18';capabilities=@{};clientInfo=@{name='reconnect';version='1'}}
    $mcp.StandardInput.WriteLine('{"jsonrpc":"2.0","method":"notifications/initialized"}')
    $names = (Invoke-RopCheck 2 'tools/list' @{}).tools.name
    foreach ($tool in 'rop_hello','editor_get','debug_status','debug_crash','debug_timeline','debug_exit') {
        if ($tool -notin $names) { throw "离线工具清单缺少 $tool" }
    }
    if (!(Invoke-RopCheck 3 'tools/call' @{name='rop_hello'}).isError) { throw '误连了其他路径下的实例' }
    "通过    未启动宿主时列出 $($names.Count) 个工具，拒绝连接其他路径下的实例"
    $empty=(Invoke-RopCheck 4 'tools/call' @{name='debug_crash'}).content[0].text | ConvertFrom-Json
    if ($empty.status -ne 'no_abnormal_exit') { throw '空目录误报崩溃记录' }
    foreach ($iteration in 1,2) {
        $n = 10 * $iteration
        $p = Start-Process -FilePath $exe -WindowStyle Hidden -WorkingDirectory $folder -ArgumentList '/portable /nologo /noSysCheck /nodls /noplugs /noTests' -PassThru
        try {
            for ($attempt=0; $attempt -lt 100 -and !$p.HasExited; $attempt++) {
                Start-Sleep -Milliseconds 150
                $p.Refresh()
                if ('RopServer.dll' -in $p.Modules.ModuleName) { break }
            }
            if ($p.HasExited -or 'RopServer.dll' -notin $p.Modules.ModuleName) { throw '隔离实例未正常启动' }
            if ($iteration -eq 2 -and !(Invoke-RopCheck $n 'tools/call' @{name='editor_get'}).isError) { throw '读取请求不应自动切换实例' }
            $hello = (Invoke-RopCheck ($n+1) 'tools/call' @{name='rop_hello'}).content[0].text | ConvertFrom-Json
            $status = (Invoke-RopCheck ($n+2) 'tools/call' @{name='debug_status'}).content[0].text | ConvertFrom-Json
            if ('pattern.preview' -notin $hello.result.methods -or $hello.result.pid -ne $p.Id -or !$hello.result.readOnly -or $status.pid -ne $p.Id -or !$status.result.handles) { throw '绑定开发版失败' }
            $live = (Invoke-RopCheck ($n+4) 'tools/call' @{name='debug_timeline';arguments=@{pid=$p.Id}}).content[0].text | ConvertFrom-Json
            if ($live.status -ne 'ok' -or $live.entries[0].event -ne 'session.start' -or $live.created -ne "$($p.StartTime.ToFileTimeUtc())") { throw '在线时间线不符' }
        } finally {
            for ($i=0; $i -lt 4 -and !$p.HasExited; $i++) {
                [RopMainWindows]::Close($p.Id)
                [void]$p.WaitForExit(1500)
            }
            if (!$p.HasExited) { throw "测试副本未退出 $($p.Id)" }
        }
        $ended = (Invoke-RopCheck ($n+3) 'tools/call' @{name='debug_exit'}).content[0].text | ConvertFrom-Json
        if ($ended.pid -ne $p.Id -or $ended.running -or $ended.exitCode -ne 0) { throw '退出跟踪异常' }
        $offline = (Invoke-RopCheck ($n+5) 'tools/call' @{name='debug_timeline';arguments=@{pid=$p.Id;created=$live.created;after=$live.next}}).content[0].text | ConvertFrom-Json
        if ($offline.entries[-1].event -ne 'session.stop' -or $offline.gap) { throw '退出后续读时间线失败' }
        "通过    第 $iteration 次握手、采样、退出和离线续读    PID $($p.Id)    退出码 0"
    }
    "隔离验收目录    $folder"
} finally {
    foreach ($ini in $original.Keys) { [IO.File]::WriteAllBytes($ini,$original[$ini]) }
    $mcp.StandardInput.Close()
    [void]$mcp.WaitForExit(2000)
    $mcp.Dispose()
}
