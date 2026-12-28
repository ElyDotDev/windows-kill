# Architecture

windows-kill is one C library with a C API ([include/windows_kill.h](../include/windows_kill.h)). The command line and the seven language packages are thin layers over it: the rules for what to send and how live in the library, so every package has the same statuses, reasons, defaults and limits. How a failure reaches you follows each language's way of doing it, and each package's README says which:

| | Python, npm | Command line, PowerShell | Rust, Go, Java | .NET |
| --- | --- | --- | --- | --- |
| Still running after the wait | An error (`ETIMEDOUT`), unless `reject` is off | An error: exit code 8 | A result with `exited` false | A result with `Exited` false |
| A tree with a process that wasn't signaled | An error, unless `reject` is off | An error: that process's exit code | A result, with that entry's error | `KillTreeException` |

## The pieces

| Piece | Where | What it is |
| --- | --- | --- |
| Library | `src/core/` | `windows_kill.dll` (or a static library): the public API, the delivery methods, the wait and force, the tree walk. |
| Helpers | `src/helper/` | `wk-helper-x64.exe`, `wk-helper-x86.exe`, `wk-helper-arm64.exe`: small programs the library starts when it can't act from its own process. |
| Shared code | `src/common/` | Code the library and the helpers both use: the thread start at `CtrlRoutine`, the helper's exit codes, handle wrappers. |
| Command line | `cli/` | `windows-kill.exe`: the library compiled in, and its own native helper, so it needs no other file (on x64, `wk-helper-x86.exe` for 32-bit targets). |
| Packages | `bindings/` | npm (a Node-API addon), Python (ctypes), Rust, Go (syscall), .NET (LibraryImport), Java (JNA), PowerShell (runs `windows-kill.exe --json`). |

## How a send works

1. **Open the target.** The library opens the process once and holds that handle until the call returns. While a handle is open, Windows doesn't give the PID to another process, so the wait and any forced end reach the same process. A call that takes a handle skips the lookup by PID.
2. **Read what it can.** Whether the target ignores Ctrl+C (a flag in its process parameters), its architecture, whether it has a console and windows.
3. **Try the delivery methods, in order** (`src/core/dispatch.cpp`), each only if the caller allowed it:
   - **kernel32**: start a thread in the target at Windows' own Ctrl handler (`CtrlRoutine`) with the event as its argument. The target reacts as to the real key, and nothing else on its console notices. This needs the same architecture as the caller, or, from x64, a 32-bit target through `wk-helper-x86.exe`.
   - **helper**: a helper attaches to the target's console and raises the event there. Windows delivers that to every process on the console, so it's used only when the target is alone there, or with `WK_FLAG_ALLOW_CONSOLE_WIDE`.
   - **window**: for `SIGTERM`, post `WM_CLOSE` to the target's own windows; a console program with none gets the close event instead. `user32.dll` is loaded out of System32 at the first `SIGTERM`, not imported, so the library, the command line and the helpers start in a process with Win32k turned off. There it doesn't load: a console program still gets the close event, and any other is `WK_REASON_NO_WINDOW` with the load's error.
   - **terminate**: for `SIGKILL` only, and only with `WK_FLAG_ALLOW_TERMINATE`.
4. **Wait and force**, if asked: wait for the process to exit, through the handle, and end it after `force_after_ms` if it's still running. Nothing is forced unless the signal went through.
5. **Report**: a status, the method that worked, a reason, the Win32 error, and notes (Ctrl+C ignored, others on the console may have received it, a GUI program, ...). Every package maps these to its own types; the names are shared (`tests/vectors/result-names.json`).

## The debug trace

With `WK_FLAG_DEBUG_TRACE` (`--trace`) the library writes a line for each attempt: one per method tried, a forced end, a `cmd.exe` ended at its question, and a service stop. Every line goes through one function, `trace` in `src/core/dispatch.cpp`, which gives it to the callback set with `wk_set_trace`, or to stderr. It reads the callback and its context as a pair under a lock, and calls it with no lock held; so must its callers, since a callback, or a full stderr pipe, can take any time. The helpers write no trace, and an explanation has no attempts. The packages set it through their own `set_trace`/`setTrace`/`SetTrace`: .NET, Go, Java, Python and Rust run the program's function on the thread that sends, as the library calls it, and catch what it throws. The npm addon never calls JavaScript from there: a traced call collects its lines in a thread-local list (`on_trace` in `addon.cpp`) and returns them with its result, and `kill.ts` gives them to the function on the JavaScript thread.

## An explanation

`wk_explain` (`--explain`) goes the same way up to the point where something would be sent. Each delivery method has two parts: its checks, and its sending. A send runs the checks and then sends; an explanation runs the same checks of every enabled method, and has no code that sends. The same walk over the methods then turns what the checks found into the result, as it turns attempts into one. What shows only from an attempt is reported as unsure, not guessed: whether the target has a console and who is on it, whether a thread has a message queue, whether the routine a helper would start is at the same address in the target, and whether Windows lets a window message through to a program with a higher integrity level. A new rule about when a method may send belongs in its checks, so that both follow it; `tests/integration/explain_test.cpp` compares the two for each signal and kind of target.

## Trees

