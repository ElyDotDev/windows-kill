#!/usr/bin/env bash
# Builds the probes for Windows x64 and puts everything run.ps1 needs into out/handlers. Off Windows; runs none of
# it. Not part of any build, package or CI job.
#
# Usage: tests/handlers/build.sh <artifacts>
#   <artifacts>  the folder with the binaries of one CI run, the windows-kill to test:
#                gh run download <run id> -n powershell-bins -n node-prebuilds -n python-bins -D <artifacts>
#
# Needs what scripts/check.sh needs, and the .NET 10 SDK. Cargo downloads the crates in rust/Cargo.lock.
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
repo="$(cd "$here/../.." && pwd)"
bins="$(cd "${1:?usage: build.sh <artifacts>}" && pwd)"
source "$repo/scripts/dev-env.sh"
work="$repo/out/handlers-work"
to="$repo/out/handlers"
rm -rf "$to"
mkdir -p "$to/node_modules/windows-kill/prebuilds" "$to/python" "$work"

cd "$here"
cp run.ps1 probe.py mcp.py probe.cjs server.js recipe.mjs session.mjs package.json probe5.ps1 probe7.ps1 windows.cs task.ps1 service.ps1 "$to/"
cp -r luanti "$to/"
cp "$repo/docs/recipes.md" "$to/"
cp relay.ps1 relay-task.ps1 "$to/"

# Independent of each other, so at the same time.
pids=()
javac --release 21 -d "$to" Probe.java & pids+=($!)
(cd go && GOOS=windows GOARCH=amd64 go build -trimpath -o "$to/probe-go.exe" .) & pids+=($!)
(cd rust && cargo build -q --release --locked --target x86_64-pc-windows-gnu --target-dir "$work/rust" &&
    cp "$work/rust/x86_64-pc-windows-gnu/release/probe-rust.exe" "$to/") & pids+=($!)
(for framework in net8.0 net10.0; do
    dotnet publish dotnet/Probe.csproj -c Release -f "$framework" -o "$to/$framework" -v q -nologo
done) & pids+=($!)
(cd "$repo/bindings/node" && { [[ -d node_modules ]] || npm ci --ignore-scripts --silent; } && npm run -s build) & pids+=($!)
for pid in "${pids[@]}"; do wait "$pid"; done

cp "$bins"/powershell-bins/x64/*.exe "$to/"
cp -r "$repo/bindings/node/dist" "$repo/bindings/node/package.json" "$to/node_modules/windows-kill/"
cp -r "$bins/node-prebuilds/win32-x64" "$to/node_modules/windows-kill/prebuilds/"
cp -r "$repo/bindings/python/src/windows_kill" "$to/python/"
rm -rf "$to/python/windows_kill/_bin" "$to/python/windows_kill/__pycache__"
cp -r "$bins/python-bins/win_amd64" "$to/python/windows_kill/_bin"

crate() { sed -n "/^name = \"$1\"$/{n;s/version = //p}" rust/Cargo.lock | tr -d '"'; }
echo "Built with: $(go version | cut -d' ' -f3), $(rustc --version | cut -d' ' -f1,2), tokio $(crate tokio), ctrlc $(crate ctrlc)" > "$to/versions.txt"
cat "$to/versions.txt"
echo "ready in $to"
