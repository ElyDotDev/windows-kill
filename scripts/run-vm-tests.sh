#!/usr/bin/env bash
# Copies a Windows build to test VMs and runs the test suite on each one, in its desktop session.
#
# Usage: scripts/run-vm-tests.sh <build-dir> [x86-build-dir]
#   <build-dir>      a Windows (MinGW) build tree from this repo, e.g. out/mingw
#   [x86-build-dir]  optional 32-bit build tree; its wk-helper-x86.exe is copied too
#
# Needs WSL with Windows' OpenSSH client (ssh.exe, scp.exe) and a key the VMs accept. Set:
#   WK_SSH_DIR   folder with ssh.exe and scp.exe   (default /mnt/c/Windows/System32/OpenSSH)
#   WK_KEY       Windows path of the private key    (default C:\Users\<you>\.ssh\wk_vm_key)
#   WK_VM_JOBS   how many VMs run at once            (default: all of them; 1 runs them one by one)
#   WK_VMS       the VMs to run on, by name, separated by commas or spaces (default: every VM in the file)
# The VMs are listed in scripts/vm-hosts.txt (not committed), one per line: "<name> <user>@<ip>". A worktree
# without the file uses the main checkout's.
# The VMs run in parallel. Results are printed per VM, in the file's order, once all are done (each test's
# status and time, the checks it skipped, and for a failure its FAILED lines and the end of its output),
# then an overview line per VM, and the VMs that WK_VMS left out. Each branch has its own folder on the VMs,
# C:\wk\<branch>-<hash of its name>, emptied at the start of its run; it keeps test-results.txt and every test's full
# output in test-out-<name>.txt. Exits 1 if a test failed, a VM didn't finish, or its task may still be there.
# The suite runs as the scheduled task wk_tests, deleted at the end. After an interrupted run it may go on on the
# VMs, but never starts by itself; the next run ends and deletes it.
# One run at a time, across all worktrees of this clone: a second one waits. The suites share each VM's desktop
# session, and some tests measure time.

set -u
here="$(cd "$(dirname "$0")" && pwd)"
build="${1:?usage: run-vm-tests.sh <build-dir> [x86-build-dir]}"
x86="${2:-}"
ssh_dir="${WK_SSH_DIR:-/mnt/c/Windows/System32/OpenSSH}"
key="${WK_KEY:?set WK_KEY to the Windows path of the VM key, e.g. C:\\Users\\you\\.ssh\\wk_vm_key}"
git_dir="$(git -C "$here" rev-parse --path-format=absolute --git-common-dir)" || exit 2
hosts="$here/vm-hosts.txt"
[[ -f "$hosts" ]] || hosts="$git_dir/../scripts/vm-hosts.txt"
[[ -f "$hosts" ]] || { echo "missing $hosts (one line per VM: <name> <user>@<ip>)"; exit 2; }

# The branch as a folder name: feat/x is feat-x-<hash>. The hash keeps apart names that would read the same (feat-x, a
# long name cut, another case) and the folder of tests/handlers/run-vm.sh. At most 40, since schtasks /TR takes 261
# characters.
branch="$(git -C "$here" branch --show-current)"
[[ -n "$branch" ]] || branch="$(git -C "$here" rev-parse --short HEAD)" # a detached HEAD
slug="$(printf '%s' "$branch" | tr -c 'A-Za-z0-9' '-' | cut -c1-31)-$(printf '%s' "$branch" | sha256sum | cut -c1-8)"
dir="C:\\wk\\$slug"
scp_dir="C:/wk/$slug"

ssh_() { "$ssh_dir/ssh.exe" -n -i "$key" -o BatchMode=yes -o ConnectTimeout=10 "$@"; }
scp_() { "$ssh_dir/scp.exe" -i "$key" -o BatchMode=yes "$@"; }

files=()
while IFS= read -r f; do files+=("$f"); done < <(find "$build" -maxdepth 1 \( -name '*.exe' -o -name '*.dll' \) ! -name 'wk-helper-x86.exe')
[[ "${#files[@]}" -gt 0 ]] || { echo "no binaries in $build"; exit 2; }
vectors="$(cd "$here/../tests/vectors" && pwd)" || exit 2

