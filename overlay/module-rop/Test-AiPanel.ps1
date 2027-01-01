# 1G-6.1 主窗口 AI 会话面板验收。只读，不提交工程修改。
$ErrorActionPreference = 'Stop'
Add-Type -TypeDefinition @'
using System;
using System.Text;
using System.Runtime.InteropServices;
public static class AiPanelProbe {
  delegate bool EnumProc(IntPtr hwnd, IntPtr data);
  [DllImport("user32.dll")] static extern bool EnumWindows(EnumProc cb, IntPtr data);
  [DllImport("user32.dll")] static extern bool EnumChildWindows(IntPtr hwnd, EnumProc cb, IntPtr data);
  [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr hwnd, out int pid);
  [DllImport("user32.dll")] static extern IntPtr FindWindowEx(IntPtr parent, IntPtr after, string cls, string title);
  [DllImport("user32.dll")] static extern IntPtr GetParent(IntPtr hwnd);
  [DllImport("user32.dll")] static extern IntPtr GetMenu(IntPtr hwnd);
  [DllImport("user32.dll")] static extern uint GetMenuState(IntPtr menu,uint item,uint flags);
  [DllImport("user32.dll")] static extern int GetDlgCtrlID(IntPtr hwnd);
  [DllImport("user32.dll")] static extern bool PostMessage(IntPtr hwnd, int msg, IntPtr wp, IntPtr lp);
  [DllImport("user32.dll")] static extern IntPtr SendMessage(IntPtr hwnd, int msg, IntPtr wp, IntPtr lp);
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] static extern int SendMessage(IntPtr hwnd, int msg, IntPtr wp, StringBuilder lp);
  public static IntPtr FindMain(int target) { IntPtr found=IntPtr.Zero; EnumWindows((hwnd,data)=> { int pid; GetWindowThreadProcessId(hwnd,out pid); if(pid==target && FindWindowEx(hwnd,IntPtr.Zero,"MDIClient",null)!=IntPtr.Zero){found=hwnd;return false;} return true;},IntPtr.Zero); return found; }
  public static IntPtr Control(int target,int id) { IntPtr found=IntPtr.Zero; EnumWindows((hwnd,data)=> { int pid; GetWindowThreadProcessId(hwnd,out pid); if(pid==target) EnumChildWindows(hwnd,(child,x)=> { if(GetDlgCtrlID(child)==id){found=child;return false;} return true;},IntPtr.Zero); return found==IntPtr.Zero;},IntPtr.Zero); return found; }
  public static bool Command(int target,int command) { var main=FindMain(target); if(main==IntPtr.Zero)return false; SendMessage(main,0x111,(IntPtr)command,IntPtr.Zero); return true; }
  public static bool Click(IntPtr control) { if(control==IntPtr.Zero)return false; SendMessage(control,0x00F5,IntPtr.Zero,IntPtr.Zero); return true; }
  public static string Text(IntPtr control) { var text=new StringBuilder(65536); SendMessage(control,0x000D,(IntPtr)text.Capacity,text); return text.ToString(); }
  public static string Dump(int target) { var sb=new StringBuilder(); EnumWindows((hwnd,data)=> { int pid; GetWindowThreadProcessId(hwnd,out pid); if(pid==target) EnumChildWindows(hwnd,(child,x)=> { sb.Append(GetDlgCtrlID(child)).Append(" "); return true;},IntPtr.Zero); return true;},IntPtr.Zero); return sb.ToString(); }
  public static uint MenuState(int target,int command) { return GetMenuState(GetMenu(FindMain(target)),(uint)command,0); }
}
'@
$sandbox=$null
try {
    $sandbox=. "$PSScriptRoot\Start-WriteSandbox.ps1"
    if(-not [AiPanelProbe]::Command($sandbox.ProcessId,44658)){throw 'AI 会话菜单命令未发送'}
    Start-Sleep -Milliseconds 500
    $connect=[AiPanelProbe]::Control($sandbox.ProcessId,2520)
    $context=[AiPanelProbe]::Control($sandbox.ProcessId,2519)
    if($connect -eq [IntPtr]::Zero -or $context -eq [IntPtr]::Zero){throw 'AI 会话面板控件未创建'}
    if(-not [AiPanelProbe]::Click($connect)){throw '连接按钮未发送'}
    Start-Sleep -Milliseconds 1800
    $text=[AiPanelProbe]::Text($context)
    if($text -notmatch '"views"' -or $text -notmatch '"overview"' -or $text -notmatch '"documentId"'){$status=[AiPanelProbe]::Text([AiPanelProbe]::Control($sandbox.ProcessId,2518));throw "只读上下文未显示。状态=$status 内容=$text"}
    "AiPanel PASS controls=created context=overview/documentId"
    $stop=[AiPanelProbe]::Control($sandbox.ProcessId,2522)
    if($stop -ne [IntPtr]::Zero){[AiPanelProbe]::Click($stop)}
} finally {
    if($sandbox -and $sandbox.ProcessId){Stop-Process -Id $sandbox.ProcessId -Force -ErrorAction SilentlyContinue;Start-Sleep -Milliseconds 500}
}
