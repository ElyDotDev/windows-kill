# Which handler each signal reaches

windows-kill sends what Windows has: Ctrl+C, Ctrl+Break, the console close event, the shutdown event, and a window close. Each language runtime turns these into its own signals and events, and does something by default when the program doesn't handle them. This page says what each one does, so you can pick the signal your target will act on.

The short version: **`SIGINT` (Ctrl+C) is the one every runtime treats as "stop gracefully".** It runs Python's `KeyboardInterrupt` and `atexit`, .NET's `CancelKeyPress`, Go's `signal.Notify`, Java's shutdown hooks, and PowerShell's `finally` and `clean` blocks. Use the others when the target ignores Ctrl+C (see [Ctrl+C that seems to do nothing](../README.md#ctrlc-that-seems-to-do-nothing)) or listens for something else.

**A critical system process gets none of them.** Since 4.0.0-beta.27, a process whose end crashes Windows (`csrss.exe`, `wininit.exe`) is refused for every signal, `SIGINT` included, unless you allow it (`--allow-critical`, `WK_FLAG_ALLOW_CRITICAL`): any of them ends a program that doesn't handle it. See [security](security.md#what-you-can-expect).

## Signal numbers

The rule: a number is Windows' own where its C runtime has one (2, 15 and 21, as in Node.js and Python), otherwise POSIX's (9). Signals only windows-kill has take numbers from its own range, 0x100 to 0x1FF, which is reserved for them. 1, 3 and 6 never get a meaning other than POSIX's `SIGHUP`, `SIGQUIT` and `SIGABRT`. Elsewhere 21 is another signal (`SIGTTIN` on macOS and most Linux), so a number from there is best passed on by name. The command line takes these numbers (`-2`, `-9`, `-15`, `-21`) and the names, as POSIX `kill` does: in any case, with or without `SIG` (`-SIGINT`, `-INT`, `-int`), and after `-s` (`-s INT`, `-s SIGINT`, `-s 0`). Like POSIX's `-s`, which takes a name or 0, `-s` refuses a number: `-s 21` says to write `-21`. Each package takes its own names (see its README).

| Name | windows-kill | Linux, macOS | Windows C runtime, Node.js |
|---|---|---|---|
| `SIGINT` | 2 | 2 | 2 |
| `SIGKILL` | 9 | 9 | 9 in Node.js; none in the C runtime |
| `SIGTERM` | 15 | 15 | 15 |
| `SIGBREAK` | 21 | none (21 is `SIGTTIN` on most) | 21 |
| `SIGCLOSE` | 0x101 (257): C, Go and .NET constants only | none | none |
| `SIGSHUTDOWN` | 0x102 (258): C, Go and .NET constants only | none | none |

`SIGCLOSE` and `SIGSHUTDOWN` have no number anywhere else, so theirs come from windows-kill's own range. You always write the name: `-SIGCLOSE` on the command line, `WK_SIGCLOSE` in C, `'SIGCLOSE'` in npm and Python, `SigClose` in Go, `Signal.Close` in .NET, `Signal::Close` in Rust, `Signal.CLOSE` in Java, `-Signal SIGCLOSE` in PowerShell. 0 checks that the process exists and sends nothing (`-0`, and 0 in npm and Python, as POSIX's `kill`); the C API refuses it (use `wk_process_exists`). Every package also has it as a function: `exists` in npm, Python, Java and Rust, `Exists` in Go and .NET, `Test-Process` in PowerShell, and `wk::process_exists` in C++. Python's own `os.kill(pid, 0)` on Windows sends Ctrl+C instead, since `signal.CTRL_C_EVENT` is 0 there.

