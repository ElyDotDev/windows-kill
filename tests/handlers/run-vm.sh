#!/usr/bin/env bash
# Copies out/handlers (build.sh) to one test VM, runs run.ps1 in its desktop session and prints the results. Needs the
# maintainer's yes before each run.
#
# Usage: WK_KEY='<Windows path of the VM key>' tests/handlers/run-vm.sh <vm name> [regex on the case names]
#
# As scripts/run-vm-tests.sh: the VM's address comes from scripts/vm-hosts.txt, WK_SSH_DIR says where ssh.exe and
# scp.exe are, and one run goes on at a time. On the VM it uses C:\wk\handlers, emptied first, and the scheduled tasks
# wk_handlers (run.ps1, in the desktop session), wk_handlers_system and wk_handlers_user (relay.ps1, in session 0, as
# SYSTEM and as the user without a stored password, made by relay-task.ps1), ended and deleted however this script
# ends. While run.ps1 runs, this script's SSH session is a relay too. The folder stays, with results.txt and logs\.
# Exits 0 only if every selected case finished, no recipe failed, and the tasks were deleted.
set -euo pipefail
name="${1:?usage: run-vm.sh <vm name> [regex]}"
only="${2:-.}"
[[ "$only" != *[\"\'%\ ]* ]] || { echo "no quotes, spaces or % in the regex: use . for a space"; exit 2; }
repo="$(cd "$(dirname "$0")/../.." && pwd)"
key="${WK_KEY:?set WK_KEY to the Windows path of the VM key}"
ssh_dir="${WK_SSH_DIR:-/mnt/c/Windows/System32/OpenSSH}"
git_dir="$(git -C "$repo" rev-parse --path-format=absolute --git-common-dir)"
hosts="$repo/scripts/vm-hosts.txt"
[[ -f "$hosts" ]] || hosts="$git_dir/../scripts/vm-hosts.txt"
target="$(awk -v name="$name" '$1 == name { print $2 }' "$hosts" | tr -d '\r')"
[[ -n "$target" ]] || { echo "no VM named $name in vm-hosts.txt"; exit 2; }
[[ -f "$repo/out/handlers/run.ps1" ]] || { echo "nothing in out/handlers: run build.sh first"; exit 2; }
user="${target%@*}"

on_vm() { "$ssh_dir/ssh.exe" -n -i "$key" -o BatchMode=yes -o ConnectTimeout=10 -o ServerAliveInterval=15 "$target" "$@" | tr -d '\r'; }

exec 9> "$git_dir/vm-tests.lock"
flock -n 9 || { echo "another VM run is going on; waiting for it to end"; flock 9; }

on_vm "query user $user 2>nul | findstr /i /r \"Active Disc\" >nul" || { echo "$name: not reached, or $user is not logged on"; exit 1; }
on_vm "if not exist C:\\runtimes\\ready.txt exit 1" || { echo "$name: no runtimes (install-runtimes.ps1)"; exit 1; }
# Ending an earlier run's task ends its harness, and with it that run's job objects and all in them.
tasks=(wk_handlers wk_handlers_system wk_handlers_user)
on_vm '(schtasks /End /TN wk_handlers_system & schtasks /End /TN wk_handlers_user) >nul 2>&1 & schtasks /End /TN wk_handlers >nul 2>&1 && ping -n 4 127.0.0.1 >nul & (if exist C:\wk\handlers rmdir /s /q C:\wk\handlers) & (if exist C:\wk\handlers exit 1) & mkdir C:\wk\handlers' ||
    { echo "$name: could not empty C:\\wk\\handlers"; exit 1; }
# From inside the folder: scp.exe takes no WSL path.
(cd "$repo/out/handlers" && "$ssh_dir/scp.exe" -q -r -i "$key" -o BatchMode=yes ./* "$target:C:/wk/handlers/")
# From here on, whatever happens: end the task, which ends run.ps1 and all that it started, then delete it.
clean_up() {
    local code=$?
    trap '' INT TERM HUP
    local end='' left='' task
    for task in "${tasks[@]}"; do
        end+="schtasks /End /TN $task >nul 2>&1 & schtasks /Delete /TN $task /F >nul 2>&1 & "
        left+="schtasks /Query /TN $task >nul 2>&1 && exit 1 & "
    done
    on_vm "${end}${left}exit 0" || {
        echo "$name: a task (${tasks[*]}) could not be deleted; it may still run: check the VM" >&2
        [[ "$code" -ne 0 ]] || code=1
    }
    exit "$code"
}
trap clean_up EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
trap 'exit 129' HUP
# Runs a command on the VM that creates and starts a task. If it fails: says so, with what the command printed.
start_task() {
    local out
    out="$(on_vm "$2 2>&1")" || { printf '%s: the %s did not start:\n%s\n' "$name" "$1" "$out"; return 1; }
}
# The relays first: run.ps1 hands them its "sender" cases. One that can't start only leaves its cases without an answer.
relay_task='powershell -NoProfile -ExecutionPolicy Bypass -File C:\wk\handlers\relay-task.ps1 -Name'
start_task 'relay task as SYSTEM' "$relay_task system" || true
start_task 'relay task as the user' "$relay_task user" || true
# 00:00 has passed, so it doesn't start by itself, even if the VM can't be reached to delete it.
start_task 'task wk_handlers' "schtasks /Create /TN wk_handlers /TR \"powershell -NoProfile -ExecutionPolicy Bypass -File C:\\wk\\handlers\\run.ps1 -Only $only\" /SC ONCE /ST 00:00 /RU $user /IT /F 2>&1 && schtasks /Run /TN wk_handlers"
relay='powershell -NoProfile -ExecutionPolicy Bypass -File C:\wk\handlers\relay.ps1 -Name'
# The SSH relay ends once results.txt is there, or after 10 minutes.
on_vm "$relay ssh & powershell -NoProfile -Command \"Start-Sleep -Seconds 1; Get-Content C:\\wk\\handlers\\results.txt\"" |
    tee "$repo/out/handlers-results.txt"
# run.ps1 writes its DONE line also when it stops early.
grep -Eq '^DONE: ([1-9][0-9]*) of \1 cases, 0 recipes failed,' "$repo/out/handlers-results.txt" ||
    { echo "$name: a recipe failed, or not every case finished"; exit 1; }
