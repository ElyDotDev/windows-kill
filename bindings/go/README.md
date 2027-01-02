# windows-kill for Go

[![Go Reference](https://pkg.go.dev/badge/github.com/ElyDotDev/windows-kill/bindings/go/v4.svg)](https://pkg.go.dev/github.com/ElyDotDev/windows-kill/bindings/go/v4)
[![CI](https://img.shields.io/github/actions/workflow/status/ElyDotDev/windows-kill/ci.yml?branch=develop&label=CI)](https://github.com/ElyDotDev/windows-kill/actions/workflows/ci.yml)
[![Go](https://img.shields.io/badge/Go-%E2%89%A51.21-00ADD8)](#use)
[![cgo](https://img.shields.io/badge/cgo-not%20needed-00ADD8)](#where-the-dll-comes-from)
[![Windows](https://img.shields.io/badge/Windows-amd64%20%7C%20386%20%7C%20arm64-0078D4)](#where-the-dll-comes-from)
[![License: MIT](https://img.shields.io/github/license/ElyDotDev/windows-kill)](https://github.com/ElyDotDev/windows-kill/blob/v4.0.0-beta.27/LICENSE)

Send Ctrl+C, Ctrl+Break, a console close or a window close to a Windows process, or to a whole process tree. Then wait for it to exit, and end it if it hasn't.

Windows has no `kill -INT`. A program can only send Ctrl+C to processes on its own console, all of them at once. windows-kill reaches one process on any console. The [windows-kill library](https://github.com/ElyDotDev/windows-kill), `windows_kill.dll`, does the work, and this package loads it without cgo, so no C compiler is needed.

```sh
go get github.com/ElyDotDev/windows-kill/bindings/go/v4@v4.0.0-beta.27
```

## Use

```go
import windowskill "github.com/ElyDotDev/windows-kill/bindings/go/v4"

// Ctrl+C, and wait up to 10 s for it to exit.
out, err := windowskill.Kill(ctx, pid, windowskill.SigInt, &windowskill.Options{Wait: 10 * time.Second})
if err == nil && !out.Exited {
	fmt.Println("still running")
}

// Ctrl+C; if it's still running 5 s later, end it.
out, err = windowskill.Kill(ctx, pid, windowskill.SigInt, &windowskill.Options{ForceAfter: 5 * time.Second})

// The process and everything under it, deepest first.
tree, err := windowskill.KillTree(ctx, pid, windowskill.SigInt, &windowskill.Options{Wait: 10 * time.Second})
for _, p := range tree.Processes {
	fmt.Println(p.PID, p.Skipped, p.Result, p.Err)
}
```

Cancelling `ctx` ends the wait at once, and nothing is forced after that. Go hands the cancel over from another goroutine, so a cancel at the very moment `ForceAfter` runs out may come too late to stop the force. A `ctx` that is already done sends nothing and returns its error, or the `*windowskill.Error` for wrong arguments, which are checked first. `err` is an `*windowskill.Error` (with `Status`, `Reason`, `Win32Error` and `Result`) when the signal wasn't sent. A status this version doesn't know is `System`, and a reason it doesn't know keeps the library's number. With `Status` `System` it may have been sent all the same: `Result.Method` is then the method whose outcome is unknown, and sending again could signal the process twice. `Result` has what else is known, as `Forced` for a stopped service whose status then couldn't be read (added in 4.0.0-beta.21). A process still running after the wait is no error: `out.Exited` is false.

If a missing process is fine, `var e *windowskill.Error; if errors.As(err, &e) && e.Status == windowskill.NoSuchProcess { err = nil }` lets only that through. `StopService` gives the same error for a service that doesn't exist or isn't running.

For a process you hold a handle to, `KillHandle(ctx, handle, sig, opts)`: while the handle is open, its PID can't go to another process. The handle needs `PROCESS_QUERY_LIMITED_INFORMATION` and `SYNCHRONIZE`, even without a wait, and `PROCESS_TERMINATE` to force. `KillTreeHandle` does the same for its whole tree (added in 4.0.0-beta.22).

`Exists(pid)` tells whether a process exists, as POSIX `kill(pid, 0)` does, without sending anything: true also for one this account can't open (another user's, or an elevated one). It takes no `ctx`: it only opens the process. Added in 4.0.0-beta.16.

`Explain(pid, sig, opts)` tells what `Kill` would do with the same arguments, and why, without sending anything: no helper started, no process ended. The error is the `*Error` the send is known to give (or not an `*Error`, when the library can't be loaded); the `Explanation` has the checks either way: `Result` (the method that would go first, and `Requested`, `CtrlCIgnored`, `SentBreak`, `GUIProgram`, when the send would succeed), `Machine` and `Subsystem` (`IMAGE_FILE_MACHINE_*` and `IMAGE_SUBSYSTEM_*` numbers, 0 if unknown), `IgnoresCtrlC` (with `CtrlCKnown`), `OthersOnConsole` (with `OthersChecked`, never set in this version), and `Kernel32`, `Helper`, `Window` and `Terminate`, each a `MethodCheck` with `Check` (`CheckNotTried`, `CheckPassed`, `CheckUnsure`, `CheckRefused`), `Reason` and `Win32Error`. No error means only that nothing seen would stop the send: `CheckUnsure` marks a method only the attempt can tell about. Options `Kill` would refuse are an `*Error` with `InvalidArgument` here too, `Wait`, `ForceAfter` and the tree options included (since 4.0.0-beta.24); otherwise those and `Trace` don't apply. No promise: the process can change before a send, and some things show only from a real send (whether it has a console, and who else is on it, never shows here). The [command line's `--explain`](https://github.com/ElyDotDev/windows-kill#what-would-it-do) says more. Added in 4.0.0-beta.22.

| Signal | On Windows |
| --- | --- |
| `SigInt` | Ctrl+C. |
| `SigBreak` | Ctrl+Break. |
| `SigTerm` | Asks the program to close: `WM_CLOSE` to its windows, or the close event for a console program without one. It may refuse: `out.Requested` is true, and a wait tells you whether it exited. |
| `SigClose` | The console close event, as when its console window is closed. |
| `SigShutdown` | The shutdown event, as when Windows shuts down or a Windows container stops. .NET apps on the Generic Host stop gracefully on it. A program without a handler for it is ended. |
| `SigKill` | Ends the process at once (`TerminateProcess`), with no cleanup. Its children keep running. |

> A process started in a new process group (`CREATE_NEW_PROCESS_GROUP`) without a console of its own may ignore Ctrl+C, and the send still succeeds. The outcome's `CtrlCIgnored` is then true (when it can be read). Send `SigBreak` to those, set `BreakIfCtrlCIgnored` to have it sent for you (`SentBreak` tells), or set `ForceAfter`. A console signal (Ctrl+C, Ctrl+Break, close, shutdown) to a GUI program runs its own Ctrl handler if it set one up (a Python signal handler does; Electron 45 didn't run its `process.on()` signal handlers); if not, Windows ends it at once (exit code 0xC000013A), with no chance to save. `GUIProgram` tells you the target was a GUI program; `SigTerm` asks it to close instead.

> A process that lets itself be queried but not waited on (it refuses `SYNCHRONIZE`) gets a plain `Kill`, but `Wait`, `ForceAfter` and `KillTree` send it nothing and return a permission error; in a tree, such a descendant is counted in `Unopened` and not signaled. Your process with the debug privilege turned on is never refused this way. See [Security](https://github.com/ElyDotDev/windows-kill/blob/v4.0.0-beta.27/docs/security.md#what-you-can-expect).

### Options

| Field | |
| --- | --- |
| `Wait` | Wait for the process to exit; `out.Exited` tells whether it did. Zero means not set: no wait, unless `ForceAfter` is set. `windowskill.Immediately` waits 0: it only checks whether the process has exited (added in 4.0.0-beta.23). |
| `ForceAfter` | If it is still running this long after the signal, try to end it, through the handle held since before the signal, so never another process given its PID. If that worked, wait at least 1 s more for it to exit. `Forced` tells whether ending it was accepted, and `Exited` whether it had exited by the end of the wait. Only once the signal was delivered. The wait defaults to this + 5 s and can't be less. Trees: counted from the end of the last send attempt; a skipped `cmd.exe` is never forced. Not with `SigKill`. Zero means not set: never forced. `windowskill.Immediately` forces right after the signal (added in 4.0.0-beta.23). Other negative times are an `InvalidArgument` error. |
| `AllowConsoleWide` | When the target can only be reached through its console, signal every process on that console, as Ctrl+C typed in it would. Not for trees. |
| `AllowEndSession` | `SigTerm` to an app with no visible window (a tray app): ask it to close the way an installer does, with the end-session messages to its hidden windows. Without it, such an app is refused with reason `ReasonFlagRequired`. |
| `AllowThreadQuit` | `SigTerm` to a GUI program with no top-level window, only a message loop: post WM_QUIT to its threads, so the loop may end and it exit (wait to know). Never sent to a program with a top-level window (message-only windows don't count); a console program gets its close event instead. Without it, such a program is refused with reason `ReasonNoWindow`; one in another session is refused with `ReasonOtherSession` with it too. Added in 4.0.0-beta.15. |
| `AllowCritical` | Signal a critical system process too (csrss, wininit, services: its end crashes Windows). Without it, any signal to one, or to a process whose criticality can't be read, is refused with `ProtectedMatch`, and so is a whole tree or search that has one when it is listed: nothing is sent. Added in 4.0.0-beta.27. |
| `BreakIfCtrlCIgnored` | `SigInt` to a process that ignores Ctrl+C: send `SigBreak` instead; `SentBreak` says so. A process without a Ctrl+Break handler is ended at once, with no cleanup. PowerShell (pwsh and powershell.exe) doesn't end on Ctrl+Break: it stops in its debugger and waits at a `[DBG]` prompt. Send `SigClose` or `SigTerm` to end it. |
| `CtrlCExitCode` | `SigKill` and `ForceAfter` end the process with exit code 0xC000013A, as Ctrl+C does, instead of 1: its parent sees it as interrupted. |
| `CloseEndsProcess` | `SigClose` only: wait up to this long for the close handler to return, then end the process if it's still running. Zero is not set. A positive time under 1 ms is 1 ms. With another signal, or for a tree, the call fails with `InvalidArgument` and sends nothing. |
| `Methods` | Delivery methods to allow: `MethodKernel32`, `MethodHelper`, `MethodWindow`, `MethodTerminate`. The default is right for nearly everyone. |
| `Trace` | Write each delivery attempt to stderr, or give it to the function set with `SetTrace`. |
| `DescendantsOnly` | Trees: signal only what's under the process; with nothing under it, `NoSuchProcess`. |
| `EndBatchPrompt` | Trees, for `SigInt` and `SigBreak`: a skipped `cmd.exe` asks "Terminate batch job (Y/N)?" when a child of it ends by Ctrl+C, and waits. `true` ends it then (watched for within the wait, or for 5 s without one; reported as forced). Not for an interactive `cmd.exe`, which it would close. Added in 4.0.0-beta.14. |

### Trees

`KillTree` signals each process on its own, deepest first, through handles held from before the first send, so a process that got a reused PID is never mistaken for a child. A process started after the listing isn't signaled, but when its parent is ended by force (`SigKill` or `ForceAfter`), it is ended too (since 4.0.0-beta.22). It then comes after the given process in `Processes`, with the method `MethodTerminate`. For Ctrl+C and Ctrl+Break, a `cmd.exe` with children is skipped: given the signal, a batch file's `cmd.exe` would stop at "Terminate batch job (Y/N)?" and wait for an answer. Left alone, it carries on when its children exit. If a child of it ends by Ctrl+C, it asks all the same, and waits; `EndBatchPrompt: true` ends it then (watched for within the wait, or for 5 s without one; reported as forced). It's off by default: an interactive `cmd.exe` looks the same, and would be closed instead of going back to its prompt. An error means the tree couldn't be listed and nothing was sent; each process's own result is in `tree.Processes`, and `tree.OK()` tells whether all of them got it (and, with a wait, exited). For a process you started, `KillTreeProcess(ctx, cmd.Process, ...)` takes the `*os.Process`: while it holds its handle (until `Wait` or `Release`), its PID can't go to another process (added in 4.0.0-beta.16). That goes for a process that has exited too: the children it left running are signaled, and its own entry has `NoSuchProcess`. `KillTreeHandle(ctx, handle, ...)` takes a bare handle. With Go 1.26 or later, `KillTreeProcess` sends through the process's handle; earlier versions don't give it out, so there it goes by the PID, which that handle keeps. `KillTreeHandle` refuses a handle to your own process with `InvalidArgument`, with nothing sent: for what your program started, use `KillTree` with its PID and `DescendantsOnly`. Under Git Bash, MSYS2 or Cygwin it misses what bash started through `sh`, a script or another MSYS program, such as npm's `npm`: [what to do](https://github.com/ElyDotDev/windows-kill/blob/v4.0.0-beta.27/docs/recipes.md#a-tree-started-from-git-bash-msys2-or-cygwin).

`SetTrace(fn)` gives the lines of the trace (`Trace`) to `fn` instead of stderr, for a program with no stderr to look at, such as a GUI program or a service; `SetTrace(nil)` goes back to stderr. Each is a `TraceEvent` with `PID`, `Signal` (0 for a service stop), `Method` (`MethodService` for a service stop), `Outcome` (`TraceDelivered`, `TraceNotAttempted`, `TraceFailed`, `TraceRequested`, `TraceUnknown`), `Win32Error`, `OthersMayHaveReceived`, `ProcessNotEnded` and `Text`, the line stderr would get. There is one for the whole process. `fn` runs during the call that sends, on its goroutine, before the call returns; on several at once when several goroutines send. A panic in it is recovered and dropped, and the send goes on. It must not call this package, and should return quickly. The error is the library's, when it can't be loaded, or off Windows. The library's `wk_set_trace`; added in 4.0.0-beta.22.

`SetHelperTimeout(d)` sets how long a send waits for a helper program to start and send the event, instead of 10 seconds: for a machine whose security software holds up new programs. Zero goes back to 10 seconds; at most an hour, and a positive time is rounded up to whole milliseconds (a negative or longer `d` is an `*Error` with `InvalidArgument`). A helper that takes longer is ended, and the send fails with `System` (`Win32Error` 1460); no other method is tried, as the signal may have gone out. One for the whole process, for the sends that start after it returns. Off Windows it returns an error. The library's `wk_set_helper_timeout`; added in 4.0.0-beta.24.

`StopService(ctx, name, opts)` stops a Windows service through the Service Control Manager, as `sc stop` does; `name` is its service name, as `sc query` shows. `Wait` waits for it to stop; `ForceAfter` ends its process if it hasn't, only for a service with a process of its own. With `ForceAfter`, the call is refused, with nothing sent, for a service that shares its process (`svchost`), a driver, and a service already starting or stopping, whose process ID Windows doesn't vouch for then. A service that doesn't answer the stop holds the call up: Windows gives it 30 seconds, on some machines minutes, and cancelling `ctx` doesn't shorten that. The stop then counts as asked for, and `Wait` and `ForceAfter` start. `ForceAfter` then ends the process only if the service reports that it is stopping: one that hangs without reporting that is left running, and `Forced` and `Exited` are both false (`Trace` says why) (since 4.0.0-beta.22). The result's `Method` is `MethodService` once the stop was asked for, in an error's `Result` too; 0 there means that nothing was asked. `MethodService` is only for results: in `Methods`, the library refuses it with `InvalidArgument` (added in 4.0.0-beta.22). A stop usually needs administrator rights; added in 4.0.0-beta.15.

### Searches

`Find(&windowskill.Match{Name: "node.exe"})` picks processes by what they run or do instead of by PID: `Name`, the program's file name; `Path`, its full path; `Directory`, a folder it is in at any depth (`C:\App` finds `C:\App\bin\b.exe`, not `C:\App2\c.exe`); `CommandLine`, text its command line contains; `EnvName`, a variable in its environment (with `EnvValue`, only where it has exactly that value: Children inherit it, so a program started with `MY_JOB=123` is found with everything it started; the name is compared case ignored, as Windows does, the value exactly. Your own process and the ones that started it are skipped, as for the command line text, and so are console hosts. A process whose environment can't be read (another user's, an elevated one, a protected one) isn't found. It needs a 64-bit process on 64-bit Windows: a 32-bit one gets the system error. Nothing read, nor the value, is ever printed or returned.); `Port`, a TCP port it listens on (not clients connected to it). A process must match each field that is set. Case is ignored, and there are no wildcards. It returns `*Matches` (call `Close`): `Processes`, each a `MatchedProcess` with its `PID` and a `Handle` held open, so its PID can't go to another process (pass it to `KillHandle` or `KillTreeHandle`), and `Unopened`, the ones that matched by name or port but couldn't be opened. Never found: your own process, the processes that started it, PID 0 and PID 4. If one of them matches, the error is an `*Error` with `ProtectedMatch` and nothing is found; a search by `CommandLine` skips them instead, since the text is in their command lines too. A critical system process that matches always refuses the whole search, by command line too (since 4.0.0-beta.27), unless `Match.AllowCritical` lets it be found; a send to one, or to a search's matches, needs the send's option of the same name. When who started your process can't be told (under Git Bash, MSYS2 or Cygwin, whose launcher may have exited) it is `AncestorsUnknown`, unless `AllowUnknownAncestors`. Windows only; added in 4.0.0-beta.24.

```go
import windowskill "github.com/ElyDotDev/windows-kill/bindings/go/v4"

// Ctrl+C to what listens on port 3000, then wait up to 10 s; several matches are refused without All.
m := &windowskill.Match{Port: 3000}
tree, err := windowskill.KillMatching(ctx, m, windowskill.SigInt, &windowskill.Options{Wait: 10 * time.Second})
fmt.Println(tree.OK(), err)
```

`KillMatching(ctx, match, sig, opts)` is the library's `wk_send_matching`: the same search, then the signal to each through the handle it holds, as `KillHandle` does, with one deadline for a wait and a force for them all. It returns a `KillTreeResult` with one entry per process. Several matches are an `*Error` with `SeveralMatches`, with nothing sent, unless `All`, as the command line's `--all`. No match is `NoSuchProcess`, or `Permission` if some matched but couldn't be opened.

## Where the DLL comes from

The package carries `windows_kill.dll` and its helper programs (`wk-helper-*.exe`), for amd64, 386 and arm64. On first use it writes them to `%LOCALAPPDATA%\windows-kill\go-<version>-<arch>-<hash>\` (each checked byte for byte) and loads the DLL from there; the helpers sit next to it, where the library looks for them. A process running elevated or with `uiAccess` never uses that folder, since the user's other programs can write there and could swap the DLL for one that would then run with its rights: it needs the DLL next to the program, and otherwise returns an error. Without `LOCALAPPDATA` (a service with a stripped environment, say), or if it isn't an absolute path or starts with `\\?\` or `\\.\`, it also writes nothing and returns an error: it never uses the temp folder, where other users may be able to swap the files.

A `windows_kill.dll` next to your program is used instead, with its helpers beside it, as a release zip lays them out: for programs that ship their own files and write nothing at run time. It must be the version this package is for, `windowskill.Version`; another is refused.

Building from a clone of the repository, put the DLL and helpers in `bin/<GOARCH>/` (from a release zip or your own build): the folders are empty in git. The binaries are only in the release tags (`bindings/go/v<version>`, on a commit of their own), so a fork, a branch or a pseudo-version has empty folders too. That is deliberate: no cgo and no download step, so `go get` of a tag is all it takes.

## License

MIT
