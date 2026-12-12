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
# The VMs are listed in scripts/vm-hosts.txt (not committed), one per line: "<name> <user>@<ip>".
# The VMs run in parallel. Results are printed per VM, in the file's order, once all are done (each test's
# status and time, the checks it skipped, and for a failure its FAILED lines and the end of its output),
# then an overview line per VM. Each VM keeps C:\wk\test-results.txt and every test's full output in
# C:\wk\test-out-<name>.txt. Exits 1 if a test failed or a VM didn't finish.

set -u
here="$(cd "$(dirname "$0")" && pwd)"
build="${1:?usage: run-vm-tests.sh <build-dir> [x86-build-dir]}"
x86="${2:-}"
ssh_dir="${WK_SSH_DIR:-/mnt/c/Windows/System32/OpenSSH}"
key="${WK_KEY:?set WK_KEY to the Windows path of the VM key, e.g. C:\\Users\\you\\.ssh\\wk_vm_key}"
hosts="$here/vm-hosts.txt"
[[ -f "$hosts" ]] || { echo "missing $hosts (one line per VM: <name> <user>@<ip>)"; exit 2; }

ssh_() { "$ssh_dir/ssh.exe" -n -i "$key" -o BatchMode=yes -o ConnectTimeout=10 "$@"; }
scp_() { "$ssh_dir/scp.exe" -i "$key" -o BatchMode=yes "$@"; }

files=()
while IFS= read -r f; do files+=("$f"); done < <(find "$build" -maxdepth 1 \( -name '*.exe' -o -name '*.dll' \) ! -name 'wk-helper-x86.exe')
[[ "${#files[@]}" -gt 0 ]] || { echo "no binaries in $build"; exit 2; }

