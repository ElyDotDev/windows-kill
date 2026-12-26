#!/usr/bin/env bash
# Runs tests/sync_experiment.ps1 on one test VM, in its desktop session: once with the user's own (limited) token, once
# elevated. Needs the maintainer's yes before each run.
#
# Usage: WK_KEY='<Windows path of the VM key>' tests/sync_experiment_vm.sh <vm name> <x64 build dir> [x86 build dir]
#   build dirs: flat MinGW trees, as scripts/check.sh c makes them (out/check-mingw, out/check-mingw32)
#
# As scripts/run-vm-tests.sh: the VM's address comes from scripts/vm-hosts.txt, WK_SSH_DIR says where ssh.exe and
# scp.exe are, and one run goes on at a time. On the VM it uses C:\wk\sync, emptied first, with windows-kill.exe, the
# helpers, wk_sync_target.exe (and the x86 one as wk_sync_target_x86.exe) and sync_experiment.ps1; and the
# scheduled task wk_sync, ended and deleted however this script ends. The folder stays, with results-limited.txt and
# results-elevated.txt; both are printed and saved in out/sync-results-<vm name>.txt.
# Exits 0 only if both runs finished with usable targets and the task was deleted.
set -euo pipefail
name="${1:?usage: sync_experiment_vm.sh <vm name> <x64 build dir> [x86 build dir]}"
x64="${2:?usage: sync_experiment_vm.sh <vm name> <x64 build dir> [x86 build dir]}"
x86="${3:-}"
repo="$(cd "$(dirname "$0")/.." && pwd)"
key="${WK_KEY:?set WK_KEY to the Windows path of the VM key}"
ssh_dir="${WK_SSH_DIR:-/mnt/c/Windows/System32/OpenSSH}"
git_dir="$(git -C "$repo" rev-parse --path-format=absolute --git-common-dir)"
hosts="$repo/scripts/vm-hosts.txt"
[[ -f "$hosts" ]] || hosts="$git_dir/../scripts/vm-hosts.txt"
target="$(awk -v name="$name" '$1 == name { print $2 }' "$hosts" | tr -d '\r')"
[[ -n "$target" ]] || { echo "no VM named $name in vm-hosts.txt"; exit 2; }
user="${target%@*}"

# What to copy, into a folder of its own: scp.exe takes no WSL path, so it copies from inside it.
stage="$repo/out/sync-stage"
rm -rf "$stage"
mkdir -p "$stage"
cp "$x64"/windows-kill.exe "$x64"/wk-helper*.exe "$x64"/wk_sync_target.exe "$repo/tests/sync_experiment.ps1" "$stage/"
targets='C:\wk\sync\wk_sync_target.exe'
if [[ -n "$x86" ]]; then
    cp "$x86/wk_sync_target.exe" "$stage/wk_sync_target_x86.exe"
    cp "$x86/wk-helper-x86.exe" "$stage/" # the CLI's way into an x86 target's console; the target needs no DLL
    targets+=',C:\wk\sync\wk_sync_target_x86.exe'
fi

on_vm() { "$ssh_dir/ssh.exe" -n -i "$key" -o BatchMode=yes -o ConnectTimeout=10 -o ServerAliveInterval=15 "$target" "$@" | tr -d '\r'; }

exec 9> "$git_dir/vm-tests.lock"
flock -n 9 || { echo "another VM run is going on; waiting for it to end"; flock 9; }

on_vm "query user $user 2>nul | findstr /i /r \"Active Disc\" >nul" || { echo "$name: not reached, or $user is not logged on"; exit 1; }
# Ending an earlier run's task ends its script, and with it its job objects and the targets in them.
on_vm 'schtasks /End /TN wk_sync >nul 2>&1 && ping -n 4 127.0.0.1 >nul & (if exist C:\wk\sync rmdir /s /q C:\wk\sync) & (if exist C:\wk\sync exit 1) & mkdir C:\wk\sync' ||
    { echo "$name: could not empty C:\\wk\\sync"; exit 1; }
(cd "$stage" && "$ssh_dir/scp.exe" -q -i "$key" -o BatchMode=yes ./* "$target:C:/wk/sync/")
clean_up() {
    local code=$?
    trap '' INT TERM HUP
    on_vm 'schtasks /End /TN wk_sync >nul 2>&1 & schtasks /Delete /TN wk_sync /F >nul' || {
        echo "$name: the task wk_sync could not be deleted; it may still run: check the VM" >&2
        [[ "$code" -ne 0 ]] || code=1
    }
    exit "$code"
}
trap clean_up EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
trap 'exit 129' HUP

out="$repo/out/sync-results-$name.txt"
: > "$out"
for run in limited:LIMITED elevated:HIGHEST; do
    file="results-${run%:*}.txt"
    # 00:00 has passed, so the task never starts by itself, even if the VM can't be reached to delete it.
    on_vm "schtasks /Create /TN wk_sync /TR \"powershell -NoProfile -ExecutionPolicy Bypass -File C:\\wk\\sync\\sync_experiment.ps1 C:\\wk\\sync\\windows-kill.exe $targets -Out C:\\wk\\sync\\$file\" /SC ONCE /ST 00:00 /RU $user /IT /RL ${run#*:} /F >nul && schtasks /Run /TN wk_sync >nul"
    on_vm "powershell -NoProfile -Command \"for (\$i = 0; \$i -lt 600 -and -not (Test-Path C:\\wk\\sync\\$file); \$i++) { Start-Sleep -Seconds 2 }; Start-Sleep -Seconds 1; Get-Content C:\\wk\\sync\\$file\"" |
        tee -a "$out"
    grep -Eq '^DONE: [1-9][0-9]* cases, 0 without a usable target$' <(tail -n 1 "$out") ||
        { echo "$name (${run%:*}): the run didn't finish, or a target wasn't usable"; exit 1; }
done
