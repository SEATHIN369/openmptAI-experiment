# 音色包拖放模块的回调结果测试，不启动宿主或修改工程。
param([string]$Module = "$PSScriptRoot\out\x64\Release\PatternDrop.dll")
$ErrorActionPreference = 'Stop'
if(!(Test-Path -LiteralPath $Module)){throw "找不到待测模块 $Module"}
Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;

public static class PatternDropTest
{
    [StructLayout(LayoutKind.Sequential)]
    struct Host
    {
        public uint size, version;
        public IntPtr ctx, createInstrument, extractPreset, writeNote, log;
    }

    [StructLayout(LayoutKind.Sequential)]
    struct DragEvent
    {
        public uint size, kind, pattern, row, channel, cellInstrument;
        public uint numInstruments, maxInstruments, numChannels, numBanks, bank, param;
        public IntPtr host, rollbackInstrument;
    }

    [UnmanagedFunctionPointer(CallingConvention.Cdecl)] delegate int CreateInstrument(IntPtr ctx);
    [UnmanagedFunctionPointer(CallingConvention.Cdecl)] delegate int ExtractPreset(IntPtr ctx, uint instrument, uint bank, uint param);
    [UnmanagedFunctionPointer(CallingConvention.Cdecl)] delegate int WriteNote(IntPtr ctx, int instrument);
    [UnmanagedFunctionPointer(CallingConvention.Cdecl)] delegate int RollbackInstrument(IntPtr ctx, uint instrument, int createdInstrument);
    [UnmanagedFunctionPointer(CallingConvention.Cdecl)] delegate int Init(IntPtr host);
    [UnmanagedFunctionPointer(CallingConvention.Cdecl)] delegate int Event(uint eventId, IntPtr payload);

    [DllImport("kernel32", CharSet=CharSet.Unicode, SetLastError=true)] static extern IntPtr LoadLibrary(string path);
    [DllImport("kernel32", CharSet=CharSet.Ansi, SetLastError=true)] static extern IntPtr GetProcAddress(IntPtr module, string name);
    [DllImport("kernel32", SetLastError=true)] static extern bool FreeLibrary(IntPtr module);

    static int createResult, extractResult, writeResult;
    static int createCalls, extractCalls, writeCalls;
    static int rollbackCalls, lastRollbackCreated;
    static IntPtr rollbackPointer;
    static int Create(IntPtr ctx) { createCalls++; return createResult; }
    static int Extract(IntPtr ctx, uint instrument, uint bank, uint param) { extractCalls++; return extractResult; }
    static int Write(IntPtr ctx, int instrument) { writeCalls++; return writeResult; }
    static int Rollback(IntPtr ctx, uint instrument, int createdInstrument) { rollbackCalls++; lastRollbackCreated=createdInstrument; return 1; }

    static int Invoke(Event onEvent, IntPtr hostPointer, uint cellInstrument)
    {
        var ev = new DragEvent {
            size=(uint)Marshal.SizeOf(typeof(DragEvent)), kind=1, pattern=0, row=0, channel=0,
            cellInstrument=cellInstrument, numInstruments=1, maxInstruments=8, numChannels=4,
            numBanks=1, bank=0, param=0, host=hostPointer, rollbackInstrument=rollbackPointer
        };
        IntPtr ptr = Marshal.AllocHGlobal(Marshal.SizeOf(typeof(DragEvent)));
        try { Marshal.StructureToPtr(ev, ptr, false); return onEvent(2, ptr); }
        finally { Marshal.FreeHGlobal(ptr); }
    }

    public static string Run(string path)
    {
        IntPtr module = LoadLibrary(path);
        if(module == IntPtr.Zero) throw new InvalidOperationException("模块加载失败，错误码 " + Marshal.GetLastWin32Error());
        try
        {
            var init = (Init)Marshal.GetDelegateForFunctionPointer(GetProcAddress(module,"MptModInit"),typeof(Init));
            var onEvent = (Event)Marshal.GetDelegateForFunctionPointer(GetProcAddress(module,"MptModOnEvent"),typeof(Event));
            CreateInstrument create = Create;
            ExtractPreset extract = Extract;
            WriteNote write = Write;
            RollbackInstrument rollback = Rollback;
            rollbackPointer=Marshal.GetFunctionPointerForDelegate(rollback);
            var host = new Host {
                size=(uint)Marshal.SizeOf(typeof(Host)), version=1, ctx=IntPtr.Zero,
                createInstrument=Marshal.GetFunctionPointerForDelegate(create),
                extractPreset=Marshal.GetFunctionPointerForDelegate(extract),
                writeNote=Marshal.GetFunctionPointerForDelegate(write), log=IntPtr.Zero
            };
            IntPtr hostPointer = Marshal.AllocHGlobal(Marshal.SizeOf(typeof(Host)));
            try
            {
                Marshal.StructureToPtr(host,hostPointer,false);
                if(init(hostPointer)==0) throw new InvalidOperationException("模块初始化失败");
                var results = new System.Collections.Generic.List<string>();
                extractResult=1; writeResult=0; createResult=2; createCalls=extractCalls=writeCalls=rollbackCalls=0;
                int failedWrite=Invoke(onEvent,hostPointer,1);
                if(failedWrite!=0 || writeCalls!=1 || rollbackCalls!=1 || lastRollbackCreated!=0) throw new InvalidOperationException("写音符失败时未报告失败或未回滚已有音色");
                results.Add("已有音色写音符失败后已请求回滚");
                extractResult=1; writeResult=1; createCalls=extractCalls=writeCalls=0;
                int success=Invoke(onEvent,hostPointer,1);
                if(success!=1 || writeCalls!=1) throw new InvalidOperationException("成功拖放未报告成功");
                results.Add("成功拖放报告成功");
                extractResult=0; writeResult=1; createCalls=extractCalls=writeCalls=rollbackCalls=0;
                int failedPreset=Invoke(onEvent,hostPointer,0);
                if(failedPreset!=0 || createCalls!=1 || extractCalls!=1 || writeCalls!=0 || rollbackCalls!=1 || lastRollbackCreated!=1)
                    throw new InvalidOperationException("预设加载失败路径不符合预期");
                results.Add("新音色预设加载失败后已请求回滚，未写入音符");
                return "PatternDrop PASS " + string.Join("，",results);
            }
            finally { Marshal.FreeHGlobal(hostPointer); }
        }
        finally { FreeLibrary(module); }
    }
}
'@
[PatternDropTest]::Run((Resolve-Path -LiteralPath $Module).Path)
