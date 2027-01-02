# windows-kill for .NET

[![NuGet](https://img.shields.io/nuget/vpre/WindowsKill?label=NuGet&logo=nuget)](https://www.nuget.org/packages/WindowsKill#versions-body-tab)
[![Downloads](https://img.shields.io/nuget/dt/WindowsKill)](https://www.nuget.org/packages/WindowsKill)
[![CI](https://img.shields.io/github/actions/workflow/status/ElyDotDev/windows-kill/ci.yml?branch=develop&label=CI)](https://github.com/ElyDotDev/windows-kill/actions/workflows/ci.yml)
[![.NET](https://img.shields.io/badge/.NET-%E2%89%A58-512BD4)](#use)
[![Windows](https://img.shields.io/badge/Windows-x64%20%7C%20x86%20%7C%20arm64-0078D4)](#the-files)
[![License: MIT](https://img.shields.io/github/license/ElyDotDev/windows-kill)](https://github.com/ElyDotDev/windows-kill/blob/v4.0.0-beta.27/LICENSE)

Send Ctrl+C, Ctrl+Break, a console close or a window close to a Windows process, or to a whole process tree. Then wait for it to exit, and end it if it hasn't.

Windows has no `kill -INT`, and .NET's `Process.Kill` can only end a process outright. windows-kill reaches one process on any console and asks it to stop, the way Ctrl+C typed in its window would. The [windows-kill library](https://github.com/ElyDotDev/windows-kill), `windows_kill.dll`, does the work; the package carries it for x64, x86 and ARM64. .NET 8 or later.

```sh
dotnet add package WindowsKill --prerelease
```

## Use

```csharp
using WindowsKill;

// Ctrl+C, and wait up to 10 s for it to exit.
var outcome = ProcessKiller.Kill(pid, Signal.Int, new KillOptions { Wait = TimeSpan.FromSeconds(10) });
if (outcome.Exited == false)
    Console.WriteLine("still running");

// Ctrl+C; if it's still running 5 s later, end it.
outcome = await ProcessKiller.KillAsync(pid, Signal.Int, new KillOptions { ForceAfter = TimeSpan.FromSeconds(5) });

// The process and everything under it, deepest first.
var tree = ProcessKiller.KillTree(pid, Signal.Int, new KillOptions { Wait = TimeSpan.FromSeconds(10) });
foreach (var p in tree.Processes)
    Console.WriteLine($"{p.ProcessId}: {p.Result?.Exited} {p.Error?.Message}");
```

A PID is an `int`, as `Process.Id` is, so it goes up to `int.MaxValue`; a negative one throws `ArgumentOutOfRangeException`. The library and the other packages take any 32-bit unsigned PID, but Windows gives out PIDs far below `int.MaxValue`.

`ProcessKiller.StopService(name, options)` (and `StopServiceAsync`) stops a Windows service through the Service Control Manager, as `sc stop` does; `name` is its service name, as `sc query` shows. `Wait` waits for it to stop; `ForceAfter` ends its process if it hasn't, only for a service with a process of its own. With `ForceAfter`, the call is refused, with nothing sent, for a service that shares its process (`svchost`), a driver, and a service already starting or stopping, whose process ID Windows doesn't vouch for then. A service that doesn't answer the stop holds the call up: Windows gives it 30 seconds, on some machines minutes, and a cancel doesn't shorten that. The stop then counts as asked for, and `Wait` and `ForceAfter` start. `ForceAfter` then ends the process only if the service reports that it is stopping: one that hangs without reporting that is left running, and `Forced` and `Exited` are both false (`Trace` says why) (since 4.0.0-beta.22). The result's `Method` is `Methods.Service` once the stop was asked for, in an exception's `Result` too; `Methods.None` there means that nothing was asked. `Methods.Service` is only for results: in `KillOptions.Methods`, the library refuses it with `InvalidArgument` (added in 4.0.0-beta.22). A stop usually needs administrator rights; added in 4.0.0-beta.15.

`ProcessKiller.Exists(pid)` tells whether a process exists, as POSIX `kill(pid, 0)` does, without sending anything: true also for one this account can't open (another user's, or an elevated one). Added in 4.0.0-beta.16.

`ProcessKiller.SetTrace(callback)` gives the lines of the trace (`Trace`) to an `Action<TraceEvent>` instead of stderr, for a program with no stderr to look at, such as a GUI program or a service; `null` goes back to stderr. A `TraceEvent` has `ProcessId`, `Signal` (null for a service stop), `Method` (`Methods.Service` for a service stop), `Outcome` (`TraceOutcome.Delivered`, `NotAttempted`, `Failed`, `Requested`, `Unknown`), `Win32Error`, `OthersMayHaveReceived`, `ProcessNotEnded` and `Text`, the line stderr would get. There is one for the whole process. It runs on the thread that sends, before the call returns: yours, or for the async methods, the thread they run on; on several at once when several threads send. An exception from it is dropped, and the send goes on. It must not call `ProcessKiller`, and should return quickly. The library's `wk_set_trace`; added in 4.0.0-beta.22.

`ProcessKiller.SetHelperTimeout(timeout)` sets how long a send waits for a helper program to start and send the event, instead of 10 seconds: for a machine whose security software holds up new programs. `null` goes back to 10 seconds; at most an hour, and a positive time is rounded up to whole milliseconds (zero, a negative time or more is `ArgumentOutOfRangeException`). A helper that takes longer is ended, and the send fails with `KillStatus.System` (`Win32Error` 1460); no other method is tried, as the signal may have gone out. One for the whole process, for the sends that start after it returns. The library's `wk_set_helper_timeout`; added in 4.0.0-beta.24.

`ProcessKiller.Explain(pid, signal, options)` tells what `Kill` would do with the same arguments, and why, without sending anything: no helper started, no process ended. A send that would fail is the answer, not an exception: the `KillExplanation` has `Result` (the method that would go first, and `Requested`, `CtrlCIgnored`, `SentBreak`, `GuiProgram`; null when the send would fail) or `Error` (the `WindowsKillException` it would throw), `Machine` and `Subsystem` (`IMAGE_FILE_MACHINE_*` and `IMAGE_SUBSYSTEM_*` numbers, 0 if unknown), `IgnoresCtrlC` and `OthersOnConsole` (null: unknown, or not checked), and `Kernel32`, `Helper`, `Window` and `Terminate`, each a `MethodCheck` with `Check` (`KillCheck.NotTried`, `Passed`, `Unsure`, `Refused`), `Reason` and `Win32Error`. A `Result` means only that nothing seen would stop the send: `KillCheck.Unsure` marks a method only the attempt can tell about. Options `Kill` would refuse are refused here too (`KillStatus.InvalidArgument` in `Error`), `Wait`, `ForceAfter` and the tree options included (since 4.0.0-beta.24); otherwise those and `Trace` don't apply. No promise: the process can change before a send, and some things show only from a real send (whether it has a console, and who else is on it, never shows here). The [command line's `--explain`](https://github.com/ElyDotDev/windows-kill#what-would-it-do) says more. Added in 4.0.0-beta.22.

`ProcessKiller.Kill(process, …)` takes a `Process` and signals it through its handle: while that is open, its PID can't go to another process. So does `KillAsync(process, …)` (added in 4.0.0-beta.22): don't dispose the `Process` before the task completes. A process that has exited throws `WindowsKillException` with `NoSuchProcess`, as by its PID (since 4.0.0-beta.22, also for one from `Process.GetProcessById`); a `Process` that was never started throws `InvalidOperationException`. For a `Process` from `GetProcessById`, .NET opens the handle by PID, when it is first needed: if the process has exited and its PID is another process's by then, the signal goes to that one. Read `process.SafeHandle` while it runs to rule that out. .NET opens a process it didn't start with full access: one that refuses it throws `WindowsKillException` with `Permission`, from `Kill(process, …)` and `KillTree(process, …)` alike, and nothing is sent.

A signal that wasn't sent throws `WindowsKillException` (with `Status`, `Reason`, `Win32Error` and `Result`). A status this version doesn't know is `KillStatus.System`, and a reason it doesn't know keeps the library's number. With `KillStatus.System` it may have been sent all the same: `Result.Method` is then the method whose outcome is unknown, and sending again could signal the process twice. `Result` has what else is known, as `Forced` for a stopped service whose status then couldn't be read; it is null for a tree that couldn't be listed (added in 4.0.0-beta.21). A process still running after the wait is no error: `outcome.Exited` is false. Cancelling the `CancellationToken` ends the wait at once and returns the outcome, and nothing is forced after it; a token already cancelled throws `OperationCanceledException` before anything is sent, or the exception for wrong arguments, which are checked first.

If a missing process is fine, `catch (WindowsKillException e) when (e.Status == KillStatus.NoSuchProcess) { }` lets only that through. `StopService` gives the same error for a service that doesn't exist or isn't running.

| Signal | On Windows |
| --- | --- |
| `Signal.Int` | Ctrl+C. |
| `Signal.Break` | Ctrl+Break. |
| `Signal.Term` | Asks the program to close: `WM_CLOSE` to its windows, or the close event for a console program without one. It may refuse: `outcome.Requested` is true, and a wait tells you whether it exited. |
| `Signal.Close` | The console close event, as when its console window is closed. |
| `Signal.Shutdown` | The shutdown event, as when Windows shuts down or a Windows container stops. .NET apps on the Generic Host stop gracefully on it. A program without a handler for it is ended. On .NET 10, a Generic Host app gets no cleanup from `Signal.Close` or `Signal.Term`: use this or `Signal.Int`. |
| `Signal.Kill` | Ends the process at once (`TerminateProcess`), with no cleanup. Its children keep running. |

> A process started in a new process group (`CREATE_NEW_PROCESS_GROUP`) without a console of its own may ignore Ctrl+C, and the send still succeeds. The outcome's `CtrlCIgnored` is then true (when it can be read). Send `Signal.Break` to those, set `BreakIfCtrlCIgnored` to have it sent for you (`SentBreak` tells), or set `ForceAfter`. A console signal (Ctrl+C, Ctrl+Break, close, shutdown) to a GUI program runs its own Ctrl handler if it set one up (a Python signal handler does; Electron 45 didn't run its `process.on()` signal handlers); if not, Windows ends it at once (exit code 0xC000013A), with no chance to save. `GuiProgram` tells you the target was a GUI program; `Signal.Term` asks it to close instead.

> A process that lets itself be queried but not waited on (it refuses `SYNCHRONIZE`) gets a plain `Kill`, but `Wait`, `ForceAfter` and `KillTree` send it nothing and report `Permission`; in a tree, such a descendant is counted in `Unopened` and not signaled. Your process with the debug privilege turned on is never refused this way. See [Security](https://github.com/ElyDotDev/windows-kill/blob/v4.0.0-beta.27/docs/security.md#what-you-can-expect).

### Options

| `KillOptions` | |
| --- | --- |
| `Wait` | Wait for the process to exit; `outcome.Exited` tells whether it did. |
| `ForceAfter` | If it is still running this long after the signal, try to end it, through the handle held since before the signal, so never another process given its PID. If that worked, wait at least 1 s more for it to exit. `Forced` tells whether ending it was accepted, and `Exited` whether it had exited by the end of the wait. Only once the signal was delivered. The wait defaults to this + 5 s and can't be less. Trees: counted from the end of the last send attempt; a skipped `cmd.exe` is never forced. Not with `Signal.Kill`. |
| `AllowConsoleWide` | When the target can only be reached through its console, signal every process on that console, as Ctrl+C typed in it would. Not for trees. |
| `AllowEndSession` | `Signal.Term` to an app with no visible window (a tray app): ask it to close the way an installer does, with the end-session messages to its hidden windows. Without it, such an app is refused with reason `KillReason.FlagRequired`. |
| `AllowThreadQuit` | `Signal.Term` to a GUI program with no top-level window, only a message loop: post WM_QUIT to its threads, so the loop may end and it exit (wait to know). Never sent to a program with a top-level window (message-only windows don't count); a console program gets its close event instead. Without it, such a program is refused with reason `KillReason.NoWindow`; one in another session is refused with `KillReason.OtherSession` with it too. Added in 4.0.0-beta.15. |
| `AllowCritical` | Signal a critical system process too (csrss, wininit, services: its end crashes Windows). Without it, any signal to one, or to a process whose criticality can't be read, is refused with `KillStatus.ProtectedMatch`, and so is a whole tree or search that has one when it is listed: nothing is sent. Added in 4.0.0-beta.27. |
| `BreakIfCtrlCIgnored` | `Signal.Int` to a process that ignores Ctrl+C: send `Signal.Break` instead; `SentBreak` says so. A process without a Ctrl+Break handler is ended at once, with no cleanup. PowerShell (pwsh and powershell.exe) doesn't end on Ctrl+Break: it stops in its debugger and waits at a `[DBG]` prompt. Send `Signal.Close` or `Signal.Term` to end it. |
| `CtrlCExitCode` | `Signal.Kill` and `ForceAfter` end the process with exit code 0xC000013A, as Ctrl+C does, instead of 1: its parent sees it as interrupted. |
| `CloseEndsProcess` | `Signal.Close` only: wait up to this long for the close handler to return, then end the process if it's still running. Above zero (under 1 ms is 1 ms); zero throws `ArgumentOutOfRangeException`. With another signal, or for a tree, the call fails with `InvalidArgument` and sends nothing. |
| `Methods` | Delivery methods to allow: `Methods.Kernel32 \| Methods.Helper`, and so on. The default is right for nearly everyone. |
| `Trace` | Write each delivery attempt to stderr, or give it to the function set with `ProcessKiller.SetTrace`. |
| `DescendantsOnly` | Trees: signal only what's under the process; with nothing under it, `NoSuchProcess`. |

### Trees

`KillTree` signals each process on its own, deepest first, through handles held from before the first send, so a process that got a reused PID is never mistaken for a child. A process started after the listing isn't signaled, but when its parent is ended by force (`Signal.Kill` or `ForceAfter`), it is ended too (since 4.0.0-beta.22). It then comes after the given process in `Processes`, with the method `Methods.Terminate`. For Ctrl+C and Ctrl+Break, a `cmd.exe` with children is skipped: given the signal, a batch file's `cmd.exe` would stop at "Terminate batch job (Y/N)?" and wait for an answer. Left alone, it carries on when its children exit. If a child of it ends by Ctrl+C, it asks all the same, and waits; `EndBatchPrompt = true` ends it then (watched for within the wait, or for 5 s without one; reported as forced). It's off by default: an interactive `cmd.exe` looks the same, and would be closed instead of going back to its prompt. `WindowsKillException` means the tree couldn't be listed and nothing was sent. When it was listed but not every process could be signaled, `KillTree` throws `KillTreeException`, as `Process.Kill(entireProcessTree: true)` throws when not every process could be ended: an `AggregateException` with each failed process's `WindowsKillException`, and `Result`, the whole tree's outcome (the others did get the signal). Processes that couldn't be opened add one `Permission` exception with the root's ID; how many is `Result.Unopened`. A process that exited before its turn counts as done. Otherwise each process's own result is in `tree.Processes`, and `tree.Ok` tells whether all of them got it and, with a wait, exited: one still running after the wait is no error, as for `Kill` (added in 4.0.0-beta.16). For a process you started, pass its `Process` (`KillTree(process, ...)`, `KillTreeAsync(process, ...)`): while it holds its handle, its PID can't go to another process (added in 4.0.0-beta.16). That goes for a process that has exited too: the children it left running are signaled, and its own entry has `NoSuchProcess`. .NET must have opened the handle before the exit: it does for a process you start, but for one from `Process.GetProcessById` only when you read its `SafeHandle`. Without it, `KillTree` throws `WindowsKillException` with `NoSuchProcess` and sends nothing. For what your program started, pass `Process.GetCurrentProcess()` with `DescendantsOnly = true`. Under Git Bash, MSYS2 or Cygwin it misses what bash started through `sh`, a script or another MSYS program, such as npm's `npm`: [what to do](https://github.com/ElyDotDev/windows-kill/blob/v4.0.0-beta.27/docs/recipes.md#a-tree-started-from-git-bash-msys2-or-cygwin).

### Searches

`ProcessKiller.Find(new ProcessMatch { Name = "node.exe" })` picks processes by what they run or do instead of by PID: `Name`, the program's file name; `Path`, its full path; `Directory`, a folder it is in at any depth (`C:\App` finds `C:\App\bin\b.exe`, not `C:\App2\c.exe`); `CommandLine`, text its command line contains; `EnvName`, a variable in its environment (with `EnvValue`, only where it has exactly that value: Children inherit it, so a program started with `MY_JOB=123` is found with everything it started; the name is compared case ignored, as Windows does, the value exactly. Your own process and the ones that started it are skipped, as for the command line text, and so are console hosts. A process whose environment can't be read (another user's, an elevated one, a protected one) isn't found. It needs a 64-bit process on 64-bit Windows: a 32-bit one gets the system error. Nothing read, nor the value, is ever printed or returned.); `Port`, a TCP port it listens on (not clients connected to it). A process must match each one set. Case is ignored, and there are no wildcards. It returns `ProcessMatches` (dispose it): `Processes`, each a `MatchedProcess` with its `ProcessId` and a `SafeProcessHandle` held open, so its PID can't go to another process (`Kill(matched, …)` and `KillTree(matched, …)` send through it), and `Unopened`, the ones that matched by name or port but couldn't be opened. Never found: your own process, the processes that started it, PID 0 and PID 4. If one of them matches, `Find` throws `WindowsKillException` with `KillStatus.ProtectedMatch` and finds nothing; a search by `CommandLine` skips them instead, since the text is in their command lines too. A critical system process that matches always refuses the whole search, by command line too (since 4.0.0-beta.27), unless `ProcessMatch.AllowCritical` lets it be found; a send to one, or to a search's matches, needs the send's option of the same name. When who started your process can't be told (under Git Bash, MSYS2 or Cygwin, whose launcher may have exited) it throws with `KillStatus.AncestorsUnknown`, unless `AllowUnknownAncestors`. Added in 4.0.0-beta.24.

```csharp
using WindowsKill;

// Ctrl+C to what listens on port 3000; several matches are refused without All = true.
var sent = ProcessKiller.KillMatching(new ProcessMatch { Port = 3000 }, Signal.Int);
Console.WriteLine(sent.Ok);
```

`ProcessKiller.KillMatching(match, signal, options)` is the library's `wk_send_matching`: the same search, then the signal to each through the handle it holds, with one deadline for a wait and a force for them all. It returns a `KillTreeResult` with one entry per process; a process that wasn't signaled throws `KillTreeException`, as for a tree. Several matches throw `WindowsKillException` with `KillStatus.SeveralMatches`, with nothing sent, unless `All = true`, as the command line's `--all`. No match is `KillStatus.NoSuchProcess`, or `KillStatus.Permission` if some matched but couldn't be opened.

## The files

The package puts `windows_kill.dll` and its helper programs (`wk-helper-*.exe`) in `runtimes/win-<arch>/native/`. A build for one runtime (`-r win-x64`) copies them next to your program; a portable build keeps them under `runtimes/`. Either way the helpers sit beside the DLL, where the library looks for them.

## License

MIT
