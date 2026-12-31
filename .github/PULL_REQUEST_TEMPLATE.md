<!--
The title follows Conventional Commits, at most 100 characters: fix(python): end the wait on Ctrl+C
Found a security problem? Don't open a pull request: see SECURITY.md.
More: https://github.com/ElyDotDev/windows-kill/blob/develop/CONTRIBUTING.md
-->

## What changed and why
<!-- One or two lines. Link the issue if there is one: Fixes #123. -->


## Checks
<!-- Run the scripts for the languages you touched (c for C and C++, powershell for .ps1 files, also in tests/), and name them. Put "n/a" next to a line that doesn't apply. -->

- [ ] `scripts/format.sh` and `scripts/check.sh` pass. Languages:
- [ ] A test covers the new or fixed behavior
- [ ] A line in `CHANGELOG.md` under the newest version, if a user or contributor would notice the change

Tested on Windows:
<!-- The Windows version and what you ran, "no, CI covers it", or "not needed". CI runs the tests that need real Windows processes. -->

## Impact
<!-- What changes for users, or "none". Say if something breaks. -->

- C API and ABI (`include/`):
- Command line (options, `--json`, exit codes):
- Packages (`bindings/`), and which:
