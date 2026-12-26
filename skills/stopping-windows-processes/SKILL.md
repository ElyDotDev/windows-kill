---
name: stopping-windows-processes
description: Stops a process on Windows safely with windows-kill. Picks the right PID (the process the agent started, never a name match, never the agent itself or its parents), asks first with Ctrl+C or a window close, forces only after a wait, and checks the result. Use when an agent needs to stop, interrupt, restart or clean up a dev server, watcher, test run, MCP server, desktop app or process tree on Windows, or would otherwise reach for taskkill, Stop-Process or process.kill.
license: MIT
---

# Stopping a process on Windows safely

Windows has no `kill -INT`. `taskkill /F`, `Stop-Process`, Node's `process.kill` and `Process.Kill` end a
program at once, with no cleanup. [windows-kill](https://github.com/ElyDotDev/windows-kill) sends Ctrl+C,
Ctrl+Break, a console close or a window close to one process by PID, so its own shutdown code runs.

Get it: `npx windows-kill@next ...` (Node.js 22.12+), `pip install --pre windows-kill`, or `windows-kill.exe`
from the release zip. `windows-kill -h` lists every option. On Linux and macOS use plain `kill`.

## 1. Pick the right process

windows-kill checks nothing about who the process is. Refused: PID 0 and numbers that aren't a multiple of 4.
Not refused: PID 4 (System), services' and other users' processes, your shell and your own agent host.
Ending the wrong system process can stop Windows.

- **Only a process you started for this task,** or one the user named. Keep its PID from the moment you start
  it: `child.pid` (Node.js), `proc.pid` (Python), `(Start-Process ... -PassThru).Id` (PowerShell). In Git Bash,
  `$!` is not the Windows PID: read `/proc/<pid>/winpid` once the program has started.
- **Never by name.** No `taskkill /IM node.exe`, `Stop-Process -Name`, `Get-Process python | Stop-Process`,
  `pkill` or `killall`: many agents and editors run on node.exe or python.exe, so that ends your own host.
  If you only know a name or a port, list the candidates and ask the user which one.
- **Never yourself, your shell, or any ancestor.** Not `$PID`, `$$` or `$PPID`. And never `--tree` on an
  ancestor: you are under it, so the tree includes you. List your own chain first:

  ```powershell
  $id = $PID
  for ($i = 0; $i -lt 16 -and $id; $i++) {
    $p = Get-CimInstance Win32_Process -Filter "ProcessId=$id"; if (-not $p) { break }
    "$($p.ProcessId) $($p.Name)"; $id = $p.ParentProcessId
  }
  ```

- **Never system processes:** PID 4, `csrss`, `wininit`, `winlogon`, `services`, `lsass`, `smss`, `svchost`,
  `explorer`. Stop a Windows service with `windows-kill --service=NAME`, not by signaling its process.
- **Check the PID just before you send.** Windows reuses PIDs soon after a process exits, so a PID from
  earlier may now be another program. Compare name and command line:
  `Get-CimInstance Win32_Process -Filter "ProcessId=4320" | Select-Object ProcessId,ParentProcessId,Name,CommandLine`.
  `windows-kill -0 4320` exits 0 if it exists, 3 if not, 4 if it exists but can't be opened. In code, pass
  the process object instead of its PID where the package takes one (npm `kill(child, ...)`, Python
  `windows_kill.kill(proc, ...)`): it then refuses a child that has already exited.
- **Don't run elevated** unless you must: from an elevated prompt a mistyped PID can reach SYSTEM processes.

## 2. Ask first, force only after a wait

Send the request and the forced end in one command. `--force-after` holds the process from before the
signal, so the forced end can't hit another program that got the PID meanwhile:

```sh
windows-kill -SIGINT --force-after=5000 4320                 # Ctrl+C; end it if still running 5 s later
windows-kill -SIGINT --wait=10000 4320                       # Ctrl+C; wait up to 10 s, never force
windows-kill -SIGTERM --wait=10000 --force-after=8000 4320   # desktop app: close its windows
windows-kill --explain -SIGINT 4320                          # what would happen? nothing is sent
```

Use `--allow-terminate -SIGKILL` (no cleanup at all) only when the user asked for it, or after a polite stop
failed and you tell the user. If the signal can't be sent at all, `--force-after` forces nothing: read the
exit code. Don't add `--allow-console-wide`: it sends Ctrl+C to the target's whole console, so its siblings
and the shell (perhaps yours) get it too.

Which signal:

| Target | Send |
|---|---|
| Console program: Python, PowerShell, Go, Java, Rust, .NET, Node.js, ffmpeg, a server | `-SIGINT` (Ctrl+C) |
| Desktop app: Electron, WinForms, WPF | `-SIGTERM` (closes its windows, as X does) |
| Tray app, no visible window | `-SIGTERM --allow-end-session` |
| .NET Generic Host app that must not get Ctrl+C | `-SIGSHUTDOWN` (not for Node.js: ends it at once) |

`SIGTERM` is not a POSIX signal here: it closes the app's windows, or gives a console program without a window
its console close event. A Node.js `'SIGTERM'` listener never runs on Windows (it gets `'SIGHUP'`), and a
Python `SIGTERM` handler ran for none of the Windows events in tests. Send Ctrl+C to PowerShell: Ctrl+Break
puts it in its debugger, and the close event skips its `finally` blocks.

## 3. Tell whether it worked

Exit codes: 0 sent, 1 bad command line, 2 invalid argument, 3 no such process, 4 not allowed, 5 no console
to send to, 6 no method worked, 7 system error, 8 still running after `--wait`.

- **Exit 0 without `--wait` only means delivered,** not stopped. Add `--wait=MS` (or `--force-after`) and 8
  tells you it is still running.
- `--json` prints one line of JSON, same exit code. Read `ok`, `status`, `reason`, `exited` (`null` when not
  waited for), `forced`, `ctrl_c_ignored`, `gui_program`, and `requested` (a close was asked for; the app
  may still refuse). With `--tree`, each process is in `processes`.
- Don't parse the text output; use the exit code or `--json`.

## 4. Trees, batch files and programs that ignore Ctrl+C

- **The PID is often a wrapper:** `npm run`, `npx`, `cmd /c`, nodemon. `--tree` signals it and everything
  under it, each alone, deepest first:
  `windows-kill -SIGINT --tree --force-after=5000 4320`. A tree send only sees processes that exist when it
  starts. A tree started from Git Bash through `sh`, a script or npm's bash wrapper is missed: start from the
  wrapper's Windows PID instead.
- **"Terminate batch job (Y/N)?"** `--tree` skips a `cmd.exe` that has children for Ctrl+C and Ctrl+Break,
  and never forces it. It still asks that question when its child ends by Ctrl+C, and waits forever. Add
  `--end-batch-prompt` to end it then, but not where a person may be typing in that `cmd.exe`.
- **Ctrl+C ignored:** a process started in a new process group (`CREATE_NEW_PROCESS_GROUP`, Node's
  `detached: true`), anything it starts, and programs launched from MSYS2's shell ignore Ctrl+C. The send
  still exits 0, with `ctrl_c_ignored` and a warning. Use `--break-if-ctrl-c-ignored` or `-SIGBREAK`, but
  a program without a Ctrl+Break handler is ended at once, Java prints a thread dump and keeps running, and
  PowerShell stops in its debugger (send it `-SIGTERM` instead).
- **GUI programs:** one that gets a console signal is ended at once (exit code 0xC000013A), unless it set up
  a handler. `gui_program` tells you; send `-SIGTERM`.
- **Elevated target:** from an unelevated prompt, the send can fail with exit 4, `permission`. Tell the user;
  don't elevate on your own. If security software blocks the send, `--method=helper` avoids the thread windows-kill starts
  in the target (the target must then be alone on its console).

## 5. windows-kill or the runtime's own API

- **A child you talk to over stdin** (MCP servers, REPLs): close its stdin first and wait; it may exit by
  itself. Then Ctrl+C the tree, then force.
- **Graceful stop from code:** the runtimes can't on Windows (Node's `process.kill` and `child.kill` end the
  process at once; Python's `os.kill` with `CTRL_C_EVENT` can hit the whole console, your own process
  included; .NET and Go only force). Use the windows-kill package: npm `kill(child, 'SIGINT', { forceAfter: 5000 })`
  and `killTree`, Python `windows_kill.kill(proc, "SIGINT", force_after=5)` (seconds) and `kill_tree`, or
  the .NET, Go, Java, Rust and PowerShell packages.
- **A forced end of a single process you started,** when no cleanup matters: the runtime's own kill is fine.
  For a tree it isn't: ending `cmd.exe` or `npx` leaves the real program running. Use `--tree`.
- **Your own process:** exit normally; never signal yourself.

More: [Which handler each signal reaches](https://github.com/ElyDotDev/windows-kill/blob/develop/docs/signals.md),
[Recipes](https://github.com/ElyDotDev/windows-kill/blob/develop/docs/recipes.md),
[Security](https://github.com/ElyDotDev/windows-kill/blob/develop/docs/security.md).
