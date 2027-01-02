using System;
using System.Collections.Generic;
using System.ComponentModel;
using System.Diagnostics;
using System.Linq;
using System.Reflection;
using System.Runtime.InteropServices;
using Microsoft.Win32.SafeHandles;
using System.Runtime.Versioning;
using System.Threading;
using System.Threading.Tasks;

namespace WindowsKill;

/// <summary>What to send.</summary>
public enum Signal
{
    /// <summary>Ctrl+Break (CTRL_BREAK_EVENT).</summary>
    Break = 21,
    /// <summary>Ctrl+C (CTRL_C_EVENT).</summary>
    Int = 2,
    /// <summary>The console close event, as when the target's console window is closed; to the target only.</summary>
    Close = 0x101,
    /// <summary>The shutdown event (CTRL_SHUTDOWN_EVENT), as when Windows shuts down or a Windows container stops;
    /// to the target only. .NET apps on the Generic Host run their graceful stop on it (PosixSignal.SIGTERM).
    /// A program without a handler for it is ended. Added in 4.0.0-beta.14.</summary>
    Shutdown = 0x102,
    /// <summary>Ends the process at once (TerminateProcess), with no cleanup. Its children keep running.</summary>
    Kill = 9,
    /// <summary>Asks the program to close: WM_CLOSE to its windows, or the close event for a console program
    /// without one. It may refuse: the outcome is then <see cref="KillResult.Requested"/>.</summary>
    Term = 15,
}

/// <summary>Ways of delivering a signal. The default list is right for nearly everyone.</summary>
[Flags]
public enum Methods : uint
{
    /// <summary>Nothing was delivered (a skipped process of a tree).</summary>
    None = 0,
    /// <summary>A helper process attaches to the target's console and sends the event there.</summary>
    Helper = 0x01,
    /// <summary>The target's own Ctrl handler routine, started in it as a thread.</summary>
    Kernel32 = 0x02,
    /// <summary>WM_CLOSE to the target's windows (<see cref="Signal.Term"/>).</summary>
    Window = 0x10,
    /// <summary>TerminateProcess (<see cref="Signal.Kill"/>).</summary>
    Terminate = 0x20,
    /// <summary>The stop asked of the Service Control Manager. Only for results: that of
    /// <see cref="ProcessKiller.StopService"/> has it once the stop was asked for, a
    /// <see cref="WindowsKillException.Result"/> too. In <see cref="KillOptions.Methods"/> the library refuses it, with
    /// <see cref="KillStatus.InvalidArgument"/>. Added in 4.0.0-beta.22.</summary>
    Service = 0x40,
}

/// <summary>Why a call failed.</summary>
public enum KillStatus
{
    /// <summary>A bad PID, signal or option: nothing was sent.</summary>
    InvalidArgument = 1,
    /// <summary>No such process.</summary>
    NoSuchProcess = 2,
    /// <summary>Access denied.</summary>
    Permission = 3,
    /// <summary>The target has no console the console methods can reach.</summary>
    NotAttached = 4,
    /// <summary>Every enabled method failed before delivering; <see cref="WindowsKillException.Reason"/> says why.</summary>
    MethodUnavailable = 5,
    /// <summary>An unexpected Windows error (<see cref="WindowsKillException.Win32Error"/>), or a status this version
    /// doesn't know. The signal may have been sent: see <see cref="WindowsKillException"/>.</summary>
    System = 6,
    /// <summary>A search (<see cref="ProcessKiller.Find"/>) matched this process, one that started it, or PID 0 or 4;
    /// or a search, a send or a tree has a critical system process in it (see <see cref="KillOptions.AllowCritical"/>;
    /// since 4.0.0-beta.27). Nothing was found or sent. Added in 4.0.0-beta.24.</summary>
    ProtectedMatch = 10,
    /// <summary>A search can't tell who started this process (Git Bash), so a match could be one of them; nothing was
    /// found or sent (see <see cref="ProcessMatch.AllowUnknownAncestors"/>). Added in 4.0.0-beta.24.</summary>
    AncestorsUnknown = 11,
    /// <summary><see cref="ProcessKiller.KillMatching"/> found several processes and <see cref="ProcessMatch.All"/>
    /// isn't set; nothing was sent. Added in 4.0.0-beta.24.</summary>
    SeveralMatches = 12,
}

/// <summary>Why no method could deliver the signal. One this version doesn't know keeps the library's number.</summary>
public enum KillReason
{
    /// <summary>No reason given.</summary>
    None = 0,
    /// <summary>The signal or target isn't handled by any enabled method.</summary>
    NotSupported = 1,
    /// <summary>An opt-in is missing (<see cref="KillOptions.AllowConsoleWide"/>).</summary>
    FlagRequired = 2,
    /// <summary>A helper program is missing next to the library, or can't start.</summary>
    HelperMissing = 3,
    /// <summary>This process shares the target's console.</summary>
    SharedConsole = 4,
    /// <summary>The target has no top-level window to close.</summary>
    NoWindow = 5,
    /// <summary>A helper next to the library is from another version.</summary>
    HelperMismatch = 6,
    /// <summary>Other processes share the target's console (<see cref="KillOptions.AllowConsoleWide"/>).</summary>
    OthersOnConsole = 7,
    /// <summary>The Ctrl handler routine is not at the same address in the target.</summary>
    RoutineMismatch = 8,
    /// <summary><see cref="Signal.Term"/> found no window, and the target runs in another session (sent from a
    /// service, SSH or a scheduled task in session 0), whose windows can't be reached from this one. Added in
    /// 4.0.0-beta.23; before, <see cref="NoWindow"/>.</summary>
    OtherSession = 9,
}

/// <summary>How to send, and what to do after. The defaults send with the default methods and don't wait.</summary>
public sealed record KillOptions
{
    /// <summary>Wait up to this long for the process to exit; <see cref="KillResult.Exited"/> tells whether it
    /// did. Waits are on a handle held from before the signal, so a process given the same PID meanwhile is
    /// never mistaken for it.</summary>
    public TimeSpan? Wait { get; init; }

    /// <summary>If the process is still running this long after the signal, try to end it (TerminateProcess)
    /// through the handle held since before the signal, then (if that worked) wait at least 1 s more for it to
    /// exit. Forced tells whether ending it was accepted; Exited whether it then exited. Only once the signal
    /// was delivered. The wait defaults to this + 5 s and can't be less. Trees: counted from the end of the
    /// last send attempt; a skipped cmd.exe is never forced. Not with <see cref="Signal.Kill"/>.</summary>
    public TimeSpan? ForceAfter { get; init; }

    /// <summary>When the target can only be reached through its console, signal every process on that console,
    /// as Ctrl+C typed in it would. This process is never signaled. Not for trees.</summary>
    public bool AllowConsoleWide { get; init; }

    /// <summary><see cref="Signal.Term"/> to an app with no visible window (a tray app): ask it to close the way an
    /// installer does, with the end-session messages to its hidden windows. Without it, such an app gives
    /// <see cref="KillReason.FlagRequired"/>.</summary>
    public bool AllowEndSession { get; init; }

    /// <summary><see cref="Signal.Term"/> to a GUI program with no top-level window, only a message loop: post WM_QUIT to
    /// its threads, so the loop may end and it exit (wait to know). Never sent to a program with a top-level window (message-only windows don't count); a console program gets its close event instead. Without it,
    /// such a program gives <see cref="KillReason.NoWindow"/>. Added in 4.0.0-beta.15.</summary>
    public bool AllowThreadQuit { get; init; }

    /// <summary>Signal a critical system process too (csrss, wininit, services: its end crashes Windows). Without it, any
    /// signal to one, or to one whose criticality can't be read, is refused with <see cref="KillStatus.ProtectedMatch"/>,
    /// and so is a whole tree or search with one in it: nothing is sent. Added in 4.0.0-beta.27.</summary>
    public bool AllowCritical { get; init; }

