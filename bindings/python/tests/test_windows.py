"""Windows: real signals to real processes, through the wheel's windows_kill.dll."""

from __future__ import annotations

import asyncio
import contextlib
import io
import json
import os
import re
import signal
import subprocess
import sys
import sysconfig
import threading
import time
from pathlib import Path

import pytest
from helpers import (
    CHILD,
    IS_WINDOWS,
    NO_SUCH_PID,
    PYTHON,
    STAYS,
    cleanup,
    logged,
    scratch,
    start_child,
    start_in_own_console,
    start_ready,
    start_stays,
)

import windows_kill as wk
from windows_kill import __main__ as cli
from windows_kill import _native

pytestmark = pytest.mark.skipif(not IS_WINDOWS, reason="Windows only")


def is_running(pid: int) -> bool:
    return wk.kill(pid, 0, reject=False).ok


def test_the_library_and_its_helpers_are_in_place() -> None:
    helpers = {
        "win-amd64": ["wk-helper-x64.exe", "wk-helper-x86.exe"],
        "win32": ["wk-helper-x86.exe"],
        "win-arm64": ["wk-helper-arm64.exe"],
    }[sysconfig.get_platform()]
    directory = Path(wk.__file__).parent / "_bin"
    assert sorted(p.name for p in directory.iterdir()) == sorted(["windows_kill.dll", *helpers])


def test_cleanup_ends_a_process_known_only_by_its_pid() -> None:
    _, started, _ = start_child(depth=1)
    assert all(is_running(pid) for pid in started)
    cleanup(started)
    deadline = time.monotonic() + 5
    while any(is_running(pid) for pid in started) and time.monotonic() < deadline:
        time.sleep(0.05)
    assert not any(is_running(pid) for pid in started)


def test_sigint_reaches_the_target_once(pids: list[int]) -> None:
    process, started, log = start_child()
    pids.extend(started)
    result = wk.kill(process, "SIGINT", wait=15)
    assert result.ok
    assert result.status == "ok"
    assert result.pid == started[0]
    assert result.signal == "SIGINT"
    assert result.method == "kernel32"
    assert result.exited is True
    assert process.wait(15) == 0
    assert logged(log) == [f"{started[0]} SIGINT"]


def test_sigbreak_by_number_and_by_signal_module(pids: list[int]) -> None:
    process, started, log = start_child("SIGBREAK")
    pids.extend(started)
    assert wk.kill(started[0], 21, wait=15).exited is True
    assert process.wait(15) == 0
    assert logged(log) == [f"{started[0]} SIGBREAK"]

    _, started, log = start_child("SIGINT")
    pids.extend(started)
    result = wk.kill(started[0], signal.CTRL_C_EVENT, wait=15)  # type: ignore[attr-defined,unused-ignore]
    assert result.signal == "SIGINT"
    assert logged(log) == [f"{started[0]} SIGINT"]


def test_the_helper_method_on_a_process_with_its_own_console(pids: list[int]) -> None:
    log = scratch() / "log.txt"
    pid = start_in_own_console("SIGBREAK", log)
    pids.append(pid)
    result = wk.kill(pid, "SIGBREAK", methods=["helper"], wait=15)
    assert result.method == "helper"
    assert result.exited is True
    assert logged(log) == [f"{pid} SIGBREAK"]


def test_the_helper_method_refuses_a_process_on_this_console(pids: list[int]) -> None:
    _, started, log = start_child()
    pids.extend(started)
    result = wk.kill(started[0], "SIGINT", methods=["helper"], reject=False)
    assert not result.ok
    assert result.status == "method-unavailable"
    assert result.reason == "shared-console"
    with pytest.raises(wk.WindowsKillError) as caught:
        wk.kill(started[0], "SIGINT", methods=["helper"])
    assert caught.value.code == "ERR_WINDOWS_KILL_NO_METHOD"
    assert caught.value.reason == "shared-console"
    assert logged(log) == []


