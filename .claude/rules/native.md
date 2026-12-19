---
paths:
  - "src/**"
  - "include/**"
  - "cli/**"
---

# Native code (C API, helpers, CLI)

- **`wk_result` is zeroed by the caller** (`wk_result r = {0};`). A garbage `struct_size` makes the call
  return `WK_ERR_INVALID_ARGUMENT` with nothing sent, which looks like a bad PID or signal. Tests, examples
  and bindings must zero it; structs grow only at the end, versioned by `struct_size`.
- **Helper directory:** `wk_set_helper_dir` is process-wide, takes only an absolute path, and refuses
  `\\?\` and `\\.\` device paths. The helpers there run with the caller's rights, so only trusted accounts
  may write to that folder. Bindings that unpack helpers to a per-user cache must not do so in an elevated
  process.
- **Helper protocol:** a change to the helper's arguments or exit codes means bumping the protocol version
  in `src/common/helper_codes.hpp`. `kHelperProtocolMismatch` (0xFFFF0004) never changes.
- **Hardening:** every Windows binary goes through `wk_harden` in `CMakeLists.txt` (`/guard:cf`,
  `/DEPENDENTLOADFLAG:0x800`, `/CETCOMPAT` except ARM). Keep new targets on it.
- **Public surface:** a change to `include/`, an exported function or a CLI flag, output or exit code is a
  public change: use the `public-api-abi` skill.
- Checks: `scripts/check.sh c` (Linux and MinGW builds, clang-format, clang-tidy). Windows behavior needs a
  Windows run (CI, `ctest` in a desktop session, or the `vm-tests` skill).
