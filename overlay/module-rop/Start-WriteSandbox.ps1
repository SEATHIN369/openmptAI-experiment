# 仅为开发版的全新测试副本发放进程内权限。原件和其他工程保持只读。
param([switch]$Hidden)
$ErrorActionPreference = 'Stop'
$dev = (& "$PSScriptRoot\Resolve-Dev.ps1")
& "$PSScriptRoot\Initialize-TestFixtures.ps1" -Directory $dev
$run = "$dev\run"
$exe = "$run\OpenMPT.exe"
# 只切换本次进程中已载入指定副本的主窗口。超时或有模态窗口时保留现场。
if (!('RopSandboxWindow' -as [type])) {
    Add-Type -TypeDefinition @"
using System;
using System.Runtime.InteropServices;
using System.Text;
public static class RopSandboxWindow {
    delegate bool Callback(IntPtr hwnd, IntPtr data);
    [DllImport("user32.dll")] static extern bool EnumWindows(Callback cb, IntPtr data);
    [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr hwnd, out int pid);
    [DllImport("user32.dll")] static extern bool IsWindowEnabled(IntPtr hwnd);
    [DllImport("user32.dll", CharSet=CharSet.Unicode)] static extern int GetWindowText(IntPtr hwnd, StringBuilder title, int size);
    [DllImport("user32.dll", CharSet=CharSet.Unicode)] static extern IntPtr FindWindowEx(IntPtr parent, IntPtr after, string name, string title);
    [DllImport("user32.dll")] static extern bool PostMessage(IntPtr hwnd, int msg, IntPtr wp, IntPtr lp);
    public static bool ShowPatterns(int target, string filename) {
        bool sent = false;
        EnumWindows(delegate(IntPtr hwnd, IntPtr data) {
            int pid;
            GetWindowThreadProcessId(hwnd, out pid);
            if(pid != target || !IsWindowEnabled(hwnd) ||
                FindWindowEx(hwnd, IntPtr.Zero, "MDIClient", null) == IntPtr.Zero) return true;
            var title = new StringBuilder(512);
            GetWindowText(hwnd, title, title.Capacity);
            if(title.ToString().Contains(filename))
                sent = PostMessage(hwnd, 0x111, (IntPtr)32782, IntPtr.Zero);
            return !sent;
        }, IntPtr.Zero);
        return sent;
    }
}
"@
}
$gate = [Threading.Mutex]::new($false,'Local\OpenMPT-ROP-dev-test')
$locked = $false
try {
    try { $locked = $gate.WaitOne(0) } catch [Threading.AbandonedMutexException] { $locked = $true }
    if (!$locked) { throw '已有开发版构建或回归正在运行' }
    if (Get-Process -Name OpenMPT -ErrorAction SilentlyContinue | Where-Object Path -eq $exe) { throw '请先关闭已有的开发版窗口。' }
    if (!(Test-Path -LiteralPath "$run\OpenMPT.portable") -or
        !(Select-String -LiteralPath "$run\mptrack.ini" -Pattern '^UseSingleInstance=0$') -or
        !(Select-String -LiteralPath "$run\Mod\rop\mod.ini" -Pattern '^Enabled=1$')) { throw '请检查便携开发版、独立实例和 ROP 开关。' }
    $folder = [IO.Directory]::CreateDirectory("$dev\History\$(Get-Date -Format yyyyMMdd-HHmmss-fff)-Sandbox-$PID").FullName
    $copy = "$folder\test-grid-$PID.it"
    [IO.File]::Copy("$dev\test-grid.it",$copy)
    $start = [Diagnostics.ProcessStartInfo]::new($exe,('/portable /nologo /noSysCheck /nodls /noplugs /noTests "' + $copy + '"'))
    $start.WorkingDirectory = $run
    $start.UseShellExecute = $false
    $start.EnvironmentVariables['OPENMPT_ROP_WRITE_FILE'] = $copy
    if ($Hidden) { $start.WindowStyle = 'Hidden' }
    $instance = [Diagnostics.Process]::Start($start)
    $deadline = [Diagnostics.Stopwatch]::StartNew()
    while ($true) {
        if ($instance.HasExited) { throw '开发版启动后已退出，请查看 AI-Debug 时间线。' }
        if ([RopSandboxWindow]::ShowPatterns($instance.Id,[IO.Path]::GetFileName($copy))) { break }
        if ($deadline.ElapsedMilliseconds -ge 8000) {
            Write-Warning '未能自动切到主题页，请在开发版窗口手动选择「主题」。'
            break
        }
        Start-Sleep -Milliseconds 100
    }
    [pscustomobject]@{ ProcessId=$instance.Id; Copy=$copy; Created=$instance.StartTime.ToFileTimeUtc().ToString() }
} finally {
    if ($locked) { $gate.ReleaseMutex() }
    $gate.Dispose()
}