def test_sigkill_terminates(pids: list[int]) -> None:
    process, started, _ = start_child()
    pids.extend(started)
    result = wk.kill(process, "SIGKILL", wait=15)
    assert result.method == "terminate"
    assert result.exited is True
    process.wait(15)
    process, started, _ = start_child()
    pids.extend(started)
    assert wk.kill(started[0], 9, wait=15).exited is True, "Node's (and POSIX's) number for SIGKILL"
    process.wait(15)
    process, pid = start_stays()
    pids.append(pid)
    assert wk.kill(process, "SIGKILL", wait=15, ctrl_c_exit_code=True).exited is True
    assert process.wait(15) == 0xC000013A


def test_set_helper_timeout_reaches_the_library() -> None:
    wk.set_helper_timeout(3600)
    wk.set_helper_timeout(0.001)
    wk.set_helper_timeout(None)  # back to 10 s for the other tests


def test_the_trace_goes_to_set_traces_callback_on_the_sending_thread(pids: list[int]) -> None:
    process, started, _ = start_child()
    pids.extend(started)
    lines: list[tuple[wk.TraceEvent, int]] = []
    wk.set_trace(lambda e: lines.append((e, threading.get_ident())) if e.pid == started[0] else None)
    try:
        result = wk.kill(process, "SIGINT", trace=True)  # no wait: sent from this thread
    finally:
        wk.set_trace(None)
    assert process.wait(15) == 0
    delivered = [e for e, _ in lines if e.outcome == "delivered"]
    assert len(delivered) == 1, lines
    assert (delivered[0].method, delivered[0].signal) == (result.method, "SIGINT")
    assert delivered[0].text.startswith("[windows-kill] method="), lines
    assert all(thread == threading.get_ident() for _, thread in lines)


def test_sigshutdown_through_kernel32(pids: list[int]) -> None:
    process, pid = start_stays()
    pids.append(pid)
    result = wk.kill(process, "SIGSHUTDOWN", wait=15)
    assert result.method == "kernel32"
    assert result.exited is True
    assert process.wait(15) == 0xC000013A, "no handler for it: Windows' default ends the process"


def test_explain_says_what_a_send_would_do_and_sends_nothing(pids: list[int]) -> None:
    process, started, log = start_child()
    pids.extend(started)
    e = wk.explain(process, "SIGINT")
    assert (e.ok, e.status, e.method, e.pid, e.signal) == (True, "ok", "kernel32", started[0], "SIGINT")
    assert e.kernel32.check == "passed"
    assert e.terminate.check == "not-tried"
    assert (e.subsystem, e.others_on_console) == (3, None)
    assert e.machine != 0
    killing = wk.explain(process, "SIGKILL")
    assert (killing.method, killing.terminate.check) == ("terminate", "passed")
    gone = wk.explain(NO_SUCH_PID, "SIGINT")
    assert (gone.ok, gone.status, gone.kernel32.check) == (False, "no-such-process", "not-tried")
    assert wk.explain(NO_SUCH_PID, "SIGHUP").status == "invalid-argument"
    time.sleep(0.5)
    assert process.poll() is None
    assert logged(log) == []


def test_wait_times_out_when_the_process_stays(pids: list[int]) -> None:
    _, pid = start_stays()
    pids.append(pid)
    with pytest.raises(TimeoutError) as caught:
        wk.kill(pid, "SIGINT", wait=0.5)
    assert isinstance(caught.value, wk.WindowsKillError)
    assert caught.value.code == "ETIMEDOUT"
    assert isinstance(caught.value.result, wk.KillResult)
    assert caught.value.result.ok
    assert caught.value.result.exited is False
    sent = wk.kill(pid, "SIGINT", wait=0.2, reject=False)
    assert sent.ok
    assert sent.exited is False