# Ends and deletes the VM's task, of any branch, then ends its test processes and waits until they have exited: they
# would disturb the next run, and a process lets go of its files only then. The task first, or it starts more.
# Fails, and says so, if the task is still there or the VM can't be reached.
task_left="could not confirm that the task wk_tests is deleted"
# shellcheck disable=SC2016 # the $ are PowerShell's, expanded on the VM
stop_suite() {
    ssh_ "$1" 'schtasks /End /TN wk_tests >nul 2>&1 & schtasks /Delete /TN wk_tests /F >nul 2>&1 & powershell -NoProfile -Command "$p = Get-Process | Where-Object { $_.Path -like \"C:\wk\*\" }; $p | Stop-Process -Force -ErrorAction SilentlyContinue; $p | Wait-Process -Timeout 15 -ErrorAction SilentlyContinue" & schtasks /Query /TN wk_tests >nul 2>&1 && exit 1 || exit 0' >/dev/null 2>&1 \
        || { echo "  $task_left; the next run tries again"; return 1; }
}

# One VM: copy, start the suite in its desktop session, wait for the results. Output goes to stdout.
run_vm() {
    local name="$1" target="$2"
    local user="${target%@*}" errors
    echo "== $name ($target)"
    ssh_ "$target" "powershell -NoProfile -Command \"New-Item -ItemType Directory -Force $dir | Out-Null\"" >/dev/null 2>&1 \
        || { echo "  cannot reach $target"; return; }
    # The suite runs as a task in the user's desktop session (/IT), which never starts without one
    # (right after a reboot, say, before the user is logged on). A disconnected session (the VM's
    # console window closed) is still logged on, and the task runs in it.
    ssh_ "$target" "query user $user 2>nul | findstr /i /r \"Active Disc\" >nul" >/dev/null 2>&1 \
        || { echo "  $user is not logged on; log it on and run again"; return; }
    stop_suite "$target" || return # an interrupted run may still be going on there
    # Empty the folder, so no x86 test of an older build runs. A file can stay locked for a moment after its
    # process ends: a few tries, here and in the copy.
    # shellcheck disable=SC2016 # the $ are PowerShell's, expanded on the VM
    ssh_ "$target" 'powershell -NoProfile -Command "for($i=0;$i -lt 5 -and (Test-Path '"$dir"'\*);$i++){ if ($i) { Start-Sleep -Seconds 2 }; Remove-Item -Recurse -Force '"$dir"'\* -ErrorAction SilentlyContinue }; exit [int](Test-Path '"$dir"'\*)"' >/dev/null 2>&1 \
        || { echo "  could not empty $dir"; return; }
    scp_ "${files[@]}" "$here/run-vm-tests.ps1" "$target:$scp_dir/" >/dev/null 2>&1 \
        || { sleep 5; scp_ "${files[@]}" "$here/run-vm-tests.ps1" "$target:$scp_dir/" >/dev/null; } \
        || { echo "  copy failed"; return; }
    # The unit tests' vector checks read them from <dir>\vectors (run-vm-tests.ps1 points WK_VECTORS_DIR there).
    scp_ -r "$vectors" "$target:$scp_dir/" >/dev/null || echo "  could not copy tests/vectors; the unit tests skip their checks"
    if [[ -n "$x86" ]] && [[ -f "$x86/wk-helper-x86.exe" ]]; then
        scp_ "$x86/wk-helper-x86.exe" "$target:$scp_dir/" >/dev/null
        [[ -f "$x86/wk_ctrl_routine_probe.exe" ]] && scp_ "$x86/wk_ctrl_routine_probe.exe" "$target:$scp_dir/wk_ctrl_routine_probe_x86.exe" >/dev/null
        [[ -f "$x86/wk_ctrl_child.exe" ]] && scp_ "$x86/wk_ctrl_child.exe" "$target:$scp_dir/wk_ctrl_child_x86.exe" >/dev/null
        [[ -f "$x86/wk_tree_node.exe" ]] && scp_ "$x86/wk_tree_node.exe" "$target:$scp_dir/wk_tree_node_x86.exe" >/dev/null
        if [[ -f "$x86/wk_gui_test.exe" ]]; then
            ssh_ "$target" "powershell -NoProfile -Command \"New-Item -ItemType Directory -Force $dir\\x86 | Out-Null\"" >/dev/null
            scp_ "$x86/wk_gui_test.exe" "$x86/wk-helper-x86.exe" "$x86"/*.dll "$target:$scp_dir/x86/" >/dev/null
        fi
    fi
    # 00:00 has passed, so the task never starts by itself. schtasks warns about that on stderr: shown only if it fails.
    errors="$(ssh_ "$target" "schtasks /Create /TN wk_tests /TR \"powershell -NoProfile -ExecutionPolicy Bypass -File $dir\\run-vm-tests.ps1 -Dir $dir\" /SC ONCE /ST 00:00 /RU $user /IT /F >nul && schtasks /Run /TN wk_tests" 2>&1 >/dev/null)" \
        || { echo "  could not start the tests: ${errors//$'\r'/}"; stop_suite "$target"; return; }
    # The run takes a few minutes; poll the results file.
    # shellcheck disable=SC2016 # the $ are PowerShell's, expanded on the VM
    ssh_ "$target" 'powershell -NoProfile -Command "for($i=0;$i -lt 600;$i++){ if (Test-Path '"$dir"'\test-results.txt) { if (Select-String -Path '"$dir"'\test-results.txt -Pattern ^CTEST -Quiet) { break } }; Start-Sleep -Seconds 6 }; if (Test-Path '"$dir"'\test-results.txt) { Get-Content '"$dir"'\test-results.txt } else { echo not-finished }"' 2>&1 | tr -d '\r' | sed 's/^/  /'
    stop_suite "$target"
}

vms="${WK_VMS:-}"
read -rd "" -a wanted <<< "${vms//,/ }" # -d "": to the end, not only the first line
names=()
targets=()
left_out=()
known=" "
while read -r name target <&3; do
    [[ -z "${name:-}" ]] && continue
    case "$name" in \#*) continue ;; esac
    known+="$name "
    if [[ -n "$vms" && " ${wanted[*]} " != *" $name "* ]]; then
        left_out+=("$name")
        continue
    fi
    names+=("$name")
    targets+=("$target")
done 3< "$hosts"
for name in "${wanted[@]}"; do
    [[ "$known" == *" $name "* ]] || { echo "WK_VMS: no VM named $name in $hosts; it has:$known"; exit 2; }
done
[[ "${#names[@]}" -gt 0 ]] || { echo "no VMs: none in $hosts, or no name in WK_VMS"; exit 2; }

jobs_max="${WK_VM_JOBS:-${#names[@]}}"
case "$jobs_max" in '' | *[!0-9]*) echo "WK_VM_JOBS must be a positive number"; exit 2 ;; esac
jobs_max=$((10#$jobs_max)) # decimal: [[ -ge ]] would read 08 as a bad octal number
[[ "$jobs_max" -gt 0 ]] || { echo "WK_VM_JOBS must be a positive number"; exit 2; }

exec 9> "$git_dir/vm-tests.lock"
flock -n 9 || { echo "another VM run is going on; waiting for it to end"; flock 9; }

out_dir="$(mktemp -d)"
trap 'rm -rf "$out_dir"' EXIT
# Each background job gets its own process group (set -m). Ctrl+C reaches only the terminal's
# foreground group, so it never gets to the jobs; on Ctrl+C, SIGTERM or a closed terminal the trap
# ends exactly those groups (each job and its ssh/scp), not whatever started this script. A job left
# behind would hold the lock. Exits 130, 143 or 129, as the signal would.
set -m
# shellcheck disable=SC2317 # called from the traps below
stop_jobs() { trap - INT TERM HUP; for p in $(jobs -p); do kill -- "-$p" 2>/dev/null; done; exit "$1"; }
trap 'stop_jobs 130' INT
trap 'stop_jobs 143' TERM
trap 'stop_jobs 129' HUP
echo "running ${#names[@]} VM(s), up to $jobs_max at once, in $dir"
running=0
for i in "${!names[@]}"; do
    if [[ "$running" -ge "$jobs_max" ]]; then
        wait -n
        running=$((running - 1))
    fi
    # set -m drops bash's automatic /dev/null stdin for background jobs; give it back, so ssh.exe or
    # scp.exe can't stop a job by reading the terminal.
    run_vm "${names[$i]}" "${targets[$i]}" < /dev/null > "$out_dir/$i.txt" 2>&1 &
    running=$((running + 1))
done
wait
for i in "${!names[@]}"; do
    cat "$out_dir/$i.txt"
    echo
done
# One line per VM: its Windows, then the counts; a VM without a SUMMARY didn't finish. Exits 1 if any VM
# failed a test, didn't finish or may have kept its task, so a script can tell.
echo "== overview"
failed=0
for i in "${!names[@]}"; do
    machine="$(sed -n 's/^  MACHINE: \([^,]*\),.*/\1/p' "$out_dir/$i.txt")"
    summary="$(sed -n 's/^  SUMMARY: //p' "$out_dir/$i.txt")"
    left="$(grep -o "^  $task_left" "$out_dir/$i.txt")"
    printf '  %-16s %-55s %s\n' "${names[$i]}" "${machine:-?}" "${summary:-did not finish}${left:+; $task_left}"
    if [[ -z "$summary" || -n "$left" ]] || ! grep -q ' 0 failed, 0 timed out,' <<< "$summary"; then failed=1; fi
done
[[ "${#left_out[@]}" -eq 0 ]] || echo "  not run, left out by WK_VMS: ${left_out[*]}"
exit "$failed"
