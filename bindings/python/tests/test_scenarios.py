"""The shared scenarios (tests/vectors/scenarios.json), each a real send through this package's API. They run where
WK_SCENARIO_TARGETS names the folder of wk_scenario_target.exe per architecture (CI's Windows jobs); elsewhere
they're skipped, or fail with WK_SCENARIOS_REQUIRED. Each runs the target of its own architecture: a caller of
another one takes other paths."""

from __future__ import annotations

import json
import os
import subprocess
import sysconfig
from pathlib import Path
from typing import Any

import pytest

import windows_kill as wk

ARCH = {"win-amd64": "x64", "win32": "x86", "win-arm64": "arm64"}.get(sysconfig.get_platform(), "x64")
TARGETS = os.environ.get("WK_SCENARIO_TARGETS")
TARGET = os.path.join(TARGETS, ARCH, "wk_scenario_target.exe") if TARGETS else None
VECTORS = Path(__file__).resolve().parents[3] / "tests" / "vectors" / "scenarios.json"
SCENARIOS = json.loads(VECTORS.read_text(encoding="utf-8"))["scenarios"]

pytestmark = pytest.mark.skipif(
    not TARGET and not os.environ.get("WK_SCENARIOS_REQUIRED"), reason="WK_SCENARIO_TARGETS is not set"
)


def start(mode: str) -> int:
    assert TARGET, "WK_SCENARIO_TARGETS is not set"
    out = subprocess.run([TARGET, mode], capture_output=True, text=True, check=True, timeout=60).stdout
    return int(out.split()[0])


@pytest.mark.parametrize("s", SCENARIOS, ids=[s["name"] for s in SCENARIOS])
def test_scenario(s: dict[str, Any]) -> None:
    pid = start(s["target"])
    if s["call"] == "exists":
        assert wk.kill(pid, 0, reject=False).ok == s["exists"]
        return
    options: dict[str, Any] = {"reject": False}
    if "wait_ms" in s:
        options["wait"] = s["wait_ms"] / 1000
    if "force_after_ms" in s:
        options["force_after"] = s["force_after_ms"] / 1000
    if "methods" in s:
        options["methods"] = s["methods"].split(",")
    if s.get("break_if_ctrl_c_ignored"):
        options["break_if_ctrl_c_ignored"] = True
    # No clean-up: a target left running ends by itself within 60 s, and a PID may be another process's by then.
    if s["call"] == "tree":
        tree = wk.kill_tree(pid, s["signal"], descendants_only=s.get("descendants_only", False), **options)
        assert tree.ok == s["ok"]
        assert len(tree.processes) == s["count"]
        assert all(p.ok and p.exited for p in tree.processes), tree
        return
    r = wk.kill(pid, s["signal"], **options)
    actual = {
        "ok": r.ok,
        "status": r.status,
        "method": r.method,
        "exited": r.exited,
        "forced": r.forced,
        "ctrl_c_ignored": r.ctrl_c_ignored,
        "sent_break": r.sent_break,
    }
    for key, value in actual.items():
        if key in s:
            assert value == s[key], f"{key}: {r}"
