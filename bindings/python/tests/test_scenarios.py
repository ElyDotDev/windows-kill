"""The shared scenarios (tests/vectors/scenarios.json), each a real send through this package's API. They run where
WK_SCENARIO_TARGETS names the folder of wk_scenario_target.exe per architecture (CI's Windows jobs); elsewhere
they're skipped, or fail with WK_SCENARIOS_REQUIRED. Each runs the target of its own architecture: a caller of
another one takes other paths."""

from __future__ import annotations

import json
import os
import secrets
import subprocess
import sysconfig
from pathlib import Path
from typing import Any

import pytest

import windows_kill as wk
from windows_kill.__main__ import main

ARCH = {"win-amd64": "x64", "win32": "x86", "win-arm64": "arm64"}.get(sysconfig.get_platform(), "x64")
TARGETS = os.environ.get("WK_SCENARIO_TARGETS")
TARGET = os.path.join(TARGETS, ARCH, "wk_scenario_target.exe") if TARGETS else None
VECTORS = Path(__file__).resolve().parents[3] / "tests" / "vectors" / "scenarios.json"
SCENARIOS = json.loads(VECTORS.read_text(encoding="utf-8"))["scenarios"]
WOW64 = "PROCESSOR_ARCHITEW6432" in os.environ  # a 32-bit Python on 64-bit Windows

pytestmark = pytest.mark.skipif(
    not TARGET and not os.environ.get("WK_SCENARIOS_REQUIRED"), reason="WK_SCENARIO_TARGETS is not set"
)


def start(mode: str, env: dict[str, str] | None = None) -> int:
    """The target's PID; with `env`, the target has these variables too (and its console's host)."""
    assert TARGET, "WK_SCENARIO_TARGETS is not set"
    out = subprocess.run(
        [TARGET, mode],
        capture_output=True,
        text=True,
        check=True,
        timeout=60,
        env={**os.environ, **env} if env else None,
    ).stdout
    return int(out.split()[0])


@pytest.mark.parametrize("s", SCENARIOS, ids=[s["name"] for s in SCENARIOS])
def test_scenario(s: dict[str, Any]) -> None:
    # A match scenario: a variable of this run's, which only its target has (never this process).
    env_name, env_value = f"WK_SCENARIO_{os.getpid()}_{secrets.token_hex(4)}", secrets.token_hex(8)
    pid = start(s["target"], {env_name: env_value} if s["call"] == "match" else None)
    if s["call"] == "exists":
        assert wk.exists(pid) == s["exists"]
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
    if s["call"] == "match":
        found = wk.kill_matching(s["signal"], env_name=env_name, env_value=env_value, all=True, **options)
        if WOW64 and "wow64" in s:
            assert found.list_status == s["wow64"], found
            return
        assert found.list_status == s["status"], found
        assert found.ok == s["ok"]
        assert [p.pid for p in found.processes] == [pid], found  # the target, not its console's host
        assert all(p.ok and p.exited for p in found.processes), found
        return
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


def cli_args(s: dict[str, Any], pid: int) -> list[str]:
    """The scenario as the command's arguments, as tests/scenarios.ps1 writes them for windows-kill.exe."""
    args = ["--json", "-0" if s["call"] == "exists" else f"-{s['signal']}"]
    if s.get("signal") == "SIGKILL":
        args.append("--allow-terminate")
    if s["call"] == "tree":
        args.append("--descendants-only" if s.get("descendants_only") else "--tree")
    if "wait_ms" in s:
        args.append(f"--wait={s['wait_ms']}")
    if "force_after_ms" in s:
        args.append(f"--force-after={s['force_after_ms']}")
    if "methods" in s:
        args.append(f"--method={s['methods']}")
    if s.get("break_if_ctrl_c_ignored"):
        args.append("--break-if-ctrl-c-ignored")
    return [*args, str(pid)]


@pytest.mark.parametrize("s", SCENARIOS, ids=[s["name"] for s in SCENARIOS])
def test_scenario_command(s: dict[str, Any], capsys: pytest.CaptureFixture[str]) -> None:
    """The windows-kill command exits as windows-kill.exe does (cli_exit): its exit codes are its own code's."""
    if "cli_exit" not in s:
        pytest.skip("no cli_exit")
    if s["call"] == "match":
        if WOW64 and "wow64" in s:
            pytest.skip("a 32-bit Python can't search by --env (the package test checks its status)")
        env_name, env_value = f"WK_SCENARIO_{os.getpid()}_{secrets.token_hex(4)}", secrets.token_hex(8)
        start(s["target"], {env_name: env_value})
        args = [*cli_args(s, 0)[:-1], f"--env={env_name}={env_value}", "--all"]
    else:
        args = cli_args(s, start(s["target"]))
    assert main(args) == s["cli_exit"], f"{args}: {capsys.readouterr()}"
