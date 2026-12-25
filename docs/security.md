# Security: what to expect, and why

To report a vulnerability, see [SECURITY.md](../SECURITY.md). This page says what windows-kill promises, what it doesn't, the threats it was designed against, and why its design meets them. The [architecture](architecture.md) page explains the parts named here.

## What you can expect

- **No new rights.** windows-kill acts only through access the caller already has: a process it can open with the access each method needs, or a handle the caller passes in (`wk_send_handle` and the packages' process objects), with whatever access that handle carries. It never elevates and never gets a privilege its user doesn't have. One it does have, the command line turns on: see the next point. When Windows refuses one delivery method, windows-kill may try the next one, but only one the caller allowed, and with the caller's own rights: if an elevated target refuses the thread for Ctrl+C, the helper may still try the target's console. If none works, the refusal is reported (`permission`). A process the caller can't open at all gets nothing, unless something with the rights gave the caller a handle to it.
- **The command line uses an administrator's debug privilege.** An elevated administrator has the debug privilege (`SeDebugPrivilege`), usually turned off, and without it Windows may refuse them another account's process or a service's. `windows-kill.exe` turns it on for its own process, once, before it opens anything, `-0` included (so `-0` says "can't be opened" only of a process a send couldn't open either). The helpers it starts inherit it. For a user without the privilege nothing changes: the refusal is reported as before. The PowerShell module runs `windows-kill.exe`, so it gets this too. **The library and its helpers never change their caller's rights,** nor do the packages that call the library: npm, Python (its `windows-kill` command too), .NET, Go, Java and Rust. A program that needs the privilege turns it on itself.
- **Only the process you named.** A send reaches that process, never the caller, and never another process on its console, unless you allow it (`--allow-console-wide`). When something else may have got it anyway, the result says so (`others_may_have_received`).
- **No PID mix-ups after the call starts.** The process is opened once and held for the whole call, so the wait and any forced end reach the same process even if it exits. A tree's descendants are opened before anything is sent, and a process that started before its supposed parent is not taken as its child. The same goes for the children a forced end finds later: their parents are still held, and each child is held and checked before it is ended.
- **Nothing ended by surprise.** windows-kill itself ends a process only when you ask: `SIGKILL` with `--allow-terminate`, `--force-after`, `--close-ends-process` after `SIGCLOSE`, or `--end-batch-prompt` for a skipped `cmd.exe` at its prompt; and never if the signal didn't go through. A signal can still end a program that doesn't handle it, as the real key or close would: Ctrl+C, Ctrl+Break, the close event or `SIGTERM` to a console program without a handler.
- **Downloads you can check:** build provenance attestations on the release zips, the npm package, the wheels, the NuGet package and `SHA256SUMS.txt`. The binaries are not code-signed yet, so Windows shows an unknown publisher.

## What it doesn't promise

- **A PID is only as good as when you pass it.** A PID that Windows gave to another process before windows-kill opened it reaches that process. Pass a process handle or object where the API takes one.
- **It can't tell a mistyped PID.** From an elevated prompt, a wrong PID given to `windows-kill.exe` or the PowerShell module can reach a SYSTEM process, a service's for one, and Ctrl+C, Ctrl+Break or a close ends a program that doesn't handle it. With `--tree`, everything under that process gets the signal too. Ending the wrong system process can stop Windows. Little stands in the way: 0 and any number that isn't a multiple of 4 are refused, `SIGKILL` needs `--allow-terminate`, a process is ended by force only when you ask, and Windows still refuses access to its protected processes. There is no check for system processes and no question first. So check the PID (`tasklist /fi "PID eq 1236"`), and don't use an elevated prompt when you don't need one.
- **It can't make a program act.** A signal asks; the program decides. A program that ignores Ctrl+C, or a handler that keeps it running, is reported, not overridden, unless you force it.
- **The helper folder is trusted.** The library runs the helpers in its folder, or in the one set with `wk_set_helper_dir`, with your program's rights. Anyone who can write there can run code as your program.
- **Security software may object.** Starting a thread in another process is what some malware does; EDR products may block or flag it. `--method=helper` avoids it.

## Threat model

Assets: the processes on the machine, and the caller's own process and console. Attackers considered:

1. **A local user without the caller's rights**, who wants windows-kill to signal or end a process they can't reach themselves.
2. **A process racing the caller**, exiting so its PID is reused by another program before windows-kill acts.
3. **A planted file**: a DLL or helper put where windows-kill or a package would load or run it.
4. **Crafted input**: command-line arguments, API arguments, or a malformed result structure from an older or newer caller.
5. **A tampered download**: a binary changed between the build and the user.

Out of scope: an attacker who already runs code as the caller (they need no windows-kill), and the targets' own handlers.

## Why the design meets it (assurance case)

| Threat | Design | Evidence |
| --- | --- | --- |
| 1. Rights | A send starts only with a process the caller's token can open, or with a handle the caller passed in. The command line turns on the debug privilege if the caller's token has it, and can't add it to one that doesn't; the library changes no privilege. Every method then uses the caller's rights, or that handle's. After a refusal, only the other methods the caller allowed are tried; if none works, the refusal is reported. The helpers run with the caller's rights and inherit no handles. | `permission-denied` tests; the `cli_wait` test, with the debug privilege turned off and taken away; the standard-user VM pass (e2e plan 6.3). |
| 2. PID reuse | One handle held per target for the whole call; trees opened before sending, with start times checked against the parent's; an exited child object is refused (npm, Python), and .NET, Rust and Go send to a process object through its own handle. | Tree PID-reuse tests in the C and package suites; `tests/vectors/scenarios.json`. |
| 3. Planted files | The shipped binaries load imports from System32 only (`/DEPENDENTLOADFLAG:0x800`); the .NET package loads `windows_kill.dll` only from its own folders, the app's and System32; helpers are found only next to the library or in a folder the caller names; the packages that unpack files to the per-user folder (Go, Java and Rust) check them byte for byte and refuse a `LOCALAPPDATA` that isn't an absolute path, and a process that runs elevated or with `uiAccess` never uses that folder; the npm package refuses to load its addon from inside an Electron `.asar`, since Electron would load it from a copy in the user's temp folder, and the helpers would be looked for there. | `CMakeLists.txt` (`wk_harden`); .NET's search-path test; the packages' unpack tests; npm's addon-loading tests, and CI's packaged Electron app. |
| 4. Input | Every API argument and struct size is checked before use; an invalid result struct is never written, a valid one only up to its size. Helpers refuse a protocol version other than their own. | Fuzz targets in `fuzz/` (CLI arguments, API arguments, helper folder) under AddressSanitizer; property tests; CodeQL, Coverity, SonarQube, clang-tidy. |
| 5. Tampering | Release files carry GitHub build provenance; packages published by trusted publishing where the registry offers it. | The release workflow (`.github/workflows/release.yml`); `gh attestation verify`. |

Hardening of what ships: Control Flow Guard, CET shadow stacks (x86 and x64), and the System32-only import search, on the library, the helpers and the command line.
