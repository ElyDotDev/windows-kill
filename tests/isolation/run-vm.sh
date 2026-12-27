#!/usr/bin/env bash
# Copies out/isolation (build.sh) to one test VM, runs one driver in the desktop session of the VM's user, not
# elevated, and prints its results. Needs the maintainer's yes before each run, and the VM prepared as README.md says.
#
# Usage: WK_KEY='<Windows path of the VM key>' tests/isolation/run-vm.sh <vm name> mxc|admin-protection|blocked-helper
#
# blocked-helper uses C:\wk\blocked instead, and first applies the policies in WK_BLOCKED_POLICIES (default:
# applocker wdac) with blocked-policy.ps1, over SSH, elevated; it removes them however this script ends.
#
# As tests/handlers/run-vm.sh: the VM's address comes from scripts/vm-hosts.txt, WK_SSH_DIR says where ssh.exe and
# scp.exe are, and one VM run goes on at a time. On the VM it uses C:\wk\isolation, emptied first, and the scheduled
# task wk_isolation, ended and deleted however this script ends. The folder stays, with results.txt and logs\.
# Exits 0 only if every case ran as predicted and the task was deleted.
set -euo pipefail
name="${1:?usage: run-vm.sh <vm name> mxc|admin-protection|blocked-helper}"
driver="${2:?usage: run-vm.sh <vm name> mxc|admin-protection|blocked-helper}"
[[ "$driver" =~ ^(mxc|admin-protection|blocked-helper)$ ]] || { echo "no driver $driver"; exit 2; }
vm_dir='C:\wk\isolation'
[[ "$driver" != blocked-helper ]] || vm_dir='C:\wk\blocked'
policy="powershell -NoProfile -ExecutionPolicy Bypass -File $vm_dir\\blocked-policy.ps1"
repo="$(cd "$(dirname "$0")/../.." && pwd)"
key="${WK_KEY:?set WK_KEY to the Windows path of the VM key}"
ssh_dir="${WK_SSH_DIR:-/mnt/c/Windows/System32/OpenSSH}"
git_dir="$(git -C "$repo" rev-parse --path-format=absolute --git-common-dir)"
hosts="$repo/scripts/vm-hosts.txt"
[[ -f "$hosts" ]] || hosts="$git_dir/../scripts/vm-hosts.txt"
target="$(awk -v name="$name" '$1 == name { print $2 }' "$hosts" | tr -d '\r')"
[[ -n "$target" ]] || { echo "no VM named $name in vm-hosts.txt"; exit 2; }
[[ -f "$repo/out/isolation/$driver.ps1" ]] || { echo "nothing in out/isolation: run build.sh first"; exit 2; }
user="${target%@*}"

on_vm() { "$ssh_dir/ssh.exe" -n -i "$key" -o BatchMode=yes -o ConnectTimeout=10 -o ServerAliveInterval=15 "$target" "$@" | tr -d '\r'; }

exec 9> "$git_dir/vm-tests.lock"
flock -n 9 || { echo "another VM run is going on; waiting for it to end"; flock 9; }

on_vm "query user $user 2>nul | findstr /i /r \"Active Disc\" >nul" || { echo "$name: not reached, or $user is not logged on"; exit 1; }
# Ending an earlier run's task ends its driver; the targets end by themselves (README.md).
on_vm "schtasks /End /TN wk_isolation >nul 2>&1 && ping -n 4 127.0.0.1 >nul & (if exist $vm_dir rmdir /s /q $vm_dir) & (if exist $vm_dir exit 1) & mkdir $vm_dir" ||
    { echo "$name: could not empty $vm_dir"; exit 1; }
(cd "$repo/out/isolation" && "$ssh_dir/scp.exe" -q -r -i "$key" -o BatchMode=yes ./* "$target:${vm_dir//\\//}/")
clean_up() {
    local code=$?
    trap '' INT TERM HUP
    if [[ "$driver" == blocked-helper ]] && ! on_vm "$policy remove"; then
        echo "$name: the policies could not all be removed: check the VM ($policy status)" >&2
        [[ "$code" -ne 0 ]] || code=1
    fi
    on_vm 'schtasks /End /TN wk_isolation >nul 2>&1 & schtasks /Delete /TN wk_isolation /F >nul' || {
        echo "$name: the task wk_isolation could not be deleted; it may still run: check the VM" >&2
        [[ "$code" -ne 0 ]] || code=1
    }
    exit "$code"
}
trap clean_up EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
trap 'exit 129' HUP
[[ "$driver" != blocked-helper ]] || on_vm "$policy apply ${WK_BLOCKED_POLICIES:-applocker wdac}"
# Not /RL HIGHEST: the driver runs without elevation. 00:00 has passed, so the task never starts by itself.
on_vm "schtasks /Create /TN wk_isolation /TR \"powershell -NoProfile -ExecutionPolicy Bypass -File $vm_dir\\$driver.ps1\" /SC ONCE /ST 00:00 /RU $user /IT /F >nul && schtasks /Run /TN wk_isolation >nul"
# Up to 15 minutes: admin-protection waits for someone to allow its elevation.
on_vm "powershell -NoProfile -Command \"for (\$i = 0; \$i -lt 450 -and -not (Select-String -Path $vm_dir\\results.txt -Pattern ^DONE: -Quiet -ErrorAction SilentlyContinue); \$i++) { Start-Sleep -Seconds 2 }; Get-Content $vm_dir\\results.txt\"" |
    tee "$repo/out/isolation-$driver-results.txt"
grep -Eq '^DONE: ([1-9][0-9]*) of \1 cases, 0 differ' "$repo/out/isolation-$driver-results.txt" ||
    { echo "$name: a case differs from the prediction, or not every case ran"; exit 1; }
