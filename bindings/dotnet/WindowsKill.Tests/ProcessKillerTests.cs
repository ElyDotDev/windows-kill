using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Reflection;
using System.Runtime.InteropServices;
using System.Text.RegularExpressions;
using System.Threading;
using Xunit;

namespace WindowsKill.Tests;

// Real processes: ping in a console of its own. It exits on Ctrl+C; on Ctrl+Break it prints its statistics
// and goes on, which makes it a process that ignores the signal.
public sealed class ProcessKillerTests : IDisposable
{
    private readonly List<Process> _started = new();

    // In a console of its own, without a window.
    private Process Start(string file, string arguments)
    {
        var p = Process.Start(new ProcessStartInfo(file, arguments) { UseShellExecute = false, CreateNoWindow = true, RedirectStandardOutput = true })!;
        _started.Add(p);
        return p;
    }

    // ping, or a cmd that runs it, returned once ping printed its first reply: it sets its Ctrl handler after its
    // header, the first line that isn't empty, and before that reply.
    private Process StartPing(string file, string arguments)
    {
        var p = Start(file, arguments);
        for (int texts = 0; texts < 2;)
        {
            var line = p.StandardOutput.ReadLineAsync();
            Assert.True(line.Wait(30000), $"ping printed {texts} of 2 lines, and nothing more within 30 s");
            Assert.True(line.Result != null, $"{file} ended before ping printed a reply");
            if (line.Result != "")
                texts++;
        }
        return p;
    }

    private Process Ping() => StartPing("ping", "-n 30 127.0.0.1");

    private Process CmdWithPing() => StartPing("cmd", "/d /c ping -n 30 127.0.0.1");

    // Searches look only for a token these processes' command lines hold, never for a common program.
    [Fact]
    public void FindAndKillMatchingReachOnlyTheProcessesStartedHere()
    {
        var token = $"wk-match-{Environment.ProcessId}-{Guid.NewGuid():N}";
        var started = new[] { Start("cmd", $"/d /c ping -n 30 127.0.0.1 >nul & rem {token}"), Start("cmd", $"/d /c ping -n 30 127.0.0.1 >nul & rem {token}") };
        var ids = new[] { started[0].Id, started[1].Id };
        Array.Sort(ids);
        var match = new ProcessMatch { CommandLine = token };
        using (var found = ProcessKiller.Find(match))
        {
            var foundIds = found.Processes.Select(p => p.ProcessId).Order().ToArray();
            Assert.Equal(ids, foundIds);
        }

        var refused = Assert.Throws<WindowsKillException>(() => ProcessKiller.KillMatching(match, Signal.Kill));
        Assert.Equal(KillStatus.SeveralMatches, refused.Status);
        Assert.All(ids, id => Assert.True(ProcessKiller.Exists(id))); // nothing was sent

        var killed = ProcessKiller.KillMatching(match with { All = true }, Signal.Kill, new KillOptions { Wait = TimeSpan.FromSeconds(10) });
        Assert.True(killed.Ok);
        Assert.Equal(ids, killed.Processes.Select(p => p.ProcessId).Order().ToArray());
        using (var none = ProcessKiller.Find(match))
            Assert.Empty(none.Processes);
        var missing = Assert.Throws<WindowsKillException>(() => ProcessKiller.KillMatching(match, Signal.Kill));
        Assert.Equal(KillStatus.NoSuchProcess, missing.Status);
    }

    // A ping with a reply timeout of its own, which changes nothing here: a text to find it by.
    private (Process Process, ProcessMatch Match) PingToFind()
    {
        var timeout = Random.Shared.Next(1_000_000_000, 2_000_000_000);
        return (StartPing("ping", $"-n 30 -w {timeout} 127.0.0.1"), new ProcessMatch { CommandLine = $"-w {timeout}" });
    }

    [Theory]
    [InlineData(false)]
    [InlineData(true)]
    public void KillAndKillTreeSendThroughAMatchedProcess(bool tree)
    {
        var (p, match) = PingToFind();
        var wait = new KillOptions { Wait = TimeSpan.FromSeconds(10) };
        var closed = Assert.Single(ProcessKiller.Find(match).Processes);
        closed.Dispose();
        Assert.Throws<ObjectDisposedException>(() => ProcessKiller.Kill(closed, Signal.Kill, wait));
        Assert.Throws<ObjectDisposedException>(() => ProcessKiller.KillTree(closed, Signal.Kill, wait));
        Assert.False(p.HasExited, "nothing was sent");

        using var held = Assert.Single(ProcessKiller.Find(match).Processes);
        if (tree)
        {
            var t = ProcessKiller.KillTree(held, Signal.Kill, wait);
            Assert.True(t.Ok);
            Assert.Equal(p.Id, Assert.Single(t.Processes).ProcessId);
        }
        else
        {
            var r = ProcessKiller.Kill(held, Signal.Kill, wait);
            Assert.Equal((p.Id, (bool?)true), (r.ProcessId, r.Exited));
        }
        // It has exited, but the match still holds it: nothing goes to another process.
        Assert.Equal(KillStatus.NoSuchProcess, Assert.Throws<WindowsKillException>(() => ProcessKiller.Kill(held, Signal.Kill, wait)).Status);
        var again = Assert.Single(ProcessKiller.KillTree(held, Signal.Kill, wait).Processes);
        Assert.Equal((p.Id, KillStatus.NoSuchProcess), (again.ProcessId, again.Error?.Status));
    }

    // A Dispose during a send, here from the trace's function, so after the signal and before the wait: the call keeps
    // the SafeHandle open, so the wait and the forced end still reach the process.
    [Theory]
    [InlineData(false)]
    [InlineData(true)]
    public void AMatchedProcessDisposedDuringASendStaysHeldForIt(bool tree)
    {
        var (p, match) = PingToFind();
        var options = new KillOptions { Trace = true, ForceAfter = TimeSpan.FromMilliseconds(300) };
        using var held = Assert.Single(ProcessKiller.Find(match).Processes);
        var disposed = false;
        ProcessKiller.SetTrace(e =>
        {
            if (e.ProcessId != p.Id)
                return;
            held.Dispose();
            disposed = true;
        });
        KillResult? r;
        try
        {
            r = tree
                ? Assert.Single(ProcessKiller.KillTree(held, Signal.Break, options).Processes).Result
                : ProcessKiller.Kill(held, Signal.Break, options);
        }
        finally
        {
            ProcessKiller.SetTrace(null);
        }
        Assert.True(disposed, "disposed during the send");
        Assert.Equal((p.Id, true, (bool?)true), (r?.ProcessId, r?.Forced, r?.Exited));
        Assert.Throws<ObjectDisposedException>(() => ProcessKiller.Kill(held, Signal.Kill, options));
    }

