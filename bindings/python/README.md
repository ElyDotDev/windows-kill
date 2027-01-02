# windows-kill

[![PyPI](https://img.shields.io/pypi/v/windows-kill?label=PyPI&logo=pypi)](https://pypi.org/project/windows-kill/#history)
[![Downloads](https://img.shields.io/pypi/dm/windows-kill)](https://pypistats.org/packages/windows-kill)
[![CI](https://img.shields.io/github/actions/workflow/status/ElyDotDev/windows-kill/ci.yml?branch=develop&label=CI)](https://github.com/ElyDotDev/windows-kill/actions/workflows/ci.yml)
[![Python](https://img.shields.io/badge/Python-%E2%89%A53.10-3776AB)](#install)
[![Windows](https://img.shields.io/badge/Windows-x64%20%7C%20x86%20%7C%20arm64-0078D4)](#install)
[![Typed](https://img.shields.io/badge/types-py.typed-3776AB)](#types)
[![License: MIT](https://img.shields.io/github/license/ElyDotDev/windows-kill)](https://github.com/ElyDotDev/windows-kill/blob/v4.0.0-beta.27/LICENSE)

`os.kill` that works on Windows.

On Windows, Python's `os.kill(pid, signal.CTRL_C_EVENT)` sends Ctrl+C to every process on your console, your own program included, and any other signal ends the target on the spot without running its handlers. With this package, `kill(pid, "SIGINT")` sends a real Ctrl+C to that one process, so it can shut down cleanly. On Linux and macOS it simply calls `os.kill`.

```python
from windows_kill import kill

kill(pid, "SIGINT")
```

## Install

```sh
pip install --pre windows-kill
```

- **Python 3.10** or newer. There's nothing to compile: one wheel per architecture works with every Python version.
- **Windows 10 / Server 2016** or newer: x64, x86 (32-bit Python) and ARM64. Everything it needs comes in the wheel. On Linux and macOS a small pure-Python wheel installs, and `kill` uses `os.kill`.
- No dependencies.

4.x is in beta, so pip needs `--pre` for now. What's new is in the [changelog](https://github.com/ElyDotDev/windows-kill/blob/v4.0.0-beta.27/CHANGELOG.md).

## Usage

```python
import subprocess
from windows_kill import kill, kill_async, kill_tree, WindowsKillError

kill(pid, "SIGINT")  # Ctrl+C, to that process only
kill(popen, "SIGBREAK")  # a subprocess.Popen works too
kill(pid, "SIGTERM", wait=5)  # ask it to close; wait up to 5 s for it to exit
kill_tree(pid, "SIGINT")  # the process and its descendants, deepest first
kill(pid, "SIGINT", force_after=10)  # Ctrl+C; if it's still running 10 s later, end it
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
| `kill(target, signal="SIGTERM", *, wait=None, force_after=None, reject=True, allow_console_wide=False, close_ends_process=None, methods=None, trace=False, allow_end_session=False, allow_thread_quit=False, allow_critical=False, break_if_ctrl_c_ignored=False, ctrl_c_exit_code=False)` | `KillResult` |
| `kill_tree(target, signal="SIGTERM", *, descendants_only=False, wait=None, force_after=None, reject=True, methods=None, trace=False, allow_end_session=False, allow_thread_quit=False, allow_critical=False, break_if_ctrl_c_ignored=False, ctrl_c_exit_code=False, end_batch_prompt=False)` | `KillTreeResult` |
| `stop_service(name, *, wait=None, force_after=None, reject=True, ctrl_c_exit_code=False, trace=False)` | Stops a Windows service through the Service Control Manager, as `sc stop` does; `name` is its service name (as `sc query` shows). `wait` waits for it to stop; `force_after` ends its process if it hasn't by then (only a service with a process of its own; refused, with nothing sent, for a shared `svchost` process, a driver, or a service already starting or stopping). Returns a `StopServiceResult` (`ok`, `service`, `pid`, `method`, `status`, `win32_error`, `exited`, `forced`). `method` is `"service"` once the stop was asked for, also when the call then failed, and `None` if nothing was asked; it is only for results, and the `methods` option refuses it (added in 4.0.0b22). A service that doesn't answer the stop holds the call up: Windows gives it 30 seconds, on some machines minutes, and a cancel doesn't shorten that. The stop then counts as asked for, and `wait` and `force_after` start. `force_after` then ends the process only if the service reports that it is stopping: one that hangs without reporting that is left running, and the result has `forced` and `exited` false, with `win32_error` 1053 (since 4.0.0b22). Usually needs administrator rights. Windows only; added in 4.0.0b15. |
| `exists(target)` | `bool`: whether the process exists, as POSIX `kill(pid, 0)` tells; nothing is sent. `kill(target, 0)` as a bool: `True` also for a process this account can't open. Raises `EINVAL` for a PID Windows never gives out. Not `os.kill(pid, 0)`: on Windows `signal.CTRL_C_EVENT` is 0, so that sends Ctrl+C to every process on your console. Off Windows, `os.kill(pid, 0)`. Added in 4.0.0b22. |
| `explain(target, signal="SIGTERM", *, wait=None, force_after=None, allow_console_wide=False, close_ends_process=None, methods=None, trace=False, allow_end_session=False, allow_thread_quit=False, allow_critical=False, break_if_ctrl_c_ignored=False, ctrl_c_exit_code=False)` | `KillExplanation`: what `kill` with the same signal and options would do, and why; nothing is sent, no helper started and no process ended. `status`, `method` (the one that would go first), `reason`, `win32_error`, `ok`, `requested`, `ctrl_c_ignored`, `sent_break` and `gui_program` as the send would give them; `machine` and `subsystem` (`IMAGE_FILE_MACHINE_*` and `IMAGE_SUBSYSTEM_*` numbers, 0 if unknown), `ignores_ctrl_c` and `others_on_console` (`None`: unknown, or not checked); and `kernel32`, `helper`, `window`, `terminate`, each a `KillMethodCheck` with `check` (`"not-tried"`, `"passed"`, `"unsure"`, `"refused"`), `reason` and `win32_error`. A send that would fail is the answer, not an error: it raises only for wrong arguments, the options `kill` would refuse included, and signal 0 (use `exists`). `wait`, `force_after` and `trace` are checked as `kill` checks them, then don't apply (added in 4.0.0b24). `ok` means only that nothing seen would stop it: `"unsure"` marks a method only the attempt can tell about. No promise: the process can change before a send, and some things show only from a real send (whether it has a console, and who else is on it, never shows here). The [command line's `--explain`](https://github.com/ElyDotDev/windows-kill#what-would-it-do) says more. Windows only: raises `ENOTSUP` elsewhere. The library's `wk_explain`; added in 4.0.0b22. |
| `set_helper_timeout(seconds)` | How long a send waits for a helper program to start and send the event, instead of 10 seconds: for a machine whose security software holds up new programs. `None` goes back to 10; at most 3600, rounded up to whole milliseconds, or `ValueError`. A helper that takes longer is ended, and the send fails with status `"system"` (`win32_error` 1460); no other method is tried, as the signal may have gone out. One for the whole process, for the sends that start after it returns. Off Windows it only checks `seconds`. The library's `wk_set_helper_timeout`; added in 4.0.0b24. The command takes it as `--helper-timeout=MS`. |
| `set_trace(callback)` | Gives the lines of the trace (`trace=True`) to `callback` instead of stderr, for a program with no stderr to look at, such as a GUI program or a service; `None` goes back to stderr. Each is a `TraceEvent` with `pid`, `signal` (`None` for a service stop), `method` (`"service"` for a service stop), `outcome` (`"delivered"`, `"not-attempted"`, `"failed"`, `"requested"`, `"unknown"`), `win32_error`, `others_may_have_received`, `process_not_ended` and `text`, the line stderr would get. One for the whole process. It runs on the thread that sends, before the call returns: yours, or for a call with a `wait` and the async forms, the package's thread for it; on several at once when several threads send. An exception from it is dropped, and the send goes on. It must not call windows-kill, and should return quickly. Off Windows nothing is traced, and it does nothing. The library's `wk_set_trace`; added in 4.0.0b22. |
| `find(*, name=None, path=None, directory=None, command_line=None, port=None, allow_unknown_ancestors=False, env_name=None, env_value=None, allow_critical=False)` | `list[MatchedProcess]`: the processes that match every argument given (at least one), held open. See [Searches](#searches). Windows only; added in 4.0.0b24. |
| `kill_matching(signal="SIGTERM", *, name=None, path=None, directory=None, command_line=None, port=None, all=False, allow_unknown_ancestors=False, reject=True, env_name=None, env_value=None, **options)` | `KillTreeResult`: `kill` with `options` to each process `find` finds; several are refused unless `all=True`. See [Searches](#searches). Windows only; added in 4.0.0b24. |
| `kill_async(...)`, `kill_tree_async(...)`, `stop_service_async(...)` | The same, awaitable (`stop_service_async` added in 4.0.0b22). |
| `__version__` | The package's version: the library's, in PEP 440's spelling. |

`target` is a PID or anything with a `pid`, such as a `subprocess.Popen` or an `asyncio.subprocess.Process`. One whose `returncode` is set is never signaled, since Windows may already have given its PID to another process: `kill` raises `ESRCH` instead. A signal that isn't supported is `EINVAL` all the same: wrong arguments come first (since 4.0.0b22). Its `poll()` is not called for you.

`kill` and `kill_tree` block until done, `wait` included. The async forms run each call on a thread of its own, so a long `wait` never holds up the event loop or its default executor. Cancelling the task (`task.cancel()`, `asyncio.timeout`) ends its wait at once, and nothing is forced after it. A signal already on its way still arrives, and so does `close_ends_process`'s end after the close handler, which is part of the signal.

### Signals

| Signal | Number | On Windows |
| --- | --- | --- |
| `"SIGINT"` | 2 | Ctrl+C. The target's `SIGINT` handlers run (`KeyboardInterrupt` in Python). |
| `"SIGBREAK"` | 21 | Ctrl+Break. |
| `"SIGTERM"` (default) | 15 | Asks the program to close: `WM_CLOSE` to its windows, or the console close event for a console program without one. It may refuse: `result.requested` is true, and `wait` tells you whether it exited. |
| `"SIGCLOSE"` | | The console close event, as when its console window is closed. With `close_ends_process`, the program is ended if it is still running after its handler, as Windows does. |
| `"SIGSHUTDOWN"` | | The shutdown event, as when Windows shuts down or a Windows container stops. .NET apps on the Generic Host stop gracefully on it. A program without a handler for it is ended. Added in 4.0.0b14. |
| `"SIGKILL"` | 9 | Ends the process at once (TerminateProcess), with no cleanup. Its children keep running. |
| `0` | 0 | Checks that the process exists, as `os.kill(pid, 0)` does on POSIX; nothing is sent. On Windows the library checks (`wk_process_exists`): a process this account can't open is `permission`. |

A `signal.Signals` member works too: `signal.SIGINT`, and on Windows `signal.CTRL_C_EVENT` (as `"SIGINT"`) and `signal.CTRL_BREAK_EVENT` (as `"SIGBREAK"`). The numbers are those of Windows' C runtime and Python's `signal` module (21 is `signal.SIGBREAK`), and of POSIX; see [Signal numbers](https://github.com/ElyDotDev/windows-kill/blob/v4.0.0-beta.27/docs/signals.md#signal-numbers). Only Windows' Ctrl event values differ: pass `signal.CTRL_C_EVENT` itself, not its number, since a raw `0` is the existence check here, where `os.kill(pid, 0)` on Windows sends Ctrl+C. Off Windows, every signal `os.kill` accepts.

> A process started in a new process group (`creationflags=subprocess.CREATE_NEW_PROCESS_GROUP`) without a console of its own ignores Ctrl+C unless it turns it back on, and the send still succeeds. That includes anything such a process starts. The result's `ctrl_c_ignored` is then true (when it can be read). Send `"SIGBREAK"` to those, or pass `break_if_ctrl_c_ignored=True` to have it sent in that case.

> A process that lets itself be queried but not waited on (it refuses `SYNCHRONIZE`) gets a plain `kill`, but `wait`, `force_after` and `kill_tree` send it nothing and raise `PermissionError`; in a tree, such a descendant is counted in `unopened` and not signaled. Your process with the debug privilege turned on is never refused this way. See [Security](https://github.com/ElyDotDev/windows-kill/blob/v4.0.0-beta.27/docs/security.md#what-you-can-expect).

### Options

| Option | Type | |
| --- | --- | --- |
| `wait` | `float` (seconds) | Wait for the process to exit. `kill` raises `ETIMEDOUT` (a `TimeoutError`) if it is still running; with `reject=False`, check `result.exited`. `math.inf` is the longest wait, about 49 days. Not with signal `0`. |
| `force_after` | `float` (seconds) | If the process is still running this long after the signal, send it `SIGKILL`, then wait for it to exit (at least 1 s more if it was ended, past `wait` if need be); `result.forced` tells. Only once the signal was delivered: if it wasn't, the call fails as without `force_after`, and nothing is forced. On Windows the `SIGKILL` goes through the handle held since before the signal, so never to another process given the PID. `math.inf` is the longest, about 49 days, as for `wait`. Implies `wait`, which then defaults to `force_after` + 5 and can't be less than it. Trees: counted from the end of the last send attempt, each process the signal reached that is still running then, except a skipped `cmd.exe`, which is never forced. Not with `SIGKILL` or `0`. |
| `reject` | `bool` | `False`: return the result even when the signal wasn't sent, instead of raising; check `result.ok`. Invalid arguments still raise. Default `True`. |
| `allow_console_wide` | `bool` | When the target can only be reached through its console, signal every process on that console, as Ctrl+C typed in it would. This process is never signaled. Not for trees. |
| `allow_end_session` | `bool` | SIGTERM to an app with no visible window (a tray app): ask it to close the way an installer does, with the end-session messages to its hidden windows. Without it, such an app is refused with reason `"flag-required"`. |
| `allow_thread_quit` | `bool` | SIGTERM to a GUI program with no top-level window, only a message loop: post WM_QUIT to its threads, so the loop may end and it exit (wait to know). Never sent to a program with a top-level window (message-only windows don't count); a console program gets its close event instead. Without it, such a program is refused with reason `"no-window"`; one in another session is refused with `"other-session"` with it too. Added in 4.0.0b15. |
| `allow_critical` | `bool` | Signal a critical system process too (csrss, wininit, services: its end crashes Windows). Without it, any signal to one, or to a process whose criticality can't be read, is refused with `"ERR_WINDOWS_KILL_PROTECTED_MATCH"`, and so is a whole tree or search that has one when it is listed: nothing is sent. Added in 4.0.0b27. |
| `break_if_ctrl_c_ignored` | `bool` | SIGINT to a process that ignores Ctrl+C: send SIGBREAK instead; `sent_break` says so. A process without a Ctrl+Break handler is ended at once, with no cleanup. PowerShell (pwsh and powershell.exe) doesn't end on Ctrl+Break: it stops in its debugger and waits at a `[DBG]` prompt. Send `"SIGCLOSE"` or `"SIGTERM"` to end it. |
| `ctrl_c_exit_code` | `bool` | `SIGKILL` and `force_after` end the process with exit code 0xC000013A, as Ctrl+C does, instead of 1: its parent sees it as interrupted. Added in 4.0.0b14. |
| `close_ends_process` | `float \| bool` | `"SIGCLOSE"` only: seconds (`True`: 5) to wait for the close handler before ending the process. Not for trees. |
| `methods` | `Sequence[KillMethod]` | Delivery methods to allow: `"kernel32"`, `"helper"`, `"window"`, `"terminate"`. The default is right for nearly everyone. |
| `trace` | `bool` | Write each delivery attempt to stderr, or give it to `set_trace`'s callback. |
| `descendants_only` | `bool` | Trees only: `True` signals the descendants alone, not the process itself; with none, `ESRCH` (`list_status` `"no-such-process"`). Default `False`. Renamed from `include_root` (its opposite) in 4.0.0b16. |
| `end_batch_prompt` | `bool` | Trees only: end a skipped `cmd.exe` that asks "Terminate batch job (Y/N)?" after a child of it ended by Ctrl+C. Not for an interactive `cmd.exe`, which it would close. See [Process trees](#process-trees). Added in 4.0.0b14. |

Off Windows, only `wait`, `force_after` and `reject` apply. A `Popen` is waited for with its own `wait()`, and forced with its own `send_signal()`. On Linux, a call with `wait` or `force_after` signals, waits for and forces any other process through a pidfd opened before the signal, so a PID reused after that is never hit (an `asyncio` subprocess already reaped by its child watcher, but not yet marked as exited, is the gap before it); a call without them signals by PID, as `os.kill` does. Where no pidfd can be opened (a kernel before 5.3, or a sandbox that blocks it), and on macOS, it goes by PID: polling and `os.kill`.

### Results

Frozen dataclasses. Read their fields by name, and give them by name to create one or in a `match` pattern (`case KillResult(ok=True)`): by position isn't possible, since a later version can add fields anywhere (since 4.0.0b22). `kill` returns a `KillResult` when the signal was delivered (for `SIGTERM`, requested) and, with `wait`, once the process has exited:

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
| `ctrl_c_ignored` | `SIGINT` was sent, but the process ignores Ctrl+C (started in a new process group, or it turned Ctrl+C off), so nothing happens. `SIGBREAK` reaches it. |
| `sent_break` | `break_if_ctrl_c_ignored`: the process ignores Ctrl+C, so `SIGBREAK` was sent instead. |
| `gui_program` | a console signal went to a GUI program: its own Ctrl handler ran if it set one up; if not, Windows ended it at once (exit code 0xC000013A). `SIGTERM` asks it to close (added in 4.0.0b16) |
| `exited` | With `wait`: whether the process exited in time; `None` without `wait`. |
| `forced` | With `force_after`: it was still running then, and `SIGKILL` was sent. |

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
| `"ERR_WINDOWS_KILL_SYSTEM"` | | A Windows call failed; see `error.win32_error`. The signal may have been sent all the same, so sending it again could signal the process twice. |
| `"ERR_WINDOWS_KILL_PROTECTED_MATCH"` | | A search matched this process, one that started it, or PID 0 or 4; or a search, a send or a tree has a critical system process in it (see `allow_critical`; since 4.0.0b27). Nothing was found or sent (added in 4.0.0b24). A child that a forced end finds later is refused on its own, after the others were sent: the error's result says what was done. |
| `"ERR_WINDOWS_KILL_ANCESTORS_UNKNOWN"` | | A search can't tell who started this process (Git Bash); nothing was found or sent (added in 4.0.0b24). |
| `"ERR_WINDOWS_KILL_SEVERAL_MATCHES"` | | `kill_matching` found several processes without `all=True`; nothing was sent (added in 4.0.0b24). |

So `except ProcessLookupError` and `except PermissionError` work as they do around `os.kill`. Invalid arguments raise `TypeError` or `ValueError`, `reject=False` or not. If a missing process is fine, `except ProcessLookupError: pass` around the call lets only that through; `reject=False` would hide a permission or delivery failure too. `stop_service` gives the same error for a service that doesn't exist or isn't running.

### Process trees

`kill_tree` is for a program started through `cmd /c`, a launcher or a watcher, where the PID you have is the wrapper's. It signals the process and its descendants, each on its own, deepest first and the given process last. While it works it holds every process open, so a PID reused meanwhile is never signaled. A process that exits before its turn counts as done. A process started after the listing isn't signaled, but when its parent is ended by force (`SIGKILL` or `force_after`), it is ended too (since 4.0.0b22). It then comes after the given process in `processes`, with the method `"terminate"`. Under Git Bash, MSYS2 or Cygwin it misses what bash started through `sh`, a script or another MSYS program, such as npm's `npm`: [what to do](https://github.com/ElyDotDev/windows-kill/blob/v4.0.0-beta.27/docs/recipes.md#a-tree-started-from-git-bash-msys2-or-cygwin). Windows only: elsewhere it raises `ENOTSUP`, or `EINVAL` for a signal that Windows doesn't have.

A `cmd.exe` running a batch file is skipped for `SIGINT` and `SIGBREAK`. Signaled, it would ask "Terminate batch job (Y/N)?" and wait for an answer; left alone, it goes on when its children exit, and may not exit itself. Its entry has `skipped=True`. It asks all the same when a child of it ends by Ctrl+C (exit code 0xC000013A, as Python's `KeyboardInterrupt` does), and waits. With `end_batch_prompt=True`, `kill_tree` then ends it, watched for within `wait` or for 5 seconds without it, and its entry has `forced=True`. It's off by default: an interactive `cmd.exe` looks the same, and would be closed instead of going back to its prompt.

It returns a `KillTreeResult` (`ok`, `list_status`, `pid`, `signal`, `unopened`, `win32_error`, `processes`):

| Field | |
| --- | --- |
| `ok` | The outcome: every process was signaled (or skipped, or had exited), and with `wait`, every one exited. |
| `list_status` | Only about listing the tree: `"ok"` when the process and its descendants were found, even if some couldn't be signaled; otherwise why nothing was sent. |
| `unopened` | Descendants this process can't open (an elevated process, say), so not signaled. |
| `win32_error` | The Windows error behind `list_status`, `0` if none. With `"protected-match"`, `0` is a critical process, and any other is why Windows couldn't say whether one is. Also in `error.win32_error`. Added in 4.0.0b27. |
| `processes` | One `KillTreeEntry` (a `KillResult` plus `skipped`) per process, in the order sent. An entry with `pid` `0` is no process: a forced end couldn't look for children started later, so some may still be running. Its `status` is `"system"`, and `ok` is false (added in 4.0.0b22). |

It raises a `WindowsKillError`, with this object as `error.result`, when a process couldn't be signaled, one couldn't be opened (`EPERM`), one was still running after `wait` (`ETIMEDOUT`), or the process wasn't found (`ESRCH`). With `reject=False` it returns the object instead.

### Searches

`find` and `kill_matching` pick processes by what they run or do instead of by PID: `name`, the program's file name (`"node.exe"`); `path`, its full path; `directory`, a folder it is in at any depth (`C:\App` finds `C:\App\bin\b.exe`, not `C:\App2\c.exe`); `command_line`, text its command line contains; `env_name`, a variable in its environment, with `env_value` only where it has exactly that value (Children inherit it, so a program started with `MY_JOB=123` is found with everything it started; the name is compared case ignored, as Windows does, the value exactly. Your own process and the ones that started it are skipped, as for the command line text, and so are console hosts. A process whose environment can't be read (another user's, an elevated one, a protected one) isn't found. It needs a 64-bit process on 64-bit Windows: a 32-bit one gets the system error. Nothing read, nor the value, is ever printed or returned.); `port`, a TCP port it listens on (not clients connected to it; 0, as `None`, means any port). A process must match each one given. A port outside 0 to 65535 raises `ValueError`, and so does text with a NUL in it (since 4.0.0b24). Case is ignored, and there are no wildcards. The library's `wk_open_matching`; the command line's `--name`, `--path`, `--directory`, `--command-line`, `--env` and `--port`.

Never found: this process, the processes that started it, PID 0 and PID 4. If one of them matches, the search raises `ERR_WINDOWS_KILL_PROTECTED_MATCH` and finds nothing, so a search for `python.exe` from a Python program ends nothing. A search by `command_line` skips them instead: the text is in their command lines too. A critical system process that matches always refuses the whole search, by command line too (since 4.0.0b27), unless `allow_critical=True` lets it be found; a send to one, or to a search's matches, needs the send's option of the same name. When who started this process can't be told (under Git Bash, MSYS2 or Cygwin, whose launcher may have exited), it raises `ERR_WINDOWS_KILL_ANCESTORS_UNKNOWN` unless `allow_unknown_ancestors=True`.

`find` returns a `MatchedProcess` for each, held open: while it is, its PID can't go to another process, so `kill`, `kill_tree` and `explain` given it reach the process that was found. `kill` and `kill_tree` (and their async forms) send through the handle itself (the library's `wk_send_wait_handle` and `wk_send_tree_handle`; since 4.0.0b25), and a send under way keeps the process held until it ends, even if `close()` comes meanwhile from another thread; `explain` reads it by its PID. For a root that has exited, still held, `kill_tree` signals the children it left running, and the root's own entry (its `pid` the match's; none with `descendants_only=True`) has status `"no-such-process"`. `close()` it, or use it in a `with` block, when done; its `pid` is `None` from then on. No match is `[]`.

```python
import windows_kill

with windows_kill.find(port=3000)[0] as server:
    windows_kill.kill(server, "SIGINT", wait=5)

windows_kill.kill_matching("SIGINT", command_line="--my-worker", all=True, wait=5)
```

`kill_matching` is the library's `wk_send_matching`: the same search, then the signal to each through the handle it holds, with one deadline for `wait` and `force_after` for them all. It returns a `KillTreeResult` with `pid` 0 and one entry per process. Several matches are refused unless `all=True`, as the command line's `--all`: `list_status` `"several-matches"`, nothing sent, and an entry per match (status `"several-matches"`) says which. No match is `"no-such-process"` (`"permission"` if some matched but couldn't be opened); a refused search is `"protected-match"` or `"ancestors-unknown"`. It raises as `kill_tree` does, unless `reject=False`.

### Logging

Each call's outcome is logged at `DEBUG` level to the `windows_kill` logger, which helps when a signal doesn't seem to arrive:

```python
import logging

logging.basicConfig()
logging.getLogger("windows_kill").setLevel(logging.DEBUG)
```

Add `trace=True` to see each delivery attempt too, on stderr; `set_trace` puts those lines in the log instead:

```python
import logging

import windows_kill

windows_kill.set_trace(lambda e: logging.getLogger("windows_kill").debug(e.text))
windows_kill.kill(pid, "SIGINT", trace=True)
```

### Types

The package is typed (`py.typed`): `KillResult`, `KillTreeResult`, `KillTreeEntry`, `MatchedProcess`, `TraceEvent`, the aliases `KillSignal` and `KillTarget`, and the `Literal` types `WindowsSignal`, `KillMethod`, `KillStatus`, `KillReason`, `KillTreeListStatus`, `TraceOutcome` and `WindowsKillErrorCode`.

## Command line

On Windows, the package installs a `windows-kill` command (also `python -m windows_kill`) that takes the standalone `windows-kill.exe`'s arguments, and gives the same exit codes and `--json` output: a PID, a service, a search (`--name`, `--port`, `--path`, `--directory`, `--command-line`, `--env`, with `--all`, `--allow-unknown-ancestors` and `--allow-critical`; since 4.0.0b24) or `-`, PIDs from stdin (since 4.0.0b24). A search with a signal is `kill_matching` (several matches are refused, exit 9, unless `--all`); with `-0`, `--tree` or `--descendants-only` it goes to each process `find` finds. PIDs from stdin are checked as the exe checks them (the library's `wk_check_not_protected`), then each is sent the signal as one PID given on the command line. Its option rules are the library's (`wk_check_options`), as in the exe. Its messages follow the exe's, but some errors are worded differently. `--wait` and `--force-after` take at most 3600000 ms (one hour), as in the exe, and times may have a unit (`500ms`, `30s`, `5m`; since 4.0.0b26), as in the exe; `kill()` and the other functions take up to about 49 days, as the library does. Unlike the exe, it doesn't turn on an elevated administrator's debug privilege (see [security](https://github.com/ElyDotDev/windows-kill/blob/v4.0.0-beta.27/docs/security.md)), so another account's process or a service's may refuse it where the exe gets through. Elsewhere the command only says that it works on Windows only, and exits with 1: use `kill()` there.

```sh
windows-kill -SIGINT 4320
windows-kill -SIGINT --tree --wait=5000 4320
windows-kill -SIGINT --force-after=5000 4320   # end it if it's still running 5 s later
windows-kill "--escalate=INT:2s,BREAK:3s,KILL" --allow-terminate 4320   # one after the other (since 4.0.0b26)
windows-kill -SIGINT --json 4320    # the result as JSON, for scripts
windows-kill -0 4320                # does it exist? exit 0 if so, 3 if not
windows-kill -0 --wait=30s 4320     # wait for it to exit; nothing is sent (since 4.0.0b26)
windows-kill --explain -SIGINT 4320 # what would that do, and why? nothing is sent (since 4.0.0b22)
windows-kill -s int 4320            # names in any case, with or without SIG, and after -s
windows-kill -SIGINT --port=3000    # the process that listens on TCP port 3000 (since 4.0.0b24)
windows-kill -SIGINT --port=3000 --ok-if-missing   # exit 0, not 3, if nothing listens there (since 4.0.0b26)
windows-kill -SIGTERM --name=node.exe --all   # every node.exe; without --all, several are refused
windows-kill -0 --name=node.exe --all --pids  # only the PIDs, one per line (since 4.0.0b26)
windows-kill -0 --quiet 4320        # no output: only the exit code tells (since 4.0.0b26)
echo 4320 4324 | windows-kill -SIGINT -        # PIDs from stdin
```

`windows-kill -h` lists every option. A character of a service's name that the output's encoding doesn't have is printed as `?`; `--json` has it as a `\u` escape.

## How it works

The wheel carries the [windows-kill](https://github.com/ElyDotDev/windows-kill) library and its helper programs, and calls it through ctypes.

- **Ctrl+C, Ctrl+Break and the close event** start a thread in the target at Windows' own Ctrl handler routine, so they reach that process alone. A small helper process does that for a 32-bit target of a 64-bit Python.
- **Where that can't work,** a helper attaches to the target's console instead. It does that only when the target is alone on that console, or with `allow_console_wide`.
- **SIGTERM** posts `WM_CLOSE` to the program's windows, or sends the console close event to a console program without one. **SIGKILL** calls TerminateProcess.

The library's [README](https://github.com/ElyDotDev/windows-kill#readme) and [header](https://github.com/ElyDotDev/windows-kill/blob/v4.0.0-beta.27/include/windows_kill.h) describe the methods and their limits. There is an [npm package](https://www.npmjs.com/package/windows-kill) with the same API for Node.js.

## Code signing policy

Free code signing provided by [SignPath.io](https://about.signpath.io/), certificate by [SignPath Foundation](https://signpath.org/). Signing is being set up, so releases are not signed yet. The Windows files in this package are built from source in the windows-kill repository; its [code signing policy](https://github.com/ElyDotDev/windows-kill#code-signing-policy) names the team and has the privacy statement.

## Security

Please report vulnerabilities privately: see [SECURITY.md](https://github.com/ElyDotDev/windows-kill/blob/v4.0.0-beta.27/SECURITY.md).

## License

[MIT](https://github.com/ElyDotDev/windows-kill/blob/v4.0.0-beta.27/LICENSE). Copyright (c) 2017-2026 Alireza (Ely) Dabirinejad (ElyDotDev).
