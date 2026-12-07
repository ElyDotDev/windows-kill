# windows-kill (npm)

`process.kill` that works on Windows. On Windows, Node's `process.kill(pid, 'SIGINT')` ends the target at once, without running its handlers. With this package the same call sends a real Ctrl+C. The handlers run, in the target only, with no other process on its console touched. Off Windows it is `process.kill`.

```sh
npm install windows-kill@next
```

4.x is in beta (`next`); `latest` is still the old 0.3.3 until 4.0.0. What changed in each version: [CHANGELOG](https://github.com/ElyDotDev/windows-kill/blob/develop/CHANGELOG.md). Node.js 22.12 or newer. Windows 10 / Server 2016 or newer, x64, 32-bit (ia32) and ARM64. The addon comes prebuilt in the package, so nothing compiles and no install script runs. It uses Node-API, so it works on every Node.js version and in Electron without a rebuild.

## Use

```js
import { kill, killSync, killTree, WindowsKillError } from 'windows-kill';

await kill(pid, 'SIGINT');                    // Ctrl+C to that process only
await kill(child, 'SIGBREAK');                // a ChildProcess works too
await kill(pid, 'SIGTERM', { wait: 5000 });   // ask it to close, and wait up to 5 s for it to exit
await killTree(pid, 'SIGINT');                // the process and all its descendants, deepest first
killSync(pid, 'SIGINT');                      // blocking

const result = await kill(pid, 'SIGINT', { reject: false });  // resolves even when not sent: check result.ok
if (!result.ok) console.log(result.status, result.reason);
```

`require('windows-kill')` works too, in CommonJS on Node.js 22.12+, where `require()` loads ES modules. The package is ESM only. Importing it changes nothing: `process.kill` stays Node's own.

- **TypeScript compiling to CommonJS:** needs TypeScript 5.8+ with `"module": "nodenext"`, or 5.9+ with `"node20"`. `node16`, or `nodenext` before 5.8, reports TS1479.
- **Jest:** run it in ESM mode (`NODE_OPTIONS=--experimental-vm-modules`). In its default CommonJS mode, Babel must transform the package, `import.meta` included: add `windows-kill` to `transformIgnorePatterns`' exceptions and use `babel-plugin-transform-import-meta`.

A `ChildProcess` that has exited is never signaled: Windows may already have given its PID to another process. `kill` rejects with `ESRCH` instead, as Node's own `child.kill()` does nothing then.

### Signals

| Signal | On Windows |
| --- | --- |
| `'SIGINT'` | Ctrl+C. The target's `SIGINT` handlers run. |
| `'SIGBREAK'` | Ctrl+Break. |
| `'SIGTERM'` (default) | Asks the program to close: `WM_CLOSE` to its windows, or the console close event for a console program without one. It may refuse: `result.requested` is true, and `wait` tells you whether it exited. |
| `'SIGCLOSE'` | The console close event, as when its console window is closed. With `closeEndsProcess`, the program is ended if it is still running after its handler, as Windows does. |
| `'SIGKILL'` | Ends the process at once (TerminateProcess), with no cleanup; its children keep running. `allowTerminate: false` refuses it. |

Node's signal numbers work too (`2`, `21`, `15`, `9`), and `0` checks that the process exists. Off Windows, any signal `process.kill` accepts.

A process started in a new process group ignores Ctrl+C unless it turns it back on, and the send still succeeds. That includes Node's `spawn` with `detached: true` and anything such a process starts. Send `SIGBREAK` to those.

### Options

| Option | |
| --- | --- |
| `wait` | Milliseconds to wait for the process to exit. `kill` rejects with `ETIMEDOUT` if it is still running; with `reject: false`, check `result.exited`. A wait can't be cancelled, and it keeps Node running until it ends, even when nothing awaits the Promise any more. |
| `allowTerminate` | Whether `SIGKILL` may terminate the process. Default `true` for `SIGKILL`; `false` refuses it, for code that passes signals it didn't choose. |
| `allowConsoleWide` | When the target can only be reached through its console, signal every process on that console, as Ctrl+C typed in it would. This process is never signaled. |
| `closeEndsProcess` | `SIGCLOSE` only: milliseconds (or `true` for 5000) to wait for the close handler before ending the process. |
| `methods` | Delivery methods to allow, from `'kernel32'`, `'helper'`, `'window'`, `'terminate'`. The default set is right for nearly everyone. |
| `trace` | Write each delivery attempt to stderr. |
| `reject` | `false`: resolve (or return) the result even when the signal wasn't sent, instead of rejecting (throwing); check `result.ok`. Invalid arguments still throw. For `killTree` too. |

Off Windows, only `wait` applies. The blocking functions don't take `wait` off Windows, because a child of this process can't be seen to exit while the event loop is blocked; they throw `ENOTSUP`.

### Results and errors

`kill` resolves a result when the signal was delivered (for `SIGTERM`, requested) and, with `wait`, once the process exited:

```js
{ ok, requested, pid, signal, method, status, reason, win32Error, othersMayHaveReceived, processNotEnded, exited }
```

Otherwise it rejects with a `WindowsKillError`. Its `code` is Node's where `process.kill` has one: `ESRCH` (no such process), `EPERM` (not allowed: an elevated process, say), `EINVAL`. It is `ETIMEDOUT` when the process was still running after `wait`, `ENOTSUP` for what this platform can't do, and otherwise the package's own: `ERR_WINDOWS_KILL_NOT_ATTACHED` (no console it can reach), `ERR_WINDOWS_KILL_NO_METHOD` (no method could deliver it; see `error.reason`) or `ERR_WINDOWS_KILL_SYSTEM` (see `error.win32Error`). The `WindowsKillErrorCode` type lists them all.

TypeScript types are included, named after the functions: `KillOptions`, `KillResult`, `KillStatus`, `KillReason`, `KillSignal`, `KillTarget`, and for trees `KillTreeOptions`, `KillTreeResult` and `KillTreeEntry`. `error.result` holds the result. With `reject: false`, `kill` resolves the result instead. Invalid arguments throw a `TypeError` or `RangeError` with Node's codes (`ERR_INVALID_ARG_TYPE`, ...).

### Process trees

`killTree(pid, signal, options)` signals a process and its descendants (with `includeRoot: false`, only its descendants). This is for a program started through `cmd /c`, `npm run` or a watcher, where the PID you have is the wrapper's. Each process gets the signal alone, deepest first, the given process last. While it works it holds every process, so a PID reused meanwhile is never signaled.

A `cmd.exe` running a batch file (`cmd /c`, `npm.cmd`) is skipped for `SIGINT` and `SIGBREAK`. Signaled, it would ask "Terminate batch job (Y/N)?" and wait for an answer. Left alone, it ends when its children do. Those entries have `skipped: true`.

It resolves `{ ok, status, pid, signal, unopened, processes }`, one entry per process in the order sent; `status` says whether the process and its descendants were found (`'ok'`), or why nothing was sent. It rejects with a `WindowsKillError`, with that object as `error.result`, in four cases: a process couldn't be signaled; one couldn't be opened (`EPERM`, `unopened`); with `wait`, one was still running (`ETIMEDOUT`); or the process wasn't found. With `reject: false` it resolves that object instead. A process that exits before its turn counts as done. `allowConsoleWide` and `closeEndsProcess` don't apply. Windows only: elsewhere it rejects with `ENOTSUP`.

## Electron

The addon loads in Electron as it is. Its helper programs can't run from inside an `.asar` archive, so unpack them, for example with electron-builder:

```json
"asarUnpack": ["**/node_modules/windows-kill/prebuilds/**"]
```

With Electron Forge, `@electron-forge/plugin-auto-unpack-natives` unpacks only the `.node` file, not the helpers next to it. Unpack the whole folder instead:

```js
packagerConfig: { asar: { unpack: '**/node_modules/windows-kill/prebuilds/**' } }
```

## Bundlers

The package finds its addon next to its own files (`prebuilds/` beside `dist/`), so it must stay a separate package. When bundling an app (webpack, esbuild, Rollup, Vite), mark `windows-kill` as external.

## How it works

The package carries the [windows-kill](https://github.com/ElyDotDev/windows-kill) library, built as a Node-API addon, with its helper programs next to it in `prebuilds/win32-<arch>/`. Ctrl+C, Ctrl+Break and the close event start a thread in the target at Windows' own Ctrl handler routine, so they reach that process alone. A small helper process does that for a 32-bit target of a 64-bit Node. Where that can't work, a helper attaches to the target's console instead. It does that only when the target is alone on that console, or with `allowConsoleWide`. The Promise forms run each call on a thread of their own, so a slow send or a long `wait` never holds up Node's thread pool (`fs`, `dns`, `crypto`). The library's [README](https://github.com/ElyDotDev/windows-kill#readme) and [header](https://github.com/ElyDotDev/windows-kill/blob/develop/include/windows_kill.h) describe the methods and their limits.

## Upgrading from 0.3

0.3 replaced `process.kill` when it was loaded (`require('windows-kill')()`); 4.x changes nothing on import. Call `kill` from the package where you called `process.kill`.

One difference: on Windows, Node's `process.kill(pid)` ends the process at once. This package's default, `SIGTERM`, only asks it to close, as on Linux. For the old behavior, say so: `kill(pid, 'SIGKILL')`. A compatibility layer for the 0.3 interface, with deprecation warnings, is planned for a later beta.

## Security

Please report vulnerabilities privately: see [SECURITY.md](https://github.com/ElyDotDev/windows-kill/blob/develop/SECURITY.md).

## License

[MIT](LICENSE). Copyright (c) 2017-2026 Alireza (Ely) Dabirinejad (ElyDotDev).