    // What a failed test left running, and what that started.
    public void Dispose()
    {
        foreach (var p in _started)
        {
            try
            {
                p.Kill(entireProcessTree: true);
                p.WaitForExit();
            }
            catch (Exception e) when (e is InvalidOperationException or System.ComponentModel.Win32Exception or AggregateException) { } // disposed by its test, or exiting
        }
    }

    private static void End(Process p)
    {
        try { p.Kill(); } catch (Exception e) when (e is InvalidOperationException or System.ComponentModel.Win32Exception) { }
        p.WaitForExit();
    }

    // Every status and reason in tests/vectors/result-names.json, shared by every package's tests, is the enum
    // member of that name (NoSuchProcess for no-such-process).
    [Fact]
    public void NamesEveryStatusAndReasonAsTheVectorsDo()
    {
        var dir = new DirectoryInfo(AppContext.BaseDirectory);
        while (dir != null && !File.Exists(Path.Combine(dir.FullName, "tests", "vectors", "result-names.json")))
        {
            dir = dir.Parent;
        }
        Assert.NotNull(dir);
        using var json = System.Text.Json.JsonDocument.Parse(
            File.ReadAllText(Path.Combine(dir!.FullName, "tests", "vectors", "result-names.json")));
        static string Kebab(string name) => Regex.Replace(name, "(?<=[a-z])([A-Z])", "-$1").ToLowerInvariant();
        int errors = 0;
        foreach (var entry in json.RootElement.GetProperty("statuses").EnumerateObject())
        {
            int value = int.Parse(entry.Name);
            if (value is 0 or 7)
                continue; // ok and requested are no error
            Assert.Equal(entry.Value.GetString(), Kebab(((KillStatus)value).ToString()));
            errors++;
        }
        Assert.Equal(Enum.GetValues<KillStatus>().Length, errors);
        int reasons = 0;
        foreach (var entry in json.RootElement.GetProperty("reasons").EnumerateObject())
        {
            Assert.Equal(entry.Value.GetString(), Kebab(((KillReason)int.Parse(entry.Name)).ToString()));
            reasons++;
        }
        Assert.Equal(Enum.GetValues<KillReason>().Length - 1, reasons); // and None
    }

    // The package's bits for the Ctrl+C note and the end-session flag are the header's.
    [Fact]
    public void TheCtrlCNoteAndEndSessionFlagMatchTheHeader()
    {
        var dir = new DirectoryInfo(AppContext.BaseDirectory);
        while (dir != null && !File.Exists(Path.Combine(dir.FullName, "include", "windows_kill.h")))
        {
            dir = dir.Parent;
        }
        Assert.NotNull(dir);
        string header = File.ReadAllText(Path.Combine(dir!.FullName, "include", "windows_kill.h"));
        static uint Value(string text, string pattern)
        {
            Match m = Regex.Match(text, pattern);
            Assert.True(m.Success, pattern);
            return Convert.ToUInt32(m.Groups[1].Value, 16);
        }
        // The constants of the assembly under test (the restored package in CI), not the checkout's Native.cs.
        Type native = typeof(ProcessKiller).Assembly.GetType("WindowsKill.Native", throwOnError: true)!;
        uint Built(string name) =>
            (uint)native.GetField(name, BindingFlags.NonPublic | BindingFlags.Static)!.GetRawConstantValue()!;
        Assert.Equal(Value(header, @"#define WK_NOTE_CTRL_C_IGNORED (0x[0-9A-Fa-f]+)u"), Built("NoteCtrlCIgnored"));
        Assert.Equal(Value(header, @"#define WK_FLAG_ALLOW_END_SESSION (0x[0-9A-Fa-f]+)u"), Built("FlagAllowEndSession"));
        Assert.Equal(Value(header, @"#define WK_NOTE_SENT_BREAK (0x[0-9A-Fa-f]+)u"), Built("NoteSentBreak"));
        Assert.Equal(Value(header, @"#define WK_NOTE_GUI_PROGRAM (0x[0-9A-Fa-f]+)u"), Built("NoteGuiProgram"));
        Assert.Equal(Value(header, @"#define WK_FLAG_BREAK_IF_CTRL_C_IGNORED (0x[0-9A-Fa-f]+)u"), Built("FlagBreakIfCtrlCIgnored"));
        Assert.Equal(Value(header, @"#define WK_TREE_END_BATCH_PROMPT (0x[0-9A-Fa-f]+)u"), Built("TreeEndBatchPrompt"));
        Assert.Equal(Value(header, @"#define WK_FLAG_CTRL_C_EXIT_CODE (0x[0-9A-Fa-f]+)u"), Built("FlagCtrlCExitCode"));
        Assert.Equal(Value(header, @"#define WK_FLAG_ALLOW_THREAD_QUIT (0x[0-9A-Fa-f]+)u"), Built("FlagAllowThreadQuit"));
        Assert.Equal(Value(header, @"#define WK_FLAG_ALLOW_CRITICAL (0x[0-9A-Fa-f]+)u"), Built("FlagAllowCritical"));
        Assert.Equal(Value(header, @"#define WK_MATCH_ALLOW_CRITICAL (0x[0-9A-Fa-f]+)u"), Built("MatchAllowCritical"));
        Assert.Equal((uint)Methods.Service, Value(header, @"#define WK_METHOD_SERVICE_CONTROL (0x[0-9A-Fa-f]+)u"));
        Assert.Equal((uint)Signal.Close, Value(header, @"WK_SIGCLOSE = 0x([0-9A-Fa-f]+)"));
        Assert.Equal((uint)Signal.Shutdown, Value(header, @"WK_SIGSHUTDOWN = 0x([0-9A-Fa-f]+)"));
    }

