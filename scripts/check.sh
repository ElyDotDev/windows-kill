#!/usr/bin/env bash
# The checks CI runs off Windows, locally, before a push: build and lint every language, and run the tests
# that work off Windows. The Windows-only tests (real processes) still run in CI.
#
# Usage: scripts/check.sh [c] [node] [python] [rust] [go] [dotnet] [java] [powershell]   (no argument: all)
#
# Needs, found on PATH or in their usual user installs: cmake, g++ and MinGW-w64 (c); Node.js through nvm
# (node); uv (python); rustup's cargo with rustfmt, clippy and the x86_64-pc-windows-gnu target, plus g++ and
# MinGW-w64, which build.rs compiles the library with (rust); Go in
# ~/.local/go (go); the .NET 8 SDK in ~/.dotnet (dotnet); a JDK 21 and Maven (java); PowerShell 7 as a .NET tool,
# `dotnet tool install --global PowerShell --version 7.4.22`, with the PSScriptAnalyzer module (powershell). clang-format
# and clang-tidy run through uv (c). See CONTRIBUTING.md; scripts/format.sh fixes what the format checks report.
set -uo pipefail

# On Windows the same commands would run the tests that signal real processes, which agents need approval for.
case $(uname -s) in
MINGW* | MSYS* | CYGWIN*)
    echo "scripts/check.sh is for Linux and WSL. On Windows, run a package's own checks (CONTRIBUTING.md)." >&2
    exit 2
    ;;
esac

