# windows-kill v2 plan

Status: implemented on the v2 branch. Not yet released.

## 1. Goals

- Send `SIGINT` (Ctrl+C), `SIGBREAK` (Ctrl+Break) and `SIGCLOSE` (close the console) to a process by PID, like POSIX `kill`.
- One native core usable from C, C++, .NET, Rust, Go, Node, and the command line.
- Multiple delivery methods with an ordered fallback chain, so one failing method doesn't fail the whole call.
- No C++ exceptions across the public ABI. Errors are returned as codes. An optional C++ wrapper offers exceptions for those who want them.
- Distributed as a DLL/static library, a CLI, an npm package, and through Chocolatey, winget and Scoop.
- Breaking changes are allowed. Migration notes ship with v2.

## 2. Non-goals

- Non-Windows platforms (the npm package already passes through to `process.kill` there).
- Supporting Windows versions older than 10 / Server 2016. Older systems stay on v1.
- Sending signals to processes the caller cannot open (we report `EPERM`, we don't work around security).

## 3. Repository layout

Single repository, CMake as the only build system.

```
windows-kill/
  CMakeLists.txt              top-level, builds everything below
  include/
    windows_kill.h            public C API (C11-compatible, no C++ in it)
    windows_kill.hpp          optional C++17 wrapper: exceptions, std::string, enums
  src/
    core/                     the strategies, dispatch, error mapping (C++20, internal)
    strategies/
      kernel32_ctrlroutine.cpp
      self_signal_stackwalk.cpp   (legacy method, last resort)
      helper_attach.cpp           (AttachConsole via helper process)
      close_event.cpp
    dll/                      export definitions (.def or __declspec)
  cli/                        windows-kill.exe
  tests/                      unit + Windows integration tests
  bindings/
    node/                     npm package (N-API, node-addon-api)
  packaging/
    chocolatey/               nuspec + tools/chocolateyinstall.ps1
    winget/                   manifest YAML
    scoop/                    manifest JSON
  docs/
```

The Node package depends on the core library built from this tree. It must not vendor a copy of the sources (the v1 npm package did, and it drifted).

## 4. Public C API

Header `windows_kill.h`, C11-compatible.

```c
typedef int32_t wk_signal;   /* fixed-width types, not enums: same size with every compiler and FFI */
enum {
    WK_SIGBREAK = 1,    /* CTRL_BREAK_EVENT, same numbers as the v1 CLI (-1, -2) */
    WK_SIGINT   = 2,    /* CTRL_C_EVENT */
    WK_SIGCLOSE = 3,    /* CTRL_CLOSE_EVENT, to the target only */
    WK_SIGKILL  = 9,    /* TerminateProcess, opt-in */
    WK_SIGTERM  = 15    /* ask the app to close */
};

typedef int32_t wk_status;
enum {
    WK_OK = 0,
    WK_ERR_INVALID_ARGUMENT, WK_ERR_NO_SUCH_PROCESS, WK_ERR_PERMISSION, WK_ERR_NOT_ATTACHED,
    WK_ERR_METHOD_UNAVAILABLE, WK_ERR_SYSTEM,
    WK_REQUESTED              /* posted (SIGTERM); the target may refuse */
};
/* wk_reason likewise: int32_t, WK_REASON_* values */

typedef uint32_t wk_method;   /* WK_METHOD_KERNEL32_LOOKUP, _HELPER_ATTACH, _WINDOW_CLOSE, _TERMINATE */

typedef struct wk_options {
    uint32_t struct_size;     /* sizeof(wk_options); 12 to 4096 accepted, unknown trailing fields must be 0 */
    uint32_t methods;         /* bitmask of wk_method, order fixed by the library; WK_METHOD_DEFAULT: the default set; 0 is invalid */
    uint32_t flags;           /* WK_FLAG_DEBUG_TRACE, _ALLOW_TERMINATE, _ALLOW_CONSOLE_WIDE */
    uint32_t close_end_ms;    /* SIGCLOSE: end the process after its handler, as a console close does */
} wk_options;

typedef struct wk_result {
    uint32_t  struct_size;    /* 0 (the 2.0 layout) or sizeof(wk_result) */
    wk_status status;
    uint32_t  method_used;    /* 0 if none */
    uint32_t  win32_error;
    wk_reason reason;         /* why, for WK_ERR_METHOD_UNAVAILABLE */
    uint32_t  notes;          /* WK_NOTE_* */
} wk_result;

/* Every function is WK_CALL (__cdecl on Windows). Results come back through a pointer, not by value. */
wk_status   wk_send(uint32_t pid, wk_signal sig, const wk_options* opts, wk_result* result);
wk_status   wk_send_handle(void* process, wk_signal sig, const wk_options* opts, wk_result* result);
const char* wk_status_string(wk_status s);
const char* wk_reason_string(wk_reason r);
uint32_t    wk_version(void);
```

The header, `include/windows_kill.h`, is the reference; this is its shape.

Notes:

- `wk_result` replaces both exceptions and string error codes. The Node addon and the CLI both map from it.
- `wk_options` and `wk_result` are versioned by `struct_size`, so fields can be added later without breaking callers. A larger `wk_options` from a newer header is accepted only when the fields this library doesn't know are 0.
- `WK_METHOD_DEFAULT` is a marker bit that the library expands at run time, so the default set can change in a 2.x without rebuilding callers.
- `WK_VERSION_MAJOR`/`MINOR`/`PATCH` in the header are the only place the version is written. CMake reads them for the project version and the Windows version resources.
- The C functions catch every C++ exception; allocation failure is `WK_ERR_SYSTEM` with Win32 error 8.
- `WK_SIGCLOSE` goes through `KERNEL32_LOOKUP` with `CTRL_CLOSE_EVENT`, to the target only. `wk_options.close_end_ms` (CLI `--close-ends-process[=MS]`) ends the process after its handler, as a real console close does.
- The numeric values of signals, statuses and reasons are part of the ABI and never change: bindings in other languages use the numbers. New values are only added at the end.
- The ABI is built for other languages: `__cdecl` stated on every function (32-bit C# assumes stdcall otherwise), fixed-width integers instead of enums, and the result filled through a pointer (Go's `syscall` and some FFIs can't take a struct returned by value).

The C++ wrapper `windows_kill.hpp` (C++17) provides `wk::send(pid, wk::signal::sigint, opts)`, which throws `wk::error` carrying the result (status, method, Win32 error, reason). `wk::try_send` returns the result without throwing. It's header-only and calls the C API, so the core stays exception-free.

## 5. Delivery methods (the fallback chain)

### Invariants

Every method keeps all four. A change that breaks one is a bug, whatever else it fixes.

1. **Never send twice.** The chain moves to the next method only when the current one certainly sent nothing. An attempt that may have sent (a helper timeout, an unreadable or unexpected helper exit code such as a crash) stops the chain and is reported.
2. **Never signal the caller.** No method raises a Ctrl event on a console the caller is on, and the caller's own console is never attached, detached or freed.
3. **Never inject an address for the wrong machine.** A `CtrlRoutine` address is used only in a process that runs the same machine code as the process that found it.
4. **Only the target is signaled,** unless the caller opts in with `WK_FLAG_ALLOW_CONSOLE_WIDE`. A console-wide event is allowed without the flag only when the target is the only process on its console, since it then reaches the target alone.

### Methods

The dispatcher opens the target once per call and keeps that handle open until the call returns, so Windows can't reuse the PID meanwhile. If even that open is refused (some protected processes), the call goes on without it. `wk_send_handle` takes a caller's handle and removes PID reuse entirely.

| Order | Method | Signals | How | Invariant 4 |
|---|---|---|---|---|
| 1 | `KERNEL32_LOOKUP` | INT, BREAK, CLOSE | Thread at `kernelbase!CtrlRoutine` in the target, with the event as its parameter. The address comes from the export; where `CtrlRoutine` isn't exported, the native helper finds it (the start address of its own Ctrl handler thread) and injects. That costs a helper launch per send, on such builds only; none is known today, so the address isn't passed back and cached. A 32-bit target of a 64-bit caller goes through `wk-helper-x86.exe` | Target only |
| 2 | `HELPER_ATTACH` | INT, BREAK | Helper attaches to the target's console and calls `GenerateConsoleCtrlEvent` | Refused unless the target is alone on its console or `WK_FLAG_ALLOW_CONSOLE_WIDE` is set |
| 3 | `WINDOW_CLOSE` | TERM | `WM_CLOSE` to the target's own top-level windows; for a console app without one, a target-only `CTRL_CLOSE_EVENT` (through `KERNEL32_LOOKUP`, only when that method is enabled) instead | Target only |
| 4 | `TERMINATE` | KILL | `TerminateProcess`, opt-in with `WK_FLAG_ALLOW_TERMINATE` | Target only |

Removed before 2.0, with their bits reserved: `WK_METHOD_CLOSE_WINDOW` (0x04, `WM_CLOSE` to the console window: console-wide, ignored by ConPTY, intermittent on Windows 10; `KERNEL32_LOOKUP` with `close_end_ms` replaces it) and `WK_METHOD_STACKWALK` (0x08, now the helper's address fallback inside `KERNEL32_LOOKUP`), with `WK_FLAG_ALLOW_STACKWALK` and `WK_FLAG_ALLOW_CLOSE_WINDOW`. `wk_warm_up` is removed too: the `CtrlRoutine` address is cached on the first send, so there is nothing to warm up. Any method or flag bit not defined, reserved ones included, is refused with `WK_ERR_INVALID_ARGUMENT`.

### Helper protocol

`wk-helper-<arch>.exe <protocol> <mode> <target_pid> <event> <caller_pid> [close_end_ms]`. The first argument is the protocol version. A helper that doesn't speak the library's version refuses before doing anything, and the library reports `WK_REASON_HELPER_MISMATCH`. Helpers are copied by hand next to the library, so a stale helper is a realistic case.

Every exit path of the helper ends in one of its own codes (protocol 3), listed in `src/common/helper_codes.hpp`:

| Code | Meaning |
|---|---|
| `0xFFFB0000` | Sent |
| `0xFFFB0001` | Sent; a process joined the console during the send (target-only console mode) and may have received it: `WK_NOTE_OTHERS_MAY_HAVE_RECEIVED` |
| `0xFFFC0000 \| err` | An error before anything was sent |
| `0xFFFD0000 \| err` | A close was sent; ending the process afterwards failed |
| `0xFFFE0000 \| err` | AttachConsole failed; nothing sent |
| `0xFFFF0001`, `…05`, `…06` | Refused: caller shares the console, others on the console, CtrlRoutine elsewhere in the target |
| `0xFFFF0004` | Protocol version mismatch. Never changes, in any version |

The low half of a marked code is never 0: an error whose low 16 bits are 0 is written as `ERROR_GEN_FAILURE` (31). The library's decoder accepts only these exact values and ranges. Anything else, including 0, 1 and bare Win32 errors, decodes as unknown, and the chain stops. A helper ended from outside (`taskkill /F` and Task Manager exit with 1, a closed job, the library's own timeout) may already have sent the signal, so it can't cause a second send.

Nothing else produces these codes: the helper runs only its own code and Windows, nothing in it raises an exception whose code starts with `0xFFF`, and crashes end it with `0xC...` codes (an unhandled C++ exception with `0xE06D7363`).

What's left: a process outside choosing exactly one of the helper's codes when ending it, and a process joining the console in target-only mode, which is detected and reported as a note rather than prevented (Windows has no "signal only if alone" call). The target-only check compares the console's process list by PID before the send and again after the delivery wait. A pipe was considered for both and isn't needed.

### Rules

1. **Report what happened.** `wk_result.method_used` says which method delivered; `reason` says why nothing could be. `WK_FLAG_DEBUG_TRACE` writes each attempt to stderr.
2. **The method list is data.** Adding a method means adding a row and a source file, not changing the dispatcher.

## 6. Issue and PR mapping

| Issue / PR | Status in v2 |
|---|---|
| #14 Server 2022 update breaks `-SIGINT` (EPERM / hang) | Addressed by `HELPER_ATTACH`. Reproduce on Server 2022 before closing. |
| #9 May 2020 update: `checkAddressIsNotNull` | Same as #14. The issue #9 `GetProcAddress` comment is the first method. |
| #9 `CreateRemoteThread: Access denied` (32-bit to 64-bit) | Report bitness mismatch explicitly as `WK_ERR_PERMISSION` or a dedicated code, and document the 32/64-bit rule. |
| #9 "Terminate batch job (y/n)" | Inherent to Ctrl+C in a batch. Document the `call` workaround from the issue. |
| #9 exit codes (0 on success) | Done: CLI exit codes follow the `wk_status` table (0 = OK). |
| #5 crash in CMD `start /min` child | Likely resolved by `HELPER_ATTACH` (no self-signal). Test it. |
| #6 silent no-op on Chocolatey 1.1.4 | Needs a repro. The v2 trace flag should show which method ran. |
| #3 "Insufficient memory to exec command" | Needs a repro. The v2 error code `WK_ERR_SYSTEM` should carry the Win32 error. |
| #10 CTRL_CLOSE_EVENT | Implemented as `WK_SIGCLOSE`: a `CtrlRoutine` thread with `CTRL_CLOSE_EVENT`, measured on Windows 10, 11 and Server 2016 to 2025, classic and pseudo consoles. |
| #11 MinGW support | Done by the CMake build. Ship MinGW-built `.a` alongside MSVC `.lib`. |
| #12 Batch prompt (same as #9's comment) | Document. Not fixable from the library. |
| PR #13 (close event) | Superseded by `WK_SIGCLOSE`. Credit the author in the changelog. |
| #4 "More sigs to come" | Covered by the new close signal. |
| #2 warm-up | Not needed in v2: the `CtrlRoutine` address is cached on the first send. `wk_warm_up` is removed. |
| Node #1 Node 12 build, #5 Node 14.16 build | Moot: N-API, no NAN. |
| Node #2 appveyor | Replaced by GitHub Actions. |
| Node #3 Electron prebuilds | N-API prebuilds work in Electron. Verify. |
| Node #4 node-addon-api | Done by design. |
| Node #6 enhancement | Review when the package is out. |

## 7. Node package (v2)

- Native addon on **N-API** via `node-addon-api`. Built with `cmake-js`, and `prebuildify` for prebuilt binaries.
- Prebuilt targets: `win32-x64`, `win32-ia32`, `win32-arm64`.
- No install script, no `node-pre-gyp`, no `nan`. Node version floor is set when the npm work starts.
- The addon is a thin layer over `wk_send`. It throws `Error` objects with a `code` property (`ESRCH`, `EPERM`, `EINVAL`, ...) that match Node's `process.kill` errors.
- Keep the v1 API surface: `require('windows-kill')()`, `replaceNodeKill`, `warmUp`. Add `methods` and `debug` options.
- Non-Windows: the package exports `process.kill` unchanged.
- Tests: an ava or `node:test` suite that runs on `windows-latest` in CI, plus a non-Windows suite.
- **Deferred.** The npm package lives in its own repository and will be planned after the core is finalized.

## 8. Packaging and distribution

- **GitHub Releases:** zip per arch with `windows-kill.exe`, `windows-kill.dll`, the import `.lib`, the static `.lib`, the `.a` for MinGW, the headers, and `LICENSE`. Checksums published.
- **Chocolatey:** nuspec with the release zip URL and SHA256, `chocolateyinstall.ps1` that adds the shim. Keep the package id `windows-kill`.
- **winget:** manifest submitted to `microsoft/winget-pkgs`. Automate with `wingetcreate` in the release workflow.
- **Scoop:** optional, JSON manifest in a bucket.
- **npm:** deferred to the separate npm repository (see section 7).

## 9. Build and CI

- CMake 3.21+. Presets for `msvc-x64`, `msvc-x86`, `msvc-arm64`, and `mingw-x64`.
- C++20 for the implementation (MSVC 2022 and GCC 13+ both support it). The public C header stays C11.
- Warnings as errors on CI, `/W4` for MSVC, `-Wall -Wextra -Wpedantic` for GCC.
- GitHub Actions, all on Windows runners where Windows behavior matters:
  - MSVC x64, x86, arm64 build and unit tests.
  - MinGW x64 build and unit tests (MSYS2 environment).
  - Integration tests on `windows-2022` and `windows-2025`, with a matrix of child launch styles (direct, `cmd /c start /min`, batch file, new console, no console).
  - npm build and tests on Windows, with prebuildify.
  - Lint job for formatting (clang-format) on Linux.
- Release workflow builds once, uploads artifacts, publishes to npm, creates the GitHub release, and generates the winget manifest.

## 10. Testing strategy

- **Unit tests** for pure logic: the dispatcher order, status mapping, option struct validation, and error-to-string tables. These run on Linux/WSL with a stubbed Win32 layer where possible.
- **Integration tests** (Windows only): a test child that installs a Ctrl handler and writes a marker file, then exits. The parent sends each signal and checks the marker and the exit code. One test per method, forcing that method through `wk_options.methods`, so a broken method can't hide behind a fallback.
- **Regression tests** for each issue in section 6 that has a repro.
- Manual checks on real machines for anything CI can't cover (the Server 2022 update case in #14).

## 11. Milestones

1. **M0: Decisions.** Answer the open questions below.
2. **M1: Core skeleton.** CMake build, public header, dispatcher, status mapping, `wk_send` returning `WK_ERR_METHOD_UNAVAILABLE` for now. Unit tests pass on MSVC and MinGW.
3. **M2: Methods.** Port `STACKWALK` from v1 as the reference, add `HELPER_ATTACH`, then `KERNEL32_LOOKUP` behind a test gate. Integration tests per method.
4. **M3: Close path.** `WK_SIGCLOSE` via `CTRL_CLOSE_EVENT` in the target (first built on `CLOSE_WINDOW`, removed before 2.0). Test the console apps listed in #10.
5. **M4: CLI.** `windows-kill.exe` on the C API, same flags as v1 plus `--method` and `--trace`, with exit codes from `wk_status`.
6. **M5: C++ wrapper.** `windows_kill.hpp` with exceptions, tested against the C API.
7. **M6: Node addon.** N-API package, prebuilds, tests on Windows CI.
8. **M7: Packaging** (npm excluded; deferred). Release zips, Chocolatey, winget, Scoop, npm publish. Verify installs on a clean Windows VM.
9. **M8: Docs and migration.** README, `docs/migration-from-v1.md`, changelog, close the issues listed in section 6.

## 12. Decisions

Answered:

1. **Minimum Windows:** Windows 10 / Server 2016. Windows 10 and 11 together are about 92–98% of desktops (StatCounter, Steam, mid-2026). Windows 7 is about 1%, so it is out of scope. Server 2016 still shows about 20% of monitored servers in one 2026 survey, and its extended support ends 12 January 2027.
2. **C++ standard:** C++20 for the implementation.
3. **Repository:** `ElyDotDev/windows-kill`.
4. **Method order:** `KERNEL32_LOOKUP` first (target only), `HELPER_ATTACH` second and console-wide only where invariant 4 allows (section 5). This reverses the first plan, which put `HELPER_ATTACH` first because it uses documented APIs only. The probe test (`ctrl_routine_probe`) catches a change to `CtrlRoutine`, and target-only delivery is what v1 did. Cost: a target's child processes no longer get Ctrl+C with it (`npm run`, batch wrappers); `WK_FLAG_ALLOW_CONSOLE_WIDE` restores that. Noted in the migration guide.
5. **SIGCLOSE:** included in v2.0.

Deferred:

6. **npm package** (name, version, Node floor): moves to the separate npm repository, to be planned after the core is finalized.

## 13. Risks

- **`KERNEL32_LOOKUP`** relies on `CtrlRoutine`, which is undocumented. Where it isn't exported, the helper finds it from a Ctrl event on its own console; `ctrl_routine_probe` checks both agree. A change to how Windows starts Ctrl handler threads would break both.
- **Remote threads** need thread-creation access (an elevated target refuses a caller that isn't elevated) and may be flagged by antivirus or EDR tools. The helper fallback then needs `WK_FLAG_ALLOW_CONSOLE_WIDE` unless the target is alone on its console.
- **Windows Server regressions** (#14) can't be reproduced on hosted CI runners with every update. Keep a manual test host for Server 2022.
- **Electron and Node ABI** changes are mostly handled by N-API, but Electron prebuilds still need a separate check.
- **Code signing:** Chocolatey and winget don't require it, but antivirus may flag a process-injecting DLL. Sign release binaries if you can.