    [Fact]
    public void TheLibraryIsThePackagesVersion()
    {
        var version = typeof(ProcessKiller).Assembly.GetCustomAttribute<AssemblyInformationalVersionAttribute>()!.InformationalVersion;
        Assert.Equal(version, ProcessKiller.LibraryVersion);
        // SignPath signs only files with this product name and exactly the release's version.
        Assert.Equal("windows-kill", typeof(ProcessKiller).Assembly.GetCustomAttribute<AssemblyProductAttribute>()!.Product);
    }

    [Fact]
    public void TheLibraryIsNeverLookedForInTheCurrentFolderOrPath()
    {
        var paths = typeof(ProcessKiller).Assembly.GetCustomAttribute<DefaultDllImportSearchPathsAttribute>();
        Assert.NotNull(paths);
        Assert.Equal(DllImportSearchPath.AssemblyDirectory | DllImportSearchPath.ApplicationDirectory | DllImportSearchPath.System32,
            paths.Paths);
    }

    [Fact]
    public void TimesRoundUpToWholeMilliseconds()
    {
        var ms = typeof(ProcessKiller).GetMethod("Ms", BindingFlags.NonPublic | BindingFlags.Static)!;
        uint Ms(TimeSpan t) => (uint)ms.Invoke(null, new object[] { t, 10u, "t" })!;
        Assert.Equal(2u, Ms(TimeSpan.FromTicks(15_000))); // 1.5 ms
        Assert.Equal(1u, Ms(TimeSpan.FromTicks(5_000)));
        Assert.Equal(2u, Ms(TimeSpan.FromMilliseconds(2)));
        var e = Assert.Throws<TargetInvocationException>(() => Ms(TimeSpan.FromTicks(100_001)));
        Assert.IsType<ArgumentOutOfRangeException>(e.InnerException);
    }

    // Zero is refused, by a tree and a service stop too; a positive time under 1 ms is 1 ms; another signal is refused
    // by the library.
    [Fact]
    public void CloseEndsProcessNeedsATimeAndSignalClose()
    {
        const int missing = 0x7FFFFFF0;
        var zero = new KillOptions { CloseEndsProcess = TimeSpan.Zero };
        var e = Assert.Throws<ArgumentOutOfRangeException>(() => ProcessKiller.Kill(missing, Signal.Close, zero));
        Assert.Equal("CloseEndsProcess", e.ParamName);
        Assert.Contains("above 0", e.Message);
        Assert.Throws<ArgumentOutOfRangeException>(() => ProcessKiller.KillTree(missing, Signal.Close, zero));
        Assert.Throws<ArgumentOutOfRangeException>(() => ProcessKiller.StopService("wk-no-such-service", zero));

        var tick = new KillOptions { CloseEndsProcess = TimeSpan.FromTicks(1) };
        Assert.Equal(KillStatus.NoSuchProcess, Assert.Throws<WindowsKillException>(() => ProcessKiller.Kill(missing, Signal.Close, tick)).Status);
        foreach (var signal in new[] { Signal.Int, Signal.Break, Signal.Shutdown, Signal.Term, Signal.Kill })
            Assert.Equal(KillStatus.InvalidArgument, Assert.Throws<WindowsKillException>(() => ProcessKiller.Kill(missing, signal, tick)).Status);
    }

    // Text with a NUL is refused before the library is called: C would read up to it and match more.
    [Fact]
    public void SearchesRefuseTextWithANul()
    {
        foreach (var match in new[]
        {
            new ProcessMatch { Name = "a.exe\0b" },
            new ProcessMatch { Path = "C:\\a.exe\0b" },
            new ProcessMatch { Directory = "C:\\App\0b" },
            new ProcessMatch { CommandLine = "a\0b" },
            new ProcessMatch { EnvName = "A\0B" },
            new ProcessMatch { EnvName = "A", EnvValue = "1\02" },
        })
        {
            Assert.Contains("NUL", Assert.Throws<ArgumentException>(() => ProcessKiller.Find(match)).Message);
            Assert.Throws<ArgumentException>(() => ProcessKiller.KillMatching(match, Signal.Kill));
        }
    }

    // A null match is an ArgumentNullException for both, before the options are checked.
    [Fact]
    public void SearchesRefuseANullMatch()
    {
        Assert.Throws<ArgumentNullException>(() => ProcessKiller.Find(null!));
        Assert.Throws<ArgumentNullException>(() => ProcessKiller.KillMatching(null!, Signal.Kill));
        Assert.Throws<ArgumentNullException>(() => ProcessKiller.KillMatching(null!, Signal.Kill,
            new KillOptions { Wait = TimeSpan.FromSeconds(-1) }));
    }

    // Zero, a negative time and over an hour are refused before the library is called; null is the default again.
    [Fact]
    public void SetHelperTimeoutTakesUpToAnHour()
    {
        foreach (var bad in new[] { TimeSpan.Zero, TimeSpan.FromMilliseconds(-1), TimeSpan.FromMilliseconds(3600001) })
            Assert.Equal("timeout", Assert.Throws<ArgumentOutOfRangeException>(() => ProcessKiller.SetHelperTimeout(bad)).ParamName);
        ProcessKiller.SetHelperTimeout(TimeSpan.FromHours(1));
        ProcessKiller.SetHelperTimeout(TimeSpan.FromTicks(1));
        ProcessKiller.SetHelperTimeout(null);
    }

    // An error keeps what the library knows: a helper whose outcome is unknown, a service's process ended before the
    // read of its status failed.
    [Fact]
    public void AnErrorKeepsTheRestOfTheResult()
    {
        object r = Activator.CreateInstance(typeof(ProcessKiller).Assembly.GetType("WindowsKill.Native+ProcessResult", throwOnError: true)!)!;
        void Set(string field, object value) => r.GetType().GetField(field)!.SetValue(r, value);
        Set("Pid", 8u);
        Set("Status", (int)KillStatus.System);
        Set("MethodUsed", (uint)Methods.Helper);
        Set("Win32Error", 1460u);
        Set("Notes", 0x04u); // the Ctrl+C note
        Set("Exited", -1);
        Set("Forced", 1u);
        var map = typeof(ProcessKiller).GetMethod("Result", BindingFlags.NonPublic | BindingFlags.Static)!;
        var thrown = Assert.Throws<TargetInvocationException>(() => map.Invoke(null, new[] { r }));
        var e = Assert.IsType<WindowsKillException>(thrown.InnerException);
        Assert.Equal((KillStatus.System, 8, 1460), (e.Status, e.ProcessId, e.Win32Error));
        Assert.Equal(new KillResult { ProcessId = 8, Method = Methods.Helper, Forced = true, CtrlCIgnored = true }, e.Result);
    }