    /// <summary><see cref="Signal.Int"/> only: if the process ignores Ctrl+C, send <see cref="Signal.Break"/> instead,
    /// in the same call; <see cref="KillResult.SentBreak"/> says so. A process without a Ctrl+Break handler is ended
    /// at once, with no cleanup, which is why it's opt-in.</summary>
    public bool BreakIfCtrlCIgnored { get; init; }

    /// <summary><see cref="Signal.Kill"/> and <see cref="ForceAfter"/> end the process with exit code 0xC000013A
    /// (STATUS_CONTROL_C_EXIT, as Ctrl+C does) instead of 1, so its parent sees it as interrupted. Added in
    /// 4.0.0-beta.14.</summary>
    public bool CtrlCExitCode { get; init; }

    /// <summary><see cref="Signal.Close"/> only: wait up to this long (at most an hour) for the close handler to
    /// return, then end the process if it's still running, as Windows does on a real console close. A positive time
    /// under 1 ms is 1 ms; zero throws <see cref="ArgumentOutOfRangeException"/>. With another signal, or for a tree,
    /// the call fails with <see cref="KillStatus.InvalidArgument"/>, and nothing is sent.</summary>
    public TimeSpan? CloseEndsProcess { get; init; }

    /// <summary>The delivery methods to try, in the library's order; null for the default.</summary>
    public Methods? Methods { get; init; }

    /// <summary>Write each delivery attempt to stderr, or give it to the function set with
    /// <see cref="ProcessKiller.SetTrace"/>.</summary>
    public bool Trace { get; init; }

    /// <summary>Trees only: signal the descendants, not the process itself. With none, the tree fails with
    /// <see cref="KillStatus.NoSuchProcess"/>, as for a missing process.</summary>
    public bool DescendantsOnly { get; init; }

    /// <summary>Trees only. A skipped cmd.exe asks "Terminate batch job (Y/N)?" when a child of it ends by
    /// Ctrl+C, and waits. true ends it then (watched for within the wait, or for 5 s without one). Not for an
    /// interactive cmd.exe, which it would close. Added in 4.0.0-beta.14.</summary>
    public bool EndBatchPrompt { get; init; }
}

/// <summary>What happened to a process the signal reached.</summary>
public sealed record KillResult
{
    /// <summary>The process.</summary>
    public int ProcessId { get; init; }

    /// <summary>How it was delivered; <see cref="Methods.None"/> for a skipped process of a tree.</summary>
    public Methods Method { get; init; }

    /// <summary>The request was posted (<see cref="Signal.Term"/>), but the program may still refuse it.</summary>
    public bool Requested { get; init; }

    /// <summary>With a wait: whether it exited within it. Null without a wait.</summary>
    public bool? Exited { get; init; }

    /// <summary>With <see cref="KillOptions.ForceAfter"/>: it was still running then, and ending it was accepted;
    /// <see cref="KillResult.Exited"/> tells whether it did.</summary>
    public bool Forced { get; init; }

    /// <summary>Another process joined the target's console during the send and may have received the signal too.</summary>
    public bool OthersMayHaveReceived { get; init; }

    /// <summary><see cref="Signal.Close"/> with <see cref="KillOptions.CloseEndsProcess"/>: it was still running
    /// after its handler and couldn't be ended.</summary>
    public bool ProcessNotEnded { get; init; }

    /// <summary><see cref="Signal.Int"/> sent, but the process ignores Ctrl+C (started in a new process group,
    /// or it turned Ctrl+C off), so nothing happens: <see cref="Signal.Break"/> reaches it. False when that couldn't
    /// be read.</summary>
    public bool CtrlCIgnored { get; init; }

    /// <summary><see cref="KillOptions.BreakIfCtrlCIgnored"/>: the process ignores Ctrl+C, so
    /// <see cref="Signal.Break"/> was sent instead.</summary>
    public bool SentBreak { get; init; }

    /// <summary>A console signal went to a GUI program: its own Ctrl handler ran if it set one up; if not, Windows
    /// ended it at once (exit code 0xC000013A), with no chance to save. <see cref="Signal.Term"/> asks it to close.
    /// Added in 4.0.0-beta.16.</summary>
    public bool GuiProgram { get; init; }
}

/// <summary>What a traced attempt came to (<see cref="TraceEvent.Outcome"/>). Added in 4.0.0-beta.22.</summary>
public enum TraceOutcome
{
    /// <summary>The signal was sent, or this attempt ended the process.</summary>
    Delivered = 0,
    /// <summary>The method doesn't apply here, or lacks what it needs; nothing was sent.</summary>
    NotAttempted = 1,
    /// <summary>It was tried and failed: nothing was sent, or it didn't end the process.</summary>
    Failed = 2,
    /// <summary>Asked for, but the target may still refuse (as <see cref="KillResult.Requested"/>).</summary>
    Requested = 3,
    /// <summary>A helper's outcome is unknown: the signal may have been sent.</summary>
    Unknown = 4,
}

/// <summary>One line of the debug trace (<see cref="KillOptions.Trace"/>), as the function given to
/// <see cref="ProcessKiller.SetTrace"/> gets it: an attempt with one method, a forced end, a cmd.exe ended at its
/// question, or a service stop. The C header's wk_trace_event says what each field holds for each. Added in
/// 4.0.0-beta.22.</summary>
public sealed record TraceEvent
{
    /// <summary>The process this attempt was for: in a tree, that entry's; for a service, its process, or 0 if it has
    /// none.</summary>
    public int ProcessId { get; init; }

    /// <summary>What this attempt was to send; null for a service stop, which sends none.</summary>
    public Signal? Signal { get; init; }

    /// <summary>The method: <see cref="Methods.Terminate"/> for a forced end, <see cref="Methods.Service"/> for a
    /// service stop.</summary>
    public Methods Method { get; init; }

    /// <summary>What the attempt came to.</summary>
    public TraceOutcome Outcome { get; init; }

    /// <summary>The attempt's own Windows error, 0 if none is known.</summary>
    public int Win32Error { get; init; }

    /// <summary>As <see cref="KillResult.OthersMayHaveReceived"/>, for this attempt alone.</summary>
    public bool OthersMayHaveReceived { get; init; }

    /// <summary>As <see cref="KillResult.ProcessNotEnded"/>, for this attempt alone.</summary>
    public bool ProcessNotEnded { get; init; }

    /// <summary>The line stderr would get, without its end. For people to read: its words can change in any
    /// release.</summary>
    public string Text { get; init; } = "";
}

/// <summary>What <see cref="ProcessKiller.Explain"/> says of one method.</summary>
public enum KillCheck
{
    /// <summary>Not enabled for this send, or the process couldn't be opened.</summary>
    NotTried = 0,
    /// <summary>Nothing seen would stop it.</summary>
    Passed = 1,
    /// <summary>The same, but only the attempt tells whether it works.</summary>
    Unsure = 2,
    /// <summary>It would not send: <see cref="MethodCheck.Reason"/> or <see cref="MethodCheck.Win32Error"/> says why.</summary>
    Refused = 3,
}

/// <summary>One method's check in a <see cref="KillExplanation"/>.</summary>
public sealed record MethodCheck
{
    /// <summary>What the check found.</summary>
    public KillCheck Check { get; init; }

    /// <summary><see cref="KillCheck.Refused"/>: why, unless <see cref="Win32Error"/> says it.</summary>
    public KillReason Reason { get; init; }

    /// <summary><see cref="KillCheck.Refused"/>: the Windows error, such as 5 (access denied); 0 if none.</summary>
    public int Win32Error { get; init; }
}