def test_esrch_and_signal_0() -> None:
    gone = NO_SUCH_PID
    with pytest.raises(ProcessLookupError):
        wk.kill(gone, "SIGINT")
    with pytest.raises(ProcessLookupError):
        wk.kill(gone, "SIGINT", wait=0.1)
    assert wk.kill(gone, "SIGBREAK", reject=False).status == "no-such-process"
    with pytest.raises(ProcessLookupError):
        wk.kill(gone, 0)
    assert wk.kill(os.getpid(), 0).ok
    with pytest.raises(wk.WindowsKillError, match="not supported on Windows") as caught:
        wk.kill(gone, "SIGHUP")
    assert caught.value.code == "EINVAL"
    assert wk.kill(gone, "SIGHUP", reject=False).status == "invalid-argument"
    with pytest.raises(wk.WindowsKillError) as caught:
        wk.kill_tree(gone, "SIGHUP")
    assert caught.value.code == "EINVAL"
    with pytest.raises(ValueError, match="signal 0"):
        wk.kill(gone, 0, wait=1)


def test_kill_tree_deepest_first_each_process_once(pids: list[int]) -> None:
    process, started, log = start_child(depth=2)
    pids.extend(started)
    result = wk.kill_tree(process, "SIGINT", wait=15)
    assert result.ok
    assert result.unopened == 0
    assert [p.pid for p in result.processes] == started
    assert all(p.ok and not p.skipped and p.exited is True for p in result.processes)
    # Sent deepest first, but each process runs its handler in its own time: compare as a set.
    assert sorted(logged(log)) == sorted(f"{pid} SIGINT" for pid in started)


def test_kill_tree_without_the_root(pids: list[int]) -> None:
    _, started, log = start_child(depth=1)
    pids.extend(started)
    result = wk.kill_tree(started[1], "SIGINT", descendants_only=True, wait=15)
    assert [p.pid for p in result.processes] == [started[0]]
    assert logged(log) == [f"{started[0]} SIGINT"]
    assert is_running(started[1]), "the root still runs"


def test_kill_tree_skips_a_batch_files_cmd(pids: list[int]) -> None:
    directory = scratch()
    log = directory / "log.txt"
    batch = directory / "run.cmd"
    batch.write_text(f'@"{PYTHON}" "{CHILD}" SIGINT 0 "{log}"\r\n@echo after\r\n', encoding="utf-8")
    process, started = start_ready(["cmd.exe", "/d", "/c", str(batch)], 1)
    pids.extend([*started, process.pid])
    result = wk.kill_tree(process, "SIGINT", wait=15)
    assert result.ok
    child, cmd = result.processes
    assert child.pid == started[0]
    assert not child.skipped
    assert cmd.pid == process.pid
    assert cmd.skipped
    assert cmd.exited is True, 'cmd.exe went on and ended, with no "Terminate batch job" question'
    assert logged(log) == [f"{started[0]} SIGINT"]


def batch_with_a_sleeping_python() -> Path:
    """A batch file whose Python child prints "ready <pid>" and sleeps: Ctrl+C ends it with KeyboardInterrupt,
    that is with STATUS_CONTROL_C_EXIT, after which cmd.exe asks "Terminate batch job (Y/N)?"."""
    batch = scratch() / "sleep.cmd"
    code = "import os, time; print('ready', os.getpid(), flush=True); time.sleep(30)"
    batch.write_text(f'@"{PYTHON}" -c "{code}"\r\n@echo after\r\n', encoding="utf-8")
    return batch


def start_batch() -> tuple[subprocess.Popen[str], list[int]]:
    """cmd.exe running that batch file. Its stdin is a pipe left open: at the question cmd.exe reads it, and an
    empty stdin's end of file (CI's) would end the batch by itself."""
    return start_ready(["cmd.exe", "/d", "/c", str(batch_with_a_sleeping_python())], 1, stdin=subprocess.PIPE)


