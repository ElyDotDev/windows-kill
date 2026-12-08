# windows-kill

[![PyPI](https://badgen.net/pypi/v/windows-kill?label=PyPI&icon=pypi)](https://pypi.org/project/windows-kill/#history)
[![CI](https://github.com/ElyDotDev/windows-kill/actions/workflows/ci.yml/badge.svg?branch=develop)](https://github.com/ElyDotDev/windows-kill/actions/workflows/ci.yml)
[![Python](https://badgen.net/badge/Python/%E2%89%A53.10/3776AB)](#install)
[![Windows](https://badgen.net/badge/Windows/x64%20%7C%20x86%20%7C%20arm64/0078D4)](#install)
[![Typed](https://badgen.net/badge/types/py.typed/3776AB)](#types)
[![License: MIT](https://badgen.net/github/license/ElyDotDev/windows-kill)](https://github.com/ElyDotDev/windows-kill/blob/develop/LICENSE)

`os.kill` that works on Windows.

On Windows, Python's `os.kill(pid, signal.CTRL_C_EVENT)` reaches every process on the caller's console (the caller too), and any other signal ends the target at once, without running its handlers. With this package, `kill(pid, "SIGINT")` sends a real Ctrl+C to that process alone: its handlers run, and no other process on its console is touched. Off Windows it is `os.kill`.

```python
from windows_kill import kill

kill(pid, "SIGINT")
```

## Install

```sh
pip install --pre windows-kill
```

- **Python 3.10** or newer. The package calls the library through ctypes: there is no compiled extension, so one wheel per architecture serves every Python version.
- **Windows 10 / Server 2016** or newer: x64, x86 (32-bit Python) and ARM64. The wheel for each carries the windows-kill library (`windows_kill.dll`) and its helper programs. On Linux and macOS a pure wheel installs, and `kill` uses `os.kill`.
- No dependencies.

4.x is in beta, so pip needs `--pre`. See the [CHANGELOG](https://github.com/ElyDotDev/windows-kill/blob/develop/CHANGELOG.md).

## Usage

```python
import subprocess
from windows_kill import kill, kill_async, kill_tree, WindowsKillError

kill(pid, "SIGINT")  # Ctrl+C, to that process only
kill(popen, "SIGBREAK")  # a subprocess.Popen works too
kill(pid, "SIGTERM", wait=5)  # ask it to close; wait up to 5 s for it to exit
kill_tree(pid, "SIGINT")  # the process and its descendants, deepest first
await kill_async(pid, "SIGINT", wait=5)  # asyncio: runs on a thread of its own

try:
    kill(pid, "SIGINT")
except ProcessLookupError:
    ...  # no such process: a WindowsKillError with code "ESRCH"

result = kill(pid, "SIGINT", reject=False)  # returns even when not sent
if not result.ok:
    print(result.status, result.reason)
```

Importing the package changes nothing and loads nothing: the library is loaded on the first call that needs it, and `os.kill` stays Python's own.

## API

| Function | Returns |
| --- | --- |
| `kill(target, signal="SIGTERM", *, wait=None, reject=True, allow_console_wide=False, close_ends_process=None, methods=None, trace=False)` | `KillResult` |
| `kill_tree(target, signal="SIGTERM", *, include_root=True, wait=None, reject=True, methods=None, trace=False)` | `KillTreeResult` |
| `kill_async(...)`, `kill_tree_async(...)` | The same, awaitable. |
| `__version__` | The package's version: the library's, in PEP 440's spelling. |

`target` is a PID or anything with a `pid`, such as a `subprocess.Popen` or an `asyncio.subprocess.Process`. One whose `returncode` is set is never signaled, since Windows may already have given its PID to another process: `kill` raises `ESRCH` instead. Its `poll()` is not called for you.

`kill` and `kill_tree` block until done, `wait` included. The async forms run each call on a thread of its own, so a long `wait` never holds up the event loop or its default executor. A started call can't be cancelled, and a wait keeps Python running until it ends.

### Signals

| Signal | Number | On Windows |
| --- | --- | --- |
| `"SIGINT"` | 2 | Ctrl+C. The target's `SIGINT` handlers run (`KeyboardInterrupt` in Python). |
| `"SIGBREAK"` | 21 | Ctrl+Break. |
| `"SIGTERM"` (default) | 15 | Asks the program to close: `WM_CLOSE` to its windows, or the console close event for a console program without one. It may refuse: `result.requested` is true, and `wait` tells you whether it exited. |
| `"SIGCLOSE"` | | The console close event, as when its console window is closed. With `close_ends_process`, the program is ended if it is still running after its handler, as Windows does. |
| `"SIGKILL"` | 9 | Ends the process at once (TerminateProcess), with no cleanup. Its children keep running. |
| `0` | 0 | Checks that the process exists, as `os.kill(pid, 0)` does on POSIX. |

A `signal.Signals` member works too: `signal.SIGINT`, and on Windows `signal.CTRL_C_EVENT` (as `"SIGINT"`) and `signal.CTRL_BREAK_EVENT` (as `"SIGBREAK"`). The numbers are Node's and POSIX's, not Windows' own signal numbers. Off Windows, every signal `os.kill` accepts.

> A process started in a new process group (`creationflags=subprocess.CREATE_NEW_PROCESS_GROUP`) ignores Ctrl+C unless it turns it back on, and the send still succeeds. That includes anything such a process starts. Send `"SIGBREAK"` to those.

### Options

| Option | Type | |
| --- | --- | --- |
| `wait` | `float` (seconds) | Wait for the process to exit. `kill` raises `ETIMEDOUT` (a `TimeoutError`) if it is still running; with `reject=False`, check `result.exited`. `math.inf` waits without limit. |
| `reject` | `bool` | `False`: return the result even when the signal wasn't sent, instead of raising; check `result.ok`. Invalid arguments still raise. Default `True`. |
| `allow_console_wide` | `bool` | When the target can only be reached through its console, signal every process on that console, as Ctrl+C typed in it would. This process is never signaled. Not for trees. |
| `close_ends_process` | `float \| bool` | `"SIGCLOSE"` only: seconds (`True`: 5) to wait for the close handler before ending the process. Not for trees. |
| `methods` | `Sequence[KillMethod]` | Delivery methods to allow: `"kernel32"`, `"helper"`, `"window"`, `"terminate"`. The default is right for nearly everyone. |
| `trace` | `bool` | Write each delivery attempt to stderr. |
| `include_root` | `bool` | Trees only: `False` signals the descendants alone. Default `True`. |

Off Windows, only `wait` and `reject` apply. A `Popen` is waited for with its own `wait()`; any other process by polling.

### Results

Frozen dataclasses. `kill` returns a `KillResult` when the signal was delivered (for `SIGTERM`, requested) and, with `wait`, once the process has exited:

| Field | |
| --- | --- |
| `ok` | The signal was delivered, or the close request was posted. |
| `requested` | `SIGTERM`: the close request was posted; the program may still refuse it. |
| `pid`, `signal` | As given. |
| `method` | How it was delivered: a `KillMethod`, `"os.kill"` (off Windows), or `None`. |
| `status` | `"ok"`, `"requested"`, or why not: `"no-such-process"`, `"permission"`, `"invalid-argument"`, `"not-attached"`, `"method-unavailable"`, `"system"`. |
| `reason` | Why no method could deliver it (status `"method-unavailable"`), else `None`. |
| `win32_error` | The Windows error of the failing step, `0` if none. |
| `others_may_have_received` | Helper method: a process joined the target's console during the send and may have received it too. |
| `process_not_ended` | `SIGCLOSE` with `close_ends_process`: the process was still running afterwards and couldn't be ended. |
| `exited` | With `wait`: whether the process exited in time; `None` without `wait`. |

### Errors

A signal that wasn't delivered raises a `WindowsKillError`, an `OSError` with `code`, `errno`, `pid`, `reason`, `win32_error` and the failed `result`:

| `code` | Also a | |
| --- | --- | --- |
| `"ESRCH"` | `ProcessLookupError` | No such process. |
| `"EPERM"` | `PermissionError` | Not allowed: an elevated process, say. |
| `"EINVAL"` | | A signal or PID this platform can't take. |
| `"ETIMEDOUT"` | `TimeoutError` | With `wait`: still running afterwards. With `close_ends_process`: still running, and couldn't be ended. |
| `"ENOTSUP"` | | Not possible on this platform. |
| `"ERR_WINDOWS_KILL_NOT_ATTACHED"` | | No console it can reach. |
| `"ERR_WINDOWS_KILL_NO_METHOD"` | | No method could deliver it; see `error.reason`. |
| `"ERR_WINDOWS_KILL_SYSTEM"` | | A Windows call failed; see `error.win32_error`. |

So `except ProcessLookupError` and `except PermissionError` work as they do around `os.kill`. Invalid arguments raise `TypeError` or `ValueError`, `reject=False` or not.

### Process trees

`kill_tree` is for a program started through `cmd /c`, a launcher or a watcher, where the PID you have is the wrapper's. It signals the process and its descendants, each on its own, deepest first and the given process last. While it works it holds every process open, so a PID reused meanwhile is never signaled. A process that exits before its turn counts as done. Windows only: elsewhere it raises `ENOTSUP`.

A `cmd.exe` running a batch file is skipped for `SIGINT` and `SIGBREAK`. Signaled, it would ask "Terminate batch job (Y/N)?" and wait for an answer; left alone, it ends when its children do. Its entry has `skipped=True`.

It returns a `KillTreeResult(ok, list_status, pid, signal, unopened, processes)`:

| Field | |
| --- | --- |
| `ok` | The outcome: every process was signaled (or skipped, or had exited), and with `wait`, every one exited. |
| `list_status` | Only about listing the tree: `"ok"` when the process and its descendants were found, even if some couldn't be signaled; otherwise why nothing was sent. |
| `unopened` | Descendants this process can't open (an elevated process, say), so not signaled. |
| `processes` | One `KillTreeEntry` (a `KillResult` plus `skipped`) per process, in the order sent. |

It raises a `WindowsKillError`, with this object as `error.result`, when a process couldn't be signaled, one couldn't be opened (`EPERM`), one was still running after `wait` (`ETIMEDOUT`), or the process wasn't found (`ESRCH`). With `reject=False` it returns the object instead.

### Types

The package is typed (`py.typed`): `KillResult`, `KillTreeResult`, `KillTreeEntry`, the aliases `KillSignal` and `KillTarget`, and the `Literal` types `WindowsSignal`, `KillMethod`, `KillStatus`, `KillReason`, `KillTreeListStatus` and `WindowsKillErrorCode`.

## How it works

The wheel carries the [windows-kill](https://github.com/ElyDotDev/windows-kill) library and its helper programs, and calls it through ctypes.

- **Ctrl+C, Ctrl+Break and the close event** start a thread in the target at Windows' own Ctrl handler routine, so they reach that process alone. A small helper process does that for a 32-bit target of a 64-bit Python.
- **Where that can't work,** a helper attaches to the target's console instead. It does that only when the target is alone on that console, or with `allow_console_wide`.
- **SIGTERM** posts `WM_CLOSE` to the program's windows, or sends the console close event to a console program without one. **SIGKILL** calls TerminateProcess.

The library's [README](https://github.com/ElyDotDev/windows-kill#readme) and [header](https://github.com/ElyDotDev/windows-kill/blob/develop/include/windows_kill.h) describe the methods and their limits. There is an [npm package](https://www.npmjs.com/package/windows-kill) with the same API for Node.js.

## Code signing policy

Free code signing provided by [SignPath.io](https://about.signpath.io/), certificate by [SignPath Foundation](https://signpath.org/). Signing is being set up: releases up to 4.0.0-beta.5 are not signed yet. The Windows binaries in this package are built from source by the repository's release workflow; the project's [code signing policy](https://github.com/ElyDotDev/windows-kill#code-signing-policy) names the team and has the privacy statement.

## Security

Please report vulnerabilities privately: see [SECURITY.md](https://github.com/ElyDotDev/windows-kill/blob/develop/SECURITY.md).

## License

[MIT](https://github.com/ElyDotDev/windows-kill/blob/develop/LICENSE). Copyright (c) 2017-2026 Alireza (Ely) Dabirinejad (ElyDotDev).