/// <summary>What <see cref="ProcessKiller.Kill(int, Signal, KillOptions?, CancellationToken)"/> would do with the same
/// arguments, as the library's wk_explain tells; nothing was sent. No promise: the process can change before a send.
/// Added in 4.0.0-beta.22.</summary>
public sealed record KillExplanation
{
    /// <summary>What the send would give, when it would succeed: the method that would go first, and
    /// <see cref="KillResult.Requested"/>, <see cref="KillResult.CtrlCIgnored"/>, <see cref="KillResult.SentBreak"/> and
    /// <see cref="KillResult.GuiProgram"/> as it would set them. That means only that nothing seen would stop it: look at
    /// that method's check, which is <see cref="KillCheck.Unsure"/> when only the attempt can tell. Null when the send
    /// would fail.</summary>
    public KillResult? Result { get; init; }

    /// <summary>What the send is known to throw; null if nothing seen would stop it.</summary>
    public WindowsKillException? Error { get; init; }

    /// <summary>What the process runs: IMAGE_FILE_MACHINE_AMD64 (0x8664), _I386 (0x14C), _ARM64 (0xAA64), ...;
    /// 0: unknown.</summary>
    public int Machine { get; init; }

    /// <summary>2: a GUI program; 3: a console program; 0: unknown.</summary>
    public int Subsystem { get; init; }

    /// <summary>Whether the process ignores Ctrl+C, whatever the signal; null: unknown.</summary>
    public bool? IgnoresCtrlC { get; init; }

    /// <summary>Null: not checked (always so in this version).</summary>
    public bool? OthersOnConsole { get; init; }

    /// <summary>The kernel32 method's check. The methods go in this order: kernel32, helper, window, terminate.</summary>
    public MethodCheck Kernel32 { get; init; } = new();

    /// <summary>The helper method's check.</summary>
    public MethodCheck Helper { get; init; } = new();

    /// <summary>The window method's check.</summary>
    public MethodCheck Window { get; init; } = new();

    /// <summary>The terminate method's check.</summary>
    public MethodCheck Terminate { get; init; } = new();
}

/// <summary>A signal that wasn't sent, or a tree that couldn't be listed. With <see cref="KillStatus.System"/> the signal
/// may have been sent all the same: the <see cref="Result"/>'s <see cref="KillResult.Method"/> is then the method whose
/// outcome is unknown (its helper timed out, say), and sending again could signal the process twice. With
/// <see cref="Methods.None"/> there, nothing was sent.</summary>
public sealed class WindowsKillException : Exception
{
    internal WindowsKillException(KillStatus status, int processId, KillReason reason, int win32Error, KillResult? result = null)
        : base(Describe(status, processId, reason, win32Error))
    {
        Status = status > 0 && Enum.IsDefined(status) ? status : KillStatus.System; // statuses newer than this version are System
        ProcessId = processId;
        Reason = reason;
        Win32Error = win32Error;
        Result = result;
    }

    /// <summary>Why it failed.</summary>
    public KillStatus Status { get; }

    /// <summary>The process, 0 if none.</summary>
    public int ProcessId { get; }

    /// <summary>Why no method could deliver it.</summary>
    public KillReason Reason { get; }

    /// <summary>The Windows error behind it, 0 if none.</summary>
    public int Win32Error { get; }

    /// <summary>What else is known about the process: for a stopped service whose status then couldn't be read,
    /// <see cref="KillResult.Forced"/> tells whether its process was ended; <see cref="KillResult.CtrlCIgnored"/> is set
    /// for a <see cref="Signal.Int"/> that failed too. Null for a tree that couldn't be listed, for
    /// <see cref="ProcessKiller.Exists"/>, and for a process .NET couldn't open. Added in 4.0.0-beta.21.</summary>
    public KillResult? Result { get; }

    private static string Describe(KillStatus status, int processId, KillReason reason, int win32Error)
    {
        var text = "windows-kill: " + Native.Text(Native.wk_status_string((int)status));
        if (processId != 0)
            text += $" (pid {processId})";
        if (reason != KillReason.None)
            text += ": " + Native.Text(Native.wk_reason_string((int)reason));
        if (win32Error != 0)
            text += $" (Windows error {win32Error})";
        return text;
    }
}

/// <summary>One process of a tree.</summary>
public sealed record KillTreeEntry
{
    /// <summary>The process.</summary>
    public int ProcessId { get; init; }

    /// <summary>A cmd.exe with children, not sent Ctrl+C or Ctrl+Break: given one, it would stop at "Terminate
    /// batch job (Y/N)?" and wait. It goes on when its children exit. Waited for, never forced at ForceAfter;
    /// but if a child of it ends by Ctrl+C it asks all the same, and with <see cref="KillOptions.EndBatchPrompt"/>
    /// is then ended (<see cref="KillResult.Forced"/>). Only Exited and Forced are meaningful.</summary>
    public bool Skipped { get; init; }

    /// <summary>The signal's outcome; null when there is an <see cref="Error"/>, which has its own.</summary>
    public KillResult? Result { get; init; }

    /// <summary>Why the signal wasn't sent to it, or may not have been.</summary>
    public WindowsKillException? Error { get; init; }
}

/// <summary>Thrown by <see cref="ProcessKiller.KillTree(int, Signal, KillOptions?, CancellationToken)"/> when the tree was
/// listed but not every process in it could be signaled, as <see cref="Process.Kill(bool)"/> throws an
/// <see cref="AggregateException"/> when not every process in the tree could be ended. <see cref="AggregateException.InnerExceptions"/>
/// holds each failed process's <see cref="WindowsKillException"/>, and one with <see cref="KillStatus.Permission"/> for the
/// descendants that couldn't be opened. <see cref="Result"/> is the whole tree's: the processes that did get the signal
/// got it. Added in 4.0.0-beta.16.</summary>
public sealed class KillTreeException : AggregateException
{
    internal KillTreeException(int processId, KillTreeResult result, IEnumerable<WindowsKillException> errors,
        string? message = null)
        : base(message ?? $"windows-kill: not every process in the tree of {processId} could be signaled.", errors)
    {
        Result = result;
    }

    /// <summary>Every process's outcome, as <see cref="ProcessKiller.KillTree(int, Signal, KillOptions?, CancellationToken)"/>
    /// would have returned it.</summary>
    public KillTreeResult Result { get; }
}

/// <summary>A tree's outcome.</summary>
public sealed record KillTreeResult
{
    /// <summary>Deepest process first, then the process itself, then children that a forced end found later.</summary>
    public IReadOnlyList<KillTreeEntry> Processes { get; init; } = Array.Empty<KillTreeEntry>();

    /// <summary>Descendants found but not openable by this process (an elevated one, say): not signaled.</summary>
    public int Unopened { get; init; }

    /// <summary>Every process got the signal (or was skipped, or had exited before its turn), none was left unopened, and
    /// with a wait, all exited. The library's rule.</summary>
    public bool Ok { get; internal init; }
}

/// <summary>What <see cref="ProcessKiller.Find"/> and <see cref="ProcessKiller.KillMatching"/> look for: processes by
/// what they run or do instead of by PID. Every property that is set must match, and at least one must be set. Case is
/// ignored, with no wildcards. Never found: this process, the processes that started it, PID 0 and PID 4, and critical
/// system processes without <see cref="AllowCritical"/>. Added in 4.0.0-beta.24.</summary>
public sealed record ProcessMatch
{
    /// <summary>The program's file name, exactly: "node.exe".</summary>
    public string? Name { get; init; }

    /// <summary>The program's full path, exactly.</summary>
    public string? Path { get; init; }

