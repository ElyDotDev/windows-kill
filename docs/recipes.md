# Recipes

Common jobs, with the command line and, where it helps, a package. Which signal a program acts on is in [Which handler each signal reaches](signals.md). Times are in milliseconds; since 4.0.0-beta.26, `--wait=10s` is the same as `--wait=10000`.

## Stop a PowerShell script so its `finally` and `clean` blocks run

```sh
windows-kill -SIGINT --wait=10000 <pid>
```

Ctrl+C stops the running command and runs `finally` (Windows PowerShell 5.1 and PowerShell 7) and `clean` blocks (PowerShell 7.3 and later), then PowerShell exits. Don't use the others: Ctrl+Break puts PowerShell in its debugger, where it waits at a `[DBG]` prompt, and `SIGCLOSE` and `SIGTERM` end it without running `finally` or `clean`. This works under Windows Terminal and other pseudoconsoles too, where `taskkill` and `CloseMainWindow()` do nothing because PowerShell has no window of its own.


## Stop a scheduled task so its script finishes

Task Scheduler's End ends the task's program at once: tried with `schtasks /End`, a PowerShell script's `finally` block didn't run, and the script exited with code 1067 (`ERROR_PROCESS_ABORTED`). To let the script finish, have it write its PID when it starts:

```powershell
Set-Content "$env:TEMP\my-task.pid" $PID # at the top of the task's script
```