def test_kill_tree_ends_a_cmd_left_at_the_batch_prompt(pids: list[int]) -> None:
    process, started = start_batch()
    pids.extend([*started, process.pid])
    # A wait, for slow (emulated) runners: there the child can take longer than the 5 s watched without one.
    result = wk.kill_tree(process, "SIGINT", end_batch_prompt=True, wait=30)
    child, cmd = result.processes
    assert child.pid == started[0]
    assert child.ok
    assert cmd.skipped
    assert cmd.forced
    assert process.wait(5) == 0xC000013A


def test_kill_tree_leaves_a_cmd_at_the_batch_prompt_by_default(pids: list[int]) -> None:
    process, started = start_batch()
    pids.extend([*started, process.pid])
    result = wk.kill_tree(process, "SIGINT")
    assert result.processes[1].skipped
    assert not result.processes[1].forced
    time.sleep(3)
    assert process.poll() is None, "still at the prompt"
    process.kill()


def test_kill_tree_esrch_for_no_process() -> None:
    with pytest.raises(ProcessLookupError) as caught:
        wk.kill_tree(NO_SUCH_PID, "SIGINT")
    assert isinstance(caught.value, wk.WindowsKillError)
    assert isinstance(caught.value.result, wk.KillTreeResult)
    assert caught.value.result.list_status == "no-such-process"
    assert caught.value.result.processes == ()


def test_kill_tree_without_reject_returns_a_failed_tree(pids: list[int]) -> None:
    missing = wk.kill_tree(NO_SUCH_PID, "SIGINT", reject=False)
    assert not missing.ok
    assert missing.list_status == "no-such-process"
    assert wk.kill_tree(NO_SUCH_PID, "SIGHUP", reject=False).list_status == "invalid-argument"
    # A tree that is signaled but still running after the wait: ok False, every process listed.
    _, pid = start_stays()
    pids.append(pid)
    stays = wk.kill_tree(pid, "SIGINT", wait=0.2, reject=False)
    assert not stays.ok
    assert stays.list_status == "ok"
    assert [(p.pid, p.ok, p.exited) for p in stays.processes] == [(pid, True, False)]
    with pytest.raises(TimeoutError):
        wk.kill_tree(pid, "SIGINT", wait=0.2)


# A 64-bit caller reaches a 32-bit target through wk-helper-x86.exe. Needs a 32-bit python.exe, named by
# WK_TEST_PYTHON_X86.
@pytest.mark.skipif(
    sysconfig.get_platform() != "win-amd64" or not os.environ.get("WK_TEST_PYTHON_X86"),
    reason="x64 with WK_TEST_PYTHON_X86 only",
)
def test_a_32_bit_target_from_x64(pids: list[int]) -> None:
    log = scratch() / "log.txt"
    process, started = start_ready([os.environ["WK_TEST_PYTHON_X86"], CHILD, "SIGINT", "0", str(log)], 1)
    pids.extend(started)
    result = wk.kill(process, "SIGINT", wait=15)
    assert result.method == "kernel32"
    assert result.exited is True
    assert logged(log) == [f"{started[0]} SIGINT"]


def test_the_command_asks_windows_whether_it_is_a_32_bit_python() -> None:
    # The variable is set in a WOW64 process, and the tests' environment isn't cleaned.
    assert cli._is_wow64() is ("PROCESSOR_ARCHITEW6432" in os.environ)


def test_async_forms_run_on_threads_of_their_own(pids: list[int]) -> None:
    _, pid = start_stays()
    pids.append(pid)
    _, started, log = start_child(depth=1)
    pids.extend(started)

    async def main() -> None:
        began = time.monotonic()
        waits = [wk.kill_async(pid, "SIGINT", wait=2, reject=False) for _ in range(8)]
        tree = wk.kill_tree_async(started[1], "SIGINT", wait=15)
        results = await asyncio.gather(*waits)
        # Eight waits of 2 s side by side, not one after another, and not limited by an executor's size.
        assert time.monotonic() - began < 7
        assert all(r.ok and r.exited is False for r in results)
        assert (await tree).ok
        with pytest.raises(ProcessLookupError):
            await wk.kill_async(NO_SUCH_PID, "SIGINT")

    asyncio.run(main())
    assert sorted(logged(log)) == sorted(f"{p} SIGINT" for p in started)


