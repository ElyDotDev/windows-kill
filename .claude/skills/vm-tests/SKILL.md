---
name: vm-tests
description: Run windows-kill's existing Windows VM test workflow (scripts/run-vm-tests.sh with scripts/run-vm-tests.ps1) and report its outcome per VM as passed, failed, unavailable, interrupted or not run. Use when asked to test a build on the Windows VMs, or to read a VM test run's output. Always ask the maintainer before starting a run.
---

# VM tests

Use the existing scripts as they are. `WK_VMS` picks the VMs; there is no option to pick tests: don't invent
one, and don't edit `scripts/vm-hosts.txt`, SSH settings, keys or the VMs' setup.

## Before a run: ask

State what will happen and on which VMs, then wait for an explicit yes. A run, on every VM listed in
`scripts/vm-hosts.txt` (git-ignored; its format is in `scripts/vm-hosts.example.txt`), or only on those that
`WK_VMS` names:

- creates `C:\wk\<branch>-<hash>`, the current branch's own folder (`feat/x` is `feat-x-` and 8 hex digits of
  the name's SHA-256), or empties the one an earlier run left. Folders without the hash are from older
  versions of the script, and no run uses or empties them, except `C:\wk\handlers`: `tests/handlers/run-vm.sh`
  uses it. Only the maintainer deletes any of them;
- ends the scheduled task `wk_tests` and force-stops every process running from `C:\wk\`, any branch's;
- copies the binaries, `run-vm-tests.ps1` and `tests/vectors` (for the unit tests' vector checks) there;
- creates or replaces the scheduled task `wk_tests`, which runs the tests in the logged-on user's desktop
  session (`/IT`). The tests start their own child programs and send them real Ctrl events and window
  closes.
- deletes the task and ends what still runs from `C:\wk\` afterwards; the binaries and the outputs
  (`test-out-<name>.txt` in that folder) stay.

One run at a time: a run started from another worktree waits for the first ("another VM run is going on"). A
branch without this lock doesn't wait and would end the other run, so merge `release/<version>` or `develop`
into it first.

## The run

1. Build the trees (local, no processes signaled): `scripts/check.sh c` makes `out/check-mingw` (x64) and
   `out/check-mingw32` (x86). The script takes the top-level `*.exe` and `*.dll` of a flat MinGW tree;
   Visual Studio trees (`Release\` subfolders) don't fit.
2. Run, after the yes:
   `WK_KEY='<Windows path of the VM key>' scripts/run-vm-tests.sh out/check-mingw out/check-mingw32`
   - `WK_KEY` comes from the maintainer or their environment. Never read, print or copy the key itself.
   - `WK_SSH_DIR` (where `ssh.exe` and `scp.exe` are) and `WK_VM_JOBS` (how many VMs at once) are optional.
   - `WK_VMS=wk-win11` runs only that VM; separate several names with commas or spaces. A name that isn't in
     the hosts file is an error, and nothing is sent. A release needs a run on every VM, without `WK_VMS`.
   - Without the x86 tree, no x86 test runs: say so.
3. It takes several minutes. Run it in the background and wait for it to exit; don't poll it.

Print VM names and outcomes, not addresses or account details, unless the maintainer asks.

## Reading the result

Each VM's block has `MACHINE:` and `BUILD:` lines, one line per test (`PASS`, `FAIL` or `TIMEOUT`, with exit
code and time), skipped checks, `time:` lines with the time of each part (`cli_tree` gives them), and for a
failure its `FAILED` lines and last output lines; then `SUMMARY:`. The `== overview` section has one line per VM.

The exit code alone can't be trusted: 1 means a test failed, a VM didn't finish **or** its task may
still be there (2 is a setup error, such as no hosts file, no binaries or an unknown name in `WK_VMS`). Quote each
VM's overview line, and classify each VM:

- **passed:** `SUMMARY: N passed, 0 failed, 0 timed out, of N; K with skipped checks`. Say "passed the VM
  subset (N tests)", and list the skipped checks.
- **failed:** a `SUMMARY` with failures or timeouts; name each `FAIL` or `TIMEOUT` test and quote its
  `FAILED` lines.
- **unavailable:** `cannot reach`, `<user> is not logged on`, `could not empty`, `copy failed` or `could not start
  the tests`, shown as `did not finish` in the overview. Not a test failure.
- **cleanup not confirmed:** `could not confirm that the task wk_tests is deleted` after a `SUMMARY`: report the
  test result, and that the task may still be on the VM (it wasn't deleted, or the connection failed). Without a
  `SUMMARY` it was the cleanup before the run, and no test ran: **unavailable**.
- **interrupted:** the run stopped (exit 129, 130 or 143, or no overview): the suite may still be running on the
  VMs, until it ends or the next run ends it. Or a VM printed `not-finished` (no result within about an hour).
- **not run:** a VM not in the hosts file, or named in the overview's `left out by WK_VMS` line; x86 tests
  with no line in the output, and everything outside the fixed subset in `scripts/run-vm-tests.ps1`. CTest
  (`CMakeLists.txt`) also has `service`, `scenarios`, `cli_version` and `cli_*` usage tests that the VM script
  leaves out (its description says why); every binding's tests are outside it too.

Never describe a passing run as "all Windows tests passed": it is the VM subset, on those VMs, for that
build.
