#!/usr/bin/env bash
# Builds the targets for Windows x64 and puts everything the drivers need into out/isolation. Off Windows; runs none
# of it. Not part of any build, package or CI job.
#
# Usage: tests/isolation/build.sh <artifacts>
#   <artifacts>  the folder with the binaries of one CI run, the windows-kill to test:
#                gh run download <run id> -n powershell-bins -D <artifacts>/powershell-bins
#
# Needs MinGW-w64 (x86_64- and i686-w64-mingw32-g++), as scripts/check.sh c does.
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
repo="$(cd "$here/../.." && pwd)"
bins="$(cd "${1:?usage: build.sh <artifacts>}" && pwd)"
to="$repo/out/isolation"
rm -rf "$to"
mkdir -p "$to/bin"

cxx=(x86_64-w64-mingw32-g++ -std=c++20 -O2 -Wall -Wextra -Werror -municode -static -DUNICODE -D_UNICODE)
"${cxx[@]}" -o "$to/bin/wk_isolation_probe.exe" "$here/probe.cpp"
# blocked-helper's target: an x86 one makes the x64 windows-kill.exe's kernel32 method start wk-helper-x86.exe.
i686-w64-mingw32-g++ "${cxx[@]:1}" -o "$to/bin/wk_isolation_probe_x86.exe" "$here/probe.cpp"
# The window case's target: the integration tests' own GUI child.
"${cxx[@]}" -mwindows -o "$to/bin/wk_gui_child.exe" "$repo/tests/integration/gui_child.cpp"
cp "$bins"/powershell-bins/x64/*.exe "$to/bin/"
cp "$here"/{mxc,admin-protection,container,blocked-helper,blocked-policy}.ps1 "$here/OwnProbe.cs" "$to/"
echo "ready in $to"