# OpenProcess ignores a PID's two low bits: 1233 would open 1232. Every path refuses such a PID, the ones
# that open the process themselves (wait, kill_tree) too, and the process with the PID's low bits cleared
# gets nothing.
def test_a_pid_with_its_low_bits_set_is_refused(pids: list[int]) -> None:
    _, started, log = start_child()
    pids.extend(started)
    for alias in (started[0] + 1, started[0] + 2, started[0] + 3):
        for call, wait in ((wk.kill, None), (wk.kill, 1.0), (wk.kill_tree, None), (wk.kill_tree, 1.0)):
            with pytest.raises(wk.WindowsKillError, match="not a PID Windows gives out") as caught:
                call(alias, "SIGINT", wait=wait)
            assert caught.value.code == "EINVAL"
        with pytest.raises(wk.WindowsKillError, match="not a PID Windows gives out"):
            wk.kill(alias, 0)
    assert logged(log) == []


def test_sigclose_reaches_a_console_process(pids: list[int]) -> None:
    log = scratch() / "log.txt"
    pid = start_in_own_console("SIGBREAK", log)
    pids.append(pid)
    result = wk.kill(pid, "SIGCLOSE", wait=15)
    assert result.ok
    assert result.exited is True


# A parent and a child that both ignore Ctrl+C: "ready <child>", then "ready <parent>".
STUBBORN_TREE = (
    "import os, signal, subprocess, sys, time\n"
    "signal.signal(signal.SIGINT, lambda *_: None)\n"
    "code = 'import os, signal, time\\n"
    "signal.signal(signal.SIGINT, lambda *_: None)\\n"
    'print("ready", os.getpid(), flush=True)\\n'
    "while True: time.sleep(1)\\n'\n"
    "child = subprocess.Popen([sys.executable, '-c', code], stdout=subprocess.PIPE, text=True)\n"
    "print(child.stdout.readline().strip(), flush=True)\n"
    "print('ready', os.getpid(), flush=True)\n"
    "while True: time.sleep(1)\n"
)


def test_force_after_ends_a_process_that_stays(pids: list[int]) -> None:
    _, pid = start_stays()
    pids.append(pid)
    began = time.monotonic()
    result = wk.kill(pid, "SIGINT", force_after=0.5)
    assert (result.ok, result.method, result.forced, result.exited) == (True, "kernel32", True, True)
    assert time.monotonic() - began < 3

    _, pid = start_stays()
    pids.append(pid)
    result = wk.kill(pid, "SIGINT", force_after=0.3, wait=0.3)  # the grace waits for the exit past wait
    assert (result.forced, result.exited) == (True, True)

    _, started, log = start_child()
    pids.extend(started)
    result = wk.kill(started[0], "SIGINT", force_after=5)
    assert (result.forced, result.exited) == (False, True)
    assert logged(log) == [f"{started[0]} SIGINT"]


def test_kill_tree_force_after_forces_every_process(pids: list[int]) -> None:
    _, started = start_ready([PYTHON, "-c", STUBBORN_TREE], 2)
    pids.extend(started)
    began = time.monotonic()
    result = wk.kill_tree(started[1], "SIGINT", force_after=0.5)
    assert result.ok
    assert [p.pid for p in result.processes] == started
    assert all(p.forced and p.exited for p in result.processes)
    assert time.monotonic() - began < 4


def test_cancelling_ends_the_wait_and_nothing_is_forced(pids: list[int]) -> None:
    _, pid = start_stays()
    pids.append(pid)

    async def run() -> None:
        task = asyncio.ensure_future(wk.kill_tree_async(pid, "SIGINT", wait=30, force_after=1))
        await asyncio.sleep(0.3)
        task.cancel()
        with pytest.raises(asyncio.CancelledError):
            await task

    began = time.monotonic()
    asyncio.run(run())
    assert time.monotonic() - began < 2
    time.sleep(1.5)
    assert is_running(pid), "not forced after the cancel"