    /// <summary>A folder the program is in, at any depth: C:\App finds C:\App\bin\b.exe, not C:\App2\c.exe.</summary>
    public string? Directory { get; init; }

    /// <summary>Text the command line contains. This process and the ones that started it are skipped, not refused:
    /// the text is in their command lines too.</summary>
    public string? CommandLine { get; init; }

    /// <summary>A variable in its environment, its name compared as Windows does (case ignored; no = in it). Children
    /// inherit it, so a program started with MY_JOB=123 is found with what it started. This process and the ones that
    /// started it are skipped, as for <see cref="CommandLine"/>. A process whose environment can't be read (another
    /// user's, an elevated one) doesn't match. Needs a 64-bit process on 64-bit Windows: from a 32-bit one it is
    /// <see cref="KillStatus.System"/>. Added in 4.0.0-beta.24.</summary>
    public string? EnvName { get; init; }

    /// <summary>With <see cref="EnvName"/>: only where the variable has exactly this value (case counts).</summary>
    public string? EnvValue { get; init; }

    /// <summary>Listens on this TCP port (1 to 65535), IPv4 or IPv6; clients connected to it don't count. 0: any.</summary>
    public int Port { get; init; }

    /// <summary><see cref="ProcessKiller.KillMatching"/> signals every process that matches; without it, several are
    /// refused (<see cref="KillStatus.SeveralMatches"/>), as the command line's --all.</summary>
    public bool All { get; init; }

    /// <summary>Search even when who started this process can't be told (Git Bash; see
    /// <see cref="KillStatus.AncestorsUnknown"/>).</summary>
    public bool AllowUnknownAncestors { get; init; }

    /// <summary>Find critical system processes too (see <see cref="KillStatus.ProtectedMatch"/>). A send to one still
    /// needs <see cref="KillOptions.AllowCritical"/>, which is enough for <see cref="ProcessKiller.KillMatching"/>. Added
    /// in 4.0.0-beta.27.</summary>
    public bool AllowCritical { get; init; }
}

/// <summary>A process <see cref="ProcessKiller.Find"/> found, held: while <see cref="Handle"/> is open, its PID can't
/// go to another process. Dispose it when done. Added in 4.0.0-beta.24.</summary>
public sealed class MatchedProcess : IDisposable
{
    internal MatchedProcess(SafeProcessHandle handle)
    {
        Handle = handle;
        ProcessId = (int)Native.GetProcessId(handle);
    }

    /// <summary>The process.</summary>
    public int ProcessId { get; }

    /// <summary>Its handle, with PROCESS_QUERY_LIMITED_INFORMATION and SYNCHRONIZE, and PROCESS_TERMINATE where this
    /// process may end it.</summary>
    public SafeProcessHandle Handle { get; }

    /// <summary>Closes <see cref="Handle"/>.</summary>
    public void Dispose() => Handle.Dispose();
}

/// <summary>What <see cref="ProcessKiller.Find"/> found. Disposing it closes every handle. Added in
/// 4.0.0-beta.24.</summary>
public sealed class ProcessMatches : IDisposable
{
    internal ProcessMatches(IReadOnlyList<MatchedProcess> processes, int unopened)
    {
        Processes = processes;
        Unopened = unopened;
    }

    /// <summary>The processes that match, held.</summary>
    public IReadOnlyList<MatchedProcess> Processes { get; }

    /// <summary>Processes that match by name or port but that this process can't open (an elevated one, say).</summary>
    public int Unopened { get; }

    /// <summary>Closes every handle.</summary>
    public void Dispose()
    {
        foreach (var p in Processes)
            p.Dispose();
    }
}

/// <summary>Sends signals to Windows processes through windows_kill.dll.</summary>
[SupportedOSPlatform("windows")]
public static class ProcessKiller
{
    /// <summary>The library's version, as written in its header: "4.0.0-beta.27".</summary>
    public static string LibraryVersion => Native.Text(Native.wk_version_string());

    // Checked before the first send: another version's DLL would misread the structs.
    private static readonly Lazy<string?> VersionProblem = new(() => Mismatch(LibraryVersion,
        typeof(ProcessKiller).Assembly.GetCustomAttribute<AssemblyInformationalVersionAttribute>()?.InformationalVersion));

    internal static string? Mismatch(string found, string? package)
    {
        var expected = package?.Split('+')[0];
        return expected == null || found == expected
            ? null
            : $"windows-kill: windows_kill.dll is version {found}, but this package is {expected}; use the DLL that came with it.";
    }

    /// <summary>Sends <paramref name="signal"/> to process <paramref name="processId"/>, then (with
    /// <see cref="KillOptions.Wait"/> or <see cref="KillOptions.ForceAfter"/>) waits for it. A process still
    /// running after the wait is no error: <see cref="KillResult.Exited"/> is false. Cancelling ends the wait at
    /// once, and nothing is forced after it; a token already cancelled sends nothing. Wrong arguments are checked
    /// first, so they throw their own exception with such a token too.</summary>
    /// <exception cref="WindowsKillException">The signal wasn't sent; or, with
    /// <see cref="KillStatus.System"/>, may have been.</exception>
    /// <exception cref="ArgumentOutOfRangeException"><paramref name="processId"/> is negative, or a time is
    /// negative or too long, or <see cref="KillOptions.CloseEndsProcess"/> is zero.</exception>
    /// <exception cref="OperationCanceledException">The token was cancelled before anything was sent.</exception>
    public static KillResult Kill(int processId, Signal signal, KillOptions? options = null,
        CancellationToken cancellationToken = default)
    {
        ArgumentOutOfRangeException.ThrowIfNegative(processId);
        var (opts, wait) = Raw(signal, options);
        var r = new Native.ProcessResult { StructSize = (uint)Marshal.SizeOf<Native.ProcessResult>() };
        WithCancel(cancel => Native.wk_send_wait((uint)processId, (int)signal, ref opts, ref wait, cancel, ref r), cancellationToken);
        r.Pid = (uint)processId;
        return Result(r);
    }

    /// <summary>Whether process <paramref name="processId"/> exists, as POSIX kill(pid, 0) tells; nothing is sent.
    /// True also for a process this account may not open (another user's, or an elevated one). The answer can be
    /// out of date at once: the process may exit.</summary>
    /// <exception cref="WindowsKillException">A PID with either of its two low bits set, or the open failed
    /// otherwise.</exception>
    /// <exception cref="ArgumentOutOfRangeException"><paramref name="processId"/> is negative.</exception>
    public static bool Exists(int processId)
    {
        ArgumentOutOfRangeException.ThrowIfNegative(processId);
        ThrowIfVersionProblem();
        var r = new Native.Result { StructSize = (uint)Marshal.SizeOf<Native.Result>() };
        var status = Native.wk_process_exists((uint)processId, ref r);
        return status switch
        {
            Native.StatusOk or (int)KillStatus.Permission => true,
            (int)KillStatus.NoSuchProcess => false,
            _ => throw new WindowsKillException((KillStatus)status, processId, (KillReason)r.Reason, (int)r.Win32Error),
        };
    }

