#!/usr/bin/env python3
"""The code samples of the READMEs, docs/recipes.md and docs/migration-from-v1.md against today's API: a renamed or
removed function, option or flag fails.

Usage: scripts/check-samples.py [c] [node] [python] [rust] [go] [dotnet] [java] [powershell]   (no argument: all)

Samples are compiled, type-checked or bound to their parameters, never run. The `windows-kill` command lines are the
exception, since only the program itself knows its options: they run off Windows, where windows-kill.exe's code sends
nothing, and with a PID no process has, which Python's command, run as on Windows but sending for real through
os.kill, reports missing.
scripts/check.sh and CI run this after building what it needs: the Linux command line in out/check-linux (c), and the
compiled npm and Java packages (node, java).
"""

from __future__ import annotations

import re
import shlex
import subprocess
import sys
import tempfile
from collections.abc import Iterator
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
BINDINGS = REPO / "bindings"
DOCS = [REPO / "README.md", REPO / "docs/recipes.md", REPO / "docs/migration-from-v1.md"]
NO_SUCH_PID = "1073741820"  # as the packages' tests: Windows and Linux never hand out one this large
FENCE = re.compile(r"^( *)```([\w,]*)\n(.*?)^\1```$", re.M | re.S)

failures: list[str] = []


def samples(files: list[Path], *languages: str) -> Iterator[tuple[str, str]]:
    """(where, code) of each fenced block in one of the languages. None at all is a failure: a check of nothing."""
    found = False
    for file in files:
        text = file.read_text(encoding="utf-8")
        for block in FENCE.finditer(text):
            if block[2].split(",")[0] in languages:
                found = True
                line = text.count("\n", 0, block.start()) + 1
                yield f"{file.relative_to(REPO)}:{line}", block[3]
    if not found:
        failures.append(f"no {'/'.join(languages)} sample found in {', '.join(f.name for f in files)}")


