# Contributing
Thanks for wanting to help with windows-kill! Bug reports, ideas, docs fixes and code are all welcome.

Please be kind: the project follows the [Code of Conduct](CODE_OF_CONDUCT.md).

## Issues
Found a bug or have an idea? [Open an issue](https://github.com/ElyDotDev/windows-kill/issues/new/choose). For a bug, the trace output helps a lot: `windows-kill --trace ...` on the command line, `trace: true` (or `NODE_DEBUG=windows-kill`) in Node.js, `trace=True` in Python.

Found a security problem? Please don't open a public issue; see [SECURITY.md](SECURITY.md).

## Pull requests
Pull requests are very welcome. For anything big, open an issue first so we can agree on the approach before you spend time on it.

A change that adds or fixes behavior comes with a test that covers it, and CI must pass. Security problems go through [SECURITY.md](SECURITY.md), not a public issue or pull request. The pull request template lists what a pull request needs.

## Commit messages
Commits and pull request titles follow [Conventional Commits](https://www.conventionalcommits.org/): `type(scope): summary`, with the type one of `feat`, `fix`, `docs`, `test`, `ci`, `build`, `chore`, `refactor`, `perf`, `style` or `revert`, and an optional scope such as `cli`, `npm`, `python`, `rust`, `go`, `dotnet` or `packaging`. Add `!` after the type or scope for a breaking change. The title is at most 100 characters; the body, if any, says only what a reader of the history needs: the important changes and why.

CI checks this on pull requests. To check each commit as you make it: `git config core.hooksPath .githooks`.

## Checking before you push
`scripts/format.sh` formats every language in place, with the settings CI checks: clang-format for the C and C++, Prettier (Node.js), ruff (Python), rustfmt, gofmt, `dotnet format`, Spotless with palantir-java-format (Java), and PSScriptAnalyzer's formatter (PowerShell). `scripts/format.sh c node` formats only those. So the loop is: edit, `scripts/format.sh`, then `scripts/check.sh` before you push. The commits that only reformatted are listed in `.git-blame-ignore-revs`: `git config blame.ignoreRevsFile .git-blame-ignore-revs` makes `git blame` skip them (GitHub does already).

`scripts/check.sh` runs CI's off-Windows checks for every language: builds, linters, formatters and the tests that work off Windows (Linux or WSL), plus a parse of every PowerShell script. The linters' rules carry what earlier reviews and scanners found here: clang-tidy (`.clang-tidy`: an exception escaping `main`, a use after move, leaks, an unchecked Win32 wait or result), oxlint, ruff, clippy, `go vet`, the Java compiler's `-Xlint:all -Werror`, and PSScriptAnalyzer (`PSScriptAnalyzerSettings.psd1`, which also checks the syntax works on Windows PowerShell 5.1). `scripts/check.sh rust go` runs only those. It keeps going after a failure and lists every failed step at the end. Only CI runs the tests that need real Windows processes, the fuzzing (build it yourself with `-DWK_FUZZ=ON` and clang), and the oldest Node.js and Python versions supported; the script uses the ones you have. It runs `npm ci` only when `bindings/node/node_modules` is missing, so delete that folder after the dependencies change.

What it needs. The apt packages (for `c`, `rust` and `java`) are system-wide, installed with `sudo`; the rest install for your user only:

| Part | Tools |
| --- | --- |
| `c` | CMake 3.21+, g++, and MinGW-w64 (`sudo apt install cmake g++ mingw-w64`); clang-format and clang-tidy run through [uv](https://docs.astral.sh/uv/)'s `uvx`, at CI's versions |
| `node` | Node.js 22.12+ through [nvm](https://github.com/nvm-sh/nvm) |
| `python` | [uv](https://docs.astral.sh/uv/) |
| `rust` | [rustup](https://rustup.rs) with `--profile minimal --component rustfmt,clippy`, then `rustup target add x86_64-pc-windows-gnu`; and g++ and MinGW-w64 (as for `c`), which build the library into the crate |
| `go` | Go from [go.dev/dl](https://go.dev/dl/), unpacked to `~/.local/go` |
| `dotnet` | The .NET 8 SDK: download [dot.net/v1/dotnet-install.sh](https://dot.net/v1/dotnet-install.sh), then `bash ./dotnet-install.sh --channel 8.0 --install-dir ~/.dotnet`; the script runs it without libicu |
| `java` | A JDK 21 and Maven (`sudo apt install openjdk-21-jdk-headless maven`) |
| `powershell` | PowerShell 7 as a .NET tool, on the SDK above: `~/.dotnet/dotnet tool install --global PowerShell --version 7.4.22` (the 7.4 line runs on .NET 8; it needs libicu: `sudo apt install libicu76`, or `DOTNET_SYSTEM_GLOBALIZATION_INVARIANT=1`), and in it `Install-Module PSScriptAnalyzer -RequiredVersion 1.25.0 -Scope CurrentUser` |

## What CI runs
- **A pull request** runs the jobs its files can change, with each package on the versions that differ most. The one check to look at is `CI result`.
- **Each push to `develop`, and each night,** everything runs: every version, 32-bit MinGW-w64, Bun and Electron, and every package manager. The nightly run adds AddressSanitizer and longer fuzzing. It runs on the release branch while there is one.
- **Weekly:** mutation testing, Application Verifier, and the npm and Python tests on macOS.

To run everything on a branch of this repository: `gh workflow run ci.yml --ref <branch>` (`-f mutation=true` for the weekly mutation tests and Application Verifier too).

## Building and testing the library
See [Build from source](README.md#build-from-source-cmake) for the basics. The CMake options:

- `BUILD_SHARED_LIBS=ON` builds a DLL (the default is a static library).
- `WK_HELPER_X86=<path>` copies a 32-bit `wk-helper-x86.exe` next to a 64-bit build, so it can reach 32-bit programs. `scripts/build-msvc.ps1` does this for you.
- `WK_WERROR=ON` treats warnings as errors.
- `WK_BUILD_TESTS=OFF` skips the tests.
- `WK_FUZZ=ON` (clang, off Windows) builds the libFuzzer targets in [fuzz](fuzz): `cli_args_fuzz` (run it with `-close_fd_mask=3` to hide the tool's messages), `helper_dir_fuzz`, and `api_args_fuzz` (the C API's argument checks, sending nothing).
- `WK_BUILD_NODE=ON` (Visual Studio only) also builds the Node.js addon; `build-msvc.ps1 -Node` turns it on. Either way, run `npm ci` in `bindings/node` first.

The MinGW-w64 build fails in a folder with an apostrophe in its path (`it's/`): its resource compiler, windres, stops with "Unterminated quoted string". Seen when cross-compiling on Linux. Use a folder without one.

`ctest` in a build folder runs the tests (`ctest -C Release` for a Visual Studio build). Some of them send real Ctrl+C to real processes, so run them from a normal desktop session, not over SSH or as a service. To test a folder of binaries on a machine without CMake:

```powershell
powershell -ExecutionPolicy Bypass -File scripts\run-vm-tests.ps1 -Dir C:\path\to\binaries
```

Two experiments are run by hand, not by `ctest` or CI. They record what windows-kill does and assert little:

- [tests/handlers](tests/handlers/README.md): how real programs react to each signal, and whether the recipes work.
- `tests/sync_experiment.ps1`: what each call does with a process that refuses `SYNCHRONIZE`, or another access right, by a caller with and without the debug privilege (see [Security](docs/security.md#what-you-can-expect)). Its target is `wk_sync_target.exe`, built with the tests. On Windows: `powershell -ExecutionPolicy Bypass -File tests\sync_experiment.ps1 <windows-kill.exe> <wk_sync_target.exe>`. On a test VM, from Linux or WSL, after the maintainer's yes: `WK_KEY=<Windows path of the VM key> tests/sync_experiment_vm.sh <vm name> out/check-mingw out/check-mingw32`, which runs it limited, then elevated.

The version lives in `include/windows_kill.h`; the npm and Python packages must carry the same one.

The packages' metadata and READMEs link to the release's tag (`blob/v<version>/` and `tree/v<version>/`), since the registries show them for that version. The version bump changes those links too: `git grep -n 'windows-kill/\(blob\|tree\)/v' -- bindings/` lists them. The Chocolatey and winget templates use `v@VERSION@`, and the npm deprecation warnings take the version from `src/version.ts`.

## Working on the npm package
It's in [bindings/node](bindings/node). The TypeScript and most tests work anywhere with Node.js 22.12 or newer; the addon needs Visual Studio on Windows.

```bash
cd bindings/node
npm ci --ignore-scripts
npm run build       # TypeScript to dist/
npm test            # off Windows, the tests that don't need it
npm run typecheck   # the public types
npm run lint
npm run check       # the package's shape
```

On Windows, build the addon, put it where the package looks for it, and run the full tests:

```powershell
powershell -ExecutionPolicy Bypass -File scripts\build-msvc.ps1 -Arch x86,x64 -Node
foreach ($pair in @(@('x64', 'x64'), @('x86', 'ia32'))) {
    New-Item -ItemType Directory -Force "bindings\node\prebuilds\win32-$($pair[1])" | Out-Null
    Copy-Item "out\msvc\$($pair[0])\node-prebuild\*" "bindings\node\prebuilds\win32-$($pair[1])"
}
cd bindings\node; npm test
```

These tests send Ctrl+C to real processes, so run them from an interactive console.

## Working on the Python package
It's in [bindings/python](bindings/python): plain Python calling `windows_kill.dll` through ctypes. Linting, type checks and most tests work anywhere with Python 3.10+ and pip 25.1+.

```bash
cd bindings/python
python -m venv .venv && . .venv/bin/activate
python -m pip install --group dev
python scripts/check_version.py
ruff check . && ruff format --check .
mypy && mypy --platform win32
python -m build --wheel --no-isolation
python -m pip install dist/*.whl && python -m pytest
```

The tools' exact versions, with their hashes, are in `uv.lock`, which CI installs from. After changing a version in `pyproject.toml`, run `uv lock` and commit both files.

On Windows, build the library, copy one architecture's DLL and helpers into the package, then build and test that wheel:

```powershell
powershell -ExecutionPolicy Bypass -File scripts\build-msvc.ps1 -Arch x86,x64
cd bindings\python
python scripts\stage_bin.py win_amd64 ..\..\out\msvc\x64\Release
$env:WK_WHEEL_PLATFORM = 'win_amd64'; python -m build --wheel --no-isolation
python -m pip install (Get-Item dist\*win_amd64.whl).FullName; python -m pytest
```

The tests use the installed wheel, not the source folder. To also test signaling a 32-bit program from 64-bit Python, set `WK_TEST_PYTHON_X86` to a 32-bit `python.exe`.