Then send that PID Ctrl+C, as for [any PowerShell script](#stop-a-powershell-script-so-its-finally-and-clean-blocks-run):

```sh
windows-kill -SIGINT --wait=60000 <pid>
```

This worked for a task that runs whether the user is logged on or not (no window, no desktop: an S4U logon, from an elevated prompt) and for one in the user's own session. A file left by an earlier run that was ended may name another program by now: check that the PID is still the script's before you send.

## Stop a recording or an encode without losing the file

```sh
windows-kill -SIGINT --wait=30000 <pid>
```

Programs such as ffmpeg treat Ctrl+C as "stop, and finish the file": they write the index or trailer that makes the file playable, then exit. A program that started ffmpeg itself, with a pipe to its stdin, can write `q` to it instead: ffmpeg [reads keys from that pipe](https://github.com/FFmpeg/FFmpeg/blob/n9.0.2/fftools/ffmpeg.c#L286) and [stops on `q`](https://github.com/FFmpeg/FFmpeg/blob/n9.0.2/fftools/ffmpeg.c#L833), unless stdin is one of its inputs or it was started with `-nostdin`. Killing them instead (`taskkill /F`, `Process.Kill`) leaves a file that may not play. Give the program time with `--wait`, as finishing a large file can take a while, and check how your program behaves on Ctrl+C before relying on it. If it was started in a new process group without a console of its own, it ignores Ctrl+C; see [Ctrl+C that seems to do nothing](../README.md#ctrlc-that-seems-to-do-nothing).

## Stop `scrcpy` so its recording is finished

```sh
windows-kill -SIGINT --wait=30000 <pid>
```

[scrcpy](https://github.com/Genymobile/scrcpy) records an Android device's screen with `--record`, and finishes the file (an MP4's index, which it writes last) when it stops by itself. On Windows it takes Ctrl+C and Ctrl+Break [as a request to quit](https://github.com/Genymobile/scrcpy/blob/v5.2/app/src/events.c#L79-L95), which is how [its documentation](https://github.com/Genymobile/scrcpy/blob/v5.2/doc/recording.md) stops a recording with no window: "interrupt recording with Ctrl+C". windows-kill sends it that, with or without a window, and without the keyboard. Ended by force (`taskkill /F`, `Process.Kill`), it leaves an MP4 that doesn't play. Don't send `SIGCLOSE`: scrcpy's handler leaves the console close event to Windows, which ends it at once. Send Ctrl+Break instead of Ctrl+C if scrcpy was started in a new process group, where Ctrl+C is ignored.

## Stop a server so it saves

```sh
windows-kill -SIGINT --wait=60000 --force-after=55000 <pid>
```

Many console servers (game servers, databases, build daemons) save their state when they get Ctrl+C in their window. This sends Ctrl+C to the server only, not to the other programs on its console, waits up to a minute for it to exit, and ends it after 55 seconds if it's still running. The forced end goes through a handle held from before the signal, so it can't hit another process that got the same PID meanwhile. If the Ctrl+C can't be sent at all (an elevated server, say), windows-kill exits with an error and forces nothing: check its exit code. For a server that only saves on a console close, use `-SIGCLOSE --close-ends-process=60000` instead, but not for a Python or Java server, which it ends before the cleanup runs: `-SIGCLOSE --wait=60000` lets that finish (see [How long a handler has](signals.md#how-long-a-handler-has)).


## Stop a game server, with or without a console window

```sh
windows-kill -SIGINT --wait=60000 --force-after=55000 <pid>
```

A console server that saves on Ctrl+C gets it this way whether its console window is shown, hidden or missing (see [Stop a program that has no window](#stop-a-program-that-has-no-window)). Server managers often stop servers by their window instead: WindowsGSM, for one, [types Ctrl+C into the server's console window](https://github.com/WindowsGSM/WindowsGSM/blob/3459bb6087b9ccf00d5179fe834aee4e5b3fad56/WindowsGSM/GameServer/CE.cs#L104-L117) after bringing it to the front, and for a server started without a window calls `CloseMainWindow()`, which [does nothing for a process with no main window](https://learn.microsoft.com/dotnet/api/system.diagnostics.process.closemainwindow). windows-kill needs neither the window nor the keyboard.

A server built as a GUI program needs a console for this. Luanti's Windows build is one: tried with Luanti 5.18.1, a server with no console was ended by the Ctrl+C at once, with no shutdown hooks and nothing saved (exit code 0xC000013A, and windows-kill's note that the target is a GUI program). Started with `--console`, which [attaches it to its parent's console, or opens one](https://github.com/luanti-org/luanti/blob/5.18.1/src/porting.cpp#L843-L856), it ran its shutdown hooks and saved the world on Ctrl+C; ended by force, it didn't. So try your server once: exit code 0xC000013A after Ctrl+C means it didn't save. Send Ctrl+C, not Ctrl+Break, unless your server's documentation says otherwise: Luanti [takes no notice of Ctrl+Break](https://github.com/luanti-org/luanti/blob/5.18.1/src/porting.cpp#L145-L167), and a program without a Ctrl+Break handler is ended at once.

## Stop a program that has no window

```sh
windows-kill -SIGINT --wait=10000 <pid>
```

A console program started with its console hidden (`CREATE_NO_WINDOW`, or .NET's `CreateNoWindow = true`) or with no console at all (`DETACHED_PROCESS`) still gets Ctrl+C, and its handlers run: windows-kill starts a thread in it at Windows' Ctrl handler, which needs no window and no console (see [Programs without a console](signals.md#programs-without-a-console)). Tried with a Python program with a `SIGINT` handler, started both ways. This is about console programs: a GUI program with no console may be ended at once instead (see [Stop a game server](#stop-a-game-server-with-or-without-a-console-window)). What works through a window has nothing to work with here: `CloseMainWindow()` returns `false`, and `SIGTERM`, with no window to close, gives the program the console close event instead.

## Stop PostgreSQL without a recovery at the next start

```sh
windows-kill -SIGINT --wait=60000 <pid>
```

On Windows, PostgreSQL takes Ctrl+C, Ctrl+Break, the console close and the shutdown event all as `SIGINT` ([its console handler](https://github.com/postgres/postgres/blob/REL_18_STABLE/src/backend/port/win32/signal.c#L376-L388)), which is its [fast shutdown](https://www.postgresql.org/docs/current/server-shutdown.html): it rolls back open transactions, disconnects the clients, writes a checkpoint and exits. Ended by force (`taskkill /F`, `Process.Kill`), it leaves the data folder marked as running, and the next start first runs crash recovery, replaying the write-ahead log. Send the signal to the server's main `postgres` process: the one your program started, or the PID on the first line of `postmaster.pid` in the data folder. `pg_ctl stop -m fast -D <data folder>` does the [same](https://www.postgresql.org/docs/current/app-pg-ctl.html) when you have `pg_ctl`; windows-kill is for a `postgres` that your own program started, such as an embedded or test database. `pg_controldata <data folder>` tells afterwards: `Database cluster state: shut down` means no recovery is needed.

Tried with PostgreSQL 18.4: after Ctrl+C, `pg_controldata` said `shut down` and the next start ran no recovery; after a forced end, it said `in production`, and the next start ran "automatic recovery".

## Stop `llama-server` so it saves its prompt cache

```sh
windows-kill -SIGBREAK --wait=60000 --force-after=55000 <pid>
```

`llama-server` takes Ctrl+C and Ctrl+Break the same way ([its console handler](https://github.com/ggml-org/llama.cpp/blob/b13714/tools/server/server.cpp#L412-L416)): it shuts down, and with `--cache-disk` it [saves its prompt cache to disk](https://github.com/ggml-org/llama.cpp/blob/b13714/tools/server/README.md#prompt-cache-on-disk) first, so the next start doesn't process the same prompts again. Ended by force, it loses what was only in RAM. Send Ctrl+Break: a server started in a new process group, as launchers often start it, ignores Ctrl+C, but not Ctrl+Break. Send it once: a second one ends the server at once.

Tried with llama.cpp b13714 (the CPU build) and a 19 MB model, after one prompt: Ctrl+Break and Ctrl+C each left the prompt in the `--cache-disk` folder; a forced end left nothing there. In a new process group on its parent's console, the server ignored Ctrl+C and saved on Ctrl+Break. Its exit code is no sign of a clean stop: it was 0 in two runs, and 0xC0000374 (a crash while exiting, after the cache was saved) in a third, so look in the cache folder.

## Close a desktop app (Electron, WinForms, WPF) the way the user would

```sh
windows-kill -SIGTERM --wait=10000 --force-after=8000 <pid>
```

`SIGTERM` closes the app's windows, much as clicking X would, so the app's own close path runs: Electron's window `close` event (and `window-all-closed`), a WinForms `FormClosing`. Its `CloseReason` is `TaskManagerClosing`, not `UserClosing`: a WinForms app that asks or saves only for `UserClosing` won't do so here. Don't send Ctrl+C: it runs none of this, and can end the app at once. The app may ask "Save changes?" or refuse; `--force-after` ends it if it hasn't exited by then. If no window could be asked to close, windows-kill exits with an error and forces nothing. A tray app with no visible window needs `--allow-end-session`.


## Restart a kiosk or HMI app

```sh
windows-kill -SIGTERM --wait=10000 --force-after=8000 <pid>
```

A kiosk, an HMI or a SCADA screen that has to come back after an update: close it the way the user would (see [Close a desktop app](#close-a-desktop-app-electron-winforms-wpf-the-way-the-user-would)), and start it again once windows-kill has returned 0. Exit code 0 means it's gone: it closed, or was ended after 8 seconds. Any other code means it may still run, so don't start a second copy: 6, for one, means no window could be asked to close and nothing was forced (an app with no visible window needs `--allow-end-session`). With `--json`, `forced` says whether it was ended by force.

## Stop a whole tree: `npm run`, `npx`, `cmd /c`, file watchers

```sh
windows-kill -SIGINT --tree --force-after=5000 <pid>
```

The PID you have often belongs to a wrapper, not the program doing the work: `npm run dev` starts `cmd.exe`, which starts `node`, which may start more. `--tree` signals every process under it, deepest first, each one alone, and skips a `cmd.exe` running a batch file. Under Git Bash, see [A tree started from Git Bash, MSYS2 or Cygwin](#a-tree-started-from-git-bash-msys2-or-cygwin).

A file watcher gets the Ctrl+C too, and may end its program before that has saved: under `node --watch`, a server that needs a second to save was gone before it had. If the save matters, signal the program itself first, by its own PID and without `--tree`.

A skipped `cmd.exe` still asks "Terminate batch job (Y/N)?" when the program it ran ends by Ctrl+C (exit code 0xC000013A, Python's `KeyboardInterrupt` included), and then waits for an answer that never comes. Add `--end-batch-prompt` to end it once its children are gone. It's watched for within the wait: `--wait`, or with only `--force-after` that time plus 5 seconds (10 seconds below); without either, for up to 5 seconds. With both, make `--wait` longer than `--force-after`: with the two equal, the watch is over when a child is forced, and its `cmd.exe` keeps asking:

```sh
windows-kill -SIGINT --tree --end-batch-prompt --force-after=5000 <pid>
```

It's opt-in because it ends a `cmd.exe` you might be typing in. A `cmd.exe` with no console input (stdin from NUL or an empty pipe) doesn't ask, and normally carries on with the rest of the batch file; with `--end-batch-prompt` it can still be ended before its remaining built-in commands run, since the child's exit code is the only sign of the question. In Node.js, the same is:

```js
import { killTree } from 'windows-kill';

await killTree(child.pid, 'SIGINT', { forceAfter: 5000, endBatchPrompt: true });
```

This fits apps that start tool servers with `npx` (MCP clients, for example): closing their stdin isn't always enough, and the servers otherwise stay behind as orphans.

## Free a port

```sh
windows-kill -SIGINT --port=3000 --tree --wait=10000 --force-after=5000 --ok-if-missing
```

This finds the process that listens on TCP port 3000, sends Ctrl+C to it and everything under it, and after 5 seconds tries to end each process that got the Ctrl+C and still runs. Exit code 0 means that all of it worked, or that nothing listened there: without `--ok-if-missing` (since 4.0.0-beta.26), that is exit code 3. A process that couldn't be sent the Ctrl+C is reported, not ended, and a `cmd.exe` with children is skipped ([Process trees](../README.md#process-trees)). If several processes listen on that port, nothing is sent (exit code 9) unless you add `--all`. One that this account can't open doesn't count there: the other one gets the signal, and the exit code is 4. `--tree` goes down from the listener, not up: a watcher above it (nodemon, say) may start it again, so then signal the watcher's PID with `--tree` instead.

Then check that nothing listens there any more:

```sh
windows-kill -0 --port=3000
```

Exit code 3 means that nothing does. Any other code isn't "free": 0 is a listener, 4 one this account can't open, 9 several of them, or one that a search refuses (PID 4, for one: Windows' own web server, `http.sys`). In PowerShell, `Get-NetTCPConnection -LocalPort 3000 -State Listen` shows the same, and prints an error when there is none.

- **`--port` is about TCP listeners only,** IPv4 and IPv6: not UDP, and not the clients connected to the port.
- **Closed connections can stay a while in `TIME_WAIT`.** They have no listener, so `-0 --port` doesn't count them; `Get-NetTCPConnection -LocalPort 3000` without `-State` lists them. Most servers can listen again at once, but one that sets `SO_EXCLUSIVEADDRUSE` [may have to wait until the old connections are gone](https://learn.microsoft.com/en-us/windows/win32/winsock/using-so-reuseaddr-and-so-exclusiveaddruse). No signal helps there: wait, and try again.

## Stop an MCP server, or any child that talks over stdin

The MCP specification's stdio transport says how a client stops a server: close the server's stdin, wait for it to exit, and only then end it by force. On Windows the force step usually hits the wrong process: a server started through `npx` or `uvx` runs as `cmd.exe`, then `node` or `python`, and ending `cmd.exe` leaves the real server running. Signal the tree instead, while its root is still there:

```js
import { killTree } from 'windows-kill';

// True once the child has exited, false after `ms`; no timer is left running either way.
const exits = (child, ms) =>
  new Promise((resolve) => {
    if (child.exitCode !== null || child.signalCode !== null) return resolve(true);
    const timer = setTimeout(() => resolve(false), ms);
    child.once('exit', () => {
      clearTimeout(timer);
      resolve(true);
    });
  });

child.stdin.end(); // 1. the spec's own stop signal
if (!(await exits(child, 2000))) {
  try {
    // 2. Ctrl+C to each process, deepest first; 3. end the ones it reached that are left after 3 s
    await killTree(child, 'SIGINT', { forceAfter: 3000, endBatchPrompt: true });
  } catch {
    // Some process couldn't get the Ctrl+C, or a skipped cmd.exe is still running: end what's left.
    const forced = await killTree(child, 'SIGKILL', { wait: 5000, reject: false }); // ok: every process found is gone within 5 s
    if (!forced.ok) console.warn('MCP server: some processes are still running', forced.processes);
  }
}
```

Pass `child`, not `child.pid`: `killTree` then refuses a child that has already exited, whose PID Windows may have given to another program. In Python, the same steps are `windows_kill.kill_tree(proc, "SIGINT", force_after=3, end_batch_prompt=True)`, and `kill_tree(proc, "SIGKILL", wait=5, reject=False)` if that raises, checking its `ok`. A tree send signals the processes it finds when it starts; one started after that gets no signal. But when a process is ended by force (`SIGKILL`, `forceAfter`), what it started meanwhile is ended too. A tree is found from its root, through each parent, so this can't reach a server whose wrapper has already exited and left it running, unless you still hold the wrapper's handle: see [Stop what a wrapper left running](#stop-what-a-wrapper-left-running). Close stdin first: a server killed before it reads end-of-file never runs its own shutdown.

## Stop what a wrapper left running

A wrapper (`cmd /c start /b`, a launcher) can exit and leave the program it started running. While something holds a handle to the wrapper, Windows keeps its PID for it, so a tree send still finds the children it left, signals them, and reports the wrapper itself as gone. In C, pass the handle `CreateProcess` gave you, before you close it:

```c
wk_process_result *entries = NULL;
wk_tree_result tree = {0};
tree.entry_size = sizeof(wk_process_result);
wk_send_tree_handle(pi.hProcess, WK_SIGINT, NULL, NULL, NULL, &entries, &tree);
/* tree.ok: each one got it; entries[i].pid and .status for i < tree.count; the wrapper's is WK_ERR_NO_SUCH_PROCESS */
wk_free_results(entries);
```

`{0}` sets `struct_size` to 0, which means the 4.0 size of the library loaded at run time; that matches your header only when both come from the same version. The struct grew during the 4.0 betas, so a program built against 4.0.0-beta.22 or beta.23 must be rebuilt, or pass its real `sizeof` (refused), or the library writes past its struct.

In the packages, pass the object of the process you started, while it still holds its handle:

- .NET: `ProcessKiller.KillTree(process, ...)`, until `process` is disposed.
- Rust: `kill_tree_child(&child, ...)`, until `child` is dropped. A wait doesn't close its handle.
- Java: `ProcessKiller.killTree(process, ...)`.
- Go: `KillTreeProcess(ctx, cmd.Process, ...)`, until `cmd.Wait` or `Release` closes the handle.

With a handle from elsewhere, use C's or C++'s `wk::send_tree_handle`, Rust's `kill_tree_handle` or Go's `KillTreeHandle`. npm and Python send nothing for a child they have seen exit, so they don't reach them.

Only the wrapper's own children, and what is under them, are found: if a child of it has exited too, what that child started isn't. Only a job object that the wrapper was started in reaches those too, and windows-kill doesn't make one yet. A tree started from Git Bash has such gaps all the time: see the next section.

## A tree started from Git Bash, MSYS2 or Cygwin

A tree is found from its root, through each process's Windows parent, and Git Bash breaks that chain. To start a program, bash first starts a copy of itself, which then starts the program. For a Windows program (`node`, `python`, an `.exe`), that copy waits for it, so it stays the program's parent, and `--tree` from bash finds it. For an MSYS program (`sh`, `sleep`, a shell script, or a wrapper such as npm's `npm`, which is a bash script), the copy exits as soon as the program has started. That program's parent is gone, so `--tree` from bash misses it and everything under it, Windows programs included. Git Bash runs on MSYS2's runtime, which comes from Cygwin's: they start programs the same way, but only Git Bash was tried.

On GitHub's Windows runner with Git for Windows, `--tree` from bash reached a program that bash started itself, and missed one that bash started through `sh -c`. A test in CI checks this.

What to do instead:

- **Start from the wrapper, not from bash.** The MSYS program is still the parent of what it started, so `--tree` from its Windows PID finds the program behind it. In bash, `$!` isn't the Windows PID: read it from `/proc/<pid>/winpid`, or from the `WINPID` column of `ps`, once the program has started (until then it is the PID of bash's copy).

  ```sh
  sh -c 'node server.js' &
  pid=$!
  # ... once the server is up, so that sh has started node:
  cat /proc/$pid/winpid    # say 4320
  windows-kill -SIGINT --tree 4320
  ```

- **Start Windows programs from bash itself** (`node server.js &`), not through `sh -c` or a script; or start the tree from PowerShell or `cmd`.
- **Signal an MSYS program from bash**, with bash's `kill -INT <pid>`. A Ctrl+C from windows-kill reaches it, but the MSYS runtime decides what it does with it: a `sleep` started with `&` kept running after it, and after Ctrl+Break too.

## Stop a program behind a launcher: a venv's `python.exe`, a PyInstaller one-file program

```sh
windows-kill -SIGINT --tree --wait=10000 <pid>
```

Some programs run as two processes: a launcher, whose PID you have, and the real program, which the launcher starts as its child and waits for. A venv's `Scripts\python.exe` is such a launcher: since Python 3.7.2, [venv](https://docs.python.org/3/library/venv.html) puts a launcher there instead of a copy of the interpreter. So is a PyInstaller one-file program, whose first process unpacks the program and then starts it ([how it works](https://pyinstaller.org/en/stable/operating-mode.html#how-the-one-file-program-works)). Both launchers ignore Ctrl+C, since in a console their child gets the same Ctrl+C (the venv launcher [ignores every console event](https://github.com/python/cpython/blob/d9f84e0a076ab92f844795f7d3fc8377679ccb6d/PC/venvlauncher.c#L375-L379)), so a Ctrl+C sent to the launcher alone does nothing, and the program runs on. `--tree` sends it to the program too, and the launcher exits once the program has. `npm run` and other wrappers are in [Stop a whole tree](#stop-a-whole-tree-npm-run-npx-cmd-c-file-watchers).

Ended by force, the two differ. The venv launcher keeps the interpreter in a job object that ends it with the launcher, but what Python starts is outside that job ([venvlauncher.c](https://github.com/python/cpython/blob/d9f84e0a076ab92f844795f7d3fc8377679ccb6d/PC/venvlauncher.c#L408-L455)). A PyInstaller program keeps running when its launcher is ended, and its unpacked files stay in the temporary folder. Add `--force-after` for a program that may not exit: it ends what is left of the tree, not only the launcher.

On GitHub's Windows Server 2022 and 2025 runners, with Python 3.14 and PyInstaller 6.22, `--tree` ran the program's `KeyboardInterrupt` and `atexit` behind both launchers. Ctrl+C to the launcher alone was ignored, and the program slept on to its end. A forced end of the launcher alone also ended the venv's interpreter, but left the PyInstaller program running.

## Stop the programs a Windows service started

```sh
windows-kill -SIGINT --descendants-only --wait=30000 <pid>
windows-kill --service=MyService --wait=30000
```

A service that starts worker programs may stop without telling them: they keep running, or are ended with it, with no cleanup. From an elevated prompt, send Ctrl+C to the service's children first, then stop the service. `--descendants-only` signals each process under the service's own one, not the service itself; its PID is in `sc queryex MyService`. The children run in session 0, with no desktop, and get Ctrl+C all the same. Tried with a service of the test's own, running as LocalSystem, that had started a Python program with a `SIGINT` handler: the handler ran, then the service stopped.

## Wait for a program that something else is stopping

```sh
windows-kill -0 --wait=30s --tree <pid>
```

An installer, a deployment script or a service manager asked the program to stop, and the next step has to wait until its files and ports are free. This sends nothing (since 4.0.0-beta.26): it waits until the process and everything under it have exited, and gives exit code 0, or 8 if any is still running after 30 seconds. Start it a moment before the program is asked to stop: the tree is listed just after the command starts, and nothing tells when that is done. Exit code 3 means the program had already exited; what it had started may still be running, and hold those files and ports. `--tree` means the processes in that listing: exit code 0 says nothing of one started later, or one whose parent had already exited.

For a Windows service, don't wait on its PID: use `windows-kill --service=MyService --wait=30s`, which asks it to stop and waits until Windows reports it as stopped. Its process can take a moment longer to exit, and still hold files then; one it shares with other services goes on. To wait for the process itself, hold it from before the stop, from an elevated PowerShell:

```powershell
$id = (Get-CimInstance Win32_Service -Filter "Name='MyService'").ProcessId
$process = Get-Process -Id $id
$null = $process.Handle            # opens it, so its PID can't be reused
Stop-Service MyService
$process.WaitForExit(30000)        # True once it has exited
```

## Stop the `w3wp.exe` of one IIS app pool

The usual way is IIS's own: `appcmd recycle apppool "MyPool"` or `appcmd stop apppool "MyPool"` ([appcmd](https://learn.microsoft.com/en-us/iis/get-started/getting-started-with-iis/getting-started-with-appcmdexe), in `%windir%\System32\inetsrv`), or Recycle and Stop in IIS Manager. This recipe is for when that isn't an option, or when you want to send the worker process a signal.

Every app pool's worker process is a `w3wp.exe`, with its pool's name on its command line: `w3wp.exe -ap "MyPool" ...`. Search for both, from an elevated prompt. `-0` first, which lists the match and sends nothing. In `cmd`:

```bat
windows-kill -0 --name=w3wp.exe --command-line="-ap \"MyPool\""
```

Then see what a signal would do to that PID, and send it:

```bat
windows-kill --explain -SIGINT <pid>
windows-kill -SIGINT --name=w3wp.exe --command-line="-ap \"MyPool\"" --wait=30000
```

The last command searches again: if IIS has replaced the worker process since, the signal goes to the new one. If the PID may have changed, run the first two again before you send.

- **The quotes:** the outer ones keep the text together as one argument, and each `\"` is a quote inside it. Keep the inner ones: with the closing quote, `MyPool` doesn't match `MyPool2` too.
- **In PowerShell,** `\"` doesn't escape a quote. Put `--%` after the program's name, and PowerShell passes the rest of the line as it is (a `$variable` in it isn't filled in):

  ```powershell
  windows-kill --% -0 --name=w3wp.exe --command-line="-ap \"MyPool\""
  ```

  In PowerShell 7.3 and later, `'--command-line=-ap "MyPool"'` works too; Windows PowerShell 5.1 loses its inner quotes.
- **It usually needs an elevated prompt,** as `w3wp.exe` runs as the pool's own identity, not as you. A `w3wp.exe` that this account can't open is reported, with exit code 4.
- **A pool with several worker processes** (a web garden, or one being recycled) has several matches: nothing is sent (exit code 9) unless you add `--all`.
- **Don't count on a clean stop.** What `w3wp.exe` does with each signal wasn't tried here, and Windows ends a program without a handler for it at once, unless it is a Ctrl+C and the program ignores those. Read what `--explain` says, and test on a server that isn't in use.
- **IIS didn't ask for this end,** so it may start a new worker process at the next request, and may count the end as a crash: after 5 within 5 minutes, by default, [rapid-fail protection](https://learn.microsoft.com/en-us/iis/configuration/system.applicationhost/applicationpools/add/failure) takes the pool out of service.

## Signal from SSH, a service, a scheduled task or another session

```sh
windows-kill -SIGINT --wait=10000 <pid>                          # a console program
windows-kill -SIGKILL --allow-terminate <pid>                    # a window in another session
```

An SSH session, a service and a scheduled task that runs whether the user is logged on or not all run in session 0, while the user's programs run in the user's own session. What reaches a program across that line:

| Signal | A console program in another session | A window in another session |
| --- | --- | --- |
| `-SIGINT`, `-SIGBREAK`, `-SIGCLOSE` | delivered, its handler runs | not tried; a GUI program without a Ctrl handler of its own ends at once, with no cleanup, so don't |
| `-SIGTERM` | delivered (the close event), its handler runs | fails: exit 6, reason `other-session` (`no-window` before 4.0.0-beta.23), also with `--allow-thread-quit` |
| `-SIGKILL --allow-terminate` | not tried; it ends a process in any session | ends it |

Ctrl+C, Ctrl+Break and the close event go through a thread windows-kill starts inside the target, which works from any session, given the rights to open the target. A window is another matter: a program sees only the windows of its own session, so `-SIGTERM` finds none to close, and `--allow-thread-quit` doesn't reach it either. Since 4.0.0-beta.23 the library reports this as its own reason, `other-session`, and the command line says what to do instead. To close such a window the way the user would, run windows-kill in that session, for example from a scheduled task that runs only when the user is logged on (`schtasks /Create ... /RU <user> /IT`), which starts in the user's desktop session. From session 0, the choice is `-SIGKILL --allow-terminate`, which ends the program without asking it to save.

Tried on Windows 11 26H2, from SSH and from a scheduled task as SYSTEM, to a Node.js program and a WinForms program in the logged-on user's session. Not yet tried: a scheduled task as the user that runs whether the user is logged on or not.

## Let asyncio code clean up on Ctrl+C

```python
import asyncio


async def main():
    try:
        await serve()  # the program's work
    finally:
        await save()  # runs on Ctrl+C, and can still await


asyncio.run(main())
```

```sh
windows-kill -SIGINT --wait=10000 <pid>
```

`asyncio.run()` [turns the first Ctrl+C into a cancel of `main()`](https://docs.python.org/3/library/asyncio-runner.html#handling-keyboard-interruption): `finally` blocks and `async with` exits run, and can still await; then `asyncio.run()` raises `KeyboardInterrupt`. `loop.add_signal_handler()` [doesn't work on Windows](https://docs.python.org/3/library/asyncio-platforms.html#windows), so this is the way there. Tried with Python 3.14.

## Stop a Node.js program with worker threads

```js
import { isMainThread, parentPort, Worker } from 'node:worker_threads';

if (isMainThread) {
  const worker = new Worker(new URL(import.meta.url));
  // Ctrl+C reaches the main thread only: pass it on, and exit once the worker has finished.
  process.on('SIGINT', () => worker.postMessage('stop'));
  worker.once('exit', () => process.exit(0));
} else {
  const work = setInterval(() => {}, 1000); // stands for the worker's work
  parentPort?.once('message', async () => {
    // ... finish and save the worker's work ...
    clearInterval(work);
    parentPort?.close(); // nothing left to do: the worker exits
  });
}
```

```sh
windows-kill -SIGINT --wait=10000 <pid>
```

[A worker gets no signals](https://nodejs.org/api/worker_threads.html#class-worker), and when the main thread exits, its workers are stopped wherever they are. Handle `SIGINT` in the main thread, tell each worker, and exit once they're done. Tried with Node.js 26.

## Test a shutdown handler on Windows CI

Node's `child.kill('SIGINT')` ends the child on Windows without running its handlers, so a test of your Ctrl+C handling can't use it. windows-kill delivers a real Ctrl+C:

```js
import { spawn } from 'node:child_process';
import { kill } from 'windows-kill';

const child = spawn(process.execPath, ['server.js'], { stdio: 'inherit' });
// ... wait until the server is ready ...
await kill(child, 'SIGINT', { wait: 10000 }); // rejects with ETIMEDOUT if it didn't exit
```

Don't start the child with `detached: true`: that makes it ignore Ctrl+C. GitHub Actions' Git Bash shell also starts programs with Ctrl+C turned off; use `shell: pwsh` for such steps.

## Test what a program does at shutdown, or when its container stops

```sh
windows-kill -SIGSHUTDOWN --wait=10000 <pid>
```

When Windows shuts down, console programs get the shutdown event, not Ctrl+C, and so does a Windows container's entrypoint when Docker stops the container. `SIGSHUTDOWN` sends that event to one process, so a test can check what the program does then without shutting anything down; with `--wait`, windows-kill exits with an error if the program is still running 10 seconds later. A .NET Generic Host app (ASP.NET Core, a worker service) runs its graceful stop, Go's `signal.Notify` gets `syscall.SIGTERM`, Java runs its shutdown hooks and tokio's `ctrl_shutdown()` fires; Node.js, PowerShell and Python without a handler exit at once, with no cleanup (see [Which handler each signal reaches](signals.md)). On GitHub's Windows Server 2022 and 2025 runners, a .NET 10 host logged `ApplicationStopping` and `ApplicationStopped`, and a Go program's channel got `SIGTERM`.

## Stop a Playwright web server so its shutdown runs

Playwright's `webServer` ends the server on Windows with `taskkill /T /F` ([its code](https://github.com/microsoft/playwright/blob/7b024dac676c720c80178b46844a92347ce83f21/packages/utils/processLauncher.ts#L274-L277)), and ignores its `gracefulShutdown` option there, as [its documentation](https://playwright.dev/docs/test-webserver) says: a server that saves or cleans up on Ctrl+C never gets to. Start the server yourself in a global setup file instead, and return the teardown, which Playwright calls after the tests:

```js
import { spawn } from 'node:child_process';
import { killTree } from 'windows-kill';

export default async function globalSetup() {
  const server = spawn('npm run start', { shell: true, stdio: 'inherit' });
  for (let tries = 1; ; tries++) {
    try {
      await fetch('http://localhost:3000');
      break;
    } catch (error) {
      if (tries === 100) throw error;
      await new Promise((resolve) => setTimeout(resolve, 300));
    }
  }
  // Playwright calls this after the tests.
  return () => killTree(server, 'SIGINT', { forceAfter: 5000, endBatchPrompt: true });
}
```

Name it in `playwright.config` with `globalSetup`, in place of `webServer`. With `shell: true`, `npm run start` runs as `cmd.exe`, npm, another `cmd.exe` and the server, and `killTree` sends Ctrl+C to each, deepest first, then ends what is left after 5 seconds. On GitHub's Windows runner with Playwright 1.66, the server's `SIGINT` listener ran and saved; under `webServer` with `gracefulShutdown: { signal: 'SIGINT' }`, it got no signal at all. `killTree` works on Windows only: on Linux and macOS, keep `webServer`, whose `gracefulShutdown` works there.

## Stop a Windows container's app cleanly: a preStop hook

When Docker stops a Windows container, the entrypoint gets the shutdown event, and Windows ends every process 5 seconds later ([Kubernetes on Windows](https://kubernetes.io/docs/concepts/windows/intro/)). A program that cleans up only on Ctrl+C, as Node.js and Python programs do, is ended without its cleanup (see [Which handler each signal reaches](signals.md)). A Kubernetes `preStop` hook runs before that, and can send Ctrl+C instead. Have the entrypoint script write its PID to a file, here in PowerShell:

```powershell
$PID | Set-Content C:\app\pid.txt
& C:\app\node.exe C:\app\server.js
```

Then send Ctrl+C to that tree in the hook:

```yaml
lifecycle:
  preStop:
    exec:
      command: ["powershell", "-NoProfile", "-Command", "C:\\wk\\windows-kill.exe -SIGINT --tree --wait=20000 (Get-Content C:\\app\\pid.txt)"]
```

The app gets Ctrl+C first, then PowerShell, which stops the script. Keep `--wait` under the pod's `terminationGracePeriodSeconds` (30 seconds by default), which counts the hook's time too. With Docker alone, run the same command with `docker exec` before `docker stop`, but don't wait for `docker exec` without a limit: it didn't return once the container had exited. Run it inside the container: windows-kill on the host couldn't send Ctrl+C to a process in a process-isolated container in our test, even by its host PID (see [Which handler each signal reaches](signals.md)).

This was tried with Docker 29.7 on GitHub's Windows Server 2022 runner, a `servercore:ltsc2022` image and `docker exec` in place of Kubernetes: the Node.js app's `SIGINT` listener ran and saved, and the container exited with 0. With `docker stop` alone, the app was ended within a second, with exit code 0xC000013A and no cleanup. Kubernetes itself wasn't tried.

## Interrupt a command in a PowerShell or Python session, and keep the session

```sh
windows-kill -SIGINT <pid>
```

An agent or tool that keeps a shell open, writing commands to PowerShell or Python through a pipe, can stop a command that hangs without losing the session: send Ctrl+C to the shell's process. Only the running command stops, the rest of its line included; variables, imports and the current folder stay, and the shell reads the next command. Leave out `--wait`: the shell doesn't exit, so the wait would only time out. In Node.js that is `kill(child, 'SIGINT')`, in Python `windows_kill.kill(proc, "SIGINT")`; both return once the Ctrl+C is sent. Don't start the shell in a new process group (Node's `detached: true`), which makes it ignore Ctrl+C.

On GitHub's Windows Server 2022 and 2025 runners, PowerShell 7.6 and Windows PowerShell 5.1 (started with `-NoLogo -NoProfile -Command -`) and Python 3.14 (`python -q -i`) each stopped a 60-second sleep at once, then printed a variable set before it and went on taking commands. Once Python has had a `KeyboardInterrupt`, it exits with 0xC000013A whatever code it's given ([`Py_RunMain`](https://github.com/python/cpython/blob/d9f84e0a076ab92f844795f7d3fc8377679ccb6d/Modules/main.c#L838-L858)). A shell in a pseudoconsole, as in a terminal, wasn't tried.

## Get a thread dump from a background JVM

```sh
windows-kill -SIGBREAK <pid>
```

HotSpot prints a thread dump to the JVM's console on Ctrl+Break and keeps running, unless it was started with `-Xrs`. `jcmd <pid> Thread.print` does the same when the JDK's tools are at hand.

## Get a thread dump, then stop it

A program that hangs in CI should say where before it is ended. One command asks with Ctrl+C, then with Ctrl+Break, and ends what is left:

```sh
windows-kill "--escalate=INT:10s,BREAK:5s,KILL" --allow-terminate --tree <pid>
```

Each step goes only to processes still running, so one that stops on Ctrl+C is never sent the rest. The exit code is 0 once all have exited; `--json` says which step each exited after (`ended_by`).

What Ctrl+Break prints depends on the runtime:

- **Java:** HotSpot prints [a thread dump](#get-a-thread-dump-from-a-background-jvm) to the JVM's stdout and keeps running, so it lands in the job's log before the `KILL` step.
- **Go** prints nothing by itself on Windows: without `signal.Notify`, Ctrl+Break ends the program. With it, Ctrl+C and Ctrl+Break both arrive as `os.Interrupt`, so take the second one as "dump": `pprof.Lookup("goroutine").WriteTo(os.Stderr, 2)`, from `runtime/pprof`, writes every goroutine's stack.
- **.NET** has no built-in dump on Ctrl+Break either: it ends the program, or runs your `Console.CancelKeyPress` handler, which can log what the program was doing. For the stacks, run [`dotnet-stack`](https://learn.microsoft.com/en-us/dotnet/core/diagnostics/dotnet-stack) (`dotnet-stack report -p <pid>`) first, then the command above.

For a program that needs no Ctrl+Break, `-SIGINT --tree --force-after=10s <pid>` is shorter. Unlike `--escalate`, it never ends a process that Ctrl+C couldn't be sent to, nor a skipped `cmd.exe`.
