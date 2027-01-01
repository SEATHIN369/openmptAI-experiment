# MIDI 导出格式和超长时间边界测试，只写入临时文件。
param([string]$Module = "$PSScriptRoot\out\x64\Release\ScoreExport.dll")
$ErrorActionPreference = 'Stop'
if(!(Test-Path -LiteralPath $Module)){throw "找不到待测模块 $Module"}
$tempFile=Join-Path $env:TEMP ('OpenMPT-ScoreExport-' + [guid]::NewGuid().ToString('N') + '.mid')
Add-Type -TypeDefinition @'
using System;
using System.IO;
using System.Runtime.InteropServices;

public static class ScoreExportTest
{
    [StructLayout(LayoutKind.Sequential)] struct Host
    {
        public uint size,version;public IntPtr ctx;
        public IntPtr numChannels,numInstruments,numPatterns,patternRows,orderCount,orderAt;
        public IntPtr cellNote,cellInstrument,askSavePath,reportError,rowDurationMs,currentBpm;
        public IntPtr instrumentSerialize,instrumentImport;
    }
    [StructLayout(LayoutKind.Sequential)] struct MenuEvent
    {
        public uint size,target;public IntPtr command;public uint instrument,numCommands;public IntPtr commands,host;
    }
    [UnmanagedFunctionPointer(CallingConvention.Cdecl)] delegate uint GetCount(IntPtr ctx);
    [UnmanagedFunctionPointer(CallingConvention.Cdecl)] delegate uint PatternRows(IntPtr ctx,uint pattern);
    [UnmanagedFunctionPointer(CallingConvention.Cdecl)] delegate uint OrderAt(IntPtr ctx,uint index);
    [UnmanagedFunctionPointer(CallingConvention.Cdecl)] delegate uint Cell(IntPtr ctx,uint pattern,uint row,uint channel);
    [UnmanagedFunctionPointer(CallingConvention.Cdecl)] delegate IntPtr SavePath(IntPtr ctx,IntPtr caption,IntPtr extension,IntPtr filter);
    [UnmanagedFunctionPointer(CallingConvention.Cdecl)] delegate void Report(IntPtr ctx,IntPtr title,IntPtr text);
    [UnmanagedFunctionPointer(CallingConvention.Cdecl)] delegate double GetDouble(IntPtr ctx);
    [UnmanagedFunctionPointer(CallingConvention.Cdecl)] delegate int Init(IntPtr host);
    [UnmanagedFunctionPointer(CallingConvention.Cdecl)] delegate int Event(uint id,IntPtr payload);
    [DllImport("kernel32",CharSet=CharSet.Unicode,SetLastError=true)] static extern IntPtr LoadLibrary(string path);
    [DllImport("kernel32",CharSet=CharSet.Ansi,SetLastError=true)] static extern IntPtr GetProcAddress(IntPtr module,string name);
    [DllImport("kernel32",SetLastError=true)] static extern bool FreeLibrary(IntPtr module);
    static uint rowCount;static int errors;static IntPtr savePath;
    static uint One(IntPtr ctx){return 1;}
    static uint Rows(IntPtr ctx,uint pattern){return rowCount;}
    static uint Order(IntPtr ctx,uint index){return 0;}
    static uint Note(IntPtr ctx,uint pattern,uint row,uint channel){return row==0?61u:0u;}
    static uint Instrument(IntPtr ctx,uint pattern,uint row,uint channel){return row==0?1u:0u;}
    static IntPtr Ask(IntPtr ctx,IntPtr caption,IntPtr extension,IntPtr filter){return savePath;}
    static void Error(IntPtr ctx,IntPtr title,IntPtr text){errors++;}
    static double RowMs(IntPtr ctx){return 2000.0;}
    static double Bpm(IntPtr ctx){return 120.0;}
    static int Invoke(Event onEvent,IntPtr hostPtr)
    {
        IntPtr command=Marshal.StringToHGlobalUni("export-midi");
        IntPtr evPtr=Marshal.AllocHGlobal(Marshal.SizeOf(typeof(MenuEvent)));
        try
        {
            var ev=new MenuEvent { size=(uint)Marshal.SizeOf(typeof(MenuEvent)),target=1,command=command,instrument=1,host=hostPtr };
            Marshal.StructureToPtr(ev,evPtr,false);return onEvent(9,evPtr);
        }
        finally { Marshal.FreeHGlobal(evPtr);Marshal.FreeHGlobal(command); }
    }
    public static string Run(string modulePath,string outputPath)
    {
        IntPtr module=LoadLibrary(modulePath);if(module==IntPtr.Zero)throw new InvalidOperationException("模块加载失败");
        try
        {
            var init=(Init)Marshal.GetDelegateForFunctionPointer(GetProcAddress(module,"MptModInit"),typeof(Init));
            var onEvent=(Event)Marshal.GetDelegateForFunctionPointer(GetProcAddress(module,"MptModOnEvent"),typeof(Event));
            GetCount one=One;PatternRows rows=Rows;OrderAt order=Order;Cell note=Note,ins=Instrument;
            SavePath ask=Ask;Report report=Error;GetDouble rowMs=RowMs,bpm=Bpm;savePath=Marshal.StringToHGlobalUni(outputPath);
            var host=new Host {size=(uint)Marshal.SizeOf(typeof(Host)),version=3,
                numChannels=Marshal.GetFunctionPointerForDelegate(one),numInstruments=Marshal.GetFunctionPointerForDelegate(one),
                numPatterns=Marshal.GetFunctionPointerForDelegate(one),patternRows=Marshal.GetFunctionPointerForDelegate(rows),
                orderCount=Marshal.GetFunctionPointerForDelegate(one),orderAt=Marshal.GetFunctionPointerForDelegate(order),
                cellNote=Marshal.GetFunctionPointerForDelegate(note),cellInstrument=Marshal.GetFunctionPointerForDelegate(ins),
                askSavePath=Marshal.GetFunctionPointerForDelegate(ask),reportError=Marshal.GetFunctionPointerForDelegate(report),
                rowDurationMs=Marshal.GetFunctionPointerForDelegate(rowMs),currentBpm=Marshal.GetFunctionPointerForDelegate(bpm) };
            IntPtr hostPtr=Marshal.AllocHGlobal(Marshal.SizeOf(typeof(Host)));
            try
            {
                Marshal.StructureToPtr(host,hostPtr,false);if(init(hostPtr)==0)throw new InvalidOperationException("模块初始化失败");
                rowCount=1;errors=0;if(Invoke(onEvent,hostPtr)==0)throw new InvalidOperationException("合法 MIDI 导出命令未处理");
                byte[] midi=File.ReadAllBytes(outputPath);
                if(midi.Length<22 || System.Text.Encoding.ASCII.GetString(midi,0,4)!="MThd" || System.Text.Encoding.ASCII.GetString(midi,14,4)!="MTrk")
                    throw new InvalidOperationException("输出不是有效的单轨 MIDI 文件");
                File.Delete(outputPath);
                rowCount=140000;errors=0;if(Invoke(onEvent,hostPtr)==0)throw new InvalidOperationException("超长边界导出命令未处理");
                if(errors==0 || File.Exists(outputPath))throw new InvalidOperationException("超长 MIDI 时间未拒绝或产生了不完整文件");
                return "ScoreExport PASS 正常 MIDI 输出有效，超长 delta 被拒绝";
            }
            finally { Marshal.FreeHGlobal(hostPtr);Marshal.FreeHGlobal(savePath); }
        }
        finally { FreeLibrary(module);if(File.Exists(outputPath))File.Delete(outputPath); }
    }
}
'@
[ScoreExportTest]::Run((Resolve-Path -LiteralPath $Module).Path,$tempFile)
