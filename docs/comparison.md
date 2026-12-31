# windows-kill and the alternatives

You want a program on Windows to shut down the way Ctrl+C would: run its cleanup, save its state, close its connections. Here's what each common tool actually does.

| | Ctrl+C to one process | Its handlers run | Console programs | Whole process trees | Safe from PID reuse |
| --- | --- | --- | --- | --- | --- |
| **windows-kill** | yes | yes | yes | yes (`--tree`) | yes |
| `taskkill` | no | only `WM_CLOSE`, for windowed apps | only with `/F`, which kills | yes (`/T`) | no |
| `taskkill /F`, `Stop-Process` | no | no: ends it at once | yes, by killing | `/T` | no |
| Sysinternals `pskill` | no | no: ends it at once | yes, by killing | yes (`-t`) | no |
| `GenerateConsoleCtrlEvent` | no: the whole console | yes | only on your own console | no | no |
| Python `os.kill` | no: the whole console | yes for `CTRL_C_EVENT` and `CTRL_BREAK_EVENT` when the event can be sent; other values kill | your own console only | no | no |
| Node.js `process.kill` | no | no: ends it at once | yes, by killing | no | no |
| `tree-kill` (npm) | no | no: `taskkill /T /F` | yes, by killing | yes | no |
| .NET 11 `Process.Signal` | no | no: only `SIGKILL` on Windows | yes, by killing | no | yes (by handle) |
| Go `os.Process.Signal` | no | no: only `os.Kill` on Windows | yes, by killing | no | yes (by handle) |

## taskkill and Stop-Process

`taskkill /PID 4320` sends `WM_CLOSE` to the program's windows, the same as clicking X. That's fine for a window app, but a console program has no window. `taskkill /F` and PowerShell's `Stop-Process` call TerminateProcess: the program ends on the spot, with no cleanup.

windows-kill's `SIGTERM` does what taskkill does for window apps, and gives console programs their close event instead of refusing. Its `SIGINT` is the real Ctrl+C, which taskkill can't send at all.

### This process can only be terminated forcefully (with /F option)

taskkill prints this for a console program (`node`, `python`, `ffmpeg`, a server in a terminal): it has no window to send `WM_CLOSE` to, and taskkill has no other way to ask. `/F` would end it at once, with no cleanup. To let it shut down, send it Ctrl+C, or its console's close event:

```bash
windows-kill -SIGINT 4320                                 # Ctrl+C
windows-kill -SIGTERM --wait=10000 --force-after=5000 4320  # close event, then end it if it's still running
```

### Why not script taskkill

taskkill comes with every Windows, so there's nothing to install, and for a window app or a forced end it does the job. Programs that run it many times, or parse what it prints, have reported these problems:

