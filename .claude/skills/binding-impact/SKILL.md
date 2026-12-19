---
name: binding-impact
description: Evidence-based assessment of how a change to the C library, the CLI or the shared test vectors affects each windows-kill binding (dotnet, go, java, node, powershell, python, rust), and which checks cover it. Use when changing a status, reason, flag, option, signal, struct, CLI output or default, or when asked what a change means for the packages.
---

# Binding impact

Check the folders first (`ls bindings/`); don't assume the list. A C change doesn't have to touch every
binding: show which ones it reaches, with evidence.

## How each binding reaches the native code (verify before relying on it)

- `dotnet`: P/Invoke in `bindings/dotnet/WindowsKill/Native.cs`.
- `go`: loads `windows_kill.dll` in `bindings/go/kill_windows.go`.
- `java`: JNA in `bindings/java/src/main/java/io/github/elydotdev/windowskill/WkNative.java`.
- `node`: an N-API addon, `bindings/node/addon/addon.cpp`, built from the library's sources.
- `python`: ctypes in `bindings/python/src/windows_kill/_native.py`.
- `rust`: `bindings/rust/src/sys.rs`; `build.rs` compiles the library's sources into the crate.
- `powershell`: runs the CLI with `--json` (`bindings/powershell/WindowsKill/WindowsKill.psm1`), so it
  follows CLI changes, not C API changes.

## Shared vectors

- `tests/vectors/scenarios.json`: scenario tests in all seven bindings (`grep -rl scenarios.json bindings`)
  and `tests/scenarios.ps1` for the CLI.
- `tests/vectors/result-names.json`: checked by the dotnet, go, java, node, python and rust tests (Rust's
  are in `bindings/rust/src/lib.rs`'s test module). PowerShell doesn't read it; it gets the names from the CLI.
- A binding that doesn't use a vector isn't wrong by default: say so as a difference, not a bug.

## Method

1. List what changed in the C API or CLI (the `public-api-abi` skill classifies it).
2. For each binding, `grep` for the affected constant, field, flag or name, and read the mapping code.
3. Mark each binding:
   - **affected:** code must change, with file and line;
   - **covered by vectors:** the shared tests will catch it once the vector is updated;
   - **not affected:** with the reason;
   - **unknown:** what you could not check.
4. Name the checks: `scripts/check.sh <lang>` for each affected binding. Its Windows tests (real processes)
   run only in CI or on Windows; report them as not run here.
5. Each binding's README documents its options and results; list the READMEs to update.
