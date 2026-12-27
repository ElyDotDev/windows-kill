// Loaded by mxc.ps1, admin-protection.ps1 and container.ps1 (Add-Type, Windows PowerShell's C# 5). Before a send to a PID that came
// from a file or from another process, the drivers check here that it is this run's probe: its image is the probe's
// file and it started after the run began. The handle stays open from the check through the send, so the PID can't
// go to another process meanwhile. Query-limited access is enough, so the check also works where windows-kill is
// refused (an elevated target of a caller that isn't elevated).
using System;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;

public static class OwnProbe {
    const uint QueryLimited = 0x1000, Synchronize = 0x100000, Terminate = 0x1;

    [DllImport("kernel32.dll", SetLastError = true)] static extern IntPtr OpenProcess(uint access, bool inherit, int id);
    [DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    static extern bool QueryFullProcessImageNameW(IntPtr process, int flags, StringBuilder name, ref int size);
    [DllImport("kernel32.dll", SetLastError = true)]
    static extern bool GetProcessTimes(IntPtr process, out long created, out long exited, out long kernel, out long user);
    [DllImport("kernel32.dll")] static extern int WaitForSingleObject(IntPtr handle, int ms);
    [DllImport("kernel32.dll", SetLastError = true)] static extern bool GetExitCodeProcess(IntPtr process, out uint code);
    [DllImport("kernel32.dll", SetLastError = true)] static extern bool TerminateProcess(IntPtr process, uint code);
    [DllImport("kernel32.dll")] static extern bool CloseHandle(IntPtr handle);

    // Why a process with this image and start time is not this run's probe; null if it is. since: a FILETIME (UTC).
    public static string Check(string image, long created, string probe, long since) {
        if (!SamePath(image, probe)) { return "its program is " + (string.IsNullOrEmpty(image) ? "unknown" : image); }
        if (created < since) { return "it started before this run"; }
        return null;
    }

    static bool SamePath(string a, string b) {
        if (string.IsNullOrEmpty(a) || string.IsNullOrEmpty(b)) { return false; }
        try {
            // A bare file name (container.ps1): the image path of a process in a container is the container's.
            if (Path.GetFileName(b) == b) { return string.Equals(Path.GetFileName(a), b, StringComparison.OrdinalIgnoreCase); }
            return string.Equals(Path.GetFullPath(a), Path.GetFullPath(b), StringComparison.OrdinalIgnoreCase);
        } catch (ArgumentException) { // a path Windows wouldn't give: not the probe's
            return false;
        } catch (NotSupportedException) {
            return false;
        }
    }

    // A handle to the process if it is this run's probe, with terminate access where Windows grants it; otherwise
    // IntPtr.Zero, and why.
    public static IntPtr Open(int id, string probe, long since, out string why) {
        IntPtr process = OpenProcess(QueryLimited | Synchronize | Terminate, false, id);
        if (process == IntPtr.Zero) { process = OpenProcess(QueryLimited | Synchronize, false, id); }
        if (process == IntPtr.Zero) {
            why = "it can't be opened (error " + Marshal.GetLastWin32Error() + ")";
            return IntPtr.Zero;
        }
        var name = new StringBuilder(32768);
        int size = name.Capacity;
        long created, exited, kernel, user;
        string image = QueryFullProcessImageNameW(process, 0, name, ref size) ? name.ToString() : null;
        why = GetProcessTimes(process, out created, out exited, out kernel, out user)
            ? Check(image, created, probe, since) : "its start time can't be read";
        if (why == null) { return process; }
        CloseHandle(process);
        return IntPtr.Zero;
    }

    // Its exit code once it has exited, within ms; null if it still runs.
    public static long? ExitCode(IntPtr process, int ms) {
        uint code;
        if (WaitForSingleObject(process, ms) != 0 || !GetExitCodeProcess(process, out code)) { return null; }
        return code;
    }

    public static void Kill(IntPtr process) { TerminateProcess(process, 1); } // best effort: it may lack the right
    public static void Close(IntPtr process) { CloseHandle(process); }
}
