---
paths:
  - "bindings/**"
---

# Language bindings

- Bindings are thin: behavior lives in the C library, and each binding maps its results and options. Ask
  before adding logic that only one binding would have.
- Status and reason names come from `tests/vectors/result-names.json`, in each binding's own case. Its
  tests check the mapping against that file (PowerShell gets the names from the CLI's `--json` instead).
- Shared scenarios: `tests/vectors/scenarios.json` is run by every binding's scenario test and by
  `tests/scenarios.ps1` for the CLI. A new scenario goes there, not in one binding's tests.
- Each binding's README documents its API; keep it in step with the code.
- During the 4.0 betas an API is removed outright, not deprecated (only npm's 0.3 interface keeps
  deprecation warnings).
- Checks: `scripts/check.sh <lang>` for the binding you touched. Tests that signal real processes run only
  on Windows (CI); say so rather than report them as passed.