export repo; repo=$(cd "$(dirname "$0")/.." && pwd)
parts=("$@")
[[ ${#parts[@]} -eq 0 ]] && parts=(c node python rust go dotnet java powershell)

source "$repo/scripts/dev-env.sh"

failed=()
step() { # step <name> <command...>: runs it, and records a failure without stopping
    local name=$1
    shift
    printf '\n== %s\n' "$name"
    if ! "$@"; then
        failed+=("$name")
    fi
}

check_c() {
    # Single-quoted: the child shell expands the exported $repo, so a quote in the path is harmless.
    step "c: Linux build" bash -c 'cmake -S "$repo" -B "$repo/out/check-linux" -DWK_WERROR=ON >/dev/null &&
        cmake --build "$repo/out/check-linux" --parallel >/dev/null'
    step "c: Linux tests" ctest --test-dir "$repo/out/check-linux" --output-on-failure -Q
    step "c: samples" "$repo/scripts/check-samples.py" c
    step "c: MinGW x64 build" bash -c 'cmake -S "$repo" -B "$repo/out/check-mingw" \
        -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-w64-x86_64.cmake -DBUILD_SHARED_LIBS=ON -DWK_WERROR=ON \
        -DCMAKE_EXPORT_COMPILE_COMMANDS=ON >/dev/null &&
        cmake --build "$repo/out/check-mingw" --parallel >/dev/null'
    step "c: MinGW x86 build" bash -c 'cmake -S "$repo" -B "$repo/out/check-mingw32" \
        -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-w64-i686.cmake -DBUILD_SHARED_LIBS=ON -DWK_WERROR=ON >/dev/null &&
        cmake --build "$repo/out/check-mingw32" --parallel >/dev/null'
    # A shipped binary that imports user32.dll can't start where Win32k is off; window_close.cpp loads it when needed.
    step "c: no user32 import" bash -c 'cd "$repo/out" || exit
        for f in check-mingw{,32}/{windows_kill.dll,windows-kill.exe} check-mingw/wk-helper-x64.exe check-mingw32/wk-helper-x86.exe; do
            imports=$(x86_64-w64-mingw32-objdump -p "$f") || exit
            if grep -qi "DLL Name: user32.dll" <<<"$imports"; then echo "$f imports user32.dll" >&2; exit 1; fi
        done'
    step "c: clang-format" bash -c 'cd "$repo" && c_files | xargs -d "\n" bash -c '"'"'clang_format --dry-run --Werror "$@"'"'"' _'
    # .clang-tidy's checks, with the x64 MinGW build's compile commands (the Windows code paths).
    step "c: clang-tidy" bash -c 'cd "$repo" && python3 -c "
import json, sys
seen = {e[\"file\"] for e in json.load(open(sys.argv[1])) if \"/_deps/\" not in e[\"file\"]}
print(\"\\n\".join(sorted(seen)))" out/check-mingw/compile_commands.json |
        xargs -d "\n" -P "$(nproc)" -n 1 bash -c '"'"'clang_tidy -p "$repo/out/check-mingw" --quiet "$1"'"'"' _'
}

check_node() {
    cd "$repo/bindings/node" || return
    [[ -d node_modules ]] || step "node: npm ci" npm ci --ignore-scripts
    for script in version-check build test typecheck lint format:check check; do
        step "node: $script" npm run -s "$script"
    done
    step "node: samples" "$repo/scripts/check-samples.py" node
}

check_python() {
    cd "$repo/bindings/python" || return
    # The tools come from uv.lock, as CI's do; --locked fails if pyproject.toml and the lock disagree.
    step "python: version" uv run -q --locked --group dev python scripts/check_version.py
    step "python: ruff" uv run -q --locked --group dev ruff check .
    step "python: ruff format" uv run -q --locked --group dev ruff format --check .
    step "python: mypy" uv run -q --locked --group dev mypy
    step "python: mypy (win32)" uv run -q --locked --group dev mypy --platform win32
    step "python: mypy (darwin)" uv run -q --locked --group dev mypy --platform darwin
    step "python: pytest" uv run -q --locked --group dev pytest -q
    step "python: samples" "$repo/scripts/check-samples.py" python
    step "python: wheel" bash -c 'rm -rf dist && uv run -q --locked --group dev python -m build --wheel --no-isolation >/dev/null &&
        uv run -q --locked --group dev twine check --strict dist/*'
    # As CI does: the tests against the installed wheel, in a fresh environment.
    step "python: installed wheel" bash -c 'rm -rf "$repo/out/check-wheel" && uv venv -q "$repo/out/check-wheel" &&
        uv export -q --locked --only-group test --no-emit-project --no-header --format requirements-txt \
            -o "$repo/out/check-wheel/requirements.txt" &&
        uv pip install -q -p "$repo/out/check-wheel" --require-hashes -r "$repo/out/check-wheel/requirements.txt" &&
        uv pip install -q -p "$repo/out/check-wheel" --no-deps dist/*.whl &&
        "$repo/out/check-wheel/bin/python" -m pytest -q -p no:cacheprovider'
}

check_rust() {
    cd "$repo/bindings/rust" || return
    step "rust: fmt" cargo fmt --check
    step "rust: clippy" cargo clippy --all-targets -q -- -D warnings
    step "rust: clippy (Windows)" cargo clippy --all-targets -q --target x86_64-pc-windows-gnu -- -D warnings
    step "rust: test" cargo test -q
    step "rust: samples" "$repo/scripts/check-samples.py" rust
    # As the release publishes it: the library's sources in native/ (ignored by git), packed and built.
    # Removed after, pass or fail: build.rs prefers native/, so a copy left behind would be built next time.
    step "rust: package" bash -c '[[ ! -e native ]] || { echo "native/ is there already: move it away first"; exit 1; }
        trap "rm -rf native" EXIT; mkdir -p native/src && cp -r ../../include native/ &&
        cp -r ../../src/core ../../src/common native/src/ && cargo package -q --allow-dirty &&
        for f in native/include/windows_kill.h native/src/core/wait.cpp; do
            cargo package -q --allow-dirty --list | grep -qx "$f" || { echo "the crate lacks $f"; exit 1; }
        done'
}

check_go() {
    cd "$repo/bindings/go" || return
    step "go: gofmt" bash -c 'out=$(gofmt -l .) && [[ -z "$out" ]] || { gofmt -d .; false; }'
    step "go: vet" go vet ./...
    step "go: vet (Windows amd64)" env GOOS=windows GOARCH=amd64 go vet ./...
    step "go: vet (Windows 386)" env GOOS=windows GOARCH=386 go vet ./...
    step "go: test" go test ./...
    step "go: Go 1.21, the oldest supported" bash -c 'export GOTOOLCHAIN=go1.21.0
        go vet ./... && GOOS=windows go vet ./... && go test ./...'
    step "go: samples" "$repo/scripts/check-samples.py" go
}

check_dotnet() {
    cd "$repo/bindings/dotnet" || return
    step "dotnet: format" dotnet format WindowsKill/WindowsKill.csproj --verify-no-changes
    rm -rf artifacts # with the test project's package folder: a repack of the same version is installed again
    step "dotnet: build and pack" dotnet pack WindowsKill -c Release -o artifacts -v q -nologo
    step "dotnet: tests build" dotnet build WindowsKill.Tests -c Release -v q -nologo -p:EnableWindowsTargeting=true
    step "dotnet: samples" "$repo/scripts/check-samples.py" dotnet
}

check_java() {
    cd "$repo/bindings/java" || return
    # The Windows tests (real processes) skip themselves here; they run in CI.
    step "java: format" mvn -B -ntp -q spotless:check
    step "java: build and test" mvn -B -ntp -q verify
    step "java: samples" "$repo/scripts/check-samples.py" java
    step "java: javadoc and sources (release profile, unsigned)" mvn -B -ntp -q -P release -DskipTests -Dgpg.skip verify
}

check_powershell() {
    cd "$repo" || return
    # Every PowerShell script parses, and the module's manifest is valid. Pester's tests need Windows: CI.
    step "powershell: parse" pwsh -NoProfile -NonInteractive -Command '
        $bad = 0
        Get-ChildItem -Recurse -File -Include *.ps1, *.psm1, *.psd1 |
            Where-Object { [IO.Path]::GetRelativePath($PWD, $_.FullName) -notmatch "(^|[\\/])(node_modules|out|target|bin|obj)[\\/]" } |
            ForEach-Object {
                $errors = $null
                [void][System.Management.Automation.Language.Parser]::ParseFile($_.FullName, [ref]$null, [ref]$errors)
                foreach ($e in $errors) { "$($_.FullName):$($e.Extent.StartLineNumber): $($e.Message)"; $bad++ }
            }
        exit $bad'
    step "powershell: module manifest" pwsh -NoProfile -NonInteractive -Command \
        'Test-ModuleManifest bindings/powershell/WindowsKill/WindowsKill.psd1 -ErrorAction Stop | Out-Null'
    step "powershell: samples" "$repo/scripts/check-samples.py" powershell
    step "powershell: PSScriptAnalyzer and formatting" pwsh -NoProfile -NonInteractive -File scripts/powershell-style.ps1
}

for part in "${parts[@]}"; do
    case $part in
        c | node | python | rust | go | dotnet | java | powershell) "check_$part" ;;
        *) echo "unknown part: $part (c, node, python, rust, go, dotnet, java, powershell)" >&2; exit 2 ;;
    esac
done

if [[ ${#failed[@]} -gt 0 ]]; then
    printf '\nFailed:\n' >&2
    printf '  %s\n' "${failed[@]}" >&2
    exit 1
fi
printf '\nAll checks passed.\n'
