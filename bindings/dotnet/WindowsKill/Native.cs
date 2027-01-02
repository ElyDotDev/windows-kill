using System;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using Microsoft.Win32.SafeHandles;

// windows_kill.dll from the package (or this assembly's folder), the app's folder or System32: never the current
// folder, PATH or a folder the host added with AddDllDirectory (SafeDirectories would include those).
[assembly: DefaultDllImportSearchPaths(
    DllImportSearchPath.AssemblyDirectory | DllImportSearchPath.ApplicationDirectory | DllImportSearchPath.System32
)]

namespace WindowsKill;

/// <summary>The C API (include/windows_kill.h). Every function is __cdecl (WK_CALL).</summary>
internal static partial class Native
{
    private const string Library = "windows_kill";

    internal const uint MethodDefault = 0x80000000;
    internal const uint FlagDebugTrace = 0x01;
    internal const uint FlagAllowTerminate = 0x08;
    internal const uint FlagAllowConsoleWide = 0x10;
    internal const uint FlagAllowEndSession = 0x20;
    internal const uint FlagBreakIfCtrlCIgnored = 0x40;
    internal const uint FlagCtrlCExitCode = 0x80;
    internal const uint FlagAllowThreadQuit = 0x100;
    internal const uint FlagAllowCritical = 0x200;
    internal const uint NoteOthersMayHaveReceived = 0x01;
    internal const uint NoteProcessNotEnded = 0x02;
    internal const uint NoteCtrlCIgnored = 0x04;
    internal const uint NoteSentBreak = 0x08;
    internal const uint NoteGuiProgram = 0x10;
    internal const uint NoWait = 0xFFFFFFFF;
    internal const uint MaxWait = 0xFFFFFFFE;
    internal const uint TreeDescendantsOnly = 0x01;
    internal const uint TreeEndBatchPrompt = 0x02;
    internal const uint CloseEndMsMax = 3600000;
    internal const int StatusOk = 0;
    internal const int StatusRequested = 7;
    internal const int StatusBufferTooSmall = 8;
    internal const int StatusCancelled = 9;
    internal const uint MatchAllowUnknownAncestors = 0x01;
    internal const uint MatchAll = 0x02;
    internal const uint MatchAllowCritical = 0x04;

    [StructLayout(LayoutKind.Sequential)]
    internal struct Match
    {
        public uint StructSize, Flags, Port;
        public IntPtr Name, Path, Directory, CommandLine; // UTF-16, NUL-terminated; zero for "any"
        public IntPtr EnvName, EnvValue; // added in 4.0.0-beta.24, as part of the 4.0 layout
    }

    [LibraryImport(Library)]
    [UnmanagedCallConv(CallConvs = new[] { typeof(CallConvCdecl) })]
    internal static partial int wk_open_matching(ref Match match, [Out] IntPtr[] handles, uint capacity, out uint count,
        out uint unopened);

    [LibraryImport(Library)]
    [UnmanagedCallConv(CallConvs = new[] { typeof(CallConvCdecl) })]
    internal static partial int wk_send_matching(ref Match match, int sig, ref Options opts, ref WaitOptions wait,
        IntPtr cancel, out IntPtr entries, ref TreeResult result);

    [LibraryImport("kernel32")]
    internal static partial uint GetProcessId(SafeProcessHandle process);

    [StructLayout(LayoutKind.Sequential)]
    internal struct Options
    {
        public uint StructSize, Methods, Flags, CloseEndMs;
    }

    [StructLayout(LayoutKind.Sequential)]
    internal struct WaitOptions
    {
        public uint StructSize, WaitMs, ForceAfterMs, TreeFlags;
    }

    [StructLayout(LayoutKind.Sequential)]
    internal struct ProcessResult
    {
        public uint StructSize, Pid;
        public int Status;
        public uint MethodUsed, Win32Error;
        public int Reason;
        public uint Notes;
        public int Exited;
        public uint Forced, Skipped;
    }

    [StructLayout(LayoutKind.Sequential)]
    internal struct Result
    {
        public uint StructSize;
        public int Status;
        public uint MethodUsed, Win32Error;
        public int Reason;
        public uint Notes;
    }

    [StructLayout(LayoutKind.Sequential)]
    internal struct TreeResult
    {
        public uint StructSize;
        public int Status;
        public uint Win32Error, Count, Unopened, EntrySize;
        public uint Ok; // 4.0.0-beta.24
    }

    [LibraryImport(Library)]
    [UnmanagedCallConv(CallConvs = new[] { typeof(CallConvCdecl) })]
    internal static partial int wk_send_wait(uint pid, int sig, ref Options opts, ref WaitOptions wait, IntPtr cancel,
        ref ProcessResult result);

