# 收藏夹模块文件冲突和完整写入测试，只操作临时目录。
param([string]$Module = "$PSScriptRoot\out\x64\Release\Collector.dll")
$ErrorActionPreference = 'Stop'
if(!(Test-Path -LiteralPath $Module)){throw "找不到待测模块 $Module"}
$root=Join-Path $env:TEMP ('OpenMPT-Collector-Test-' + [guid]::NewGuid().ToString('N'))
$moduleDir=Join-Path $root 'Mod\collector'
New-Item -ItemType Directory -Path $moduleDir -Force | Out-Null
$testModule=Join-Path $moduleDir 'Collector.dll'
Copy-Item -LiteralPath $Module -Destination $testModule
Add-Type -TypeDefinition @'
using System;
using System.IO;
using System.Linq;
using System.Runtime.InteropServices;
using System.Threading;

public static class CollectorTest
{
    [StructLayout(LayoutKind.Sequential)] struct Host
    {
        public uint size, version; public IntPtr ctx;
        public IntPtr numChannels, numInstruments, numPatterns, patternRows, orderCount, orderAt;
        public IntPtr cellNote, cellInstrument, askSavePath, reportError, rowDurationMs, currentBpm;
        public IntPtr instrumentSerialize, instrumentImport;
    }
    [StructLayout(LayoutKind.Sequential)] struct MenuCommand { public IntPtr id, label; }
    [StructLayout(LayoutKind.Sequential)] struct MenuEvent
    {
        public uint size, target; public IntPtr command; public uint instrument, numCommands;
        public IntPtr commands, host;
    }
    [UnmanagedFunctionPointer(CallingConvention.Cdecl)] delegate int Serialize(IntPtr ctx,uint instrument,IntPtr buffer,uint capacity,IntPtr size);
    [UnmanagedFunctionPointer(CallingConvention.Cdecl)] delegate int Import(IntPtr ctx,IntPtr data,uint size);
    [UnmanagedFunctionPointer(CallingConvention.Cdecl)] delegate int Init(IntPtr host);
    [UnmanagedFunctionPointer(CallingConvention.Cdecl)] delegate int Event(uint id,IntPtr payload);
    [DllImport("kernel32",CharSet=CharSet.Unicode,SetLastError=true)] static extern IntPtr LoadLibrary(string path);
    [DllImport("kernel32",CharSet=CharSet.Ansi,SetLastError=true)] static extern IntPtr GetProcAddress(IntPtr module,string name);
    [DllImport("kernel32",SetLastError=true)] static extern bool FreeLibrary(IntPtr module);
    static int generation;
    static int ImportInstrument(IntPtr ctx,IntPtr data,uint size) { return 1; }
    static int WriteInstrument(IntPtr ctx,uint instrument,IntPtr buffer,uint capacity,IntPtr size)
    {
        Marshal.WriteInt32(size,4);
        if(buffer==IntPtr.Zero)return 1;
        if(capacity<4)return 0;
        byte[] bytes={(byte)Interlocked.Increment(ref generation),0x41,0x42,0x43};
        Marshal.Copy(bytes,0,buffer,bytes.Length);
        return 1;
    }
    public static string Run(string modulePath,string root)
    {
        IntPtr module=LoadLibrary(modulePath);
        if(module==IntPtr.Zero)throw new InvalidOperationException("模块加载失败");
        try
        {
            var init=(Init)Marshal.GetDelegateForFunctionPointer(GetProcAddress(module,"MptModInit"),typeof(Init));
            var onEvent=(Event)Marshal.GetDelegateForFunctionPointer(GetProcAddress(module,"MptModOnEvent"),typeof(Event));
            Serialize serialize=WriteInstrument;
            Import import=ImportInstrument;
            var host=new Host { size=(uint)Marshal.SizeOf(typeof(Host)),version=3,ctx=IntPtr.Zero,
                instrumentSerialize=Marshal.GetFunctionPointerForDelegate(serialize),
                instrumentImport=Marshal.GetFunctionPointerForDelegate(import) };
            IntPtr hostPtr=Marshal.AllocHGlobal(Marshal.SizeOf(typeof(Host)));
            IntPtr command=Marshal.StringToHGlobalUni("fav_save");
            IntPtr eventPtr=Marshal.AllocHGlobal(Marshal.SizeOf(typeof(MenuEvent)));
            try
            {
                Marshal.StructureToPtr(host,hostPtr,false);
                if(init(hostPtr)==0)throw new InvalidOperationException("模块初始化失败");
                var ev=new MenuEvent { size=(uint)Marshal.SizeOf(typeof(MenuEvent)),target=1,command=command,
                    instrument=1,host=hostPtr };
                Marshal.StructureToPtr(ev,eventPtr,false);
                if(onEvent(9,eventPtr)==0 || onEvent(9,eventPtr)==0)throw new InvalidOperationException("收藏命令未处理");
                string favorites=Path.Combine(root,"收藏夹");
                string[] files=Directory.GetFiles(favorites,"*.iti");
                if(files.Length!=2)throw new InvalidOperationException("两次保存后文件数应为 2，实际为 "+files.Length);
                byte[] first=File.ReadAllBytes(files[0]),second=File.ReadAllBytes(files[1]);
                if(first.Length!=4 || second.Length!=4 || first[0]==second[0])
                    throw new InvalidOperationException("重复保存覆盖了原收藏或内容不完整");
                return "Collector PASS 连续保存生成两个独立完整文件";
            }
            finally { Marshal.FreeHGlobal(eventPtr);Marshal.FreeHGlobal(command);Marshal.FreeHGlobal(hostPtr); }
        }
        finally { FreeLibrary(module); }
    }
}
'@
try {
    [CollectorTest]::Run($testModule,$root)
} finally {
    $full=[IO.Path]::GetFullPath($root)
    $temp=[IO.Path]::GetFullPath($env:TEMP).TrimEnd('\')+'\'
    if(!$full.StartsWith($temp,[StringComparison]::OrdinalIgnoreCase)){throw "拒绝清理临时目录之外的路径 $full"}
    Remove-Item -LiteralPath $full -Recurse -Force -ErrorAction SilentlyContinue
}