def check(where: str, command: list[str | Path], cwd: Path = REPO, env: dict[str, str] | None = None) -> None:
    if env is not None:
        command = ["env", *(f"{k}={v}" for k, v in env.items()), *command]
    run = subprocess.run(command, cwd=cwd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    print(f"{'ok    ' if run.returncode == 0 else 'FAILED'} {where}")
    if run.returncode != 0:
        print(run.stdout)
        failures.append(where)


def split(code: str, top: str) -> tuple[str, str]:
    """The lines that must be at the top of a file (imports, includes), and the rest."""
    lines = code.splitlines(keepends=True)
    return "".join(x for x in lines if re.match(top, x)), "".join(x for x in lines if not re.match(top, x))


# A command line: windows-kill, or the npm package's command through npx or npm exec (the same command line).
COMMAND = re.compile(r"(?:npx (?:--yes )?|npm exec -- )?windows-kill(?:@\S+)? (.*)")


def command_lines(files: list[Path], program: list[str | Path], cwd: Path = REPO) -> None:
    for where, code in samples(files, "sh", "bash", ""):
        for line in code.splitlines():
            command = COMMAND.fullmatch(line.strip())  # a sample in a list is indented
            if command is None:
                continue
            # As a shell splits it, quotes removed, but with the backslashes of Windows paths kept.
            words = shlex.split(command[1].split("#")[0].replace("\\", "\\\\"))
            args = [NO_SUCH_PID if re.fullmatch(r"\d+|<pid>", a) else a for a in words]
            run = subprocess.run([*program, *args], cwd=cwd, capture_output=True, text=True, timeout=60)
            # Exit code 1 is a refused command line. A service or a tree is refused here too, once its options were read.
            refused = run.returncode == 1 and "supported on Windows only" not in run.stderr
            bad = refused or run.returncode < 0
            print(f"{'FAILED' if bad else 'ok    '} {where}: {line}")
            if bad:
                print(run.stderr)
                failures.append(f"{where}: {line}")


def check_c(tmp: Path) -> None:
    # The npm README's npx lines too: its command is this command line, built into the addon.
    command_lines([*DOCS, BINDINGS / "node/README.md"], [REPO / "out/check-linux/windows-kill"])
    # `pi` is Windows' PROCESS_INFORMATION in the recipe.
    c_top = "#include <stdint.h>\n#include <stdio.h>\n#include <windows_kill.h>\n"
    for i, (where, code) in enumerate(samples(DOCS, "c")):
        top, body = split(code, "#include")
        file = tmp / f"sample{i}.c"
        file.write_text(
            f"{c_top}{top}struct info {{ void *hProcess; }};\nvoid sample(uint32_t pid, struct info pi) {{\n{body}}}\n"
        )
        check(where, ["gcc", "-fsyntax-only", "-Wall", "-Werror", "-I", REPO / "include", file])
    for i, (where, code) in enumerate(samples(DOCS, "cpp")):
        top, body = split(code, "#include")
        file = tmp / f"sample{i}.cpp"
        file.write_text(f"{top}void sample(std::uint32_t pid) {{\n{body}}}\n")
        check(where, ["g++", "-std=c++17", "-fsyntax-only", "-I", REPO / "include", file])


def check_node(tmp: Path) -> None:
    node = BINDINGS / "node"
    (tmp / "globals.d.ts").write_text(
        "declare const pid: number;\ndeclare const child: import('node:child_process').ChildProcess;\n"
    )
    for i, (where, code) in enumerate(samples([*DOCS, node / "README.md"], "js")):
        file = tmp / f"sample{i}.js"
        file.write_text(code)
        # Inside the package, so that 'windows-kill' is its own dist/.
        flags = (
            "--noEmit --allowJs --checkJs --target es2023 --module nodenext --types node --skipLibCheck --strict false"
        )
        check(
            where, [node / "node_modules/.bin/tsc", "--ignoreConfig", *flags.split(), tmp / "globals.d.ts", file], node
        )


def check_python(tmp: Path) -> None:
    python = BINDINGS / "python"
    uv: list[str | Path] = ["uv", "run", "-q", "--locked", "--group", "dev"]
    # The command refuses off Windows: run it as on Windows, where its kill() still uses os.kill here.
    command = "import sys, windows_kill.__main__ as cli; sys.platform = 'win32'; sys.exit(cli.main())"
    command_lines([python / "README.md"], [*uv, "python", "-c", command], python)
    for i, (where, code) in enumerate(samples([python / "README.md"], "python")):
        body = "".join(f"    {line}" for line in code.splitlines(keepends=True))
        file = tmp / f"sample{i}.py"
        file.write_text(
            "import subprocess\n\n\nasync def sample(pid: int, popen: subprocess.Popen[bytes]) -> None:\n" + body
        )
        check(where, [*uv, "mypy", "--platform", "win32", file], python)


def check_rust(tmp: Path) -> None:
    rust = BINDINGS / "rust"
    (tmp / "src/bin").mkdir(parents=True)
    (tmp / "Cargo.lock").write_bytes((rust / "Cargo.lock").read_bytes())  # the crate's own versions
    (tmp / "Cargo.toml").write_text(
        '[package]\nname = "samples"\nedition = "2021"\n[workspace]\n'
        f'[dependencies]\nwindows-kill = {{ path = "{rust}" }}\n'
    )
    all_samples = list(enumerate(samples([rust / "README.md"], "rust")))
    for i, (_, code) in all_samples:
        body = re.sub(r"^# ", "", code, flags=re.M)  # a line rustdoc hides: here, the last one, with the error's type
        (tmp / f"src/bin/sample{i}.rs").write_text(f"fn main() {{\n    let _ = || {{\n{body}    }};\n}}\n")
    target = "x86_64-pc-windows-gnu"  # DOCS_RS: build.rs then compiles no C++, which a check doesn't need
    for i, (where, _) in all_samples:
        command = ["cargo", "check", "-q", "--target", target, "--target-dir", rust / "target/samples"]
        check(where, [*command, "--bin", f"sample{i}"], tmp, {"DOCS_RS": "1"})


def check_go(tmp: Path) -> None:
    for i, (where, code) in enumerate(samples([BINDINGS / "go/README.md"], "go")):
        top, body = split(code, "import ")
        folder = tmp / f"sample{i}"
        folder.mkdir()
        (folder / "main.go").write_text(
            f'package main\n\nimport (\n\t"context"\n\t"fmt"\n\t"time"\n)\n\n{top}\n'
            f"func sample(ctx context.Context, pid uint32) {{\n{body}}}\n\nfunc main() {{ _ = sample }}\n"
        )
        check(where, ["go", "vet", f"./{folder.relative_to(BINDINGS / 'go')}"], BINDINGS / "go", {"GOOS": "windows"})


def check_dotnet(tmp: Path) -> None:
    for i, (where, code) in enumerate(samples([BINDINGS / "dotnet/README.md"], "csharp")):
        top, body = split(code, "using [A-Z]")
        folder = tmp / f"sample{i}"
        folder.mkdir()
        (folder / "Program.cs").write_text(f"{top}int pid = {NO_SUCH_PID};\n{body}")
        (folder / "sample.csproj").write_text(
            '<Project Sdk="Microsoft.NET.Sdk"><PropertyGroup><OutputType>Exe</OutputType>'
            "<TargetFramework>net8.0</TargetFramework><ImplicitUsings>enable</ImplicitUsings>"
            f'</PropertyGroup><ItemGroup><ProjectReference Include="{BINDINGS}/dotnet/WindowsKill/WindowsKill.csproj" />'
            "</ItemGroup></Project>"
        )
        check(where, ["dotnet", "build", "-v", "q", "-nologo", "-clp:NoSummary", folder])


def check_java(tmp: Path) -> None:
    classes = BINDINGS / "java/target/classes"
    for i, (where, code) in enumerate(samples([BINDINGS / "java/README.md"], "java")):
        top, body = split(code, "import ")
        folder = tmp / f"sample{i}"
        folder.mkdir()
        (folder / "Sample.java").write_text(f"{top}class Sample {{ void sample() throws Exception {{\n{body}}} }}\n")
        check(where, ["javac", "-proc:none", "-cp", classes, "-d", folder, folder / "Sample.java"])


def check_powershell(tmp: Path) -> None:
    for i, (where, code) in enumerate(samples([BINDINGS / "powershell/README.md"], "powershell")):
        file = tmp / f"sample{i}.ps1"
        file.write_text(code)
        script = f"""
    $ErrorActionPreference = 'Stop'
    function Get-ItemProperty {{ @{{ PROCESSOR_ARCHITECTURE = 'AMD64' }} }} # the module reads the registry
    Import-Module '{BINDINGS}/powershell/WindowsKill/WindowsKill.psd1'
    $errors = $null
    $ast = [Management.Automation.Language.Parser]::ParseFile('{file}', [ref]$null, [ref]$errors)
    $bad = @($errors | ForEach-Object Message)
    $isCommand = {{ $args[0] -is [Management.Automation.Language.CommandAst] }}
    foreach ($call in $ast.FindAll($isCommand, $true)) {{
        $command = Get-Command $call.GetCommandName() -ErrorAction Ignore
        if (-not $command) {{ $bad += "$call`: no such command"; continue }}
        if ($command.Source -ne 'WindowsKill') {{ continue }}
        $bound = [Management.Automation.Language.StaticParameterBinder]::BindCommand($call, $true)
        $bad += @($bound.BindingExceptions.Values | ForEach-Object {{
            "$call`: $($_.BindingException.Message)"
        }})
    }}
    $bad
    exit $bad.Count"""
        check(where, ["pwsh", "-NoProfile", "-NonInteractive", "-Command", script])


CHECKS = {
    "c": (check_c, REPO / "out"),
    "node": (check_node, BINDINGS / "node"),
    "python": (check_python, BINDINGS / "python"),
    "rust": (check_rust, BINDINGS / "rust"),
    "go": (check_go, BINDINGS / "go"),
    "dotnet": (check_dotnet, BINDINGS / "dotnet"),
    "java": (check_java, REPO / "out"),
    "powershell": (check_powershell, REPO / "out"),
}


def main() -> int:
    if sys.platform == "win32":  # there the command lines would send
        print("check-samples.py is for Linux and WSL.", file=sys.stderr)
        return 2
    unknown = set(sys.argv[1:]) - set(CHECKS)
    if unknown:
        print(f"unknown: {', '.join(sorted(unknown))} ({', '.join(CHECKS)})", file=sys.stderr)
        return 2
    for name in sys.argv[1:] or CHECKS:
        run, parent = CHECKS[name]
        parent.mkdir(exist_ok=True)
        # In the package's folder where its tools look for the package from there; removed after.
        with tempfile.TemporaryDirectory(prefix="samples-", dir=parent) as tmp:
            run(Path(tmp))
    for failure in failures:
        print(f"failed: {failure}", file=sys.stderr)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
