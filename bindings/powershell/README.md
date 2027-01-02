# WindowsKill for PowerShell

[![PowerShell Gallery](https://img.shields.io/powershellgallery/v/WindowsKill?include_prereleases)](https://www.powershellgallery.com/packages/WindowsKill)
[![Downloads](https://img.shields.io/powershellgallery/dt/WindowsKill)](https://www.powershellgallery.com/packages/WindowsKill)
[![CI](https://img.shields.io/github/actions/workflow/status/ElyDotDev/windows-kill/ci.yml?branch=develop&label=CI)](https://github.com/ElyDotDev/windows-kill/actions/workflows/ci.yml)
[![PowerShell](https://img.shields.io/badge/PowerShell-5.1%20%7C%207-5391FE)](#send-processsignal)
[![Windows](https://img.shields.io/badge/Windows-x64%20%7C%20x86%20%7C%20arm64-0078D4)](#how-it-works)
[![License: MIT](https://img.shields.io/github/license/ElyDotDev/windows-kill)](https://github.com/ElyDotDev/windows-kill/blob/v4.0.0-beta.27/LICENSE)

## Send Ctrl+C to another process from PowerShell

`Stop-Process` ends a process on the spot: no chance to save, flush or clean up. `Send-ProcessSignal` asks it to stop the way Ctrl+C in its window would, and only that process gets it, not the rest of its console.

```powershell
Install-Module WindowsKill -AllowPrerelease
Send-ProcessSignal -Id 1234 -Signal SIGINT -Wait 10
Get-Process node | Send-ProcessSignal -Signal SIGINT -Tree -ForceAfter 5
```

Windows PowerShell 5.1 and PowerShell 7, on x86, x64 and ARM64 Windows 10 / Server 2016 and newer.

## Send-ProcessSignal

| Parameter | |
| --- | --- |
| `-Id` | The process ID, 1 to 4294967295 (since 4.0.0-beta.23; before, at most `[int]::MaxValue`). Objects from `Get-Process` bind from the pipeline. |
| `-Name`, `-Port`, `-Path`, `-Directory`, `-CommandLine`, `-EnvName`, `-EnvValue` | Instead of `-Id`, a search (added in 4.0.0-beta.24): the processes whose program has this file name with its extension (`node.exe`, not `Get-Process`'s `node`), that listen on this TCP port, whose program is at this full path or in this folder at any depth (`C:\App` finds `C:\App\bin\b.exe`, not `C:\App2\c.exe`), whose command line contains this text, or that have the variable `-EnvName` in their environment (with `-EnvValue`, exactly that value; children inherit it, so a program started with `MY_JOB=123` is found with what it started; a process whose environment can't be read isn't found). `-EnvValue` goes on `windows-kill.exe`'s command line, where other programs can see it: use a variable that holds no secret. A process must match each one given; case is ignored, with no wildcards. Never `windows-kill` itself, a program that started it, or PID 0 or 4: if one of them matches, nothing is sent (a search by `-CommandLine` or `-EnvName` skips them instead). Nor a critical system process, without `-AllowCritical`. The command line's `--name`, `--port`, `--path`, `--directory`, `--command-line` and `--env`. |
| `-All` | Signals every process a search finds. Without it, several matches are refused, and nothing is sent. |
| `-AllowUnknownAncestors` | Searches even when who started `windows-kill` can't be told (under Git Bash, whose launcher may have exited). Without it, such a search is refused, and nothing is sent. |
| `-Signal` | `SIGINT` (Ctrl+C), `SIGBREAK` (Ctrl+Break), `SIGCLOSE` (the console close), `SIGSHUTDOWN` (the shutdown event, as when Windows shuts down: .NET apps on the Generic Host stop gracefully on it), `SIGTERM` (the default: asks the app to close, as clicking X would) or `SIGKILL` (ends it at once). |
| `-Tree` | Signals the process and all its descendants, deepest first: for a program started through `cmd /c`, `npm run` or a file watcher. A process started after they were listed isn't signaled, but when its parent is ended by force (`SIGKILL` or `-ForceAfter`), it is ended too (since 4.0.0-beta.22); such processes come after the given process in `Processes`. A `cmd.exe` with children is skipped for Ctrl+C and Ctrl+Break, so it doesn't ask "Terminate batch job?"; if a child of it ends by Ctrl+C it asks all the same, and `-EndBatchPrompt` ends it then (not for an interactive `cmd.exe`, which it would close). Under Git Bash, MSYS2 or Cygwin it misses what bash started through `sh`, a script or another MSYS program, such as npm's `npm`: [what to do](https://github.com/ElyDotDev/windows-kill/blob/v4.0.0-beta.27/docs/recipes.md#a-tree-started-from-git-bash-msys2-or-cygwin). |
| `-DescendantsOnly` | Signals only its descendants. |
| `-EndBatchPrompt` | With `-Tree` or `-DescendantsOnly`, for `SIGINT` and `SIGBREAK`: a skipped `cmd.exe` asks "Terminate batch job (Y/N)?" when a child of it ends by Ctrl+C, and waits. This ends it then, once all its children have exited, and reports it as forced. Watched for within `-Wait` (with only `-ForceAfter`, that plus 5 seconds; make `-Wait` longer than `-ForceAfter`, or a `cmd.exe` whose child was forced keeps asking), or for 5 seconds without either. Not for an interactive `cmd.exe`, which it would close. |
| `-Wait` | Seconds to wait for it to exit, at most 3600 (one hour), as `windows-kill.exe` takes (the library and the other packages take up to about 49 days). Still running then is an error. |
| `-ForceAfter` | Seconds after which a process still running is ended, at most 3600; 0 is right after the signal (allowed since 4.0.0-beta.22). Nothing is forced if the signal itself didn't get through. |
| `-AllowConsoleWide` | Lets Ctrl+C and Ctrl+Break reach the whole console when the target can't be signaled alone. |
| `-AllowEndSession` | SIGTERM to an app with no visible window (a tray app): ask it to close the way an installer does, with the end-session messages to its hidden windows. Without it, such an app is refused with reason `flag-required`. |
| `-AllowThreadQuit` | SIGTERM to a GUI program with no top-level window, only a message loop: post WM_QUIT to its threads, so the loop may end and it exit (wait to know). Never sent to a program with a top-level window (message-only windows don't count); a console program gets its close event instead. Without it, such a program is refused with reason `no-window`; one in another session is refused with `other-session` with it too. Added in 4.0.0-beta.15. |
| `-AllowCritical` | Signal a critical system process too (csrss, wininit, services: its end crashes Windows). Without it, any signal to one, or to a process whose criticality can't be read, is refused with exit code 9 (`protected-match`), and so is a whole tree or search that has one when it is listed: nothing is sent. Added in 4.0.0-beta.27. |
| `-BreakIfCtrlCIgnored` | SIGINT to a process that ignores Ctrl+C: send SIGBREAK instead; `SentBreak` says so. A process without a Ctrl+Break handler is ended at once, with no cleanup. PowerShell (pwsh and powershell.exe) doesn't end on Ctrl+Break: it stops in its debugger and waits at a `[DBG]` prompt. Send SIGCLOSE or SIGTERM to end it. |
| `-CtrlCExitCode` | `SIGKILL` and `-ForceAfter` end the process with exit code 0xC000013A, as Ctrl+C does, instead of 1: its parent sees it as interrupted. |
| `-CloseEndsProcess` | With `SIGCLOSE`, seconds to wait for its close handler to return, then end the process if it's still running, as a real console close does (Windows gives it 5). Not for trees. Before 4.0.0-beta.20, a switch that always waited 5 seconds. |
| `-HelperTimeout` | Seconds to wait for a helper process to start and send the event, instead of 10, at most 3600: for a machine whose security software holds up new programs. One that takes longer is ended, and the command fails with a system error (exit code 7, `Win32Error` 1460). Added in 4.0.0-beta.24. |
| `-Method` | Delivery methods to allow: `kernel32`, `helper`, `window`, `terminate`, one or more. The default is right for nearly everyone. Where security software blocks the usual method, `-Method helper` sends Ctrl+C and Ctrl+Break without it. Added in 4.0.0-beta.22. |
| `-Trace` | Shows each delivery attempt: on the information stream (`6>` redirects it), or in the error's message when the command fails. Each line is a record of its own, tagged `WindowsKill.Trace`: `-InformationVariable lines` collects them, and `$lines.MessageData` has the text. The lines come once the command line has ended, as its output does. Added in 4.0.0-beta.22. |

It supports `-WhatIf` and `-Confirm`.

A search gives one result, `WindowsKill.SearchResult`: `ListStatus` (`ok`, or why nothing was sent: `several-matches`, `protected-match`, `ancestors-unknown`, `no-such-process`, `permission`), `Matches` (the PIDs found), `Unopened`, `Win32Error` (the Windows error behind `ListStatus`, or 0; `$null` when it isn't known; added in 4.0.0-beta.27, as on a tree's result), `Results` (one `WindowsKill.KillResult` per process, or `WindowsKill.KillTreeResult` with `-Tree`) and `Ok`. A refused search is an error with the ID `WindowsKill.Exit9` and the category `InvalidOperation`, its result as the target object.

```powershell
Send-ProcessSignal -Port 3000 -Signal SIGINT -Wait 10
Send-ProcessSignal -CommandLine '--my-worker' -All -Signal SIGINT -Wait 10
```

Each process gives a result object (`WindowsKill.KillResult`, or `WindowsKill.KillTreeResult` with `-Tree` and `-DescendantsOnly`, whose `Processes` lists each one): `Ok`, `Pid`, `Signal`, `Method`, `Exited`, `Forced` and more, the same fields as the npm and Python packages' results. A failure is a non-terminating error whose `TargetObject` is that result; add `-ErrorAction Stop` to stop on it. The error category says what went wrong: `ObjectNotFound` (no such process), `PermissionDenied`, `OperationTimeout` (still running after `-Wait`), `InvalidArgument`.

If a missing process is fine, add `-ErrorAction Stop` and `catch { if ($_.FullyQualifiedErrorId -ne 'WindowsKill.Exit3,Send-ProcessSignal') { throw } }`: only that is let through, where `-ErrorAction SilentlyContinue` would hide every failure. With several processes from the pipeline, the first error ends the command. Don't use it with `-All` and `-Tree` or `-DescendantsOnly`: that error is the first failure's, and a match that failed for another reason may come after it.

A process started in a new process group without a console of its own (and anything it starts) ignores Ctrl+C: it is delivered and reported sent, but nothing happens: the result's `CtrlCIgnored` is true and a warning says so (when it can be read). `SIGBREAK` reaches it; `-BreakIfCtrlCIgnored` sends it in that case, and `SentBreak` says so. A console signal (Ctrl+C, Ctrl+Break, close, shutdown) to a GUI program runs its own Ctrl handler if it set one up (a Python signal handler does; Electron 45 didn't run its `process.on()` signal handlers); if not, Windows ends it at once (exit code 0xC000013A), with no chance to save. `GuiProgram` tells you the target was a GUI program; `SIGTERM` asks it to close instead.

A process that lets itself be queried but not waited on (it refuses `SYNCHRONIZE`) gets a plain `Send-ProcessSignal`, but `-Wait`, `-ForceAfter` and `-Tree` send it nothing and fail with `permission`; with `-Tree`, such a descendant is counted in `Unopened` and not signaled. Run elevated, the module isn't refused this way: `windows-kill.exe` turns on the debug privilege. See [Security](https://github.com/ElyDotDev/windows-kill/blob/v4.0.0-beta.27/docs/security.md#what-you-can-expect).

## Send-ServiceStop

Stops a Windows service through the Service Control Manager, as `Stop-Service` and `sc stop` do, then with `-Wait` waits for it to stop and with `-ForceAfter` ends its process if it hasn't (only for a service with a process of its own: for one that shares an `svchost` process, a driver, or a service already starting or stopping, it is refused and nothing is sent, so leave it out, and the service stops without that process exiting). A service that doesn't answer the stop holds the call up: Windows gives it 30 seconds, on some machines minutes. The stop then counts as asked for, and `-Wait` and `-ForceAfter` start. `-ForceAfter` then ends the process only if the service reports that it is stopping: one that hangs without reporting that is left running, and the result has `Forced` and `Exited` false, with `Win32Error` 1053 (since 4.0.0-beta.22). `-Name` is its service name, as `sc query` shows; `Get-Service` objects bind from the pipeline. `-CtrlCExitCode`, `-Trace` and the one-hour limit on both times are as above. It usually needs an elevated PowerShell, supports `-WhatIf` and `-Confirm`, and gives a `WindowsKill.StopServiceResult`: `Ok`, `Requested`, `Service`, `Pid`, `Method`, `Status`, `Win32Error`, `Exited`, `Forced`. `Method` is `service` once the stop was asked for, also when the command then failed, and `$null` if nothing was asked (added in 4.0.0-beta.22). Errors are as for `Send-ProcessSignal`: `ObjectNotFound` for a service that doesn't exist or isn't running. Added in 4.0.0-beta.15.

```powershell
Send-ServiceStop MyService -Wait 30 -ForceAfter 20
```

## Test-Process

Tells whether a process exists, as POSIX `kill(pid, 0)` does; nothing is sent. `$true` also for a process this account can't open (another user's, or an elevated one), `$false` when no process has that ID. `-Id` takes several, and from the pipeline. Added in 4.0.0-beta.16.

```powershell
if (Test-Process 1236) { Send-ProcessSignal 1236 SIGINT -Wait 10 }
```

## Get-ProcessSignalExplanation

Tells what `Send-ProcessSignal` with the same `-Signal` and options would do, and why; nothing is sent, no helper started and no process ended. It runs `windows-kill.exe --explain --json`, and returns its result: `Status`, `Method` (the one that would go first), `Reason`, `Win32Error` and `WouldSend` as the send would give them, `Machine` (`x64`, `x86`, `arm64`, `arm`), `Program` (`gui`, `console`), `CtrlCIgnored` (`$null`: unknown), and `Methods`: `Kernel32`, `Helper`, `Window` and `Terminate`, each with `Check` (`not-tried`, `passed`, `unsure`, `refused`), `Reason` and `Win32Error`. A send that would fail is the answer, not an error. `Status` `ok` means only that nothing seen would stop it: `unsure` marks a method only the attempt can tell about. No promise: the process can change before a send, and some things show only from a real send (whether it has a console, and who else is on it, never shows here). The [command line's `--explain`](https://github.com/ElyDotDev/windows-kill#what-would-it-do) says more. It takes `-AllowConsoleWide`, `-AllowEndSession`, `-AllowThreadQuit`, `-BreakIfCtrlCIgnored`, `-CtrlCExitCode`, `-CloseEndsProcess` and `-Method`, as `Send-ProcessSignal` does, and `-Wait` and `-ForceAfter`, which are checked as the send checks them (an error for what the send would refuse, such as `-ForceAfter` with `SIGKILL`), then not used (since 4.0.0-beta.24). Added in 4.0.0-beta.22.

```powershell
Get-ProcessSignalExplanation 1236 SIGINT | Select-Object Status, Method, CtrlCIgnored
```

## How it works

The module carries `windows-kill.exe` for each architecture and runs the one for your machine, with `--json`. In a 64-bit PowerShell, `wk-helper-x86.exe` next to it reaches 32-bit programs. See the [main README](https://github.com/ElyDotDev/windows-kill#readme) for what each signal does.

## Code signing policy

Free code signing provided by [SignPath.io](https://about.signpath.io/), certificate by [SignPath Foundation](https://signpath.org/). Signing is being set up, so releases are not signed yet. The files in this module are built from source in the windows-kill repository; its [code signing policy](https://github.com/ElyDotDev/windows-kill#code-signing-policy) names the team and has the privacy statement.

## License

MIT