def test_the_command_on_a_tree(pids: list[int]) -> None:
    _, started, log = start_child(depth=1)
    pids.extend(started)
    done = subprocess.run(
        [sys.executable, "-m", "windows_kill", "-SIGINT", "--tree", "--wait=15000", "--json", str(started[1])],
        capture_output=True,
        text=True,
        check=False,
    )
    assert done.returncode == 0, done.stderr
    result = json.loads(done.stdout)
    assert (result["ok"], result["list_status"]) == (True, "ok")
    assert [(p["pid"], p["method"], p["exited"]) for p in result["processes"]] == [
        (started[0], "kernel32", True),
        (started[1], "kernel32", True),
    ]
    assert sorted(logged(log)) == sorted(f"{p} SIGINT" for p in started)


def test_the_command_refuses_sigkill_on_each_process_of_a_tree(pids: list[int]) -> None:
    _, started, log = start_child(depth=1)
    pids.extend(started)
    done = subprocess.run(
        [sys.executable, "-m", "windows_kill", "-SIGKILL", "--tree", "--json", str(started[1])],
        capture_output=True,
        text=True,
        check=False,
    )
    assert done.returncode == 6, done.stderr  # as the executable: listed, each one refused
    result = json.loads(done.stdout)
    assert (result["ok"], result["list_status"]) == (False, "ok")
    assert [(p["pid"], p["reason"]) for p in result["processes"]] == [
        (started[0], "flag-required"),
        (started[1], "flag-required"),
    ]
    assert logged(log) == []


def test_the_command_forces_a_process_that_stays(pids: list[int]) -> None:
    _, pid = start_stays()
    pids.append(pid)
    done = subprocess.run(
        [sys.executable, "-m", "windows_kill", "-SIGINT", "--force-after=300", "--json", str(pid)],
        capture_output=True,
        text=True,
        check=False,
    )
    assert done.returncode == 0, done.stderr
    result = json.loads(done.stdout)
    assert (result["ok"], result["forced"], result["exited"]) == (True, True, True)


def escalate(*args: str, code: int = 0) -> dict[str, object]:
    done = subprocess.run(
        [sys.executable, "-m", "windows_kill", "--allow-terminate", "--json", *args],
        capture_output=True,
        text=True,
        check=False,
    )
    assert done.returncode == code, (done.stdout, done.stderr)
    return dict(json.loads(done.stdout))


def test_the_command_escalates_to_a_break(pids: list[int]) -> None:
    _, pid = start_stays()
    pids.append(pid)
    result = escalate("--escalate=INT:300", str(pid), code=8)
    assert (result["ok"], result["exited"], result["ended_by"]) == (True, False, None)
    result = escalate("--escalate=INT:300ms,BREAK:15s,KILL", str(pid))
    assert (result["signal"], result["ended_by"], result["exited"], result["forced"]) == (
        "SIGBREAK",
        "SIGBREAK",
        True,
        False,
    )
    steps = result["steps"]
    assert isinstance(steps, list)
    assert [(s["signal"], s["ok"], s["exited"]) for s in steps] == [("SIGINT", True, False), ("SIGBREAK", True, True)]
    assert escalate("--escalate=INT:300", str(pid), code=3)["steps"] == []


def test_the_command_escalates_on_a_tree(pids: list[int]) -> None:
    _, started, log = start_child(depth=1)
    pids.extend(started)
    result = escalate("--escalate=INT:15s,BREAK:15s,KILL", "--tree", str(started[1]))
    assert (result["ok"], result["list_status"], result["signal"]) == (True, "ok", "SIGINT")
    processes = result["processes"]
    assert isinstance(processes, list)
    assert [(p["pid"], p["ended_by"], len(p["steps"])) for p in processes] == [(p, "SIGINT", 1) for p in started]
    assert sorted(logged(log)) == sorted(f"{p} SIGINT" for p in started)