    /// <summary>What <see cref="Kill(int, Signal, KillOptions?, CancellationToken)"/> would do with the same arguments,
    /// and why; nothing is sent, no helper started and no process ended. The process is opened and read. A send that
    /// would fail is the answer (<see cref="KillExplanation.Error"/>), not an exception of this call. Options Kill would
    /// refuse are refused there too (<see cref="KillStatus.InvalidArgument"/>), <see cref="KillOptions.Wait"/>,
    /// <see cref="KillOptions.ForceAfter"/> and the tree options included (since 4.0.0-beta.24); otherwise those and
    /// <see cref="KillOptions.Trace"/> don't apply, as nothing is sent. Added in 4.0.0-beta.22.</summary>
    /// <exception cref="ArgumentOutOfRangeException"><paramref name="processId"/> is negative, or a time is negative or
    /// too long, or <see cref="KillOptions.CloseEndsProcess"/> is zero.</exception>
    public static KillExplanation Explain(int processId, Signal signal, KillOptions? options = null)
    {
        ArgumentOutOfRangeException.ThrowIfNegative(processId);
        var (opts, wait) = Raw(signal, options);
        ThrowIfVersionProblem();
        var e = new Native.Explanation { StructSize = (uint)Marshal.SizeOf<Native.Explanation>() };
        // Refused as Kill would refuse them (the library's wk_check_options), the wait and tree options included.
        var status = Native.wk_check_options((int)signal, ref opts, ref wait, Native.ForSend, IntPtr.Zero);
        if (status == Native.StatusOk)
            Native.wk_explain((uint)processId, (int)signal, ref opts, ref e);
        else
            (e.Status, e.IgnoresCtrlC, e.OthersOnConsole) = (status, -1, -1); // nothing looked at: unknown
        return Explained(e, processId);
    }

    private static MethodCheck Check(Native.MethodCheck c) =>
        new() { Check = (KillCheck)Math.Min(c.Check, (uint)KillCheck.Refused), Reason = (KillReason)c.Reason, Win32Error = (int)c.Win32Error };

    private static KillExplanation Explained(Native.Explanation e, int processId)
    {
        KillResult? result = null;
        WindowsKillException? error = null;
        try
        {
            result = Result(new Native.ProcessResult
            {
                Pid = (uint)processId,
                Status = e.Status,
                MethodUsed = e.Method,
                Win32Error = e.Win32Error,
                Reason = e.Reason,
                Notes = e.Notes,
                Exited = -1,
            });
        }
        catch (WindowsKillException failed)
        {
            error = failed;
        }
        return new KillExplanation
        {
            Result = result,
            Error = error,
            Machine = (int)e.Machine,
            Subsystem = (int)e.Subsystem,
            IgnoresCtrlC = e.IgnoresCtrlC < 0 ? null : e.IgnoresCtrlC != 0,
            OthersOnConsole = e.OthersOnConsole < 0 ? null : e.OthersOnConsole != 0,
            Kernel32 = Check(e.Kernel32),
            Helper = Check(e.Helper),
            Window = Check(e.Window),
            Terminate = Check(e.Terminate),
        };
    }

    /// <summary><see cref="Kill(int, Signal, KillOptions?, CancellationToken)"/> through the process's handle:
    /// while it is open, its PID can't go to another process. For a process this one didn't start, .NET opens the
    /// handle with full access; a process that refuses it is <see cref="KillStatus.Permission"/>, and one that has
    /// exited is <see cref="KillStatus.NoSuchProcess"/>. It opens it by its PID, now or when you read
    /// <see cref="Process.SafeHandle"/>: do that while the process runs, before its PID can be another's.</summary>
    /// <exception cref="InvalidOperationException"><paramref name="process"/> was never started, or is disposed.</exception>
    public static KillResult Kill(Process process, Signal signal, KillOptions? options = null,
        CancellationToken cancellationToken = default)
    {
        ArgumentNullException.ThrowIfNull(process);
        if (cancellationToken.IsCancellationRequested)
            return Kill(IdOf(process), signal, options, cancellationToken);
        _ = Raw(signal, options); // invalid options first, then the process, as everywhere
        return Kill(HandleOf(process), signal, options, cancellationToken);
    }

    private static KillResult Kill(Microsoft.Win32.SafeHandles.SafeProcessHandle handle, Signal signal, KillOptions? options,
        CancellationToken cancellationToken)
    {
        var (opts, wait) = Raw(signal, options);
        var r = new Native.ProcessResult { StructSize = (uint)Marshal.SizeOf<Native.ProcessResult>() };
        WithCancel(cancel => Native.wk_send_wait_handle(handle, (int)signal, ref opts, ref wait, cancel, ref r), cancellationToken);
        return Result(r);
    }

    /// <summary>Sends <paramref name="signal"/> to process <paramref name="processId"/> and all its descendants,
    /// the way the command line's --tree does: deepest first, each one alone, through handles held from before
    /// the first send. For <see cref="Signal.Int"/> and <see cref="Signal.Break"/> a cmd.exe with children is
    /// skipped (see <see cref="KillTreeEntry.Skipped"/>).</summary>
    /// <exception cref="WindowsKillException">The tree couldn't be listed; nothing was sent.</exception>
    /// <exception cref="KillTreeException">Not every process could be signaled (a process that exited before its turn
    /// counts as done); its <see cref="KillTreeException.Result"/> has every process's outcome. Processes that couldn't
    /// be opened add one <see cref="KillStatus.Permission"/> exception, with the root's ID; how many is
    /// <see cref="KillTreeResult.Unopened"/>. A process still running
    /// after the wait is no error, as for <see cref="Kill(int, Signal, KillOptions?, CancellationToken)"/>:
    /// <see cref="KillTreeResult.Ok"/> is false.</exception>
    /// <exception cref="ArgumentOutOfRangeException"><paramref name="processId"/> is negative.</exception>
    public static KillTreeResult KillTree(int processId, Signal signal, KillOptions? options = null,
        CancellationToken cancellationToken = default)
    {
        ArgumentOutOfRangeException.ThrowIfNegative(processId);
        return KillTree(processId, null, signal, options, cancellationToken);
    }

    // The tree of the handle's process, or, without one, of processId, which is also the ID the exceptions name.
    private static KillTreeResult KillTree(int processId, Microsoft.Win32.SafeHandles.SafeProcessHandle? handle, Signal signal,
        KillOptions? options, CancellationToken cancellationToken)
    {
        var (opts, wait) = Raw(signal, options);
        var t = new Native.TreeResult
        {
            StructSize = (uint)Marshal.SizeOf<Native.TreeResult>(),
            EntrySize = (uint)Marshal.SizeOf<Native.ProcessResult>(),
        };
        var entries = IntPtr.Zero;
        WithCancel(cancel => handle == null
            ? Native.wk_send_tree((uint)processId, (int)signal, ref opts, ref wait, cancel, out entries, ref t)
            : Native.wk_send_tree_handle(handle, (int)signal, ref opts, ref wait, cancel, out entries, ref t), cancellationToken);
        return TreeResult(entries, t, processId, null);
    }

    // The library's array (freed here) and result as a KillTreeResult, or the exceptions; processId is the one they name.
    private static KillTreeResult TreeResult(IntPtr entries, Native.TreeResult t, int processId, string? message)
    {
        var list = new List<Native.ProcessResult>();
        if (entries != IntPtr.Zero)
        {
            try
            {
                for (var i = 0; i < t.Count; i++)
                    list.Add(Marshal.PtrToStructure<Native.ProcessResult>(entries + i * (int)t.EntrySize));
            }
            finally
            {
                Native.wk_free_results(entries);
            }
        }
        if (t.Status != Native.StatusOk)
            throw new WindowsKillException((KillStatus)t.Status, processId, KillReason.None, (int)t.Win32Error);
        var processes = new List<KillTreeEntry>();
        foreach (var r in list)
        {
            if (r.Skipped != 0)
            {
                processes.Add(new KillTreeEntry { ProcessId = (int)r.Pid, Skipped = true, Result = new KillResult { ProcessId = (int)r.Pid, Exited = Exited(r), Forced = r.Forced != 0 } });
                continue;
            }
            try
            {
                processes.Add(new KillTreeEntry { ProcessId = (int)r.Pid, Result = Result(r) });
            }
            catch (WindowsKillException e)
            {
                processes.Add(new KillTreeEntry { ProcessId = (int)r.Pid, Error = e });
            }
        }
        var tree = new KillTreeResult { Processes = processes, Unopened = (int)t.Unopened, Ok = t.Ok != 0 };
        var errors = processes.Select(p => p.Error).OfType<WindowsKillException>()
            .Where(e => e.Status != KillStatus.NoSuchProcess).ToList(); // exited before its turn: done
        if (tree.Unopened != 0)
            errors.Add(new WindowsKillException(KillStatus.Permission, processId, KillReason.None, 0));
        if (errors.Count != 0)
            throw new KillTreeException(processId, tree, errors, message);
        return tree;
    }

