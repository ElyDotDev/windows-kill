"""Copies one architecture's windows_kill.dll and helpers from an MSVC build into a wheel's _bin folder.

    python scripts/stage_bin.py <platform> <release-dir> [<to>]

<platform> is win_amd64, win32 or win_arm64; <release-dir> the build's Release folder
(build-msvc/<arch>/Release); <to> defaults to src/windows_kill/_bin, which is emptied first. Fails unless
every file is there and built for its machine (the PE header's Machine field).
"""

from __future__ import annotations

import shutil
import struct
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent.parent

# As hatch_build.py's FILES, which the wheel build checks _bin against: a difference fails the build.
FILES: dict[str, list[str]] = {
    "win_amd64": ["windows_kill.dll", "wk-helper-x64.exe", "wk-helper-x86.exe"],
    "win32": ["windows_kill.dll", "wk-helper-x86.exe"],
    "win_arm64": ["windows_kill.dll", "wk-helper-arm64.exe"],
}

X64, X86, ARM64 = 0x8664, 0x014C, 0xAA64
DLL_MACHINE = {"win_amd64": X64, "win32": X86, "win_arm64": ARM64}
HELPER_MACHINE = {"wk-helper-x64.exe": X64, "wk-helper-x86.exe": X86, "wk-helper-arm64.exe": ARM64}


def machine(path: Path) -> int | None:
    """The PE header's Machine field, or None when the file isn't a Windows executable."""
    data = path.read_bytes()
    if len(data) < 0x40 or data[:2] != b"MZ":
        return None
    header: int = struct.unpack_from("<I", data, 0x3C)[0]
    if header + 6 > len(data) or data[header : header + 4] != b"PE\0\0":
        return None
    found: int = struct.unpack_from("<H", data, header + 4)[0]
    return found


def main(argv: list[str]) -> int:
    if len(argv) not in (2, 3) or argv[0] not in FILES:
        print(__doc__, file=sys.stderr)
        return 2
    platform, source = argv[0], Path(argv[1])
    to = Path(argv[2]) if len(argv) == 3 else HERE / "src" / "windows_kill" / "_bin"
    failed = False
    for name in FILES[platform]:
        path = source / name
        want = DLL_MACHINE[platform] if name.endswith(".dll") else HELPER_MACHINE[name]
        if not path.is_file():
            print(f"missing {path}", file=sys.stderr)
            failed = True
        elif machine(path) != want:
            print(f"{path} is not built for machine {want:#06x}", file=sys.stderr)
            failed = True
    if failed:
        return 1
    shutil.rmtree(to, ignore_errors=True)
    to.mkdir(parents=True)
    for name in FILES[platform]:
        shutil.copy2(source / name, to / name)
    print(f"{platform}: {', '.join(FILES[platform])} -> {to}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
