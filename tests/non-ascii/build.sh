#!/usr/bin/env bash
# Builds the probes for Windows x64 and puts everything run.ps1 needs into out/non-ascii. Off Windows; runs none of
# it. Not part of any build, package or CI job.
#
# Usage: tests/non-ascii/build.sh <artifacts>
#   <artifacts>  the folder with the binaries of one CI run, the windows-kill to test:
#                gh run download <run id> -n powershell-bins -n node-prebuilds -n python-bins -D <artifacts>
#
# Needs what scripts/check.sh needs (Go, Rust with x86_64-pc-windows-gnu, MinGW, a JDK, Maven, Node.js).
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
repo="$(cd "$here/../.." && pwd)"
bins="$(cd "${1:?usage: build.sh <artifacts>}" && pwd)"
source "$repo/scripts/dev-env.sh"
work="$repo/out/non-ascii-work"
to="$repo/out/non-ascii"
native="$bins/python-bins/win_amd64" # windows_kill.dll and the helpers, as every package carries them
rm -rf "$to" "$work"
mkdir -p "$to/helpers" "$to/python" "$to/node/windows-kill/prebuilds" "$to/java/classes" "$work"
cp "$here/setup.ps1" "$here/run.ps1" "$here/probe.py" "$here/probe.cjs" "$to/"
cp "$bins/powershell-bins/x64/windows-kill.exe" "$native"/wk-helper-*.exe "$to/"
mv "$to"/wk-helper-*.exe "$to/helpers/"

# The packages that unpack: Go embeds bin/<arch>, Rust the folder in WINDOWS_KILL_HELPERS, Java its resources.
cp -r "$repo/bindings/go" "$work/go-binding"
cp "$native"/* "$work/go-binding/bin/amd64/"
cp -r "$here/go" "$work/go-probe"
(cd "$work/go-probe" && go mod edit -replace "github.com/ElyDotDev/windows-kill/bindings/go/v4=$work/go-binding" &&
    GOOS=windows GOARCH=amd64 CGO_ENABLED=0 go build -trimpath -o "$to/probe-go.exe" .)
(cd "$here/rust" && WINDOWS_KILL_HELPERS="$native" cargo build -q --release --locked --target x86_64-pc-windows-gnu \
    --target-dir "$work/rust" && cp "$work/rust/x86_64-pc-windows-gnu/release/probe-rust.exe" "$to/")
mvn -q -f "$repo/bindings/java/pom.xml" dependency:copy-dependencies -DincludeScope=runtime -DoutputDirectory="$to/java"
javac --release 8 -nowarn -cp "$to/java/*" -d "$to/java/classes" \
    $(find "$repo/bindings/java/src/main/java" -name '*.java') "$here/HelperProbe.java"
mkdir -p "$to/java/classes/io/github/elydotdev/windowskill/native/x64"
cp "$native"/* "$to/java/classes/io/github/elydotdev/windowskill/native/x64/"

# Python and Node.js load from the package's own folder, put under the account's profile by run.ps1.
cp -r "$repo/bindings/python/src/windows_kill" "$to/python/"
rm -rf "$to/python/windows_kill/_bin" "$to/python/windows_kill/__pycache__"
cp -r "$native" "$to/python/windows_kill/_bin"
(cd "$repo/bindings/node" && { [[ -d node_modules ]] || npm ci --ignore-scripts --silent; } && npm run -s build)
cp -r "$repo/bindings/node/dist" "$repo/bindings/node/package.json" "$to/node/windows-kill/"
cp -r "$bins/node-prebuilds/win32-x64" "$to/node/windows-kill/prebuilds/"

# The target and the service, as CMakeLists.txt's wk_test_program builds them.
for program in ctrl_child test_service; do
    x86_64-w64-mingw32-g++ -std=c++20 -O2 -static -municode -DUNICODE -D_UNICODE \
        "$repo/tests/integration/$program.cpp" -o "$to/wk_$program.exe"
done
echo "ready in $to"