def test_stop_service_of_a_missing_service() -> None:
    with pytest.raises(wk.WindowsKillError) as raised:
        wk.stop_service("wk-no-such-service-here")
    assert isinstance(raised.value, ProcessLookupError)
    assert raised.value.win32_error == 1060
    with pytest.raises(ProcessLookupError):
        asyncio.run(wk.stop_service_async("wk-no-such-service-here"))
    result = wk.stop_service("wk-no-such-service-here", reject=False)
    assert asyncio.run(wk.stop_service_async("wk-no-such-service-here", reject=False)) == result
    assert not result.ok
    assert result.status == "no-such-process"
    assert result.method is None, "nothing was asked"
    assert result.win32_error == 1060


def test_find_and_kill_matching_reach_only_the_processes_started_here(pids: list[int]) -> None:
    # A token only these processes' command lines hold: a search never names a common program.
    token = f"wk-match-{os.getpid()}-{time.monotonic_ns()}"
    for _ in range(2):
        process, _ = start_ready([PYTHON, "-c", STAYS, token], 1)
        pids.append(process.pid)
    found = wk.find(command_line=token)
    assert sorted(p.pid or 0 for p in found) == sorted(pids)
    for p in found:
        p.close()
        assert p.pid is None
    with pytest.raises(wk.WindowsKillError) as refused:
        wk.kill_matching("SIGKILL", command_line=token)
    assert refused.value.code == "ERR_WINDOWS_KILL_SEVERAL_MATCHES"
    assert isinstance(refused.value.result, wk.KillTreeResult)
    assert refused.value.result.list_status == "several-matches"
    assert sorted(p.pid for p in refused.value.result.processes) == sorted(pids)  # which match, nothing sent
    assert all(is_running(pid) for pid in pids)  # nothing was sent
    result = wk.kill_matching("SIGKILL", command_line=token, all=True, wait=10)
    assert result.ok
    assert sorted(e.pid for e in result.processes) == sorted(pids)
    assert wk.find(command_line=token) == []
    with pytest.raises(ProcessLookupError):
        wk.kill_matching("SIGKILL", command_line=token)


def test_kill_and_kill_tree_send_through_a_matched_process(pids: list[int]) -> None:
    token = f"wk-held-{os.getpid()}-{time.monotonic_ns()}"
    for _ in range(2):
        process, _ = start_ready([PYTHON, "-c", STAYS, token], 1)
        pids.append(process.pid)
    found = sorted(wk.find(command_line=token), key=lambda p: p.pid or 0)
    assert [p.pid for p in found] == sorted(pids)
    first, second = found
    with first, second:
        pid = first.pid
        result = asyncio.run(wk.kill_async(first, "SIGKILL", wait=10))
        assert (result.ok, result.pid, result.exited) == (True, pid, True)
        assert wk.kill(first, "SIGKILL", reject=False).status == "no-such-process", "exited, and still held"

        root = second.pid
        tree = wk.kill_tree(second, "SIGKILL", wait=10)
        assert tree.ok
        assert (tree.pid, [e.pid for e in tree.processes]) == (root, [root])
        # The root has exited, but the match still holds it: its entry says so, and nothing goes to another process.
        again = wk.kill_tree(second, "SIGKILL", reject=False)
        assert [(e.pid, e.status) for e in again.processes] == [(root, "no-such-process")]
    with pytest.raises(TypeError, match="no pid"):
        wk.kill(first, "SIGKILL")


