#!/usr/bin/env bash
# Installs a published windows-kill from each registry on one test VM and sends a real Ctrl+C with each package
# (published.ps1, which says what it downloads and checks). Needs the maintainer's yes before each run, and a VM
# restored to a clean checkpoint, with internet access and the user logged on to its desktop.
#
# Usage: WK_KEY='<Windows path of the VM key>' tests/registries/run-vm.sh <vm name> [version, default 4.0.0-beta.22]
#
# As scripts/run-vm-tests.sh: the VM's address comes from scripts/vm-hosts.txt, WK_SSH_DIR says where ssh.exe and
# scp.exe are, and one VM run goes on at a time. On the VM it uses C:\wk\packages (the runtimes stay there for the next
# run) and the scheduled task wk_packages (in the desktop session, not elevated), ended and deleted however this
# script ends.
# The output also goes to out/packages-results.txt. Exits with published.ps1's exit code: 0 only if all passed.
set -euo pipefail
name="${1:?usage: run-vm.sh <vm name> [version]}"
version="${2:-4.0.0-beta.22}"
[[ "$version" =~ ^[0-9]+\.[0-9]+\.[0-9]+(-(alpha|beta|rc)\.[0-9]+)?$ ]] || { echo "not a version: $version"; exit 2; }
repo="$(cd "$(dirname "$0")/../.." && pwd)"
key="${WK_KEY:?set WK_KEY to the Windows path of the VM key}"
ssh_dir="${WK_SSH_DIR:-/mnt/c/Windows/System32/OpenSSH}"
git_dir="$(git -C "$repo" rev-parse --path-format=absolute --git-common-dir)"
hosts="$repo/scripts/vm-hosts.txt"
[[ -f "$hosts" ]] || hosts="$git_dir/../scripts/vm-hosts.txt"
target="$(awk -v name="$name" '$1 == name { print $2 }' "$hosts" | tr -d '\r')"
[[ -n "$target" ]] || { echo "no VM named $name in vm-hosts.txt"; exit 2; }
on_vm() { "$ssh_dir/ssh.exe" -n -i "$key" -o BatchMode=yes -o ConnectTimeout=10 -o ServerAliveInterval=15 "$target" "$@" | tr -d '\r'; }
exec 9> "$git_dir/vm-tests.lock"
flock -n 9 || { echo "another VM run is going on; waiting for it to end"; flock 9; }
on_vm "query user ${target%@*} 2>nul | findstr /i /r \"Active Disc\" >nul" || { echo "$name: not reached, or ${target%@*} is not logged on"; exit 1; }
on_vm 'if not exist C:\wk\packages mkdir C:\wk\packages' || { echo "$name: not reached"; exit 1; }
# From inside the folder: scp.exe takes no WSL path.
(cd "$repo/tests/registries" && "$ssh_dir/scp.exe" -q -i "$key" -o BatchMode=yes published.ps1 "$target:C:/wk/packages/")
clean_up() {
    local code=$?
    trap '' INT TERM HUP
    on_vm 'schtasks /End /TN wk_packages >nul 2>&1 & schtasks /Delete /TN wk_packages /F >nul 2>&1 & schtasks /Query /TN wk_packages >nul 2>&1 && exit 1 || exit 0' || {
        echo "$name: the task wk_packages could not be deleted; it may still run: check the VM" >&2
        [[ "$code" -ne 0 ]] || code=1
    }
    exit "$code"
}
trap clean_up EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
trap 'exit 129' HUP
mkdir -p "$repo/out"
on_vm "powershell -NoProfile -ExecutionPolicy Bypass -File C:\\wk\\packages\\published.ps1 -Version $version" |
    tee "$repo/out/packages-results.txt"
