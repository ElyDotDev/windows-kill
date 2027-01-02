# Changelog

## 4.0.0-beta.27

Still a beta: details may change before 4.0.0.

### Everything
- **A critical system process is refused by default.** When `csrss.exe`, `wininit.exe` or `services.exe` ends, Windows crashes, so a process Windows marks as critical now gets no signal at all, Ctrl+C included: the result is `protected-match` (exit code 9 on the command line), and nothing is sent. One in a tree, a search or `--escalate` refuses the whole call, as does one in any tree of a search or `-` with `--tree`. A process for which Windows won't say is refused too, with the Windows error in the result: for a whole tree or search, that is the new `win32_error` in `--json` (`Win32Error` in PowerShell), `win32Error` in npm's `KillTreeResult` and `win32_error` in Python's. So `find` and `-0 --name=svchost.exe` from an elevated program are now refused, as some of those are critical. To allow it: `--allow-critical`, `WK_FLAG_ALLOW_CRITICAL` (`WK_MATCH_ALLOW_CRITICAL` for a search), `allowCritical` (npm, Java), `allow_critical` (Python, Rust), `AllowCritical` (Go, .NET) or `-AllowCritical` (PowerShell). See [security](docs/security.md#what-you-can-expect).

### Library
- `wk_escalate` on trees no longer counts a process in `unopened` when it can't be opened by its PID but is signaled through a handle the caller passed. Before, `ok` was 0 though every process had exited.
- `--escalate` with `--end-batch-prompt` (`WK_TREE_END_BATCH_PROMPT`) looks once more at a skipped `cmd.exe` after the last exit it waits for. Before, one could be left at "Terminate batch job (Y/N)?" if its last children exited just as the step ended.

## 4.0.0-beta.26

Still a beta: details may change before 4.0.0.

### Command line
- `--wait`, `--force-after`, `--close-ends-process` and `--helper-timeout` take a time with a unit too: `500ms`, `30s` or `5m`. A bare number is still milliseconds, the limits are the same (at most one hour, `60m`), and `--json` still gives milliseconds. No decimals, combined times (`1m30s`) or hours. Python's `windows-kill` command takes the same.
- `--ok-if-missing` makes the exit code 0 instead of 3 when there is nothing to signal: no match, no such PID, or no child for `--descendants-only`. Of PIDs from stdin, only the missing ones stop counting. The output, `--json` included, and every other exit code stay the same. Not with `-0` or `--service`. Also in the npm and Python packages' `windows-kill` command.
- `--pids`, with `-0` and a search, prints only the PIDs found, one per line, as `pgrep` does. `--quiet` prints nothing about the result, on stdout or stderr: only the exit code tells. Also in the npm and Python packages' `windows-kill` command.
- `-0 --json` with a search tells more about each process it finds, in new fields after the old ones: `machine`, `program`, `elevated`, `session`, `started`, `parent_pid` and `path`. Also in the npm and Python packages' `windows-kill` command.
- `-0 --wait=MS` waits for a process to exit and sends nothing: exit code 0 once it has, 8 if it's still running, 3 if it didn't exist. Also for a search, PIDs from stdin, and `--tree` or `--descendants-only` (every process in the tree when the wait starts), all by one deadline and through held handles, so a reused PID can't confuse it. `--json` has `exited` for each. Not with `--pids`. Also in the npm and Python packages' `windows-kill` command.
- `--escalate=INT:2s,BREAK:3s,KILL` sends several signals in turn, each only to what is still running after the time before it: a hung JVM prints a thread dump on Ctrl+Break before it is ended. `KILL` can only come last and needs `--allow-terminate`; a step that can't be sent is reported and the next one tried. Works with `--tree`, searches and PIDs from stdin, with one deadline per step. The exit code is 0 once every process has exited, 8 if one is still running. `--json` has `ended_by` and each step's result. Also in the npm and Python packages' `windows-kill` command.
- `-0` with a search reads each match's status through the handle the search holds, not again by its PID.

### Library
- `wk_get_process_details(process, details, path, capacity)` (C++: `wk::get_process_details`) tells what the process behind a handle is: its machine type, subsystem, elevation, session, start time, parent PID, program path, and whether it has exited. What can't be read is marked unknown. The command line's `-0 --json` uses it.
- `wk_open_process(pid, process, result)` holds a process by PID, and `wk_wait_handles(handles, count, wait_ms, cancel, exited)` waits for held processes to exit, by one deadline, with nothing sent (C++: `wk::open_process`, `wk::wait_handles`). The command line's `-0 --wait` uses them.
- A tree send, `wk_open_descendants` and `-0 --wait --tree` find what a process in the tree started also when that process exits while the tree is listed. Before, it was left out without a word. If it can't be told from an unrelated process, it now counts in `unopened`, and the exit code isn't 0. For every package.
- `wk_escalate` (C++: `wk::escalate`) sends several signals in turn to held processes or their trees, with a wait after each, and gives a result per process and step. The command line's `--escalate` uses it.

### Project
- Docs: [signals sent before a program is ready](docs/signals.md#a-signal-sent-before-the-program-is-ready), [what a program's exit code says after a signal](docs/signals.md#the-programs-exit-code-after-a-signal), and a recipe to stop the `w3wp.exe` of one IIS app pool.
- A pull request template and a feature request form, next to the bug report form.

## 4.0.0-beta.25

Still a beta: details may change before 4.0.0.

### Library
- A search by environment (`wk_match.env_name`, the command line's `--env`, each package's option) checks that the process still reports the same environment block, by address and size, after copying it. If the block was replaced meanwhile, it is read once more instead of matching the old copy; if that read fails or the block is replaced again, the process counts as one whose environment can't be read. A block edited in place, with the same reported size, is still not noticed.

### npm and Python packages
- `kill` and `killTree` (Python: `kill`, `kill_tree` and their async forms) given a `MatchedProcess` send through the handle the search holds (`wk_send_wait_handle`, `wk_send_tree_handle`), as .NET, Java, Go and Rust do, instead of by its PID. Each call holds its own copy of the handle, so a `close()` while a send runs (an awaited one, or from another thread in Python) can no longer free its PID before the library has opened the process. Results and errors are the same; a closed match is still refused with nothing sent.
- npm: `find` closes the process handles it opened if Node.js can't create the result object; before, they stayed open until the process exited.

### Java package
- The README says at the top that a JVM running elevated or with `uiAccess` needs `-Dwindowskill.dir`: it refuses the per-user cache folder.
- `kill` and `killTree` given a `MatchedProcess` hold their own copy of its handle for the call, as the npm and Python packages do: a `close()` from another thread while a send runs can no longer close the handle the library is still using. Results and errors are otherwise the same: a closed match is still refused with nothing sent, and if Windows can't copy the handle, the call throws `WindowsKillException` with `SYSTEM` and the Windows error, also with nothing sent.

### Releases
- Building, signing and packaging are separate jobs in `release.yml`, so a signing request can wait for its manual approval longer than the 6 hours a job can run: re-running the job that collects the signed files reads the same request, with no new build. Releases are still not signed.

### Project
- New icon and logo: `windows-kill.exe` and the helper programs carry the new icon, and the README, the Chocolatey package and `resources/` use the new design. The old banners are gone.
- Docs: [what security software may see, and how to allow windows-kill](docs/edr.md), the most common commands at the top of the README, a recipe to free a port, `pkill` and `pgrep` options next to windows-kill's, stopping a program with no window or console through a named event, and signals in a pseudoconsole.

## 4.0.0-beta.24

Still a beta: details may change before 4.0.0.

### Library
- `wk_send_matching` (C++: `wk::send_matching`) sends a signal to the processes a search finds, each through the handle the search holds, as `wk_send_wait_handle` does, with one deadline for the wait and for `force_after_ms` for them all, as a tree has. Its results are a tree's: one entry per match. The packages' `kill_matching` and the command line's search are this call (see Command line).
- Breaking: more than one match is the new status `WK_ERR_SEVERAL_MATCHES` (12) unless the new flag `WK_MATCH_ALL` is set, in `wk_open_matching` too (`count` says how many, and nothing is returned); with `wk_send_matching` nothing is sent, but each match has an entry, so the caller can say which. It was the command line's own rule (`--all`, exit code 9, both unchanged). Before 4.0.0-beta.24, `wk_open_matching` returned every match.
- `wk_set_helper_timeout(ms)` (C++: `wk::set_helper_timeout`) sets how long a send waits for a helper program to start and send the event, for the whole process: 10 s stays the default, 0 goes back to it, and above one hour (`WK_CLOSE_END_MS_MAX`) is `WK_ERR_INVALID_ARGUMENT`. For machines whose security software holds up new programs. A helper that takes longer is still ended, with `WK_ERR_SYSTEM` and `ERROR_TIMEOUT`.
- `wk_status_name`, `wk_reason_name`, `wk_signal_name` and `wk_method_name` give the names `--json` and the packages use, `wk_signal_from_name` and `wk_method_from_name` read the signal and method names the command line takes, and `wk_exit_code` gives its exit code for a status. The command line, Python's `windows-kill` command and the npm and Python packages' results now take them from the library instead of their own tables; `tests/vectors/names.json` pins them, with the tables the npm and Python packages still need before the library loads. Two outputs change: if the listing behind a search still finds its array too small after its retries, `--json` says `buffer-too-small` instead of `system`; and Python's `windows-kill` command exits 7 (the library can't load) instead of 1 for a bad signal name when its DLL is missing, as it now reads the name through the library.
- `wk_check_options(sig, opts, wait, call, check)` checks a send's options without sending, off Windows too, with the code every send uses for them, so the two can't disagree: `close_end_ms` only with `WK_SIGCLOSE` (at most `WK_CLOSE_END_MS_MAX`), no `force_after_ms` with `WK_SIGKILL`, a wait not less than `force_after_ms`, the tree flags only for a tree (`WK_FOR_TREE`), and no `close_end_ms` or `WK_FLAG_ALLOW_CONSOLE_WIDE` for one. `wk_option_check` (versioned by `struct_size`, like `wk_result`) says which rule is broken (`WK_OPTION_*`) and the wait the send would use: `force_after_ms` + 5000 when only that is given.
- `wk_check_not_protected(pids, count, flags)` makes a search's refusals for a list of PIDs found some other way: `WK_ERR_PROTECTED_MATCH` if one is the caller, one of its ancestors, 0 or 4, and `WK_ERR_ANCESTORS_UNKNOWN` unless `WK_MATCH_ALLOW_UNKNOWN_ANCESTORS` is set. A PID that isn't a multiple of 4 is `WK_ERR_INVALID_ARGUMENT`, as for a send: Windows would open PID 5 as System (4), and the caller's PID + 1 as the caller. The command line's `-` (PIDs from stdin) now calls it, with the same results. No package has a list of PIDs to check yet; Python's command uses it for `-`.
- `wk_check_helper_dir(directory)` says whether `wk_set_helper_dir` would take a folder, without setting it. The Rust crate checks `%LOCALAPPDATA%` through it before writing its helpers there; Go and Java keep their own copy of the rule, as they check before loading the library. The new `tests/vectors/helper-dirs.json` holds the library (in its own tests and Rust's), Go and Java to the same cases.
- A tree's overall "ok" is the library's: `wk_tree_result` gets an `ok` field at its end, filled by `wk_send_tree`, `wk_send_tree_handle` and `wk_send_matching` (C++: `tree_result::ok`). 1 when the listing was fine, no process was unopened, each one was sent the signal, skipped, or had exited before its turn, none is still running after the wait, and none is one that `close_end_ms` couldn't end. The command line and every package used to keep their own copy of this rule; they now read the field. One result changes: a search sent `SIGCLOSE` with `close_ends_process` (each package's `kill_matching`) whose close couldn't end a process, and no wait, was ok; it is now not ok, as `kill()` already said for one process.
- Breaking: `ok` is part of the 4.0 layout. `WK_TREE_RESULT_SIZE_4_0` is 28 (it was 24), and `struct_size` 0 means those 28 bytes. `struct_size` 0 means the 4.0 size of the library loaded at run time, which matches a program's header only when both come from the same version: a C or C++ program built against 4.0.0-beta.22 or beta.23 must be rebuilt, or pass its real `sizeof` (24, refused with `WK_ERR_INVALID_ARGUMENT` and nothing sent); with 0, the library writes past its struct. The packages and the C++ wrapper pass their own size, and need nothing.
- Breaking: in Go, a `KillTreeResult` built by hand now reports `OK()` false, as only the library sets it. In .NET, `KillTreeResult.Ok` is set only by the library (`internal init`), no longer worked out from `Processes`. In C++, `wk::tree_result` has a third member, `ok`, so a structured binding that unpacks it into two names (`auto [entries, unopened] = ...`) no longer compiles.
- The `_handle` calls look at the handle only after their other checks again, as `wk_cancel` documents: a System (PID 4) handle with bad arguments or options is `WK_ERR_INVALID_ARGUMENT` as before, but with a cancel already set, `wk_send_wait_handle` and `wk_send_tree_handle` now return `WK_ERR_CANCELLED` for it, as for any other handle, instead of `WK_ERR_INVALID_ARGUMENT`; `wk_open_descendants_handle` checks its other arguments first. From 4.0.0-beta.22 they read the handle's PID first, which Application Verifier reported as an invalid handle when it wasn't one.
- The library, `windows-kill.exe` and the helpers start in a process with Win32k turned off (an mxc sandbox, for example). Before, they failed to start with 0xC0000142, as they imported `user32.dll`. It is now loaded out of System32 only for `SIGTERM`'s window close; where it can't load, a console program still gets the close event, and any other program is `WK_REASON_NO_WINDOW` with the load's error in `win32_error`. A static library or the Rust crate no longer links `user32`. `scripts/check.sh c` (MinGW) and `scripts/build-msvc.ps1` (the MSVC builds of CI and the release) fail if a shipped binary imports it, and the CI test `win32k_off` starts `windows-kill.exe` with Win32k turned off.
- A search by an environment variable the processes inherited: start a job's programs with `MY_JOB=123`, then find and signal everything that has it, without parent PIDs. `wk_match.env_name` and `env_value` (C++: `match::env_name`, `env_value`), the command line's `--env=NAME` or `--env=NAME=VALUE` (Python's `windows-kill` command too), and in each package `env_name`/`envName`/`EnvName` and its value (PowerShell: `-EnvName`, `-EnvValue`). The name is compared as Windows does, case ignored, the value exactly; the caller and its ancestors are skipped, as for a command line search, and so are console hosts. The environment is read from each process's memory (Windows has no documented call for it): one that can't be read doesn't match, and counts in `unopened` with `name` or `port`; a 32-bit caller on 64-bit Windows gets `WK_ERR_SYSTEM`. Nothing read, nor the value, is ever printed; a value given on a command line is visible to other programs. Breaking: the fields are part of the 4.0 layout, so `WK_MATCH_SIZE_4_0` is 64 in a 64-bit program and 36 in a 32-bit one (it was 48 and 28). `struct_size` 0 means the 4.0 size of the library loaded at run time, which matches a program's header only when both come from the same version: a C or C++ program built against 4.0.0-beta.22 or beta.23 must be rebuilt, or pass its real `sizeof` (48 or 28, refused); with 0, the library reads past its struct.
- A search by environment checks the program of each process it holds, not only the name in the process list, before it skips console hosts: a console host that Windows gave the PID of a listed process before the search opened it was found, as it has the environment of the program that made its console, and signaling it ended that console.

### Command line
- A search (`--name`, `--port`, `--path`, `--directory`, `--command-line`) with a signal is sent through `wk_send_matching`: every match gets the signal first, then one wait for them all, with one `--force-after` deadline. `--all --wait=10000` with three matches takes about 10 s, not up to 30 s. Several matches without `--all` are named from that one search, instead of a second one that could find others. The output and exit codes are the same, but with `--trace`, the lines of every send now come before the first result, as with `--tree`. `-0`, `--tree`, `--descendants-only` and PIDs from stdin (`-`) still go to each process in turn.
- A search sent a signal follows the library's `ok`, as `--tree` does: a match that exited between the search and its signal is done, not a failure. It says "Process N has already exited." (in `--json`, its entry still has `no-such-process`), and the exit code comes from the other matches, where it was 3 before; `--json`'s `ok` follows. PIDs from stdin (`-`), `-0`, `--tree` and `--descendants-only` with a search are unchanged. npm's command and the PowerShell module, which run this command line, follow it.
- Python's `windows-kill` command takes the searches (`--name`, `--port`, `--path`, `--directory`, `--command-line`, `--all`, `--allow-unknown-ancestors`) and `-` (PIDs from stdin), with the exe's messages, `--json` output and exit codes, through the package's `kill_matching` and `find` and the library's `wk_check_not_protected`; before, it refused them. It also checks its options through `wk_check_options`, as the exe does, with the same messages.
- `--helper-timeout=MS` (1 to 3600000) sets that wait instead of 10000 ms; Python's `windows-kill` command takes it too. Out of range, or with `-0` or `--service`, it is a usage error (exit 1).

### All the language packages: the helper timeout
- The library's `wk_set_helper_timeout`, for the whole process: Python and Rust `set_helper_timeout`, npm and Java `setHelperTimeout`, Go and .NET `SetHelperTimeout`, each in its own unit of time (npm milliseconds, the others seconds or their duration type), with the default back for null, `None` or (Go) zero. PowerShell's `Send-ProcessSignal` takes `-HelperTimeout` in seconds.

### All the language packages: processes by name, port or folder
- The library's search (`wk_open_matching`), by program name, full path, folder, command line text or listening TCP port. Each package returns the matches as processes it holds open, so a PID can't be reused before the send: Python `find` and `kill_matching`, Rust `find` and `kill_matching` with `Match`, .NET `Find` and `KillMatching` with `ProcessMatch`, Go `Find` and `KillMatching` with `Match`, Java `find` and `killMatching` with `ProcessMatch`, npm `find`, `killMatching` and `killMatchingSync`. .NET and Java can also `Kill` or `KillTree` one matched process.
- `kill_matching` and its kin are the library's `wk_send_matching`: several matches are refused unless "all" is set, as on the command line, with nothing sent, and the result's entries say which (status several-matches, 12: `SeveralMatches`, `SEVERAL_MATCHES`, `ERR_WINDOWS_KILL_SEVERAL_MATCHES`). `find` lists every match. Every package names the search's statuses: protected-match (10), ancestors-unknown (11) and several-matches (12), also in `tests/vectors/result-names.json`.
- The search's arguments are checked in each package before the library sees them. Python refuses a port outside 0 to 65535 with `ValueError`: before, `ctypes` wrapped it, so `port=2**32 + 80` searched port 80 and `port=2**32` any port. Python (`ValueError`), .NET (`ArgumentException`), Java (`IllegalArgumentException`) and PowerShell (a parameter validation error) refuse a NUL in `name`, `path`, `directory` or `command_line` (in each one's naming): C read the text only up to it, so the search matched more than asked. npm, Go and Rust refused both already. Port 0 still means any port; Python's and npm's messages now say "0 to 65535" instead of "1 to 65535".
- The search runs in the package, not in the npm or Python command: npm's command is the native one and has the options; Python's doesn't have them yet.
- .NET's `Find` checks the DLL's version, as every other call does: with another version's `windows_kill.dll` it throws the package's `InvalidOperationException` instead of `EntryPointNotFoundException` or a refused search. Python's `windows-kill` command asks Windows (`IsWow64Process`), not an environment variable, whether it is a 32-bit Python before it says to use the x64 or ARM64 one for `--env`; reads `-` (PIDs from stdin) as it comes and stops at the first bad word or past 65536 PIDs, as the exe does, instead of reading all of stdin first; and refuses an argument with a NUL in it, which only `main(argv)` from code can pass, as a usage error (exit 1) instead of a traceback.

