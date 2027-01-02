# windows-kill

[![npm@next](https://img.shields.io/npm/v/windows-kill/next?label=npm%40next&logo=npm)](https://www.npmjs.com/package/windows-kill?activeTab=versions)
[![Downloads](https://img.shields.io/npm/dm/windows-kill)](https://www.npmjs.com/package/windows-kill)
[![CI](https://img.shields.io/github/actions/workflow/status/ElyDotDev/windows-kill/ci.yml?branch=develop&label=CI)](https://github.com/ElyDotDev/windows-kill/actions/workflows/ci.yml)
[![Node.js](https://img.shields.io/badge/node-%E2%89%A522.12-339933)](#install)
[![Node-API](https://img.shields.io/badge/Node--API-v8-339933)](https://nodejs.org/api/n-api.html)
[![Windows](https://img.shields.io/badge/Windows-x64%20%7C%20ia32%20%7C%20arm64-0078D4)](#install)
[![Types](https://img.shields.io/badge/types-included-3178C6?logo=typescript)](#typescript)
[![License: MIT](https://img.shields.io/github/license/ElyDotDev/windows-kill)](LICENSE)

`process.kill` that works on Windows.

On Windows, Node's `process.kill(pid, 'SIGINT')` doesn't send Ctrl+C at all: it ends the process on the spot, and its `SIGINT` handler never runs. This package sends a real Ctrl+C instead, to that one process, so it can shut down cleanly. On Linux and macOS it simply calls `process.kill`.

```js
import { kill } from 'windows-kill';

await kill(pid, 'SIGINT');
```

## Install

```sh
npm install windows-kill@next
```

The package has no install script, so npm 12, which blocks install scripts by default, has nothing to block or to ask you to approve.

- **Node.js 22.12** or newer, Electron (packaged apps too, see [Compatibility](#compatibility)), and Bun. A later 4.x may drop a Node.js version whose support has ended.
- **Windows 10 / Server 2016** or newer: x64, ia32 (32-bit) and ARM64. On Linux and macOS it uses `process.kill`. On ARM64 Windows, an x64 Node.js or Electron (running emulated) reaches a native ARM64 console program only through the helper method: `SIGINT` and `SIGBREAK` work if it has a console, and `SIGCLOSE`, `SIGSHUTDOWN` and a `SIGTERM` to a console program without a window don't. It is the same the other way round, from an ARM64 build to x64 and 32-bit programs, so use the build of the target's architecture.
- Everything comes prebuilt in the package: nothing compiles and nothing downloads. One build works on every Node.js version and in Electron.

4.x is in beta under the `next` tag, and `latest` stays on 0.3.4 until 4.0.0 is out. Coming from 0.3? Your code keeps working; see [Upgrading from 0.3](#upgrading-from-03). What's new is in the [changelog](https://github.com/ElyDotDev/windows-kill/blob/v4.0.0-beta.27/CHANGELOG.md).

## Usage

```js
import { kill, killSync, killTree, WindowsKillError } from 'windows-kill';

await kill(pid, 'SIGINT');                    // Ctrl+C, to that process only
await kill(child, 'SIGBREAK');                // a ChildProcess works too
await kill(pid, 'SIGTERM', { wait: 5000 });   // ask it to close; wait up to 5 s for it to exit
await killTree(pid, 'SIGINT');                // the process and its descendants, deepest first
killSync(pid, 'SIGINT');                      // blocking

try {
  await kill(pid, 'SIGINT');
} catch (error) {
  if (error instanceof WindowsKillError && error.code === 'ESRCH') {
    // no such process
  }
}

const result = await kill(pid, 'SIGINT', { reject: false });  // resolves even when not sent
if (!result.ok) console.log(result.status, result.reason);
```

Importing the package changes nothing on its own: `process.kill` stays Node's.

## Command line

The package has the `windows-kill` command: the same command line as `windows-kill.exe`, with the same options, `--json` output and exit codes ([using the command line](https://github.com/ElyDotDev/windows-kill#using-the-command-line)). It is built into the package's addon, so nothing more is downloaded. Until 4.0.0 is out, name the version: `latest` is 0.3.4, which has no command.

```sh
npx windows-kill@next -SIGINT 1234
npx windows-kill@next -SIGTERM --wait=5000 --tree 1234
npx windows-kill@next --json -SIGBREAK 1234
npx windows-kill@next "--escalate=INT:2s,BREAK:3s,KILL" --allow-terminate 1234   # one after the other; PowerShell needs the quotes (since 4.0.0-beta.26)
npx windows-kill@next -SIGINT --port=3000 --ok-if-missing   # exit 0, not 3, if nothing listens there (since 4.0.0-beta.26)
npx windows-kill@next --explain -SIGINT 1234   # what would that do? nothing is sent
npm exec -- windows-kill@next -SIGINT 1234
```

- `npx` asks before it downloads a package: in scripts, use `npx --yes windows-kill@next ...`, or add the package to your project, where `npx windows-kill` and npm scripts find it without a download. Every project that depends on the package, also through another package, gets the command in `node_modules/.bin`, and npm scripts run that one before a `windows-kill` installed elsewhere.
- `npm exec windows-kill -SIGINT 1234` doesn't work: npm takes `-SIGINT` for itself. Use `npx`, or `npm exec --` as above.
- In PowerShell, quote a list: `windows-kill '--method=helper,kernel32' -SIGINT 1234`. Without the quotes, npm's PowerShell wrapper passes `helper kernel32`, and the command refuses it.
- The command has your Node.js's architecture, not the machine's. An x64 Node.js on ARM64 Windows has the limits in [Install](#install), and a 32-bit Node.js can't reach 64-bit programs as a 64-bit one can ([how it works](https://github.com/ElyDotDev/windows-kill#how-it-works)).
- It turns on the debug privilege, as `windows-kill.exe` does (the package's functions don't). Don't run it from an elevated prompt: npm's folders, which it runs from, can be changed by any program of yours. For elevated use, run `windows-kill.exe` from the release zip or Chocolatey ([security](https://github.com/ElyDotDev/windows-kill/blob/v4.0.0-beta.27/docs/security.md)).
- An argument with the character U+FFFD is refused (exit code 1), which `windows-kill.exe` takes: Node.js turns an argument that isn't valid UTF-16 into U+FFFD before the command sees it, so the two can't be told apart, and either could name another service.
- On Linux and macOS it says `windows-kill: this command works on Windows only. Here, use kill.` and exits with 1.

## API

| Function | Returns |
| --- | --- |
| `kill(target, signal = 'SIGTERM', options?)` | `Promise<KillResult>` |
| `killSync(target, signal = 'SIGTERM', options?)` | `KillResult` |
| `killTree(target, signal = 'SIGTERM', options?)` | `Promise<KillTreeResult>` |
| `killTreeSync(target, signal = 'SIGTERM', options?)` | `KillTreeResult` |
| `stopService(name, options?)`, `stopServiceSync(name, options?)` | `Promise<StopServiceResult>`, `StopServiceResult`: stops a Windows service through the Service Control Manager, as `sc stop` does (`name` as `sc query` shows it). Options: `wait`, `forceAfter` (only a service with a process of its own; refused, with nothing sent, for a shared `svchost` process, a driver, or a service already starting or stopping), `ctrlCExitCode`, `cancelSignal` (`stopService` only), `trace`, `reject`. The result has `ok`, `service`, `pid`, `method`, `status`, `win32Error`, `exited`, `forced`. `method` is `'service'` once the stop was asked for, also when the call then failed, and `null` if nothing was asked; it is only for results, and the `methods` option refuses it (added in 4.0.0-beta.22). A service that doesn't answer the stop holds the call up: Windows gives it 30 seconds, on some machines minutes, and `cancelSignal` doesn't shorten that. The stop then counts as asked for, and `wait` and `forceAfter` start. `forceAfter` then ends the process only if the service reports that it is stopping: one that hangs without reporting that is left running, and the result has `forced` and `exited` false, with `win32Error` 1053 (since 4.0.0-beta.22). Usually needs administrator rights. Windows only; added in 4.0.0-beta.15. |
| `exists(target)` | `boolean`: whether the process exists, as POSIX `kill(pid, 0)` tells; nothing is sent. `killSync(target, 0)` as a boolean: `true` also for a process this account can't open. Throws `EINVAL` for a PID Windows never gives out. Off Windows, `process.kill(pid, 0)`. Added in 4.0.0-beta.22. |
| `explain(target, signal = 'SIGTERM', options?)` | `KillExplanation`: what `killSync` with the same signal and options would do, and why; nothing is sent, no helper started and no process ended. `status`, `method` (the one that would go first), `reason`, `win32Error`, `ok`, `requested`, `ctrlCIgnored`, `sentBreak` and `guiProgram` as the send would give them; `machine` and `subsystem` (`IMAGE_FILE_MACHINE_*` and `IMAGE_SUBSYSTEM_*` numbers, 0 if unknown), `ignoresCtrlC` and `othersOnConsole` (`null`: unknown, or not checked); and `kernel32`, `helper`, `window`, `terminate`, each a `KillMethodCheck` with `check` (`'not-tried'`, `'passed'`, `'unsure'`, `'refused'`), `reason` and `win32Error`. A send that would fail is the answer, not an error: it throws only for wrong arguments, the options `killSync` would refuse included, and signal 0 (use `exists`); `wait`, `forceAfter`, `trace` and `reject` are checked as `killSync` checks them, then don't apply (before 4.0.0-beta.24, `wait` and `forceAfter` were refused). `ok` means only that nothing seen would stop it: `'unsure'` marks a method only the attempt can tell about. No promise: the process can change before a send, and some things show only from a real send (whether it has a console, and who else is on it, never shows here). The [command line's `--explain`](https://github.com/ElyDotDev/windows-kill#what-would-it-do) says more. Windows only: throws `ENOTSUP` elsewhere. The library's `wk_explain`; added in 4.0.0-beta.22. |
| `setHelperTimeout(ms)` | How long a send waits for a helper program to start and send the event, in milliseconds, instead of 10000: for a machine whose security software holds up new programs. `null` goes back to 10000; at most 3600000, or `ERR_OUT_OF_RANGE`. A helper that takes longer is ended, and the send fails with status `'system'` (code `ERR_WINDOWS_KILL_SYSTEM`, `win32Error` 1460); no other method is tried, as the signal may have gone out. One for the whole process, Workers included, for the sends that start after it returns. Windows only: elsewhere it only checks `ms`. The library's `wk_set_helper_timeout`; added in 4.0.0-beta.24. The `windows-kill` command takes `--helper-timeout=MS`. |
| `setTrace(callback)` | Gives the lines of the trace (the `trace` option) to `callback` instead of stderr, for a program with no stderr to look at, such as a GUI program or a service; `null` goes back to stderr. Each is a `TraceEvent` with `pid`, `signal` (`null` for a service stop), `method` (`'service'` for a service stop), `outcome` (`'delivered'`, `'not-attempted'`, `'failed'`, `'requested'`, `'unknown'`), `win32Error`, `othersMayHaveReceived`, `processNotEnded` and `text`, the line stderr would get. It runs on your JavaScript thread, never on the library's: the native call keeps a traced call's lines, and they reach `callback` in their order right after it, before a Sync function returns or the promise settles. So it may call windows-kill, and it sees a long `wait`'s lines only once the wait is over. An exception from it is dropped, and the rest of the lines still come. One for each thread: a Worker sets its own. Windows only: elsewhere nothing is traced. The library's `wk_set_trace`; added in 4.0.0-beta.22. |
| `find(match)` | `MatchedProcess[]`: the processes that match, held open. See [Searches](#searches). Windows only; added in 4.0.0-beta.24. |
| `killMatching(match, signal = 'SIGTERM', options?)`, `killMatchingSync(...)` | `Promise<KillTreeResult>`, `KillTreeResult`: `kill` with `options` to each process `find` finds; several are refused unless `match.all`. See [Searches](#searches). Windows only; added in 4.0.0-beta.24. |
| `version` | The package's version, the same as the library's. |

`target` is a PID or anything with a `pid`, such as a `ChildProcess`. A `ChildProcess` that has exited is never signaled, since Windows may already have given its PID to another process: `kill` rejects with `ESRCH` instead, as Node's own `child.kill()` does nothing then. A signal that isn't supported is `EINVAL` all the same: wrong arguments come first (since 4.0.0-beta.22).

The Promise forms run each call on a thread of its own, so a slow send or a long `wait` never holds up file, DNS or crypto work elsewhere in your app.

### Signals

| Signal | Number | On Windows |
| --- | --- | --- |
| `'SIGINT'` | 2 | Ctrl+C. The target's `SIGINT` handlers run. |
| `'SIGBREAK'` | 21 | Ctrl+Break. |
| `'SIGTERM'` (default) | 15 | Asks the program to close: `WM_CLOSE` to its windows, or the console close event for a console program without one. It may refuse: `result.requested` is true, and `wait` tells you whether it exited. |
| `'SIGCLOSE'` | | The console close event, as when its console window is closed. With `closeEndsProcess`, the program is ended if it is still running after its handler, as Windows does. |
| `'SIGSHUTDOWN'` | | The shutdown event, as when Windows shuts down or a Windows container stops. .NET apps on the Generic Host (ASP.NET Core, worker services) run their graceful stop on it; on .NET 10, `SIGCLOSE` and `SIGTERM` don't. A program without a handler for it is ended. Added in 4.0.0-beta.14. |
| `'SIGKILL'` | 9 | Ends the process at once (TerminateProcess), with no cleanup. Its children keep running. |
| `0` | 0 | Checks that the process exists, as `process.kill(pid, 0)` does; nothing is sent. On Windows the library checks (`wk_process_exists`): a process this account can't open is `permission` (EPERM), as elsewhere. |

Off Windows, every signal `process.kill` accepts.

> **Ctrl+C that does nothing?** A process started in a new process group without a console of its own ignores Ctrl+C unless it turns it back on, even though the send succeeds. That includes Node's `spawn` with `detached: true`, and anything such a process starts. The result's `ctrlCIgnored` is then true (when it can be read). Send `SIGBREAK` to those, or pass `breakIfCtrlCIgnored: true` to have it sent in that case.

> A process that lets itself be queried but not waited on (it refuses `SYNCHRONIZE`) gets a plain `kill`, but `wait`, `forceAfter` and `killTree` send it nothing and report `permission` (`EPERM`); in a tree, such a descendant is counted in `unopened` and not signaled. Your process with the debug privilege turned on is never refused this way. See [Security](https://github.com/ElyDotDev/windows-kill/blob/v4.0.0-beta.27/docs/security.md#what-you-can-expect).

### Options

| Option | Type | |
| --- | --- | --- |
| `wait` | `number` (ms) | Wait for the process to exit. `kill` rejects with `ETIMEDOUT` if it is still running; with `reject: false`, check `result.exited`. `Infinity` is the longest wait, about 49 days. It keeps Node running until it ends (see `cancelSignal`). Not with signal `0`. |
| `forceAfter` | `number` (ms) | If the process is still running this long after the signal, send it `SIGKILL`, then wait for it to exit (at least 1 s more if it was ended, past `wait` if need be); `result.forced` tells. Only after the signal was delivered: if it wasn't (a program with no console to take Ctrl+C, say), the call fails as without `forceAfter`, and nothing is forced. On Windows the `SIGKILL` goes through the handle held since before the signal, so never to another process given the PID. `Infinity` is the longest, about 49 days, as for `wait`. Implies `wait`, which then defaults to `forceAfter` + 5000 and can't be less than `forceAfter`. Trees: counted from the end of the last send attempt (one that times out in a helper delays it), each process the signal reached that is still running then, except a skipped `cmd.exe`, which is never forced. Not with `SIGKILL` or `0`. |
| `cancelSignal` | `AbortSignal` | Promise forms only. Aborting it rejects with an `AbortError` (`code` `'ABORT_ERR'`, the signal's reason as `cause`), even with `reject: false`. Aborted before the call, nothing is sent; during the wait, the signal was sent already, the wait ends at once, and nothing is forced after it. The error's `result` is what the call would have given with `reject: false`, and is read the same way (see the result tables below), or `undefined` if the abort kept it from sending (added in 4.0.0-beta.20). Wrong arguments give their own error, aborted or not. |
| `reject` | `boolean` | `false`: resolve (or return) the result even when the signal wasn't sent, instead of rejecting (throwing); check `result.ok`. Invalid arguments still reject (throw). Default `true`. |
| `allowConsoleWide` | `boolean` | When the target can only be reached through its console, signal every process on that console, as Ctrl+C typed in it would. This process is never signaled. Not for trees (`false` is accepted). |
| `allowEndSession` | `boolean` | SIGTERM to an app with no visible window (a tray app): ask it to close the way an installer does, with the end-session messages to its hidden windows. Without it, such an app is refused with reason `'flag-required'`. |
| `allowThreadQuit` | `boolean` | SIGTERM to a GUI program with no top-level window, only a message loop: post WM_QUIT to its threads, so the loop may end and it exit (wait to know). Never sent to a program with a top-level window (message-only windows don't count); a console program gets its close event instead. Without it, such a program is refused with reason `'no-window'`; one in another session is refused with `'other-session'` with it too. Added in 4.0.0-beta.15. |
| `allowCritical` | `boolean` | Signal a critical system process too (csrss, wininit, services: its end crashes Windows). Without it, any signal to one, or to a process whose criticality can't be read, is refused with `ERR_WINDOWS_KILL_PROTECTED_MATCH`, and so is a whole tree or search that has one when it is listed: nothing is sent. Added in 4.0.0-beta.27. |
| `breakIfCtrlCIgnored` | `boolean` | SIGINT to a process that ignores Ctrl+C: send SIGBREAK instead; `sentBreak` says so. A process without a Ctrl+Break handler is ended at once, with no cleanup. PowerShell (pwsh and powershell.exe) doesn't end on Ctrl+Break: it stops in its debugger and waits at a `[DBG]` prompt. Send `SIGCLOSE` or `SIGTERM` to end it. |
| `ctrlCExitCode` | `boolean` | `SIGKILL` and `forceAfter` end the process with exit code 0xC000013A, as Ctrl+C does, instead of 1: its parent sees it as interrupted. Added in 4.0.0-beta.14. |
| `closeEndsProcess` | `number \| boolean` | `SIGCLOSE` only: milliseconds (`true`: 5000) to wait for the close handler before ending the process; `false` doesn't end it. Not for trees (`false` is accepted). |
| `methods` | `KillMethod[]` | Delivery methods to allow: `'kernel32'`, `'helper'`, `'window'`, `'terminate'`. The default is right for nearly everyone. |
| `trace` | `boolean` | Write each delivery attempt to stderr, or give it to `setTrace`'s function. `NODE_DEBUG=windows-kill` turns it on for every call, and logs each call's outcome. |
| `descendantsOnly` | `boolean` | Trees only (`kill` and `killSync` refuse `true`, since 4.0.0-beta.22): `true` signals the descendants alone, not the process itself; with none, `ESRCH` (`listStatus: 'no-such-process'`). Default `false`. Renamed from `includeRoot` (its opposite) in 4.0.0-beta.16: passing `includeRoot` throws, until 5.0.0. |

Off Windows, only `wait`, `forceAfter`, `cancelSignal` and `reject` apply. There the blocking functions don't take `wait` or `forceAfter`, because a child of this process can't be seen to exit while the event loop is blocked: they throw `ENOTSUP`. `forceAfter` sends its `SIGKILL` by PID there: a plain PID could be another process's by then, if its own exited and the PID was given out again during the wait. That can't happen with a `ChildProcess`: Node.js holds its PID until it has seen it exit, and then nothing is sent.

### Results

`kill` resolves when the signal was delivered (for `SIGTERM`, requested) and, with `wait`, once the process has exited:

| Field | |
| --- | --- |
| `ok` | The signal was delivered, or the close request was posted. |
| `requested` | `SIGTERM`: the close request was posted; the program may still refuse it. |
| `pid`, `signal` | As given. |
| `method` | How it was delivered: a `KillMethod`, `'process.kill'` (off Windows), or `null` (nothing delivered, and signal `0` on Windows). |
| `status` | `'ok'`, `'requested'`, or why not: `'no-such-process'`, `'permission'`, `'invalid-argument'`, `'not-attached'`, `'method-unavailable'`, `'system'`. With `'system'` the signal may still have been sent: a helper program timed out, say, or a service took the stop but its state couldn't be read after. |
| `reason` | Why no method could deliver it (status `'method-unavailable'`), else `null`. |
| `win32Error` | The Windows error of the failing step, `0` if none. |
| `othersMayHaveReceived` | Helper method: a process joined the target's console during the send and may have received it too. |
| `processNotEnded` | `SIGCLOSE` with `closeEndsProcess`: the process was still running afterwards and couldn't be ended. |
| `ctrlCIgnored` | `SIGINT` was sent, but the process ignores Ctrl+C (started in a new process group, or it turned Ctrl+C off), so nothing happens. `SIGBREAK` reaches it. |
| `sentBreak` | `breakIfCtrlCIgnored`: the process ignores Ctrl+C, so `SIGBREAK` was sent instead. |
| `guiProgram` | a console signal went to a GUI program: its own Ctrl handler ran if it set one up; if not, Windows ended it at once (exit code 0xC000013A). `SIGTERM` asks it to close (added in 4.0.0-beta.16) |
| `exited` | With `wait`: whether the process exited in time; `undefined` without `wait`. |
| `forced` | With `forceAfter`: it was still running then, and `SIGKILL` was sent. |

In TypeScript, `if (result.ok)` narrows `status` to `'ok' | 'requested'` and `reason` to `null`; `KillResult` is `KillDelivered | KillNotDelivered`. A tree result's `ok` narrows its `listStatus` to `'ok'` and `unopened` to `0`, and a `StopServiceResult`'s narrows `status` as a `KillResult`'s does.

### Errors

A signal that wasn't delivered makes `kill` reject with a `WindowsKillError` (`killSync` throws one). It has `code`, `pid`, `reason`, `win32Error` and the failed `result`:

| `code` | |
| --- | --- |
| `ESRCH` | No such process. |
| `EPERM` | Not allowed: an elevated process, say. |
| `EINVAL` | A signal or PID this platform can't take. |
| `ETIMEDOUT` | With `wait`: still running afterwards. With `closeEndsProcess`: still running, and couldn't be ended. |
| `ENOTSUP` | Not possible on this platform. |
| `ERR_WINDOWS_KILL_NOT_ATTACHED` | No console it can reach. |
| `ERR_WINDOWS_KILL_NO_METHOD` | No method could deliver it; see `error.reason`. |
| `ERR_WINDOWS_KILL_PROTECTED_MATCH` | A search matched this process, one that started it, or PID 0 or 4; or a search, a send or a tree has a critical system process in it (see `allowCritical`; since 4.0.0-beta.27). Nothing was found or sent (added in 4.0.0-beta.24). A child that a forced end finds later is refused on its own, after the others were sent: the error's result says what was done. |
| `ERR_WINDOWS_KILL_ANCESTORS_UNKNOWN` | A search can't tell who started this process (Git Bash); nothing was found or sent (added in 4.0.0-beta.24). |
| `ERR_WINDOWS_KILL_SEVERAL_MATCHES` | `killMatching` found several processes without `match.all`; nothing was sent (added in 4.0.0-beta.24). |
| `ERR_WINDOWS_KILL_SYSTEM` | A Windows call failed; see `error.win32Error`. The signal may have been sent all the same, so sending it again could signal the process twice. |

`ESRCH`, `EPERM` and `EINVAL` are the codes `process.kill` uses. Invalid arguments reject (in the Sync forms, throw) with a `TypeError` or `RangeError` carrying Node's codes (`ERR_INVALID_ARG_TYPE`, `ERR_INVALID_ARG_VALUE`, `ERR_OUT_OF_RANGE`), `reject: false` or not.

If a missing process is fine, `catch (e) { if (e.code !== 'ESRCH') throw e; }` lets only that through; `reject: false` would hide a permission or delivery failure too. `stopService` gives the same error for a service that doesn't exist or isn't running.

On Windows, an install whose addon can't be used gives a plain `Error` at the first call, `reject: false` or not, with one of these codes:

| `code` | |
| --- | --- |
| `ERR_WINDOWS_KILL_NO_ADDON` | The package has no addon for this architecture, or its `prebuilds/` folder is missing (a bundled app, say). |
| `ERR_WINDOWS_KILL_ADDON_VERSION` | The addon is from another version of the package: reinstall it. |
| `ERR_WINDOWS_KILL_ADDON_IN_ASAR` | Electron: the addon is packed inside an `.asar`. Unpack it, as [Compatibility](#compatibility) shows (added in 4.0.0-beta.22). |

### Process trees

`killTree` is for a program started through `cmd /c`, `npm run` or a watcher, where the PID you have is the wrapper's. It signals the process and its descendants, each on its own, deepest first and the given process last. While it works it holds every process open, so a PID reused meanwhile is never signaled. A process that exits before its turn counts as done. A process started after the listing isn't signaled, but when its parent is ended by force (`SIGKILL` or `forceAfter`), it is ended too (since 4.0.0-beta.22). It then comes after the given process in `processes`, with the method `'terminate'`. Under Git Bash, MSYS2 or Cygwin it misses what bash started through `sh`, a script or another MSYS program, such as npm's `npm`: [what to do](https://github.com/ElyDotDev/windows-kill/blob/v4.0.0-beta.27/docs/recipes.md#a-tree-started-from-git-bash-msys2-or-cygwin). Windows only: elsewhere it rejects with `ENOTSUP`, or with `EINVAL` for a signal that Windows doesn't have.

A `cmd.exe` running a batch file (`cmd /c`, `npm.cmd`) is skipped for `SIGINT` and `SIGBREAK`. Signaled, it would ask "Terminate batch job (Y/N)?" and wait for an answer; left alone, it goes on when its children exit, and may not exit itself. Its entry has `skipped: true`. It asks all the same when a child of it ends by Ctrl+C (exit code 0xC000013A, as Node.js without a `SIGINT` listener does), and waits. With `endBatchPrompt: true` (trees only, as `descendantsOnly`), `killTree` then ends it, watched for within `wait` or for 5 seconds without it, and its entry has `forced: true`. It's off by default: an interactive `cmd.exe` looks the same, and would be closed instead of going back to its prompt.

It resolves `{ ok, listStatus, pid, signal, unopened, win32Error, processes }`:

| Field | |
| --- | --- |
| `ok` | The outcome: every process was signaled (or skipped, or had exited), and with `wait`, every one exited. |
| `listStatus` | Only about listing the tree: `'ok'` when the process and its descendants were found, even if some couldn't be signaled; otherwise why nothing was sent. |
| `unopened` | Descendants this process can't open (an elevated process, say), so not signaled. |
| `win32Error` | The Windows error behind `listStatus`, `0` if none. With `'protected-match'`, `0` is a critical process, and any other is why Windows couldn't say whether one is. Also in `error.win32Error`. Added in 4.0.0-beta.27. |
| `processes` | One `KillResult` per process, plus `skipped`, in the order sent. An entry with `pid` `0` is no process: a forced end couldn't look for children started later, so some may still be running. Its `status` is `'system'`, and `ok` is false (added in 4.0.0-beta.22). |

It rejects with a `WindowsKillError`, with this object as `error.result`, when a process couldn't be signaled, one couldn't be opened (`EPERM`), one was still running after `wait` (`ETIMEDOUT`), or the process wasn't found (`ESRCH`). With `reject: false` it resolves the object instead.

### Searches

`find` and `killMatching` pick processes by what they run or do instead of by PID. The `match` object takes `name`, the program's file name (`'node.exe'`); `path`, its full path; `directory`, a folder it is in at any depth (`C:\App` finds `C:\App\bin\b.exe`, not `C:\App2\c.exe`); `commandLine`, text its command line contains; `envName`, a variable in its environment, with `envValue` only where it has exactly that value (Children inherit it, so a program started with `MY_JOB=123` is found with everything it started; the name is compared case ignored, as Windows does, the value exactly. Your own process and the ones that started it are skipped, as for the command line text, and so are console hosts. A process whose environment can't be read (another user's, an elevated one, a protected one) isn't found. It needs a 64-bit process on 64-bit Windows: a 32-bit one gets the system error. Nothing read, nor the value, is ever printed or returned.); `port`, a TCP port it listens on (not clients connected to it). A process must match each one given. Case is ignored, and there are no wildcards. The library's `wk_open_matching`; the command line's `--name`, `--path`, `--directory`, `--command-line`, `--env` and `--port`.

Never found: this process, the processes that started it, PID 0 and PID 4. If one of them matches, the search throws `ERR_WINDOWS_KILL_PROTECTED_MATCH` and finds nothing, so a search for `node.exe` from a program that runs in Node.js ends nothing. A search by `commandLine` skips them instead: the text is in their command lines too. A critical system process that matches always refuses the whole search, by command line too (since 4.0.0-beta.27), unless `match.allowCritical` lets it be found; a send to one, or to a search's matches, needs the send's option of the same name. When who started this process can't be told (under Git Bash, MSYS2 or Cygwin, whose launcher may have exited), it throws `ERR_WINDOWS_KILL_ANCESTORS_UNKNOWN` unless `allowUnknownAncestors: true`.

`find` returns a `MatchedProcess` for each, held open: while it is, its PID can't go to another process, so `kill`, `killTree` and `explain` given it reach the process that was found. `kill` and `killTree` send through the handle itself (the library's `wk_send_wait_handle` and `wk_send_tree_handle`; since 4.0.0-beta.25), and a call under way keeps the process held until it ends, even if `close()` comes meanwhile; `explain` reads it by its PID. For a root that has exited, still held, `killTree` signals the children it left running, and the root's own entry (its `pid` the match's; none with `descendantsOnly`) has status `'no-such-process'`. `close()` it when done; its `pid` is `undefined` from then on. No match is `[]`.

```js
import { find, kill, killMatching } from 'windows-kill';

const [server] = find({ port: 3000 });
if (server) {
  await kill(server, 'SIGINT', { wait: 5000 });
  server.close();
}
await killMatching({ commandLine: '--my-worker', all: true }, 'SIGINT', { wait: 5000 });
```

`killMatching` is the library's `wk_send_matching`: the same search, then the signal to each through the handle it holds, with one deadline for `wait` and `forceAfter` for them all. It resolves a `KillTreeResult` with `pid` 0 and one entry per process. Several matches are refused unless `match.all`, as the command line's `--all`: `listStatus` `'several-matches'`, nothing sent, and an entry per match (status `'several-matches'`) says which. No match is `'no-such-process'` (`'permission'` if some matched but couldn't be opened); a refused search is `'protected-match'` or `'ancestors-unknown'`. It rejects as `killTree` does, unless `reject: false`.

### TypeScript

Types are included, named after the functions: `KillOptions` (`KillSyncOptions` for `killSync`, without `cancelSignal`), `KillResult` (`KillDelivered | KillNotDelivered`), `KillStatus`, `KillReason`, `KillSignal`, `KillMethod`, `KillTarget`, `WindowsKillErrorCode`, and for trees `KillTreeOptions`, `KillTreeSyncOptions`, `KillTreeResult`, `KillTreeListStatus` and `KillTreeEntry`. `ProcessMatch` and `MatchedProcess` are for the searches (added in 4.0.0-beta.24).

## Compatibility

- **CommonJS:** the package is ESM only, and `require('windows-kill')` works on Node.js 22.12+, where `require()` loads ES modules.
- **TypeScript compiling to CommonJS:** needs TypeScript 5.8+ with `"module": "nodenext"`, or 5.9+ with `"node20"`. `node16`, or `nodenext` before 5.8, reports TS1479.
- **Jest:** run it in ESM mode (`NODE_OPTIONS=--experimental-vm-modules`). In its default CommonJS mode, Babel must transform the package, `import.meta` included: add `windows-kill` to `transformIgnorePatterns`' exceptions and use `babel-plugin-transform-import-meta`.
- **Deno 2:** `import { kill } from 'npm:windows-kill@next'` works, addon and all. Deno must be allowed to load native addons and read the package's files (`--allow-ffi --allow-read`, or `-A`). Tested with Deno 2.9.9 and `-A`: Ctrl+C to a Deno program ran its `Deno.addSignalListener('SIGINT', ...)` handler.
- **Bundlers:** the package finds its addon next to its own files (`prebuilds/` beside `dist/`), so it must stay a separate package. When bundling an app with webpack, esbuild, Rollup or Vite, mark `windows-kill` as external.
- **Electron:** the addon and its helper programs can't be used from inside an `.asar` archive, so unpack them. Otherwise the first call fails with `ERR_WINDOWS_KILL_ADDON_IN_ASAR` (since 4.0.0-beta.22): Electron would load a copy of the addon from the user's temp folder, and the library would run any helper that another program put there. With electron-builder:

  ```json
  "asarUnpack": ["**/node_modules/windows-kill/prebuilds/**"]
  ```

  With Electron Forge, `@electron-forge/plugin-auto-unpack-natives` unpacks only the `.node` file, not the helpers next to it. The package then works without them: what needs a helper fails with the reason `'helper-missing'`. Unpack the whole folder instead:

  ```js
  packagerConfig: { asar: { unpack: '**/node_modules/windows-kill/prebuilds/**' } }
  ```

## How it works

The package carries the [windows-kill](https://github.com/ElyDotDev/windows-kill) library, built as a Node-API addon, with its helper programs next to it in `prebuilds/win32-<arch>/`.

- **Ctrl+C, Ctrl+Break and the close event** start a thread in the target at Windows' own Ctrl handler routine, so they reach that process alone. A small helper process does that for a 32-bit target of a 64-bit Node.
- **Where that can't work,** a helper attaches to the target's console instead. It does that only when the target is alone on that console, or with `allowConsoleWide`.
- **SIGTERM** posts `WM_CLOSE` to the program's windows, or sends the console close event to a console program without one. **SIGKILL** calls TerminateProcess.

The library's [README](https://github.com/ElyDotDev/windows-kill#readme) and [header](https://github.com/ElyDotDev/windows-kill/blob/v4.0.0-beta.27/include/windows_kill.h) describe the methods and their limits.

## Upgrading from 0.3

0.3's code keeps working through 4.x: `require('windows-kill')(options)` still loads the addon and, unless `replaceNodeKill` is `false`, replaces `process.kill`, which sends `'SIGINT'` and `'SIGBREAK'` through windows-kill and every other signal to Node's own. It prints a deprecation warning, and 5.0.0 removes it. To upgrade, call `kill` from the package where you called `process.kill`:

| 0.3 | 4.x |
|-----|-----|
| `require('windows-kill')()` then `process.kill(pid, 'SIGINT')` | `killSync(pid, 'SIGINT')`, or `await kill(pid, 'SIGINT')` |
| `const kill = require('windows-kill')({ replaceNodeKill: false })` | `const { killSync } = require('windows-kill')` |
| `warmUp: true` | nothing: it does nothing since 4.0.0 |
| `Error('windows-kill ESRCH')`, `EPERM` or `ESYS` | `WindowsKillError` with `code` `ESRCH`, `EPERM`, ... (see [Errors](#errors)) |

The warnings, each printed once:

- `WK_DEP0001`: calling the 0.3 factory, `require('windows-kill')(options)`.
- `WK_DEP0002`: it replaced `process.kill` (`replaceNodeKill`, on by default).
- `WK_DEP0003`: the `warmUp` option.

Node's `--no-deprecation` silences them, and `--throw-deprecation` makes them errors, to find every call. Kept from 0.3 but changed: the replaced `process.kill` returns `true`, as Node's does, and its errors carry `code` and the `WindowsKillError` as `cause`.

0.3 waited until the target's Ctrl handler had returned; 4.x returns once the signal is sent, through the replaced `process.kill` too. If you need the program gone, `await kill(pid, 'SIGINT', { wait: 5000 })`. It waits for the program to exit, not for its handler, and rejects with `ETIMEDOUT` if it is still running. `killSync` takes `wait` on Windows only.

0.3 turned on the debug privilege (`SeDebugPrivilege`) when Windows refused access, and tried again; 4.x never changes your process's rights. So an elevated program that signals another account's process or a service's can now get `EPERM`. Run [`windows-kill.exe`](https://github.com/ElyDotDev/windows-kill#readme) for those, from the release zip or Chocolatey: it turns the privilege on, if its user has it. The package's own [`windows-kill` command](#command-line) does too, but don't run it elevated.

Another difference: on Windows, Node's `process.kill(pid)` ends the process at once. This package's default, `SIGTERM`, only asks it to close, as on Linux. For the old behavior, say so: `kill(pid, 'SIGKILL')`.

## Code signing policy

Free code signing provided by [SignPath.io](https://about.signpath.io/), certificate by [SignPath Foundation](https://signpath.org/). Signing is being set up, so releases are not signed yet. The Windows files in this package are built from source in the windows-kill repository; its [code signing policy](https://github.com/ElyDotDev/windows-kill#code-signing-policy) names the team and has the privacy statement.

## Security

Please report vulnerabilities privately: see [SECURITY.md](https://github.com/ElyDotDev/windows-kill/blob/v4.0.0-beta.27/SECURITY.md).

## License

[MIT](LICENSE). Copyright (c) 2017-2026 Alireza (Ely) Dabirinejad (ElyDotDev).
