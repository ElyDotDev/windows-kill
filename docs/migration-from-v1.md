# Migrating from windows-kill v1 to 4.0

4.0 is a rewrite. v1 here means windows-kill 1.x and windows-kill-library 3.x; from 4.0 on, the tool and the library share one version. The command line keeps v1's signals and options, so most scripts work unchanged, except `-1`, which is refused (see [Command line](#command-line)), and unless they read the text it prints. The library has a new C API. This page lists what you need to check or change. The [changelog](../CHANGELOG.md) lists everything new.

## Behavior changes to check first

**Ctrl+C reaches the target only, not its children.** v1 signaled only the target too, but as a side effect it sent the same Ctrl event to every process on the caller's own console (see the next item). The target's children got it that way if they were on that console. 4.0 has no such side effect. If the PID belongs to a wrapper (`npm run`, a batch file, a launcher script), signal its whole tree:

```bash
windows-kill --tree -SIGINT 1236
```

Each process in the tree gets the signal on its own, children first. A `cmd.exe` with children is skipped: see [the recipe for wrappers](recipes.md#stop-a-whole-tree-npm-run-npx-cmd-c-file-watchers). In the library, call `wk_send_tree` (C++: `wk::send_tree`). If the calling process is somewhere under the PID you give, it and everything it started are left out; to stop those too, call from outside the tree.

**`--allow-console-wide` is not for wrappers.** It matters only when no allowed method can signal the target alone. Then Ctrl+C goes to every process on the target's console, and so does Ctrl+Break, unless the target leads a process group: then only that group gets it. Without the flag, the send is refused if other processes share that console (`WK_REASON_OTHERS_ON_CONSOLE`). For any other target the flag changes nothing. In the library it is `WK_FLAG_ALLOW_CONSOLE_WIDE` in `wk_options.flags` (C++: `wk::flag::allow_console_wide`).

To send Ctrl+C to a whole console on purpose, name the helper method too, and run windows-kill from another console. The helper always refuses if the caller is on the target's console (`WK_REASON_SHARED_CONSOLE`), even with the flag:

```bash
windows-kill --method=helper --allow-console-wide -SIGINT 1236
```

**The caller is never signaled, unless you give its own PID.** v1 raised a Ctrl event in its own process to find Windows' Ctrl handler routine, so a caller that shared a console with other processes could end them, or itself (v1's README warned about this). 4.0 never raises a Ctrl event on the caller's console. If you worked around this in v1, for example by starting windows-kill in its own console, you can drop the workaround.

**A send no longer waits for the handler.** v1 returned only when the target's Ctrl handler had returned or the target had exited, however long that took. 4.0 returns once the signal is sent. If your next step needs the program gone, ask for a wait:

```bash
windows-kill -SIGINT --wait=5000 1236
```

This waits for the program to **exit**, not for its handler: if the handler runs but the program goes on, the exit code is 8. With `--json`, check `exited`: for a single process, `ok` only says that the signal was sent. In the library, call `wk_send_wait` (C++: `wk::send_wait`); in npm, `await kill(pid, 'SIGINT', { wait: 5000 })`. Nothing in 4.0 waits for the handler alone. v1's wait often didn't cover the cleanup either: in Node.js, Python and Go, the handler Windows calls only passes the signal on and returns, and your code runs after that.

**The exit code means something now.** v1's `windows-kill.exe` always exited 0, even on errors. 4.0 exits with:

| Exit code | Meaning |
|---|---|
| 0 | Sent (or, for SIGTERM, requested) |
| 1 | Usage error |
| 2 | Invalid argument |
| 3 | No such process |
| 4 | Permission denied |
| 5 | The target isn't attached to a console the tool can reach |
| 6 | No delivery method could send this signal (the message says why) |
| 7 | System error, or a send whose outcome is unknown |
| 8 | Still running: after `--wait`, or `-SIGCLOSE --close-ends-process` could not end it |

With `--tree` or `--descendants-only`, the exit code is 0 when every process got the signal, except those it leaves out on purpose: a process that exited before its turn, and a `cmd.exe` skipped for Ctrl+C or Ctrl+Break, which got nothing. Otherwise it's 4 if a child couldn't be opened, or else the first failure's code; with `--wait`, 8 if a process is still running, a skipped `cmd.exe` included (it is waited for too). `--descendants-only` with no descendants is 3. A script that read the printed text should check the exit code instead, or read `--json`: [the text changed](#the-text-and-the-pid-check).

**The debug privilege: the command line turns it on, the library doesn't.** When Windows refused access, v1 turned on the debug privilege (`SeDebugPrivilege`, which elevated administrators have) and tried again, in the library too. In 4.0, `windows-kill.exe` turns it on at the start, if its user has it, so an elevated script still reaches another account's process or a service's. The PowerShell module runs `windows-kill.exe`, so it does too.