    /// <summary>Stops a Windows service through the Service Control Manager, as <c>sc stop</c> does.
    /// <paramref name="name"/> is its service name, as <c>sc query</c> shows. <see cref="KillOptions.Wait"/> waits
    /// for it to stop (<see cref="KillResult.Exited"/>); a service that shares its process (svchost) stops without
    /// the process exiting. <see cref="KillOptions.ForceAfter"/> ends its process if it hasn't stopped by then,
    /// only for a service with a process of its own, and after a stop it didn't answer only if it reports that it is
    /// stopping. Of the other options only <see cref="KillOptions.CtrlCExitCode"/>
    /// and <see cref="KillOptions.Trace"/> apply. <see cref="KillResult.ProcessId"/> is the service's process.
    /// Usually needs administrator rights. Added in 4.0.0-beta.15.</summary>
    /// <exception cref="WindowsKillException">The stop wasn't sent; <see cref="KillStatus.NoSuchProcess"/> for a
    /// service that doesn't exist or isn't running. Or, with <see cref="KillStatus.System"/>, it may have been, and the
    /// service's status then couldn't be read.</exception>
    public static KillResult StopService(string name, KillOptions? options = null,
        CancellationToken cancellationToken = default)
    {
        ArgumentException.ThrowIfNullOrEmpty(name);
        if (name.Contains('\0'))
            throw new ArgumentException("must not contain a NUL", nameof(name));
        var (opts, wait) = Raw(Signal.Term, options);
        var r = new Native.ProcessResult { StructSize = (uint)Marshal.SizeOf<Native.ProcessResult>() };
        WithCancel(cancel => Native.wk_stop_service(name, ref opts, ref wait, cancel, ref r), cancellationToken);
        return Result(r);
    }

    /// <summary><see cref="StopService"/> on a thread of its own.</summary>
    public static Task<KillResult> StopServiceAsync(string name, KillOptions? options = null,
        CancellationToken cancellationToken = default) =>
        OnOwnThread(() => StopService(name, options, cancellationToken));

    /// <summary><see cref="KillTree(int, Signal, KillOptions?, CancellationToken)"/> for a process you started, through its
    /// handle: while that is open, its PID can't go to another process, also once it has exited. The children it left
    /// running are then signaled, and its own entry is <see cref="KillStatus.NoSuchProcess"/>. A process that exited before
    /// .NET opened a handle to it (one from <see cref="Process.GetProcessById(int)"/>, say) throws
    /// <see cref="WindowsKillException"/> with that status, and nothing is sent. But .NET opens it by its PID: if that is
    /// another process's by then, the signal goes to that one's tree. Read <see cref="Process.SafeHandle"/> while the
    /// process runs to rule that out, and to reach its children after it has exited. For a process this one didn't start,
    /// .NET opens the handle with full access: a process that refuses it throws <see cref="WindowsKillException"/> with
    /// <see cref="KillStatus.Permission"/>, and nothing is sent. A process on another machine
    /// throws <see cref="NotSupportedException"/>, as <see cref="Kill(Process, Signal, KillOptions?, CancellationToken)"/>
    /// does. Added in 4.0.0-beta.16.</summary>
    public static KillTreeResult KillTree(Process process, Signal signal, KillOptions? options = null,
        CancellationToken cancellationToken = default)
    {
        ArgumentNullException.ThrowIfNull(process);
        if (cancellationToken.IsCancellationRequested)
            return KillTree(IdOf(process), signal, options, cancellationToken);
        _ = Raw(signal, options); // invalid options first, then the process, as everywhere
        return KillTree(process.Id, TreeHandleOf(process), signal, options, cancellationToken);
    }

    /// <summary>The processes that match <paramref name="match"/>, held (see <see cref="MatchedProcess"/>). No match is an
    /// empty list. Added in 4.0.0-beta.24.</summary>
    /// <exception cref="WindowsKillException"><see cref="KillStatus.ProtectedMatch"/> or
    /// <see cref="KillStatus.AncestorsUnknown"/> when the search is refused, with nothing found;
    /// <see cref="KillStatus.InvalidArgument"/> for nothing set, an empty text or a port above 65535.</exception>
    /// <exception cref="ArgumentException">A text with a NUL in it.</exception>
    public static ProcessMatches Find(ProcessMatch match) => WithMatch(match, true, raw =>
    {
        var handles = new IntPtr[16];
        uint count, unopened;
        int status;
        for (var attempt = 0; ; attempt++)
        {
            status = Native.wk_open_matching(ref raw, handles, (uint)handles.Length, out count, out unopened);
            if (status != Native.StatusBufferTooSmall || attempt == 4)
                break;
            handles = new IntPtr[count + 16]; // the list may grow meanwhile
        }
        if (status != Native.StatusOk)
            throw new WindowsKillException((KillStatus)status, 0, KillReason.None, 0);
        var found = handles.Take((int)count).Select(h => new MatchedProcess(new SafeProcessHandle(h, true))).ToList();
        return new ProcessMatches(found, (int)unopened);
    });

    // use(the library's struct for match), its strings allocated for the call; all: WK_MATCH_ALL.
    private static T WithMatch<T>(ProcessMatch match, bool all, Func<Native.Match, T> use)
    {
        ArgumentNullException.ThrowIfNull(match);
        ArgumentOutOfRangeException.ThrowIfNegative(match.Port);
        foreach (var (text, name) in new[]
        {
            (match.Name, "Name"), (match.Path, "Path"), (match.Directory, "Directory"), (match.CommandLine, "CommandLine"),
            (match.EnvName, "EnvName"), (match.EnvValue, "EnvValue"),
        })
        {
            if (text != null && text.Contains('\0')) // C would read only up to it, and match more
                throw new ArgumentException("must not contain a NUL", $"{nameof(match)}.{name}");
        }
        ThrowIfVersionProblem(); // Find calls the library only here
        var texts = new[] { match.Name, match.Path, match.Directory, match.CommandLine, match.EnvName, match.EnvValue }
            .Select(t => t == null ? IntPtr.Zero : Marshal.StringToHGlobalUni(t)).ToArray();
        try
        {
            return use(new Native.Match
            {
                StructSize = (uint)Marshal.SizeOf<Native.Match>(),
                Flags = (all ? Native.MatchAll : 0) | (match.AllowUnknownAncestors ? Native.MatchAllowUnknownAncestors : 0) |
                        (match.AllowCritical ? Native.MatchAllowCritical : 0),
                Port = (uint)match.Port,
                Name = texts[0],
                Path = texts[1],
                Directory = texts[2],
                CommandLine = texts[3],
                EnvName = texts[4],
                EnvValue = texts[5],
            });
        }
        finally
        {
            foreach (var t in texts)
                Marshal.FreeHGlobal(t);
        }
    }

    /// <summary><see cref="Kill(int, Signal, KillOptions?, CancellationToken)"/> through the handle
    /// <see cref="Find"/> holds. Added in 4.0.0-beta.24.</summary>
    public static KillResult Kill(MatchedProcess process, Signal signal, KillOptions? options = null,
        CancellationToken cancellationToken = default)
    {
        ArgumentNullException.ThrowIfNull(process);
        return Kill(process.Handle, signal, options, cancellationToken);
    }