    // A status this version doesn't know is System, as the header says to treat it; its reason keeps its number.
    [Fact]
    public void AnUnknownStatusIsSystem()
    {
        object r = Activator.CreateInstance(typeof(ProcessKiller).Assembly.GetType("WindowsKill.Native+ProcessResult", throwOnError: true)!)!;
        r.GetType().GetField("Status")!.SetValue(r, 99);
        r.GetType().GetField("Reason")!.SetValue(r, 20);
        var map = typeof(ProcessKiller).GetMethod("Result", BindingFlags.NonPublic | BindingFlags.Static)!;
        var thrown = Assert.Throws<TargetInvocationException>(() => map.Invoke(null, new[] { r }));
        var e = Assert.IsType<WindowsKillException>(thrown.InnerException);
        Assert.Equal((KillStatus.System, (KillReason)20), (e.Status, e.Reason));
    }

    // A service stop that failed names its method once the stop was asked for, and none before that.
    [Theory]
    [InlineData(0x40u, Methods.Service)]
    [InlineData(0u, Methods.None)]
    public void AFailedServiceStopTellsWhetherItWasAskedFor(uint used, Methods method)
    {
        object r = Activator.CreateInstance(typeof(ProcessKiller).Assembly.GetType("WindowsKill.Native+ProcessResult", throwOnError: true)!)!;
        r.GetType().GetField("Status")!.SetValue(r, (int)KillStatus.System);
        r.GetType().GetField("MethodUsed")!.SetValue(r, used);
        var map = typeof(ProcessKiller).GetMethod("Result", BindingFlags.NonPublic | BindingFlags.Static)!;
        var thrown = Assert.Throws<TargetInvocationException>(() => map.Invoke(null, new[] { r }));
        Assert.Equal(method, Assert.IsType<WindowsKillException>(thrown.InnerException).Result!.Method);
    }

    [Fact]
    public void AnExplanationIsTheLibrarys()
    {
        var type = typeof(ProcessKiller).Assembly.GetType("WindowsKill.Native+Explanation", throwOnError: true)!;
        Assert.Equal(88, Marshal.SizeOf(type)); // WK_EXPLANATION_SIZE_4_0
        object e = Activator.CreateInstance(type)!;
        void Set(string field, object value) => type.GetField(field)!.SetValue(e, value);
        object Check(uint check, int reason, uint error)
        {
            object c = Activator.CreateInstance(typeof(ProcessKiller).Assembly.GetType("WindowsKill.Native+MethodCheck", throwOnError: true)!)!;
            c.GetType().GetField("Check")!.SetValue(c, check);
            c.GetType().GetField("Reason")!.SetValue(c, reason);
            c.GetType().GetField("Win32Error")!.SetValue(c, error);
            return c;
        }
        Set("Status", 7); // requested
        Set("Method", (uint)Methods.Kernel32);
        Set("Notes", 0x1Cu); // Ctrl+C ignored, Ctrl+Break instead, a GUI program
        Set("Machine", 0x8664u);
        Set("Subsystem", 3u);
        Set("IgnoresCtrlC", 1);
        Set("OthersOnConsole", -1);
        Set("Kernel32", Check(2, 0, 0));
        Set("Helper", Check(3, (int)KillReason.SharedConsole, 0));
        Set("Window", Check(3, 0, 5));
        var map = typeof(ProcessKiller).GetMethod("Explained", BindingFlags.NonPublic | BindingFlags.Static)!;
        var x = Assert.IsType<KillExplanation>(map.Invoke(null, new[] { e, 1236 }));
        Assert.Null(x.Error);
        Assert.Equal(new KillResult { ProcessId = 1236, Method = Methods.Kernel32, Requested = true, CtrlCIgnored = true, SentBreak = true, GuiProgram = true }, x.Result);
        Assert.Equal((0x8664, 3, (bool?)true, (bool?)null), (x.Machine, x.Subsystem, x.IgnoresCtrlC, x.OthersOnConsole));
        Assert.Equal(new MethodCheck { Check = KillCheck.Unsure }, x.Kernel32);
        Assert.Equal(new MethodCheck { Check = KillCheck.Refused, Reason = KillReason.SharedConsole }, x.Helper);
        Assert.Equal(new MethodCheck { Check = KillCheck.Refused, Win32Error = 5 }, x.Window);
        Assert.Equal(new MethodCheck(), x.Terminate);
        Set("Status", (int)KillStatus.MethodUnavailable);
        Set("Reason", (int)KillReason.FlagRequired);
        var failing = Assert.IsType<KillExplanation>(map.Invoke(null, new[] { e, 1236 }));
        Assert.Null(failing.Result);
        Assert.Equal((KillStatus.MethodUnavailable, KillReason.FlagRequired, 1236), (failing.Error!.Status, failing.Error.Reason, failing.Error.ProcessId));
    }

    // The trace's lines reach SetTrace's function on the thread that sends, before the call returns; one that throws
    // doesn't stop the send.
    [Fact]
    public void TheTraceGoesToSetTracesFunctionOnTheSendingThread()
    {
        var p = Ping();
        var lines = new List<(TraceEvent Line, int Thread)>(); // no lock: the function runs on this thread
        ProcessKiller.SetTrace(e =>
        {
            if (e.ProcessId != p.Id)
                return;
            lines.Add((e, Environment.CurrentManagedThreadId));
            throw new InvalidOperationException("dropped");
        });
        KillResult r;
        try
        {
            r = ProcessKiller.Kill(p.Id, Signal.Int, new KillOptions { Trace = true, Wait = TimeSpan.FromSeconds(10) });
        }
        finally
        {
            ProcessKiller.SetTrace(null);
        }
        Assert.True(r.Exited);
        var delivered = lines.FindAll(l => l.Line.Outcome == TraceOutcome.Delivered);
        Assert.Single(delivered);
        Assert.Equal((r.Method, (Signal?)Signal.Int), (delivered[0].Line.Method, delivered[0].Line.Signal));
        Assert.StartsWith("[windows-kill] method=", delivered[0].Line.Text);
        Assert.All(lines, l => Assert.Equal(Environment.CurrentManagedThreadId, l.Thread));
    }

