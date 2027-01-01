# 跨实例拖放载荷边界测试，不启动宿主或写入工程。
param([string]$Module = "$PSScriptRoot\out\x64\Release\CrossDrag.dll")
$ErrorActionPreference = 'Stop'
if(!(Test-Path -LiteralPath $Module)){throw "找不到待测模块 $Module"}
Add-Type -TypeDefinition @'
using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;

public static class CrossDragTest
{
    [StructLayout(LayoutKind.Sequential)] struct Host
    {
        public uint size,version; public IntPtr ctx;
        public IntPtr alloc,free,serialize,import,usedCount,usedAt,instrumentCount,remap,log,rollback;
    }
    [StructLayout(LayoutKind.Sequential)] struct PayloadEvent
    {
        public uint size,kind; public IntPtr input; public uint inputSize;
        public IntPtr output; public uint outputSize; public IntPtr host;
    }
    [UnmanagedFunctionPointer(CallingConvention.Cdecl)] delegate IntPtr Alloc(IntPtr ctx,uint size);
    [UnmanagedFunctionPointer(CallingConvention.Cdecl)] delegate void Free(IntPtr ctx,IntPtr buffer);
    [UnmanagedFunctionPointer(CallingConvention.Cdecl)] delegate int Serialize(IntPtr ctx,uint instrument,IntPtr buffer,uint capacity,IntPtr size);
    [UnmanagedFunctionPointer(CallingConvention.Cdecl)] delegate int Import(IntPtr ctx,IntPtr data,uint size);
    [UnmanagedFunctionPointer(CallingConvention.Cdecl)] delegate uint Count(IntPtr ctx);
    [UnmanagedFunctionPointer(CallingConvention.Cdecl)] delegate int At(IntPtr ctx,uint index);
    [UnmanagedFunctionPointer(CallingConvention.Cdecl)] delegate void Remap(IntPtr ctx,IntPtr text,uint size,uint oldId,uint newId);
    [UnmanagedFunctionPointer(CallingConvention.Cdecl)] delegate int Rollback(IntPtr ctx,uint instrument);
    [UnmanagedFunctionPointer(CallingConvention.Cdecl)] delegate int Init(IntPtr host);
    [UnmanagedFunctionPointer(CallingConvention.Cdecl)] delegate int Event(uint id,IntPtr payload);
    [DllImport("kernel32",CharSet=CharSet.Unicode,SetLastError=true)] static extern IntPtr LoadLibrary(string path);
    [DllImport("kernel32",CharSet=CharSet.Ansi,SetLastError=true)] static extern IntPtr GetProcAddress(IntPtr module,string name);
    [DllImport("kernel32",SetLastError=true)] static extern bool FreeLibrary(IntPtr module);
    static int importCalls, importResult, rollbackCalls;
    static IntPtr BufferAlloc(IntPtr ctx,uint size) { return Marshal.AllocHGlobal((int)Math.Max(1,size)); }
    static void BufferFree(IntPtr ctx,IntPtr buffer) { Marshal.FreeHGlobal(buffer); }
    static int SerializeInstrument(IntPtr ctx,uint instrument,IntPtr buffer,uint capacity,IntPtr size)
    {
        Marshal.WriteInt32(size,1); if(buffer==IntPtr.Zero)return 1;if(capacity<1)return 0;Marshal.WriteByte(buffer,0x5A);return 1;
    }
    static int ImportInstrument(IntPtr ctx,IntPtr data,uint size) { importCalls++;return importResult == importCalls ? 0 : importCalls; }
    static int RollbackInstrument(IntPtr ctx,uint instrument) { rollbackCalls++;return 1; }
    static uint InstrumentCount(IntPtr ctx) { return 0; }
    static int UsedAt(IntPtr ctx,uint index) { return -1; }
    static void RemapInstrument(IntPtr ctx,IntPtr text,uint size,uint oldId,uint newId) { }
    static void Put(List<byte> bytes,uint value) { bytes.AddRange(BitConverter.GetBytes(value)); }
    static byte[] Header(uint count) { var b=new List<byte>(System.Text.Encoding.ASCII.GetBytes("OMCDNT01"));Put(b,1);Put(b,count);return b.ToArray(); }
    static byte[] ValidPayload()
    {
        var b=new List<byte>(Header(1));Put(b,1);Put(b,1);b.Add(0x55);Put(b,1);b.Add((byte)'x');return b.ToArray();
    }
    static byte[] Invoke(Event onEvent,IntPtr hostPointer,byte[] bytes)
    {
        IntPtr input=Marshal.AllocHGlobal(Math.Max(1,bytes.Length));
        IntPtr evPtr=Marshal.AllocHGlobal(Marshal.SizeOf(typeof(PayloadEvent)));
        try
        {
            if(bytes.Length>0)Marshal.Copy(bytes,0,input,bytes.Length);
            var ev=new PayloadEvent { size=(uint)Marshal.SizeOf(typeof(PayloadEvent)),kind=2,input=input,inputSize=(uint)bytes.Length,host=hostPointer };
            Marshal.StructureToPtr(ev,evPtr,false);
            if(onEvent(5,evPtr)==0)return null;
            ev=(PayloadEvent)Marshal.PtrToStructure(evPtr,typeof(PayloadEvent));
            byte[] output=new byte[ev.outputSize];if(output.Length>0)Marshal.Copy(ev.output,output,0,output.Length);
            Marshal.FreeHGlobal(ev.output);return output;
        }
        finally { Marshal.FreeHGlobal(evPtr);Marshal.FreeHGlobal(input); }
    }
    public static string Run(string path)
    {
        IntPtr module=LoadLibrary(path);if(module==IntPtr.Zero)throw new InvalidOperationException("模块加载失败");
        try
        {
            var init=(Init)Marshal.GetDelegateForFunctionPointer(GetProcAddress(module,"MptModInit"),typeof(Init));
            var onEvent=(Event)Marshal.GetDelegateForFunctionPointer(GetProcAddress(module,"MptModOnEvent"),typeof(Event));
            Alloc alloc=BufferAlloc;Free free=BufferFree;Serialize serialize=SerializeInstrument;Import import=ImportInstrument;
            Count count=InstrumentCount;At at=UsedAt;Remap remap=RemapInstrument;
            Rollback rollback=RollbackInstrument;
            var host=new Host { size=(uint)Marshal.SizeOf(typeof(Host)),version=2,alloc=Marshal.GetFunctionPointerForDelegate(alloc),
                free=Marshal.GetFunctionPointerForDelegate(free),serialize=Marshal.GetFunctionPointerForDelegate(serialize),
                import=Marshal.GetFunctionPointerForDelegate(import),usedCount=Marshal.GetFunctionPointerForDelegate(count),
                usedAt=Marshal.GetFunctionPointerForDelegate(at),instrumentCount=Marshal.GetFunctionPointerForDelegate(count),
                remap=Marshal.GetFunctionPointerForDelegate(remap),rollback=Marshal.GetFunctionPointerForDelegate(rollback) };
            IntPtr hostPtr=Marshal.AllocHGlobal(Marshal.SizeOf(typeof(Host)));
            try
            {
                Marshal.StructureToPtr(host,hostPtr,false);if(init(hostPtr)==0)throw new InvalidOperationException("模块初始化失败");
                var tooMany=new List<byte>(Header(100));
                if(Invoke(onEvent,hostPtr,tooMany.ToArray())!=null)throw new InvalidOperationException("接受了超过两位数上限的乐器条目");
                var duplicate=new List<byte>(Header(2));
                for(int i=0;i<2;i++){Put(duplicate,1);Put(duplicate,1);duplicate.Add((byte)(0x40+i));}
                Put(duplicate,0);
                if(Invoke(onEvent,hostPtr,duplicate.ToArray())!=null)throw new InvalidOperationException("接受了重复乐器编号");
                var trailing=new List<byte>(Header(0));Put(trailing,0);trailing.Add(0xAA);
                if(Invoke(onEvent,hostPtr,trailing.ToArray())!=null)throw new InvalidOperationException("接受了载荷尾随数据");
                importCalls=0;importResult=0;
                var valid=Invoke(onEvent,hostPtr,ValidPayload());
                if(valid==null || valid.Length!=1 || valid[0]!=(byte)'x' || importCalls!=1)
                    throw new InvalidOperationException("合法载荷导入失败");
                importCalls=0;importResult=1;
                if(Invoke(onEvent,hostPtr,ValidPayload())!=null || importCalls!=1)
                    throw new InvalidOperationException("导入回调失败仍输出音符载荷");
                var partial=new List<byte>(Header(2));
                for(int i=0;i<2;i++){Put(partial,(uint)(i+1));Put(partial,1);partial.Add((byte)(0x50+i));}
                Put(partial,0);importCalls=0;importResult=2;rollbackCalls=0;
                if(Invoke(onEvent,hostPtr,partial.ToArray())!=null || importCalls!=2 || rollbackCalls!=1)
                    throw new InvalidOperationException("第二个音色导入失败后未回滚已成功的第一个音色");
                return "CrossDrag PASS 载荷边界、合法导入和多音色部分失败回滚均通过";
            }
            finally { Marshal.FreeHGlobal(hostPtr); }
        }
        finally { FreeLibrary(module); }
    }
}
'@
[CrossDragTest]::Run((Resolve-Path -LiteralPath $Module).Path)
