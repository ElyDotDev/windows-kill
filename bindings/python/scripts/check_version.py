"""Fails unless _version.py's versions are the library's, from include/windows_kill.h, and CHANGELOG.md's
first heading is that version, exactly: the release workflow takes the notes from "## <version>", so a
heading like "## 4.0.0-beta.13 (unreleased)" would fail the tag's release.

LIBRARY_VERSION is the library's version as written (4.0.0-beta.5); __version__ is the same in PEP 440's
spelling (4.0.0b5), which is what PyPI shows.
"""

from __future__ import annotations

import re
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent.parent
HEADER = HERE.parent.parent / "include" / "windows_kill.h"
VERSION_FILE = HERE / "src" / "windows_kill" / "_version.py"
CHANGELOG = HERE.parent.parent / "CHANGELOG.md"

PEP440_PRERELEASE = {"alpha": "a", "beta": "b", "rc": "rc"}


def define(text: str, name: str) -> str:
    found = re.search(rf"^#define {name} (\S+)", text, re.MULTILINE)
    if found is None:
        raise SystemExit(f"{name} is not in {HEADER}")
    return found.group(1).strip('"')


def main() -> int:
    header = HEADER.read_text(encoding="utf-8")
    base = ".".join(define(header, f"WK_VERSION_{part}") for part in ("MAJOR", "MINOR", "PATCH"))
    prerelease = define(header, "WK_VERSION_PRERELEASE")
    library = f"{base}-{prerelease}" if prerelease else base
    pep440 = base
    if prerelease:
        kind, _, number = prerelease.partition(".")
        if kind not in PEP440_PRERELEASE or not number.isdigit():
            raise SystemExit(f"no PEP 440 spelling for the prerelease {prerelease!r}")
        pep440 = f"{base}{PEP440_PRERELEASE[kind]}{number}"

    source = VERSION_FILE.read_text(encoding="utf-8")
    found = dict(re.findall(r'^(__version__|LIBRARY_VERSION) = "([^"]*)"', source, re.MULTILINE))
    failed = False
    for name, expected in (("__version__", pep440), ("LIBRARY_VERSION", library)):
        if found.get(name) != expected:
            print(f"_version.py has {name} = {found.get(name)!r}; include/windows_kill.h says {expected!r}.")
            failed = True
    heading = next(
        (line for line in CHANGELOG.read_text(encoding="utf-8").splitlines() if line.startswith("## ")), None
    )
    if heading != f"## {library}":
        print(f"CHANGELOG.md's first heading is {heading!r}; the release needs '## {library}'.")
        failed = True
    if failed:
        return 1
    print(f"version {pep440} ({library}) matches include/windows_kill.h")
    return 0


if __name__ == "__main__":
    sys.exit(main())