    /// <summary><see cref="KillTree(int, Signal, KillOptions?, CancellationToken)"/> through the handle
    /// <see cref="Find"/> holds. Added in 4.0.0-beta.24.</summary>
    public static KillTreeResult KillTree(MatchedProcess process, Signal signal, KillOptions? options = null,
        CancellationToken cancellationToken = default)
    {
        ArgumentNullException.ThrowIfNull(process);
        return KillTree(process.ProcessId, process.Handle, signal, options, cancellationToken);
    }

    /// <summary>Sends <paramref name="signal"/> to the processes that match <paramref name="match"/>, each through the
    /// handle the search holds, as <see cref="Kill(MatchedProcess, Signal, KillOptions?, CancellationToken)"/> does (the
    /// library's wk_send_matching; a wait and a force have one deadline for them all); one entry each in the result.
    /// Added in 4.0.0-beta.24.</summary>
    /// <exception cref="WindowsKillException">Nothing was sent: several matches without <see cref="ProcessMatch.All"/>
    /// (<see cref="KillStatus.SeveralMatches"/>, as the command line's --all); no match
    /// (<see cref="KillStatus.NoSuchProcess"/>, or <see cref="KillStatus.Permission"/> if some matched but couldn't be
    /// opened); or the search was refused, as for <see cref="Find"/>.</exception>
    /// <exception cref="KillTreeException">Not every process could be signaled, as for a tree.</exception>
    public static KillTreeResult KillMatching(ProcessMatch match, Signal signal, KillOptions? options = null,
        CancellationToken cancellationToken = default)
    {
        ArgumentNullException.ThrowIfNull(match);
        var (opts, wait) = Raw(signal, options); // then invalid options, as everywhere
        return WithMatch(match, match.All, raw =>
        {
            var t = new Native.TreeResult
            {
                StructSize = (uint)Marshal.SizeOf<Native.TreeResult>(),
                EntrySize = (uint)Marshal.SizeOf<Native.ProcessResult>(),
            };
            var entries = IntPtr.Zero;
            WithCancel(cancel => Native.wk_send_matching(ref raw, (int)signal, ref opts, ref wait, cancel, out entries,
                ref t), cancellationToken);
            return TreeResult(entries, t, 0, "windows-kill: not every matching process could be signaled.");
        });
    }

    /// <summary><see cref="Kill(int, Signal, KillOptions?, CancellationToken)"/> on a thread of its own.</summary>
    public static Task<KillResult> KillAsync(int processId, Signal signal, KillOptions? options = null,
        CancellationToken cancellationToken = default) =>
        OnOwnThread(() => Kill(processId, signal, options, cancellationToken));

    /// <summary><see cref="Kill(Process, Signal, KillOptions?, CancellationToken)"/> on a thread of its own. Don't
    /// dispose <paramref name="process"/> before the task completes: the send needs its handle. Added in
    /// 4.0.0-beta.22.</summary>
    public static Task<KillResult> KillAsync(Process process, Signal signal, KillOptions? options = null,
        CancellationToken cancellationToken = default)
    {
        ArgumentNullException.ThrowIfNull(process);
        if (cancellationToken.IsCancellationRequested)
            return KillAsync(IdOf(process), signal, options, cancellationToken);
        _ = Raw(signal, options); // invalid options first, then the process, as everywhere
        var handle = HandleOf(process); // read here, so a remote process throws at once
        return OnOwnThread(() => Kill(handle, signal, options, cancellationToken));
    }

    /// <summary><see cref="KillTree(int, Signal, KillOptions?, CancellationToken)"/> on a thread of its own.</summary>
    public static Task<KillTreeResult> KillTreeAsync(int processId, Signal signal, KillOptions? options = null,
        CancellationToken cancellationToken = default) =>
        OnOwnThread(() => KillTree(processId, signal, options, cancellationToken));

    /// <summary><see cref="KillTree(Process, Signal, KillOptions?, CancellationToken)"/> on a thread of its own. Don't
    /// dispose <paramref name="process"/> before the task completes: the send needs its handle. Added in
    /// 4.0.0-beta.16.</summary>
    public static Task<KillTreeResult> KillTreeAsync(Process process, Signal signal, KillOptions? options = null,
        CancellationToken cancellationToken = default)
    {
        ArgumentNullException.ThrowIfNull(process);
        if (cancellationToken.IsCancellationRequested)
            return KillTreeAsync(IdOf(process), signal, options, cancellationToken);
        _ = Raw(signal, options); // invalid options first, then the process, as everywhere
        var handle = TreeHandleOf(process); // read here, so a remote process throws at once
        var processId = process.Id;
        return OnOwnThread(() => KillTree(processId, handle, signal, options, cancellationToken));
    }

    private static volatile Action<TraceEvent>? _trace;
    private static readonly object TraceLock = new();

    /// <summary>Gives the debug trace's lines (<see cref="KillOptions.Trace"/>) to <paramref name="callback"/> instead
    /// of stderr, for a program that has no stderr to look at, such as a GUI program or a service; null goes back to
    /// stderr. There is one for the whole process: it replaces the one before. Added in 4.0.0-beta.22.
    /// <para>It runs on the thread that sends, before the call returns: the caller's, or for the async methods, the
    /// thread they run on. When several threads send, it runs on several at once. An exception from it is dropped: that
    /// line is lost, and the send goes on. It must not call this class (a traced send in it would call it again), and
    /// should return quickly: the send waits for it, so the next process of a tree gets its signal later. A send
    /// already running may still call the one before for a moment after this returns.</para></summary>
    /// <exception cref="InvalidOperationException">windows_kill.dll is another version than the package.</exception>
    public static void SetTrace(Action<TraceEvent>? callback)
    {
        ThrowIfVersionProblem();
        lock (TraceLock) // both together, or two calls at once could leave them apart
        {
            _trace = callback;
            Native.wk_set_trace(callback != null ? OnTracePointer : IntPtr.Zero, IntPtr.Zero);
        }
    }

    /// <summary>How long a send waits for a helper program to start and send the event, instead of 10 seconds: for a
    /// machine whose security software holds up new programs. Null goes back to 10 seconds. A helper that takes longer
    /// is ended, and the send fails with <see cref="KillStatus.System"/> (Win32Error 1460); no other method is tried, as
    /// the signal may have gone out. There is one for the whole process, for the sends that start after this returns.
    /// Added in 4.0.0-beta.24.</summary>
    /// <exception cref="ArgumentOutOfRangeException"><paramref name="timeout"/> is zero, negative or over an hour
    /// (3600000 ms); a positive time is rounded up to whole milliseconds.</exception>
    /// <exception cref="InvalidOperationException">windows_kill.dll is another version than the package.</exception>
    public static void SetHelperTimeout(TimeSpan? timeout)
    {
        var ms = timeout is { } t ? CloseEndMs(t, nameof(timeout)) : 0;
        ThrowIfVersionProblem();
        var status = Native.wk_set_helper_timeout(ms);
        if (status != Native.StatusOk) // not expected: the time was checked above
            throw new WindowsKillException((KillStatus)status, 0, KillReason.None, 0);
    }

    // What the library calls, kept for good: a send already under way may still call it after SetTrace(null).
    private static readonly Native.TraceFn OnTraceDelegate = OnTrace;
    private static readonly IntPtr OnTracePointer = Marshal.GetFunctionPointerForDelegate(OnTraceDelegate);

