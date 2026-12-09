"""Hatchling build hook: one wheel per Windows architecture, or the pure wheel.

WK_WHEEL_PLATFORM=win_amd64, win32 or win_arm64 builds that architecture's wheel, with windows_kill.dll and
its helpers from src/windows_kill/_bin/ (put there from the CMake build: out/msvc/<arch>/, or build-msvc/<arch>/ in CI). Unset, it
builds the pure py3-none-any wheel, without binaries, for Linux and macOS.
"""

from __future__ import annotations

import os
from pathlib import Path
from typing import Any

from hatchling.builders.hooks.plugin.interface import BuildHookInterface

# The files each architecture's wheel carries: the library and the helpers it starts.
FILES: dict[str, list[str]] = {
    "win_amd64": ["windows_kill.dll", "wk-helper-x64.exe", "wk-helper-x86.exe"],
    "win32": ["windows_kill.dll", "wk-helper-x86.exe"],
    "win_arm64": ["windows_kill.dll", "wk-helper-arm64.exe"],
}


class CustomBuildHook(BuildHookInterface):  # type: ignore[misc]
    def initialize(self, version: str, build_data: dict[str, Any]) -> None:
        if self.target_name != "wheel":
            return
        platform = os.environ.get("WK_WHEEL_PLATFORM", "")
        if not platform:
            build_data["pure_python"] = True
            return
        if platform not in FILES:
            raise ValueError(f"WK_WHEEL_PLATFORM must be one of {', '.join(FILES)}, not {platform!r}")
        bin_dir = Path(self.root) / "src" / "windows_kill" / "_bin"
        missing = [name for name in FILES[platform] if not (bin_dir / name).is_file()]
        if missing:
            raise FileNotFoundError(f"{platform} wheel: missing in {bin_dir}: {', '.join(missing)}")
        extra = sorted(p.name for p in bin_dir.iterdir() if p.name not in FILES[platform])
        if extra:
            raise ValueError(f"{platform} wheel: {bin_dir} also holds {', '.join(extra)}; remove them")
        build_data["pure_python"] = False
        build_data["tag"] = f"py3-none-{platform}"
        for name in FILES[platform]:
            build_data["force_include"][str(bin_dir / name)] = f"windows_kill/_bin/{name}"