# One VM: copy, start the suite in its desktop session, wait for the results. Output goes to stdout.
run_vm() {
    local name="$1" target="$2"
    local user="${target%@*}"
    echo "== $name ($target)"
    ssh_ "$target" 'powershell -NoProfile -Command "New-Item -ItemType Directory -Force C:\wk | Out-Null"' >/dev/null 2>&1 \
        || { echo "  cannot reach $target"; return; }
    # The suite runs as a task in the user's desktop session (/IT), which never starts without one
    # (right after a reboot, say, before the user is logged on). A disconnected session (the VM's
    # console window closed) is still logged on, and the task runs in it.
    ssh_ "$target" "query user $user 2>nul | findstr /i /r \"Active Disc\" >nul" >/dev/null 2>&1 \
        || { echo "  $user is not logged on; log it on and run again"; return; }
    # A run still going there (an interrupted one, say) holds the files: end it and its test processes,
    # and wait until they have exited, since a process lets go of its files only then.
    # shellcheck disable=SC2016 # the $ are PowerShell's, expanded on the VM
    ssh_ "$target" 'schtasks /End /TN wk_tests >nul 2>&1 & powershell -NoProfile -Command "$p = Get-Process | Where-Object { $_.Path -like \"C:\wk\*\" }; $p | Stop-Process -Force -ErrorAction SilentlyContinue; $p | Wait-Process -Timeout 15 -ErrorAction SilentlyContinue"' >/dev/null 2>&1
    # One retry: a file can stay locked for a moment after its process ends.
    scp_ "${files[@]}" "$here/run-vm-tests.ps1" "$target:C:/wk/" >/dev/null 2>&1 \
        || { sleep 5; scp_ "${files[@]}" "$here/run-vm-tests.ps1" "$target:C:/wk/" >/dev/null; } \
        || { echo "  copy failed"; return; }
    if [[ -n "$x86" ]] && [[ -f "$x86/wk-helper-x86.exe" ]]; then
        scp_ "$x86/wk-helper-x86.exe" "$target:C:/wk/" >/dev/null
        [[ -f "$x86/wk_ctrl_routine_probe.exe" ]] && scp_ "$x86/wk_ctrl_routine_probe.exe" "$target:C:/wk/wk_ctrl_routine_probe_x86.exe" >/dev/null
        [[ -f "$x86/wk_ctrl_child.exe" ]] && scp_ "$x86/wk_ctrl_child.exe" "$target:C:/wk/wk_ctrl_child_x86.exe" >/dev/null
        [[ -f "$x86/wk_tree_node.exe" ]] && scp_ "$x86/wk_tree_node.exe" "$target:C:/wk/wk_tree_node_x86.exe" >/dev/null
        if [[ -f "$x86/wk_gui_test.exe" ]]; then
            ssh_ "$target" 'powershell -NoProfile -Command "New-Item -ItemType Directory -Force C:\wk\x86 | Out-Null"' >/dev/null
            scp_ "$x86/wk_gui_test.exe" "$x86/wk-helper-x86.exe" "$x86"/*.dll "$target:C:/wk/x86/" >/dev/null
        fi
    fi
    ssh_ "$target" "del C:\\wk\\test-results.txt 2>nul & schtasks /Create /TN wk_tests /TR \"powershell -NoProfile -ExecutionPolicy Bypass -File C:\\wk\\run-vm-tests.ps1 -Dir C:\\wk\" /SC ONCE /ST 23:59 /RU $user /IT /F >nul && schtasks /Run /TN wk_tests" >/dev/null
    # The run takes a few minutes; poll the results file.
    # shellcheck disable=SC2016 # the $ are PowerShell's, expanded on the VM
    ssh_ "$target" 'powershell -NoProfile -Command "for($i=0;$i -lt 150;$i++){ if (Test-Path C:\wk\test-results.txt) { if (Select-String -Path C:\wk\test-results.txt -Pattern CTEST -Quiet) { break } }; Start-Sleep -Seconds 6 }; if (Test-Path C:\wk\test-results.txt) { Get-Content C:\wk\test-results.txt } else { echo not-finished }"' 2>&1 | tr -d '\r' | sed 's/^/  /'
}

names=()
targets=()
while read -r name target <&3; do
    [[ -z "${name:-}" ]] && continue
    case "$name" in \#*) continue ;; esac
    names+=("$name")
    targets+=("$target")
done 3< "$hosts"
[[ "${#names[@]}" -gt 0 ]] || { echo "no VMs in $hosts"; exit 2; }

jobs_max="${WK_VM_JOBS:-${#names[@]}}"
case "$jobs_max" in '' | *[!0-9]*) echo "WK_VM_JOBS must be a positive number"; exit 2 ;; esac
jobs_max=$((10#$jobs_max)) # decimal: [[ -ge ]] would read 08 as a bad octal number
[[ "$jobs_max" -gt 0 ]] || { echo "WK_VM_JOBS must be a positive number"; exit 2; }

out_dir="$(mktemp -d)"
trap 'rm -rf "$out_dir"' EXIT
# Each background job gets its own process group (set -m). Ctrl+C reaches only the terminal's
# foreground group, so it never gets to the jobs; on Ctrl+C or SIGTERM the trap ends exactly those
# groups (each job and its ssh/scp), not whatever started this script. Exits 130 or 143, as the
# signal would.
set -m
# shellcheck disable=SC2317 # called from the traps below
stop_jobs() { trap - INT TERM; for p in $(jobs -p); do kill -- "-$p" 2>/dev/null; done; exit "$1"; }
trap 'stop_jobs 130' INT
trap 'stop_jobs 143' TERM
echo "running ${#names[@]} VM(s), up to $jobs_max at once"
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
# failed a test or didn't finish, so a script can tell.
echo "== overview"
failed=0
for i in "${!names[@]}"; do
    machine="$(sed -n 's/^  MACHINE: \([^,]*\),.*/\1/p' "$out_dir/$i.txt")"
    summary="$(sed -n 's/^  SUMMARY: //p' "$out_dir/$i.txt")"
    printf '  %-16s %-55s %s\n' "${names[$i]}" "${machine:-?}" "${summary:-did not finish}"
    if [[ -z "$summary" ]] || ! grep -q ' 0 failed, 0 timed out,' <<< "$summary"; then failed=1; fi
done
exit "$failed"