### All the language packages: one option check, and explain refuses what the send refuses
- The command line, Rust, Go, .NET and Java check a send's options through the library's `wk_check_options` instead of their own rules (the command line keeps its messages and exit code 1). Python and npm keep their own checks, which run before the library can load and off Windows, and their tests now check them against the new `tests/vectors/options.json`, which the library's unit test runs too.
- `explain` refuses the options the matching send would refuse, wait and tree options included, in every package. Rust, Go, .NET and Java now refuse a `force_after` with SIGKILL, a wait shorter than `force_after`, and (Go, .NET, Java) the tree options, as `kill` does, with invalid-argument in the explanation's error (Rust already refused the tree options); before 4.0.0-beta.24 they ignored them. npm's `explain` takes `wait` and `forceAfter` (and `ExplainOptions` is now `KillSyncOptions`), and Python's takes `wait`, `force_after` and `trace`: checked as the send checks them, then ignored, as nothing is sent. Before, npm refused any `wait` or `forceAfter`, and Python had no such parameters.
- The command line's `--explain`, Python's `windows-kill --explain` and PowerShell's `Get-ProcessSignalExplanation` (new `-Wait` and `-ForceAfter`) take `--wait` and `--force-after`: checked as for the send (a usage error, exit 1, for what the send would refuse, such as `--force-after` with `-SIGKILL`), then not used. Before 4.0.0-beta.24 the two command lines refused them with `--explain`. `--helper-timeout` is checked too, then not used, as before. The tree options, `--service`, `--trace` and `-0` are still refused.
- Python: `kill_matching` refuses `descendants_only` and `end_batch_prompt` (`ValueError`), as the library's check does for a send that isn't a tree; before, it dropped them and signaled the matched processes themselves.

### PowerShell module
- `Send-ProcessSignal` takes `-Name`, `-Port`, `-Path`, `-Directory` or `-CommandLine` instead of `-Id`, with `-All` and `-AllowUnknownAncestors`, and returns a `WindowsKill.SearchResult` with one result per process. The command line's exit code 9 (refused, nothing sent) is an `InvalidOperation` error.

### Tests
- `tests/non-ascii`: a test VM pass on German Windows, as an account named `Jürgen`: Go, Rust and Java unpack their helpers to a `%LOCALAPPDATA%` with characters outside ASCII and outside the code page, Rust's `set_helper_dir` takes such a folder, the Python and npm packages and `windows-kill.exe` run from one, `--path=` and `--directory=` find a program there, and a non-ASCII service name is shown in the console's code page and escaped in `--json`. Run on wk-win11 (Windows 11, de-DE): all 15 cases passed.
- `tests/isolation/mxc.ps1` ran on Windows 11 26H2 with mxc 1.3.0, which it now looks for in `C:\wk\mxc`. Every method works from outside an mxc process container. Inside one, with Win32k off (mxc's default) or on, every signal reaches a process in the same container: 31 of 31 cases as predicted, with `user32.dll` loaded only for `SIGTERM`'s window close (see Library). An earlier build that imported it didn't start there.
- `tests/isolation/blocked-helper.ps1` checks that a helper a policy keeps from starting is `helper-missing` with Windows' error: 5 for an ACE that denies execute, 1260 for an AppLocker rule, 4551 for an App Control for Business (WDAC) policy. `run-vm.sh <vm> blocked-helper` applies and removes the policies with `blocked-policy.ps1`. It ran on Windows 11 26H2, with every case as predicted.
- `tests/isolation/admin-protection.ps1` ran on Windows 11 26H2 with Administrator protection on and, as the control, with classic UAC, with the same results: a caller that isn't elevated gets `permission` for every signal to an elevated target, and nothing reaches it, except `-SIGKILL --allow-terminate`, which ends it in both. An elevated caller reaches targets that aren't elevated and elevated ones. `run-vm.sh <vm> admin-protection` now uses `C:\wk\adminprot` on the VM, and `run-vm.sh` is executable again.

### Release
- Every published package now has build provenance, checked with `gh attestation verify <file> --repo ElyDotDev/windows-kill`: the PowerShell module (`windows-kill-powershell-<version>.nupkg`, also a release file and in `SHA256SUMS.txt`, uploaded to the PowerShell Gallery as is), the crate, the Maven Central jars and POM, and the Go module's zip and `.ziphash`, as well as the zips, npm package, wheels and NuGet package as before. [docs/security.md](docs/security.md#checking-a-download) says which file to check for each.

### Documentation
- The packages' registry pages link to their release's tag, not `develop`, and npm's 0.3 deprecation warnings link to its upgrade table. README lists every exit code of the command line, says what stays stable in 4.x (exit codes, options, `--json` keys), and that a search has no list of system processes; ROADMAP rules out suspend and resume, and says how a later 4.x may raise a package's minimum runtime; the Java README says Ctrl+Break makes a JVM print a thread dump; `docs/comparison.md` covers PsKill; SECURITY.md lists the official packages and how to verify a release file.

## 4.0.0-beta.23

Still a beta: details may change before 4.0.0.

### Command line
- A `SIGTERM` that worked says "Signal sent successfully (the app may still refuse).", or "Signal sent successfully." when `--wait` saw the process exit on its own (not ended by `--force-after`). It said "Request sent (the app may still refuse).", so a script looking for "success" took it for a failure. Exit codes and `--json` are unchanged.
- `--service` with `--force-after`, when the service took the stop but its process could not be ended: "Service NAME had not stopped after N ms, and its process could not be ended (win32 error E)." It said "did not answer the stop", which was wrong when the service had answered, and didn't say the error at all when it had. Python's `windows-kill` command says the same.
- `-` (PIDs from stdin) reads a PID of at most 10 digits at a time and takes at most 65536 PIDs, instead of reading all of stdin into memory first. A search text that isn't UTF-8 names its option (`Invalid text in --name (not UTF-8).`) instead of printing the text back.
- `-SIGTERM` to a window in another session fails with the new reason `other-session` (see Library), and the error says what works instead: running windows-kill in that session, `-SIGKILL --allow-terminate`, or a console signal for a console program. It suggested `--allow-thread-quit`, which doesn't reach it either. `--json` has `"reason":"other-session"`; the exit code is 6, as before. Python's `windows-kill` command says the same.
- Command line and Python's `windows-kill` command: a `--service` stop that failed after `--force-after` ended the service's process says so, in a line after the error: "Service NAME had not stopped after MS ms: its process was ended." Before, only the error was printed. Exit codes and `--json` are unchanged.
- `-h` says that `--json`'s `signal` is the signal asked for: `SIGINT`, with `"sent_break":true`, when `--break-if-ctrl-c-ignored` sent Ctrl+Break, while the text says `type: SIGBREAK`.

### npm package
- `forceAfter` off Windows ends a `ChildProcess` with its own `kill()`, which sends nothing once it has exited. It sent `SIGKILL` to the PID, which by then could be another process's.
- `stopService('')` throws `ERR_INVALID_ARG_VALUE`, as other wrong values do. It was `ERR_INVALID_ARG_TYPE`.
- The `windows-kill` command run several times in one Node.js process (as the package's command does) can no longer lose the line end after a `--json` result, if a run of a search or of `-` failed partway.
- A `method-unavailable` error's message gives the reason in the library's words (`wk_reason_string`), as the command line and the other packages do.

### Python package
- The `windows-kill` command says a failed service stop's status in the library's words, as windows-kill.exe does: "permission denied", not "permission". Its other status texts, and the reason in a `method-unavailable` error's message, now come from the library (`wk_status_string`, `wk_reason_string`) instead of a copy.

### PowerShell module
- Seconds become milliseconds as in the other packages: rounded to 6 places, then up. `-Wait 2.007` was 2008 ms; it is 2007.
- An error's exception (`Win32Exception`) has the result's Windows error as its `NativeErrorCode`, and 0 when there is none. It had whatever Windows error the thread had last. Exit code 9 has its text: "refused for safety".
- `-Id` takes any PID from 1 to 4294967295 in `Send-ProcessSignal`, `Test-Process` and `Get-ProcessSignalExplanation`, as the library and the other packages do. It refused those above 2147483647.

### Command line and packages
- Go's `Options` can ask for a wait or a force of 0, as the command line's `--wait=0` and `--force-after=0` and the other packages can: `Wait: windowskill.Immediately` only checks whether the process has exited, and `ForceAfter: windowskill.Immediately` ends it right after the signal. A zero `Wait` or `ForceAfter` is still not set; other negative times are still `InvalidArgument`.
- A status the package doesn't know (one a later library could add) is `System` in .NET (`KillStatus.System`) and Go, as in the other packages; it kept the library's number, which matched no constant. A reason Java doesn't know is still `KillReason.NONE`, and the new `reasonCode()` of `WindowsKillException` and `MethodCheck` keeps its number.
- Python's `windows-kill` command refuses an argument that isn't valid UTF-16 (exit code 1, nothing done), as `windows-kill.exe` does. Its service lines on stderr print a character the output's encoding lacks as `?`, as on stdout and as `windows-kill.exe` does; they printed a `\u` escape.
- PowerShell's `Send-ProcessSignal` warns that a process ignores Ctrl+C only when the signal was sent, as the command line does. A failed send (with `-BreakIfCtrlCIgnored` too) gave the error and a warning to add that switch.
- The help and README give every exit code of `--explain` and `-0`: both exit 7 when the process can't be opened for a reason other than access. `--explain`'s help and the README say it doesn't go with `--end-batch-prompt`, a search or `-` either. Off Windows, `wk_stop_service` is `WK_ERR_SYSTEM`, as the header now says, and Rust's `ErrorKind` docs say which calls give which there.
- Docs: npm's command refuses an argument with U+FFFD, which `windows-kill.exe` takes; `math.inf` (Python) and `Infinity` (npm) are the longest wait, about 49 days, not an unlimited one, and `force_after` and `forceAfter` take them too; the architecture page says which failures are errors and which are results in each package; `docs/signals.md` names PowerShell's `Test-Process`, C++'s `wk::process_exists`, Rust's `Signal::Close` and Java's `Signal.CLOSE`.
- Tests: the Python and npm commands run the shared scenarios and are checked against `windows-kill.exe`'s exit codes, and Python's `-l` list and copyright line against the command line's source.

### Tests
- `tests/handlers/run-vm.sh` creates its relay tasks through `relay-task.ps1`, which registers the one as the user with an S4U logon through Task Scheduler's PowerShell module instead of `schtasks /NP`, waits until the relay has started, and otherwise prints why (the task's last result). For every task it starts, a failure now shows the command's output.

### Library
- `WK_SIGKILL` (and every package's and the command line's forced end) to a process that is exiting already, and that refuses `SYNCHRONIZE`, now waits up to 1000 ms for it as for any other, and reports `WK_ERR_NO_SUCH_PROCESS` once it has exited. Without `SYNCHRONIZE` that wait failed at once, and the answer was `WK_ERR_PERMISSION`. The library now asks every 10 ms whether it has exited, by its exit code; one that exits with code 259 still reads as running.
- `wk_stop_service` with `force_after_ms`: when the service took the stop but its process could not be ended (access denied, say), `win32_error` was 0, so nothing said why. It is now the forced end's error, as it already was for a service that didn't answer the stop. A process that exits by itself just as the force comes is given the same extra second to be seen as stopped.
- The helper refuses a sixth argument for anything but kernel32's close-and-end, and a target PID of 4 or one that 4 doesn't divide. The library never sends them; this is for a helper run by hand.
- New reason `WK_REASON_OTHER_SESSION` (9): `WK_SIGTERM` found no window, and the target runs in another session than the caller (`ProcessIdToSessionId`), such as a program on the user's desktop signaled from a service, SSH or a scheduled task in session 0. Windows shows a program only its own session's windows, so none can be closed from there. It was `WK_REASON_NO_WINDOW`, which it still is when either session can't be read. It is the answer with `WK_FLAG_ALLOW_THREAD_QUIT` too, which before posted WM_QUIT across the sessions, and `wk_explain` foretells it in both cases (with that flag it answered requested, unsure). Added to the C++ wrapper (`wk::reason::other_session`) and every package: `"other-session"` (npm, Python, the command line's `--json`, so PowerShell), `Reason::OtherSession` (Rust), `KillReason.OtherSession` (.NET), `KillReason.OTHER_SESSION` (Java), `ReasonOtherSession` (Go). Code that checks for `no-window` to spot a window it couldn't close should check for both.