    [Fact]
    public void ExplainSaysWhatASendWouldDoAndSendsNothing()
    {
        var p = Ping();
        var e = ProcessKiller.Explain(p.Id, Signal.Int);
        Assert.Null(e.Error);
        Assert.Equal((p.Id, Methods.Kernel32), (e.Result!.ProcessId, e.Result.Method));
        Assert.Contains(e.Kernel32.Check, new[] { KillCheck.Passed, KillCheck.Unsure }); // unsure through a helper (x86)
        Assert.Equal(KillCheck.NotTried, e.Terminate.Check);
        Assert.Equal((3, (bool?)null), (e.Subsystem, e.OthersOnConsole));
        Assert.NotEqual(0, e.Machine);
        Assert.NotEqual(true, e.IgnoresCtrlC); // ping in a console of its own takes Ctrl+C
        var killing = ProcessKiller.Explain(p.Id, Signal.Kill);
        Assert.Equal((Methods.Terminate, KillCheck.Passed), (killing.Result!.Method, killing.Terminate.Check));
        var gone = ProcessKiller.Explain(0x7FFFFFF0, Signal.Int);
        Assert.Equal((KillStatus.NoSuchProcess, KillCheck.NotTried), (gone.Error!.Status, gone.Kernel32.Check));
        Assert.Throws<ArgumentOutOfRangeException>(() => ProcessKiller.Explain(-4, Signal.Int));
        Assert.Throws<ArgumentOutOfRangeException>(() => ProcessKiller.Explain(p.Id, Signal.Close, new KillOptions { CloseEndsProcess = TimeSpan.Zero }));
        // What Kill refuses, Explain refuses (wk_check_options); a wait Kill takes is no error.
        var second = TimeSpan.FromSeconds(1);
        foreach (var (signal, refused) in new[]
        {
            (Signal.Kill, new KillOptions { ForceAfter = second }),
            (Signal.Int, new KillOptions { Wait = second, ForceAfter = second * 2 }),
            (Signal.Int, new KillOptions { DescendantsOnly = true }),
        })
        {
            var e2 = ProcessKiller.Explain(p.Id, signal, refused);
            Assert.Equal((KillStatus.InvalidArgument, KillCheck.NotTried, (bool?)null),
                (e2.Error!.Status, e2.Kernel32.Check, e2.IgnoresCtrlC));
        }
        Assert.Null(ProcessKiller.Explain(p.Id, Signal.Int, new KillOptions { Wait = second * 2, ForceAfter = second }).Error);
        Thread.Sleep(500);
        Assert.False(p.HasExited); // nothing was sent
    }

    [Fact]
    public void AnotherVersionsLibraryIsRefused()
    {
        var mismatch = typeof(ProcessKiller).GetMethod("Mismatch", BindingFlags.NonPublic | BindingFlags.Static)!;
        string? Check(string found, string? package) => (string?)mismatch.Invoke(null, new object?[] { found, package });
        Assert.Null(Check("4.0.0-beta.16", "4.0.0-beta.16+abc123"));
        Assert.Null(Check("4.0.0-beta.16", null));
        Assert.Contains("version 4.0.0-beta.15, but this package is 4.0.0-beta.16", Check("4.0.0-beta.15", "4.0.0-beta.16"));
    }

    [Fact]
    public void ShutdownThroughKernel32()
    {
        var p = Ping(); // it handles Ctrl+C and Ctrl+Break only: the shutdown event ends it
        var outcome = ProcessKiller.Kill(p.Id, Signal.Shutdown, new KillOptions { Wait = TimeSpan.FromSeconds(10) });
        Assert.Equal(Methods.Kernel32, outcome.Method);
        Assert.True(outcome.Exited == true);
        End(p);
    }

    [Fact]
    public void CtrlCAndTheWait()
    {
        var p = Ping();
        var outcome = ProcessKiller.Kill(p.Id, Signal.Int, new KillOptions { Wait = TimeSpan.FromSeconds(10) });
        Assert.True(outcome.Exited == true);
        Assert.False(outcome.Forced);
        End(p);
    }

    [Fact]
    public void ForceAfterEndsOneThatIgnoresIt()
    {
        var p = Ping();
        var outcome = ProcessKiller.Kill(p.Id, Signal.Break, new KillOptions { ForceAfter = TimeSpan.FromMilliseconds(300) });
        Assert.True(outcome.Forced);
        Assert.True(outcome.Exited == true);
        p.WaitForExit();
        Assert.Equal(1, p.ExitCode);
        End(p);
        p = Ping();
        outcome = ProcessKiller.Kill(p.Id, Signal.Break,
            new KillOptions { ForceAfter = TimeSpan.FromMilliseconds(300), CtrlCExitCode = true });
        Assert.True(outcome.Forced);
        p.WaitForExit();
        Assert.Equal(unchecked((int)0xC000013A), p.ExitCode);
        End(p);
    }

    [Fact]
    public async System.Threading.Tasks.Task ThroughTheProcessHandle()
    {
        var options = new KillOptions { Wait = TimeSpan.FromSeconds(5), ForceAfter = TimeSpan.FromMilliseconds(300) };
        foreach (var isAsync in new[] { false, true })
        {
            var p = Ping();
            var outcome = isAsync
                ? await ProcessKiller.KillAsync(p, Signal.Break, options)
                : ProcessKiller.Kill(p, Signal.Break, options);
            Assert.Equal((p.Id, true, (bool?)true), (outcome.ProcessId, outcome.Forced, outcome.Exited));
            End(p);
        }
    }

