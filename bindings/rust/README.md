# windows-kill for Rust

[![crates.io](https://img.shields.io/crates/v/windows-kill?label=crates.io&logo=rust)](https://crates.io/crates/windows-kill/versions)
[![Downloads](https://img.shields.io/crates/d/windows-kill)](https://crates.io/crates/windows-kill)
[![docs.rs](https://img.shields.io/docsrs/windows-kill)](https://docs.rs/windows-kill)
[![CI](https://img.shields.io/github/actions/workflow/status/ElyDotDev/windows-kill/ci.yml?branch=develop&label=CI)](https://github.com/ElyDotDev/windows-kill/actions/workflows/ci.yml)
[![Rust](https://img.shields.io/badge/Rust-%E2%89%A51.74-DEA584)](#use)
[![Windows](https://img.shields.io/badge/Windows-x64%20%7C%20x86%20%7C%20arm64-0078D4)](#the-helper-programs)
[![License: MIT](https://img.shields.io/github/license/ElyDotDev/windows-kill)](https://github.com/ElyDotDev/windows-kill/blob/v4.0.0-beta.27/LICENSE)

Send Ctrl+C, Ctrl+Break, a console close or a window close to a Windows process, or to a whole process tree. Then wait for it to exit, and end it if it hasn't.

Windows has no `kill -INT`. A program can only send Ctrl+C to processes on its own console, all of them at once. windows-kill reaches one process on any console, and the [windows-kill C library](https://github.com/ElyDotDev/windows-kill) does the work, compiled into this crate.

```toml
[dependencies]
windows-kill = "4.0.0-beta.27"
```

Building needs a C++20 compiler: Visual Studio 2022 or later (the one Rust already needs on Windows), or MinGW-w64 for the GNU targets.

## Use

```rust
use std::time::Duration;
use windows_kill::{kill, kill_tree, Options, Signal};

// Ctrl+C, and wait up to 10 s for it to exit.
let outcome = kill(4320, Signal::Int, &Options::new().wait(Duration::from_secs(10)))?;
if outcome.exited == Some(false) {
    println!("still running");
}

// Ctrl+C; if it's still running 5 s later, end it.
let outcome = kill(4320, Signal::Int, &Options::new().force_after(Duration::from_secs(5)))?;
println!("forced: {}", outcome.forced);

// The process and everything under it, deepest first.
let tree = kill_tree(4320, Signal::Int, &Options::new().wait(Duration::from_secs(10)))?;
for p in &tree.processes {
    println!("{}: {:?}", p.pid, p.result);
}
# Ok::<(), windows_kill::Error>(())
```

A process you started: pass its handle, so its PID can never belong to another process by the time the signal goes out.

```rust,no_run
use std::os::windows::io::AsHandle;
let child = std::process::Command::new("my-server").spawn()?;
windows_kill::kill_handle(child.as_handle(), windows_kill::Signal::Int, &windows_kill::Options::new())?;
# Ok::<(), Box<dyn std::error::Error>>(())
```

`windows_kill::exists(pid)` tells whether a process exists, as POSIX `kill(pid, 0)` does, without sending anything: `Ok(true)` also for one this account can't open (another user's, or an elevated one). Added in 4.0.0-beta.16.

`windows_kill::explain(pid, signal, &options)` tells what `kill` would do with the same arguments, and why, without sending anything: no helper started, no process ended. Its `Explanation` has `outcome`, the `Result` the send would give (`Ok` with the method that would go first, or the `Error` it is known to give); `machine` and `subsystem` (`IMAGE_FILE_MACHINE_*` and `IMAGE_SUBSYSTEM_*` numbers, 0 if unknown); `ignores_ctrl_c` and `others_on_console` (`None`: unknown, or not checked); and `kernel32`, `helper`, `window` and `terminate`, each a `MethodCheck` with `check` (`Check::NotTried`, `Passed`, `Unsure`, `Refused`), `reason` and `win32_error`. `Ok` means only that nothing seen would stop the send: `Check::Unsure` marks a method only the attempt can tell about. Options `kill` would refuse are refused here too (`ErrorKind::InvalidArgument` in `outcome`), the wait, `force_after` and the tree options included (since 4.0.0-beta.24); otherwise the wait, `force_after`, `trace` and `cancel` don't apply. No promise: the process can change before a send, and some things show only from a real send (whether it has a console, and who else is on it, never shows here). The [command line's `--explain`](https://github.com/ElyDotDev/windows-kill#what-would-it-do) says more. Added in 4.0.0-beta.22.

```rust,no_run
let e = windows_kill::explain(4320, windows_kill::Signal::Int, &windows_kill::Options::new());
println!("{:?}, ignores Ctrl+C: {:?}, helper: {:?}", e.outcome, e.ignores_ctrl_c, e.helper.check);
```

A Windows service, stopped through the Service Control Manager as `sc stop` does (added in 4.0.0-beta.15). `wait` waits for it to stop; `force_after` ends its process if it hasn't, only for a service with a process of its own. With `force_after`, the call is refused, with nothing sent, for a service that shares its process (`svchost`), a driver, and a service already starting or stopping, whose process ID Windows doesn't vouch for then. A service that doesn't answer the stop holds the call up: Windows gives it 30 seconds, on some machines minutes, and a cancel doesn't shorten that. The stop then counts as asked for, and `wait` and `force_after` start. `force_after` then ends the process only if the service reports that it is stopping: one that hangs without reporting that is left running, and `forced` is false and `exited` is `Some(false)` (`trace` says why) (since 4.0.0-beta.22). The result's `method` is `Method::Service` once the stop was asked for, in an error's `result` too; `None` there means that nothing was asked. `Method::Service` is only for results: in `methods`, the library refuses it with `ErrorKind::InvalidArgument` (added in 4.0.0-beta.22). A stop usually needs administrator rights.

```rust,no_run
use std::time::Duration;
let outcome = windows_kill::stop_service("MyService", &windows_kill::Options::new().wait(Duration::from_secs(30)))?;
println!("pid {}, stopped: {:?}", outcome.pid, outcome.exited);
# Ok::<(), windows_kill::Error>(())
```

A signal that wasn't sent is an `Error` (with `kind`, `reason`, `win32_error` and `result`). With `ErrorKind::System` it may have been sent all the same: the result's `method` is then the method whose outcome is unknown, and sending again could signal the process twice. `result` has what else is known, as `forced` for a stopped service whose status then couldn't be read; it is `None` for a tree that couldn't be listed (added in 4.0.0-beta.21).

If a missing process is fine, a match arm `Err(e) if e.kind == windows_kill::ErrorKind::NoSuchProcess => {}` lets only that through. `stop_service` gives the same error for a service that doesn't exist or isn't running.

| Signal | On Windows |
| --- | --- |
| `Signal::Int` | Ctrl+C. |
| `Signal::Break` | Ctrl+Break. |
| `Signal::Term` | Asks the program to close: `WM_CLOSE` to its windows, or the close event for a console program without one. It may refuse: `outcome.requested` is true, and a wait tells you whether it exited. |
| `Signal::Close` | The console close event, as when its console window is closed. |
| `Signal::Shutdown` | The shutdown event, as when Windows shuts down or a Windows container stops. .NET apps on the Generic Host stop gracefully on it. A program without a handler for it is ended. |
| `Signal::Kill` | Ends the process at once (`TerminateProcess`), with no cleanup. Its children keep running. |

> A process started in a new process group (`CREATE_NEW_PROCESS_GROUP`) without a console of its own ignores Ctrl+C unless it turns it back on, and the send still succeeds. The outcome's `ctrl_c_ignored` is then true (when it can be read). Send `Signal::Break` to those, add `break_if_ctrl_c_ignored(true)` to have it sent for you (`sent_break` tells), or add `force_after`. A console signal (Ctrl+C, Ctrl+Break, close, shutdown) to a GUI program runs its own Ctrl handler if it set one up (a Python signal handler does; Electron 45 didn't run its `process.on()` signal handlers); if not, Windows ends it at once (exit code 0xC000013A), with no chance to save. `gui_program` tells you the target was a GUI program; `Signal::Term` asks it to close instead.

> A process that lets itself be queried but not waited on (it refuses `SYNCHRONIZE`) gets a plain `kill`, but `wait`, `force_after` and `kill_tree` send it nothing and return a permission error; in a tree, such a descendant is counted in `unopened` and not signaled. Your process with the debug privilege turned on is never refused this way. See [Security](https://github.com/ElyDotDev/windows-kill/blob/v4.0.0-beta.27/docs/security.md#what-you-can-expect).

### The trace

`trace(true)` writes a line to stderr for each delivery attempt. A program without a stderr to look at, such as a GUI program or a service, can have the lines instead: `windows_kill::set_trace(|e| ...)` gives each one to a function, as a `TraceEvent` with `pid`, `signal` (`None` for a service stop), `method`, `outcome` (`TraceOutcome::Delivered`, `NotAttempted`, `Failed`, `Requested`, `Unknown`), `win32_error`, `others_may_have_received`, `process_not_ended` and `text`, the line stderr would get. `clear_trace()` goes back to stderr. There is one function for the whole process. It runs on the thread that made the call, before the call returns, so it must be `Send + Sync`; it must not call this crate, and should return quickly. A panic in it is caught and dropped, and the send goes on. The library's `wk_set_trace`; added in 4.0.0-beta.22.

```rust,no_run
windows_kill::set_trace(|e| eprintln!("{}", e.text)); // or your log
let _ = windows_kill::kill(4320, windows_kill::Signal::Int, &windows_kill::Options::new().trace(true));
```

### Options

| Option | |
| --- | --- |
| `wait(d)` | Wait for the process to exit; `outcome.exited` tells whether it did. A process still running is `Ok` with `exited: Some(false)`. |
| `force_after(d)` | If it is still running this long after the signal, try to end it, through the handle held since before the signal, so never another process given its PID. If that worked, wait at least 1 s more for it to exit. `forced` tells whether ending it was accepted, and `exited` whether it had exited by the end of the wait. Only once the signal was delivered. The wait defaults to this + 5 s and can't be less. Trees: counted from the end of the last send attempt; a skipped `cmd.exe` is never forced. Not with `Signal::Kill`. |
| `cancel(&c)` | `c.cancel()` from another thread ends the wait at once, and nothing is forced after it. Cancelled before the signal is sent, the call sends nothing: `ErrorKind::Cancelled`. |
| `allow_console_wide(true)` | When the target can only be reached through its console, signal every process on that console, as Ctrl+C typed in it would. Not for trees. |
| `allow_end_session(true)` | `Signal::Term` to an app with no visible window (a tray app): ask it to close the way an installer does, with the end-session messages to its hidden windows. Without it, such an app is refused with reason `Reason::FlagRequired`. |
| `allow_thread_quit(true)` | `Signal::Term` to a GUI program with no top-level window, only a message loop: post WM_QUIT to its threads, so the loop may end and it exit (wait to know). Never sent to a program with a top-level window (message-only windows don't count); a console program gets its close event instead. Without it, such a program is refused with reason `Reason::NoWindow`; one in another session is refused with `Reason::OtherSession` with it too. Added in 4.0.0-beta.15. |
| `allow_critical(true)` | Signal a critical system process too (csrss, wininit, services: its end crashes Windows). Without it, any signal to one, or to a process whose criticality can't be read, is refused with `ErrorKind::ProtectedMatch`, and so is a whole tree or search that has one when it is listed: nothing is sent. Added in 4.0.0-beta.27. |
| `break_if_ctrl_c_ignored(true)` | `Signal::Int` to a process that ignores Ctrl+C: send `Signal::Break` instead; `sent_break` says so. A process without a Ctrl+Break handler is ended at once, with no cleanup. PowerShell (pwsh and powershell.exe) doesn't end on Ctrl+Break: it stops in its debugger and waits at a `[DBG]` prompt. Send `Signal::Close` or `Signal::Term` to end it. |
| `ctrl_c_exit_code(true)` | `Signal::Kill` and `force_after` end the process with exit code 0xC000013A, as Ctrl+C does, instead of 1: its parent sees it as interrupted. |
| `close_ends_process(d)` | `Signal::Close` only: wait up to `d` for the close handler to return, then end the process if it's still running. A positive time under 1 ms is 1 ms. A zero time, another signal, or a tree is `ErrorKind::InvalidArgument`, and nothing is sent. |
| `methods(&[...])` | Delivery methods to allow: `Method::Kernel32`, `Helper`, `Window`, `Terminate`. The default is right for nearly everyone. |
| `trace(true)` | Write each delivery attempt to stderr, or give it to `set_trace`'s function. |
| `descendants_only(true)` | Trees: signal only what's under the process; with nothing under it, `ErrorKind::NoSuchProcess`. |

### Trees

`kill_tree` signals each process on its own, deepest first, through handles held from before the first send, so a process that got a reused PID is never mistaken for a child. A process started after the listing isn't signaled, but when its parent is ended by force (`Signal::Kill` or `force_after`), it is ended too (since 4.0.0-beta.22). It then comes after the given process in `processes`, with the method `Method::Terminate`. For Ctrl+C and Ctrl+Break, a `cmd.exe` with children is skipped: given the signal, a batch file's `cmd.exe` would stop at "Terminate batch job (Y/N)?" and wait for an answer. Left alone, it carries on when its children exit. If a child of it ends by Ctrl+C, it asks all the same, and waits; `.end_batch_prompt(true)` ends it then (watched for within the wait, or for 5 s without one; reported as forced). It's off by default: an interactive `cmd.exe` looks the same, and would be closed instead of going back to its prompt. `Err` means the tree couldn't be listed and nothing was sent; each process's own result is in `tree.processes`, and `tree.ok()` tells whether all of them got it (and, with a wait, exited). For a process you started, `kill_tree_child(&child, ...)` takes the `std::process::Child`: while it holds its handle (until it is dropped; a wait doesn't close it), its PID can't go to another process (added in 4.0.0-beta.16). That goes for a process that has exited too: the children it left running are signaled, and its own entry is `ErrorKind::NoSuchProcess`. `kill_tree_handle(handle, ...)` takes any process's `BorrowedHandle` (added in 4.0.0-beta.22). A handle to your own process is refused with `ErrorKind::InvalidArgument`, with nothing sent: for what your program started, use `kill_tree` with its PID and `descendants_only`. Under Git Bash, MSYS2 or Cygwin it misses what bash started through `sh`, a script or another MSYS program, such as npm's `npm`: [what to do](https://github.com/ElyDotDev/windows-kill/blob/v4.0.0-beta.27/docs/recipes.md#a-tree-started-from-git-bash-msys2-or-cygwin).

### Searches

`find(&Match::new().name("node.exe"))` picks processes by what they run or do instead of by PID: `.name()`, the program's file name; `.path()`, its full path; `.directory()`, a folder it is in at any depth (`C:\App` finds `C:\App\bin\b.exe`, not `C:\App2\c.exe`); `.command_line()`, text its command line contains; `.env_name()`, a variable in its environment, with `.env_value()` only where it has exactly that value (Children inherit it, so a program started with `MY_JOB=123` is found with everything it started; the name is compared case ignored, as Windows does, the value exactly. Your own process and the ones that started it are skipped, as for the command line text, and so are console hosts. A process whose environment can't be read (another user's, an elevated one, a protected one) isn't found. It needs a 64-bit process on 64-bit Windows: a 32-bit one gets the system error. Nothing read, nor the value, is ever printed or returned.); `.port()`, a TCP port it listens on (not clients connected to it). A process must match each one set. Case is ignored, and there are no wildcards. It returns `Matches`: `processes`, each a `Found` with its `pid` and an `OwnedHandle` held open, so its PID can't go to another process (pass `found.handle.as_handle()` to `kill_handle` or `kill_tree_handle`), and `unopened`, the ones that matched by name or port but couldn't be opened. Never found: your own process, the processes that started it, PID 0 and PID 4. If one of them matches, it is `ErrorKind::ProtectedMatch` and nothing is found; a search by command line skips them instead, since the text is in their command lines too. A critical system process that matches always refuses the whole search, by command line too (since 4.0.0-beta.27), unless `Match::allow_critical(true)` lets it be found; a send to one, or to a search's matches, needs the send's option of the same name. When who started your process can't be told (under Git Bash, MSYS2 or Cygwin, whose launcher may have exited) it is `ErrorKind::AncestorsUnknown`, unless `.allow_unknown_ancestors(true)`. Windows only; added in 4.0.0-beta.24.

```rust,no_run
use windows_kill::{kill_matching, Match, Options, Signal};

// Ctrl+C to what listens on port 3000; several matches are refused without .all(true).
let done = kill_matching(&Match::new().port(3000), Signal::Int, &Options::new())?;
println!("all got it: {}", done.ok());
# Ok::<(), windows_kill::Error>(())
```

`kill_matching` is the library's `wk_send_matching`: the same search, then the signal to each through the handle it holds, as `kill_handle` does, with one deadline for a wait and a force for them all. It returns a `KillTreeResult` with one entry per process. Several matches are `ErrorKind::SeveralMatches`, with nothing sent, unless `.all(true)`, as the command line's `--all`. No match is `ErrorKind::NoSuchProcess`, or `ErrorKind::Permission` if some matched but couldn't be opened.

## The helper programs

Some delivery methods run a small helper program (`wk-helper-x64.exe`, and `wk-helper-x86.exe` for 32-bit targets). The published crate carries them. On first use it writes them to `%LOCALAPPDATA%\windows-kill\<version>-<arch>-<hash>\` (each checked byte for byte, and replaced if it differs) and points the library there. A process running elevated or with `uiAccess` never uses that folder, since the user's other programs can write there and could swap a helper for one that would then run with its rights: call `set_helper_dir` with a folder only administrators can write, such as your program's own folder under Program Files, or the helper method reports them missing (the default method still works). Without `LOCALAPPDATA`, or if it isn't an absolute path or starts with `\\?\` or `\\.\`, it also writes nothing (never to the temp folder, where other users may be able to swap the files), and the helper method reports them missing. To keep them somewhere else, call `windows_kill::set_helper_dir(path)` before the first signal; the crate then writes nothing.

A send waits up to 10 seconds for a helper to start and send the event; one that takes longer is ended, and the send fails with `ErrorKind::System` (`win32_error` 1460), trying no other method, as the signal may have gone out. Where security software holds up new programs, `windows_kill::set_helper_timeout(Some(Duration::from_secs(30)))` waits longer, up to an hour; `None` goes back to 10 seconds, and zero or more than an hour is `ErrorKind::InvalidArgument`. One for the whole process, for the sends that start after it returns. The library's `wk_set_helper_timeout`; added in 4.0.0-beta.24.

Building from the repository, set `WINDOWS_KILL_HELPERS` to a folder holding the helpers (from a release zip, or your own build). Without them the crate still builds, with a warning: the helper method then reports `Reason::HelperMissing`, and the other methods work.

## License

MIT
