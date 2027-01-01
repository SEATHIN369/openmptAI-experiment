param([ValidateSet('Fixture','Grid','Empty','Disabled','Safe','NoDebug','Multi','Edit','Preview','Shared','Write')][string]$Mode = 'Fixture',[switch]$CheckClients)
$ErrorActionPreference = 'Stop'
$dev = (& "$PSScriptRoot\Resolve-Dev.ps1")
if ($Mode -in 'Fixture','Grid','Edit','Write','Multi','Shared') { & "$PSScriptRoot\Initialize-TestFixtures.ps1" -Directory $dev }
$run = "$dev\run"
$src = "$dev\..\OpenMPT-src"
$ini = "$run\Mod\rop\mod.ini"
$log = "$run\Mod\rop\rop.log"
$exe = "$run\OpenMPT.exe"
$prior = if (Test-Path -LiteralPath $log) { @(Get-Content -LiteralPath $log).Count } else { 0 }
$originalIni = [IO.File]::ReadAllBytes($ini)
$debugIni = "$run\Mod\ai-debug\mod.ini"
$originalDebug = [IO.File]::ReadAllBytes($debugIni)
if (Get-Process -Name OpenMPT -ErrorAction SilentlyContinue | Where-Object Path -eq $exe) { throw '开发副本已在运行' }
Add-Type -TypeDefinition @"
using System;
using System.Runtime.InteropServices;
using System.Text;
public static class RopTestWindows {
    [DllImport("user32.dll")] static extern short GetAsyncKeyState(int key);
    public static bool ShiftDown() { return GetAsyncKeyState(0x10) < 0; }
    public delegate bool Callback(IntPtr hwnd, IntPtr data);
    [DllImport("user32.dll")] static extern bool EnumWindows(Callback cb, IntPtr data);
    [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr hwnd, out int pid);
    [DllImport("user32.dll", CharSet=CharSet.Unicode)] static extern int GetWindowText(IntPtr hwnd, StringBuilder text, int count);
    [DllImport("user32.dll", CharSet=CharSet.Unicode)] static extern int GetClassName(IntPtr hwnd, StringBuilder text, int count);
    [DllImport("user32.dll")] static extern bool PostMessage(IntPtr hwnd, int m, IntPtr wp, IntPtr lp);
    [DllImport("user32.dll", CharSet=CharSet.Unicode)] static extern IntPtr FindWindowEx(IntPtr root, IntPtr after, string name, string text);
    public static void NextDocument(int target) {
        bool sent = false;
        EnumWindows(delegate(IntPtr hwnd, IntPtr data) {
            int pid;
            GetWindowThreadProcessId(hwnd, out pid);
            if(pid != target) return true;
            IntPtr mdi = FindWindowEx(hwnd,IntPtr.Zero,"MDIClient",null);
            if(mdi != IntPtr.Zero) sent = PostMessage(mdi,0x0224,IntPtr.Zero,IntPtr.Zero);
            return !sent;
        },IntPtr.Zero);
        if(!sent) throw new InvalidOperationException("未找到开发实例的多文档窗口");
    }
    [DllImport("user32.dll")] static extern IntPtr GetDlgItem(IntPtr hwnd, int id);
    [DllImport("user32.dll", CharSet=CharSet.Unicode)] static extern IntPtr SendMessage(IntPtr hwnd,int msg,IntPtr wp,StringBuilder text);
    // 仅处理由本次测试创建、只列出一份临时副本的关闭对话框。
    public static void DiscardCopy(int target, string path) {
        EnumWindows(delegate(IntPtr hwnd, IntPtr data) {
            int pid;
            GetWindowThreadProcessId(hwnd, out pid);
            if(pid != target) return true;
            IntPtr list = GetDlgItem(hwnd,2072);
            if(list == IntPtr.Zero || GetDlgItem(hwnd,1002) == IntPtr.Zero || GetDlgItem(hwnd,1701) == IntPtr.Zero) return true;
            if(SendMessage(list,0x18B,IntPtr.Zero,null).ToInt64()!=1) return true;
            long size = SendMessage(list,0x18A,IntPtr.Zero,null).ToInt64();
            if(size <= 0 || size > 32768) return true;
            var line = new StringBuilder((int)size+1);
            SendMessage(list,0x189,IntPtr.Zero,line);
            if(line.ToString().EndsWith("("+path+")",StringComparison.OrdinalIgnoreCase))
                PostMessage(hwnd,0x111,(IntPtr)1002,IntPtr.Zero);
            return true;
        },IntPtr.Zero);
    }
    public static void Patterns(int target) { Command(target,32782); }
    public static void Command(int target, int command) {
        EnumWindows(delegate(IntPtr hwnd, IntPtr data) {
            int pid;
            GetWindowThreadProcessId(hwnd, out pid);
            if(pid != target) return true;
            var name = new StringBuilder(128);
            GetClassName(hwnd,name,name.Capacity);
            if(name.ToString().StartsWith("Afx:") && FindWindowEx(hwnd,IntPtr.Zero,"MDIClient",null)!=IntPtr.Zero)
                PostMessage(hwnd,0x111,(IntPtr)command,IntPtr.Zero);
            return true;
        }, IntPtr.Zero);
    }
    public static string Inspect(int target, bool safe, bool close, bool preview = false) {
        string result = "";
        EnumWindows(delegate(IntPtr hwnd, IntPtr data) {
            int pid;
            GetWindowThreadProcessId(hwnd, out pid);
            if(pid != target) return true;
            var title = new StringBuilder(256);
            var name = new StringBuilder(128);
            GetWindowText(hwnd,title,title.Capacity);
            GetClassName(hwnd,name,name.Capacity);
            if(title.Length > 0) result += name + " " + title + "\n";
            if(safe && name.ToString() == "#32770" && (title.ToString() == "OpenMPT Safe Mode" || title.ToString() == "OpenMPT 安全模式"))
                PostMessage(hwnd,0x10,IntPtr.Zero,IntPtr.Zero);
            // 双序列样例引用未安装的插件，只关闭该测试进程的缺失提示。
            if(preview && name.ToString() == "#32770" && title.ToString() == "OpenMPT - Plugins missing" && GetDlgItem(hwnd,7) != IntPtr.Zero)
                PostMessage(hwnd,0x111,(IntPtr)7,IntPtr.Zero);
            if(preview && name.ToString() == "#32770" && title.ToString().StartsWith("缺失的外部采样 - preview-"))
                PostMessage(hwnd,0x111,(IntPtr)2,IntPtr.Zero);
            if(close && name.ToString().StartsWith("Afx:") && title.ToString().StartsWith("OpenMPT "))
                PostMessage(hwnd,0x10,IntPtr.Zero,IntPtr.Zero);
            return true;
        },IntPtr.Zero);
        return result;
    }
}
"@
$manifest = Get-Content -LiteralPath "$PSScriptRoot\mod.ini" -Raw -Encoding UTF8
if ($Mode -ne 'Disabled') { $manifest = $manifest.Replace('Enabled=0','Enabled=1') }
try {
$manifest | Set-Content -LiteralPath $ini -Encoding UTF8
$debugManifest = Get-Content -LiteralPath "$PSScriptRoot\debug\mod.ini" -Raw -Encoding UTF8
if ($Mode -notin 'Disabled','NoDebug') { $debugManifest = $debugManifest.Replace('Enabled=0','Enabled=1') }
$debugManifest | Set-Content -LiteralPath $debugIni -Encoding UTF8
$flags = '/portable /nologo /noSysCheck /nodls /noplugs /noTests'
if ($Mode -eq 'Grid') { $flags += ' "' + $dev + '\test-grid.it"' }
if ($Mode -eq 'Fixture') { $flags += ' "' + $dev + '\fixture.it"' }
if ($Mode -eq 'Multi') {
    $copy = Join-Path $dev ("test-" + [guid]::NewGuid().ToString('N') + '.it')
    [IO.File]::Copy("$dev\fixture.it",$copy)
    $flags += ' "' + $dev + '\fixture.it" "' + $copy + '"'
}
if ($Mode -in 'Edit','Write') {
    if ($Mode -eq 'Write') { $flags += ' "' + $dev + '\fixture.it"' }
    $copy = Join-Path $dev ("edit-" + [guid]::NewGuid().ToString('N') + '.it')
    $data = [IO.File]::ReadAllBytes("$dev\fixture.it")
    if ([Text.Encoding]::ASCII.GetString($data,0,4) -ne 'IMPM' -or [BitConverter]::ToUInt16($data,32) -ne 5 -or
        ($data[192..196] -join ',') -ne '0,1,2,3,255') { throw '测试工程顺序表与基线不符' }
    # IT 文件头后是顺序表，仅修改新副本，制造同一主题被跨页引用的案例。
    $data[193]=254
    $data[194]=255
    $data[195]=0
    [IO.File]::WriteAllBytes($copy,$data)
    $copyHash = (Get-FileHash -LiteralPath $copy).Hash
    $flags += ' "' + $copy + '"'
}
if ($Mode -in 'Preview','Shared') {
    # 源码自带的 MPTM 有两个序列，第二个序列引用主题 1，其中包含插件控制格。
    $copy = Join-Path $dev ("preview-" + [guid]::NewGuid().ToString('N') + '.mptm')
    $source = if ($Mode -eq 'Shared') { "$dev\shared.mptm" } else { "$src\test\test.mptm" }
    [IO.File]::Copy($source,$copy)
    $copyHash = (Get-FileHash -LiteralPath $copy).Hash
    $flags += ' "' + $copy + '"'
}
if ($Mode -eq 'Safe') { $flags += ' --safe-mode' }
# 宿主会在启动时检查 Shift。避免测试受恰好按住的修饰键影响。
if ($Mode -ne 'Safe') {
    for ($retry=0; $retry -lt 50 -and [RopTestWindows]::ShiftDown(); $retry++) { Start-Sleep -Milliseconds 100 }
    if ([RopTestWindows]::ShiftDown()) { throw 'Shift 正被按住，普通启动会进入安全模式' }
}
$oldWrite = $env:OPENMPT_ROP_WRITE_FILE
try {
    $env:OPENMPT_ROP_WRITE_FILE = if ($Mode -eq 'Write') { $copy } else { $null }
    $p = Start-Process -FilePath $exe -WindowStyle Hidden -WorkingDirectory $run -ArgumentList $flags -PassThru
} finally { $env:OPENMPT_ROP_WRITE_FILE = $oldWrite }
$serial = $p.StartTime.ToFileTimeUtc()
"Testing $Mode PID $($p.Id)"
try {
    # 冷启动时主窗口先显示 OpenMPT，标题附加版本号后才可检查模组或关闭窗口。
    $titleFile = if ($Mode -eq 'Grid') { 'test-grid.it' } elseif ($Mode -eq 'Fixture') { 'fixture.it' } elseif ($Mode -in 'Edit','Multi','Preview','Shared','Write') { [IO.Path]::GetFileName($copy) } else { '' }
    if ($titleFile) { $titleFile="[$titleFile]" }
    $titleName = $titleFile.Trim('[',']')
    $deadline=[DateTime]::UtcNow.AddSeconds(20)
    do {
        Start-Sleep -Milliseconds 150
        $dialog=[RopTestWindows]::Inspect($p.Id,$true,$false,($Mode -eq 'Preview'))
        if ($p.HasExited -or $dialog -match 'OpenMPT (Safe Mode|安全模式)') { break }
        if ($Mode -ne 'Safe' -and $dialog -match '(?m)^Afx:\S+ OpenMPT \d' -and ($dialog.Contains($titleFile) -or $dialog.Contains($titleName))) { break }
    } while ([DateTime]::UtcNow -lt $deadline)
    if ($titleFile -and !$dialog.Contains($titleFile) -and !$dialog.Contains($titleName) -and $dialog -notmatch 'OpenMPT (Safe Mode|安全模式)') { throw "测试工程未就绪 $dialog" }
    if ($dialog -match 'OpenMPT (Safe Mode|安全模式)') {
        for($i=0; $i -lt 15; $i++) {
            Start-Sleep -Milliseconds 400
            if ([RopTestWindows]::Inspect($p.Id,$true,$false) -notmatch 'OpenMPT (Safe Mode|安全模式)') { break }
        }
        Start-Sleep -Milliseconds 1000
        if ($Mode -ne 'Safe') { throw '普通启动意外进入安全模式，请核对启动时的 Shift 状态及上次启动标记' }
    } elseif ($Mode -eq 'Safe') { throw "安全模式未显示 $dialog" }
    if ($p.HasExited) { throw "测试进程提前退出 $($p.ExitCode)" }
    # 等待窗口线程处理完启动消息，再核实模组清单。
    [void]$p.WaitForInputIdle(5000)
    [RopTestWindows]::Inspect($p.Id,$false,$false)
    $mods = @()
    $moduleDeadline = [DateTime]::UtcNow.AddSeconds(5)
    do {
        $p.Refresh()
        $mods = @($p.Modules | Where-Object FileName -Like "$run\Mod\*" | Select-Object -ExpandProperty ModuleName)
        if ($Mode -in 'Safe','Disabled' -or 'RopServer.dll' -in $mods) { break }
        Start-Sleep -Milliseconds 100
    } while ([DateTime]::UtcNow -lt $moduleDeadline -and !$p.HasExited)
    $mods -join ' '
    $native = @($mods | Where-Object { $_ -in 'Collector.dll','PatternDrop.dll','CrossDrag.dll','ScoreExport.dll' })
    if ($Mode -eq 'Safe') {
        if ($mods.Count) { throw '安全模式仍加载了模组' }
    } elseif ($native.Count -ne 4) { throw '已有功能模组未全部加载' }
    if ($Mode -in 'Fixture','Empty','Grid','Preview') {
        & "$PSScriptRoot\Test-Inspect.ps1" -Client "$dev\RopClient.exe" -ProcessId $p.Id -Scenario $Mode
    }
    if ($Mode -eq 'Grid') {
        if ('AI-Debug.dll' -notin $mods -or 'RopServer.dll' -notin $mods) { throw '开发模组未加载' }
    } elseif ($Mode -in 'Fixture','Empty') {
        if ('AI-Debug.dll' -notin $mods) { throw '诊断 DLL 未加载' }
        if ('RopServer.dll' -notin $mods) { throw 'ROP 未加载' }
        & "$PSScriptRoot\Smoke.ps1" -Client "$dev\RopClient.exe" -ProcessId $p.Id -Empty:($Mode -eq 'Empty') -CheckFixture:($Mode -eq 'Fixture')
        $client = "$dev\RopClient.exe"
        $cases = "$PSScriptRoot\cases\$Mode.json"
        & $client run $p.Id $cases
        if ($LASTEXITCODE) { throw '自动化脚本失败' }
        if ($Mode -eq 'Fixture') {
            & $client run $p.Id $cases overrun
            if ($LASTEXITCODE) { throw '重放越界请求失败' }
            [RopTestWindows]::Patterns($p.Id)
            Start-Sleep -Milliseconds 350
            & "$PSScriptRoot\Test-Mcp.ps1" -Client $client -ProcessId $p.Id -Trace "$run\Mod\rop\rop-trace.jsonl"
            & "$PSScriptRoot\Test-Snapshot.ps1" -Client $client -ProcessId $p.Id -Session "$dev\RopSession.exe"
            $clientFailed = $false
            foreach ($adapter in 'Codex','Qoder') {
                $command = if ($adapter -eq 'Codex') { 'codex' } else { 'qodercli' }
                if (!$CheckClients -or !(Get-Command $command -ErrorAction SilentlyContinue)) {
                    "Client $adapter SKIP"
                    continue
                }
                try {
                    & "$PSScriptRoot\Start-Rop$adapter.ps1" -ProcessId $p.Id -Check
                    "Client $adapter PASS"
                } catch {
                    "Client $adapter FAIL $_"
                    $clientFailed = $true
                }
            }
            if ($clientFailed) { throw '可选客户端检查失败' }
        }
    } elseif ($Mode -in 'Preview','Shared') {
        $Client="$dev\RopClient.exe"
        $ProcessId=$p.Id
        . "$PSScriptRoot\McpProbe.ps1"
        $page=Invoke-McpProbe order_read
        if ($page.sequences -ne 2) { throw "双序列测试工程不符 $($page | ConvertTo-Json -Depth 5 -Compress)" }
        $request=@{pid=$p.Id;documentId=$page.documentId;revision=$page.revision;sequence=$page.sequence;pattern=0;changes=@(@{row=0;channel=0;from=0;to=61})}
        if ($Mode -eq 'Shared') {
            $plan=Invoke-McpProbe pattern_preview $request
            if (!$plan.readOnly -or !$plan.shared -or $plan.references -ne 2 -or
                ($plan.locations.sequence -join ',') -ne '0,1' -or ($plan.locations.order -join ',') -ne '0,1') {
                throw '跨序列共享主题引用异常'
            }
            'Edit PASS shared pattern 0 at [0,0] and [1,1]'
        } else {
            $other=Invoke-McpProbe pattern_preview $request
            if ($other.references -ne 1 -or $other.locations[0].sequence -ne 0 -or $other.locations[0].order -ne 1) { throw '首序列定位异常' }
            $request.pattern=1
            $request.changes=@(@{row=0;channel=1;from=1;to=120})
            $plan=Invoke-McpProbe pattern_preview $request
            if ($plan.references -ne 1 -or $plan.locations[0].sequence -ne 1 -or $plan.locations[0].order -ne 0 -or
                $plan.diff[0].after.note -ne 120) { throw '跨序列定位异常' }
            foreach ($row in 0,1) {
                $request.changes=@(@{row=$row;channel=0;from=0;to=61})
                $null=Invoke-McpProbe pattern_preview $request -32602
            }
            $request.changes=@(@{row=0;channel=1;from=1;to=121})
            $null=Invoke-McpProbe pattern_preview $request -32602
            "Edit PASS MPTM active $($page.sequence), locations [0,1] and [1,0], reject PC/PCS and note 121"
        }
    } elseif ($Mode -eq 'Write') {
        & "$PSScriptRoot\Test-Write.ps1" -Client "$dev\RopClient.exe" -ProcessId $p.Id
        & "$PSScriptRoot\Test-EditProtocol.ps1" -Client "$dev\RopClient.exe" -ProcessId $p.Id
    } elseif ($Mode -eq 'Edit') {
        & "$PSScriptRoot\Test-Edit.ps1" -Client "$dev\RopClient.exe" -ProcessId $p.Id
    } elseif ($Mode -eq 'Multi') {
        & "$PSScriptRoot\Test-Multi.ps1" -Client "$dev\RopClient.exe" -ProcessId $p.Id
    } elseif ($Mode -eq 'NoDebug') {
        if ('AI-Debug.dll' -in $mods) { throw '禁用后仍有诊断模块' }
        & "$dev\RopClient.exe" run $p.Id "$PSScriptRoot\cases\no-debug.json"
        if ($LASTEXITCODE) { throw '禁用诊断模块后降级异常' }
    } else {
        if ('RopServer.dll' -in $mods -or 'AI-Debug.dll' -in $mods) { throw '禁用时仍加载 ROP' }
        $probe = [IO.Pipes.NamedPipeClientStream]::new('.', "OpenMPT.ROP.$($p.Id)", 'InOut')
        try { $probe.Connect(200); throw '管道不应存在' } catch [TimeoutException] {} finally { $probe.Dispose() }
    }
} finally {
    if (!$p.HasExited) {
        # 模态对话框仍在加载工程时，不能向主窗口发送关闭命令。
        $pendingDialog=[RopTestWindows]::Inspect($p.Id,$false,$false) -match '(?m)^#32770 '
        if (!$pendingDialog) { [void][RopTestWindows]::Inspect($p.Id,$false,$true) }
        if ($Mode -in 'Edit','Write') {
            for ($j=0; $j -lt 25 -and !$p.WaitForExit(125); $j++) { [RopTestWindows]::DiscardCopy($p.Id,$copy) }
        }
        if (!$p.WaitForExit(20000)) { [RopTestWindows]::Inspect($p.Id,$false,$false); throw "测试进程未退出 $($p.Id)" }
    }
    "Exit $($p.ExitCode)"
    $events = @()
    if (Test-Path -LiteralPath $log) { $events = @(Get-Content -LiteralPath $log | Select-Object -Skip $prior | Where-Object { $_ -like "$($p.Id) *" }) }
    $events -join ', '
}
} finally {
    [IO.File]::WriteAllBytes($ini,$originalIni)
    [IO.File]::WriteAllBytes($debugIni,$originalDebug)
    if ($Mode -in 'Edit','Preview','Shared','Write' -and $copyHash -and $p -and $p.HasExited) {
        if ((Get-FileHash -LiteralPath $copy).Hash -ne $copyHash) { throw "测试中意外写盘，保留 $copy" }
        Remove-Item -LiteralPath $copy
    }
    if ($Mode -eq 'Multi' -and $copy -and (Test-Path -LiteralPath $copy)) {
        if ((Get-FileHash -LiteralPath $copy).Hash -ne (Get-FileHash -LiteralPath "$dev\fixture.it").Hash) { throw "临时工程已变化，保留 $copy" }
        Remove-Item -LiteralPath $copy
    }
}
if ($p.ExitCode -ne 0) { throw '退出码异常' }
if ($Mode -in 'Fixture','Grid','Empty','NoDebug','Multi','Edit','Preview','Shared','Write') {
    if (($events -join ',') -ne "$($p.Id) init,$($p.Id) shutdown") { throw '初始化和关闭次数异常' }
} elseif ($events.Count) { throw '意外启动了 ROP' }
if ($Mode -in 'Fixture','Grid','Empty','Multi','Edit','Preview','Shared','Write') {
    $file = "$run\Mod\ai-debug\exit-log.jsonl"
    for ($retry=0; $retry -lt 30; $retry++) {
        $observed = @(foreach ($path in "$file.1",$file) {
            if (Test-Path -LiteralPath $path) {
                Get-Content -LiteralPath $path -Encoding UTF8 -Tail 12 | Where-Object { $_.Contains("$serial") } |
                    ForEach-Object { $_ | ConvertFrom-Json } | Where-Object { $_.pid -eq $p.Id -and $_.created -eq "$serial" }
            }
        })
        if ($observed.Count -ge 2) { break }
        Start-Sleep -Milliseconds 100
    }
    if (($observed.event -join ',') -ne 'attached,exit' -or $observed[1].exitCode -ne 0) { throw '独立进程未记录正常退出' }
    "Watch PASS PID $($p.Id) exit 0"
}
$query = @{pid=$p.Id;created="$serial";limit=64;after=0}
$timeline = & "$PSScriptRoot\Read-Crash.ps1" "$dev\RopClient.exe" $exe $query debug_timeline
if ($Mode -in 'NoDebug','Disabled','Safe') {
    if ($timeline.status -ne 'no_events') { throw '诊断关闭时仍记录了事件' }
} else {
    $rows = $timeline.entries
    $flow = $rows.event -join ','
    if ($timeline.status -ne 'ok' -or $timeline.gap -or $timeline.more -or $rows[0].event -ne 'session.start' -or
        $rows[-1].event -ne 'session.stop' -or 'window.close' -notin $rows.event) { throw "时间线不完整 $flow" }
    if ($Mode -ne 'Empty') {
        $ready = @($rows | Where-Object event -eq 'document.ready')
        $count = if ($Mode -in 'Multi','Write') { 2 } else { 1 }
        if ($ready.Count -ne $count -or @($ready.documentId | Sort-Object -Unique).Count -ne $count) { throw "文档数量异常 $flow" }
        foreach ($doc in $ready) {
            $eventsForDoc = ($rows | Where-Object documentId -eq $doc.documentId).event -join ','
            if ($eventsForDoc -notmatch 'document\.create,.*document\.open,.*document\.decode,.*log\.before,.*log\.after,.*document\.ready,.*document\.close,.*document\.destroy' -or !$doc.state.channels) {
                throw "文档生命周期不完整 $eventsForDoc"
            }
        }
        if ($Mode -eq 'Fixture' -and ($ready[0].state.channels -ne 7 -or $ready[0].state.samples -ne 28 -or $ready[0].state.patterns -ne 4)) { throw '快照内容不符' }
        if ($Mode -eq 'Write') {
            $written = @($rows | Where-Object event -eq 'write.applied')
            $priorWrite = @($rows | Where-Object event -eq 'write.before')
            if ($written.Count -ne 3 -or $priorWrite.Count -ne 3 -or $written[0].detail -ne 32 -or $written[1].detail -ne 1 -or $written[2].detail -ne 1 -or
                $written[0].state.revision -le $priorWrite[0].state.revision -or $written[1].state.revision -le $priorWrite[1].state.revision -or
                $written[0].documentId -ne $priorWrite[0].documentId -or $written[1].documentId -ne $priorWrite[1].documentId -or
                'write.stale' -notin $rows.event -or $timeline.errors) { throw "写入时间线异常 $flow" }
        }
        if ($Mode -eq 'Edit' -and ('document.modified' -notin $rows.event -or 'preview.stale' -notin $rows.event)) { throw "修改与过期提案事件缺失 $flow" }
        if ($Mode -eq 'Preview' -and ($flow -notmatch 'plugins\.missing,.*plugins\.return,.*log\.before,.*samples\.missing,.*samples\.return' -or 'preview.invalid' -notin $rows.event)) { throw "缺失资源或预览事件未记录 $flow" }
    }
    "Timeline PASS PID $($p.Id)    $($rows.Count) events    $($timeline.warnings) warnings    $($timeline.errors) errors"
}
"PASS $Mode"
