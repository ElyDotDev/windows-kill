# windows-kill
<picture>
  <source media="(prefers-color-scheme: dark)" srcset="resources/header-dark.svg">
  <img alt="windows-kill – Send signal to process by PID in Windows, like POSIX kill" src="resources/header-light.svg">
</picture>

### Send signal to process by PID in Windows, like POSIX kill

[![CI](https://img.shields.io/github/actions/workflow/status/ElyDotDev/windows-kill/ci.yml?branch=develop&label=CI)](https://github.com/ElyDotDev/windows-kill/actions/workflows/ci.yml) [![Release](https://img.shields.io/github/v/release/ElyDotDev/windows-kill?include_prereleases)](https://github.com/ElyDotDev/windows-kill/releases) [![npm](https://img.shields.io/npm/v/windows-kill/next)](https://www.npmjs.com/package/windows-kill) [![PyPI](https://img.shields.io/pypi/v/windows-kill)](https://pypi.org/project/windows-kill/) [![crates.io](https://img.shields.io/crates/v/windows-kill)](https://crates.io/crates/windows-kill) [![NuGet](https://img.shields.io/nuget/vpre/WindowsKill)](https://www.nuget.org/packages/WindowsKill) [![PowerShell Gallery](https://img.shields.io/powershellgallery/v/WindowsKill?include_prereleases)](https://www.powershellgallery.com/packages/WindowsKill) [![Maven Central](https://img.shields.io/maven-central/v/io.github.elydotdev/windows-kill)](https://central.sonatype.com/artifact/io.github.elydotdev/windows-kill) [![Go Reference](https://pkg.go.dev/badge/github.com/ElyDotDev/windows-kill/bindings/go/v4.svg)](https://pkg.go.dev/github.com/ElyDotDev/windows-kill/bindings/go/v4) [![codecov](https://img.shields.io/codecov/c/github/ElyDotDev/windows-kill/develop?label=codecov)](https://codecov.io/gh/ElyDotDev/windows-kill) [![Quality Gate](https://img.shields.io/sonar/quality_gate/ElyDotDev_windows-kill?server=https%3A%2F%2Fsonarcloud.io&label=quality%20gate)](https://sonarcloud.io/summary/new_code?id=ElyDotDev_windows-kill) [![Coverity Scan](https://img.shields.io/coverity/scan/33436)](https://scan.coverity.com/projects/elydotdev-windows-kill) [![OpenSSF Best Practices](https://img.shields.io/cii/level/17992?label=OpenSSF%20best%20practices)](https://www.bestpractices.dev/projects/17992) [![OpenSSF Scorecard](https://img.shields.io/ossf-scorecard/github.com/ElyDotDev/windows-kill?label=OpenSSF%20Scorecard)](https://scorecard.dev/viewer/?uri=github.com/ElyDotDev/windows-kill) [![License: MIT](https://img.shields.io/github/license/ElyDotDev/windows-kill)](LICENSE)

On Linux and macOS, `kill -INT 1234` politely asks a program to stop, and the program gets a chance to clean up. Windows has nothing like it. Its own tools either end the process on the spot or send Ctrl+C to a whole console at once. **windows-kill** sends Ctrl+C, Ctrl+Break and friends to just the process you name, so its handlers run as if you had pressed the keys in its window.

```
windows-kill -SIGINT 4320
```

## Common jobs

```bash
windows-kill -SIGINT 4320                                      # Ctrl+C to one process
windows-kill -SIGINT --tree --force-after=5000 4320            # a whole `npm run` tree; after 5 s, end those that got it and still run
windows-kill -SIGINT --port=3000                               # whatever listens on TCP port 3000
windows-kill -SIGINT --port=3000 --ok-if-missing               # the same, and exit code 0 if nothing listens there
windows-kill -SIGINT --name=node.exe --all                     # every node.exe
windows-kill -SIGTERM --wait=10000 --force-after=8000 4320     # ask an app to close, end it after 8 s
windows-kill -SIGINT --wait=10000 4320                         # Ctrl+C, then wait for it to exit (exit code 8: still running)
windows-kill --service=MyService --wait=30000                  # stop a Windows service
windows-kill -0 --name=node.exe --all --pids                   # list the PIDs a search finds; nothing is sent
windows-kill --explain -SIGINT 4320                            # what would it do, and why? nothing is sent
```

More, job by job: [Recipes](docs/recipes.md). Every option: [Using the command line](#using-the-command-line).

## Why I wrote it
I'm a Node.js developer. Node can send signals to other processes by PID, and that works great on Linux and macOS. On Windows, though, sending even `SIGINT` or `SIGBREAK` (which Node says are supported there) kills the process immediately, handlers or not. One of my projects really needed graceful signals, so I went looking.

I found [SendSignal](https://web.archive.org/web/20190419221403/http://www.latenighthacking.com/projects/2003/sendSignal/), a project from 2003 that only did Ctrl+Break and only on 32-bit Windows, and an [enhanced version](https://github.com/walware/statet/tree/master/de.walware.statet.r.console.core/cppSendSignal) that added 64-bit but only did Ctrl+C. So I wrote a library that does both, on both. That library grew into what you see here: windows-kill 4.0, a C library with a command-line tool, and packages on top for npm, Python, Rust, Go, .NET, Java and PowerShell, plus a C++ header.

## What it can do
- **Ctrl+C (`SIGINT`) and Ctrl+Break (`SIGBREAK`)** to one process, without touching anything else on its console.
- **A console close (`SIGCLOSE`)**, as if the window's X was clicked, again to that process alone.
- **A shutdown event (`SIGSHUTDOWN`)**, as when Windows shuts down or a Windows container stops: the one .NET apps on the Generic Host (ASP.NET Core, worker services) stop gracefully on, besides Ctrl+C.
- **A polite close request (`SIGTERM`)**: closes the app's windows, the way clicking X would. The app may say no.
- **Ending a process (`SIGKILL`)**, when you really mean it.
- **Whole process trees** (`--tree`), for when the PID you have belongs to `cmd /c`, `npm run` or a file watcher rather than the program itself.
- **x86, x64 and ARM64**, on Windows 10 / Server 2016 and newer. Server 2016 stays supported for all of 4.x, also after Microsoft's own support for it ends.
- **Nano Server containers** (ltsc2022, ltsc2025): the x64 command line runs there and sends Ctrl+C and Ctrl+Break, through both kernel32 and the helper. 32-bit builds don't start, since Nano Server has no WoW64. ARM64, Hyper-V isolation and the language packages haven't been tried there. Run it inside the container (`docker exec`): from the host, a process-isolated container's process got only a forced end in our test (see [Which handler each signal reaches](docs/signals.md)).

## Get it
- **Command line:** download the zip for your machine from the [releases page](https://github.com/ElyDotDev/windows-kill/releases). `windows-kill.exe` runs on its own, so you can copy just that file wherever you like. (On x64, keep `wk-helper-x86.exe` next to it if you want to signal 32-bit programs.)
- **Node.js and Electron:** `npm install windows-kill@next`, for Node.js 22.12 or newer. It has no install script. A later 4.x may drop a Node.js version whose support has ended. It also gives you the `windows-kill` command, so `npx windows-kill@next -SIGINT 1234` works with nothing installed. See [bindings/node](bindings/node#readme).
- **Python:** `pip install --pre windows-kill`. On Windows, this also gives you the `windows-kill` command. See [bindings/python](bindings/python#readme).
- **Rust:** the `windows-kill` crate on crates.io. See [bindings/rust](bindings/rust#readme).
- **Go:** `github.com/ElyDotDev/windows-kill/bindings/go/v4`, without cgo. See [bindings/go](bindings/go#readme).
- **.NET:** `dotnet add package WindowsKill --prerelease`, the `WindowsKill` package on NuGet. See [bindings/dotnet](bindings/dotnet#readme).
- **Java:** `io.github.elydotdev:windows-kill`, Java 8 and later, on Maven Central from 4.0.0-beta.20 on. See [bindings/java](bindings/java#readme).
- **PowerShell:** the `WindowsKill` module, then `Send-ProcessSignal`, in Windows PowerShell 5.1 and PowerShell 7; on the PowerShell Gallery (`Install-Module WindowsKill -AllowPrerelease`) from 4.0.0-beta.20 on. See [bindings/powershell](bindings/powershell#readme).
- **C and C++:** the zips include the DLL, its import library and the headers. See [Library](#library) below.

Every one of these is maintained here and equally supported: built and tested on every change, and released together with the library, at the same version.

4.0.0 is in beta (4.0.0-beta.27), so details may still change before the final release.

**Why the releases go from beta.8 to beta.20:** we had said that releases from beta.9 on would be code-signed. Signing isn't ready yet, so we didn't publish beta.9 to beta.19. Beta.20 includes everything in them, and it isn't signed either; see the [code signing policy](#code-signing-policy).

Every file on the [releases page](https://github.com/ElyDotDev/windows-kill/releases), and every package in the registries, is built from this repository, and you can check that yourself: `gh attestation verify <file> --repo ElyDotDev/windows-kill` ([which file, for each package](docs/security.md#checking-a-download)). `SHA256SUMS.txt` in each release has the checksums.

Wondering how it differs from `taskkill`, `os.kill`, `process.kill` or `tree-kill`? See [docs/comparison.md](docs/comparison.md).

An AI coding agent that stops processes on Windows can load the Agent Skill in [skills/stopping-windows-processes](skills/stopping-windows-processes/SKILL.md): it picks the process the agent started (never one found by name, nor the agent itself), asks before it forces, and checks the result.

Coming from 1.x? See [docs/migration-from-v1.md](docs/migration-from-v1.md) and the [changelog](CHANGELOG.md).

## Using the command line
It works like POSIX `kill`: a signal and a PID. Signal names go in any case, with or without `SIG`, and after `-s`. It tells you whether the signal got there, and `windows-kill -h` lists every option. The exit code says what happened:

| Code | Meaning |
|---|---|
| 0 | Sent. |
| 1 | Usage error. |
| 2 | Invalid argument. |
| 3 | No such process. A search that finds nothing is 3, and so is `--descendants-only` with no child processes. With `--ok-if-missing`, 0 instead. |
| 4 | Permission denied. |
| 5 | The target isn't attached to a console. |
| 6 | No delivery method worked. |
| 7 | System error. |
| 8 | Still running: after `--wait` or `--escalate`'s last step, or `-SIGCLOSE --close-ends-process` couldn't end it. |
| 9 | Refused for safety, nothing sent: a search found several processes without `--all`, or a process found or given is windows-kill itself, one that started it, or PID 0 or 4, or who started it can't be told (see [By name, port or folder](#by-name-port-or-folder)); or a process is a critical system process (see [Critical system processes](#critical-system-processes)). |

With several processes, as with `--tree`, `--descendants-only` or a search with `--all`, it's 0 only if every process got the signal (one that exited meanwhile counts), otherwise the first failure's code. With `-0 --wait`, it's 0 only if every one has exited, and with `--escalate` too ([its exit codes](#several-signals-in-turn)). With `--explain`, it's the code a send is known to fail with (3, 4, 6 or 7, never 5), otherwise 0.

```bash
windows-kill -SIGINT 4320       # Ctrl+C          (or -2, -INT, -int, -s INT)
windows-kill -SIGBREAK 4320     # Ctrl+Break      (or -21)
windows-kill -SIGCLOSE 4320     # console close
windows-kill -SIGSHUTDOWN 4320  # shutdown event
windows-kill -SIGTERM 4320 --wait=5s            # ask it to close, wait up to 5 s for it to exit
windows-kill -SIGINT --force-after=5s 4320       # Ctrl+C; if it's still running 5 s later, end it
windows-kill "--escalate=INT:2s,BREAK:3s,KILL" --allow-terminate 4320   # Ctrl+C, then Ctrl+Break, then end it
windows-kill --allow-terminate -SIGKILL 4320     # end it now, no cleanup
windows-kill -0 4320            # does it exist? exit 0 if so, 3 if not; nothing is sent
windows-kill -0 --wait=30s 4320 # wait up to 30 s for it to exit: 0 once it has, 8 if it's still running; nothing is sent
windows-kill -SIGINT --port=3000              # the process that listens on TCP port 3000
windows-kill -SIGINT --name=myserver.exe      # by program name (several are refused without --all)
windows-kill -SIGINT --env=MY_JOB=123 --all   # everything started with MY_JOB=123 in its environment
windows-kill --explain -SIGINT 4320   # what would that do, and why? nothing is sent
windows-kill -l                 # list the signals and their numbers (see docs/signals.md)
windows-kill --version
windows-kill -SIGINT --json 4320   # the result as one line of JSON, for scripts
windows-kill -0 --quiet 4320       # no output: only the exit code tells
```

`--wait`, `--force-after`, `--close-ends-process` and `--helper-timeout` take a whole number of milliseconds, or since 4.0.0-beta.26 a whole number with a unit right after it: `500ms`, `30s` or `5m`, in lowercase. There are no decimals, no combined times (`90s`, not `1m30s`) and no hours: the longest time is one hour, `60m`. `--json` always gives milliseconds.

### Wait for a process without a signal
`-0 --wait=MS` (since 4.0.0-beta.26) sends nothing and waits for the process to exit, for when something else asked it to stop. The exit code is 0 once it has exited, 8 if it's still running when the time is up, and 3 if it was already gone when the command looked, just after it started.

```bash
windows-kill -0 --wait=30s 4320                        # one process
windows-kill -0 --wait=30s --tree 4320                 # it and everything under it
windows-kill -0 --wait=30s --name=node.exe --all       # every node.exe there is now
```

- **What it waits for:** the processes there when it starts, all by one deadline. With `--tree` or `--descendants-only`, that is every process in the tree when it is listed, just after the command starts. One started later isn't waited for, nor one whose parent in the tree had already exited by then, since nothing links it to the tree any more: exit code 0 says nothing of those. So start the wait before you ask the program to stop, and leave it a moment, as nothing tells when the listing is done. PIDs from stdin (`-`) work too.
- **A reused PID can't confuse it.** Each process is opened before the wait and held during it. A process that lets no one wait on it is reported as `permission` (exit code 4).
- **`--json`** has `exited` for each process, as after a send, and a search's matches keep their details, except with `--tree` or `--descendants-only`. `--quiet` works as always. `--pids` doesn't go with `--wait`, nor does any option of a send, `--force-after` included.
- In C it is `wk_open_process` and `wk_wait_handles`. The npm and Python packages' `windows-kill` commands take it too; the packages' functions don't have it yet.
### Nothing to stop is fine
"Stop whatever holds port 3000, if anything", before a dev server starts: `--ok-if-missing` (since 4.0.0-beta.26) makes the exit code 0 instead of 3 when there is nothing to signal, so a script needn't sort out the 3 itself.

```bash
windows-kill -SIGINT --port=3000 --force-after=3s --ok-if-missing
```

- **What counts:** a search with no match, a PID that doesn't exist (with `--tree` too), and `--descendants-only` with no child processes. Of several PIDs from stdin (`-`), the missing ones don't count, and the exit code is the first other failure's, or 0. An empty stdin is still a usage error.
- **Only the exit code changes.** The text still says that nothing matched, and `--json` is the same: `status` or `list_status` is `no-such-process`, and `ok` is `false`, also for PIDs from stdin when only some are missing. Every other exit code stays: 4 for a match this account can't open, say, or 9 for several.
- **`--explain`** gives the code the send would give, so 0 too.
- **Not with `-0`,** with or without `--wait`, whose exit code is the answer, **nor with `--service`,** where a service that doesn't exist is more likely a wrong name: both are usage errors.

The npm and Python packages' `windows-kill` commands take it too. The packages' functions have no such option: a missing process is an error there, and each package's README shows how to let only that one through.

### Stability in 4.x
Scripts can rely on the exit codes, the option names and the `--json` keys: they don't change within 4.x. This is the command line's side of the library's 4.x promise in [`include/windows_kill.h`](include/windows_kill.h). A later 4.x may add `--json` keys and new values (statuses, reasons), so ignore keys you don't know, and treat a value you don't know as an error. The text meant for people, the messages on stderr and `-h`, isn't part of it and may change: [don't match it](docs/migration-from-v1.md#the-text-and-the-pid-check).

### Output for scripts
- **`--json`**: the result as one JSON object on stdout. Messages about the send aren't printed; usage errors still go to stderr.
- **`--pids`** (since 4.0.0-beta.26): with `-0` and a search, only the PIDs found, one per line. Errors go to stderr, so stdout holds nothing else. Several matches still need `--all`. Not with `--wait`. Not with a signal: with `--json`, a send to what a search finds has the PIDs in `matches`, and a send to one PID has it in `pid`.
- **`--quiet`** (since 4.0.0-beta.26): nothing about the result, on stdout or stderr: only the exit code tells. It goes with everything but `--json` and `--pids`. Usage errors (exit 1) are still printed, and so are the lines `--trace` asks for.

### Ctrl+C that seems to do nothing
Some processes ignore Ctrl+C on purpose: anything started in a new process group without a console of its own (`CREATE_NEW_PROCESS_GROUP`, or Node's `spawn(..., { detached: true })`), everything those start, and programs launched from MSYS2's shell. windows-kill delivers it, but the program shrugs; since 4.0.0-beta.11 the result says so (`ctrl_c_ignored` and the like, and a warning from the command line). Send `SIGBREAK` to those instead, or, since 4.0.0-beta.12, let windows-kill do it: `--break-if-ctrl-c-ignored` (`WK_FLAG_BREAK_IF_CTRL_C_IGNORED`, `break_if_ctrl_c_ignored` and the like) sends Ctrl+Break when the target ignores Ctrl+C, and `sent_break` says so. The command line's text then says `type: SIGBREAK`, while its `--json` keeps the signal asked for, `"signal":"SIGINT"`, with `"sent_break":true`. A process without a Ctrl+Break handler is ended at once, with no cleanup. PowerShell (pwsh and powershell.exe) doesn't end on Ctrl+Break: it stops in its debugger and waits at a `[DBG]` prompt. Send `SIGCLOSE` or `SIGTERM` to end it. A console signal (Ctrl+C, Ctrl+Break, close, shutdown) to a GUI program runs its own Ctrl handler if it set one up (a Python signal handler does; Electron 45 didn't run its `process.on()` signal handlers); if not, Windows ends it at once (exit code 0xC000013A), with no chance to save. Since 4.0.0-beta.16, `gui_program` (and the like) tells you the target was a GUI program; `SIGTERM` asks it to close instead.

### What would it do?
`--explain` looks at the process and says what the same command without it would do, and sends nothing: no signal, no helper started, no process ended.

```
> windows-kill --explain -SIGINT 4320
PID 4320: 64-bit console program. It ignores Ctrl+C.
Would send SIGINT with: kernel32. Nothing would happen: use -SIGBREAK, or --break-if-ctrl-c-ignored.
  kernel32   would be tried first
  helper     would be tried if those before it fail; only the attempt tells whether it works
  window     would not send (not-supported)
  terminate  not enabled
Others on its console: not checked.
Nothing was sent.
```

The exit code is the one the send would fail with, 3, 4, 6, 7 (a system error: the process couldn't be opened for a reason other than access) or 9 (a critical system process), or 0 if nothing seen would stop it. That is no promise: the process can change in between, and some things show only from a real send. Whether the process has a console, and who else is on it, is one, so `--explain` never gives 5. A method marked "only the attempt tells whether it works" (`unsure` in the JSON) may fail that way: always `helper`, a 32-bit program's Ctrl events and console close from the 64-bit tool, and `window` for a program with higher rights than the tool, since Windows may refuse to pass it window messages. With `--json` it prints one line of JSON with `"sent":false`, and no `ok`. It explains one send to one PID, so it doesn't go with the tree options, `--service`, `--trace`, `-0`, a search or `-`. `--wait` and `--force-after` are checked as for the send (a usage error for what the send would refuse, such as `--force-after` with `-SIGKILL`), then not used (since 4.0.0-beta.24; before, they were refused). `--helper-timeout` is checked too, then not used: explain starts no helper. In C it is `wk_explain`, in C++ `wk::explain`, and in the packages `explain` (npm, Python, Rust), `Explain` (Go), `ProcessKiller.Explain` (.NET), `ProcessKiller.explain` (Java) and `Get-ProcessSignalExplanation` (PowerShell); Python's `windows-kill` command takes `--explain` too.

### Closing a console program
`SIGCLOSE` runs the program's close handler, exactly as if its console window had been closed, but only in that one process. If the handler says "I'll handle it" and keeps running, add `--close-ends-process`: the tool waits up to 5 seconds (or `--close-ends-process=MS`) for the handler to return, then ends the program if it's still running, just like a real console close. Cleanup has to happen inside the handler. Don't add it for Python or Java, whose cleanup runs after the handler: it ends them first (see [How long a handler has](docs/signals.md#how-long-a-handler-has)).

### Asking a window app to close
`SIGTERM` closes the app's windows, as clicking X would; a console program without a window gets its close event instead. An app with no visible window (a tray app) can be asked to close the way an installer asks it, with `--allow-end-session`; a program with no window at all, only a message loop, can be ended through that loop with `--allow-thread-quit` (WM_QUIT). A window in another session (the user's desktop, signaled from a service, SSH or a scheduled task in session 0) can't be reached: that fails with `other-session` ([what works instead](docs/recipes.md#signal-from-ssh-a-service-a-scheduled-task-or-another-session)). The app may ask "Save changes?" or simply refuse. Add `--wait=MS` to wait for it to exit; the tool returns 8 if it's still running after that.

### Asking nicely, then insisting
`--force-after=MS` sends the signal, and if the process is still running MS milliseconds later, tries to end it. That can fail (a process may refuse the right to be ended); the failure is reported, and the process keeps running. It's the usual "Ctrl+C, then kill" without a script around it, and safer: the process is held from before the signal, so the forced end can't hit a new process that got the same PID. With `--tree`, MS counts from the end of the last send attempt, and every process the signal reached that is still running by then is ended, except a skipped `cmd.exe` (see below), which is never signaled or forced: it goes on when its children exit, and may not exit itself. A process the signal couldn't be sent to is reported, and never forced. A forced process exits with code 1; with `--ctrl-c-exit-code` (with `-SIGKILL` too) it exits with 0xC000013A, the code Ctrl+C gives, so a parent that checks sees it as interrupted. `--wait` and `--force-after` take at most 3600000 ms (one hour), as do Python's `windows-kill` command and PowerShell's `-Wait` and `-ForceAfter`; the library (`WK_MAX_WAIT`) and the other packages' options take up to 4294967294 ms, about 49 days.

### Several signals in turn
`--escalate=INT:2s,BREAK:3s,KILL` (since 4.0.0-beta.26) takes the place of the signal: Ctrl+C, then after 2 seconds Ctrl+Break, then after 3 more a forced end, each only if the process is still running. The usual reason is a hung program in CI: a JVM prints a thread dump on Ctrl+Break before it is ended ([recipe](docs/recipes.md#get-a-thread-dump-then-stop-it)).

```bash
windows-kill "--escalate=INT:2s,BREAK:3s,KILL" --allow-terminate 4320
windows-kill "--escalate=INT:10s,INT:5s,CLOSE:5s" 4320          # Ctrl+C twice, then the close event; never by force
windows-kill "--escalate=TERM:10s,KILL:10s" --allow-terminate --tree 4320
```

- **A step is a signal's name and a time,** `INT:2s`: how long the process has to exit before the next step. The time is as for `--wait`: milliseconds or with a unit, from 0 to one hour. Up to 16 steps, and a signal can come twice: many programs stop at once on a second Ctrl+C. `KILL` can only be the last step, needs `--allow-terminate`, and waits 5 seconds for the exit unless told otherwise.
- **The process is held from before the first signal to the end,** so no step can reach a new process that got the same PID. Once it has exited, nothing more is sent.
- **A step that can't be sent** (`BREAK` to a program without a console, say) is reported, and the next step still goes to that process. If the step reached no process, the next one comes at once; if it reached another one (with `--tree`, say), the step's wait for that one comes first. A skipped `cmd.exe` (below) is waited for too, unless the signal couldn't be sent to a process under it. That is unlike `--force-after`, which never ends a process the signal didn't reach.
- **With `--tree`, `--descendants-only`, a search or PIDs from stdin,** each step goes to every process still running, then there is one wait for them all. The trees are listed once, before the first step. A `cmd.exe` with child processes is skipped by the `INT` and `BREAK` steps ([why](#terminate-batch-job-yn)) and waited for; any other step goes to it, so a last `KILL` ends one left at its question. `--end-batch-prompt` ends it in the step it asks in.
- **The exit code** is 0 once every process has exited, whatever became of the single steps, and 8 if one is still running. If the last step itself couldn't be sent, it is that failure's code.
- **`--json`** gives each process its last step's result, with the usual fields (`signal` is that step's), and after them `skipped`, `ended_by` (the signal it exited after, or `null`) and `steps`: the result of every step that was run for it, in order, each with its own `exited`. With several processes, the object around them is that of `--tree` or a search, and its `signal` is the first step's. With a search and `--tree` together, `results` has one entry per process, not one per tree.
- It goes with no other signal, nor `-0`, `--wait`, `--force-after`, `--close-ends-process`, `--explain` or `--service`.
- In C it is `wk_escalate`, in C++ `wk::escalate`. The npm and Python packages' `windows-kill` commands take it too; the packages' functions don't have it yet.

### Windows services
`--service=NAME` stops a Windows service through the Service Control Manager, as `sc stop` does; NAME is its service name, as `sc query` shows. `--wait=MS` waits for it to stop, and `--force-after=MS` ends its process if it hasn't by then, only for a service with a process of its own. For a service that shares an `svchost` process, `--force-after` is refused and nothing is sent: leave it out, and the service stops without that process exiting. It is also refused for a service already starting or stopping, since Windows doesn't vouch for its process ID then. A service that doesn't answer the stop holds the call up: Windows gives it 30 seconds, on some machines minutes. The stop then counts as asked for, and `--wait` and `--force-after` start. `--force-after` then ends the process only if the service reports that it is stopping: one that hangs without reporting that is left running, and `--json` has `forced` and `exited` false, with `win32_error` 1053 (since 4.0.0-beta.22). It usually needs an elevated prompt. With `--json`, `method` is `"service"` once the stop was asked for, also when the command then failed, and `null` if nothing was asked. In the packages: `stop_service`, `stopService`, `StopService`, `Send-ServiceStop`.

```bash
windows-kill --service=MyService --wait=30000 --force-after=20000
```

### Process trees
Often the PID you have isn't the program you care about. It's `cmd /c`, `npm run` or nodemon, and the real program is a child of it. `--tree` signals the process and everything under it, each one on its own, deepest first. `--descendants-only` does only what's under it. Under Git Bash, MSYS2 or Cygwin it misses what bash started through `sh`, a script or another MSYS program: see [this recipe](docs/recipes.md#a-tree-started-from-git-bash-msys2-or-cygwin).

```bash
windows-kill -SIGINT --tree 4320
windows-kill -SIGINT --descendants-only 4320
windows-kill --allow-terminate -SIGKILL --tree 4320     # end the whole tree
```

You get one line per process. A process that got a reused PID is never mistaken for a child. When a process itself is ended by force (`-SIGKILL`, `--force-after`), the processes it started meanwhile are ended too, and get their own lines.

#### Terminate batch job (Y/N)?
`cmd.exe` asks this when a batch file it runs (`npm.cmd` included) gets Ctrl+C, and waits for an answer. A `cmd.exe` with child processes is skipped for Ctrl+C and Ctrl+Break. That's meant for one running a batch file (including the `npm.cmd`, `yarn.cmd` and `npx.cmd` wrappers), but an interactive `cmd.exe` with a child is skipped too, and isn't forced either. Given the signal, a batch file's `cmd.exe` would stop at "Terminate batch job (Y/N)?" and wait forever for an answer. Left alone, it carries on when its children exit: a batch file that ends there ends, and one with more lines runs them. Anything those lines start wasn't in the tree when it was signaled, so it isn't signaled, nor ended by `--force-after`. But a `cmd.exe` asks "Terminate batch job (Y/N)?" all the same when a child of it ends by Ctrl+C (exit code 0xC000013A, as Python, Node.js and most programs without a handler do). With `--end-batch-prompt`, windows-kill watches a skipped `cmd.exe` (within `--wait`, or for 5 seconds without it), and ends one left at that question, with the same exit code. It's off by default: an interactive `cmd.exe` with a program running in it looks the same, and would be closed instead of going back to its prompt. A batch file whose `cmd.exe` has no console input (stdin from NUL or an empty pipe) doesn't ask at all, and carries on; with `--end-batch-prompt` it can be ended before the built-in commands it has left. With `--descendants-only`, the target itself is left out: a `cmd.exe` there that ran an ended one asks too, and is left asking.

### By name, port or folder
Instead of a PID, a search: `--name=node.exe` (the program's file name, case ignored, no wildcards), `--port=3000` (the process that listens on that TCP port, IPv4 or IPv6; not the clients connected to it), `--path=C:\App\app.exe` (one exact program), `--directory=C:\App` (every program in that folder or below it, but not in `C:\App2`) `--command-line=server.js` (text its command line contains, case ignored) and `--env=MY_JOB=123` (a variable in its environment, see below). Given together, a process must match all of them. `-` in place of the PID reads PIDs from stdin, separated by spaces or new lines. Each works with every signal, `--tree`, `--wait`, `--force-after` and `-0`, which lists what a search finds and sends nothing.

```bash
windows-kill -SIGINT --port=3000 --wait=5000
windows-kill -SIGTERM --directory=C:\MyApp --all   # every program of an app, before an update
windows-kill -0 --name=node.exe --all --pids      # which node.exe are running? their PIDs; nothing is sent
windows-kill -0 --name=node.exe --all --json      # the same with details: path, start time, parent...
some-command | windows-kill -SIGINT -
```

Safety rules, so a search can't end the wrong thing:

- **Several matches are refused** (exit 9, with their PIDs) unless `--all` is given. PIDs from stdin are taken as they are.
- **Never windows-kill itself, a program that started it (its parent, that one's parent, and so on), or PID 0 or 4.** If one of them matches, nothing is sent to anyone (exit 9). An AI agent that runs in Node.js and calls `windows-kill --name=node.exe` doesn't end itself. `--command-line` skips them instead of refusing: the text is in windows-kill's own command line, and often in the shell's that ran it (`bash -c "…"`, `cmd /c …`), so `--command-line=server.js` ends the server only. Windows' own web server, `http.sys`, listens as PID 4 (System). This goes for PIDs from stdin too, but not for a PID given on the command line: you chose that one. Only 0 and 4 are refused there, as everywhere. A critical system process refuses the search too, unless you add `--allow-critical` ([below](#critical-system-processes)); any other system process is a match like the rest.
- **Under Git Bash, MSYS2 or Cygwin, who started windows-kill can't always be told.** They start a program through a process that exits a moment later, so the walk up from windows-kill stops early, and a program above the shell (that agent's `node.exe`, say) would look like any other. When the walk ends at a parent that has exited and the last program it found is an MSYS2 or Cygwin one, the search is refused (exit 9) unless you add `--allow-unknown-ancestors`. Running `npm run` scripts from Git Bash does this: npm's wrapper there is a `#!/usr/bin/env bash` script.
- **The process is held first, then checked again**, so a PID reused in between is never signaled. A match it can't open (an elevated one, say) is named, and the exit code is 4.

**By an environment variable.** Start a job's programs with a variable of its own, and later find everything that inherited it, without parent PIDs: children get their parent's environment, so `--env=MY_JOB=123` finds a program and all it started (usually with `--all`). `--env=NAME` alone finds every process that has the variable, whatever its value. The name is compared as Windows compares it, case ignored; the value exactly. windows-kill and the programs that started it are skipped, as for `--command-line`: they usually have the variable too. So is a console's host (`conhost.exe`), which has the environment of the program that made the console. What is read is a process's environment as it is now: what it inherited, unless it changed the variable itself (Node.js's `process.env` and Python's `os.environ` change it).

- Windows has no documented way to read another process's environment. windows-kill reads it from the process's memory (its process parameters), so it needs to be let in: a protected process isn't found, nor, from a prompt that isn't elevated, another user's process or an elevated one. Add `--name` to have them counted, as `unopened`.
- Git Bash's own programs (`sleep`, `tail`) get only a few variables in their Windows environment, so they aren't found; `node.exe` and `python.exe` started from Git Bash are.
- A 32-bit windows-kill can't read 64-bit processes: on 64-bit Windows, it refuses a search by `--env` (exit 7). Use the x64 or ARM64 one.
- **The value you give is on windows-kill's command line, where other programs on the machine can see it.** Use a variable that holds no secret. windows-kill never prints an environment, or the value, in its output, `--json`, `--trace` or errors.

With `--json`, a search prints one object: `list_status` (`ok`; `no-such-process` for no match, or `permission` when every match was one it couldn't open; `several-matches`, `protected-match`, `ancestors-unknown`; or, when the search itself failed, `invalid-argument`, `system` or, rarely, `buffer-too-small`), `matches` (the PIDs), `unopened`, `win32_error` (since 4.0.0-beta.27, as in the object of `--tree`: the Windows error behind `list_status`, or 0. With `protected-match`, any other than 0 is why Windows couldn't say whether a process is critical; `null` where the library doesn't give it: `-`, and a search with `-0`, `--tree` or `--escalate`), `results` (one entry per process, as for one PID, or as for `--tree`) and `ok`. With `-0`, each entry in `results` also says what the process is (since 4.0.0-beta.26): `machine` (`x64`, `x86`, `arm64`, `arm`), `program` (`gui` or `console`: how it was built, not whether it has a console now, which only a send finds out), `elevated`, `session`, `started` (UTC, `2026-12-31T09:30:00.000Z`), `parent_pid` (that parent may have exited, and its PID gone to another process) and `path`. What can't be read is `null`. In C it is `wk_get_process_details`. The processes on windows-kill's own console aren't counted as programs that started it: one your shell started in the background is a usual target. What a search sees of Git Bash's own programs: their name and path, and their command line with its arguments (Git for Windows and MSYS2 put them there; plain Cygwin doesn't, so there only the name and path match). In C it is `wk_open_matching` (the held handles) and `wk_send_matching` (each sent the signal, as here), in C++ `wk::open_matching` and `wk::send_matching`; several matches are `WK_ERR_SEVERAL_MATCHES` there unless `WK_MATCH_ALL` is set. The language packages have it too (`find` and `kill_matching`, in each package's own naming).

### Critical system processes
Windows marks a few of its own processes as critical (`csrss.exe`, `wininit.exe`, `services.exe`, some `svchost.exe`): when one ends, Windows crashes (a blue screen). Since 4.0.0-beta.27, windows-kill refuses to signal one, whatever the signal, and sends nothing (exit 9, `protected-match`). Ctrl+C is refused too: in a program that doesn't handle it, it ends the process like the others.

- **All or nothing:** if one process of a `--tree`, or one match of a search, is critical, no other gets the signal either. With `--tree` and a search or `-`, every tree is checked before the first send. Each tree is then checked again for its own send: a critical child started in between has its whole tree refused, when the trees before it may already have been signaled. Only a child that a forced end finds later is refused on its own. So `-0 --name=svchost.exe --all` from an elevated prompt is refused as well.
- **If Windows won't say** whether a process is critical, it is refused the same way.
- **`--allow-critical`** signals it all the same. With `-0` it only goes with a search or `-`, to list such processes. `--service` doesn't take it: stopping a service the usual way isn't refused, but `--force-after` is for a service whose process is critical.

In C it is `WK_FLAG_ALLOW_CRITICAL` for a send and `WK_MATCH_ALLOW_CRITICAL` for a search; each package has the option under its own spelling (`allowCritical`, `allow_critical`, `-AllowCritical`). What the check can't see is in [security](docs/security.md#what-you-can-expect).

### When one process isn't enough
By default only the target gets Ctrl+C. If it can't be reached alone (an elevated program may refuse that, say), `--allow-console-wide` lets windows-kill try to send it to the target's whole console, as typing Ctrl+C in that window would. Its children, siblings and the shell then get it too. If Windows refuses that as well, the result is `permission`. windows-kill itself is never on that console.

### Which signal to send
Each language runtime turns these events into its own signals, and acts on them differently: [Which handler each signal reaches](docs/signals.md) has a table for Python, .NET, Go, Java, PowerShell, Node.js and Rust. [Recipes](docs/recipes.md) covers common jobs: stopping a PowerShell script so its `finally` runs, a recording without losing the file, a server so it saves, a desktop app, a whole `npm run` tree, an MCP server, testing a shutdown handler in CI, and a JVM thread dump. Writing the program being stopped? [Make your program stop cleanly on Windows](docs/stoppable-programs.md) says which handler to add in C, C++, .NET, Go, Java, Node.js, Python, Rust and PowerShell.

## How it works
For Ctrl+C, Ctrl+Break and the console close, windows-kill starts a thread inside the target at Windows' own Ctrl handler, so the program reacts exactly as it would to the real key press, and nothing else on its console notices. A 64-bit windows-kill reaches 32-bit programs through a small helper, `wk-helper-x86.exe`. This needs permission to create a thread in the target, so a program running as administrator can't be reached this way from one that isn't. From an elevated prompt, `windows-kill.exe` turns on the debug privilege, so it also reaches other accounts' processes and services'; there, [a mistyped PID can hit a system process](docs/security.md#what-it-doesnt-promise). The library never changes its caller's rights.

When that isn't possible, a helper attaches to the target's console and presses Ctrl+C there. Windows sends that to everyone on the console, so it's only used when the target is alone there, or when you ask for it with `--allow-console-wide`. The thread can start only in a program of windows-kill's own architecture, or, from x64, in a 32-bit one. For any other mix (a 32-bit windows-kill and a 64-bit program, an ARM64 windows-kill and an x64 or 32-bit program, an x64 windows-kill and an ARM64 program), this is the only way: Ctrl+C and Ctrl+Break reach the program if it has a console; the close and shutdown events are not supported (`method-unavailable`), nor is `SIGTERM` to a console program with no window of its own (it gets the close event, which needs the thread); and windows-kill can't tell whether the program ignores Ctrl+C, so `--break-if-ctrl-c-ignored` has nothing to go on. A program without a console can't get Ctrl+C or Ctrl+Break at all (`not-attached`). `SIGTERM` to a program's own windows, and `SIGKILL`, work whatever the architectures. So use the windows-kill of the target's architecture; on ARM64, the x64 build reaches x64 and 32-bit programs.

Security software (EDR, antivirus) may block or flag the thread windows-kill starts in another process. On such a machine, `--method=helper` (in the packages, the helper method alone) sends Ctrl+C and Ctrl+Break without it: the helper only attaches to the target's console, so the target must be alone on it, or you add `--allow-console-wide`. Such software may also hold up a helper while it scans it: a send waits up to 10 s for a helper to start and answer, then ends it and fails with a system error (exit 7, `win32_error` 1460) and tries no other method, as the signal may have gone out. `--helper-timeout=MS` (up to 3600000) waits longer; in C it is `wk_set_helper_timeout`, and each package has its own. [Security software](docs/edr.md) lists what such a tool may see, and how to allow windows-kill.

`SIGTERM` closes the app's windows, and `SIGKILL` ends the process. [include/windows_kill.h](include/windows_kill.h) has every detail and limit. [Architecture](docs/architecture.md) walks through the pieces and a send step by step.

## Library
The C API is in [include/windows_kill.h](include/windows_kill.h): plain C11, `__cdecl`, fixed-width types and plain structs, so you can call it from almost any language (from C#, use `CallingConvention.Cdecl`).

```c
#include <windows_kill.h>

wk_result r = {0};  /* zero it: the first field tells the library which version of the struct you have */
if (!wk_succeeded(wk_send(pid, WK_SIGINT, NULL, &r))) {
    fprintf(stderr, "%s (%s)\n", wk_status_string(r.status), wk_reason_string(r.reason));
}
```

Always zero the `wk_result` you pass. Leftover garbage in it makes the call fail with `WK_ERR_INVALID_ARGUMENT` before anything is sent, which is easy to mistake for a bad PID.

- `wk_send` signals a process by PID.
- `wk_send_handle` signals one by a handle you hold, so the PID can't be given to another process under you.
- `wk_explain` tells what `wk_send` would do with the same arguments, method by method, without sending anything.
- `wk_process_exists` tells whether a process exists, as POSIX `kill(pid, 0)` does, without sending anything.
- `wk_open_process` holds a process by PID, so the PID can't be given to another one, and `wk_wait_handles` waits for any number of held processes to exit, by one deadline, without sending anything: a process, `wk_open_descendants`' tree or `wk_open_matching`'s matches. In C++ they are `wk::open_process` and `wk::wait_handles`. The language packages don't have them yet. Added in 4.0.0-beta.26.
- `wk_open_descendants` lists a process's children and grandchildren, as handles you can signal one at a time.
- `wk_open_matching` finds processes by name, path, folder, command line text, listening TCP port or environment variable, as held handles, and never returns the caller or its ancestors (see [By name, port or folder](#by-name-port-or-folder)); more than one is refused unless `WK_MATCH_ALL` is set. `wk_send_matching` sends a signal to each, with a wait and a force by one deadline for all.
- `wk_escalate` sends several signals in turn to held processes or their trees, each step only to those still running, with a wait after each. In C++ it is `wk::escalate`. The language packages don't have it yet. Added in 4.0.0-beta.26.
- `wk_get_process_details` tells what the process behind a handle is, one from `wk_open_matching` say: its machine type, GUI or console program, elevated or not, session, start time, parent PID, program path, and whether it has exited. What can't be read is marked unknown. In C++ it is `wk::get_process_details`. The language packages don't have it yet, but the `windows-kill` command of the npm and Python packages shows what it tells (`-0 --json` with a search). Added in 4.0.0-beta.26.
- `wk_send_tree` signals a process and everything under it, and `wk_send_tree_handle` does so for a process you hold a handle to, also once that process has exited and left children running.
- `wk_set_trace` gives the debug trace (`WK_FLAG_DEBUG_TRACE`, a line per attempt) to a function of yours instead of stderr, for a GUI program or a service. Its comment in the header says what that function may not do, and how long to keep what it uses. In C++ it is `wk::set_trace`; each language package has its own (`set_trace`, `setTrace` or `SetTrace`), and PowerShell's `-Trace` puts each line on the information stream.
- `wk_set_helper_timeout` sets how long a send waits for a helper program, 10 s by default, for the whole process (`--helper-timeout=MS` on the command line). In C++ it is `wk::set_helper_timeout`; the packages have `set_helper_timeout` (Python, Rust), `setHelperTimeout` (npm, Java), `SetHelperTimeout` (Go, .NET) and `-HelperTimeout` (PowerShell).
- `wk_check_options` checks a send's options as the send itself does, with the same code, and sends nothing: `close_end_ms` only with `WK_SIGCLOSE`, no `force_after_ms` with `WK_SIGKILL`, a wait not less than `force_after_ms`, the tree flags only for a tree, and no `close_end_ms` or `WK_FLAG_ALLOW_CONSOLE_WIDE` for one. It says which rule is broken (`WK_OPTION_*`) and the wait the send would use (`force_after_ms` + 5000 when only that is given). It works off Windows too. The packages whose `explain` takes the send's options call it first, so `explain` refuses what the send would refuse. Added in 4.0.0-beta.24.
- `wk_status_name`, `wk_reason_name`, `wk_signal_name` and `wk_method_name` give the names the command line's `--json` and the packages use (`no-such-process`, `flag-required`, `SIGINT`, `kernel32`), `wk_signal_from_name` and `wk_method_from_name` read them as the command line does (`INT`, `sigint` and `2` are all `WK_SIGINT`), and `wk_exit_code` gives the command line's exit code for a status.
- `wk_check_not_protected` refuses a list of PIDs found some other way (read from a file, say) if it holds the caller, one of its ancestors, 0 or 4, or a critical system process (unless `WK_MATCH_ALLOW_CRITICAL`), as a search does; the command line's `-` (PIDs from stdin) uses it. `wk_check_helper_dir` says whether `wk_set_helper_dir` would take a folder, without setting it.
- `wk_version_string()` returns the version, such as `4.0.0-beta.27`.

For C++17 there's a header-only wrapper, [include/windows_kill.hpp](include/windows_kill.hpp):

```cpp
#include <windows_kill.hpp>

wk::send(pid, wk::signal::sigint);                      // throws wk::error on failure
wk::result r = wk::try_send(pid, wk::signal::sigterm);  // never throws
if (r.requested()) { /* the close request was posted; the app may still refuse */ }

for (void* child : wk::open_descendants(pid)) {         // deepest first
    wk::try_send_handle(child, wk::signal::sigint);
}
```

The helper programs (on x64 `wk-helper-x64.exe` and `wk-helper-x86.exe`, on x86 `wk-helper-x86.exe`, on ARM64 `wk-helper-arm64.exe`: the ones in your release zip) must sit next to the library: next to `windows_kill.dll`, or next to your program if you link the library statically. If you keep them somewhere else, tell the library where with `wk_set_helper_dir(L"C:\\path\\to\\helpers")`. The library runs whatever is in that folder, with your program's rights, so choose one only people you trust as much as your program can write to; a UNC share (`\\server\share`) is allowed, and that applies to everyone who can write to the share.

## Build from source (CMake)
You need CMake 3.21+ and a C++20 compiler: MinGW-w64 (on Windows or cross-compiling from Linux) or Visual Studio 2022/2026.

```bash
# Cross-compiling from Linux or WSL
cmake -S . -B out/mingw -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-w64-x86_64.cmake
cmake --build out/mingw

# On Windows, from an MSYS2 UCRT64 shell
cmake -S . -B out/mingw -G Ninja
cmake --build out/mingw
```

An x64 MinGW build has no `wk-helper-x86.exe`, so it can't reach 32-bit programs through the helper; build one with `cmake/mingw-w64-i686.cmake` and pass its path as `-DWK_HELPER_X86`.

With Visual Studio, `powershell -ExecutionPolicy Bypass -File scripts\build-msvc.ps1` builds all three architectures, into `out\msvc`. Every build goes under `out/`, which git ignores. `-DBUILD_SHARED_LIBS=ON` gives you a DLL instead of a static library. The [contributing guide](CONTRIBUTING.md) has the other options and how to run the tests.

### Using the library from CMake

`cmake --install` installs the library, its headers, the helpers and a CMake package. Then, in your project:

```cmake
find_package(windows_kill CONFIG REQUIRED)
target_link_libraries(app PRIVATE windows_kill::windows_kill)
windows_kill_copy_helpers(app)   # wk-helper-*.exe (and windows_kill.dll in a shared build) next to app
```

The library runs its helpers from the folder of the module it is in: your program when it is linked statically, `windows_kill.dll` otherwise. `windows_kill_copy_helpers` puts them there after each build; or call `wk_set_helper_dir` with the folder they are in. A C program linking the static library needs the C++ runtime too: list `CXX` in its `project()` languages.

A vcpkg port and a Conan recipe are in [packaging](packaging/README.md) and tested in CI; they go to the vcpkg registry and ConanCenter with 4.0.0.

## Thanks
windows-kill stands on the shoulders of [SendSignal](https://web.archive.org/web/20190419221403/http://www.latenighthacking.com/projects/2003/sendSignal/) and its [enhanced version](https://github.com/walware/statet/tree/master/de.walware.statet.r.console.core/cppSendSignal).

## Code signing policy
Free code signing provided by [SignPath.io](https://about.signpath.io/), certificate by [SignPath Foundation](https://signpath.org/). Signing is being set up, so releases are not signed yet. Until then, Windows SmartScreen may warn about `windows-kill.exe` from a downloaded zip.

Only binaries built from a tagged commit of this repository are signed, and every signing is approved by hand.

- Committers and reviewers: [ElyDotDev](https://github.com/ElyDotDev)
- Approvers: [ElyDotDev](https://github.com/ElyDotDev)

### Privacy
This program will not transfer any information to other networked systems unless specifically requested by the user or the person installing or operating it. windows-kill makes no network connections at all: it sends signals to processes on the same computer.

## Contributing
Contributions of every size are welcome. The [contributing guide](CONTRIBUTING.md) shows how to build, test and send a change.

Also: the [architecture](docs/architecture.md), [security: what to expect and why](docs/security.md), [security software](docs/edr.md), the [roadmap](ROADMAP.md) and the [code of conduct](CODE_OF_CONDUCT.md).

## License
[MIT](LICENSE). Copyright (c) 2017-2026 Alireza (Ely) Dabirinejad (ElyDotDev).
