---
name: public-api-abi
description: Assess a change to windows-kill's public surfaces (the C API in include/windows_kill.h, the C++ wrapper, the CLI's flags, --json output and exit codes) for source, ABI and behavioral compatibility, and whether a version change is needed. Use before changing a header, an exported function, a struct, a constant, or CLI behavior.
---

# Public API and ABI

## The surfaces

- **C API:** `include/windows_kill.h`. Its "Compatibility within 4.x" comment is the contract: the ABI is
  fixed at 4.0, later 4.x releases only add.
- **C++ wrapper:** `include/windows_kill.hpp`, header-only C++17 over the C API. Source compatibility only;
  it has no ABI of its own.
- **CLI:** `cli/windows_kill_cli.cpp`: flags, messages that tests match, `--json` names
  (`tests/vectors/result-names.json`) and exit codes. Scripts depend on them, and so does the PowerShell
  module.

## Classify the change

Name each kind that applies; a change can be more than one.

- **Source:** does code written against the old header or wrapper still compile? (A renamed macro or
  function, a changed parameter type or a changed C++ signature breaks it.)
- **ABI:** does a program built against the old header still work with the new DLL, and the reverse? The
  rules: struct fields only at the end (versioned by `struct_size`), constants never change value or get
  reused, new statuses are only errors, unknown flag or method bits are refused. `tests/abi_test.c`
  freezes sizes, offsets, constants and export names.
- **Behavioral:** same signature, different outcome: a status, reason, method order, a default, what gets
  signaled or ended, the CLI's output or exit code. Often the riskiest, and no compiler catches it.

## Checklist

- A new constant, field or function: add its line to `tests/abi_test.c`, and give it an "Added in
  <version>" comment in the header, as the others have.
- A new status or reason: add it to `tests/vectors/result-names.json`, then follow `binding-impact`.
- The header must still compile as plain C11 (`tests/c_header_test.c`) and with the wrapper
  (`tests/cpp_wrapper_test.cpp`).
- CLI output or exit codes: the CMake `cli_*` tests (`tests/cli_expect.cmake`), the copies in
  `scripts/run-vm-tests.ps1`, and the scenarios in `tests/vectors/scenarios.json` may match the old text.
- Docs: README (command line and library), `docs/signals.md` if delivery changed, and a CHANGELOG line.
  During the 4.0 betas a removal is marked "Breaking:" in the CHANGELOG, not deprecated.

## Version

The version lives in `include/windows_kill.h` (`WK_VERSION_*`, `WK_VERSION_PRERELEASE`) and is bumped in
its own `chore(release)` commit at the start of each release branch, in every package at once. A feature or
fix doesn't change it. Say whether the change needs a different version than the branch's:

- during 4.0 betas, breaking changes are allowed but must be called out;
- after 4.0.0, an ABI or source break needs 5.0, an addition a minor release, and a fix a patch.

Ask the maintainer rather than bump it yourself.

## Report

For each surface (C API, C++ wrapper, CLI): unchanged, or source / ABI / behavioral change, with the
evidence (diff lines, tests). Then whether a version change is needed, and why.