- **`/T` asks WMI for the process list.** In [anthropics/claude-code#73785](https://github.com/anthropics/claude-code/issues/73785), a trace showed each `taskkill /T` run a full `Win32_Process` query. With about ten sessions cancelling commands several times a second, the WMI host (`WmiPrvSE.exe`) stayed at 300 to 550% CPU for a day, and other WMI clients on the machine timed out. windows-kill finds a tree's processes with a Toolhelp snapshot in its own process, without WMI.
- **Every call is a new program.** [openai/codex#33776](https://github.com/openai/codex/issues/33776) found 287 `taskkill.exe` processes still running under one app, with 302 `conhost.exe`, while the machine slowed down; the report doesn't say why they didn't exit. windows-kill's library sends from your own process; it starts a small helper only where [How it works](../README.md#how-it-works) says.
- **Git Bash rewrites `/PID`.** Run through an MSYS2 shell such as Git Bash, `/PID` looks like a path and becomes `C:/Program Files/Git/PID`, so taskkill fails ([openai/codex-plugin-cc#525](https://github.com/openai/codex-plugin-cc/issues/525)). Running taskkill without a shell avoids it. windows-kill's options start with `-`, which MSYS2 leaves alone.
- **Its messages are translated.** The same report found that matching taskkill's English text ("not found") fails on other Windows languages; its exit code (128 for no such process, per the report) is the reliable part. windows-kill's `--json` output and exit codes are the same in every language.

### Timing taskkill against windows-kill

[`scripts/bench/taskkill.ps1`](../scripts/bench/taskkill.ps1) starts its own targets and times each way of ending them, from the call until every process of the target has exited (a wait on handles it opened first). The numbers below are from one run on GitHub's `windows-latest` runner, through a workflow used only for this: Windows Server 2025 Datacenter build 26100.34034, image win25-vs2026 20261213.340.1, an AMD EPYC 9V74 with 4 logical CPUs, in a VM. taskkill.exe 10.0.26100.32860, windows-kill.exe 4.0.0-beta.22 (x64, MSVC, Release), PowerShell 7.6.11.

- The targets are one small C# program (.NET Framework), started in a console of its own with a window (minimized), in a console with no window (`CREATE_NO_WINDOW`, as programs usually start their children), or as a window program. In a tree, each process starts its children itself: 3 children (4 processes in all), 3 children with 3 each (13), or 5 with 5 each (31).
- 20 calls per cell, each on a fresh target, with the order of the methods reversed on every other round. A call failed when the tool's exit code wasn't 0, or the target was still running 10 seconds after the call (1 second after a tool that failed exited). A call was stuck when the tool itself was still running at the 10 seconds.
- taskkill and windows-kill run as programs, so their times include starting the program. `Stop-Process` runs inside the PowerShell that measures, so it starts nothing. windows-kill's library, which also starts nothing, wasn't timed.
- Graceful for windows-kill is `-SIGINT` (Ctrl+C) for a console target and `-SIGTERM` (`WM_CLOSE`) for a window target. `-SIGKILL` has `--allow-terminate`.

Median, then the fastest and the slowest, in milliseconds. One process:

| Method | Console, with a window | Console, no window | Window program |
|---|--:|--:|--:|
| `taskkill /PID` | 47 (45–84) | failed 20 of 20 | 53 (51–87) |
| `taskkill /PID /T` | 52 (51–63) | failed 20 of 20 | 57 (55–66) |
| `taskkill /PID /F` | 50 (44–67) | 44 (43–49) | 47 (45–53) |
| `taskkill /PID /T /F` | 55 (52–62) | 50 (49–57) | 53 (50–64) |
| `Stop-Process` | 7 (4–16) | 3 (3–4) | 6 (5–8) |
| windows-kill, graceful | 20 (19–25) | 19 (18–21) | 25 (23–27) |
| `windows-kill -SIGKILL` | 23 (21–39) | 18 (18–22) | 21 (20–23) |
| windows-kill `--tree`, graceful | 22 (21–29) | 21 (21–24) | 28 (26–32) |
| `windows-kill --tree -SIGKILL` | 21 (21–27) | 20 (19–23) | 23 (21–37) |

A tree (only the methods that end a whole tree):

| Method | Console, 4 | Console, 13 | Console, 31 | Console, no window, 13 | Window programs, 13 |
|---|--:|--:|--:|--:|--:|
| `taskkill /PID /T` | 60 (59–81) | 84 (80–90) | 129 (126–146) | failed 20 of 20 | 102 (100–124) |
| `taskkill /PID /T /F` | 60 (57–74) | 71 (69–87) | 89 (86–120) | 60 (58–83) | 73 (70–91) |
| windows-kill `--tree`, graceful | 28 (25–41) | 36 (34–51) | 51 (49–69) | 33 (33–41) | 72 (71–89) |
| `windows-kill --tree -SIGKILL` | 24 (23–39) | 30 (29–44) | 43 (40–55) | 29 (28–35) | 42 (39–67) |

What these runs show:

- On this runner, windows-kill.exe without `--tree` ended one process in 18 to 25 ms (median), taskkill.exe in 44 to 57 ms, graceful or forced. `Stop-Process`, which starts no program, took 3 to 7 ms.
- From 4 to 31 console processes, `taskkill /T /F` went from 60 to 89 ms and `windows-kill --tree -SIGKILL` from 24 to 43 ms.
- On a console program with no window, `taskkill /PID` printed "SUCCESS: Sent termination signal to the process", exited with 0, and the program was still running 10 seconds later, in all 20 calls. With `/T`, on one process and on the tree, it printed "could not be terminated. Reason: This process can only be terminated forcefully (with /F option)" for one process and "One or more child processes of this process were still running" for the root, and exited with 128. windows-kill's Ctrl+C ended them every time. With a console window of its own, `taskkill /PID` did end the console program.
- No call got stuck, in 940. This was an idle machine: it says nothing about the load in the reports above.

Limits: one runner type, a VM, not a desktop machine, and one target program. Absolute times depend on the hardware: an earlier run of the same benchmark, on a runner of the same image with an AMD EPYC 7763, took 1.1 to 1.5 times as long in every cell, with the same failures, and windows-kill again faster than taskkill graceful against graceful and forced against forced. Run the script yourself (`-WindowsKill path\to\windows-kill.exe`, in a desktop session) for numbers on your machine.

## GenerateConsoleCtrlEvent

This is the Windows function behind Ctrl+C. It has two catches:

- It only reaches processes on **your own** console. To signal a program in another console window, you'd have to detach from yours and attach to its, which most programs can't do safely.
- Ctrl+C can't be aimed at one process. It goes to **every** process on the console, your own program included. Aiming it at a process group only works for Ctrl+Break.

So a test runner or supervisor that calls it ends up interrupting itself, or its siblings, along with the target. windows-kill sends Ctrl+C to the one process you name, whatever console it's on, and never to the caller.

## Python's os.kill

On Windows, `os.kill(pid, signal.CTRL_C_EVENT)` and `os.kill(pid, signal.CTRL_BREAK_EVENT)` call GenerateConsoleCtrlEvent, so they have the same catches: the PID is passed on as a process group, which Windows doesn't honor for Ctrl+C: the call reports success, and Ctrl+C either hits everything on your console, your own Python included, or doesn't reach the group at all. When the event can't be sent (say, from a Python without a console), some Python versions go on to TerminateProcess, so the target is ended instead of running its handler. Any other signal value, `signal.SIGTERM` included, calls TerminateProcess with that value as the exit code.

`windows_kill.kill(pid, "SIGINT")` sends a real Ctrl+C to that process alone, and on Linux and macOS it's just `os.kill`.

### send_signal(CTRL_C_EVENT) can kill the parent too

`subprocess.Popen.send_signal(signal.CTRL_C_EVENT)` calls `os.kill(proc.pid, signal.CTRL_C_EVENT)`, with the catches above: if the child shares your console, Ctrl+C reaches every process on it, so your own Python gets `KeyboardInterrupt` too, and ends if nothing catches it. Starting the child with `CREATE_NEW_PROCESS_GROUP` keeps your Python out of it, but Windows turns Ctrl+C off in a new group, so the child doesn't get it either; only `CTRL_BREAK_EVENT` reaches it there. `send_signal(signal.SIGTERM)` is `terminate()`, which calls TerminateProcess.

`windows_kill.kill(proc, "SIGINT")` takes the `Popen` and sends Ctrl+C to that child alone, whatever console it's on, and your Python doesn't get it, so the child needs no new process group. One started with `CREATE_NEW_PROCESS_GROUP` still ignores Ctrl+C, from windows-kill too ([Ctrl+C that seems to do nothing](../README.md#ctrlc-that-seems-to-do-nothing)): send it `"SIGBREAK"`, or pass `break_if_ctrl_c_ignored=True`.

## Node.js process.kill

On Windows, Node's `process.kill(pid, 'SIGINT')` doesn't send Ctrl+C. Whatever the signal, the process is terminated at once, so its `SIGINT` handler never runs. Only signal `0`, the existence check, behaves as on Linux.

The windows-kill npm package's `kill(pid, 'SIGINT')` sends the real Ctrl+C, and on Linux and macOS it's `process.kill`.

## tree-kill

`tree-kill` is popular for ending a process with its children. On Windows it runs `taskkill /PID <pid> /T /F`, so whatever signal you pass, the whole tree is killed outright.

windows-kill's `killTree` / `kill_tree` / `--tree` sends the signal you choose to each process, deepest first, so every one gets its chance to clean up. Add `forceAfter` (or `--force-after`) to end any the signal reached that are still running a few seconds later. For Ctrl+C and Ctrl+Break, a `cmd.exe` with children is skipped, since it can go on to run the rest of its batch file once its children exit; it's never forced.

## PsKill

Sysinternals [PsKill](https://learn.microsoft.com/en-us/sysinternals/downloads/pskill) terminates processes: by PID, or every process with a given name, with their descendants (`-t`), and on another computer too (`\\computer`). Its page mentions no Ctrl+C or other way to ask a program to stop, only to kill it. windows-kill sends the signal you choose.

## pkill and pgrep

On Linux, `pkill` and `pgrep` (procps-ng) find processes by a pattern. windows-kill's searches take the place of the most used options:

| pkill, pgrep | windows-kill | The difference |
| --- | --- | --- |
| `pkill -INT -x node` | `-SIGINT --name=node.exe --all` | The whole file name with its `.exe`, case ignored. |
| `pkill node` (part of a name, or a regular expression) | not available | `--name` takes no pattern. |
| `pkill -f server.js` | `-SIGTERM --command-line=server.js --all` | Plain text anywhere in the command line, case ignored; not a regular expression. |
| `-INT`, `-TERM`, `-KILL`, `-9` | `-INT`, `-TERM`, `-KILL --allow-terminate`, `-9 --allow-terminate` | A signal must be given: there is no default. `-HUP`, `-QUIT`, `-USR1` and others that Windows has nothing for are refused. |
| `pkill -INT -x node \|\| [ $? -eq 1 ]` (none is fine too) | `-SIGINT --name=node.exe --all --ok-if-missing` | Exit code 0 when nothing matches (since 4.0.0-beta.26). Without it, 3. `pkill`'s 1 also means that it could signal none of them; here that is still a failure (4, say). |
| `pgrep -x node` | `-0 --name=node.exe --all --pids` | The PIDs alone, one per line (since 4.0.0-beta.26); without `--pids`, a sentence for each. With `--json` instead, each one's path, start time, parent and more. Exit code 3 when there is none (`pgrep`: 1). |
| `pgrep -x node > /dev/null` (only the exit code) | `-0 --name=node.exe --all --quiet` | Errors aren't printed either, but usage errors are (since 4.0.0-beta.26). |
| `pidwait -x node`, FreeBSD's `pwait 4320`, `tail --pid=4320 -f /dev/null` (wait for an exit) | `-0 --wait=60m --name=node.exe --all`, `-0 --wait=60m 4320` | Sends nothing (since 4.0.0-beta.26). There is always a limit, at most an hour; exit code 8 when it's reached. |
| `-i` | always so | |
| `-F app.pid` | `-SIGINT - < app.pid` | `-` reads PIDs from stdin (in `cmd` or bash; PowerShell has no `<`: `Get-Content app.pid \| windows-kill -SIGINT -`). |
| `-P 4320` | `-SIGINT --descendants-only 4320` | Every process under it, not only its own children. It sends: it can't list them. |
| `-u` (user), `-t` (terminal), `-n` (newest), `-o` (oldest), `-q` (a value sent with the signal) | not available yet | |

Without `--all`, several matches are refused, with their PIDs, and nothing is sent; `pkill` signals them all. windows-kill also searches by what they don't: `--port`, `--path`, `--directory` and `--env` ([By name, port or folder](../README.md#by-name-port-or-folder)).

## timeout, systemd and docker stop

On Linux, "ask, wait, then kill" is built into several tools. `--escalate` is the same for a process that already runs (since 4.0.0-beta.26):

| Elsewhere | windows-kill | The difference |
| --- | --- | --- |
| `timeout -s INT -k 5 60 app` | `--escalate=INT:5s,KILL --allow-terminate 4320` | `timeout` starts the program and counts its 60 seconds too; windows-kill signals one that runs. |
| systemd's `KillSignal=SIGINT`, `TimeoutStopSec=30`, then `SIGKILL` | `--escalate=INT:30s,KILL --allow-terminate --tree 4320` | systemd signals the unit's whole control group; `--tree` takes the process and its descendants. For a Windows service, use `--service`. |
| `docker stop -t 10` | `--escalate=TERM:10s,KILL --allow-terminate 4320` | `TERM` closes windows, or gives a console program its close event; `INT` is often the better first step. |
| `kill -INT 4320; sleep 2; kill -QUIT 4320; sleep 3; kill -KILL 4320` | `--escalate=INT:2s,BREAK:3s,KILL --allow-terminate 4320` | The next step comes as soon as the time is up, none once the process has exited, and a reused PID is never hit. |

## killport

[killport](https://github.com/jkfran/killport) 2.0.4 (Rust) ends the processes listening on a port. It takes a signal (`-s`, `SIGKILL` by default), but on Windows it ignores it and calls TerminateProcess ([`src/windows.rs`](https://github.com/jkfran/killport/blob/v2.0.4/src/windows.rs)), so `-s sigint` ends the program at once too. windows-kill's command line looks up the port too (`windows-kill -SIGINT --port=3000`, since 4.0.0-beta.22), and sends the signal you asked for; since 4.0.0-beta.24 every package has the search too (`find` and `kill_matching`, in its own naming).

## .NET and Go

.NET 11's `Process.Signal` (and `SafeProcessHandle.Signal`) sends POSIX signals on Linux and macOS; on Windows it supports only `SIGKILL`, which is TerminateProcess, and throws `PlatformNotSupportedException` for the rest. Go's `os.Process.Signal` is the same: on Windows, sending `os.Interrupt` "is not implemented", and only `os.Kill` works. The windows-kill .NET and Go packages fill that gap (`ProcessKiller.Kill(process, Signal.Int)`, `windowskill.Kill(ctx, uint32(cmd.Process.Pid), windowskill.SigInt, nil)`).

CliWrap's graceful cancellation sends Ctrl+C on Windows, but it starts every command in a new process group, and Windows turns Ctrl+C off in a new group, so the command never sees it.

## Tools that do the same job

- **dotnet-stop** 2.1.0 (a .NET tool): one process, or PIDs piped in; tries Ctrl+C through a helper, which reaches the target's whole console, then `WM_CLOSE`; waits for the exit, with an optional timeout. No other signals, no forced end, no per-process tree send.
- **process-terminator** (a Rust crate): Ctrl+C, Ctrl+Break or a window close to one process, through the caller's own console or a helper (the caller's own exe, started again); can also write to the process's stdin. One architecture: the caller's.
- **[winp](https://github.com/jenkinsci/winp)** 1.31 (Java, used by Jenkins): `WinProcess.sendCtrlC` runs a helper, `sendctrlc.exe`, that attaches to the target's console and sends Ctrl+C to the whole console ([`native/sendctrlc/main.cpp`](https://github.com/jenkinsci/winp/blob/winp-1.31/native/sendctrlc/main.cpp)), so everything else on it gets Ctrl+C too. Helpers for x86 and x64 only. `kill` and `killRecursively` call TerminateProcess, children first. No Ctrl+Break or close event.
- **[swift-subprocess](https://github.com/swiftlang/swift-subprocess)** 1.0.3 (Swift): `teardown` with `gracefulShutDown`, for a child it started, sends `WM_CLOSE` to its window, then tries Ctrl+C by attaching the caller itself to the child's console and sending to the whole console, then Ctrl+Break to the child's process group, then ends it with TerminateProcess, or ends its whole job object with `toProcessGroup` ([`Teardown.swift`](https://github.com/swiftlang/swift-subprocess/blob/1.0.3/Sources/Subprocess/Teardown.swift)). Windows allows that attach only when the caller has no console of its own, and the Ctrl+Break reaches the child only if it was started in its own process group (`createProcessGroup`) on the caller's console.
- **[send_ctrlc](https://github.com/nu11ptr/send_ctrlc)** 0.6.0 (Rust): `interrupt` and `terminate` send Ctrl+C and Ctrl+Break to a child it started, by calling GenerateConsoleCtrlEvent on the child's process group (`spawn_interruptible` starts the child in a new one) ([`src/lib.rs`](https://github.com/nu11ptr/send_ctrlc/blob/54092777ecca529e34bd08cb35669e1de793cae5/src/lib.rs)). Windows turns Ctrl+C off in a new process group, as with CliWrap above, so `interrupt` reaches only a child that turns it back on; Ctrl+Break gets through. Only children on the caller's console.

windows-kill adds Ctrl+Break, the close and shutdown events, sends across architectures (x64 to 32-bit), whole trees one process at a time, the batch-prompt and Ctrl+C-ignored cases, and the same API in eight languages and a command line.

## PID reuse

Windows hands out PIDs again soon after a process exits. A tool that looks up a PID, waits, and then kills by PID can end an unrelated program that happened to get the same number. windows-kill opens each process before signaling it and keeps that handle for the wait and any forced end, so from that moment on it only ever touches that process. The PID you pass has to be current when you call: a PID reused before windows-kill opens it reaches the new process (passing a process handle, where the API takes one, avoids even that).