    // On the thread that sends. No exception may leave it: the library is in the middle of a send.
    private static void OnTrace(IntPtr traceEvent, IntPtr context)
    {
        var callback = _trace;
        if (callback == null)
            return; // taken away since this line began
        try
        {
            var e = Marshal.PtrToStructure<Native.TraceEvent>(traceEvent);
            callback(new TraceEvent
            {
                ProcessId = (int)e.Pid,
                Signal = e.Signal == 0 ? null : (Signal)e.Signal,
                Method = (Methods)e.Method,
                Outcome = (TraceOutcome)e.Outcome,
                Win32Error = (int)e.Win32Error,
                OthersMayHaveReceived = (e.Notes & Native.NoteOthersMayHaveReceived) != 0,
                ProcessNotEnded = (e.Notes & Native.NoteProcessNotEnded) != 0,
                Text = Marshal.PtrToStringUTF8(e.Text) ?? "",
            });
        }
        catch (Exception)
        {
            // dropped, as SetTrace says
        }
    }

    private static void ThrowIfVersionProblem()
    {
        if (VersionProblem.Value is { } problem)
            throw new InvalidOperationException(problem);
    }

    // The task doesn't get the token: cancelled, it would end without a call, and the library checks the arguments before
    // the cancel. Async, so an OperationCanceledException makes the task a cancelled one, not a failed one.
    private static async Task<T> OnOwnThread<T>(Func<T> call) =>
        await Task.Factory.StartNew(call, CancellationToken.None, TaskCreationOptions.LongRunning, TaskScheduler.Default)
            .ConfigureAwait(false);

    // send returns the call's status. Throws OperationCanceledException if the token was cancelled before anything was sent.
    // With a token cancelled already, send runs all the same: the library checks the arguments, then sees the cancel.
    private static void WithCancel(Func<IntPtr, int> send, CancellationToken token)
    {
        ThrowIfVersionProblem();
        if (!token.CanBeCanceled)
        {
            send(IntPtr.Zero);
            return;
        }
        var cancel = Native.wk_cancel_create();
        if (cancel == IntPtr.Zero)
            throw new Win32Exception();
        try
        {
            // Cancelled already: Register sets it here, before the send. Disposing the registration waits for a
            // wk_cancel_set under way, so it is freed after.
            using (token.Register(() => Native.wk_cancel_set(cancel)))
            {
                if (send(cancel) == Native.StatusCancelled)
                    token.ThrowIfCancellationRequested();
            }
        }
        finally
        {
            Native.wk_cancel_free(cancel);
        }
    }

    // For a call whose token is cancelled already, which goes by ID: the library then checks the arguments and looks at no
    // process, so .NET needn't open one either. A Process that has no ID gets one that no process has.
    private static int IdOf(Process process)
    {
        try
        {
            return process.Id;
        }
        catch (InvalidOperationException)
        {
            return 0x7FFFFFFC;
        }
    }

    // .NET opens a process it didn't start with full access: one that refuses it is a permission error, as by PID.
    private static Microsoft.Win32.SafeHandles.SafeProcessHandle HandleOf(Process process)
    {
        try
        {
            return process.SafeHandle;
        }
        catch (Win32Exception e) when (e.NativeErrorCode == 5) // ERROR_ACCESS_DENIED
        {
            throw new WindowsKillException(KillStatus.Permission, process.Id, KillReason.None, 5);
        }
        catch (InvalidOperationException) // it has exited, and .NET held no handle; never by ID, now maybe another's
        {
            // For a Process that was never started, Id throws the same InvalidOperationException.
            throw new WindowsKillException(KillStatus.NoSuchProcess, process.Id, KillReason.None, 0);
        }
    }

    // Null for this process, which then goes by its ID, its own while it runs: the library refuses a handle to it, as that
    // may be a failed call's INVALID_HANDLE_VALUE, but a Process leaves no doubt.
    private static Microsoft.Win32.SafeHandles.SafeProcessHandle? TreeHandleOf(Process process)
    {
        var handle = HandleOf(process); // first: a process on another machine, whose ID may be the same, throws
        return process.Id == Environment.ProcessId ? null : handle;
    }

    // Whole milliseconds, rounded up as the other packages do, so a positive time is never 0.
    private static uint Ms(TimeSpan t, uint max, string name)
    {
        var ms = t.Ticks / TimeSpan.TicksPerMillisecond + (t.Ticks % TimeSpan.TicksPerMillisecond > 0 ? 1 : 0);
        if (t < TimeSpan.Zero || ms > max)
            throw new ArgumentOutOfRangeException(name, t, $"must be 0 to {max} ms");
        return (uint)ms;
    }

    // Zero would mean "don't end it" to the library, which the caller says by leaving the option out.
    private static uint CloseEndMs(TimeSpan t, string name) => t == TimeSpan.Zero
        ? throw new ArgumentOutOfRangeException(name, t, $"must be above 0, up to {Native.CloseEndMsMax} ms")
        : Ms(t, Native.CloseEndMsMax, name);

    private static (Native.Options, Native.WaitOptions) Raw(Signal signal, KillOptions? o)
    {
        o ??= new KillOptions();
        var opts = new Native.Options
        {
            StructSize = (uint)Marshal.SizeOf<Native.Options>(),
            Methods = o.Methods is { } m ? (uint)m : Native.MethodDefault,
            Flags = (o.Trace ? Native.FlagDebugTrace : 0) | (o.AllowConsoleWide ? Native.FlagAllowConsoleWide : 0) |
                    (o.AllowEndSession ? Native.FlagAllowEndSession : 0) |
                    (o.AllowThreadQuit ? Native.FlagAllowThreadQuit : 0) |
                    (o.AllowCritical ? Native.FlagAllowCritical : 0) |
                    (o.BreakIfCtrlCIgnored ? Native.FlagBreakIfCtrlCIgnored : 0) |
                    (o.CtrlCExitCode ? Native.FlagCtrlCExitCode : 0) |
                    (signal == Signal.Kill ? Native.FlagAllowTerminate : 0), // naming Signal.Kill is the opt-in
            CloseEndMs = o.CloseEndsProcess is { } c ? CloseEndMs(c, nameof(KillOptions.CloseEndsProcess)) : 0,
        };
        var wait = new Native.WaitOptions
        {
            StructSize = (uint)Marshal.SizeOf<Native.WaitOptions>(),
            WaitMs = o.Wait is { } w ? Ms(w, Native.MaxWait, nameof(o.Wait)) : Native.NoWait,
            ForceAfterMs = o.ForceAfter is { } f ? Ms(f, Native.MaxWait, nameof(o.ForceAfter)) : Native.NoWait,
            TreeFlags = (o.DescendantsOnly ? Native.TreeDescendantsOnly : 0) | (o.EndBatchPrompt ? Native.TreeEndBatchPrompt : 0),
        };
        return (opts, wait);
    }

    private static bool? Exited(Native.ProcessResult r) => r.Exited < 0 ? null : r.Exited == 1;

    private static KillResult Result(Native.ProcessResult r)
    {
        var result = new KillResult
        {
            ProcessId = (int)r.Pid,
            Method = (Methods)r.MethodUsed,
            Requested = r.Status == Native.StatusRequested,
            Exited = Exited(r),
            Forced = r.Forced != 0,
            OthersMayHaveReceived = (r.Notes & Native.NoteOthersMayHaveReceived) != 0,
            ProcessNotEnded = (r.Notes & Native.NoteProcessNotEnded) != 0,
            CtrlCIgnored = (r.Notes & Native.NoteCtrlCIgnored) != 0,
            SentBreak = (r.Notes & Native.NoteSentBreak) != 0,
            GuiProgram = (r.Notes & Native.NoteGuiProgram) != 0,
        };
        if (r.Status != Native.StatusOk && r.Status != Native.StatusRequested)
            throw new WindowsKillException((KillStatus)r.Status, (int)r.Pid, (KillReason)r.Reason, (int)r.Win32Error, result);
        return result;
    }
}