    [Fact]
    public async System.Threading.Tasks.Task CancellingEndsTheWaitAndNothingIsForced()
    {
        var p = Ping();
        using var cts = new CancellationTokenSource(TimeSpan.FromMilliseconds(300));
        var began = Stopwatch.StartNew();
        var outcome = await ProcessKiller.KillAsync(p.Id, Signal.Break,
            new KillOptions { Wait = TimeSpan.FromSeconds(10), ForceAfter = TimeSpan.FromSeconds(1) }, cts.Token);
        Assert.True(began.ElapsedMilliseconds < 900, $"{began.ElapsedMilliseconds} ms");
        Assert.Equal((false, (bool?)false), (outcome.Forced, outcome.Exited));
        Thread.Sleep(1500); // past ForceAfter
        Assert.False(p.HasExited, "forced after the cancel");
        Assert.Throws<OperationCanceledException>(() => ProcessKiller.Kill(p.Id, Signal.Int, null, cts.Token));
        End(p);
    }

    // Already cancelled, a call says so before it looks at the process: a missing one, or one with no handle to open.
    [Fact]
    public async System.Threading.Tasks.Task ACancelledTokenComesBeforeTheProcess()
    {
        const int missing = 0x7FFFFFF0;
        var cancelled = new CancellationToken(true);
        var options = new KillOptions { Wait = TimeSpan.FromSeconds(1) };
        using var none = new Process();
        Assert.Throws<InvalidOperationException>(() => ProcessKiller.Kill(none, Signal.Int, options));
        Assert.Throws<OperationCanceledException>(() => ProcessKiller.Kill(missing, Signal.Int, options, cancelled));
        Assert.Throws<OperationCanceledException>(() => ProcessKiller.KillTree(missing, Signal.Int, options, cancelled));
        Assert.Throws<OperationCanceledException>(() => ProcessKiller.StopService("wk-no-such-service", options, cancelled));
        Assert.Throws<OperationCanceledException>(() => ProcessKiller.Kill(none, Signal.Int, options, cancelled));
        Assert.Throws<OperationCanceledException>(() => ProcessKiller.KillTree(none, Signal.Int, options, cancelled));
        await Assert.ThrowsAnyAsync<OperationCanceledException>(() => ProcessKiller.KillAsync(none, Signal.Int, options, cancelled));
        await Assert.ThrowsAnyAsync<OperationCanceledException>(() => ProcessKiller.KillTreeAsync(none, Signal.Int, options, cancelled));
        Assert.Throws<InvalidOperationException>(() => { _ = ProcessKiller.KillAsync(none, Signal.Int, options); }); // at once, not in the task
        var negative = new KillOptions { Wait = TimeSpan.FromSeconds(-1) };
        Assert.Throws<ArgumentOutOfRangeException>(() => ProcessKiller.Kill(none, Signal.Int, negative, cancelled));
        Assert.Throws<ArgumentOutOfRangeException>(() => ProcessKiller.KillTree(none, Signal.Int, negative, cancelled));
        // Wrong options come before the process without a cancel too, and at once.
        Assert.Throws<ArgumentOutOfRangeException>(() => ProcessKiller.Kill(none, Signal.Int, negative));
        Assert.Throws<ArgumentOutOfRangeException>(() => ProcessKiller.KillTree(none, Signal.Int, negative));
        Assert.Throws<ArgumentOutOfRangeException>(() => { _ = ProcessKiller.KillAsync(none, Signal.Int, negative); });
        Assert.Throws<ArgumentOutOfRangeException>(() => { _ = ProcessKiller.KillTreeAsync(none, Signal.Int, negative); });
    }

    // Wrong arguments come before a cancelled token: the ones the package checks, and the library's own rules.
    [Fact]
    public async System.Threading.Tasks.Task WrongArgumentsComeBeforeACancelledToken()
    {
        const int missing = 0x7FFFFFF0;
        var cancelled = new CancellationToken(true);
        using var none = new Process();
        var calls = new Func<Signal, KillOptions, System.Threading.Tasks.Task>[]
        {
            (s, o) => System.Threading.Tasks.Task.FromResult(ProcessKiller.Kill(missing, s, o, cancelled)),
            (s, o) => System.Threading.Tasks.Task.FromResult(ProcessKiller.Kill(none, s, o, cancelled)),
            (s, o) => System.Threading.Tasks.Task.FromResult(ProcessKiller.KillTree(missing, s, o, cancelled)),
            (s, o) => System.Threading.Tasks.Task.FromResult(ProcessKiller.KillTree(none, s, o, cancelled)),
            (s, o) => ProcessKiller.KillAsync(missing, s, o, cancelled),
            (s, o) => ProcessKiller.KillAsync(none, s, o, cancelled),
            (s, o) => ProcessKiller.KillTreeAsync(missing, s, o, cancelled),
            (s, o) => ProcessKiller.KillTreeAsync(none, s, o, cancelled),
            (_, o) => System.Threading.Tasks.Task.FromResult(ProcessKiller.StopService("wk-no-such-service", o, cancelled)),
            (_, o) => ProcessKiller.StopServiceAsync("wk-no-such-service", o, cancelled),
        };
        var second = TimeSpan.FromSeconds(1);
        foreach (var call in calls)
        {
            await Assert.ThrowsAsync<ArgumentOutOfRangeException>(() => call(Signal.Int, new KillOptions { Wait = -second }));
            foreach (var wrong in new[] { new KillOptions { Methods = Methods.None }, new KillOptions { Wait = second, ForceAfter = 2 * second } })
            {
                var e = await Assert.ThrowsAsync<WindowsKillException>(() => call(Signal.Int, wrong));
                Assert.Equal(KillStatus.InvalidArgument, e.Status);
            }
            await Assert.ThrowsAnyAsync<OperationCanceledException>(() => call(Signal.Int, new KillOptions { Wait = second }));
        }
        var pid = await Assert.ThrowsAsync<WindowsKillException>(() => ProcessKiller.KillAsync(missing + 1, Signal.Int, null, cancelled));
        Assert.Equal(KillStatus.InvalidArgument, pid.Status);

        // A cancelled task, not a failed one.
        var task = ProcessKiller.KillAsync(missing, Signal.Int, null, cancelled);
        await Assert.ThrowsAnyAsync<OperationCanceledException>(() => task);
        Assert.True(task.IsCanceled);
    }

