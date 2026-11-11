param([int]$ProcessId, [int[]]$ThreadIds)
$ErrorActionPreference = 'Stop'
Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
using System.Text;
public static class RemoeNativeStack {
 [DllImport("kernel32.dll",SetLastError=true)] static extern IntPtr OpenProcess(uint access,bool inherit,int pid);
 [DllImport("kernel32.dll",SetLastError=true)] static extern IntPtr OpenThread(uint access,bool inherit,int tid);
 [DllImport("kernel32.dll",SetLastError=true)] static extern uint SuspendThread(IntPtr thread);
 [DllImport("kernel32.dll",SetLastError=true)] static extern uint ResumeThread(IntPtr thread);
 [DllImport("kernel32.dll",SetLastError=true)] static extern bool GetThreadContext(IntPtr thread,IntPtr context);
 [DllImport("kernel32.dll")] static extern bool CloseHandle(IntPtr handle);
 [DllImport("dbghelp.dll",SetLastError=true,CharSet=CharSet.Ansi)] static extern bool SymInitialize(IntPtr process,string path,bool invade);
 [DllImport("dbghelp.dll")] static extern bool SymCleanup(IntPtr process);
 [DllImport("dbghelp.dll")] static extern uint SymSetOptions(uint options);
 [DllImport("dbghelp.dll")] static extern IntPtr SymFunctionTableAccess64(IntPtr process,ulong address);
 [DllImport("dbghelp.dll")] static extern ulong SymGetModuleBase64(IntPtr process,ulong address);
 [UnmanagedFunctionPointer(CallingConvention.Winapi)] delegate IntPtr FunctionTable(IntPtr process,ulong address);
 [UnmanagedFunctionPointer(CallingConvention.Winapi)] delegate ulong ModuleBase(IntPtr process,ulong address);
 [DllImport("dbghelp.dll",SetLastError=true)] static extern bool StackWalk64(uint machine,IntPtr process,IntPtr thread,IntPtr frame,IntPtr context,IntPtr read,FunctionTable table,ModuleBase module,IntPtr translate);
 [DllImport("dbghelp.dll",SetLastError=true,CharSet=CharSet.Ansi)] static extern bool SymFromAddr(IntPtr process,ulong address,out ulong displacement,IntPtr info);
 static FunctionTable tableCallback=SymFunctionTableAccess64;
 static ModuleBase moduleCallback=SymGetModuleBase64;
 static string Symbol(IntPtr process,ulong address) {
  IntPtr info=Marshal.AllocHGlobal(1200);try{Marshal.Copy(new byte[1200],0,info,1200);Marshal.WriteInt32(info,88);Marshal.WriteInt32(info,80,1000);ulong displacement;
   if(SymFromAddr(process,address,out displacement,info))return Marshal.PtrToStringAnsi(IntPtr.Add(info,84),Marshal.ReadInt32(info,76))+"+0x"+displacement.ToString("x");
   return "module@0x"+SymGetModuleBase64(process,address).ToString("x");
  }finally{Marshal.FreeHGlobal(info);}
 }
 public static string Inspect(int pid,int[] tids) {
  var output=new StringBuilder(); IntPtr process=OpenProcess(0x410,false,pid);if(process==IntPtr.Zero)return "OpenProcess failed "+Marshal.GetLastWin32Error();
  try{SymSetOptions(0x2|0x4|0x200|0x80000);if(!SymInitialize(process,@"C:\__remoe_local_symbols_only__",true))return "SymInitialize failed "+Marshal.GetLastWin32Error();
   try{foreach(int tid in tids){output.AppendLine("Thread "+tid);IntPtr thread=OpenThread(0x4a,false,tid);if(thread==IntPtr.Zero){output.AppendLine("OpenThread failed "+Marshal.GetLastWin32Error());continue;}
    IntPtr raw=Marshal.AllocHGlobal(1300),frame=Marshal.AllocHGlobal(4096);bool suspended=false;
    try{var context=new IntPtr((raw.ToInt64()+15)&~15L);Marshal.Copy(new byte[1232],0,context,1232);Marshal.Copy(new byte[4096],0,frame,4096);Marshal.WriteInt32(context,48,0x10000b);
     if(SuspendThread(thread)==0xffffffff){output.AppendLine("SuspendThread failed "+Marshal.GetLastWin32Error());continue;}suspended=true;
     if(!GetThreadContext(thread,context)){output.AppendLine("GetThreadContext failed "+Marshal.GetLastWin32Error());continue;}
     Marshal.WriteInt64(frame,0,Marshal.ReadInt64(context,248));Marshal.WriteInt32(frame,12,3);
     Marshal.WriteInt64(frame,32,Marshal.ReadInt64(context,160));Marshal.WriteInt32(frame,44,3);
     Marshal.WriteInt64(frame,48,Marshal.ReadInt64(context,152));Marshal.WriteInt32(frame,60,3);
     for(int i=0;i<30;i++){if(!StackWalk64(0x8664,process,thread,frame,context,IntPtr.Zero,tableCallback,moduleCallback,IntPtr.Zero))break;ulong pc=(ulong)Marshal.ReadInt64(frame);if(pc==0)break;output.AppendLine("  0x"+pc.ToString("x")+" "+Symbol(process,pc));}
    }finally{if(suspended)ResumeThread(thread);Marshal.FreeHGlobal(frame);Marshal.FreeHGlobal(raw);CloseHandle(thread);}
   }}finally{SymCleanup(process);}
  }finally{CloseHandle(process);}return output.ToString();
 }
}
'@
[RemoeNativeStack]::Inspect($ProcessId,$ThreadIds)