`wk_send_tree` takes a snapshot of the processes, finds the descendants from a parent-to-children map, and opens each one before sending anything. A process is a child only if it started after its parent, so a PID that Windows gave to a new process isn't mistaken for a child. That goes for a process it can't open too: its start time then comes from Windows' list of processes (`NtQuerySystemInformation`), and if that doesn't tell, it counts as a child that couldn't be opened. A second snapshot, once all are held, drops any whose PID was reused between the first snapshot and its open, with everything under it. Then it signals each one alone, deepest first, the root last. For Ctrl+C and Ctrl+Break, a `cmd.exe` with children is skipped (it would go on with its batch file), and `WK_TREE_END_BATCH_PROMPT` ends one left at "Terminate batch job (Y/N)?".

A process started after the listing isn't signaled. A forced end (`SIGKILL`, `force_after_ms`) looks again: once the processes it ended have exited, it takes a new snapshot for children they started meanwhile, ends those, and repeats until a snapshot shows none. The handles of the ended processes stay open until the call returns, so their PIDs still mean them, and a child counts only if the process itself (asked through its own handle) names that parent and started while the parent ran. It never looks under a skipped `cmd.exe`, or under the root that `WK_TREE_DESCENDANTS_ONLY` leaves alone: they go on, and so does what they start. Limits on time (5 s) and number (127) keep a program that goes on starting processes from holding the call; what is left then is reported as an error. So is a cancel that comes after a process was ended and before the look: nothing is known then about what it started. One gap stays: if a new child starts a process and exits by itself before a snapshot shows it, nothing links that process to the tree, so it isn't found or reported.

`wk_send_tree_handle` is the same code with the caller's handle as the root; `wk_send_tree` opens the root by its PID and holds it. The root may have exited: Windows doesn't change the parent PID of the children it left, and with a handle to it held, no other process can have that PID, so they are found, checked and signaled as usual. The root's own entry then says that it is gone. The library checks the handle before it sends anything, since the descendants come before the root: it must be a process's, tell whether the process has exited, and not be the calling process's own. That last one is also `INVALID_HANDLE_VALUE`, so a handle some call failed to open would otherwise mean "everything this program started".

## Searches

`wk_open_matching` (`--name`, `--port`, `--path`, `--directory`, `--command-line`, `src/core/matching.cpp`) first walks up from the calling process to its ancestors, each parent PID read through a handle, and kept only if that parent started before its child. Then it takes a snapshot with each process's file name, reads the TCP listeners (`GetExtendedTcpTable`, from `iphlpapi.dll` loaded out of System32 at the first search by port), opens each process that can still match, and only then checks it: its path and command line read through the handle, the listeners read again. A PID reused between the snapshot and the open is so never returned. If a match is the caller, an ancestor, PID 0 or 4, the call returns nothing at all (`WK_ERR_PROTECTED_MATCH`): the command line then sends nothing to anyone. More than one match without `WK_MATCH_ALL` (`--all`) is `WK_ERR_SEVERAL_MATCHES`, also nothing. `wk_send_matching` (`src/core/wait.cpp`) runs the same search and sends to each match through its handle, forcing and waiting by one deadline as a tree does; the packages' `kill_matching` and the command line's search with a signal (but not `-0`, `--tree` or `--descendants-only`) are that call. A search by command line skips the caller and its ancestors instead: the text is in the caller's own command line, and often in a parent shell's.

The walk can't see past a parent that has exited. Git Bash, MSYS2 and Cygwin start a program through a process that exits a moment later (an `exec` from one MSYS2 program to another), so a program above the shell isn't known as an ancestor. When the walk ends at an exited parent and the last process found has `msys-2.0.dll` or `cygwin1.dll` next to it, the search is refused (`WK_ERR_ANCESTORS_UNKNOWN`) unless the caller sets `WK_MATCH_ALLOW_UNKNOWN_ANCESTORS`. The processes on the caller's console are not counted as ancestors: a shell's background job shares it, and is a usual target. `tests/integration/match_test.cpp` checks this under Git Bash.

## The helpers

A helper is started with no window and no inherited handles; its command line carries the protocol version, the request and the target's PID, and it answers with its exit code (`src/common/helper_codes.hpp`). A helper refuses any protocol version but its own before doing anything, so a stale helper left next to a newer library fails visibly. The library keeps its own handle on the target throughout, so the PID can't be reused under the helper. The library waits for a helper's answer up to the helper timeout, 10 s unless `wk_set_helper_timeout` (`--helper-timeout`) set another, plus `close_end_ms` for a helper that waits on purpose (`run_helper` in `src/core/process_util.cpp`); then it ends the helper and reports `WK_ERR_SYSTEM` with `ERROR_TIMEOUT`, and tries no other method, as the event may have gone out. The library looks for helpers next to itself, or in the folder set with `wk_set_helper_dir`. The Rust, Go and Java packages carry them inside the package and write them to `%LOCALAPPDATA%\windows-kill\` on first use, checked byte for byte; an elevated process never uses that folder.

## Tests

- `tests/unit_tests.cpp`, `tests/integration/`: the library and the CLI against real processes (CTest); the CLI's cases are `wk_cli_test` lines in `CMakeLists.txt`.
- `tests/vectors/`: shared data every package's tests read: `result-names.json`, and `scenarios.json`, the same 15 sends run through the CLI and each package on every architecture (the PowerShell module, which runs the CLI, on x64 and ARM64).
- Each package's own tests, under `bindings/*/test*`.
- Fuzzing (`fuzz/`): the command-line parser, the C API's argument and struct-size rules, and the helper folder; mutation testing weekly, and the VM runner (`scripts/run-vm-tests.sh`) on Windows 10 and Server 2016 to 2025.