    [Fact]
    public void ATreeSkipsItsCmdAndEndsWithItsChild()
    {
        var p = CmdWithPing();
        var tree = ProcessKiller.KillTree(p, Signal.Int, new KillOptions { Wait = TimeSpan.FromSeconds(10) });
        Assert.Equal(2, tree.Processes.Count);
        Assert.True(tree.Ok);
        Assert.Equal((p.Id, true), (tree.Processes[1].ProcessId, tree.Processes[1].Skipped));
        Assert.False(tree.Processes[0].Skipped);
        End(p);
    }

    [Fact]
    public void ATreeWithAProcessNotSignaledThrows()
    {
        // The window method doesn't send Ctrl+C: the ping fails, the cmd.exe above it is skipped.
        var p = CmdWithPing();
        var e = Assert.Throws<KillTreeException>(() => ProcessKiller.KillTree(p, Signal.Int, new KillOptions { Methods = Methods.Window }));
        var failed = Assert.IsType<WindowsKillException>(Assert.Single(e.InnerExceptions));
        Assert.Equal(KillStatus.MethodUnavailable, failed.Status);
        Assert.Equal(2, e.Result.Processes.Count);
        Assert.False(e.Result.Ok);
        Assert.True(e.Result.Processes[1].Skipped);
        End(p);
    }

    [Fact]
    public async System.Threading.Tasks.Task ATreeOfAnExitedProcessHasItsRootGone()
    {
        // Its handle, still open, keeps the PID from going to another process: the library finds the root, exited.
        var p = Start("cmd", "/d /c exit 0");
        p.WaitForExit();
        var tree = ProcessKiller.KillTree(p, Signal.Int);
        Assert.Equal((p.Id, KillStatus.NoSuchProcess), (Assert.Single(tree.Processes).ProcessId, tree.Processes[0].Error?.Status));
        tree = await ProcessKiller.KillTreeAsync(p, Signal.Int);
        Assert.Equal(KillStatus.NoSuchProcess, Assert.Single(tree.Processes).Error?.Status);
        p.Dispose();
    }

    [Fact]
    public void ATreeWhoseRootHasExitedReachesWhatItLeft()
    {
        var p = Start("cmd", "/d /c start /b ping -n 30 127.0.0.1");
        Assert.True(p.WaitForExit(10000));
        var tree = ProcessKiller.KillTree(p, Signal.Kill, new KillOptions { Wait = TimeSpan.FromSeconds(5) });
        Assert.Equal(2, tree.Processes.Count);
        Assert.True(tree.Processes[0].Result?.Exited);
        Assert.Equal((p.Id, KillStatus.NoSuchProcess), (tree.Processes[1].ProcessId, tree.Processes[1].Error?.Status));
        Assert.True(tree.Ok);
        p.Dispose();
    }

    // .NET opens a handle only when asked for one: by then the process has exited, and is gone or still held elsewhere.
    [Theory]
    [InlineData(true)]
    [InlineData(false)]
    public async System.Threading.Tasks.Task AnExitedProcessWithoutAHandleIsGone(bool heldElsewhere)
    {
        var p = Ping();
        var id = p.Id;
        using var found = Process.GetProcessById(id);
        End(p);
        if (!heldElsewhere)
            p.Dispose();
        var options = new KillOptions { Methods = Methods.Window }; // can't send Ctrl+C: safe if the PID is another's by now
        foreach (var call in new Func<System.Threading.Tasks.Task>[]
        {
            () => System.Threading.Tasks.Task.FromResult(ProcessKiller.Kill(found, Signal.Int, options)),
            () => System.Threading.Tasks.Task.FromResult(ProcessKiller.KillTree(found, Signal.Int, options)),
            () => ProcessKiller.KillAsync(found, Signal.Int, options),
            () => ProcessKiller.KillTreeAsync(found, Signal.Int, options),
        })
        {
            var e = await Assert.ThrowsAsync<WindowsKillException>(call);
            Assert.Equal((KillStatus.NoSuchProcess, id, KillReason.None, 0), (e.Status, e.ProcessId, e.Reason, e.Win32Error));
        }
    }

    [Fact]
    public void ATreeWhoseRootHasExitedNeedsAHandleFromBefore()
    {
        var p = CmdWithPing();
        using var without = Process.GetProcessById(p.Id);
        using var with = Process.GetProcessById(p.Id);
        _ = with.SafeHandle;
        End(p); // the cmd only: its ping goes on
        var e = Assert.Throws<WindowsKillException>(() => ProcessKiller.KillTree(without, Signal.Kill));
        Assert.Equal(KillStatus.NoSuchProcess, e.Status);
        var tree = ProcessKiller.KillTree(with, Signal.Kill, new KillOptions { Wait = TimeSpan.FromSeconds(5) });
        Assert.Equal(2, tree.Processes.Count); // the ping still ran: nothing was sent before
        Assert.True(tree.Processes[0].Result?.Exited);
        Assert.Equal(KillStatus.NoSuchProcess, tree.Processes[1].Error?.Status);
        p.Dispose();
    }

    [Fact]
    public async System.Threading.Tasks.Task ATreeOfThisProcessIsWhatItStarted()
    {
        using var self = Process.GetCurrentProcess();
        foreach (var isAsync in new[] { false, true })
        {
            var p = Process.Start(new ProcessStartInfo("ping", "-n 30 127.0.0.1") { UseShellExecute = false, CreateNoWindow = true })!;
            // The window method doesn't send Ctrl+C: this only lists. Nothing is signaled unless the ping is alone.
            var listed = Assert.Throws<KillTreeException>(() => ProcessKiller.KillTree(self, Signal.Int,
                new KillOptions { Methods = Methods.Window, DescendantsOnly = true }));
            Assert.Equal(p.Id, Assert.Single(listed.Result.Processes).ProcessId);
            var options = new KillOptions { Wait = TimeSpan.FromSeconds(5), DescendantsOnly = true };
            var tree = isAsync
                ? await ProcessKiller.KillTreeAsync(self, Signal.Kill, options)
                : ProcessKiller.KillTree(self, Signal.Kill, options);
            Assert.Equal((p.Id, (bool?)true), (Assert.Single(tree.Processes).ProcessId, tree.Processes[0].Result?.Exited));
            End(p);
        }
    }