    [LibraryImport(Library, StringMarshalling = StringMarshalling.Utf16)]
    [UnmanagedCallConv(CallConvs = new[] { typeof(CallConvCdecl) })]
    internal static partial int wk_stop_service(string name, ref Options opts,
        ref WaitOptions wait, IntPtr cancel, ref ProcessResult result);

    [LibraryImport(Library)]
    [UnmanagedCallConv(CallConvs = new[] { typeof(CallConvCdecl) })]
    internal static partial int wk_send_wait_handle(SafeProcessHandle process, int sig, ref Options opts, ref WaitOptions wait,
        IntPtr cancel, ref ProcessResult result);

    [LibraryImport(Library)]
    [UnmanagedCallConv(CallConvs = new[] { typeof(CallConvCdecl) })]
    internal static partial int wk_send_tree(uint pid, int sig, ref Options opts, ref WaitOptions wait, IntPtr cancel,
        out IntPtr entries, ref TreeResult result);

    [LibraryImport(Library)]
    [UnmanagedCallConv(CallConvs = new[] { typeof(CallConvCdecl) })]
    internal static partial int wk_send_tree_handle(SafeProcessHandle process, int sig, ref Options opts, ref WaitOptions wait,
        IntPtr cancel, out IntPtr entries, ref TreeResult result);

    [LibraryImport(Library)]
    [UnmanagedCallConv(CallConvs = new[] { typeof(CallConvCdecl) })]
    internal static partial int wk_process_exists(uint pid, ref Result result);

    [StructLayout(LayoutKind.Sequential)]
    internal struct MethodCheck
    {
        public uint Check;
        public int Reason;
        public uint Win32Error;
    }

    [StructLayout(LayoutKind.Sequential)]
    internal struct Explanation
    {
        public uint StructSize;
        public int Status;
        public uint Method, Win32Error;
        public int Reason;
        public uint Notes, Machine, Subsystem;
        public int IgnoresCtrlC, OthersOnConsole;
        public MethodCheck Kernel32, Helper, Window, Terminate;
    }

    [LibraryImport(Library)]
    [UnmanagedCallConv(CallConvs = new[] { typeof(CallConvCdecl) })]
    internal static partial int wk_explain(uint pid, int sig, ref Options opts, ref Explanation explanation);

    // Added in 4.0.0-beta.24. check: a wk_option_check; only IntPtr.Zero is passed, for the status alone.
    internal const uint ForSend = 0;

    [LibraryImport(Library)]
    [UnmanagedCallConv(CallConvs = new[] { typeof(CallConvCdecl) })]
    internal static partial int wk_check_options(int sig, ref Options opts, ref WaitOptions wait, uint call, IntPtr check);

    [LibraryImport(Library)]
    [UnmanagedCallConv(CallConvs = new[] { typeof(CallConvCdecl) })]
    internal static partial void wk_free_results(IntPtr entries);

    [LibraryImport(Library, SetLastError = true)]
    [UnmanagedCallConv(CallConvs = new[] { typeof(CallConvCdecl) })]
    internal static partial IntPtr wk_cancel_create();

    [LibraryImport(Library)]
    [UnmanagedCallConv(CallConvs = new[] { typeof(CallConvCdecl) })]
    internal static partial void wk_cancel_set(IntPtr cancel);

    [LibraryImport(Library)]
    [UnmanagedCallConv(CallConvs = new[] { typeof(CallConvCdecl) })]
    internal static partial void wk_cancel_free(IntPtr cancel);

    [LibraryImport(Library)]
    [UnmanagedCallConv(CallConvs = new[] { typeof(CallConvCdecl) })]
    internal static partial IntPtr wk_version_string();

    [LibraryImport(Library)]
    [UnmanagedCallConv(CallConvs = new[] { typeof(CallConvCdecl) })]
    internal static partial IntPtr wk_status_string(int status);

    [LibraryImport(Library)]
    [UnmanagedCallConv(CallConvs = new[] { typeof(CallConvCdecl) })]
    internal static partial IntPtr wk_reason_string(int reason);

    [StructLayout(LayoutKind.Sequential)]
    internal struct TraceEvent
    {
        public uint StructSize, Pid;
        public int Signal;
        public uint Method;
        public int Outcome;
        public uint Win32Error, Notes;
        public IntPtr Text;
    }

    /// <summary>wk_trace_fn.</summary>
    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    internal delegate void TraceFn(IntPtr traceEvent, IntPtr context);

    [LibraryImport(Library)]
    [UnmanagedCallConv(CallConvs = new[] { typeof(CallConvCdecl) })]
    internal static partial void wk_set_trace(IntPtr fn, IntPtr context);

    [LibraryImport(Library)]
    [UnmanagedCallConv(CallConvs = new[] { typeof(CallConvCdecl) })]
    internal static partial int wk_set_helper_timeout(uint ms);

    internal static string Text(IntPtr s) => Marshal.PtrToStringAnsi(s) ?? "";
}