Before 4.0.0-beta.22, `SIGBREAK` was 1, `SIGCLOSE` 3 and `SIGSHUTDOWN` 6. On Linux and macOS those are `SIGHUP`, `SIGQUIT` and `SIGABRT`, so the command line now refuses `-1`, `-3` and `-6` (and `-s 1`, `-s 3`, `-s 6`) with a hint (for `-3`, often typed for a JVM's thread dump, the nearest here is Ctrl+Break: `-SIGBREAK`), and the C API refuses 1, 3 and 6 (`WK_ERR_INVALID_ARGUMENT`).

## Tested

Each target was a small program in a console of its own (Electron has none), sent each signal by `windows-kill` 4.0.0-beta.21 (x64) on Windows 11 26H2 (build 26300.10251). "Exits" means that the program ended because of the signal; "exits at once", that Windows ended it with exit code 0xC000013A and none of its code ran.

The versions: Python 3.14.11, .NET 8.0.34 and 10.0.16, Go 1.27.5, Java 21.0.13 (Temurin), PowerShell 7.7.1, Windows PowerShell 5.1.26100, Node.js 26.15.1, Rust 1.100.1 with tokio 1.54.2 and ctrlc 3.5.4, Electron 45.8.2. The programs are in [tests/handlers](../tests/handlers).

| Target | `SIGINT` (Ctrl+C) | `SIGBREAK` (Ctrl+Break) | `SIGCLOSE` (console close) | `SIGTERM` | `SIGSHUTDOWN` |
|---|---|---|---|---|---|
| Python 3.14, no handlers | `KeyboardInterrupt`, then `atexit`; exits | exits at once, no `atexit` | exits at once, no `atexit` | exits at once, no `atexit` | exits at once, no `atexit` |
| Python 3.14, `signal.signal()` for `SIGINT`, `SIGBREAK` and `SIGTERM` | the `SIGINT` handler, then `atexit`; exits | the `SIGBREAK` handler, **but only once `time.sleep()` returned** (see below) | the `SIGBREAK` handler, the same way | the `SIGBREAK` handler, the same way | the `SIGBREAK` handler, the same way |
| .NET 8, `Console.CancelKeyPress` | `CancelKeyPress` (`ControlC`); exits | `CancelKeyPress` (`ControlBreak`); exits | `ProcessExit`; exits | `ProcessExit`; exits | `ProcessExit`; exits |
| .NET 8, `PosixSignalRegistration` | `SIGINT`; exits | `SIGQUIT`; exits | `SIGHUP`, then `ProcessExit`; exits | `SIGHUP`, then `ProcessExit`; exits | `SIGTERM`, then `ProcessExit`; exits |
| .NET 8, a Generic Host app (ASP.NET Core, worker services) | graceful stop: `ApplicationStopping`, `StopAsync`; exits | graceful stop; exits | `ProcessExit` only, no graceful stop; exits | `ProcessExit` only, no graceful stop; exits | graceful stop; exits |
| .NET 10, `Console.CancelKeyPress` | `CancelKeyPress` (`ControlC`); exits | `CancelKeyPress` (`ControlBreak`); exits | **nothing runs**; exits | **nothing runs**; exits | **nothing runs**; exits |
| .NET 10, `PosixSignalRegistration` | `SIGINT`; exits | `SIGQUIT`; exits | `SIGHUP`, no `ProcessExit`; exits | `SIGHUP`, no `ProcessExit`; exits | `SIGTERM`, no `ProcessExit`; exits |
| .NET 10, a Generic Host app | graceful stop; exits | graceful stop; exits | **nothing runs**; exits | **nothing runs**; exits | graceful stop; exits |
| Go 1.27, no `signal.Notify` | exits at once | exits at once | exits at once | exits at once | exits at once |
| Go 1.27, `signal.Notify(c, os.Interrupt, syscall.SIGTERM)` | `os.Interrupt` | `os.Interrupt` | `syscall.SIGTERM` | `syscall.SIGTERM` | `syscall.SIGTERM` |
| Java 21, a shutdown hook | the hook runs; exits | **keeps running** (HotSpot prints a thread dump) | the hook runs; exits | the hook runs; exits | the hook runs; exits |
| PowerShell 7.7, a script | `clean` block, then `finally`; exits | **keeps running, in its debugger** | exits, no `finally` | exits, no `finally` | exits, no `finally` |
| Windows PowerShell 5.1, a script | `finally`; exits | **keeps running, in its debugger** | exits, no `finally` | exits, no `finally` | exits, no `finally` |
| Node.js 26, no listeners | exits at once, no `'exit'` event | exits at once | exits at once | exits at once | exits at once |
| Node.js 26, `process.on()` for `SIGINT`, `SIGBREAK`, `SIGHUP` and `SIGTERM` | `'SIGINT'` | `'SIGBREAK'` | `'SIGHUP'` | `'SIGHUP'` | **exits at once**; no listener runs |
| Rust 1.100, no handler | exits at once | exits at once | exits at once | exits at once | exits at once |
| Rust, `tokio::signal::windows` | `ctrl_c()` | `ctrl_break()` | `ctrl_close()` | `ctrl_close()` | `ctrl_shutdown()` |
| Rust, the `ctrlc` crate | its handler | its handler | its handler | its handler | its handler |
| Electron 45, a window, with or without `process.on()` for those signals | **exits at once**; no listener runs | exits at once | exits at once | the window's `close`, `window-all-closed`, `before-quit`, then the `'exit'` event; exits | exits at once |

The `SIGSHUTDOWN` column was sent the way windows-kill sends it (the target's own `CtrlRoutine`, with the shutdown event). `SIGTERM` started the close event in these console programs, in the target alone, so it reached the same handlers as `SIGCLOSE`. The result says "method: window", but nothing is sent to the console window. To a program with windows of its own (Electron, WinForms, WPF), `SIGTERM` closes those windows instead, as the user would.

Things to know:

- **Python runs a signal handler only when its main thread next runs Python code.** `time.sleep()` and most blocking calls are cut short by Ctrl+C, but not by the others: with a `SIGBREAK` handler installed, Ctrl+Break, the close event and the shutdown event waited for a 15-second sleep to end. Without any handler, Ctrl+Break and the close event end Python at once, without `atexit`. So for Python, send `SIGINT`.
- **PowerShell enters its debugger on Ctrl+Break** and waits at a `[DBG]` prompt: `--break-if-ctrl-c-ignored` doesn't end a PowerShell target. The close event and `SIGTERM` end it without running `finally` or `clean`. Send `SIGINT` to run them.
- **Java prints a thread dump on Ctrl+Break and keeps running** (unless started with `-Xrs`). That makes `windows-kill -SIGBREAK <pid>` a way to get a thread dump of a JVM running in the background.
- **.NET reports the close event as `SIGHUP`**, not `SIGTERM`, through `PosixSignalRegistration`; `ProcessExit` follows on .NET 8, not on .NET 10. `Console.CancelKeyPress` sees Ctrl+C and Ctrl+Break only.
- **.NET 10 apps on the Generic Host (ASP.NET Core, worker services) get no cleanup at all from the close event or `SIGTERM`.** .NET 10 dropped the runtime's default handlers for the close and shutdown events; the host listens for `SIGTERM`, which on Windows is the shutdown event, not the close event. Send `SIGINT`, `SIGBREAK` or `SIGSHUTDOWN` to a .NET app: each runs the host's graceful stop on .NET 8 and 10. `SIGSHUTDOWN` is the one to use when the app ignores Ctrl+C or must not take Ctrl+Break. The .NET 10 host did the same on Windows Server 2025, as a self-contained build.
- **Go** delivers Ctrl+C and Ctrl+Break as `os.Interrupt`, and the close event as `syscall.SIGTERM`. Without `signal.Notify`, each one ends the program.
- **Node.js** can listen for `'SIGTERM'` on Windows, but Windows never raises it: windows-kill's `SIGTERM` to a Node.js console program arrives as `'SIGHUP'`, like `SIGCLOSE`. `SIGSHUTDOWN` reaches no listener, so don't send it to Node.js. Under `node --watch`, Ctrl+C sent to the whole tree ran the program's `'SIGINT'` listener, but the program was gone before the listener's save of 1 second was done.
- **Electron** ran none of its main process's `process.on()` signal listeners: a console signal ended it at once. Send `SIGTERM`, which closes its windows.
- **A process in a process-isolated Windows container couldn't be signaled from the host by its PID**, only ended. In the container, `kernelbase.dll` is the image's own file, at another address than the host's, so the kernel32 method, `SIGCLOSE`, `SIGSHUTDOWN` and `SIGTERM` (to a console program) refuse with exit code 6, `routine-mismatch`, and nothing is sent: the target keeps running and doesn't crash. `--explain` foretells it. The helper is refused when it attaches to the target's console (Win32 error 5), so `SIGINT` and `SIGBREAK` end with exit code 4, `permission`. `SIGKILL --allow-terminate` ends it. Run windows-kill inside the container instead (`docker exec`): there all of them worked. Tried with windows-kill 4.0.0-beta.23 on Windows Server 2025 (Server Core, build 26100.33438), Docker 29.9.3 and `nanoserver:ltsc2025` (26100.34034), from an elevated caller. The image's revision differed from the host's: an image of the host's exact revision, a caller that isn't elevated and Hyper-V isolation weren't tried. The driver is [tests/isolation/container.ps1](../tests/isolation/container.ps1).

## A signal sent before the program is ready

A program handles a signal only once its handler is registered: by its own `SetConsoleCtrlHandler`, Python's `signal.signal()`, Node.js's `process.on('SIGINT')`, or its runtime (.NET's host, for one) as it starts. What a console signal does before that depends on what is registered by then. With nothing yet, it gets Windows' default handler, which [ends the process](https://learn.microsoft.com/en-us/windows/console/handlerroutine) at once, with no cleanup, unless it is a Ctrl+C and the process ignores those. With only the runtime's own handler, the runtime's default applies: once Python has started, a Ctrl+C before the program's `signal.signal()` raises `KeyboardInterrupt`. Either way it looks as if the program's handler didn't work, but it wasn't there yet.

In a test script, wait until the program is ready before you signal it: for a line in its log, a port that listens, or a file it writes. Have the program give that sign after it has registered its handlers, not before. A fixed sleep can be too short on a busy machine. [Test a shutdown handler on Windows CI](recipes.md#test-a-shutdown-handler-on-windows-ci) has an example.

## How long a handler has

A real console close gives the program's handler a few seconds, then Windows ends the program. windows-kill's `SIGCLOSE` runs the handler in that one process only, and Windows doesn't end the program afterwards: a handler that says "I'll handle it" can keep it running (Python above kept running until its sleep was over, and Java until its shutdown hook was done). Add `--close-ends-process` (`closeEndsProcess`) to end the program once its handler returns, or after 5 seconds if it hasn't, as a real console close would: a handler that hands its cleanup to another thread and returns gets no more time; `--close-ends-process=MS` (`closeEndsProcess: MS`) sets another limit. It goes with `SIGCLOSE` only: with another signal it is refused and nothing is sent, and so is a time of 0. In C and C++, `close_end_ms` 0 means off, and in Go a zero `CloseEndsProcess` means not set.

**Don't add it for Python or Java**: the handler that Windows calls in them returns at once, so the program was ended before Python's `signal.signal()` handler or Java's shutdown hook ran. Without it, both ran. The .NET, Go, Node.js and tokio programs above got the same handler with it as without.

Ctrl+C and Ctrl+Break have no time limit: the program decides when, or whether, to exit. `--wait` (`wait`) waits for the exit you asked for, and `--force-after` (`forceAfter`) ends a program that hasn't exited by then. Both start only once the signal went through: if it couldn't be sent, windows-kill reports that and ends nothing. `--escalate=INT:2s,BREAK:3s,KILL` gives a program several signals in turn, each with its own time, and goes on to the next one also when one couldn't be sent ([Several signals in turn](../README.md#several-signals-in-turn)).

## The program's exit code after a signal

This is the exit code of the program that got the signal, which its parent sees. windows-kill's own exit codes say whether the signal was sent; they are [in the README](../README.md#using-the-command-line).

| Exit code | What it usually means |
|---|---|
| 0 | The program handled the signal and exited normally. |
| 0xC000013A (3221225786, `STATUS_CONTROL_C_EXIT`) | Windows' default handler ended it, on Ctrl+C, Ctrl+Break or another console event. Or windows-kill did: a forced end with `--ctrl-c-exit-code`, or `--close-ends-process`. |
| 130, 143 | Some runtimes and POSIX-style wrappers exit with 128 + the signal's number: 130 for `SIGINT` (2), 143 for `SIGTERM` (15). |
| 1 | windows-kill ended it by force (`-SIGKILL`, `--force-after`, `--escalate`'s `KILL`) without `--ctrl-c-exit-code`. Many programs also exit with 1 for an error of their own. |
| 0xC0000005 (3221225477), 0xC0000409 (3221226505) | A crash: an access violation, or a stack buffer overrun or other fail-fast. It may have happened in the shutdown handler itself. |

The code alone doesn't prove that the cleanup ran, or that it didn't: Python exits with 0xC000013A after a `KeyboardInterrupt` that the program doesn't catch, also when its `finally` blocks and `atexit` ran. A program that catches it exits with its own code, such as 0. Check what the program should have saved. Some tools show these codes as negative numbers: PowerShell's `$LASTEXITCODE` is -1073741510 for 0xC000013A.

## Programs without a console

From Windows 11 24H2 and Server 2025, a console program can opt out of getting a console of its own (`consoleAllocationPolicy` set to `detached` in its manifest; PowerShell 7 does this): started from Explorer, a scheduled task or another program, it runs with no console and no window, and gets one only by inheriting its parent's. Such a program still gets every signal from a windows-kill of its own architecture (or an x64 windows-kill, for a 32-bit program; see [How it works](../README.md#how-it-works)): Ctrl+C, Ctrl+Break and the close event reach its handlers through the thread windows-kill starts in it, which needs no console, and `SIGTERM` closes its windows, or, with none, gives it the close event as it does any console program. Only `--method=helper` can't reach it, since there is no console to attach to (`not-attached`). Tested on Windows Server 2025 (build 26100) with 4.0.0-beta.18, with and without the setting, started both ways.

## Programs in a pseudoconsole

A program in Windows Terminal, VS Code's terminal or an SSH session runs in a pseudoconsole (ConPTY): a console with no window of its own, whose input and output the host program passes on. For signals it is a console like any other. Ctrl+C and Ctrl+Break reach the program both through the thread windows-kill starts in it and through the helper, which attaches to its console; a CI test (`tests/integration/launch_styles_test.cpp`) sends both signals both ways to a test program alone in a pseudoconsole. In a terminal, the shell is on that console too, so the helper refuses there unless you add `--allow-console-wide`, and even then if windows-kill runs in that same terminal tab, on the same console; the thread reaches the program alone.

**A host that hangs when it closes the pseudoconsole has its own bug.** Before Windows 11 24H2, `ClosePseudoConsole` waits until the pseudoconsole has exited, and that can wait for its last output to be read. A host that calls it on the thread that reads the output pipe, or stops reading without closing the pipe, can hang there forever, after the target has already exited on its signal. It isn't the target's fault, and windows-kill can't fix it. The host should close its end of the output pipe first, or go on reading it from another thread until the call returns ([ClosePseudoConsole](https://learn.microsoft.com/en-us/windows/console/closepseudoconsole)).

## Programs in another session

A service, an SSH session and a scheduled task that runs whether the user is logged on or not run in session 0; the user's programs run in the user's own session. Ctrl+C, Ctrl+Break and the close event reach a console program across that line, through the thread windows-kill starts in it, and so does `SIGTERM` to a console program, which gets the close event. A window doesn't: a program sees only the windows of its own session, so `SIGTERM` to a GUI program in another session finds none to close, and `--allow-thread-quit` doesn't reach it either. Since 4.0.0-beta.23 that failure has its own reason, `other-session` (`WK_REASON_OTHER_SESSION`; `no-window` before, and still when either session can't be read). Run windows-kill in the target's session to close it, or end it with `SIGKILL`. Tried on Windows 11 26H2 from SSH and from a scheduled task as SYSTEM; see [the recipe](recipes.md#signal-from-ssh-a-service-a-scheduled-task-or-another-session).