    [Fact]
    public void TheCarriedHelperRuns()
    {
        var p = Ping();
        var outcome = ProcessKiller.Kill(p.Id, Signal.Int, new KillOptions { Methods = Methods.Helper, Wait = TimeSpan.FromSeconds(10) });
        Assert.Equal((Methods.Helper, (bool?)true), (outcome.Method, outcome.Exited));
        End(p);
    }

    [Fact]
    public void Errors()
    {
        var e = Assert.Throws<WindowsKillException>(() => ProcessKiller.Kill(0x7FFFFFF0, Signal.Int, new KillOptions { Wait = TimeSpan.FromMilliseconds(100) }));
        Assert.Equal(KillStatus.NoSuchProcess, e.Status);
        Assert.Contains("pid 2147483632", e.Message);
        Assert.Equal(KillStatus.NoSuchProcess, Assert.Throws<WindowsKillException>(() => ProcessKiller.KillTree(0x7FFFFFF0, Signal.Int)).Status);
        var forced = Assert.Throws<WindowsKillException>(() => ProcessKiller.Kill(0x7FFFFFF0, Signal.Kill, new KillOptions { ForceAfter = TimeSpan.FromSeconds(1) }));
        Assert.Equal(KillStatus.InvalidArgument, forced.Status);
        Assert.Throws<ArgumentOutOfRangeException>(() => ProcessKiller.Kill(1234, Signal.Int, new KillOptions { Wait = TimeSpan.FromSeconds(-1) }));
        Assert.Throws<ArgumentOutOfRangeException>(() => ProcessKiller.Kill(-4, Signal.Int)); // not 0xFFFFFFFC
        Assert.Throws<ArgumentOutOfRangeException>(() => ProcessKiller.KillTree(-4, Signal.Int));
        Assert.Throws<ArgumentNullException>(() => ProcessKiller.KillTree((Process)null!, Signal.Int));
        Assert.Throws<ArgumentNullException>(() => { _ = ProcessKiller.KillAsync((Process)null!, Signal.Int); });
    }

    [Fact]
    public void Exists()
    {
        Assert.True(ProcessKiller.Exists(Environment.ProcessId));
        Assert.True(ProcessKiller.Exists(4)); // System: exists, though this process may not open it
        Assert.False(ProcessKiller.Exists(0x7FFFFFF0));
        Assert.Equal(KillStatus.InvalidArgument, Assert.Throws<WindowsKillException>(() => ProcessKiller.Exists(1233)).Status);
        Assert.Throws<ArgumentOutOfRangeException>(() => ProcessKiller.Exists(-4));
    }

    [Fact]
    public void StopServiceOfAMissingService()
    {
        var e = Assert.Throws<WindowsKillException>(() => ProcessKiller.StopService("wk-no-such-service-here"));
        Assert.Equal((KillStatus.NoSuchProcess, 1060), (e.Status, e.Win32Error));
        Assert.Equal(Methods.None, e.Result!.Method); // nothing was asked
        var service = new KillOptions { Methods = Methods.Service }; // only for results
        Assert.Equal(KillStatus.InvalidArgument, Assert.Throws<WindowsKillException>(() => ProcessKiller.StopService("wk-no-such-service-here", service)).Status);
        Assert.Equal(KillStatus.InvalidArgument, Assert.Throws<WindowsKillException>(() => ProcessKiller.Kill(0x7FFFFFF0, Signal.Int, service)).Status);
        Assert.Throws<ArgumentException>(() => ProcessKiller.StopService(""));
        Assert.Throws<ArgumentException>(() => ProcessKiller.StopService("wk\0x"));
        var later = Assert.Throws<AggregateException>(() => ProcessKiller.StopServiceAsync("wk-no-such-service-here").Wait());
        Assert.Equal(KillStatus.NoSuchProcess, Assert.IsType<WindowsKillException>(later.InnerException).Status);
    }

    [Fact]
    public void AnErrorCarriesItsProcessAndReason()
    {
        var e = Assert.Throws<WindowsKillException>(() => ProcessKiller.Kill(0x7FFFFFF0, Signal.Int));
        Assert.Equal((0x7FFFFFF0, KillReason.None), (e.ProcessId, e.Reason));
        var later = Assert.Throws<AggregateException>(() => ProcessKiller.KillTreeAsync(0x7FFFFFF0, Signal.Int).Wait());
        Assert.Equal(KillStatus.NoSuchProcess, Assert.IsType<WindowsKillException>(later.InnerException).Status);
    }

    [Fact]
    public void OptionsCompareByValue()
    {
        var wait = new KillOptions { Wait = TimeSpan.FromSeconds(1), Trace = true };
        Assert.Equal(wait, new KillOptions { Wait = TimeSpan.FromSeconds(1), Trace = true });
        Assert.NotEqual(wait, wait with { Trace = false });
        Assert.Contains("Wait = 00:00:01", wait.ToString());
    }
}

// The searches check the library's version as the sends do. The check's answer is swapped for the test, so it runs alone:
// another class's sends would see it.
[Collection(nameof(VersionProblemTests))]
public sealed class VersionProblemTests
{
    [Fact]
    public void SearchesRefuseAnotherVersionsLibrary()
    {
        var lazy = (Lazy<string?>)typeof(ProcessKiller)
            .GetField("VersionProblem", BindingFlags.NonPublic | BindingFlags.Static)!.GetValue(null)!;
        var value = typeof(Lazy<string?>).GetField("_value", BindingFlags.NonPublic | BindingFlags.Instance)!;
        var before = lazy.Value; // made, so Value reads _value from now on
        value.SetValue(lazy, "another version");
        try
        {
            var match = new ProcessMatch { Name = "none.exe" };
            Assert.Equal("another version", Assert.Throws<InvalidOperationException>(() => ProcessKiller.Find(match)).Message);
            Assert.Throws<InvalidOperationException>(() => ProcessKiller.KillMatching(match, Signal.Int));
        }
        finally
        {
            value.SetValue(lazy, before);
        }
    }
}

[CollectionDefinition(nameof(VersionProblemTests), DisableParallelization = true)]
public sealed class VersionProblemCollection
{
}
