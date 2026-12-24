# windows-kill and the alternatives

You want a program on Windows to shut down the way Ctrl+C would: run its cleanup, save its state, close its connections. Here's what each common tool actually does.

| | Ctrl+C to one process | Its handlers run | Console programs | Whole process trees | Safe from PID reuse |
| --- | --- | --- | --- | --- | --- |
| **windows-kill** | yes | yes | yes | yes (`--tree`) | yes |
| `taskkill` | no | only `WM_CLOSE`, for windowed apps | only with `/F`, which kills | yes (`/T`) | no |
| `taskkill /F`, `Stop-Process` | no | no: ends it at once | yes, by killing | `/T` | no |
| `GenerateConsoleCtrlEvent` | no: the whole console | yes | only on your own console | no | no |
| Python `os.kill` | no: the whole console | yes for `CTRL_C_EVENT` and `CTRL_BREAK_EVENT` when the event can be sent; other values kill | your own console only | no | no |
| Node.js `process.kill` | no | no: ends it at once | yes, by killing | no | no |
| `tree-kill` (npm) | no | no: `taskkill /T /F` | yes, by killing | yes | no |
| .NET 11 `Process.Signal` | no | no: only `SIGKILL` on Windows | yes, by killing | no | yes (by handle) |
| Go `os.Process.Signal` | no | no: only `os.Kill` on Windows | yes, by killing | no | yes (by handle) |

## taskkill and Stop-Process

`taskkill /PID 4320` sends `WM_CLOSE` to the program's windows, the same as clicking X. That's fine for a window app, but a console program has no window, so taskkill tells you it "can only be terminated forcefully". `taskkill /F` and PowerShell's `Stop-Process` call TerminateProcess: the program ends on the spot, with no cleanup.

windows-kill's `SIGTERM` does what taskkill does for window apps, and gives console programs their close event instead of refusing. Its `SIGINT` is the real Ctrl+C, which taskkill can't send at all.

## GenerateConsoleCtrlEvent

This is the Windows function behind Ctrl+C. It has two catches:

- It only reaches processes on **your own** console. To signal a program in another console window, you'd have to detach from yours and attach to its, which most programs can't do safely.
- Ctrl+C can't be aimed at one process. It goes to **every** process on the console, your own program included. Aiming it at a process group only works for Ctrl+Break.

So a test runner or supervisor that calls it ends up interrupting itself, or its siblings, along with the target. windows-kill sends Ctrl+C to the one process you name, whatever console it's on, and never to the caller.

## Python's os.kill

On Windows, `os.kill(pid, signal.CTRL_C_EVENT)` and `os.kill(pid, signal.CTRL_BREAK_EVENT)` call GenerateConsoleCtrlEvent, so they have the same catches: the PID is passed on as a process group, which Windows doesn't honor for Ctrl+C: the call reports success, and Ctrl+C either hits everything on your console, your own Python included, or doesn't reach the group at all. When the event can't be sent (say, from a Python without a console), some Python versions go on to TerminateProcess, so the target is ended instead of running its handler. Any other signal value, `signal.SIGTERM` included, calls TerminateProcess with that value as the exit code.

`windows_kill.kill(pid, "SIGINT")` sends a real Ctrl+C to that process alone, and on Linux and macOS it's just `os.kill`.

## Node.js process.kill

On Windows, Node's `process.kill(pid, 'SIGINT')` doesn't send Ctrl+C. Whatever the signal, the process is terminated at once, so its `SIGINT` handler never runs. Only signal `0`, the existence check, behaves as on Linux.

The windows-kill npm package's `kill(pid, 'SIGINT')` sends the real Ctrl+C, and on Linux and macOS it's `process.kill`.

## tree-kill

`tree-kill` is popular for ending a process with its children. On Windows it runs `taskkill /PID <pid> /T /F`, so whatever signal you pass, the whole tree is killed outright.

windows-kill's `killTree` / `kill_tree` / `--tree` sends the signal you choose to each process, deepest first, so every one gets its chance to clean up. Add `forceAfter` (or `--force-after`) to end any the signal reached that are still running a few seconds later. For Ctrl+C and Ctrl+Break, a `cmd.exe` with children is skipped, since it can go on to run the rest of its batch file once its children exit; it's never forced.

## .NET and Go

.NET 11's `Process.Signal` (and `SafeProcessHandle.Signal`) sends POSIX signals on Linux and macOS; on Windows it supports only `SIGKILL`, which is TerminateProcess, and throws `PlatformNotSupportedException` for the rest. Go's `os.Process.Signal` is the same: on Windows, sending `os.Interrupt` "is not implemented", and only `os.Kill` works. The windows-kill .NET and Go packages fill that gap (`ProcessKiller.Kill(process, Signal.Int)`, `windowskill.Kill(ctx, uint32(cmd.Process.Pid), windowskill.SigInt, nil)`).

CliWrap's graceful cancellation sends Ctrl+C on Windows, but it starts every command in a new process group, and Windows turns Ctrl+C off in a new group, so the command never sees it.

## Tools that do the same job

- **dotnet-stop** 2.1.0 (a .NET tool): one process, or PIDs piped in; tries Ctrl+C through a helper, which reaches the target's whole console, then `WM_CLOSE`; waits for the exit, with an optional timeout. No other signals, no forced end, no per-process tree send.
- **process-terminator** (a Rust crate): Ctrl+C, Ctrl+Break or a window close to one process, through the caller's own console or a helper (the caller's own exe, started again); can also write to the process's stdin. One architecture: the caller's.

windows-kill adds Ctrl+Break, the close and shutdown events, sends across architectures (x64 to 32-bit), whole trees one process at a time, the batch-prompt and Ctrl+C-ignored cases, and the same API in eight languages and a command line.

## PID reuse

Windows hands out PIDs again soon after a process exits. A tool that looks up a PID, waits, and then kills by PID can end an unrelated program that happened to get the same number. windows-kill opens each process before signaling it and keeps that handle for the wait and any forced end, so from that moment on it only ever touches that process. The PID you pass has to be current when you call: a PID reused before windows-kill opens it reaches the new process (passing a process handle, where the API takes one, avoids even that).