### Documentation
- The comments in `windows_kill.h` say which calls need `SYNCHRONIZE` on the process: `wk_send_wait` with a wait or `force_after_ms`, `wk_send_tree`, and `wk_stop_service` with `force_after_ms`. A process that refuses it gets nothing, with `WK_ERR_PERMISSION`; in a tree, such a descendant counts in `unopened`. `wk_send` and `wk_process_exists` work without it.
- [Signal from SSH, a service, a scheduled task or another session](docs/recipes.md#signal-from-ssh-a-service-a-scheduled-task-or-another-session): what reaches a program in another session, as tried on Windows 11 from SSH and from a task as SYSTEM, and [Programs in another session](docs/signals.md#programs-in-another-session).
- Python's `windows-kill` command no longer claims all of `windows-kill.exe`'s arguments: it has no searches (`--name`, `--port` and the like) or `-` yet, and refuses them.
- The one-hour limit on `--wait` and `--force-after` of the command line, Python's `windows-kill` command and PowerShell's `-Wait` and `-ForceAfter` is written next to the library's (`WK_MAX_WAIT`, about 49 days), which the other packages share. .NET's README says that its PIDs are `int`, as `Process.Id` is.
- Brought up to date: the roadmap (trace and explain shipped in every package in 4.0.0-beta.22), the comparison with killport and the migration guide (the command line finds processes by port and name, and reads PIDs from stdin), the architecture notes, the Go README's options (`EndBatchPrompt`), and the package descriptions for winget, Scoop, Conan, vcpkg and MSYS2 (the shutdown event) and Chocolatey (only a search or `-` refuses windows-kill itself and its caller; a PID given is signaled as given).
- docs/recipes.md has a recipe for stopping `scrcpy` so its recording is finished. `tests/handlers` runs it against an Android emulator inside the test VM, which `install-runtimes.ps1` installs only with `-AcceptAndroidSdkLicense`, passed by the person who accepts the Android SDK License Agreement.
- docs/signals.md says what a target in a process-isolated Windows container got from windows-kill on the host in a test on Windows Server 2025, with an image of another revision than the host's: `routine-mismatch` from the kernel32 method and the close and shutdown events, `permission` from the helper, so Ctrl+C and Ctrl+Break don't reach it, and nothing crashes; a forced end works. Run windows-kill inside the container instead.

### Tests
- `tests/isolation/container.ps1` signals a probe in a process-isolated Docker container from the host, by its PID, and from inside the container, with the same probe on the host as the control; `run-vm.sh <vm> container` runs it elevated on a test VM. `run-vm.sh` no longer stops waiting for the results as soon as it starts: its wait loop ended while `results.txt` didn't exist yet.

### Contributing
- `tests/registries/run-vm.sh` installs a published version from npm, PyPI, crates.io, NuGet, the Go module proxy, Maven Central and the PowerShell Gallery on a clean test VM, sends a real Ctrl+C with each package to a console program it starts, not elevated, in the desktop session, and checks that its handler ran. It also checks the release's build provenance offline on the files the registries served (the npm tarball, the wheel, the nupkg), the x64 zip and `SHA256SUMS.txt`.
- `tests/handlers`: `install-runtimes.ps1` puts the Visual C++ runtime (Visual Studio's own package of its redistributable files, hash-checked) next to `llama-server` and PostgreSQL, which didn't start on a VM without it. `run.ps1` no longer holds the running cases up for seconds (a probe ready for 15 seconds could miss its signal): it starts one case per round, makes PostgreSQL's data folders before any case starts, and checks that a server's port listens before it connects. It starts the scrcpy cases one at a time, with scrcpy's output in the case's `.stderr` file. The Electron probe's 15 seconds count from when it's ready.

## 4.0.0-beta.22

Still a beta: details may change before 4.0.0.

### Signal numbers: library, command line and packages
- **Breaking:** a signal's number is now Windows' own where its C runtime has one (2, 15, 21), otherwise POSIX's (9). Signals only windows-kill has take numbers from its own range, 0x100 to 0x1FF, which is reserved for them, and 1, 3 and 6 never get a meaning other than `SIGHUP`, `SIGQUIT` and `SIGABRT`. Elsewhere 21 is another signal (`SIGTTIN` on macOS and most Linux). `WK_SIGBREAK` is 21 (it was 1), the number Windows' C runtime, Node.js and Python give `SIGBREAK`. `WK_SIGCLOSE` is 0x101 (was 3) and `WK_SIGSHUTDOWN` 0x102 (was 6). `WK_SIGINT` 2, `WK_SIGKILL` 9 and `WK_SIGTERM` 15 are unchanged. The C API refuses 1, 3 and 6 with `WK_ERR_INVALID_ARGUMENT`, so a program built against an older beta's header must be rebuilt. The values are fixed for 4.x. See [Signal numbers](docs/signals.md#signal-numbers).
  - Command line, Python's `windows-kill` command and npm's: `-21` is Ctrl+Break. `-1`, `-3` and `-6` are refused (exit code 1) with what to use instead, since on Linux and macOS they are `SIGHUP`, `SIGQUIT` and `SIGABRT`: `-1` is no longer v1's Ctrl+Break, and for `-3` (a JVM's thread dump) the nearest here is Ctrl+Break. `-SIGCLOSE` and `-SIGSHUTDOWN` go by name only, and `-l` lists them without a number. Every name is unchanged.
  - Command line, Python's `windows-kill` command and npm's: `-l` goes alone. With any other argument (`-l --json`, `-l 21`) it is a usage error, exit code 1; it printed the list and ignored the rest.
  - Command line, Python's `windows-kill` command and npm's: signal names go in any case, with or without `SIG`, as POSIX `kill` takes them (`-INT`, `-int`, `-sigint`), and after `-s` (`-s INT`, `-s SIGINT`, `-s 0`). As POSIX's `-s` takes a name or 0, `-s` refuses other numbers, saying to write `-21` instead of `-s 21`; `-s 1`, `-s 3` and `-s 6` get the same hints as `-1`, `-3` and `-6`. `-s` never means anything else. What worked before works as it did.
  - Go's `SigBreak`, `SigClose` and `SigShutdown` and .NET's `Signal.Break`, `Signal.Close` and `Signal.Shutdown` have the new values: code that casts a number (`Signal(1)`, `(Signal)1`) gets an invalid-argument error. Java, Rust, npm, Python and PowerShell take names, which are unchanged; npm and Python already took 21 for `SIGBREAK`.

### Library
- The helper method's warning that another process may have got the signal (`WK_NOTE_OTHERS_MAY_HAVE_RECEIVED`, `others_may_have_received`) misses fewer processes: the helper lists the target's console every 10 ms of its 50 ms wait after the send, not only at the end, so a process that joined and was ended by that Ctrl+C is more likely seen. One that joins and exits between two looks is still missed. `docs/security.md` also says that `SIGTERM` could close another program's window if Windows reused a window's handle in between.
- The helper runs in a process group of its own. On a Windows build that doesn't export `CtrlRoutine`, the helper finds it by raising Ctrl+Break on its own console. That event now goes to the helper's group alone, so a process that attaches to that console in between doesn't get it.
- `wk_wait_options`, `wk_process_result` and `wk_tree_result` can get new fields in 4.x without breaking a program built for 4.0, as `wk_options` and `wk_result` already could. The library takes their 4.0 sizes, the new `WK_WAIT_OPTIONS_SIZE_4_0`, `WK_PROCESS_RESULT_SIZE_4_0` and `WK_TREE_RESULT_SIZE_4_0`, and a `struct_size` or `entry_size` of 0 means that size. Nothing changes for programs built today; one that indexes the array from `wk_send_tree` should set `entry_size` to `sizeof(wk_process_result)`, since 0 stays the 4.0 size when the struct grows.
- A cancel set before the call now gives the same result everywhere. `wk_send_wait`, `wk_send_wait_handle`, `wk_send_tree` and `wk_stop_service` check the arguments first, then the cancel, then the target. Before, with a cancel already set:
  - a missing or protected process, or a service that couldn't be stopped, gave its own error from a call with a wait, a tree send or a service stop. It is `WK_ERR_CANCELLED` now. The Rust package shows this too, as `ErrorKind::Cancelled`.
  - an invalid PID or signal without a wait, an invalid signal with a handle, and a `NULL` handle gave `WK_ERR_CANCELLED`. They are `WK_ERR_INVALID_ARGUMENT` now.
- `wk_stop_service` with `force_after_ms` checks once more, right before the stop, that the service has its process to itself. It read that and didn't use it.
- PID 4 (System) is refused as PID 0 is, `WK_ERR_INVALID_ARGUMENT` with nothing opened or sent, by every call that takes a PID, and a handle to it by every call that takes a handle: a send to it could only fail or do harm. The command line says so (`Invalid pid: 4`, exit code 1) and adds that `http.sys` listens on its ports as PID 4. The packages pass it to the library and report its refusal. `wk_process_exists(4)` (`-0 4`, and each package's exists check) still answers: System exists, so `WK_OK`, or `WK_ERR_PERMISSION` from an unelevated caller.
- `close_end_ms` with a signal other than `WK_SIGCLOSE` is `WK_ERR_INVALID_ARGUMENT`, and nothing is sent. It was accepted and ignored. 0 still means off, with any signal. The same goes for `close_end_ms` in C++, `CloseEndsProcess` in .NET and Go, `closeEndsProcess` in Java and `close_ends_process` in Rust; the command line and the npm, Python and PowerShell packages refused it already.
- A forced end of a tree looks for processes started after the tree was listed, and ends those it finds. After `WK_SIGKILL`, or once `force_after_ms` has ended a process, `wk_send_tree` looks for children they started meanwhile, ends those too, and repeats until it finds none. Before, they went on running, and the result could still be ok. This goes for every package and the command line, where `--force-after` says "was started during the call by one that was ended". In the results:
  - Each such process comes after the listed ones, so the process itself is no longer always the last entry. Its `method_used` is `WK_METHOD_TERMINATE`.
  - At most 127 are ended, within 5 seconds. One that is found and left running has an entry with `WK_ERR_SYSTEM`, and one that can't be opened counts in `unopened`. If the search itself fails, or a cancel comes before it could look, an entry with PID 0 says so. In each case the result isn't ok.
  - The search's time doesn't count for `WK_TREE_END_BATCH_PROMPT`: if any of the wait was left, the watch for a `cmd.exe` at its question goes on for that much longer, so the call can return that much later.
  - `SIGKILL` without a wait now takes until the ended processes have exited, at most 1 second in the usual case.
  - It can't find a process whose own parent was started during the call too and exited by itself before the search saw it. That one goes on running, and the result can be ok.
  - A plain signal, what a skipped `cmd.exe` runs next, and what the process left out by `WK_TREE_DESCENDANTS_ONLY` starts, are left alone as before.
- `wk_send_tree_handle` (C++: `wk::send_tree_handle`) is `wk_send_tree` for a process you hold a handle to. While you hold it, no other process gets its PID, so the tree is that process's, also once it has exited: the children it left running are signaled, waited for and forced as any others, and its own entry has `WK_ERR_NO_SUCH_PROCESS`. A handle that isn't a process's, lacks the access, or is the calling process's own is `WK_ERR_INVALID_ARGUMENT`, and nothing is sent.
- `WK_NOTE_GUI_PROGRAM` (`gui_program`) is set after `WK_SIGCLOSE` with `close_end_ms` (`--close-ends-process`) to a GUI program. It was missing, because the library looked at the program only after it had ended. A program that ended very fast after another console signal could lose it too.
- A tree send as a normal user could now and then report a process it couldn't open (`unopened`), and so not be ok, though every process got the signal. Windows gives the PID of a process that has exited to a new one, and an old system process whose parent had that PID was taken for the new one's child. The library now also compares the start times of processes it can't open. The same mistake could keep `WK_TREE_END_BATCH_PROMPT` from ending a `cmd.exe` that waits at its question. No wrong process was signaled.
- `wk_send_wait` without a wait looks at the cancel again right before the send, as the header says and as the other calls do. One set while it opened the process was missed, and the signal was sent.
- `WK_TREE_END_BATCH_PROMPT` without a wait: a `cmd.exe` that was ended but took more than a second to exit has `exited` -1 (not waited for), not 0 (still running). npm and Python failed with `ETIMEDOUT` for it, though no wait was asked for.
- `WK_SIGKILL` to a process that was exiting already could give `WK_ERR_PERMISSION`, since Windows refuses to end such a process with "access denied". A tree send could then fail (exit code 4 on the command line) for a process that was going away by itself. The library now gives it up to a second to finish, and reports `WK_ERR_NO_SUCH_PROCESS` as for one that has exited, which doesn't make a tree fail. After `force_after_ms`, a cancel ends that second at once. One that you may not end is still `WK_ERR_PERMISSION`, at once.
- `wk_explain` (C++: `wk::explain`) and `windows-kill --explain` say what a send would do, and send nothing: which method would go first, why the others wouldn't, whether the program ignores Ctrl+C, its architecture, and whether it is a console or a GUI program. No helper is started and no process is ended. The checks are the ones a send makes.
  - It is no promise: the process can change before the send, and some things show only from an attempt. Whether the process has a console, and who else is on it, isn't looked at, so exit code 5 is never foretold.
  - A method that only the attempt can settle is `WK_CHECK_UNSURE` ("only the attempt tells whether it works", `unsure` in the JSON): the helper method, a Ctrl or close event that a helper has to start (a 32-bit program from a 64-bit one), a window message to a program with a higher integrity level (an elevated one, say) or one that can't be read, and `WM_QUIT` to a program without a window.
  - With `--json` the line has `"sent":false`, and no `ok`. `--explain` doesn't go with `--wait`, `--force-after`, `--tree`, `--descendants-only`, `--end-batch-prompt`, `--service`, `--trace` or `-0`.
  - The language packages, and Python's `windows-kill` command, don't have it yet.
- `wk_set_trace` (C++: `wk::set_trace`) gives the lines of the debug trace to a function of yours instead of stderr, which a GUI program or a service doesn't have. Each comes as a `wk_trace_event`: the process, the signal, the method, what the attempt came to, the Win32 error, the notes, and the text stderr would get. `WK_FLAG_DEBUG_TRACE` still says which calls are traced, and without a function set nothing changes. The header says what the function may not do, and how long its context must live. In C++, an exception from it is dropped, and the send goes on. The language packages and `--trace` still write to stderr.
- `INVALID_HANDLE_VALUE` is `WK_ERR_INVALID_ARGUMENT` in every function that takes a process handle, and nothing is sent. A failed Windows call may return it, and it is also what `GetCurrentProcess()` returns, so `wk_send_handle` and `wk_send_wait_handle` signaled the calling program itself, and `wk_open_descendants_handle` listed what it had started. The same goes for C++, `KillHandle` in Go and `kill_handle` in Rust. **Breaking:** to mean your own process, pass its PID, or a handle from `OpenProcess`.
- `wk_stop_service` for a service that doesn't answer the stop (its control handler doesn't return in the time Windows gives it: 30 seconds, on some machines minutes) is `WK_REQUESTED`, with `win32_error` 1053, and the wait follows. It was `WK_ERR_SYSTEM`, as if nothing had been asked, with no wait. The same goes for a service whose process ends while it handles the stop (109). This goes for every package and the command line too, where such a stop now succeeds, or has not stopped after the wait (exit code 8), instead of failing with a system error.
  - `force_after_ms` then ends the process only if the service itself reports that it is stopping, since the stop may never have reached it. One that hangs without reporting that is left running: `forced` and `exited` are 0, and `win32_error` is still 1053 or 109. The trace has a line for it, and the command line says so. In .NET, Go, Java and Rust, whose results have no Windows error, only the trace tells why.
  - The time Windows waits for the answer comes on top of `wait_ms` and `force_after_ms`, and a cancel doesn't shorten it. The header and the READMEs say so now.
- `WK_SIGKILL` with a list of `methods` that has no `WK_METHOD_TERMINATE` gives `WK_REASON_NOT_SUPPORTED`, with or without `WK_FLAG_ALLOW_TERMINATE`. Without the flag it gave `WK_REASON_FLAG_REQUIRED`, though adding the flag didn't help. The command line and Python's `windows-kill` command follow: `-SIGKILL --method=kernel32` no longer asks for `--allow-terminate`.
- `wk_send_tree` with `entries` `NULL` fills the result with `WK_ERR_INVALID_ARGUMENT`, which it already returned. A zeroed result kept status 0, which reads as `WK_OK`.
- `wk_open_descendants` and `wk_send_tree` set `unopened` to 0 when the processes couldn't be listed. It could be a count from the unfinished listing.
- A forced end's look for later children checks the program it has opened too, so it can't end a console's host (`conhost.exe`) that got the PID of a child that had just exited.
- C++: the `wk::error` from `wk::cancel`'s constructor has the Windows error, as the C API does. It was 0.
- `wk_explain` on Windows Server 2016 knows the process's architecture (`machine`, and the `--explain` text and `--json`). It was 0 there, for every process: that build's `kernel32.dll` has no `IsWow64Process2`. The library now falls back to `IsWow64Process` and `GetNativeSystemInfo`, which is exact on x64 and x86 Windows.
- The default trace (`WK_FLAG_DEBUG_TRACE` with no `wk_set_trace` function, and the command line's `--trace`) writes each line to stderr as it happens in a MinGW-w64 build against `msvcrt.dll`. With stderr on a pipe or a file, its lines came out only every 4 KB or at exit.

### Library and command line: processes by name, port or folder
- `wk_open_matching` (C++: `wk::open_matching`) finds processes by their program's name, full path, folder (at any depth; `C:\App` doesn't take in `C:\App2`), command line text or listening TCP port, as held handles to signal with `wk_send_handle` and the like, and the command line has the same as `--name`, `--path`, `--directory`, `--command-line` and `--port`, with `--all`, and `-` for PIDs from stdin. It never returns the caller, its ancestors, PID 0 or 4: if one matches, nothing is returned, `WK_ERR_PROTECTED_MATCH` (exit code 9). A search by command line skips the caller and its ancestors instead, as the text is in their command lines (windows-kill's own, a `cmd /c` that ran it). Under Git Bash, MSYS2 and Cygwin, whose short-lived processes can hide who started the caller, a search is refused with `WK_ERR_ANCESTORS_UNKNOWN` (exit code 9) unless `WK_MATCH_ALLOW_UNKNOWN_ANCESTORS` (`--allow-unknown-ancestors`) is set. On the command line several matches are refused without `--all` (exit code 9). The language packages get it in a later release. See [By name, port or folder](README.md#by-name-port-or-folder).

### Command line
- `--tree` says "can't look for children started later, so some may still be running" when a forced end couldn't look for them, as the npm and Python packages do. It said only "system error".

### Command line, Python package and PowerShell module
- `--service=NAME --json`, in `windows-kill.exe` and in Python's `windows-kill` command, has a new field `method`, as the result of a send has: `"service"` once the stop was asked for, also when the command then failed, and `null` if nothing was asked. `Send-ServiceStop` shows it as `Method`. The other fields are unchanged.

### .NET, Java and Rust packages
- A zero `CloseEndsProcess` (`closeEndsProcess`, `close_ends_process`) is refused, and nothing is sent: `ArgumentOutOfRangeException` in .NET, `IllegalArgumentException` in Java, `ErrorKind::InvalidArgument` in Rust. It was accepted as 1 ms, so the process was ended almost at once. A positive time under 1 ms is still 1 ms. In Go, zero still means not set.

### .NET package
- `Kill` and `KillTree` with a `Process` and a token already cancelled throw `OperationCanceledException` also when the process's handle can't be opened, as they do with a process ID. They threw the handle's error. `KillTreeAsync` returns a cancelled task.
- `KillAsync` takes a `Process`, as `Kill` and `KillTreeAsync` do, and signals it through its handle.
- `Kill`, `KillTree` and their `Async` forms with a `Process` that has exited, and that .NET had no open handle to (one from `Process.GetProcessById`, say), throw `WindowsKillException` with `NoSuchProcess`, as `Kill` does with a process ID. They threw .NET's `InvalidOperationException`, which a `Process` that was never started still gives. Nothing is sent, to the children it left either: that needs a handle from before the exit. As before, .NET opens such a process by its ID, so once that ID is another process's, the signal goes to that one: read `SafeHandle` while the process runs to rule that out.
- `KillAsync` and `KillTreeAsync` with a `Process` check the options before they open its handle, as `Kill` and `KillTree` do. A wrong time (`Wait`, `ForceAfter`, `CloseEndsProcess`) throws at once, not in the task.

### .NET, Go, Java and Rust packages
- `KillTreeHandle` in Go and `kill_tree_handle` in Rust send to the tree of a process you hold a handle to.
- `KillTree(Process)` in .NET, `kill_tree_child` in Rust, `KillTreeProcess` in Go (with Go 1.26 or later) and `killTree(Process)` in Java 8 send through the handle the object holds, not by its PID. What they do with a process that has exited is the same as before, and is now documented and tested: the children it left running get the signal.

### Go, Java and Rust packages
- They refuse a `LOCALAPPDATA` that isn't an absolute path, or starts with `\\?\` or `\\.\`, before writing anything. With a relative one, their files went under the current folder, and Go and Java loaded the DLL from there. Go and Java now fail with an error that says so; in Rust the methods that need a helper report it missing, as when `LOCALAPPDATA` isn't set. Java's `-Dwindowskill.dir` follows the same rule, so a relative folder there is refused too.
- A program with `uiAccess` (an accessibility tool that can control elevated windows) no longer uses the folder in the user's profile, as an elevated one doesn't: other programs of the user could swap the files there. The same goes for a process whose rights can't be read. Give it the files as an elevated program does: next to the program in Go, with `-Dwindowskill.dir` in Java, with `set_helper_dir` in Rust.

### All the language packages
- After a service stop, the result says how it was done, and a failed one whether the stop was asked for at all: the method is there once it was, and missing if nothing was asked. It is only for results: as an option, the library or the package refuses it.
  - Go has a name for it, `MethodService`, and .NET `Methods.Service`. The value, 0x40, is the same as before.
  - **Breaking:** the method was `null` in Java and `None` in Rust. It is `Method.SERVICE` and `Method::Service` now. In Java, `KillOptions.methods(EnumSet.allOf(Method.class))` is refused with `INVALID_ARGUMENT`, since that set now has `SERVICE` in it.
  - npm's and Python's `StopServiceResult` has a `method`: `'service'`, or `null` (`None`). **Breaking:** Python code that creates a `StopServiceResult` itself must pass it, after `pid`.
- Every package can say what a send would do, and send nothing, the way `--explain` does: `explain` in npm, Python and Rust, `Explain` in Go, `ProcessKiller.Explain` in .NET, `ProcessKiller.explain` in Java, and `Get-ProcessSignalExplanation` in PowerShell. The answer has the status, method and reason the send would give, the program's architecture and kind, whether it ignores Ctrl+C, and each method's check (`not-tried`, `passed`, `unsure` or `refused`) with its reason. A send that would fail is the answer, not an error. Naming SIGKILL allows terminate, as a send does. It is the library's `wk_explain` (PowerShell runs `windows-kill.exe --explain --json`).
  - npm and Python refuse signal 0 (use `exists`) and throw `ENOTSUP` off Windows, as their other calls do. Python's `windows-kill` command takes `--explain` and `--explain --json`, with the exe's output.
- Every package can give the debug trace to a function of yours instead of stderr, for a GUI program or a service: `set_trace` in Python and Rust (Rust's `clear_trace` takes it away), `setTrace` in npm, `SetTrace` in Go, `ProcessKiller.SetTrace` in .NET and `ProcessKiller.setTrace` in Java. Each line comes as a trace event with the process, the signal, the method, what the attempt came to, the Win32 error, `othersMayHaveReceived` and `processNotEnded`, and the text stderr would get. `trace` still says which calls are traced, and without a function nothing changes. An exception or panic from the function is dropped, and the send goes on. It is the library's `wk_set_trace`.
  - .NET, Go, Java, Python and Rust run the function on the thread that sends, before the call returns; it must not call the package. npm runs it on your JavaScript thread, never on the library's: a traced call's lines come right after the call, before a Sync function returns or the promise settles, so it may call windows-kill.
  - PowerShell's `-Trace` writes each line as an information record of its own, tagged `WindowsKill.Trace`; it wrote them all as one.

### .NET, Go and npm packages
- **Breaking:** wrong arguments give their own error also when the token, context or `cancelSignal` was cancelled before the call, as in the library: the arguments are checked first, then the cancel, then the process. The answer was "cancelled" before:
  - in .NET, for the library's own rules (the methods, a `Wait` shorter than `ForceAfter`, a PID that can't be right), and in the `Async` methods for every wrong option;
  - in Go, for the library's own rules;
  - in npm, for a signal that Windows doesn't have (`EINVAL`) and a PID that isn't a multiple of 4.

### npm and Python packages
- When a forced end of a tree couldn't look for children started later (the entry with PID 0, see Library), the entry's `pid` is `0` here too, and the error, the Python command's included, says that some may still be running.
- **Breaking:** a signal that isn't supported is `invalid-argument` (`EINVAL`) also for a process object that has exited, as it is for a PID and in the library: wrong arguments first, then an abort, then the process. It was `no-such-process` (`ESRCH`). On Linux and macOS a tree send answers so too, instead of `ENOTSUP`, for a signal that Windows doesn't have, and refuses signal `0` as on Windows.
- `exists(target)`: whether a process exists, as POSIX `kill(pid, 0)` tells, as a boolean; nothing is sent. It is `kill(target, 0)` with the answer read for you, as .NET, Go, Java and Rust already have it. Signal 0 stays the check too. In Python it is not `os.kill(pid, 0)`, which on Windows sends Ctrl+C, since `signal.CTRL_C_EVENT` is 0 there.

### npm package
- The package has the `windows-kill` command: `npx windows-kill@next -SIGINT 1234`. It is `windows-kill.exe`'s command line, built into the addon, with the same options, `--json` output and exit codes, and it turns on the debug privilege as the exe does (don't run it elevated: see `docs/security.md`). On Linux and macOS it says it works on Windows only, and exits with 1. The addon grows by 38 to 44 kB per architecture, and the packed package by about 58 kB.
- **Breaking:** in an Electron app whose addon is packed inside the `.asar`, the first call fails with `ERR_WINDOWS_KILL_ADDON_IN_ASAR`, which says what to unpack; the 0.3 interface does too. Before, Electron loaded the addon from a copy in the user's temp folder, and the library ran a helper that any program of the user could have put there, with administrator rights if the app was elevated. An app that unpacks the `prebuilds` folder, as the README says, works as before, and so does one that unpacks only the `.node` file, without what needs a helper.
- **Breaking:** `kill` and `killSync` refuse `descendantsOnly: true` and `endBatchPrompt: true` (`ERR_INVALID_ARG_VALUE`), which are for trees, as the library and the other packages do. TypeScript refused them already; in JavaScript they were ignored, so `descendantsOnly` signaled the one process it was meant to spare.
- **Breaking:** `wait` with signal `0` is refused on every platform (`ERR_INVALID_ARG_VALUE`), as it was on Windows. On Linux and macOS it waited for the process to exit; to do that, poll `kill(pid, 0)`.
- `killTree` accepts `allowConsoleWide: false` and `closeEndsProcess: false`. It refused both options whatever their value.
- In TypeScript, checking `ok` narrows the `status` of a `StopServiceResult`, as it does for a `KillResult`. **Breaking:** the type is a union now, so an `interface` can't extend it.

### Python package
- `stop_service_async` is `stop_service`, awaitable, as `kill_async` is `kill`.
- The `windows-kill` command prints `--wait not applied: the signal was not sent (status …)` when a send with `--wait` or `--force-after` fails, and the exe's lines for a missing process (`Error: Pid doesn't exist.`), a refusal, a target without a console it can reach, others on its console, and a system error. `-SIGKILL` without `--allow-terminate` goes to the library as the exe's does, so `--method` and `--trace` apply; they were ignored. Its README no longer promises the exe's exact messages, and says that it doesn't turn on the debug privilege.
- **Breaking:** `wait` with signal `0` raises `ValueError` on every platform, as it did on Windows. On Linux and macOS it waited for the process to exit; to do that, poll `kill(pid, 0)`.
- The `windows-kill` command exits with 8 for a process that is still running only when `--wait` or `--force-after` asked for a wait, as `windows-kill.exe` does. With `--end-batch-prompt` and no wait, it could exit with 8 for a `cmd.exe` that it had just ended.
- **Breaking:** the fields of `KillResult`, `KillTreeEntry`, `KillTreeResult` and `StopServiceResult` go by name only, to create one or in a `match` pattern, so that a later 4.x can add fields anywhere. Reading them is unchanged.
- `windows-kill --service=NAME` prints `?` for a character that the output's encoding doesn't have. It ended with a `UnicodeEncodeError` after the stop was asked for. `--json` is unchanged.
- **Breaking:** the `windows-kill` command (and `python -m windows_kill`) works on Windows only. On Linux and macOS it prints `windows-kill: this command works on Windows only. Here, use kill.` and exits with 1, whatever the arguments, `-h` and `--version` too. It sent signals there through `os.kill`. `kill()`, `kill_tree()`, `kill_async()` and the rest of the package are unchanged: use `kill()` there.

### Java package
- `waitFor` and `forceAfter` take up to 4294967294 ms, about 49 days, as the library does. More than an hour was refused.
- **Breaking:** `killAsync`, `killTreeAsync` and `stopServiceAsync` throw wrong arguments (a PID of 0, an empty service name, a negative time, `null`) from the call itself, with the same exceptions as `kill`, `killTree` and `stopService`. They completed the future with them, so a caller who didn't look at it never saw the mistake. A `WindowsKillException` still completes the future: no such process, permission denied, and what the library refuses, such as a `forceAfter` longer than the `waitFor`.

### PowerShell module
- `Send-ProcessSignal` has `-Method`, the delivery methods to allow. Where security software blocks the usual one, `-Method helper` sends Ctrl+C and Ctrl+Break without it.
- `Send-ProcessSignal` and `Send-ServiceStop` have `-Trace`, which shows each delivery attempt: on the information stream, or in the error's message when the command fails. **Breaking:** `-T` and `-Tr` no longer stand for `-Tree`, since they could mean `-Trace` too.
- `-ForceAfter 0` ends a process, or a service's process, that is still running right after the signal or the stop. It was refused.

### Documentation
- docs/recipes.md said that only a job object can reach the children of a wrapper that has exited. A tree send reaches them too while you still hold the wrapper's handle: there is a recipe for it.
- The README says that Windows Server 2016 stays supported for all of 4.x. It and the npm README say that a later 4.x may drop a Node.js version whose support has ended.
- The npm README had the limits of an x64 Node.js on ARM64 Windows the wrong way round: the helper method is the only one that reaches a native ARM64 console program, for Ctrl+C and Ctrl+Break. It also lists the errors of an install whose addon can't be used.
- The npm README and the notes for ctrlc-windows users say that the npm package has no install script, so npm 12, which blocks those by default, has nothing to block.
- docs/comparison.md covers winp, swift-subprocess, send_ctrlc and killport, and the problems reported with scripting `taskkill`: the WMI load of `/T`, Git Bash rewriting `/PID`, and translated output.
- docs/comparison.md has timings of taskkill, `Stop-Process` and windows-kill ending one process and trees of 4 to 31, measured on GitHub's Windows Server 2025 runner with the new scripts/bench/taskkill.ps1, and their limits. On a console program with no window, `taskkill /PID` reported success and the program went on running.
- The README, docs/recipes.md and the packages' READMEs say what a tree send misses under Git Bash, MSYS2 or Cygwin: an MSYS program that bash started (`sh`, a script, npm's `npm`) and everything under it, since its Windows parent has exited. docs/recipes.md says what to do instead, and a test in CI checks it.
- The notes for ctrlc-windows users say how the npm package does with two of ctrlc-windows' open bugs: its helper runs in a packaged Electron app, with the prebuilds unpacked, and no console window flashes.
- The README says what runs in a Nano Server container: the x64 command line sends Ctrl+C and Ctrl+Break there (tested on ltsc2022 and ltsc2025), and 32-bit builds don't start, since Nano Server has no WoW64.
- Headings with the words people search for: taskkill's "This process can only be terminated forcefully (with /F option)" and Python's `send_signal(CTRL_C_EVENT)` taking down the parent in docs/comparison.md, "Terminate batch job (Y/N)?" in the README, and sending Ctrl+C to another process in the PowerShell README.
- More search words in the packages' keywords and tags: sigterm, taskkill, terminate and graceful where they fit, and tree-kill, child-process and subprocess in npm and Python. The Rust crate, which may have five, now has ctrl-c, signal, kill, sigterm and graceful-shutdown.
- New page, docs/stoppable-programs.md: how to make a program stop cleanly on Windows on Ctrl+C, Ctrl+Break, the close and shutdown events and `WM_CLOSE`, with a handler and its traps for C and C++, .NET, Go, Java, Node.js, Python, Rust and PowerShell.
- New recipes in docs/recipes.md: interrupt a command in a PowerShell or Python session and keep the session; stop a program behind a launcher (a venv's `python.exe`, a PyInstaller one-file program); test what a program does at shutdown with `SIGSHUTDOWN`; stop a Playwright web server so its shutdown runs; stop a Windows container's app with a preStop hook. `tests/handlers` runs the first three.
- New Agent Skill for AI coding agents, skills/stopping-windows-processes: how to stop a process on Windows safely with windows-kill. It picks the process the agent started, never one found by name, nor the agent itself or its parents, asks with Ctrl+C or a window close before it forces, and reads the exit code or `--json`. It isn't one of the repository's own contributor skills in `.claude/skills/`.
- docs/recipes.md has recipes for game servers (and ones built as GUI programs, which need a console), programs with no window, PostgreSQL, `llama-server`, kiosk restarts, a Windows service's child processes, scheduled tasks (Task Scheduler's End skips a script's `finally`), asyncio and Node.js worker threads, and `q` on ffmpeg's stdin. Each was tried on a Windows runner.
- docs/security.md and the packages' READMEs say that a wait, a forced end and a tree send need `SYNCHRONIZE` on the process: a process that refuses it gets nothing, with `permission` (exit code 4), and in a tree such a descendant is counted in `unopened`. A plain send, `-0` and `--explain` work without it, and the elevated command line, which turns on the debug privilege, is never refused this way. Seen on Windows 11 and Windows Server 2025.

### Build
- The same commit builds the same files. MSVC's Release builds use `/Brepro`, so the native files no longer hold the build time, nor do the npm package and the wheels that carry them, and the release zips give every entry the commit's time, or `SOURCE_DATE_EPOCH`. A build in another folder still differs in a few bytes.

### Contributing
- Without `WK_SCENARIO_TARGETS`, the shared scenarios of the .NET and Rust packages passed without sending anything. They now show as skipped (.NET) or ignored (Rust: `cargo test -- --include-ignored` runs them), and fail in CI's Windows jobs. CI also runs the npm and Python packages' scenarios on ARM64, native and emulated x64. The Go and Java tests of the unpacked files check every file the package carries, and the `stress` test runs alone, with the `integration` label.
- CI runs the .NET package's tests on .NET 10 too, on x64 and ARM64. The package still targets .NET 8.
- `scripts/run-vm-tests.sh` fails a VM unless its scheduled task is confirmed deleted, before the run and after it; it only said so, or nothing. Two branches no longer share a folder on the VMs (`feat/x` and `feat-x` did): it is `C:\wk\<branch>-<hash>`. The folders with the old names stay there unused.
- `tests/handlers/run-vm.sh` exits with 1 when a recipe failed, a case didn't finish, no case was picked, or its task couldn't be deleted. It exited with 0.
- `tests/handlers` runs the new recipes against real programs: Luanti, PostgreSQL, `llama-server` with a small model, a scheduled task, a service of its own (elevated only) and a venv (when one is made by hand). `install-runtimes.ps1` downloads the first three.
- `tests/handlers` sends signals to a console program and a window in the desktop session from session 0 too: over SSH, and from scheduled tasks as SYSTEM and as the user. A recipe that fails shows what its program wrote to stderr.
- `cli_single` tests the command line's answer when `--close-ends-process` can't end the process: exit code 8 while it runs, 0 once it has exited.
- `tests/sync_experiment.ps1` records what each call does with a process that may be queried but not waited on (it refuses `SYNCHRONIZE`), or that refuses another access right, by a caller with and without the debug privilege. Its target is the new test program `wk_sync_target`, and `tests/sync_experiment_vm.sh` runs it on a test VM, limited and elevated. Run by hand: see CONTRIBUTING.md.
- With `WK_SCENARIOS_REQUIRED` set, the shared scenarios of the Go, Java, npm, Python and PowerShell packages fail without `WK_SCENARIO_TARGETS`, as the .NET ones do. CI and the release set it in every job that has the targets. `api_args_fuzz` also covers `wk_send_tree`, `wk_send_tree_handle` and `wk_stop_service`.
- The SonarQube Cloud jobs sign in with the job's GitHub OIDC token (secretless analysis) instead of the `SONAR_TOKEN` secret. A fork's pull request still isn't analyzed (GitHub gives it no OIDC token), nor is a Dependabot pull request.
- `scripts/check-samples.py` compiles, type-checks or parses the code samples of the READMEs, docs/recipes.md and docs/migration-from-v1.md, so one that uses a renamed or removed option fails. `scripts/check.sh` runs each language's, and CI all of them.
- `CONTRIBUTING.md` says that the MinGW-w64 build fails in a folder with an apostrophe in its path.
- The npm package's weekly mutation testing runs on Windows too, with the tests that send. A guard lets a changed send through only to a PID that the tests started or that no process has. On Windows it runs only in CI, as a PID can be another process's once the test's own has exited. New tests cover what it showed untested in loading the addon and in the 0.3 interface.
- The Java package's cancel test passed also when the cancel never reached the library: it stopped looking long before `forceAfter` was over. It now looks until after that.
- The tests' cleanup no longer ends a process by a saved PID, which Windows may have given to another program by then. The native tests use a job object, and the npm and Python tests the process's own object or a handle. Where npm's have only a PID, they check first that the process started before the test was told it.
- CI has one check that says whether all of its jobs passed, `CI result`. A new or renamed job fails it until it is in that job's list (`scripts/ci-result.py`).
- The npm and Python tests on macOS are a workflow of their own, once a week. Often no macOS runner came, and CI was then red though every job that ran had passed. Every pull request still checks the Python package's types for macOS.
- `scripts/check-commit-msg.sh` doesn't count the ` (#123)` that GitHub adds to the title of a squash merge, so a title of 100 characters still passes after the merge.
- CI's MSVC build no longer runs the tests itself. They are two jobs of their own, x64 and x86, on the files it built, so the packages' jobs start as soon as it has built. The integration tests had grown to over 6 minutes.
- CI fails if the Rust crate lacks the C library's files. The check was there, but it could never fail.
- When the library's tests fail in CI, or a job reaches its time limit, the run keeps every test's output and files as an artifact. Every job outside the release has a time limit; GitHub's own is 6 hours.
- A pull request that changes only docs runs only the CI jobs that read them. The MSYS2, vcpkg, Conan, Chocolatey, Scoop and winget packages are tested when the recipes, `CMakeLists.txt`, `cmake/`, `include/` or `resources/` change, and on every push to `develop`.
- All of CI runs each night on the branch in work, and a pull request leaves out the jobs that repeat the same tests on one more version. The nightly run has AddressSanitizer, which was weekly, and longer fuzzing. CONTRIBUTING.md says what runs when.
- CI tests three more versions: the Rust crate on `x86_64-pc-windows-gnu` (nightly), the Go module on Go 1.21, the oldest that `go.mod` allows, and the Java package on Java 25.
- With `WK_HELPER_X86` set, building only the command line (`--target wk-cli`) also copies the 32-bit helper next to it. Only a build of the library did.
- A release starts only when all of CI has passed on its commit, and waits for a run that is still going. Before anything is published, every package is tested on ARM64 as shipped; before, only the zip, the npm package and the wheel were. Its jobs have time limits too.
- The tool that builds the Python wheels is checked by its hash (`hatchling`, and what it needs), like CI's other Python tools. Before, the release downloaded it by its version only.
- The packages' tests on Windows wait until a program they started is ready, not a fixed time that a slow machine can outlast. For `ping` that is its first reply: it prints its header before it sets its Ctrl handler. A Rust or .NET test that fails no longer leaves its processes running.
- CI runs Application Verifier once a week, with the mutation tests: every test of the x64 and x86 builds, with its handle, heap, lock, memory, TLS, exception, thread-pool, leak and SRW lock checks on each program they start, both helpers and the command line among them. It fails on a crash or a stop that isn't a known one, and keeps the logs, dumps and PDBs when it fails.
- `tests/isolation` prepares two VM runs that haven't happened yet: a target inside a microsoft/mxc process container (an AppContainer agent sandbox), signaled from outside it and from inside it, and an elevated target under Administrator protection, signaled by a caller that isn't elevated (and the other way round). Its README has the prediction for each case, from the documentation and the source.

## 4.0.0-beta.21

Still a beta: details may change before 4.0.0.

### Library
- `wk_stop_service` cancelled just after the service stopped could still say it hadn't (`exited` 0): the wait ended without another look. It now reads the service's state once more after a cancel, which fixes the packages that can cancel a stop too.

### npm and Python packages
- `SIGCLOSE` with `closeEndsProcess` (`close_ends_process`) and a wait: when the process couldn't be ended but then exited within the wait, `kill` failed with `ETIMEDOUT`, and the Python package's command exited with 8 and said "still running". It is now a success.

### npm package
- On Linux and macOS, `wait` and `forceAfter` took any target with a `once` method for a `ChildProcess`: one without an `exitCode` was reported as exited at once, and `forceAfter` never ended it. Its PID is now polled.
- The 0.3 interface throws 0.3's errors for a negative PID (`windows-kill ESRCH`) and for 0 (`windows-kill ESYS`) with `'SIGINT'` or `'SIGBREAK'` again. It threw a `RangeError`.

### Command line
- `-SIGCLOSE` with `--close-ends-process` and `--wait`: when the process couldn't be ended but then exited within the wait, `windows-kill.exe` printed "Error: the process is still running and could not be ended" before "Process N has exited". It no longer prints the error. The exit code, 0, and `--json` are unchanged.
- `windows-kill.exe` turns on the debug privilege (`SeDebugPrivilege`) at the start, if its user has it, as v1 did after a refusal. An elevated administrator then reaches another account's process or a service's where Windows answered "Not enough permission". For anyone else nothing changes. The PowerShell module runs `windows-kill.exe`, so it does this too; the library and the other packages, the Python command included, never change their caller's rights. From an elevated prompt a mistyped PID can now reach a system process: see docs/security.md.

### Go, .NET, Rust and Java packages
- Their errors keep the rest of the library's result, as C++, Python, npm and PowerShell do: `Error.Result` in Go, `WindowsKillException.Result` in .NET, `Error::result` in Rust, `WindowsKillException.result()` in Java. It tells which method's outcome is unknown when a system error may have come after the signal was sent (sending again could signal the process twice), whether a service's process was already ended, and whether the process ignores Ctrl+C.

### Rust package
- With MSVC, the C++ library in the crate is compiled with `/EHsc`, as the DLL is. Without it, running out of memory could leak a handle.

### Conan package
- The static library's package names `user32` and `advapi32`, the Windows libraries it calls, so a program that uses it links them. Before, that relied on the toolchain's default libraries, and could fail with "unresolved external symbol" without them.

### Documentation
- The migration guide recommends `--tree` for a wrapper such as `npm run`. It said `--allow-console-wide`, which changes nothing for most targets.
- It also lists what changed in the command line's text and PID check and in the library's signal numbers, says that a send no longer waits for the target's handler (`--wait` waits for the program to exit), and has notes for users of ctrlc-windows and dotnet-stop.
- The roadmap plans the work it had under 4.0.x, 4.1 and 4.2 for 4.0.0. Only the package managers (Chocolatey, Scoop, winget, vcpkg, Conan Center, MSYS2) come after it.
- docs/comparison.md describes the published dotnet-stop, 2.1.0, which tries Ctrl+C first and has no `--kill`.
- docs/security.md said that windows-kill never works around a refusal. It now says what happens: when Windows refuses one delivery method, the next one the caller allowed may be tried, with the caller's own rights, and the refusal is reported if none works. The README says the same.
- docs/signals.md has what Node.js, Rust (tokio, ctrlc) and Electron programs do on each signal, now tested on Windows 11, and the .NET 10 `CancelKeyPress` and `PosixSignalRegistration` results. It corrects Python, whose `SIGBREAK` handler does run on `SIGSHUTDOWN`, and says that `--close-ends-process` ends a Python or Java program before its cleanup runs.
- The READMEs said that a console signal runs Electron's own signal handlers. Electron 45 ran none of them: Windows ended it at once. `SIGTERM` closes its windows.
- docs/recipes.md: `node --watch` can end its program before it has saved, and a WinForms app closed by `SIGTERM` sees `CloseReason.TaskManagerClosing`, not `UserClosing`.
- docs/signals.md said that `SIGTERM` to a console program goes through its console window. It starts the close event in that program alone, as `SIGCLOSE` does.
- Java README: an elevated program must also keep JNA's own DLL out of the user's temp folder, with `jna.boot.library.path` and `jna.nounpack=true`, and where to get that DLL.
- READMEs: the Python one lists `ctrl_c_exit_code` and `end_batch_prompt`, the Java one `Signal.SHUTDOWN` and `endBatchPrompt`, and the PowerShell one the one-hour limit of `-Wait` and `-ForceAfter`.
- The migration guide and the npm README say that v1 and 0.3 turned on the debug privilege after a refusal, and that a program using the 4.0 library or a package must turn it on itself.

### Contributing
- `AGENTS.md` says how to work on several branches at once: one worktree per task, which work can't overlap, and how to update a branch.
- `scripts/run-vm-tests.sh` gives each branch its own folder on the VMs (`C:\wk\<branch>`), emptied before a run, so no test of an older build runs. A second run waits for the first instead of ending it, and a worktree uses the main checkout's `vm-hosts.txt`.
- `WK_VMS=wk-win11 scripts/run-vm-tests.sh …` runs only the VMs it names. A name that isn't in `vm-hosts.txt` is an error before anything is sent, and the overview names the VMs left out. Without it, every VM runs, as before.
- `scripts/run-vm-tests.ps1` checks the exit code of the command line's usage errors too, as CTest does, lists only the checks that a test really skipped, and runs more of CTest's tests (`abi`, `c_header`, `stress`, and the command line's answers for a process or service that doesn't exist). Its description names those it leaves out.
- `scripts/run-vm-tests.sh` deletes its scheduled task from the VMs at the end, and a task that an interrupted run leaves never starts by itself. It could at 23:59.
- CI installs only the MinGW-w64 variant it uses, about half the download, with a time limit and one retry.
- A release waits up to 2 hours for Maven Central to publish the Java package. It gave up after 30 minutes, and the job failed although the package was published.
- CI tests the .NET package in a 32-bit process too, and fails if the process wasn't 32-bit.
- The npm package's Windows job no longer fails now and then with "coverage file is empty" though every test passed. The processes that the tests signal still wrote coverage, and one could end while writing it.
- `tests/handlers` has a small program per runtime (Python, .NET, Go, Java, PowerShell, Node.js, Rust, Electron) and a script that sends each one every signal on a test VM, and runs the recipes of docs/recipes.md as written there. It's run by hand, not in CI.

## 4.0.0-beta.20

Still a beta: details may change before 4.0.0.

**Why beta.9 to beta.19 were not published:** we said that releases from beta.9 on would be code-signed. Signing through SignPath isn't ready yet, so we couldn't keep that promise and didn't publish those betas. We no longer hold releases back for it: this one isn't signed, and it includes everything from the betas in between. We'll say so when a release is signed.

### Library
- When the direct thread was refused access to the target and the helper tried next was missing, the result was `WK_ERR_METHOD_UNAVAILABLE` with `helper-missing`, which hid the permission problem. It is now `WK_ERR_PERMISSION` with `win32_error` 5.
- Breaking: a `wk_cancel` set before the signal is sent now stops the send. `wk_send_wait`, `wk_send_wait_handle`, `wk_send_tree` and `wk_stop_service` return the new `WK_ERR_CANCELLED` (9), with nothing sent; before, they sent the signal and only skipped the wait. A tree is checked once, before its first send: a cancel after that ends the wait, not the remaining sends. In C++ it is `wk::status::cancelled`, in Rust `ErrorKind::Cancelled`. The other packages already sent nothing for a call cancelled before it began; now they also send nothing when the cancel comes after the call began but before its signal is sent.

### Times in Rust, Go and .NET
- A wait, force-after or close time rounds up to whole milliseconds, as in Java, Python and PowerShell. Before, these three rounded down, so 1.999 ms became 1 ms and anything under 1 ms became 0: a `ForceAfter` of 500 µs ended the process at once.

### .NET package
- `Kill(Process, …)`, `KillTree(Process, …)` and `KillTreeAsync(Process, …)` on a process this one didn't start throw `WindowsKillException` with `KillStatus.Permission` when it refuses .NET's full-access open, not .NET's `Win32Exception`.

### npm package
- The addon (`windows_kill.node`) gets the same MSVC hardening as the library, the helpers and `windows-kill.exe`: Control Flow Guard, CET shadow stacks (x86 and x64), and imports from System32 only.
- `stopService` and `stopServiceSync` give `exited: undefined` when there was no wait, as `kill` does. It was `null`.
- The `AbortError` of a call aborted with `cancelSignal` has a `result`: what the call would have given with `reject: false`, or `undefined` when the abort kept it from sending.

### Command line
- An unknown option such as `--foo`, or one given its value without `=` (`--wait 100`), said "Signal type --foo not supported". It now says "Unknown option --foo" and that a value goes after `=`, in `windows-kill.exe` and the Python package's command. The exit code is unchanged.
- `--method=helper,` (a trailing comma) is refused, as an empty name between commas already was. The Python package's command already refused it.
- `--descendants-only` on a PID that doesn't exist said "has no child processes"; it now says "has no child processes, or doesn't exist", as the npm and Python packages do: the library reports both the same way. The exit code and `--json` are unchanged.

### PowerShell module
- `Send-ProcessSignal -Id` takes 1 and up, as `Test-Process` does. A negative ID reached the command line as a signal flag (`-2` is `-SIGINT`), which gave a confusing "Only one signal type can be given".
- Breaking: `-CloseEndsProcess` takes the seconds to wait for the close handler, as the other packages take a time (`-CloseEndsProcess 5` is what a real console close gives). It was a switch that always waited 5 seconds, so a bare `-CloseEndsProcess` is now an error.

### Documentation
- docs/architecture.md: the tree walk's second snapshot, which drops a reused PID, and the test files as they are. SECURITY.md names every package.

### Contributing
- Dependabot opens one weekly pull request for every ecosystem's updates, not one each.
- `scripts/check.sh` refuses to run on Windows, where it would run the tests that signal real processes. `AGENTS.md` says that it needs no approval elsewhere: its tests signal only processes they start.
- The release workflow no longer waits for code signing: a real release goes out unsigned unless the repository variable `SIGNPATH_SIGN_RELEASES` is `true`. Dry runs are still signed with the test certificate.
- Signing covers the NuGet package's `WindowsKill.dll` too. It now has the product name `windows-kill` and exactly the release's version (no commit hash after it), which SignPath requires.
- The `sibling_break_all` and `sibling_break_group` tests fail on a wrong result: only the target gets Ctrl+Break in its own group, both get it by group 0. They passed whatever happened.
- The helper-folder fuzz target checks that `\\?\` and `\\.\` device paths are never accepted.
- Eight more test programs build with the project's warnings (errors in CI).
- CI builds the Rust crate with its `rust-version`, 1.74, too.
- Guidance for AI coding agents: `AGENTS.md` (which `CLAUDE.md` imports), rules for the native code and the bindings, and skills for Windows signaling, API and ABI changes, binding impact, Windows test debugging and the VM tests (`.claude/`). Shared Claude Code settings (`.claude/settings.json`) ask before VM runs, `ctest` and commands that signal or end processes, ask before edits to `.signpath/`, `scripts/signing.ps1` and the release workflow, ask before pushes that delete a remote branch, refuse force and mirror pushes (`+` refspecs included, in Bash and PowerShell, with or without git options such as `-C` before `push`), and allow `scripts/check.sh` and `scripts/format.sh`.

## 4.0.0-beta.19

Still a beta: details may change before 4.0.0.

### Documentation
- README: which architecture mixes get the direct thread (the same architecture, or x64 to 32-bit) and what the others lose: the close and shutdown events, `SIGTERM` to console programs, and Ctrl+C-ignored detection.
- Which handler each signal reaches: programs without a console (Windows 11 24H2's `consoleAllocationPolicy`, used by PowerShell 7) still get every signal; only `--method=helper` can't reach them. Tested on Server 2025.
- Recipes: stopping an MCP server (or any stdio child) in the order the MCP specification gives, with the tree send as the last step.
- The alternatives: .NET 11's `Process.Signal` and Go's `Process.Signal` (only a kill on Windows), CliWrap, dotnet-stop and process-terminator.
- New: the architecture (docs/architecture.md), security (docs/security.md: what to expect, the threat model and why the design meets it), and the roadmap (ROADMAP.md). The code of conduct moved from CONTRIBUTING.md to CODE_OF_CONDUCT.md.

## 4.0.0-beta.18

Still a beta: details may change before 4.0.0.

### Fixed
- NuGet: `windows_kill.dll` is looked for only in the package's folders, the app's folder and System32. Before, if none had it, Windows' default search went on to the current folder and PATH, where another program could have put one.
- Python: a time too large for milliseconds (`wait=1e306`, say) is a `ValueError`, as the README says, not an `OverflowError`.

### Tests
- Coverage counts branches wherever the tool can: C (gcovr, without the branches the compiler adds for exceptions), npm, Python (now `branch = true`), .NET and Java (JaCoCo, new); Rust, Go and the PowerShell module (Pester, new) by line. The 32-bit MinGW build uploads its coverage too, so a 32-bit caller's paths count.
- npm: the processes the tests signal or end start without `NODE_V8_COVERAGE`, so one ended while writing its coverage can't fail a run in which every test passed.
- New tests for the input checks of the wait, tree, service and handle calls; command-line usage errors and `--service` against real test services; SIGTERM to an app whose only visible window is an owned dialog; and each package's option, error and off-Windows wait paths.
- The 4.x ABI is frozen in a test: every struct's size and field offsets, every constant, and every export's name.
- Leaks and threads: thousands of calls to every function leave the handle, thread and memory counts where they were; 16 threads sending, waiting and cancelling at once all get a right answer.
- Property tests with Hypothesis (Python) and fast-check (npm) for times, waits, signals and method lists; Hypothesis found the `OverflowError` above. The C API's argument rules are fuzzed against the header's statement of them, and a helper planted in the current folder or on PATH is shown never to run.
- Weekly mutation testing (Stryker for npm, Stryker.NET, PIT for Java, cargo-mutants for Rust) and a link check of the docs (lychee), weekly and on pull requests that change them.
- Shared scenarios (`tests/vectors/scenarios.json`): 15 real sends (each signal, waits, Ctrl+C ignored, the Ctrl+Break fallback, force, a gone process, helper only, trees, exists) that the CLI and every package run through their own API, against one test program started in a console of its own, so each package must give the same result.
- Coverage is now a gate: a pull request fails below 80% overall or below 80% of its own changed lines (it was 75% before this release).

## 4.0.0-beta.17

Still a beta: details may change before 4.0.0.

### Waiting for a process that is gone
- `wk_send_wait`, `wk_send_tree` and a forced `wk_stop_service` report a PID that doesn't exist as `WK_ERR_NO_SUCH_PROCESS` with `win32_error` 0, as `wk_send` does. Before, they gave 87 (`ERROR_INVALID_PARAMETER`), so the same answer looked different with a wait.

### Command line
- `windows-kill.exe` takes a PID of digits only, as Python's `windows-kill` does. Before, it also took leading spaces and a `+`, and wrapped a large negative number: `" -18446744073709550616"` became PID 1000.
- `python -m windows_kill -h` prints the same help as `windows-kill.exe -h`: it had a shorter `--method` and `--allow-terminate`, and two options in another place. A test now compares the two help texts and their usage errors.

### Docs
- The migration guide lists the options added since beta.10, every `--tree` exit code and what exit 0 leaves out, the limits of `--force-after` and `--end-batch-prompt`, and npm's upgrade from 0.3.

### Release
- Every workflow job checks out the repository without keeping its token in `.git/config`, where any later step (a Maven plugin, a package's build script) could read it. Only the Go module job, which pushes its tag, keeps it there. The package jobs that call `gh` still pass the token to their steps, as `GH_TOKEN`.
- The release workflow's Node.js setup never restores a cache, which another branch could have written.
- [zizmor](https://docs.zizmor.sh) lints the workflows on every change, with its findings in code scanning.
- [Harden-Runner](https://github.com/step-security/harden-runner) records every job's outbound network calls (audit mode: nothing is blocked yet).
- The C, Python and npm tests send their results to [Codecov Test Analytics](https://docs.codecov.com/docs/test-analytics), which tracks failed, flaky and slow tests across runs. Rust, Go and .NET would each need an extra tool to write JUnit results, so they don't yet.

## 4.0.0-beta.16

Still a beta: details may change before 4.0.0.

### Breaking: one name for a tree without its root
- Signalling a process's descendants alone is `descendantsOnly` everywhere, as in Rust, .NET, Go, Java and C already: npm `{ descendantsOnly: true }` (was `includeRoot: false`), Python `descendants_only=True` (was `include_root=False`), PowerShell `-DescendantsOnly` (was `-ChildrenOnly`), and both command lines `--descendants-only` (was `--children`). npm throws `ERR_INVALID_ARG_VALUE` for `includeRoot`, which it would otherwise ignore and so signal the root, until 5.0.0; the others reject the old name as unknown.

### Breaking: the command line's --break-if-ctrl-c-ignored
- Both command lines (`windows-kill.exe` and Python's `windows-kill`) spell `--break-if-ignored` out as `--break-if-ctrl-c-ignored`, as the C flag and every package name it (`WK_FLAG_BREAK_IF_CTRL_C_IGNORED`, `breakIfCtrlCIgnored`, `BreakIfCtrlCIgnored`). The old name is refused as an unknown option. PowerShell's `-BreakIfCtrlCIgnored` passes the new one.

### Breaking: one name for each result type
- Every package names its results as npm and Python do: `KillResult` (one process, and a stopped service), `KillTreeResult` (a tree) and `KillTreeEntry` (one process of a tree).
  - .NET and Java: `KillOutcome`, `TreeOutcome` and `TreeProcess` are renamed; a tree entry's `Outcome` / `outcome()` is `Result` / `result()`.
  - Rust and Go: `Outcome`, `Tree` and `TreeProcess` are renamed; Go's `KillTreeEntry.Outcome` field is `Result`, as Rust's `result`.
  - Python: `ServiceStopResult` is `StopServiceResult`, as in npm.
  - PowerShell: the result objects' type names are `WindowsKill.KillResult`, `WindowsKill.KillTreeResult` and `WindowsKill.StopServiceResult`.

### Breaking: .NET KillTree throws when not every process was signaled
- `KillTree` (and `KillTreeAsync`) throws `KillTreeException` when the tree was listed but a process in it couldn't be signaled or opened, as .NET's own `Process.Kill(entireProcessTree: true)` throws when not every process could be ended. It is an `AggregateException` with each failed process's `WindowsKillException`, and `Result` has the whole tree's outcome. Processes that couldn't be opened add one `Permission` exception with the root's ID; how many is `Result.Unopened`. Before, it returned with `Ok` false. A process that exited before its turn still counts as done, and one still running after the wait is still no error. The other packages are unchanged.

### Java options from a variable
- Each on/off `KillOptions` method (`allowConsoleWide`, `allowEndSession`, `allowThreadQuit`, `breakIfCtrlCIgnored`, `trace`, `descendantsOnly`, `endBatchPrompt`, `ctrlCExitCode`) also takes a boolean, so `.trace(verbose)` works as Rust's `.trace(verbose)` does. The form without one still means `true`.

### A tree from a process you started
- .NET `KillTree(Process, ...)` and `KillTreeAsync(Process, ...)`, Rust `kill_tree_child(&Child, ...)` and Go `KillTreeProcess(ctx, *os.Process, ...)` take the process object, as npm, Python and Java already did. These three keep its handle open for the whole call, so its PID can't go to another process meanwhile, as long as the caller doesn't dispose, wait for or release it during the call. npm, Python and Java still pass its PID: a process that exits during the call could have its PID reused before the library opens it. .NET refuses a process on another machine; Go refuses one that no longer holds its handle (waited for, or released).

### Whether a process exists
- New `wk_process_exists(pid, &result)`: POSIX `kill(pid, 0)` for Windows; nothing is sent. `WK_OK` if it runs, `WK_ERR_NO_SUCH_PROCESS` if not (or it has exited), `WK_ERR_PERMISSION` if it exists but can't be opened, `WK_ERR_INVALID_ARGUMENT` for a PID with its low bits set. C++ `wk::process_exists` (and `try_process_exists`).
- Every package has it: `windows-kill -0 PID` (exit 0, 3 if not, 4 if it can't be opened; `--json` too), Rust `exists(pid)`, .NET `ProcessKiller.Exists(pid)`, Go `Exists(pid)`, Java `ProcessKiller.exists(pid)` and PowerShell `Test-Process -Id`, which are true also for a process that can't be opened. npm `kill(pid, 0)` and Python `kill(pid, 0)` call it on Windows, so the answer is the library's in every package.

### Console signals to a GUI program
- New note `WK_NOTE_GUI_PROGRAM` (`gui_program`, `guiProgram`, `GuiProgram`, `GUIProgram`, and `"gui_program"` in `--json`): a console signal (Ctrl+C, Ctrl+Break, close, shutdown) went to a GUI program, through either console method. Such a program runs its own Ctrl handler if it set one up (Electron, Node.js and Python signal handlers do), and exits as it chooses; without one, Windows ends it at once (exit code 0xC000013A), with no WM_CLOSE and no chance to save. The command line says so. `SIGTERM` asks a GUI program to close instead. Nothing changes in what is sent. A 32-bit caller can't reach a 64-bit GUI program that has no console (the helper has none to attach to, and the kernel32 method can't cross architectures): the result is `not-attached`, and nothing is sent. One that opened a console of its own is reached through the helper, for Ctrl+C and Ctrl+Break only: a close or shutdown is `method-unavailable`.

### Helpers that can't start
- A helper that can't start is reason `helper-missing` whatever the cause, with the launch error in `win32_error`: a bad `wk_set_helper_dir` folder (3), a damaged file (193), a block by AppLocker or Software Restriction Policies (1260) or WDAC (4551), or ACCESS_DENIED (5). Before, only "file not found" was; the rest came back as `not-supported`, and ACCESS_DENIED as `permission`, which blamed the target.

### Stopping a service
- A wait whose service status can no longer be read ends there with `WK_ERR_SYSTEM` (a system error in every package, exit code 7 from the command lines) and the error in `win32_error`, and nothing is forced from then on. Before, it polled on until the deadline and reported a timeout.

### Ctrl+C fallback
- When `WK_FLAG_BREAK_IF_CTRL_C_IGNORED` tries Ctrl+Break and nothing can be sent, the failed result keeps `WK_NOTE_CTRL_C_IGNORED`, so the caller learns why Ctrl+Break was tried. Before, a failure dropped every note.

### Helper folder
- `wk_set_helper_dir` (and each package's helper-folder call) refuses a `\\?\` or `\\.\` device path as an invalid argument. Before, it took the `?` or `.` for a server name.

### Command line
- `windows-kill.exe` reads its arguments as typed (UTF-16, through `wmain`), and refuses one that isn't valid UTF-16 (an unpaired surrogate) as a usage error. Before, they went through the code page, whose best-fit mapping could turn a fullwidth `－` or `＝` into `-` or `=` and so into an option, and a character it lacked into another. `--service` already read the wide name; every argument does now.

### Removed
- `WK_API_VERSION`: it only repeated `WK_VERSION_MAJOR`. Use `WK_VERSION_MAJOR`, or `wk_version()` at run time.

### Docs
- The README says every package is equally supported: no official and community tiers.
- `--method=helper` for machines whose security software blocks starting a thread in another process; the trust a `wk_set_helper_dir` folder (or UNC share) needs; why the Go module's binaries are only in release tags; and, in every package README, the `force_after` refusals for a service (shared process, driver, starting or stopping).

### Build
- The core compiles once, as an OBJECT library the library, the unit tests and (in a static build) the command line link; the CLI being its own helper is a runtime flag, not a compile definition. The integration test programs are declared with one CMake function.
- MSVC builds of the library, the helpers and `windows-kill.exe` turn on Control Flow Guard (`/guard:cf`) and CET shadow stacks (`/CETCOMPAT`, x86 and x64), and load their imports from System32 only (`/DEPENDENTLOADFLAG:0x800`), except in a build with the DLL runtime (`CMAKE_MSVC_RUNTIME_LIBRARY`), which may ship that runtime next to the binary.
- CMake names the system libraries the core calls, `user32` and `advapi32`, on the library and every target built from its sources; a static `windows_kill` passes them on to what links it. The Rust crate names `advapi32` too. Before, the link relied on the toolchain's default libraries.

### Rust
- A `windows-gnu` build links libstdc++ in, so the program no longer needs `libstdc++-6.dll` next to it. The library's C++ compiles with warnings on again.
- The crate is published through crates.io trusted publishing (OpenID Connect from the release workflow), with no stored token.

### npm
- A Worker that ends cancels its calls still waiting: the wait ends, and a `forceAfter` it set never comes. Before, the call's thread waited on, and could force the process after the Worker was gone.

### .NET
- `Kill` and `KillTree` refuse a negative `processId` (`ArgumentOutOfRangeException`); before, -4 became PID 0xFFFFFFFC. The package is marked `IsAotCompatible`, with the trimming and AOT analyzers on.
- The package checks that `windows_kill.dll` is its own version before the first send, as the other packages do, and throws `InvalidOperationException` naming both versions instead of misreading another version's structs.

### C++ wrapper
- `windows_kill.hpp` catches up with the C API: `flag::ctrl_c_exit_code`, `send_wait`/`try_send_wait` (and the `_handle` forms), `send_tree`, `stop_service`/`try_stop_service`, `set_helper_dir`, a move-only `wk::cancel`, and `wait_options`, `process_result` and `tree_result`. `method::service_control` names a service stop's method. `send_wait`, `send_wait_handle` and `stop_service` throw `wk::process_error`, a `wk::error` that keeps the whole `process_result` (`pid`, `exited`, `forced`).

### Tests
- The integration tests wait for a child's ready file, written once its handler or window exists, and no longer add a fixed second after it. Fixed waits remain only for processes that can't write one (cmd.exe, ping) and for windows in which a signal must not arrive.
- `tests/vectors/result-names.json` lists every status and reason with its name. Every package's tests (Python, npm, Rust, .NET, Go, Java) and the command line's `--json` names (which PowerShell reads) are checked against it, and the Python tests check it against the C header, so a status or reason added to the library and missed in a package fails its tests.

## 4.0.0-beta.15

Still a beta: details may change before 4.0.0.

### SIGTERM to a program with no window
- New opt-in `WK_FLAG_ALLOW_THREAD_QUIT` (`--allow-thread-quit`, `allow_thread_quit`, `allowThreadQuit`, `AllowThreadQuit`, `-AllowThreadQuit`): `SIGTERM` to a GUI program with no window at all, only a message loop, posts WM_QUIT to its threads, as NSSM does. A GetMessage loop ends, and the program may run its own exit path and exit; the status is "requested", so wait to know whether it did. Before, and still without the flag, such a program gives reason `no-window`. It is never sent to a program with a top-level window, since WM_QUIT would end it without asking; message-only windows, which have no user interface, don't count.

### Stopping a Windows service
- New `wk_stop_service` stops a service by name through the Service Control Manager, as `sc stop` does, then with a wait waits for it to stop and with `force_after` ends its process if it hasn't (only a service with a process of its own; one that shares its process is refused, and nothing is sent). The result has the service's pid and method `WK_METHOD_SERVICE_CONTROL`; a missing or stopped service is `WK_ERR_NO_SUCH_PROCESS`.
- `force_after` is refused (`WK_ERR_INVALID_ARGUMENT`, nothing sent) for a driver or a service with no process, and (`WK_ERR_METHOD_UNAVAILABLE`, `ERROR_SERVICE_CANNOT_ACCEPT_CTRL`, nothing sent) for a service already starting or stopping, whose process ID Windows doesn't vouch for then. The process it ends is held from before the stop and checked to still be the service's.
- The command line's `--service=NAME` (with `--wait`, `--force-after`, `--ctrl-c-exit-code`, `--trace`, `--json`), and in the packages `stop_service` (Python), `stopService`/`stopServiceSync` (npm), `stop_service` (Rust), `StopService`/`StopServiceAsync` (.NET), `StopService` (Go), `stopService`/`stopServiceAsync` (Java) and `Send-ServiceStop` (PowerShell).

### .NET
- Native calls use `LibraryImport` instead of `DllImport`: the marshalling is generated at compile time. No change to the API.

### Documentation
- The C header, the command line's `--help` and the migration guide say what the package READMEs already did: PowerShell doesn't end on the Ctrl+Break that `--break-if-ignored` sends, but stops in its debugger; `SIGCLOSE` or `SIGTERM` end it.

## 4.0.0-beta.14

Still a beta: details may change before 4.0.0.

### Ctrl+C's exit code for a forced end
- `WK_FLAG_CTRL_C_EXIT_CODE`: the terminate method (`SIGKILL`, and the force after a wait) ends the process with exit code 0xC000013A (STATUS_CONTROL_C_EXIT), the one Ctrl+C gives, instead of 1, so its parent sees it as interrupted. Opt-in: `--ctrl-c-exit-code`, `ctrlCExitCode` (Node.js, Java), `ctrl_c_exit_code` (Python, Rust), `CtrlCExitCode` (.NET, Go, PowerShell).

### SIGSHUTDOWN, the shutdown event
- `WK_SIGSHUTDOWN` (6) sends `CTRL_SHUTDOWN_EVENT` to the target alone, as Windows does when it shuts down and Docker does when it stops a Windows container: `-SIGSHUTDOWN` (`-6`) in the CLI, `'SIGSHUTDOWN'` (Node.js, Python, PowerShell), `Signal::Shutdown` (Rust), `Signal.Shutdown` (.NET), `SigShutdown` (Go), `Signal.SHUTDOWN` (Java). Through the kernel32 method only, trees included.
- It is the signal .NET apps on the Generic Host (ASP.NET Core, worker services) stop gracefully on besides Ctrl+C and Ctrl+Break. On .NET 10 the close event and `SIGTERM` give them no cleanup at all. Go sees it as `syscall.SIGTERM`, Java runs its shutdown hooks. [docs/signals.md](docs/signals.md) has the table.
- The helper protocol is now 4: the helper takes the shutdown event for 32-bit targets.

### Trees: end a cmd.exe left at "Terminate batch job (Y/N)?" (opt-in)
- A tree send skips a `cmd.exe` with children for Ctrl+C and Ctrl+Break, but `cmd.exe` asks "Terminate batch job (Y/N)?" all the same when a child of it exits with STATUS_CONTROL_C_EXIT (0xC000013A), which Python, Node.js and most programs ended by Ctrl+C do, and waits forever. `WK_TREE_END_BATCH_PROMPT` ends such a `cmd.exe` once all its children have exited, with that exit code, and reports it as forced. It watches within the wait, or for up to 5 seconds without one. A `cmd.exe` with a child the walk couldn't open, or one started during it, is never ended.
- Opt-in, because an interactive `cmd.exe` running a program looks the same and would be closed: `--end-batch-prompt`, `endBatchPrompt` (Node.js, Java), `end_batch_prompt` (Python, Rust), `EndBatchPrompt` (.NET, Go, PowerShell).

## 4.0.0-beta.13

Still a beta: details may change before 4.0.0.

### Ctrl+Break fallback: target only, always
- With `WK_FLAG_BREAK_IF_CTRL_C_IGNORED` (`--break-if-ignored`), the Ctrl+Break sent in place of an ignored Ctrl+C now goes only through `WK_METHOD_KERNEL32_LOOKUP`, which runs the handler inside the target. It no longer goes through the helper: there a Ctrl+Break to a target that doesn't lead its own process group reaches the whole console, so a process joining the console just as it was sent could be ended too. When kernel32 can't deliver (not enabled, a 32-bit caller and a 64-bit target, an elevated target), the call fails and nothing is sent. An explicit `SIGBREAK` is unchanged.

### Documentation
- New [docs/signals.md](docs/signals.md): which handler each signal reaches in Python, .NET, Go, Java, PowerShell, Node.js and Rust, tested on Windows 11 for the first five. In short, Ctrl+C is the one every runtime treats as "stop gracefully"; Python runs a `SIGBREAK` handler only once a blocking call such as `time.sleep()` returns; .NET reports the close event as `SIGHUP`; PowerShell's `finally` and `clean` blocks run on Ctrl+C only.
- New [docs/recipes.md](docs/recipes.md): stopping a PowerShell script so its `finally` runs, a recording without losing the file, a server so it saves, a desktop app, a whole `npm run` tree, testing a shutdown handler in CI, and getting a JVM thread dump.
- The npm package works in Deno 2 (`npm:windows-kill`), tested with Deno 2.9.9; its README says how to run it.
- The README says which packages are published (4.0.0-beta.8 for now) and which come with the next published beta.

## 4.0.0-beta.12

Still a beta: details may change before 4.0.0.

### Ctrl+Break when Ctrl+C would do nothing
- New opt-in `WK_FLAG_BREAK_IF_CTRL_C_IGNORED`: a `SIGINT` to a process that ignores Ctrl+C (see `WK_NOTE_CTRL_C_IGNORED`) sends Ctrl+Break instead, in the same call, and sets the new note `WK_NOTE_SENT_BREAK`. In the command line `--break-if-ignored` and `sent_break` in the JSON; in the packages `break_if_ctrl_c_ignored` / `breakIfCtrlCIgnored` / `BreakIfCtrlCIgnored` and `sent_break` / `sentBreak` / `SentBreak`. A process without a Ctrl+Break handler is ended at once, with no cleanup, which is why it's opt-in. PowerShell (pwsh and powershell.exe) doesn't end on Ctrl+Break: it stops in its debugger, at a `[DBG]` prompt; send `SIGCLOSE` or `SIGTERM` to end it. When the setting can't be read, Ctrl+C is sent as asked. Trees decide for each process. Python's `KillResult` gains `sent_break` after `ctrl_c_ignored`, so code that builds one by position needs the extra value.

## 4.0.0-beta.11

Still a beta: details may change before 4.0.0.

### Ctrl+C that does nothing, reported
- A Ctrl+C delivered to a process that ignores it (started in a new process group without a console of its own, such as Node's `detached: true`; anything such a process starts; or one that called `SetConsoleCtrlHandler(NULL, TRUE)`; a group with a console of its own still gets Ctrl+C) now says so: the new note `WK_NOTE_CTRL_C_IGNORED`, `ctrl_c_ignored` / `ctrlCIgnored` / `CtrlCIgnored` in every package's result and in the command line's JSON, and a warning from the command line and the PowerShell module. Send Ctrl+Break to those. Read from the target's process parameters, which Windows doesn't document: when they can't be read, nothing is reported. Python's `KillResult` gains the field after `process_not_ended`, so code that builds one by position needs the extra value.

### Closing apps with no visible window
- `SIGTERM` can now ask a program with no visible window (a tray app, a background app) to close the way an installer does through Restart Manager: the end-session messages (`WM_QUERYENDSESSION` with `ENDSESSION_CLOSEAPP`, then `WM_ENDSESSION`) to its hidden windows. Opt-in: `WK_FLAG_ALLOW_END_SESSION`, `--allow-end-session`, and `allowEndSession` / `allow_end_session` / `AllowEndSession` in the packages. The status is "requested", as the app may refuse. Without it, such an app is now refused with reason "flag-required" (it was "no-window"); one with no window at all is still "no-window".

### Java: a Process, on Java 8 too
- `ProcessKiller.kill`, `killTree`, `killAsync` and `killTreeAsync` take a `Process` as well as a PID. Java 8 has no `Process.pid()`; the package reads the PID from the handle Java keeps in it. The `Process` is kept reachable for the whole call, so Java keeps its handle open and Windows can't give its PID to another process meanwhile.

### Faster trees
- `wk_send_tree` (`--tree`, `killTree` and the like) walks the process tree once. It used to walk it again for each `cmd.exe` in the tree, and twice for trees of more than 64 processes, and looked through the whole process list for each parent.

## 4.0.0-beta.10

Still a beta: details may change before 4.0.0.

### MSYS2 package (new)
- A recipe for MSYS2's `mingw-w64-windows-kill` (`packaging/msys2/PKGBUILD`, UCRT64, CLANG64 and CLANGARM64): the library as a DLL with its headers and CMake package, the helper and `windows-kill.exe`, built from the release's source. CI builds it with `makepkg`, installs it with `pacman` and uses it from a program. It goes to MSYS2 with 4.0.0.

### Java package (new)
- `io.github.elydotdev:windows-kill` on Maven Central, for Java 8 and later: `ProcessKiller.kill(pid, Signal.INT, KillOptions.defaults().waitFor(...).forceAfter(...))`, `killTree`, and `killAsync` / `killTreeAsync`, whose `CompletableFuture.cancel` ends the wait with nothing forced after it (a signal already sent still takes effect: a tree's sends once begun, and a single send's `closeEndsProcess` end). A signal that wasn't sent throws `WindowsKillException`. It calls `windows_kill.dll` through JNA; the JAR carries the DLL and helpers for x64, x86 and ARM64 and writes them to `%LOCALAPPDATA%\windows-kill` on first use, except in an elevated process, which needs `-Dwindowskill.dir`. See [bindings/java](bindings/java#readme).

### PowerShell module (new)
- `WindowsKill` on the PowerShell Gallery, for Windows PowerShell 5.1 and PowerShell 7: `Send-ProcessSignal -Id 1234 -Signal SIGINT -Wait 10`, or `Get-Process node | Send-ProcessSignal -Signal SIGINT -Tree -ForceAfter 5`. A graceful `Stop-Process`, with `-Tree`, `-ChildrenOnly`, `-Wait`, `-ForceAfter`, `-WhatIf` and a result object per process; a failure is a non-terminating error. It runs the signed `windows-kill.exe` of the machine's architecture, which it carries. See [bindings/powershell](bindings/powershell#readme).

## 4.0.0-beta.9

Still a beta: details may change before 4.0.0.

### Fixed
- npm, off Windows: `wait` (or `forceAfter`) longer than about 24.8 days, `Infinity` included, ended at once (a false `ETIMEDOUT`, or an immediate `SIGKILL`): Node's timers fire at once past 2^31-1 ms. Long waits now wait.
- Signaling only a process's descendants (`--children`, `includeRoot: false`, `include_root=False`, `descendants_only`, `DescendantsOnly`, `WK_TREE_DESCENDANTS_ONLY`) when it has none: every package now reports no such process, as the CLI did (exit 3). They used to succeed with an empty list, as if something had been signaled. The library's `wk_send_tree` returns `WK_ERR_NO_SUCH_PROCESS` then.
- Python, on Windows: Ctrl+C (KeyboardInterrupt) now ends a `kill(..., wait=...)` or `kill_tree(..., wait=...)` at once, ending the wait and forcing nothing after it. It used to wait out the whole wait first.

### Code signing
- The release workflow signs every Windows executable through SignPath once it is set up: `windows-kill.exe`, `windows_kill.dll`, the helpers and the Node.js addon, for x86, x64 and ARM64, before anything is packaged. A release dry run signs with SignPath's test certificate, and its check accepts that untrusted signature while still refusing a file without one.
- Each release also carries its build provenance as a file (`windows-kill-<version>.intoto.jsonl`), so it can be checked offline: save GitHub's trusted roots while online (`gh attestation trusted-root > trusted_root.jsonl`), then `gh attestation verify <file> --repo ElyDotDev/windows-kill --bundle <that file> --custom-trusted-root trusted_root.jsonl`.

### Packaging
- `cmake --install` installs the library, its headers, the helpers and the CLI, with a CMake package: `find_package(windows_kill CONFIG)`, the target `windows_kill::windows_kill`, and `windows_kill_copy_helpers(<target>)` to put the helpers next to a program.
- A vcpkg port and a Conan recipe for the C library (`packaging/`), built and used by a test program in CI, as a static library and a DLL. An x64 MSVC package has `wk-helper-x86.exe` too, for 32-bit targets (a MinGW one doesn't). They go to the vcpkg registry and ConanCenter with 4.0.0.
- Off Windows, a shared build is named `libwindows_kill.so` as usual (it was `windows_kill.so`); on Windows it stays `windows_kill.dll`.

### Testing
- CI runs the Rust crate, the Go module and the NuGet package on ARM64 Windows, as they ship ARM64 binaries, and the library's tests on Windows Server 2022 as well as the newest Windows.
- After a release, each published package (PyPI, crates.io, NuGet, the Go module) is installed from its registry on a clean Windows machine and its library loaded. A dry run can do the same for a version already out.
- Coverage: CI measures test coverage on Windows for the C library (with the CLI and the helper), and for the npm, Python, Rust, Go and .NET packages, and shows each table on the run's summary page.
- CI installs the Chocolatey, Scoop and winget packages (`packaging/`, published from 4.0.0 on) for the newest release and checks that the installed `windows-kill` sends Ctrl+C to a program on another console. `scripts/make-packages.ps1 -Version` fills them in for any published release.
- Fuzzing: CI runs libFuzzer, with the address and undefined-behavior sanitizers, on the command line's argument parsing and on the check `wk_set_helper_dir` makes on a folder. Build the targets with `-DWK_FUZZ=ON` and clang.

### Documentation
- The Rust, Go and .NET READMEs show badges (version, docs, CI, supported versions and architectures) like the npm and Python ones; the main README links every registry. The npm, PyPI and NuGet packages are tagged with more of the terms people search for (Ctrl+Break, graceful shutdown, `GenerateConsoleCtrlEvent`).
- The READMEs say that releases are signed from this one on.
- The NuGet package's `WindowsKill.dll` carries its debug symbols, so stack traces show line numbers.

### Contributing
- The npm package's `@types/node` is pinned to Node 22's types, the oldest Node it supports, and Dependabot leaves its major version alone. Dependabot now also watches the Rust crate's and the NuGet package's dependencies.
- The Python package's build and test tools are locked with their hashes in `bindings/python/uv.lock`, and CI installs them from it (`--require-hashes`). A new release of a tool is picked up only after a week.
- `scripts/check.sh` checks that the packed Rust crate holds the library's sources, as CI does. CONTRIBUTING says which checks only run locally, and that the Rust prerequisites need `sudo` too.

## 4.0.0-beta.8

Still a beta: details may change before 4.0.0, and the files aren't code-signed yet.

### Library

- `wk_send_wait` / `wk_send_wait_handle` send a signal, wait for the process to exit, and with `force_after_ms` end it if it's still running then, through a handle held from before the signal. `wk_send_tree` does the same for a process tree, the way `--tree` does. A `wk_cancel` ends a wait from another thread, with nothing forced after it. The command line and the npm and Python packages each had their own copy of this; now it's in one place.
- `wk_set_helper_dir(directory)` tells the library where its helper programs are, for programs that keep them somewhere other than next to the library, such as the language bindings that unpack them to a cache folder.

### Command line

- `--force-after=MS`: send the signal, and if the process is still running that many milliseconds later, end it. The process is held from before the signal, so the forced end can never hit a new process that got its PID. With `--tree`, every process the signal reached that is still running by then is ended, except a skipped `cmd.exe`.
- `--json` prints the result as one JSON object, with the same field names as the Python package's results, so scripts no longer need to parse the messages. With `--tree` and `--children`, one object for the whole tree, with an entry per process.

### Python package

- **`force_after`:** give a program a few seconds to shut down, then end it if it hasn't. `result.forced` tells you whether that happened. Nothing is forced if the signal itself never got through. On Windows, the forced end can never hit another process that got the same PID.
- **Cancelling** a `kill_async` or `kill_tree_async` task now ends its wait at once, and nothing is forced after it.
- **Logging:** each call's outcome is logged at `DEBUG` to the `windows_kill` logger.
- **A `windows-kill` command**, also `python -m windows_kill`, with the same arguments, output and exit codes as `windows-kill.exe`, `--json` and `--force-after` included. It works on Linux and macOS too.
- **On Linux,** a call with `wait` or `force_after` signals, waits for and forces the process through a pidfd, so a PID reused meanwhile is never hit. A `subprocess.Popen` is signaled by PID with `os.kill` (once its `returncode` is checked, without a `poll()`), and waited for and forced through its own `wait()` and `send_signal()`, as before. On a kernel without pidfds (before 5.3), or where opening one is not allowed, it goes by PID as before.
- `KillResult` and `KillTreeEntry` have a new field, `forced`, with no default. Code that builds either itself, by position or by keyword, needs to add it.

### Rust crate (new)

- `windows-kill` for Rust: `kill`, `kill_handle` (a `Child`'s handle) and `kill_tree`, with `wait`, `force_after` and `Cancel`. The library is compiled into the crate, which carries the helper programs (signed once code signing is on) and writes them to `%LOCALAPPDATA%\windows-kill` on first use. An elevated process doesn't: give it helpers in a folder only administrators can write with `set_helper_dir`, or the helper method reports them missing. See [bindings/rust](bindings/rust#readme). Not on crates.io yet.

### Go module (new)

- `github.com/ElyDotDev/windows-kill/bindings/go/v4`: `Kill`, `KillHandle` and `KillTree`, with `Wait`, `ForceAfter`, and a `context` that cancels the wait. It loads `windows_kill.dll` without cgo: from next to the program, or else the copy it carries, written to `%LOCALAPPDATA%\windows-kill` on first use with the helpers. See [bindings/go](bindings/go#readme).

### NuGet package (new)

- `WindowsKill` for .NET 8 and later: `ProcessKiller.Kill` (a PID or a `Process`), `KillTree` and their `Async` forms, with `Wait`, `ForceAfter` and a `CancellationToken`. It carries `windows_kill.dll` and the helpers for x64, x86 and ARM64. See [bindings/dotnet](bindings/dotnet#readme). Not on NuGet yet.

### npm package

- Fixed: aborting `cancelSignal` just as `forceAfter`'s time ran out could still end the process. Nothing is forced once cancelled now.
- The README says a skipped `cmd.exe` in a tree is never forced.

### Documentation

- [docs/comparison.md](docs/comparison.md): how windows-kill differs from `taskkill`, `GenerateConsoleCtrlEvent`, Python's `os.kill`, Node's `process.kill` and `tree-kill`.

### Repository

- Bug reports now use a short form that asks for the version, your Windows and a trace, so problems are easier to pin down.
- The repository's dependencies and security practices are kept up to date automatically, and the README shows their status.

## 4.0.0-beta.7

Still a beta: details may change before 4.0.0, and the files aren't code-signed yet.

### npm package

- **0.3 code works again.** `require('windows-kill')(options)` is back, so code written for 0.3 runs unchanged: it replaces `process.kill` as before (unless `replaceNodeKill` is `false`), sending `'SIGINT'` and `'SIGBREAK'` through windows-kill and every other signal to Node's own. Errors look like 0.3's (`windows-kill ESRCH`, `EPERM`, `ESYS`), now with a `code` and the `WindowsKillError` as `cause`. The replaced `process.kill` returns `true`, like Node's, and `warmUp` does nothing. In TypeScript, `import wk = require('windows-kill')` is typed. This interface is deprecated and goes away in 5.0.0; each use prints a warning once (`WK_DEP0001` calling the factory, `WK_DEP0002` replacing `process.kill`, `WK_DEP0003` `warmUp`), which `--no-deprecation` silences. The README's "Upgrading from 0.3" shows the new calls.
- **`forceAfter`:** give a program a few seconds to shut down, then end it if it hasn't. `result.forced` tells you whether that happened. Nothing is forced if the signal itself never got through. On Windows, the forced end can never hit another process that got the same PID; on Linux and macOS it's a plain `SIGKILL` by PID.
- **`cancelSignal`:** pass an `AbortSignal` to stop waiting. Aborted before the call, nothing is sent.
- **`NODE_DEBUG=windows-kill`** logs every call and each delivery attempt, handy when something doesn't arrive.
- **Bun and Electron** are supported, including Electron apps packaged with an `.asar` (unpack the helper programs, as the README shows).
- **TypeScript:** `if (result.ok)` now narrows the result, so `status` and `reason` get precise types. `KillTreeEntry` is now a type rather than an interface: if you extended `KillResult` with `interface X extends KillResult`, write `type X = KillResult & { ... }` instead. `killSync` and `killTreeSync` take `KillSyncOptions` and `KillTreeSyncOptions`, which have no `cancelSignal`.

### Releases

- The ARM64 zip, npm package and Python wheel are now tested as shipped, on a real ARM64 machine, before they're published.

## 4.0.0-beta.6

Code signing only: everything is ready for signing through the SignPath Foundation, and it turns on once they've accepted the project. This release isn't signed yet. The npm and PyPI pages and the release notes now link the code signing policy.

## 4.0.0-beta.5

Changes since 4.0.0-beta.4. Still a beta: the interface may change before 4.0.0, and the binaries are not code-signed yet.

### Python package

- A Python package, `windows-kill` on PyPI (`pip install --pre windows-kill`), in this repository (`bindings/python`), with the same version (`4.0.0b5` in PEP 440's spelling). It mirrors the npm package's API in Python naming: `kill(target, signal)` sends real Ctrl+C, Ctrl+Break, close and terminate on Windows and is `os.kill` elsewhere; `kill_tree` signals a process and its descendants; `kill_async` and `kill_tree_async` run each call on a thread of its own for asyncio. `wait` is in seconds. Results are frozen dataclasses (`KillResult`, `KillTreeResult`), and errors are `WindowsKillError`, an `OSError` that is also a `ProcessLookupError`, `PermissionError` or `TimeoutError` where `os.kill`'s would be. Typed (`py.typed`), checked with mypy --strict and ruff.
- It calls `windows_kill.dll` through ctypes: no compiled extension, so one wheel per Windows architecture (x64, x86, ARM64) serves Python 3.10 and newer, with the library and its helpers in it. A pure wheel installs on Linux and macOS. Importing it loads nothing.
- As the npm package, it never signals a process it wasn't given: a PID with its two low bits set is refused, and a `subprocess.Popen` whose `returncode` is set is not signaled (`ESRCH`).
- Tested on Windows x64, x86 and ARM64, and on Linux and macOS. The wheels come with build provenance, so you can check they were built from this repository.

## 4.0.0-beta.4

Changes since 4.0.0-beta.3. Still a beta: the interface may change before 4.0.0, and the binaries are not code-signed yet.

### npm package

- The npm package `windows-kill` is rebuilt on the 4.0 library, in this repository (`bindings/node`), with the same version: `npm install windows-kill@next`. `kill(pid, signal)` sends real Ctrl+C, Ctrl+Break, close and terminate on Windows and is `process.kill` elsewhere. `killTree` signals a process and its descendants, as `--tree` does. Promise and blocking (`*Sync`) forms, `wait` for exit, and detailed results and errors (`WindowsKillError`, with Node's codes where `process.kill` has one and `ERR_WINDOWS_KILL_*` for the package's own) are included; `reject: false` resolves the result instead of rejecting. ESM, with TypeScript types (`KillOptions`, `KillResult`, `KillTreeResult`, ...); `require()` works on Node.js 22.12+. Importing it no longer replaces `process.kill`.
- `kill(pid, 'SIGKILL')` terminates on Windows, as `process.kill` does: naming SIGKILL is the opt-in the library's and the CLI's flag stands for.
- A prebuilt Node-API addon for x64, ia32 and ARM64 is in the package, with its helpers. It works on every Node.js 22.12+ and in Electron, with nothing compiled and no install script.
- It never signals a process it wasn't given: a PID with its two low bits set is refused on every path (Windows would open the process with those bits cleared), and a `ChildProcess` that has exited is not signaled (its PID may be another process's by now): `ESRCH`.
- It's published with npm provenance, so you can see it was built from this repository.

### Documentation

- `SECURITY.md`: report vulnerabilities privately, through GitHub's private vulnerability reporting.
- `CONTRIBUTING.md` shows how to build and test the npm package.
- The README has a code signing policy and a privacy statement, for signing through SignPath. The binaries are not signed yet.

### Command line

- `windows-kill.exe` and the helpers (`wk-helper-*.exe`) have the app icon, as Explorer and Task Manager show them. It was in the repository but never built in.

### Build

- `WK_BUILD_NODE=ON` (Visual Studio) builds the Node.js addon too; `scripts/build-msvc.ps1 -Node` turns it on.

## 4.0.0-beta.3

Changes since 4.0.0-beta.2. Still a beta: the interface may change before 4.0.0, and the binaries are not code-signed yet.

### Fixes

- Started through a symbolic link (as winget makes for a portable package), the x64 `windows-kill.exe` looked for `wk-helper-x86.exe` in the link's folder instead of its own, so it couldn't use the kernel32 method on 32-bit processes: Ctrl+C to a 32-bit app sharing a console, SIGCLOSE, and SIGTERM to a 32-bit console app with no window then failed. The library now follows a link to the file it runs from, for the DLL too. (beta.2 said a link "no longer fails"; that was true only for starting the exe.)

### Library

- `wk_open_descendants(pid, ...)` and `wk_open_descendants_handle(process, ...)` return a process's descendants as handles, deepest first, for sending to each with `wk_send_handle`; `wk_close_handles` closes them. A child must have its parent's PID and have started after that parent, and still show that parent once held, so a reused PID is never returned. The caller and console hosts (`conhost.exe`) are left out. An array that is too small returns the new status `WK_ERR_BUFFER_TOO_SMALL` (`wk::status::buffer_too_small`), with the count needed. `wk_send` still signals one process.
- C++ wrapper: `wk::open_descendants(pid)` and `wk::open_descendants_handle(process)` return a `wk::descendants`, a move-only list that owns the handles and closes them when it goes; they ask again if the tree grows, and throw `wk::error` on failure.
- `wk_version_string()` returns the full version with its pre-release label (`"4.0.0-beta.3"`), so a program can tell a beta from the release it precedes; `wk::version_string()` in the C++ wrapper. `wk_version()` still carries the numbers only.
- The status and reason values are written out in the header and checked at build time, so they can't move before the 4.0 ABI freeze. No value changed.

### Command line

- `--tree` signals a process and all its descendants, and `--children` only its descendants: for a program started through `cmd /c`, `npm run` or nodemon, where the PID you have is the wrapper's. Each one gets the signal alone, deepest first, the given process last. Exit 0 only if every process got it; `--children` with no children exits 3; `--wait` waits for all. A `cmd.exe` with children (`cmd /c`, `npm.cmd` and other `.cmd` wrappers) is skipped for Ctrl+C and Ctrl+Break: it would ask "Terminate batch job (Y/N)?" and wait; left alone, it goes on when its children exit. Not with `--allow-console-wide` or `--close-ends-process`.
- `-h` and the README say that a process started in a new process group (or by one) ignores Ctrl+C, which is still reported sent; SIGBREAK reaches it.
- `--version` prints the one version, `Windows Kill 4.0.0-beta.3`: the library is built into the tool, so the second "Windows Kill Library" number was the same and dropped the label.

### Releases

- Every release is fully tested on x86, x64 and ARM64 before it's packaged.
- The zips and `SHA256SUMS.txt` come with build provenance: `gh attestation verify <file> --repo ElyDotDev/windows-kill` checks they were built from the tagged commit of this repository.

## 4.0.0-beta.2

Changes since 4.0.0-beta.1, which lists everything new in 4.0. Still a beta: the interface may change before 4.0.0, and the binaries are not code-signed yet.

### Command line

- `windows-kill.exe` runs on its own. The library is built into it instead of loaded from `windows_kill.dll`, and it is its own native helper: the library runs it with `--wk-helper` where it ran `wk-helper-x64.exe`, `wk-helper-x86.exe` or `wk-helper-arm64.exe` of the exe's own architecture. That argument is for the library, not a user option. So copying just the exe works, and a link to it (as winget makes) no longer fails to start for a missing DLL.
- One helper file is still used: the x64 exe's kernel32 method reaches 32-bit processes through `wk-helper-x86.exe`. Without it, that method reports the helper missing; Ctrl+C and Ctrl+Break still reach a 32-bit process alone on its console, through the exe's own helper.
- The zips are unchanged: `windows_kill.dll`, its import library and the helpers are still there for programs that use the library.
- `--version` and `-h` show the copyright line, which the MIT License asks to ship with the program (for tools that bundle `windows-kill.exe`). The license now reads "Copyright (c) 2017-2026 Alireza (Ely) Dabirinejad (ElyDotDev)", in `LICENSE` and the version resources too.

## 4.0.0-beta.1

A beta: the interface (C API, structs, status codes, CLI options and exit codes) may still change before 4.0.0, based on feedback. The binaries are not code-signed yet.

One version from now on. v1 shipped the tool as 1.1.4 and the library as windows-kill-library 3.1.3. Both are now built from one source and share one version, 4.0, which continues the library's numbering so neither goes backwards.

A rewrite. Upgrading from v1: see [docs/migration-from-v1.md](docs/migration-from-v1.md).

### Behavior

- Only the target is signaled. Ctrl+C and Ctrl+Break start a thread at Windows' Ctrl handler routine in the target, so its handlers run and nothing else on its console is touched. Console-wide delivery, which also reaches the target's children and siblings, is opt-in: `--allow-console-wide`, `WK_FLAG_ALLOW_CONSOLE_WIDE`.
- The caller is never signaled. v1 raised a Ctrl event in its own process to find the Ctrl handler routine, which could end the caller or processes sharing its console (#5).
- If the export the library relies on (`CtrlRoutine`) is ever missing, a helper finds the routine from a Ctrl event on its own console instead. A probe test checks both give the same address.
- A 64-bit caller reaches 32-bit targets through `wk-helper-x86.exe`. Targets are matched by machine type, including ARM64 and x64 emulation on ARM64. A target whose machine type can't be read while the caller's can is not assumed to match.
- Works on current Windows 10, 11 and Server 2016 to 2025 builds (#9, #14).

### New signals

- `-SIGCLOSE` / `WK_SIGCLOSE`: the console close event (`CTRL_CLOSE_EVENT`), to the target only (#10; based on PR #13 by [HoodyHuo](https://github.com/HoodyHuo)). `--close-ends-process[=MS]` / `wk_options.close_end_ms` ends the process after its handler, as a real console close does.
- `-SIGTERM` / `WK_SIGTERM`: asks the app to close. WM_CLOSE to its windows, as `taskkill` without `/F` sends; a console app without a window gets its close event instead, when `KERNEL32_LOOKUP` is enabled (it is by default). Reported as requested, since the app may refuse.
- `-SIGKILL` / `WK_SIGKILL`: TerminateProcess, opt-in with `--allow-terminate` / `WK_FLAG_ALLOW_TERMINATE`.

### Library

- New C API, `windows_kill.h` (C11), replacing v1's C++ library. `wk_send` by PID; `wk_send_handle` by a process handle, which rules out PID reuse. Both return the status and fill an optional `wk_result` with the method used, the Win32 error and a reason; the library never throws.
- Built for other languages too: every function is `__cdecl`, the types are fixed-width integers rather than enums, and no struct is returned by value, so C#, Go and other FFIs can call it directly.
- Before starting a thread at CtrlRoutine in a target, the library checks that the target has the same code at that address. A target that loads `kernelbase.dll` elsewhere (a process-isolated container, for example) is skipped with `WK_REASON_ROUTINE_MISMATCH` instead of crashing.
- A call holds a handle on its target for its whole duration, so the PID can't be reused while it runs. A target that can't be opened at all (not even `PROCESS_QUERY_LIMITED_INFORMATION`) is refused (`WK_ERR_PERMISSION`) rather than signaled by PID alone. `wk_send_handle` needs `PROCESS_QUERY_LIMITED_INFORMATION` and `SYNCHRONIZE` on the handle.
- `wk_send_handle` uses the access the caller's handle carries for the methods that run in the caller's process: `TERMINATE`, and `KERNEL32_LOOKUP` when caller and target run the same machine code. A handle a broker passed over then works even where an open by PID would be refused. What runs in a helper (`HELPER_ATTACH`, 32-bit targets of a 64-bit caller, Windows builds without the `CtrlRoutine` export) still opens the target by PID. `wk_send` refuses a PID with either of its two low bits set (`WK_ERR_INVALID_ARGUMENT`): Windows never gives one out, and ignores those bits when opening a process, so it would reach the process whose PID has them clear.
- `WK_SIGKILL` without `WK_FLAG_ALLOW_TERMINATE` reports `WK_REASON_FLAG_REQUIRED`.
- Header-only C++17 wrapper, `windows_kill.hpp`: `wk::send` throws `wk::error`, `wk::try_send` returns the result (`[[nodiscard]]`).
- `wk_options` is versioned by `struct_size`; callers built against an older, smaller struct keep working. A caller built against a newer, larger struct is accepted only if the fields this library doesn't know are 0, so a setting it can't honor is refused rather than ignored (sizes above 4096 bytes, or not a multiple of 4, are refused too). Method and flag bits the library doesn't define are refused (`WK_ERR_INVALID_ARGUMENT`), so new bits can be added later without changing what existing callers get.
- `WK_METHOD_DEFAULT` is a marker bit (`0x80000000`), not a fixed set of methods: the library expands it at run time, so a program built against 4.0 gets a later 4.x's default set. Other bits added to the marker are tried as well; a list without the marker is used exactly as given. An empty list (`methods = 0`) is `WK_ERR_INVALID_ARGUMENT`, so a list built up from nothing that ends up empty never sends with the defaults; `WK_METHOD_NONE` is only for `wk_result.method_used`.
- The header says how 4.x may grow (new statuses are only errors; unknown reasons and notes are opaque; structs grow at the end; values are never reused), that the functions may be called from several threads, and that they must not be called from `DllMain`. `wk_succeeded(status)`, an inline function, so its argument runs once, is true for `WK_OK` and `WK_REQUESTED`.
- The C functions never let a C++ exception out: an allocation failure is reported as `WK_ERR_SYSTEM` with Win32 error 8 (`ERROR_NOT_ENOUGH_MEMORY`).
- `WK_VERSION_MAJOR`/`MINOR`/`PATCH`, `WK_VERSION` and `WK_VERSION_PRERELEASE` in the header are the single source of the version: CMake reads them, and `wk_version()` returns `WK_VERSION`. `windows-kill --version` and the version resources show the full version, such as `4.0.0-beta.1`. The DLL, the CLI and the helpers carry a Windows version resource.
- `WK_FLAG_DEBUG_TRACE` / `--trace` prints each delivery attempt.
- v1's `warmUp` is gone: there is nothing to warm up.
- Helpers check a protocol version first, so a helper from another release is refused (`WK_REASON_HELPER_MISMATCH`) instead of misread. A helper the Windows loader stops before it runs (a missing DLL) is reported as `WK_REASON_HELPER_MISSING`, and the next method is tried. A helper that finds the target gone from its console after attaching sends nothing and says so. A helper ignores Ctrl events right after it attaches to the target's console, before it looks at who else is there, so another send to that console rarely ends it midway (if one does, the call reports `WK_ERR_SYSTEM`; it never sends twice). Every helper exit code is one of its own, so a helper that crashes or is ended from outside (even with exit code 0 or 1) stops the method chain: a signal is never sent twice.
- `wk_result` has a `struct_size`, as `wk_options` does, so it can grow after 4.0 (0 asks for the 4.0 layout; a non-zero size below it, or not a multiple of 4, is refused), and `notes`: `WK_NOTE_OTHERS_MAY_HAVE_RECEIVED` when a process joined the target's console during a target-only console send (the CLI prints a warning for it), and `WK_NOTE_PROCESS_NOT_ENDED` when SIGCLOSE was delivered but `close_end_ms` couldn't end the process.

### Command line

- Exit codes now reflect the result (#8 by [SigmundVik](https://github.com/SigmundVik), merged into the unreleased `development` branch; requested again in #9): 0 sent, 1 usage, 2 invalid argument, 3 no such process, 4 permission, 5 not attached, 6 no method, 7 system error, 8 still running. Released v1 (1.1.4) always exited 0. Errors go to stderr.
- New options: `--allow-console-wide`, `--allow-terminate`, `--close-ends-process[=MS]`, `--wait=MS`, `--method=LIST`, `--trace`, `--version`.
- `--wait` holds the process from before the send. If it can't be opened, nothing is sent (exit 3 or 4). `--wait=0` checks once, without waiting.

### Build

- The DLL is named `windows_kill.dll` with every compiler (MinGW no longer adds a `lib` prefix).
- The DLL, the CLI and the helpers carry their C/C++ runtime (MSVC `/MT`, MinGW static), so nothing needs the VC++ Redistributable. The helpers keep it even when a build sets `CMAKE_MSVC_RUNTIME_LIBRARY` to the DLL runtime, so they start from any folder, such as a Python package's.
- CMake 3.21+, C++20. Visual Studio 2022 (`scripts/build-msvc.ps1` builds x86, x64 and ARM64) or MinGW-w64 (#11). Warnings as errors with `WK_WERROR=ON`.
- Windows 10 / Server 2016 or newer. v1 supported Windows 7.