def test_the_command_searches_and_reads_pids_from_stdin(pids: list[int]) -> None:
    """python -m windows_kill with a search and with -, on processes started here only (a token in their command
    lines; the search skips the command itself, whose command line holds it too)."""
    token = f"wk-cli-{os.getpid()}-{time.monotonic_ns()}"
    for _ in range(2):
        process, _ = start_ready([PYTHON, "-c", STAYS, token], 1)
        pids.append(process.pid)

    def command(*args: str, stdin: str = "") -> tuple[int, str, str]:
        done = subprocess.run(
            [sys.executable, "-m", "windows_kill", *args], input=stdin, capture_output=True, text=True, check=False
        )
        return done.returncode, done.stdout, done.stderr

    code, _, err = command("-SIGKILL", "--allow-terminate", f"--command-line={token}")
    assert (code, err.startswith("Error: 2 processes match: ")) == (9, True), err
    assert all(is_running(pid) for pid in pids), "several, without --all: nothing sent"
    code, out, _ = command("-0", "--json", "--all", f"--command-line={token}")
    results = json.loads(out)["results"]
    assert (code, sorted(r["pid"] for r in results)) == (0, sorted(pids))
    for r in results:
        assert (r["status"], r["program"], r["parent_pid"]) == ("ok", "console", os.getpid())
        assert r["machine"] in ("x64", "x86", "arm64")
        assert isinstance(r["elevated"], bool)
        assert isinstance(r["session"], int)
        assert re.fullmatch(r"\d{4}-\d\d-\d\dT\d\d:\d\d:\d\d\.\d{3}Z", r["started"])
        assert r["path"].lower().endswith(".exe")
    code, out, _ = command("-0", "--json", "-", stdin=f"{pids[0]}\n{pids[1]} {pids[0]}\n")
    data = json.loads(out)
    assert (code, data["list_status"], data["matches"], [r["ok"] for r in data["results"]]) == (
        0,
        "ok",
        pids,
        [True, True],
    )
    code, _, err = command("-SIGKILL", "--ok-if-missing", "-", stdin=f"4294967292 {pids[0]}")
    assert (code, "Pid doesn't exist" in err) == (6, True), "the live one's failure: no --allow-terminate"
    for args in (["4294967292"], ["--tree", "4294967292"], ["--explain", "4294967292"], [f"--name={token}.exe"]):
        assert command("-SIGINT", *args)[0] == 3, args
        assert command("-SIGINT", "--ok-if-missing", *args)[0] == 0, args
    # -0 --wait: nothing is sent, so they go on; a tree of each is itself, and maybe a venv launcher's interpreter.
    code, out, _ = command("-0", "--wait=100", "--json", "--all", f"--command-line={token}")
    data = json.loads(out)
    assert (code, data["ok"], [r["exited"] for r in data["results"]]) == (8, False, [False, False])
    assert all(r["path"] for r in data["results"])
    assert command("-0", "--wait=100", "--tree", str(pids[0]))[0] == 8
    assert command("-0", "--wait=100", "4294967292")[0] == 3
    assert all(is_running(pid) for pid in pids)
    wait_handles = _native.wait_handles

    def end_then_wait(handles: list[int], wait_ms: int, cancel: _native.Cancel | None) -> list[bool]:
        assert wk.kill(pids[0], "SIGKILL", wait=10).exited  # the command holds it by now
        return wait_handles(handles, wait_ms, cancel)

    with pytest.MonkeyPatch.context() as patch, contextlib.redirect_stdout(io.StringIO()) as printed:
        patch.setattr(_native, "wait_handles", end_then_wait)
        assert cli.main(["-0", "--wait=30s", "--json", str(pids[0])]) == 0
    assert json.loads(printed.getvalue())["exited"] is True
    process, _ = start_ready([PYTHON, "-c", STAYS, token], 1)
    pids[0] = process.pid
    code, out, _ = command("-0", "-", stdin=str(os.getpid()))
    assert code == 9, "the caller's ancestors are refused (wk_check_not_protected)"
    code, out, _ = command(
        "-SIGKILL", "--allow-terminate", "--wait=10000", "--all", "--json", f"--command-line={token}"
    )
    data = json.loads(out)
    assert (code, data["ok"], sorted(data["matches"])) == (0, True, sorted(pids))
    assert not any(is_running(pid) for pid in pids)
