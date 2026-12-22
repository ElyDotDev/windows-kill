#!/usr/bin/env bash
# Formats every language in place, with the same tools and settings scripts/check.sh checks (and CI). The quick
# loop: edit, scripts/format.sh, then scripts/check.sh before a push.
#
# Usage: scripts/format.sh [c] [node] [python] [rust] [go] [dotnet] [java] [powershell]   (no argument: all)
#
# Settings: .clang-format (C, C++), bindings/node/.prettierrc.json, bindings/python/pyproject.toml (ruff),
# bindings/rust/rustfmt.toml, gofmt's own, dotnet format's defaults, bindings/java/pom.xml (Spotless,
# palantir-java-format), PSScriptAnalyzerSettings.psd1. Needs what scripts/check.sh needs for each part.
set -uo pipefail

export repo; repo=$(cd "$(dirname "$0")/.." && pwd)
source "$repo/scripts/dev-env.sh"
parts=("$@")
[[ ${#parts[@]} -eq 0 ]] && parts=(c node python rust go dotnet java powershell)

failed=()
run() { # run <part> <command...>
    local part=$1
    shift
    printf '== %s\n' "$part"
    "$@" || failed+=("$part")
}

for part in "${parts[@]}"; do
    case $part in
        c) run c bash -c 'cd "$repo" && c_files | xargs -d "\n" bash -c '"'"'clang_format -i "$@"'"'"' _' ;;
        node) run node bash -c 'cd "$repo/bindings/node" && { [[ -d node_modules ]] || npm ci --ignore-scripts; } &&
            npm run -s format >/dev/null' ;;
        python) run python bash -c 'cd "$repo/bindings/python" && uv run -q --locked --group dev ruff format . &&
            uv run -q --locked --group dev ruff check --fix -q .' ;;
        rust) run rust bash -c 'cd "$repo/bindings/rust" && cargo fmt' ;;
        go) run go bash -c 'cd "$repo/bindings/go" && gofmt -w .' ;;
        dotnet) run dotnet bash -c 'cd "$repo/bindings/dotnet" && dotnet format WindowsKill/WindowsKill.csproj' ;;
        java) run java bash -c 'cd "$repo/bindings/java" && mvn -B -ntp -q spotless:apply' ;;
        powershell) run powershell pwsh -NoProfile -NonInteractive -File "$repo/scripts/powershell-style.ps1" -Fix ;;
        *) echo "unknown part: $part (c, node, python, rust, go, dotnet, java, powershell)" >&2; exit 2 ;;
    esac
done

if [[ ${#failed[@]} -gt 0 ]]; then
    printf '\nFailed: %s\n' "${failed[*]}"
    exit 1
fi
printf '\nFormatted. git diff shows what changed.\n'
