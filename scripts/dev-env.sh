# Sourced by scripts/check.sh and scripts/format.sh: the tools' usual user installs on PATH, and the pinned
# versions of the tools run through uvx (no install).
export PATH="$HOME/.cargo/bin:$HOME/.local/go/bin:$HOME/.dotnet:$HOME/.dotnet/tools:$HOME/.local/bin:$PATH"
export DOTNET_ROOT="${DOTNET_ROOT:-$HOME/.dotnet}" # for pwsh, a .NET tool
if [[ -d "$HOME/.nvm/versions/node" ]]; then
    PATH="$(ls -d "$HOME"/.nvm/versions/node/*/bin | sort -V | tail -1):$PATH"
fi
export DOTNET_CLI_TELEMETRY_OPTOUT=1 DOTNET_NOLOGO=1
export DOTNET_SYSTEM_GLOBALIZATION_INVARIANT=1 # no libicu needed in WSL

# The same versions as CI's (.github/workflows/ci.yml).
clang_format() { uvx -q --from clang-format==23.1.5 clang-format "$@"; }
clang_tidy() { uvx -q --from clang-tidy==23.1.6 clang-tidy "$@"; }
c_files() { git -C "$repo" ls-files '*.c' '*.cpp' '*.h' '*.hpp'; }
export -f clang_format clang_tidy c_files