The 4.0 library never changes the rights of the program that calls it, so such a program can now get `WK_ERR_PERMISSION` where v1 worked. If yours needs the privilege, turn it on yourself before the send, with `AdjustTokenPrivileges` and `SE_DEBUG_NAME`: Microsoft has [an example](https://learn.microsoft.com/windows/win32/secauthz/enabling-and-disabling-privileges-in-c--). The same goes for the packages that call the library: npm, Python (its `windows-kill` command too), .NET, Go, Java and Rust. With the privilege on, a mistyped PID can reach a system process: see [Security](security.md#what-it-doesnt-promise).

**Windows 10 / Server 2016 or newer.** v1 ran on Windows 7. 4.0 needs Windows 10, Windows Server 2016, or newer.

## Deployment: ship the helpers

4.0 comes with helper executables that must sit in the same folder as the library code: next to `windows_kill.dll`, or next to your executable for a static build.

| Your build | Ship |
|---|---|
| 64-bit (x64) | `wk-helper-x64.exe`, and `wk-helper-x86.exe` to reach 32-bit targets |
| 32-bit (x86) | `wk-helper-x86.exe` |
| ARM64 | `wk-helper-arm64.exe` |

Use the helpers that came with the library. A helper from another version is refused (`WK_REASON_HELPER_MISMATCH`) rather than misused.

Without the helpers, sending to targets of your own bitness still works in most cases. Sending to 32-bit targets from a 64-bit program, and the console fallback, need them.

The command-line tool needs none of this: `windows-kill.exe` has the library built in and is its own helper. Only the x64 exe uses `wk-helper-x86.exe`, for 32-bit targets.

## Command line

As in v1:

```bash
windows-kill -SIGBREAK 1236
windows-kill -SIGINT 1236       # or -2
windows-kill -l
windows-kill -h
```

**`-1` is refused** (exit code 1): it is `SIGHUP` on Linux and macOS. So are `-3` and `-6`, `SIGQUIT` and `SIGABRT` there. Use `-SIGBREAK`, or `-21`, Ctrl+Break's number in Windows' C runtime, Node.js and Python. See [Signal numbers](signals.md#signal-numbers).

### The text and the PID check

Don't match the text; it may change again. Use the exit code or `--json`.

| | v1 | 4.0 |
|---|---|---|
| Sent | `Signal sent successfuly. type: 0 \| pid: 1236` | `Signal sent successfully. type: SIGINT \| pid: 1236 \| method: kernel32` |
| No such process | `Error: Pid dosen't exist.` | `Error: Pid doesn't exist.` |
| Version line (`Windows Kill 1.1.4 ...`) | First line of every run | Only with `-h` and `--version` |
| Errors and warnings | stdout | stderr |
| PID | Leading spaces and a sign were accepted | Digits only, not 0 or 4 (System), and a multiple of 4, as every Windows PID is; anything else is a usage error (exit code 1) |
| No arguments, or a single unknown one | Exit code 0 | Exit code 1 |

### New options

| Option | What it does |
|---|---|
| `-SIGCLOSE` | The console close event, to the target only |
| `-SIGTERM`, `-15` | Ask the app to close: WM_CLOSE to its windows, or its close event for a console app |
| `-SIGSHUTDOWN` | The shutdown event, to the target only, as when Windows shuts down or a container stops |
| `-SIGKILL`, `-9` | TerminateProcess; needs `--allow-terminate` |
| `-0` | Send nothing: exit 0 if the process exists, 3 if not, 4 if it exists but can't be opened. With `--wait=MS`, wait for it to exit: 0 once it has, 8 if it's still running |
| `--allow-console-wide` | If no allowed method can signal the target alone, let Ctrl+C / Ctrl+Break reach the other processes on its console (see above) |
| `--allow-end-session` | Let -SIGTERM ask an app with no visible window (a tray app) to close, as an installer does |
| `--allow-thread-quit` | Let -SIGTERM post WM_QUIT to a GUI program with no top-level window (a message loop only), so it may exit; add `--wait=MS` (`--wait=5000`, say) to know whether it did |
| `--allow-critical` | Signal a critical system process too, whose end crashes Windows; without it that is refused (exit 9; since 4.0.0-beta.27) |
| `--break-if-ctrl-c-ignored` | With -SIGINT, send Ctrl+Break instead to a process that ignores Ctrl+C (one without a Ctrl+Break handler is ended at once; PowerShell stops in its debugger instead: send -SIGCLOSE or -SIGTERM to end it) |
| `--close-ends-process[=MS]` | With `-SIGCLOSE`, end the process after its handler, as a real console close does |
| `--helper-timeout=MS` | Wait up to MS (default 10000, at most 3600000) for a helper process, then end it and exit 7 |
| `--wait=MS` | Wait up to MS for the process to exit; exit 8 if it's still running. MS, here and in the other options, is milliseconds, or since 4.0.0-beta.26 a whole number with a unit: `500ms`, `30s`, `5m` |
| `--force-after=MS` | End the process (TerminateProcess) if it's still running MS after the signal; only if the signal got through, so it's no fallback for a signal that couldn't be sent |
| `--escalate=STEPS` | Instead of a signal: several in turn, each with a wait, as in `--escalate=INT:2s,BREAK:3s,KILL --allow-terminate` (since 4.0.0-beta.26) |
| `--ctrl-c-exit-code` | End a process with exit code 0xC000013A, as Ctrl+C does, instead of 1 |
| `--tree`, `--descendants-only` | Signal the process and all its descendants, deepest first, each on its own; or the descendants only |
| `--end-batch-prompt` | With a tree: end a `cmd.exe` that asks "Terminate batch job (Y/N)?". It watches within `--wait` (which `--force-after` sets), or for 5 seconds without one; a child that ends later leaves its shell at the prompt. It can't see the prompt, so it also ends an interactive `cmd.exe` whose child ended by Ctrl+C |
| `--service=NAME` | Stop a Windows service, as `sc stop` does, instead of signaling a PID |
| `--json` | Print the result as one JSON object on stdout |
| `--ok-if-missing` | Exit 0 instead of 3 when there is nothing to signal; not with `-0` or `--service` |
| `--pids` | With `-0` and a search, print only the PIDs found, one per line. Not with `--wait` |
| `--quiet` | Print no result: only the exit code tells |
| `--method=LIST` | Restrict the delivery methods: `kernel32`, `helper`, `window`, `terminate` |
| `--explain` | Say what the send would do and why, and send nothing |
| `--trace` | Print each delivery attempt to stderr |
| `--version` | Print the versions |

## Library

v1's C++ library (`windows-kill-library.h`, namespace `WindowsKillLibrary`) is replaced by a C API, `windows_kill.h`, and a header-only C++17 wrapper over it, `windows_kill.hpp`.

| v1 | 4.0 C API | 4.0 C++ wrapper |
|---|---|---|
| `#include "windows-kill-library.h"` | `#include <windows_kill.h>` | `#include <windows_kill.hpp>` |
| `sendSignal(pid, SIGNAL_TYPE_CTRL_C)` | `wk_send(pid, WK_SIGINT, NULL, &result)` | `wk::send(pid, wk::signal::sigint)` |
| `sendSignal(pid, SIGNAL_TYPE_CTRL_BREAK)` | `wk_send(pid, WK_SIGBREAK, NULL, &result)` | `wk::send(pid, wk::signal::sigbreak)` |
| `warmUp()` | Remove the call: nothing to warm up | Remove the call |
| (none) | `wk_send_handle(handle, sig, NULL, &result)` | `wk::send_handle(handle, sig)` |

`wk_send_handle` takes a process handle you already hold, for example one you got from `CreateProcess`. While that handle is open, Windows can't give the PID to another process, so the signal can't reach the wrong one.

**The signal numbers changed, not only the names.** v1's Ctrl+C was 0 and Ctrl+Break 1; `WK_SIGINT` is 2 and `WK_SIGBREAK` 21. If you stored v1's number, or pass it from another language, change it: `wk_send` refuses 0 and 1 with `WK_ERR_INVALID_ARGUMENT`. The command line's `-2` is the same as before; `-1` is refused (see above).

### Errors

v1 threw exceptions with short codes in `what()`. The C API never throws: `wk_send` returns the status, and fills a `wk_result` (if you pass one; NULL is allowed) with the status, the method that delivered, the Win32 error, a reason, and notes. Zero the struct first (`wk_result r = {0};`): `struct_size` 0 asks for the 4.0 layout, and an uninitialized one makes the call return `WK_ERR_INVALID_ARGUMENT` without sending anything, easy to mistake for a bad PID. The C++ wrapper's `wk::send` throws `wk::error`, which carries that result; `wk::try_send` returns it. `wk_succeeded(status)` is true for both success statuses: `WK_OK` (sent) and `WK_REQUESTED` (SIGTERM posted; the app may refuse).

| v1 exception | 4.0 status | C++ wrapper |
|---|---|---|
| `std::invalid_argument("ESRCH")` | `WK_ERR_NO_SUCH_PROCESS` | `wk::status::no_such_process` |
| `std::invalid_argument("EINVAL")` | `WK_ERR_INVALID_ARGUMENT` | `wk::status::invalid_argument` |
| `std::runtime_error("EPERM")` | `WK_ERR_PERMISSION` | `wk::status::permission` |
| `std::system_error` | `WK_ERR_SYSTEM`, with `win32_error` | `wk::status::system` |
| other `std::runtime_error` | `WK_ERR_METHOD_UNAVAILABLE`, with `reason` | `wk::status::method_unavailable` |

`wk_status_string` and `wk_reason_string` give readable text for each, and `wk_status_name` and `wk_reason_name` the names the command line's `--json` and the packages use (`no-such-process`).

### Building

v1 shipped a Visual Studio 2015 solution. 4.0 builds with CMake 3.21+ and a C++20 compiler: Visual Studio 2022 (see `scripts/build-msvc.ps1`) or MinGW-w64. See the [README](../README.md#build-from-source-cmake).

## Node.js

The npm package `windows-kill` jumps from 0.3 to 4.0, and 0.3's code keeps working through 4.x with deprecation warnings: see [Upgrading from 0.3](../bindings/node/README.md#upgrading-from-03).

## New: packages for other languages

4.0 also ships packages for Python, Rust, Go, .NET, Java and PowerShell, over the same library. Each one's README is in [`bindings/`](../bindings).

## Coming from another tool

### ctrlc-windows (npm)

Compared with ctrlc-windows 2.2.0. `windows-kill` needs Node.js 22.12 or newer. It has no install script, so npm 12, which blocks install scripts by default, has nothing to block.

| ctrlc-windows | windows-kill |
|---|---|
| `ctrlc(pid)` | `killSync(pid, 'SIGINT')`, or `await kill(pid, 'SIGINT')` |
| Reaches every process on the target's console | Reaches the target only. For its children too, `await killTree(pid, 'SIGINT')` |
| No such process: returns, no error | Throws `WindowsKillError` with `code` `ESRCH`. With `{ reject: false }` it returns the result instead |
| Linux and macOS: throws | Calls `process.kill`, so you don't need a platform check (`killTree` is for Windows only) |

Neither waits for the program to exit unless you ask: `await kill(pid, 'SIGINT', { wait: 5000 })`. See the [npm package's README](../bindings/node/README.md).

Two ctrlc-windows bugs, open when this was written, and how `windows-kill` behaves there:

- **Its helper isn't found in a packaged Electron app.** ctrlc-windows looks for its helper from its JavaScript file, inside `app.asar`, where Windows can't start it. `windows-kill` looks next to its own addon, so with its prebuilds unpacked (see [Compatibility](../bindings/node/README.md#compatibility)) the helper runs from `app.asar.unpacked`. CI checks this in an Electron app packaged by electron-builder: a Ctrl+C sent there with the helper method arrives. Packed without the prebuilds unpacked, the first call fails with `ERR_WINDOWS_KILL_ADDON_IN_ASAR`; with only the `.node` file unpacked, what needs a helper fails with the reason `'helper-missing'`.
- **A console window flashes.** The helper is a console program, but `windows-kill` starts it with `CREATE_NO_WINDOW`: it gets a console without a window, also when the caller is a GUI app such as Electron, and then attaches to the target's console. CI can't see a window, so this is from the code, not a test.

### dotnet-stop

Compared with version 2.1.0 of the NuGet package `stop`. The windows-kill command line is for Windows only.

| dotnet-stop | windows-kill |
|---|---|
| `dnx stop 1236 --timeout 5000` | `windows-kill -SIGINT --wait=5000 1236` |
| No `--timeout`: waits until the process exits | No `--wait`: doesn't wait. The longest wait is one hour (`--wait=3600000`) |
| `--kill`, not in 2.1.0 yet: ends what is left after the timeout | `--force-after=5000`, with `--tree` for the child processes. It ends only processes that got the signal, so not a skipped `cmd.exe` |
| Ctrl+C reaches every process on the target's console, and is sent twice | Reaches the target only, once. For its children too, add `--tree` |
| Chooses between Ctrl+C and closing the program's windows | You choose: `-SIGINT` is Ctrl+C, `-SIGTERM` closes the windows |
| `Get-Process foo \| dnx stop` | `windows-kill -SIGINT --name=foo.exe --all`, or PIDs on stdin with `-` (since 4.0.0-beta.22). The PowerShell module takes a pipe: `Get-Process foo \| Send-ProcessSignal -Signal SIGINT -Wait 10` |
| Any failure: exit code -1 | [A code for each failure](#behavior-changes-to-check-first); 8 if it's still running |

**Don't send `-SIGINT` to a windowed program out of habit.** If it has no Ctrl handler of its own, Windows ends it at once, and it can't save. Use `-SIGTERM`.

In a .NET program, use the [`WindowsKill` package](../bindings/dotnet/README.md) instead of starting a tool.
