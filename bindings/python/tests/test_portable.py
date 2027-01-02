"""Runs on every platform: the package's shape, argument checks, and off Windows the os.kill path."""

from __future__ import annotations

import _thread
import ast
import asyncio
import ctypes
import dataclasses
import errno
import io
import json
import logging
import math
import os
import pathlib
import pickle
import re
import signal
import subprocess
import sys
import threading
import time
import types
import typing
from collections.abc import Callable
from typing import Any

import pytest
from helpers import IS_WINDOWS, NO_SUCH_PID, PYTHON, logged, own, start_child, start_stays

import windows_kill as wk
from windows_kill import __main__ as cli
from windows_kill import _api, _native
from windows_kill._native import NativeLoadError
from windows_kill._version import LIBRARY_VERSION

OFF_WINDOWS = "windows-kill: this command works on Windows only. Here, use kill.\n"


def main(argv: list[str]) -> int:
    """The command as it runs on Windows, whatever this platform: off Windows it only refuses."""
    with pytest.MonkeyPatch.context() as patch:
        patch.setattr(sys, "platform", "win32")
        return cli.main(argv)


def test_exports() -> None:
    for name in ("kill", "kill_tree", "stop_service", "kill_async", "kill_tree_async", "stop_service_async"):
        assert callable(getattr(wk, name)), name
    assert issubclass(wk.WindowsKillError, OSError)
    assert sorted(wk.__all__) == sorted(name for name in wk.__all__ if hasattr(wk, name))
    assert wk.__version__.startswith(LIBRARY_VERSION.split("-")[0])


def test_importing_has_no_side_effects() -> None:
    code = (
        "import sys, windows_kill\n"
        "assert 'windows_kill._native' in sys.modules\n"
        "from windows_kill import _native\n"
        "assert _native._library is None, 'the library is loaded on the first call that needs it'\n"
    )
    subprocess.run([sys.executable, "-c", code], check=True)


BAD_ARGUMENTS: list[tuple[type[Exception], tuple[Any, ...], dict[str, Any]]] = [
    (TypeError, ("123", "SIGINT"), {}),
    (TypeError, (object(), "SIGINT"), {}),
    (TypeError, (True, "SIGINT"), {}),
    (ValueError, (0, "SIGINT"), {}),
    (ValueError, (-4, "SIGINT"), {}),
    (TypeError, (1.5, "SIGINT"), {}),
    (TypeError, (NO_SUCH_PID, {}), {}),
    (TypeError, (NO_SUCH_PID, True), {}),
    (TypeError, (types.SimpleNamespace(pid=None), "SIGINT"), {}),
    (ValueError, (NO_SUCH_PID, -1), {}),
    (ValueError, (NO_SUCH_PID, "SIGINT"), {"methods": []}),
    (ValueError, (NO_SUCH_PID, "SIGINT"), {"methods": ["bogus"]}),
    (ValueError, (NO_SUCH_PID, "SIGINT"), {"methods": "helper"}),
    (ValueError, (NO_SUCH_PID, "SIGINT"), {"methods": ["service"]}),
    (ValueError, (NO_SUCH_PID, "SIGINT"), {"wait": -1}),
    (ValueError, (NO_SUCH_PID, "SIGINT"), {"wait": float("nan")}),
    (TypeError, (NO_SUCH_PID, "SIGINT"), {"wait": "1"}),
    (TypeError, (NO_SUCH_PID, "SIGINT"), {"trace": 1}),
    (TypeError, (NO_SUCH_PID, "SIGINT"), {"reject": "no"}),
    (ValueError, (NO_SUCH_PID, "SIGINT"), {"close_ends_process": 1}),
    (ValueError, (NO_SUCH_PID, "SIGCLOSE"), {"close_ends_process": 0}),
    (ValueError, (NO_SUCH_PID, "SIGCLOSE"), {"close_ends_process": 3601}),
    (ValueError, (NO_SUCH_PID, "SIGINT"), {"reject": False, "wait": -1}),
    (ValueError, (NO_SUCH_PID, "SIGINT"), {"force_after": -1}),
    (TypeError, (NO_SUCH_PID, "SIGINT"), {"force_after": "1"}),
    (ValueError, (NO_SUCH_PID, "SIGINT"), {"force_after": 2, "wait": 1}),
    (ValueError, (NO_SUCH_PID, "SIGKILL"), {"force_after": 1}),
    (ValueError, (NO_SUCH_PID, signal.SIGTERM), {"force_after": 1, "wait": 0.5}),
    (ValueError, (NO_SUCH_PID, 0), {"force_after": 1}),
]


@pytest.mark.parametrize(("error", "args", "options"), BAD_ARGUMENTS)
def test_argument_checks(error: type[Exception], args: tuple[Any, ...], options: dict[str, Any]) -> None:
    with pytest.raises(error):
        wk.kill(*args, **options)
    with pytest.raises(error):
        asyncio.run(wk.kill_async(*args, **options))


def test_tree_argument_checks() -> None:
    with pytest.raises(TypeError):
        wk.kill_tree(NO_SUCH_PID, "SIGINT", allow_console_wide=True)  # type: ignore[call-arg]
    with pytest.raises(TypeError):
        wk.kill_tree(NO_SUCH_PID, "SIGINT", close_ends_process=True)  # type: ignore[call-arg]
    with pytest.raises(TypeError):
        wk.kill_tree(NO_SUCH_PID, "SIGINT", descendants_only=1)  # type: ignore[arg-type]
    with pytest.raises(TypeError):
        wk.kill_tree(NO_SUCH_PID, "SIGINT", end_batch_prompt=1)  # type: ignore[arg-type]
    with pytest.raises(TypeError):
        wk.kill(NO_SUCH_PID, "SIGKILL", ctrl_c_exit_code=1)  # type: ignore[arg-type]
    with pytest.raises(ValueError, match="non-empty"):
        asyncio.run(wk.kill_tree_async(NO_SUCH_PID, "SIGINT", methods=[]))


def test_windows_kill_error() -> None:
    error = wk._api._error("ESRCH", "kill ESRCH: no process 4", 4)
    assert isinstance(error, wk.WindowsKillError)
    assert isinstance(error, ProcessLookupError)
    assert error.code == "ESRCH"
    assert error.errno == errno.ESRCH
    assert error.pid == 4
    assert str(error) == "kill ESRCH: no process 4"
    assert isinstance(wk._api._error("EPERM", "x"), PermissionError)
    assert isinstance(wk._api._error("ETIMEDOUT", "x"), TimeoutError)
    plain = wk._api._error("ERR_WINDOWS_KILL_NO_METHOD", "x")
    assert type(plain) is wk.WindowsKillError
    assert plain.errno is None
    copy = pickle.loads(pickle.dumps(error))
    assert type(copy) is type(error)
    assert (copy.code, copy.pid, str(copy)) == ("ESRCH", 4, str(error))


def test_results_are_frozen() -> None:
    result = a_result()
    with pytest.raises(AttributeError):
        result.ok = False  # type: ignore[misc]
    assert pickle.loads(pickle.dumps(result)) == result


def test_result_fields_go_by_name_only() -> None:
    results = [value for value in vars(wk).values() if dataclasses.is_dataclass(value)]
    assert len(results) == 7
    for result in results:  # a later version can then add a field anywhere
        assert all(field.kw_only for field in dataclasses.fields(result)), result
        assert vars(result)["__match_args__"] == (), result


def test_explain_checks_its_arguments_and_is_windows_only() -> None:
    with pytest.raises(ValueError, match="signal 0"):
        wk.explain(NO_SUCH_PID, 0)
    with pytest.raises(TypeError):
        wk.explain("123", "SIGINT")  # type: ignore[arg-type]
    with pytest.raises(ValueError, match="methods"):
        wk.explain(NO_SUCH_PID, "SIGINT", methods=[])
    with pytest.raises(ValueError, match="SIGCLOSE only"):
        wk.explain(NO_SUCH_PID, "SIGINT", close_ends_process=True)
    # Refused as kill() refuses them; a wait kill() takes is checked, then doesn't apply.
    with pytest.raises(ValueError, match="force_after"):
        wk.explain(NO_SUCH_PID, "SIGKILL", force_after=1)
    with pytest.raises(ValueError, match="less than force_after"):
        wk.explain(NO_SUCH_PID, "SIGINT", wait=1, force_after=2)
    if not IS_WINDOWS:
        for options in ({}, {"wait": 2, "force_after": 1, "trace": True}):
            with pytest.raises(wk.WindowsKillError) as raised:
                wk.explain(NO_SUCH_PID, "SIGINT", **options)  # type: ignore[arg-type]
            assert raised.value.code == "ENOTSUP"


def test_set_trace_gives_each_line_to_the_callback_and_drops_an_exception(monkeypatch: pytest.MonkeyPatch) -> None:
    # The library's side is faked; the line goes through the real ctypes callback, as the library calls it.
    native: list[object] = []
    monkeypatch.setattr(_api, "_IS_WINDOWS", True)
    monkeypatch.setattr(_native, "library", lambda: types.SimpleNamespace(set_trace=lambda fn, _: native.append(fn)))
    monkeypatch.setattr(_native, "_trace", None)
    line = _native.TraceEvent(ctypes.sizeof(_native.TraceEvent), 4120, 2, 0x01, 2, 5, 0x01, b"[windows-kill] method=x")
    stop = _native.TraceEvent(ctypes.sizeof(_native.TraceEvent), 0, 0, 0x40, 3, 0, 0, b"stop")
    got: list[wk.TraceEvent] = []
    wk.set_trace(got.append)
    _native._on_trace(ctypes.pointer(line), None)
    _native._on_trace(ctypes.pointer(stop), None)
    wk.set_trace(lambda _: 1 / 0)
    _native._on_trace(ctypes.pointer(line), None)  # dropped: nothing leaves the callback
    wk.set_trace(None)
    _native._on_trace(ctypes.pointer(line), None)
    assert native == [_native._on_trace_address, _native._on_trace_address, None]
    assert got == [
        wk.TraceEvent(
            pid=4120,
            signal="SIGINT",
            method="helper",
            outcome="failed",
            win32_error=5,
            others_may_have_received=True,
            process_not_ended=False,
            text="[windows-kill] method=x",
        ),
        wk.TraceEvent(
            pid=0,
            signal=None,
            method="service",
            outcome="requested",
            win32_error=0,
            others_may_have_received=False,
            process_not_ended=False,
            text="stop",
        ),
    ]
    with pytest.raises(TypeError):
        wk.set_trace("print")  # type: ignore[arg-type]


def test_set_helper_timeout_passes_milliseconds_and_refuses_what_the_library_would(
    monkeypatch: pytest.MonkeyPatch,
) -> None:
    calls: list[int] = []

    def set_helper_timeout(ms: int) -> int:
        calls.append(ms)
        return 0

    monkeypatch.setattr(_api, "_IS_WINDOWS", True)
    monkeypatch.setattr(_native, "library", lambda: types.SimpleNamespace(set_helper_timeout=set_helper_timeout))
    wk.set_helper_timeout(2.5)
    wk.set_helper_timeout(0.0001)  # rounded up, never to 0
    wk.set_helper_timeout(3600)
    wk.set_helper_timeout(None)  # the default again
    assert calls == [2500, 1, 3_600_000, 0]
    for bad in (3600.001, 0, -1, math.nan):
        with pytest.raises(ValueError, match="helper_timeout"):
            wk.set_helper_timeout(bad)
    for wrong in ("10", True):
        with pytest.raises(TypeError):
            wk.set_helper_timeout(wrong)  # type: ignore[arg-type]
    assert len(calls) == 4  # nothing refused reached the library
    monkeypatch.setattr(_api, "_IS_WINDOWS", False)
    wk.set_helper_timeout(5)
    assert len(calls) == 4


def test_an_explanation_is_what_the_library_filled_in(monkeypatch: pytest.MonkeyPatch) -> None:
    header = (_REPO / "include" / "windows_kill.h").read_text(encoding="utf-8")
    size = re.search(r"#define WK_EXPLANATION_SIZE_4_0 (\d+)u", header)
    assert size is not None
    assert ctypes.sizeof(_native.Explanation) == int(size.group(1))
    raw = _native.Explanation(
        status=7, method=0x02, notes=0x04 | 0x08 | 0x10, machine=0x8664, subsystem=3, ignores_ctrl_c=1
    )
    raw.others_on_console = -1
    raw.kernel32.check = 2
    raw.helper.check, raw.helper.reason = 3, 4
    raw.window.check, raw.window.win32_error = 3, 5
    calls: list[tuple[int, ...]] = []

    def stand_in(*args: int) -> _native.Explanation:
        calls.append(args)
        return raw

    monkeypatch.setattr(_api, "_IS_WINDOWS", True)
    monkeypatch.setattr(_native, "explain", stand_in)
    e = wk.explain(4, "SIGINT", break_if_ctrl_c_ignored=True)
    assert calls == [(4, 2, _api._METHOD_DEFAULT, _api._FLAG_BREAK_IF_CTRL_C_IGNORED, 0)]
    assert e == wk.KillExplanation(
        ok=True,
        requested=True,
        pid=4,
        signal="SIGINT",
        method="kernel32",
        status="requested",
        reason=None,
        win32_error=0,
        ctrl_c_ignored=True,
        sent_break=True,
        gui_program=True,
        machine=0x8664,
        subsystem=3,
        ignores_ctrl_c=True,
        others_on_console=None,
        kernel32=wk.KillMethodCheck(check="unsure", reason=None, win32_error=0),
        helper=wk.KillMethodCheck(check="refused", reason="shared-console", win32_error=0),
        window=wk.KillMethodCheck(check="refused", reason=None, win32_error=5),
        terminate=wk.KillMethodCheck(check="not-tried", reason=None, win32_error=0),
    )
    # SIGKILL is the opt-in to terminate, as in kill(); SIGCLOSE takes close_ends_process.
    wk.explain(4, "SIGKILL", methods=["terminate"])
    wk.explain(4, "SIGCLOSE", close_ends_process=2)
    assert calls[1:] == [(4, 9, 0x20, _api._FLAG_ALLOW_TERMINATE, 0), (4, 0x101, _api._METHOD_DEFAULT, 0, 2000)]
    # What the package answers itself, as kill() does: nothing asked of the library.
    calls.clear()
    assert wk.explain(4, "SIGHUP").status == "invalid-argument"
    exited = wk.explain(types.SimpleNamespace(pid=4, returncode=0), "SIGINT")
    assert (exited.status, exited.method, exited.ignores_ctrl_c, exited.kernel32.check) == (
        "no-such-process",
        None,
        None,
        "not-tried",
    )
    assert calls == []


@pytest.mark.skipif(IS_WINDOWS, reason="off Windows only")
def test_off_windows_os_kill(pids: list[int]) -> None:
    process, started, log = start_child()
    pids.extend(started)
    result = wk.kill(process, "SIGINT", wait=10)
    assert result.ok
    assert result.method == "os.kill"
    assert result.exited is True
    assert logged(log) == [f"{started[0]} SIGINT"]

    _, started, log = start_child()
    pids.extend(started)
    result = asyncio.run(wk.kill_async(started[0], signal.SIGINT, wait=10))
    assert result.exited is True
    assert logged(log) == [f"{started[0]} SIGINT"]

    gone = NO_SUCH_PID
    with pytest.raises(ProcessLookupError) as caught:
        wk.kill(gone, "SIGINT")
    assert isinstance(caught.value, wk.WindowsKillError)
    assert caught.value.code == "ESRCH"
    sent = wk.kill(gone, "SIGINT", reject=False)
    assert not sent.ok
    assert sent.status == "no-such-process"
    for name in ("SIGBREAK", "SIGCLOSE", "SIGSHUTDOWN"):
        with pytest.raises(wk.WindowsKillError) as invalid:
            wk.kill(gone, name)
        assert invalid.value.code == "EINVAL"
    with pytest.raises(wk.WindowsKillError) as unsupported:
        wk.kill_tree(gone, "SIGINT")
    assert unsupported.value.code == "ENOTSUP"
    with pytest.raises(wk.WindowsKillError) as unsupported:
        asyncio.run(wk.kill_tree_async(gone, "SIGINT"))
    assert unsupported.value.code == "ENOTSUP"
    with pytest.raises(ValueError, match="positive"):
        wk.kill(0x80000000, "SIGINT")


@pytest.mark.skipif(IS_WINDOWS, reason="off Windows only")
def test_off_windows_wait_times_out(pids: list[int]) -> None:
    process = own(
        subprocess.Popen(
            [
                PYTHON,
                "-c",
                "import signal, time; signal.signal(2, lambda *_: None); print('ready', flush=True); time.sleep(60)",
            ],
            stdout=subprocess.PIPE,
            text=True,
        )
    )
    pids.append(process.pid)
    assert process.stdout is not None
    process.stdout.readline()
    with pytest.raises(TimeoutError):
        wk.kill(process, "SIGINT", wait=0.2)
    result = wk.kill(process.pid, "SIGINT", wait=0.2, reject=False)
    assert result.ok
    assert result.exited is False


def test_an_exited_process_is_not_signaled() -> None:
    process = subprocess.Popen([PYTHON, "-c", "pass"])
    process.wait()
    with pytest.raises(ProcessLookupError):
        wk.kill(process, "SIGINT")
    result = wk.kill(process, "SIGTERM", reject=False)
    assert not result.ok
    assert result.status == "no-such-process"
    with pytest.raises(ProcessLookupError):
        wk.kill_tree(process, "SIGINT")
    assert wk.kill_tree(process, "SIGINT", reject=False).list_status == "no-such-process"
    with pytest.raises(ProcessLookupError):
        asyncio.run(wk.kill_async(process, "SIGINT"))


def _kill_awaited(target: Any, sig: Any, **options: Any) -> wk.KillResult:
    return asyncio.run(wk.kill_async(target, sig, **options))


def _kill_tree_awaited(target: Any, sig: Any, **options: Any) -> wk.KillTreeResult:
    return asyncio.run(wk.kill_tree_async(target, sig, **options))


@pytest.mark.parametrize("windows", sorted({IS_WINDOWS, True}))
@pytest.mark.parametrize("call", [wk.kill, _kill_awaited, wk.kill_tree, _kill_tree_awaited])
def test_a_signal_that_is_not_supported_comes_before_an_exited_process(
    monkeypatch: pytest.MonkeyPatch, call: Callable[..., Any], windows: bool
) -> None:
    process = subprocess.Popen([PYTHON, "-c", "pass"])
    process.wait()
    sent: list[object] = []
    monkeypatch.setattr(_api, "_IS_WINDOWS", windows)
    monkeypatch.setattr(os, "kill", lambda *args: sent.append(args))
    monkeypatch.setattr(_native, "send", lambda *args: sent.append(args))
    monkeypatch.setattr(_native, "tree", lambda *args: sent.append(args))
    tree = call in (wk.kill_tree, _kill_tree_awaited)
    status = "list_status" if tree else "status"
    # Trees take Windows' signals on every platform.
    for sig in ("SIGHUP" if windows or tree else "SIGCLOSE", "SIGNOPE", *([1] if windows or tree else [])):
        with pytest.raises(wk.WindowsKillError) as caught:
            call(process, sig)
        assert caught.value.code == "EINVAL"
        assert getattr(call(process, sig, reject=False), status) == "invalid-argument"
        assert getattr(call(process, sig, reject=False, wait=1), status) == "invalid-argument"
    for sig in ("SIGINT", 9):
        with pytest.raises(ProcessLookupError):
            call(process, sig)
        assert getattr(call(process, sig, reject=False), status) == "no-such-process"
        assert getattr(call(process, sig, reject=False, wait=1), status) == "no-such-process"
    assert sent == []


def test_a_matched_process_is_sent_through_a_copy_of_its_handle(monkeypatch: pytest.MonkeyPatch) -> None:
    """kill() and kill_tree(), blocking and awaited, send through a copy of the held handle, closed after the call;
    explain() goes by the PID (wk_explain has no handle form); a closed match is refused before anything is sent."""
    calls: list[tuple[object, ...]] = []
    copies = iter(range(201, 300))

    def duplicate(handle: int) -> int:
        copy = next(copies)
        calls.append(("duplicate", handle, copy))
        return copy

    def send(pid: int, *args: Any) -> _native.Outcome:
        calls.append(("send", pid, args[-1]))
        return _native.Outcome(pid=pid, status=0, method=1)

    def tree(pid: int, *args: Any) -> _native.TreeOutcome:
        calls.append(("tree", pid, args[-1]))
        return _native.TreeOutcome(status=0, ok=True, entries=[_native.Outcome(pid=pid, status=0, method=1)])

    def explain(pid: int, *_: Any) -> _native.Explanation:
        calls.append(("explain", pid))
        return _native.Explanation(ctypes.sizeof(_native.Explanation))

    monkeypatch.setattr(_api, "_IS_WINDOWS", True)
    monkeypatch.setattr(_native, "duplicate_handle", duplicate)
    monkeypatch.setattr(_native, "close_handle", lambda handle: calls.append(("close", handle)))
    monkeypatch.setattr(_native, "send", send)
    monkeypatch.setattr(_native, "tree", tree)
    monkeypatch.setattr(_native, "explain", explain)
    # Fake handles, each closed in its with block while close_handle is the stand-in.
    with wk.MatchedProcess(8, 100) as match:
        assert wk.kill(match, "SIGINT").pid == 8
        assert asyncio.run(wk.kill_async(match, "SIGINT")).pid == 8
        assert wk.kill_tree(match, "SIGINT").pid == 8
        assert asyncio.run(wk.kill_tree_async(match, "SIGINT")).pid == 8
        assert wk.explain(match, "SIGINT").pid == 8
        assert wk.kill(8, "SIGINT").pid == 8
        assert wk.kill_tree(8, "SIGINT").pid == 8
    assert calls == [
        ("duplicate", 100, 201),
        ("send", 8, 201),
        ("close", 201),
        ("duplicate", 100, 202),
        ("send", 8, 202),
        ("close", 202),
        ("duplicate", 100, 203),
        ("tree", 8, 203),
        ("close", 203),
        ("duplicate", 100, 204),
        ("tree", 8, 204),
        ("close", 204),
        ("explain", 8),
        ("send", 8, None),
        ("tree", 8, None),
        ("close", 100),
    ]
    calls.clear()
    for call in (wk.kill, _kill_awaited, wk.kill_tree, _kill_tree_awaited):
        with pytest.raises(TypeError, match="no pid"):
            call(match, "SIGINT")
    with pytest.raises(TypeError, match="no pid"):
        match._copy()  # a close() from another thread after the checks: no copy, nothing sent
    match.close()
    assert calls == [], "nothing sent, and closed once"

    # Closed once the awaited call has started, while its thread is held before the send: the copy was made on the
    # event loop, so the send still goes through it.
    gate = threading.Event()
    for name, async_call in (("send", wk.kill_async), ("tree", wk.kill_tree_async)):
        held = getattr(_api, f"_{name}")
        monkeypatch.setattr(_api, f"_{name}", lambda *args, held=held: gate.wait(10) and held(*args))

        async def close_while_sending(call: Callable[..., Any]) -> int:
            with wk.MatchedProcess(8, 100) as closing:
                task = asyncio.create_task(call(closing, "SIGINT"))
                await asyncio.sleep(0)  # the call has started, and its thread waits at the gate
            gate.set()
            return int((await task).pid)

        calls.clear()
        gate.clear()
        assert asyncio.run(close_while_sending(async_call)) == 8
        copy = calls[0][2]
        assert calls == [("duplicate", 100, copy), ("close", 100), (name, 8, copy), ("close", copy)]
        monkeypatch.setattr(_api, f"_{name}", held)

    # A copy whose send never runs (the wait's cancel or the thread can't be made) is closed at once, not by the GC.
    class NoThread:
        def __init__(self, **_: Any) -> None:
            pass

        def start(self) -> None:
            raise RuntimeError("can't start new thread")

    def no_cancel() -> None:
        raise OSError(1450, "can't create the cancel event")

    for owner, attribute, stand_in in ((threading, "Thread", NoThread), (_native, "Cancel", no_cancel)):
        before = getattr(owner, attribute)
        monkeypatch.setattr(owner, attribute, stand_in)
        for call in (_kill_awaited, _kill_tree_awaited, wk.kill, wk.kill_tree):
            calls.clear()
            with wk.MatchedProcess(8, 100) as unsent, pytest.raises((RuntimeError, OSError), match="can't"):
                call(unsent, "SIGINT", wait=1)
            copy = calls[0][2]
            assert calls == [("duplicate", 100, copy), ("close", copy), ("close", 100)]
        monkeypatch.setattr(owner, attribute, before)
    calls.clear()

    # Blocking with a wait, the send runs on a worker thread: closed before that runs, the copy still sends.
    interruptible = _api._interruptible
    for name, call in (("send", wk.kill), ("tree", wk.kill_tree)):
        calls.clear()
        with wk.MatchedProcess(8, 100) as closing:

            def closed_first(run: Callable[[Any], Any], *_: Any, closing: wk.MatchedProcess = closing) -> Any:
                closing.close()
                return run(None)

            monkeypatch.setattr(_api, "_interruptible", closed_first)
            assert call(closing, "SIGINT", wait=1, reject=False).pid == 8
        copy = calls[0][2]
        assert calls == [("duplicate", 100, copy), ("close", 100), (name, 8, copy), ("close", copy)]
    monkeypatch.setattr(_api, "_interruptible", interruptible)
    calls.clear()

    # A copy that can't be made sends nothing.
    def refuse(_: int) -> int:
        raise OSError(1450, "out of resources")

    monkeypatch.setattr(_native, "duplicate_handle", refuse)
    with wk.MatchedProcess(8, 100) as other, pytest.raises(OSError, match="out of resources"):
        wk.kill(other, "SIGINT")
    assert calls == [("close", 100)]
    # Nor does a call that sends nothing through it need a copy: signal 0, or a signal Windows doesn't have.
    monkeypatch.setattr(_native, "exists", lambda pid: _native.Outcome(pid=pid, status=0))
    with wk.MatchedProcess(8, 100) as other:
        assert wk.kill(other, 0).ok
        assert wk.kill(other, "SIGHUP", reject=False).status == "invalid-argument"
        assert asyncio.run(wk.kill_async(other, "SIGHUP", reject=False)).status == "invalid-argument"
        assert wk.kill_tree(other, "SIGHUP", reject=False, wait=1).list_status == "invalid-argument"


def test_each_call_is_logged(caplog: pytest.LogCaptureFixture) -> None:
    with caplog.at_level(logging.DEBUG, logger="windows_kill"):
        wk.kill(NO_SUCH_PID, "SIGINT", reject=False)
    assert caplog.messages == [
        f"kill pid {NO_SUCH_PID} signal SIGINT: no-such-process, method None, win32 error 0, exited None, forced False"
    ]


@pytest.mark.skipif(IS_WINDOWS, reason="off Windows only")
def test_off_windows_force_after(pids: list[int]) -> None:
    process, pid = start_stays()
    pids.append(pid)
    began = time.monotonic()
    result = wk.kill(process, "SIGINT", force_after=0.3)
    assert (result.ok, result.forced, result.exited) == (True, True, True)
    assert time.monotonic() - began < 3

    _, pid = start_stays()
    pids.append(pid)
    result = wk.kill(pid, "SIGINT", force_after=0.3, wait=0.3)  # a bare PID; the grace still waits for the exit
    assert (result.forced, result.exited) == (True, True)

    _, started, log = start_child()
    pids.extend(started)
    result = wk.kill(started[0], "SIGINT", force_after=5)
    assert (result.forced, result.exited) == (False, True), "it exited on its own: nothing forced"
    assert logged(log) == [f"{started[0]} SIGINT"]


def test_cancelling_the_task_ends_the_wait(pids: list[int]) -> None:
    process, pid = start_stays()
    pids.append(pid)

    async def run() -> None:
        task = asyncio.ensure_future(wk.kill_async(pid, "SIGINT", wait=30, force_after=1))
        await asyncio.sleep(0.3)
        task.cancel()
        with pytest.raises(asyncio.CancelledError):
            await task

    began = time.monotonic()
    asyncio.run(run())
    deadline = time.monotonic() + 2
    while any(t.name == "windows-kill" for t in threading.enumerate()) and time.monotonic() < deadline:
        time.sleep(0.02)
    assert not any(t.name == "windows-kill" for t in threading.enumerate()), "the call's thread ended"
    assert time.monotonic() - began < 2
    time.sleep(1)  # past force_after: nothing was forced after the cancel
    assert process.poll() is None, "still running (a killed, unreaped child would still answer signal 0)"


def test_exists_is_signal_0_as_a_bool() -> None:
    assert wk.exists(os.getpid()) is True  # this process: nothing is sent, so this test goes on
    assert wk.exists(NO_SUCH_PID) is False
    ended = subprocess.Popen([sys.executable, "-c", "pass"])
    ended.wait()
    assert wk.exists(ended) is False  # an exited Popen: its PID may be another process's now
    with pytest.raises(ValueError, match="positive integer"):
        wk.exists(0)
    if IS_WINDOWS:
        with pytest.raises(wk.WindowsKillError) as caught:
            wk.exists(NO_SUCH_PID + 1)  # a PID Windows never gives out
        assert caught.value.code == "EINVAL"


def run_command(*args: str) -> tuple[int, str, str]:
    done = subprocess.run([sys.executable, "-m", "windows_kill", *args], capture_output=True, text=True, check=False)
    return done.returncode, done.stdout, done.stderr


def test_the_command_usage(capsys: pytest.CaptureFixture[str]) -> None:
    assert main(["--version"]) == 0
    assert capsys.readouterr().out.startswith(f"Windows Kill {LIBRARY_VERSION}\n")
    assert main(["-h"]) == 0
    assert "--json" in capsys.readouterr().out
    assert main(["-l"]) == 0
    for args in (
        [],
        ["-SIGINT"],
        ["1234"],
        ["-SIGHUP", "1234"],
        ["-l", "--json"],
        ["-l", "21"],
        ["-l", "-SIGINT", "5"],
        ["-1", "1234"],
        ["-3", "1234"],
        ["-6", "1234"],
        ["-SIGINT", "-SIGBREAK", "1234"],
        ["-SIGINT", "12", "34"],
        ["-SIGINT", "0"],
        ["-SIGINT", "x"],
        ["-SIGINT", "4294967296"],
        ["-SIGINT", "+1236"],  # digits only, as the C command line takes it
        ["-SIGINT", " 1236"],
        ["-SIGINT", "9" * 5000],
        ["-SIGINT", "--wait=-1", "1234"],
        ["-SIGINT", "--wait=3600001", "1234"],
        ["-SIGINT", "--method=bogus", "1234"],
        ["-SIGINT", "--close-ends-process", "1234"],
        ["-SIGINT", "--tree", "--descendants-only", "1234"],
        ["-SIGCLOSE", "--tree", "--close-ends-process", "1234"],
        ["-SIGINT", "--tree", "--allow-console-wide", "1234"],
        ["-SIGINT", "--force-after=x", "1234"],
        ["-SIGKILL", "--allow-terminate", "--force-after=100", "1234"],
        ["-SIGINT", "--force-after=200", "--wait=100", "1234"],
    ):
        assert main(args) == 1, args
    assert run_command("--version")[0] == (0 if IS_WINDOWS else 1)


@pytest.mark.skipif(not IS_WINDOWS, reason="the command runs on Windows only")
def test_the_command_json(pids: list[int]) -> None:
    code, out, _ = run_command("-SIGINT", "--json", str(NO_SUCH_PID))
    assert code == 3
    assert json.loads(out) == {
        "ok": False,
        "requested": False,
        "pid": NO_SUCH_PID,
        "signal": "SIGINT",
        "method": None,
        "status": "no-such-process",
        "reason": None,
        "win32_error": 0,
        "others_may_have_received": False,
        "process_not_ended": False,
        "ctrl_c_ignored": False,
        "sent_break": False,
        "gui_program": False,
        "exited": None,
        "forced": False,
    }
    code, out, err = run_command("-SIGKILL", "--json", str(NO_SUCH_PID))
    assert (code, json.loads(out)["status"]) == (3, "no-such-process"), "a missing process first, as the exe"
    code, out, err = run_command("-SIGKILL", "--json", "--tree", str(NO_SUCH_PID))
    assert (code, json.loads(out)["list_status"]) == (3, "no-such-process")
    code, out, err = run_command("-SIGKILL", "--json", str(os.getpid()))
    assert (code, json.loads(out)["reason"]) == (6, "flag-required")
    code, out, err = run_command("-SIGKILL", str(os.getpid()))
    assert (code, err) == (6, "Error: -SIGKILL needs --allow-terminate.\n")
    for methods, reason in (("kernel32,terminate", "flag-required"), ("kernel32,window", "not-supported")):
        code, out, _ = run_command("-SIGKILL", f"--method={methods}", "--json", str(os.getpid()))
        assert (code, json.loads(out)["reason"]) == (6, reason), "the flag is asked for only where it would help"
    code, out, _ = run_command("-SIGKILL", "--allow-terminate", "--json", str(NO_SUCH_PID))
    assert (code, json.loads(out)["status"]) == (3, "no-such-process")

    _, started, log = start_child()
    pids.extend(started)
    code, out, _ = run_command("-SIGINT", "--wait=10000", "--json", str(started[0]))
    assert code == 0
    result = json.loads(out)
    assert (result["ok"], result["exited"]) == (True, True)
    assert logged(log) == [f"{started[0]} SIGINT"]


def test_the_command_refuses_off_windows(monkeypatch: pytest.MonkeyPatch, capsys: pytest.CaptureFixture[str]) -> None:
    monkeypatch.setattr(sys, "platform", "linux")
    for args in ([], ["-h"], ["--version"], ["-l"], ["-SIGINT", "1236"], ["--service=x"], ["--bogus"]):
        assert cli.main(args) == 1, args
        assert capsys.readouterr() == ("", OFF_WINDOWS), args
    monkeypatch.undo()
    if not IS_WINDOWS:
        assert run_command("-h") == (1, "", OFF_WINDOWS)


@pytest.mark.skipif(sys.platform != "linux", reason="Linux only")
def test_linux_signals_waits_and_forces_through_a_pidfd(pids: list[int], monkeypatch: pytest.MonkeyPatch) -> None:
    if sys.platform != "linux":  # as the mark says; mypy checks this file for every platform
        pytest.skip("Linux only")
    _, pid = start_stays()
    pids.append(pid)
    try:
        os.close(os.pidfd_open(pid))
    except OSError:
        pytest.skip("no pidfds here: signals go by PID")
    _, started, _ = start_child()
    pids.extend(started)
    assert wk.kill(started[0], "SIGINT", wait=math.inf).exited, "a wait longer than poll() takes"
    by_pid: list[tuple[int, int]] = []
    monkeypatch.setattr(os, "kill", lambda *args: by_pid.append(args))  # the module uses os.kill
    result = wk.kill(pid, "SIGINT", force_after=0.3)
    assert (result.forced, result.exited) == (True, True), "a zombie child counts as exited: its pidfd says so"
    assert by_pid == [], "nothing went by PID"


def test_seconds_become_whole_milliseconds() -> None:
    assert _api._check_ms("wait", 2.007, 10_000) == 2007  # float error is not rounded up
    assert _api._check_ms("wait", 0.0011, 10_000) == 2  # a real fraction is
    assert _api._check_ms("force_after", 1e-10, 10_000) == 1  # a positive time never becomes 0
    assert _api._check_ms("close_ends_process", 1e-10, 10_000, min_ms=1) == 1
    assert _api._check_ms("wait", 0, 10_000) == 0


def test_ctrl_c_ends_a_blocking_wait(monkeypatch: pytest.MonkeyPatch) -> None:
    """Ctrl+C during a sync wait: on Windows the wait is one native call, run on a worker thread so the
    KeyboardInterrupt still comes at once, after setting the cancel that ends the call's wait."""
    monkeypatch.setattr(_api, "_IS_WINDOWS", True)
    seen: list[Any] = []

    def blocking_call(cancel: Any) -> str:
        seen.append(cancel)
        assert cancel is not None
        return "cancelled" if cancel.flag.wait(10) else "timed out"

    threading.Timer(0.2, _thread.interrupt_main).start()
    started = time.monotonic()
    with pytest.raises(KeyboardInterrupt):
        _api._interruptible(blocking_call, waits=True)
    assert time.monotonic() - started < 5
    assert seen[0] is not None
    assert seen[0].flag.is_set()
    # Without a wait, no thread and no cancel.
    assert _api._interruptible(lambda cancel: cancel, waits=False) is None


def test_ctrl_c_in_thread_start_sends_nothing(monkeypatch: pytest.MonkeyPatch) -> None:
    """Ctrl+C can land in Thread.start() after the thread began: the cancel is freed then, so the worker
    must return without calling run (which would hand the freed cancel to native code)."""
    monkeypatch.setattr(_api, "_IS_WINDOWS", True)
    threads: list[threading.Thread] = []

    class InterruptedStart(threading.Thread):
        def start(self) -> None:
            super().start()
            threads.append(self)
            raise KeyboardInterrupt

    monkeypatch.setattr(threading, "Thread", InterruptedStart)
    calls: list[Any] = []
    with pytest.raises(KeyboardInterrupt):
        _api._interruptible(calls.append, waits=True)
    threads[0].join(5)
    assert not threads[0].is_alive()
    assert calls == []


def test_the_command_checks_that_a_process_exists(
    monkeypatch: pytest.MonkeyPatch, capsys: pytest.CaptureFixture[str]
) -> None:
    status: dict[str, wk.KillStatus] = {"value": "ok"}

    def stand_in(pid: int, sig: object, **options: object) -> wk.KillResult:
        assert sig == 0
        assert options == {"reject": False}
        ok = status["value"] == "ok"
        return dataclasses.replace(
            a_result(), ok=ok, pid=pid, signal=0, status=status["value"], win32_error=0 if ok else 5
        )

    monkeypatch.setattr(cli, "kill", stand_in)
    assert main(["-0", "4"]) == 0
    assert capsys.readouterr().out == "Process 4 exists.\n"
    status["value"] = "permission"
    assert main(["-0", "4"]) == 4
    assert "exists, but this account can't open it (win32 error 5)" in capsys.readouterr().err
    assert main(["-0", "--json", "4"]) == 4
    data = json.loads(capsys.readouterr().out)
    assert (data["signal"], data["method"], data["status"], data["ok"]) == ("0", None, "permission", False)
    assert main(["-0", "--tree", "4"]) == 1
    assert "-0 only checks that the process exists" in capsys.readouterr().err
    assert main(["-0", "--trace", "4"]) == 1
    assert "-0 only checks that the process exists" in capsys.readouterr().err

    def no_library(pid: int, sig: object, **options: object) -> wk.KillResult:
        raise NativeLoadError("ERR_WINDOWS_KILL_NO_LIBRARY", "no library")

    monkeypatch.setattr(cli, "kill", no_library)
    assert main(["-0", "4"]) == 7
    assert capsys.readouterr().err == "Error: no library\n"


def test_the_command_reports_the_ctrl_break_fallback(
    monkeypatch: pytest.MonkeyPatch, capsys: pytest.CaptureFixture[str]
) -> None:
    calls: list[dict[str, object]] = []
    notes = {"ctrl_c_ignored": True, "sent_break": True}

    def stand_in(pid: int, sig: object, **options: object) -> wk.KillResult:
        calls.append(options)
        return a_result(pid=pid, **notes)

    monkeypatch.setattr(cli, "kill", stand_in)
    assert main(["-SIGINT", "--break-if-ctrl-c-ignored", "1236"]) == 0
    assert calls[-1]["break_if_ctrl_c_ignored"] is True
    out, err = capsys.readouterr()
    assert "type: SIGBREAK" in out
    assert "Ctrl+Break was sent instead" in err
    # Without the flag: the Ctrl+C note names the option, and the line keeps SIGINT.
    notes["sent_break"] = False
    assert main(["-SIGINT", "1236"]) == 0
    assert "break_if_ctrl_c_ignored" not in calls[-1]
    out, err = capsys.readouterr()
    assert "type: SIGINT" in out
    assert "--break-if-ctrl-c-ignored reaches it" in err
    assert main(["-SIGINT", "--break-if-ignored", "1236"]) == 1  # renamed in 4.0.0-beta.16
    assert "Unknown option --break-if-ignored" in capsys.readouterr().err
    assert main(["-SIGINT", "--wait", "100", "1236"]) == 1
    assert "Unknown option --wait. A value goes after =" in capsys.readouterr().err


# ---- The command's text and exit codes, from made-up results (any platform) ---------------------------


def a_result(**changes: Any) -> wk.KillResult:
    base = wk.KillResult(
        ok=True,
        requested=False,
        pid=4,
        signal="SIGINT",
        method="kernel32",
        status="ok",
        reason=None,
        win32_error=0,
        others_may_have_received=False,
        process_not_ended=False,
        ctrl_c_ignored=False,
        sent_break=False,
        gui_program=False,
        exited=None,
        forced=False,
    )
    return dataclasses.replace(base, **changes)


def an_entry(**changes: Any) -> wk.KillTreeEntry:
    return wk.KillTreeEntry(**{**dataclasses.asdict(a_result()), "skipped": False, **changes})


@pytest.mark.parametrize(
    ("changes", "out", "err"),
    [
        ({"requested": True, "status": "requested"}, "Signal sent successfully (the app may still refuse).", ""),
        ({"requested": True, "status": "requested", "exited": True}, "Signal sent successfully. type", ""),
        (
            {"requested": True, "status": "requested", "exited": True, "forced": True},
            "Signal sent successfully (the app may still refuse).",
            "",
        ),
        ({"process_not_ended": True, "win32_error": 5}, "Signal sent. type", "could not be ended (win32 error 5)"),
        ({"process_not_ended": True, "win32_error": 5, "exited": True}, "Signal sent successfully.", ""),
        ({"others_may_have_received": True}, "Signal sent successfully.", "another process joined"),
        (
            {"ok": False, "status": "method-unavailable", "reason": "flag-required", "signal": "SIGKILL"},
            "",
            "--allow-terminate",
        ),
        (
            {"ok": False, "status": "method-unavailable", "reason": "flag-required", "signal": "SIGTERM"},
            "",
            "--allow-end-session",
        ),
        (
            {"ok": False, "status": "method-unavailable", "reason": "no-window", "signal": "SIGTERM"},
            "",
            "--allow-thread-quit",
        ),
        ({"ok": False, "status": "no-such-process", "method": None}, "", "Error: "),
        ({"ok": False, "status": "protected-match", "method": None}, "", "is a critical system process"),
        (
            {"ok": False, "status": "protected-match", "win32_error": 5},
            "",
            "that can't be read). Nothing was sent to it",
        ),
        ({"gui_program": True}, "Signal sent successfully.", "the target is a GUI program"),
    ],
)
def test_the_command_reports_each_outcome(
    capsys: pytest.CaptureFixture[str], changes: dict[str, Any], out: str, err: str
) -> None:
    cli._report(a_result(**changes))
    said, warned = capsys.readouterr()
    assert out in said if out else said == ""
    assert err in warned if err else warned == ""


@pytest.mark.parametrize(
    ("changes", "force_after", "out", "err"),
    [
        ({"exited": True, "forced": True}, 100, "was still running after 100 ms: ending it.", ""),
        ({"exited": False}, 100, "is still running after 500 ms.", "could not be ended"),
        ({"exited": False}, None, "is still running after 500 ms.", ""),
        ({"exited": True}, None, "has exited.", ""),
    ],
)
def test_the_command_reports_the_wait(
    capsys: pytest.CaptureFixture[str], changes: dict[str, Any], force_after: int | None, out: str, err: str
) -> None:
    cli._report_wait(a_result(**changes), 500, force_after)
    said, warned = capsys.readouterr()
    assert out in said
    assert err in warned
    assert bool(err) == bool(warned)


@pytest.mark.parametrize(
    ("changes", "code"),
    [
        ({}, 0),
        ({"process_not_ended": True}, 8),
        ({"process_not_ended": True, "exited": False}, 8),
        ({"process_not_ended": True, "exited": True}, 0),
        ({"exited": False}, 8),
        ({"ok": False, "status": "permission"}, 4),
        ({"ok": False, "status": "system"}, 7),
    ],
)
def test_the_command_exit_codes(monkeypatch: pytest.MonkeyPatch, changes: dict[str, Any], code: int) -> None:
    monkeypatch.setattr(cli, "kill", lambda *args, **kwargs: a_result(**changes))
    assert main(["-SIGINT", "--wait=10", "1236"]) == code
    # Without --wait, still running is no failure.
    assert main(["-SIGINT", "--json", "1236"]) == (0 if changes == {"exited": False} else code)


def test_a_process_that_exits_after_its_forced_end_failed_is_a_success(
    monkeypatch: pytest.MonkeyPatch, capsys: pytest.CaptureFixture[str]
) -> None:
    exited = a_result(signal="SIGCLOSE", process_not_ended=True, win32_error=5, exited=True)
    assert _api._finish(exited, reject=True) is exited
    for still_there in (False, None):  # after the wait, or with no wait
        with pytest.raises(wk.WindowsKillError, match="could not be ended") as caught:
            _api._finish(dataclasses.replace(exited, exited=still_there), reject=True)
        assert caught.value.code == "ETIMEDOUT"

    monkeypatch.setattr(cli, "kill", lambda *args, **kwargs: exited)
    assert main(["-SIGCLOSE", "--close-ends-process", "--wait=10", "1236"]) == 0
    said, warned = capsys.readouterr()
    assert "Process 4 has exited." in said
    assert warned == ""


def an_explanation(**changes: Any) -> wk.KillExplanation:
    """The README's example: a 64-bit console program that ignores Ctrl+C."""
    check = wk.KillMethodCheck(check="not-tried", reason=None, win32_error=0)
    base = wk.KillExplanation(
        ok=True,
        requested=False,
        pid=4320,
        signal="SIGINT",
        method="kernel32",
        status="ok",
        reason=None,
        win32_error=0,
        ctrl_c_ignored=True,
        sent_break=False,
        gui_program=False,
        machine=0x8664,
        subsystem=3,
        ignores_ctrl_c=True,
        others_on_console=None,
        kernel32=dataclasses.replace(check, check="passed"),
        helper=dataclasses.replace(check, check="unsure"),
        window=dataclasses.replace(check, check="refused", reason="not-supported"),
        terminate=check,
    )
    return dataclasses.replace(base, **changes)


def test_the_command_explains_a_send(monkeypatch: pytest.MonkeyPatch, capsys: pytest.CaptureFixture[str]) -> None:
    requests: list[Any] = []
    answer = {"value": an_explanation()}

    def stand_in(target: object, request: Any) -> wk.KillExplanation:
        requests.append(request)
        return answer["value"]

    monkeypatch.setattr(cli, "_explain", stand_in)
    monkeypatch.setattr(_api, "_IS_WINDOWS", True)
    assert main(["--explain", "-SIGINT", "4320"]) == 0
    readme = (_REPO / "README.md").read_text(encoding="utf-8")
    example = readme[readme.index("> windows-kill --explain -SIGINT 4320\n") :]
    assert capsys.readouterr().out == example[example.index("\n") + 1 : example.index("```")]
    assert (requests[-1].wk_signal, requests[-1].methods, requests[-1].flags) == (2, _api._METHOD_DEFAULT, 0)

    assert main(["--explain", "--json", "-SIGINT", "4320"]) == 0
    assert json.loads(capsys.readouterr().out) == {
        "sent": False,
        "pid": 4320,
        "signal": "SIGINT",
        "would_send": "SIGINT",
        "status": "ok",
        "method": "kernel32",
        "reason": None,
        "win32_error": 0,
        "machine": "x64",
        "program": "console",
        "ctrl_c_ignored": True,
        "others_on_console": "not-checked",
        "methods": {
            "kernel32": {"check": "passed", "reason": None, "win32_error": 0},
            "helper": {"check": "unsure", "reason": None, "win32_error": 0},
            "window": {"check": "refused", "reason": "not-supported", "win32_error": 0},
            "terminate": {"check": "not-tried", "reason": None, "win32_error": 0},
        },
    }

    # The Ctrl+Break fallback, a GUI program, and a method that would fail with a Windows error.
    answer["value"] = an_explanation(
        sent_break=True, gui_program=True, subsystem=2, machine=0x14C, method="helper", kernel32=answer["value"].window
    )
    answer["value"] = dataclasses.replace(
        answer["value"], window=wk.KillMethodCheck(check="refused", reason=None, win32_error=5)
    )
    assert main(["--explain", "--break-if-ctrl-c-ignored", "-SIGINT", "4320"]) == 0
    assert requests[-1].flags == _api._FLAG_BREAK_IF_CTRL_C_IGNORED
    assert capsys.readouterr().out == (
        "PID 4320: 32-bit GUI program. It ignores Ctrl+C.\n"
        "Would try to send SIGBREAK with: helper. Not SIGINT, which it ignores (--break-if-ctrl-c-ignored). Unless "
        "this GUI program set up a Ctrl handler of its own, Windows would end it at once, without asking it to save: "
        "-SIGTERM asks it to close.\n"
        "  kernel32   would not send (not-supported)\n"
        "  helper     would be tried first; only the attempt tells whether it works\n"
        "  window     would fail (win32 error 5)\n"
        "  terminate  not enabled\n"
        "Others on its console: not checked.\n"
        "Nothing was sent.\n"
    )

    # SIGKILL: the terminate flag is --allow-terminate's, as in the executable, and a hint for what's missing.
    gone = wk.KillMethodCheck(check="not-tried", reason=None, win32_error=0)
    answer["value"] = an_explanation(
        ok=False,
        status="method-unavailable",
        reason="flag-required",
        method=None,
        machine=0,
        subsystem=0,
        ignores_ctrl_c=None,
        kernel32=gone,
        helper=gone,
        window=gone,
    )
    assert main(["--explain", "-SIGKILL", "4320"]) == 6
    assert requests[-1].flags == 0
    assert capsys.readouterr().out == "Would fail: -SIGKILL needs --allow-terminate.\nNothing was sent.\n"
    assert main(["--explain", "--allow-terminate", "-SIGKILL", "4320"]) == 6
    assert requests[-1].flags == _api._FLAG_ALLOW_TERMINATE
    capsys.readouterr()

    # Otherwise the library's words for the status and reason.
    monkeypatch.setattr(_native, "status_text", {2: "no such process", 5: "no delivery method succeeded"}.get)
    monkeypatch.setattr(_native, "reason_text", {1: "signal or target not supported by any enabled method"}.get)
    answer["value"] = dataclasses.replace(answer["value"], status="no-such-process", reason=None)
    assert main(["--explain", "--close-ends-process=7", "-SIGCLOSE", "4320"]) == 3
    assert requests[-1].close_end_ms == 7
    assert capsys.readouterr().out == "Would fail: no such process.\nNothing was sent.\n"
    answer["value"] = dataclasses.replace(
        answer["value"], status="method-unavailable", reason="not-supported", win32_error=87
    )
    assert main(["--explain", "-SIGTERM", "4320"]) == 6
    assert capsys.readouterr().out == (
        "Would fail: no delivery method succeeded: signal or target not supported by any enabled method "
        "(win32 error 87).\nNothing was sent.\n"
    )
    answer["value"] = an_explanation(status="requested", requested=True, ctrl_c_ignored=False, ignores_ctrl_c=False)
    assert main(["--explain", "--close-ends-process", "-SIGCLOSE", "4320"]) == 0
    assert capsys.readouterr().out.splitlines()[:2] == [
        "PID 4320: 64-bit console program. It doesn't ignore Ctrl+C.",
        "Would send SIGCLOSE with: kernel32. The app may still refuse. Then its process would be ended, once its "
        "handler returns or after 5000 ms.",
    ]

    for args in (["--tree"], ["--descendants-only"], ["--trace"], ["-0"]):
        assert main(["--explain", *args, "4320"] if args == ["-0"] else ["--explain", *args, "-SIGINT", "4320"]) == 1
        assert "--explain is about one send" in capsys.readouterr().err
    # --wait and --force-after: checked as for the send, then not used (since 4.0.0b24).
    assert main(["--explain", "--wait=5000", "--force-after=1000", "-SIGCLOSE", "4320"]) == 0
    assert "Would send SIGCLOSE" in capsys.readouterr().out
    assert main(["--explain", "--wait=500", "--force-after=1000", "-SIGINT", "4320"]) == 1
    assert "--wait can't be less than --force-after" in capsys.readouterr().err
    assert main(["--explain", "--force-after=1000", "-SIGKILL", "4320"]) == 1
    assert "--force-after doesn't apply to -SIGKILL" in capsys.readouterr().err
    # --helper-timeout too: explain starts no helper.
    timeouts: list[float] = []
    monkeypatch.setattr(cli, "set_helper_timeout", timeouts.append)
    assert main(["--explain", "--helper-timeout=1000", "-SIGCLOSE", "4320"]) == 0
    assert "Would send SIGCLOSE" in capsys.readouterr().out
    assert timeouts == [1.0]
    assert main(["--explain", "--helper-timeout=0", "-SIGINT", "4320"]) == 1
    assert "Invalid --helper-timeout=0" in capsys.readouterr().err
    assert main(["--explain", "--service=Spooler"]) == 1
    assert "--explain is about one send" in capsys.readouterr().err


def test_sigkill_without_allow_terminate_is_left_to_the_library_to_refuse(
    monkeypatch: pytest.MonkeyPatch, capsys: pytest.CaptureFixture[str]
) -> None:
    requests: list[Any] = []

    def stand_in(pid: int, request: Any) -> wk.KillResult:
        requests.append(request)
        return a_result(ok=False, signal="SIGKILL", method=None, status="method-unavailable", reason="flag-required")

    monkeypatch.setattr(cli, "_send", stand_in)
    monkeypatch.setattr(cli, "kill", lambda *args, **kwargs: pytest.fail("kill() would set the terminate flag"))
    assert main(["-SIGKILL", "--method=kernel32,terminate", "--trace", "--wait=100", "1236"]) == 6
    (request,) = requests
    assert not request.flags & _api._FLAG_ALLOW_TERMINATE, "refused by the library, as the exe, not ended"
    assert request.flags & _api._FLAG_TRACE, "--trace applies, as in the exe"
    assert request.methods == _api._METHOD_BITS["kernel32"] | _api._METHOD_BITS["terminate"], "--method too"
    assert request.wait_ms == 100
    assert capsys.readouterr().err == (
        "Error: -SIGKILL needs --allow-terminate.\n"
        "--wait not applied: the signal was not sent (status no delivery method succeeded).\n"
    )


@pytest.mark.parametrize(
    ("changes", "err"),
    [
        ({"status": "no-such-process"}, "Error: Pid doesn't exist.\n"),
        ({"status": "permission"}, "Not enough permission to send the signal.\n"),
        ({"status": "not-attached"}, "Error: the target process isn't attached to a console this tool can reach.\n"),
        ({"status": "system", "win32_error": 1460}, "Error: system error (win32 error 1460)\n"),
        (
            {"status": "method-unavailable", "reason": "others-on-console"},
            "Error: the target can't be signaled alone, and other processes share its console. --allow-console-wide "
            "signals all of them (try --trace).\n",
        ),
    ],
)
def test_the_command_reports_errors_as_the_exe_does(
    monkeypatch: pytest.MonkeyPatch, capsys: pytest.CaptureFixture[str], changes: dict[str, Any], err: str
) -> None:
    failed = a_result(ok=False, method=None, **changes)
    monkeypatch.setattr(cli, "kill", lambda *args, **kwargs: failed)
    assert main(["-SIGINT", "1236"]) == cli._exit_code(failed.status)
    assert capsys.readouterr().err == err
    assert main(["-SIGINT", "--wait=100", "1236"]) == cli._exit_code(failed.status)
    status = _native.status_text(_native.status_names().index(failed.status))
    assert capsys.readouterr().err == f"{err}--wait not applied: the signal was not sent (status {status}).\n"
    assert main(["-SIGINT", "--wait=100", "--json", "1236"]) == cli._exit_code(failed.status)
    assert capsys.readouterr().err == ""  # the exe prints no text with --json either


def test_a_window_in_another_session_is_named_as_such(
    monkeypatch: pytest.MonkeyPatch, capsys: pytest.CaptureFixture[str]
) -> None:
    failed = a_result(
        ok=False, pid=1236, signal="SIGTERM", method=None, status="method-unavailable", reason="other-session"
    )
    monkeypatch.setattr(cli, "kill", lambda *args, **kwargs: failed)
    assert main(["-SIGTERM", "1236"]) == 6
    assert capsys.readouterr().err == (
        "Error: the target runs in another session, and a window in another session can't be reached from this one "
        "(nor can --allow-thread-quit reach it). Run windows-kill in that session to close it with -SIGTERM. From "
        "here, -SIGKILL --allow-terminate ends it, and a console program takes -SIGINT, -SIGBREAK or -SIGCLOSE.\n"
    )


def test_a_method_unavailable_error_gives_the_librarys_reason() -> None:
    failed = a_result(ok=False, signal="SIGTERM", method=None, status="method-unavailable", reason="other-session")
    error = _api._error_for(failed)
    assert error is not None
    assert str(error).endswith(
        "no delivery method succeeded for process 4: the target runs in another session, whose windows can't be "
        "reached from this one"
    )


def a_tree(list_status: str = "ok", unopened: int = 0, *entries: wk.KillTreeEntry) -> wk.KillTreeResult:
    return wk.KillTreeResult(
        # What the library's wk_tree_result.ok would say for these entries.
        ok=list_status == "ok"
        and unopened == 0
        and all(
            (e.ok or e.skipped or e.status == "no-such-process")
            and e.exited is not False
            and not (e.process_not_ended and not e.exited)
            for e in entries
        ),
        list_status=list_status,  # type: ignore[arg-type]
        pid=4,
        signal="SIGINT",
        unopened=unopened,
        processes=entries,
    )


@pytest.mark.parametrize(
    ("args", "tree", "code", "out", "err"),
    [
        (["--tree"], a_tree("ok", 0, an_entry(pid=5)), 0, "pid: 5", ""),
        (["--descendants-only"], a_tree("no-such-process"), 3, "", "has no child processes, or doesn't exist"),
        (["--tree"], a_tree("permission"), 4, "", "can't signal the tree of 1236 (permission)"),
        (["--tree"], a_tree("ok", 2, an_entry(pid=5)), 4, "pid: 5", "2 child process(es) can't be opened"),
        (["--tree"], a_tree("ok", 0), 3, "", ""),
        (["--tree"], a_tree("ok", 0, an_entry(pid=5, skipped=True, method=None)), 0, "Skipped process 5", ""),
        # Already gone counts as done.
        (["--tree"], a_tree("ok", 0, an_entry(pid=5, ok=False, status="no-such-process")), 0, "already exited", ""),
        (["--tree"], a_tree("ok", 0, an_entry(pid=5, process_not_ended=True)), 8, "Signal sent.", "could not be ended"),
        (
            ["--tree"],
            a_tree("ok", 0, an_entry(pid=5, ok=False, status="permission")),
            4,
            "",
            "Not enough permission to send the signal.",
        ),
        # A forced end that couldn't look for later children: an entry for no process.
        (
            ["--tree", "--force-after=5"],
            a_tree("ok", 0, an_entry(pid=0, ok=False, status="system", method=None, win32_error=1223)),
            7,
            "",
            "Error: can't look for children started later, so some may still be running (win32 error 1223).",
        ),
        # Not seen to exit, and no wait was asked for: a cmd.exe ended at its batch prompt that takes its time to exit
        # (the library says "not waited for", never "still running", without a wait).
        (
            ["--tree", "--end-batch-prompt"],
            a_tree("ok", 0, an_entry(pid=5, skipped=True, method=None, forced=True, exited=None)),
            0,
            "Ending process 5",
            "",
        ),
        (["--tree", "--wait=10"], a_tree("ok", 0, an_entry(pid=5, exited=False)), 8, "still running after 10 ms", ""),
        (["--tree", "--wait=10"], a_tree("ok", 0, an_entry(pid=5, exited=True)), 0, "Process 5 has exited.", ""),
        # A cmd.exe ended at its batch prompt: its exit, or that it is still running, but no force line.
        (
            ["--tree", "--end-batch-prompt", "--wait=10"],
            a_tree("ok", 0, an_entry(pid=5, skipped=True, method=None, forced=True, exited=True)),
            0,
            "Process 5 has exited.",
            "",
        ),
        (
            ["--tree", "--end-batch-prompt", "--wait=10"],
            a_tree("ok", 0, an_entry(pid=5, skipped=True, method=None, forced=True, exited=False)),
            8,
            "Process 5 is still running after 10 ms.",
            "",
        ),
        # Started during the call, under a process ended by force: ended too, with no word of a signal or a wait for it.
        (
            ["--tree", "--force-after=5"],
            a_tree("ok", 0, an_entry(pid=5, method="terminate", forced=True, exited=True)),
            0,
            "Process 5 was started during the call by one that was ended: ending it.\nProcess 5 has exited.",
            "",
        ),
    ],
)
def test_the_command_reports_a_tree(
    monkeypatch: pytest.MonkeyPatch,
    capsys: pytest.CaptureFixture[str],
    args: list[str],
    tree: wk.KillTreeResult,
    code: int,
    out: str,
    err: str,
) -> None:
    monkeypatch.setattr(cli, "kill_tree", lambda *a, **k: tree)
    assert main(["-SIGINT", *args, "1236"]) == code
    said, warned = capsys.readouterr()
    assert out in said if out else said == ""
    assert err in warned if err else warned == ""
    assert "None ms" not in said
    assert main(["-SIGINT", *args, "--json", "1236"]) == code
    assert json.loads(capsys.readouterr().out)["ok"] is (code == 0)


def test_the_command_lists_a_tree_for_sigkill_without_allow_terminate(
    monkeypatch: pytest.MonkeyPatch, capsys: pytest.CaptureFixture[str]
) -> None:
    flags: list[int] = []

    def stand_in(pid: int, request: Any) -> wk.KillTreeResult:
        flags.append(request.flags)
        refused = an_entry(ok=False, signal="SIGKILL", method=None, status="method-unavailable", reason="flag-required")
        return dataclasses.replace(a_tree("ok", 0, refused), ok=False, signal="SIGKILL")

    monkeypatch.setattr(cli, "_tree", stand_in)
    assert main(["-SIGKILL", "--tree", "1236"]) == 6
    assert len(flags) == 1
    assert not flags[0] & _api._FLAG_ALLOW_TERMINATE, "listed and refused, as the exe, not ended"
    assert "-SIGKILL needs --allow-terminate" in capsys.readouterr().err


# ---- The command's searches and - (PIDs from stdin), from made-up results ---------------------------------


@pytest.mark.parametrize(
    ("args", "err"),
    [
        (
            ["-SIGINT", "--name=a.exe", "1236"],
            "A search (--name, --port, --path, --directory, --command-line, --env) takes",
        ),
        (["-SIGINT", "--port=80", "-"], "A search (--name, --port, --path, --directory, --command-line, --env) takes"),
        (["-SIGINT", "--all", "1236"], "--all is for a search"),
        (["-SIGINT", "--all", "-"], "--all is for a search"),
        (["-SIGINT", "--allow-unknown-ancestors", "1236"], "--allow-unknown-ancestors is for a search"),
        (["-SIGINT", "--port=0"], "Invalid --port=0 (use 1 to 65535)."),
        (["-SIGINT", "--port=65536"], "Invalid --port=65536 (use 1 to 65535)."),
        (["-SIGINT", "--port=+80"], "Invalid --port=+80 (use 1 to 65535)."),
        (["-SIGINT", "--port=3s"], "Invalid --port=3s (use 1 to 65535)."),
        (["-SIGINT", "--command-line="], "--command-line= needs a value."),
        (["--explain", "-SIGINT", "--name=a.exe"], "--explain explains one send to one pid"),
        (["--explain", "-SIGINT", "-"], "--explain explains one send to one pid"),
        (["--service=x", "--name=a.exe"], "--service takes no signal or pid"),
        (["--service=x", "--allow-unknown-ancestors"], "--allow-unknown-ancestors is for a search"),
        (["-SIGINT", "-", "-"], "Only one pid can be given."),
        (["-SIGINT", "-", "1236"], "Only one pid can be given."),
        (["--name=a.exe"], "Not enough argument."),
        (["-SIGINT", "--env=A", "--env=B"], "--env can be given once: a search looks for one variable."),
        (["-SIGINT", "--env="], "--env= needs a value."),
        (["-SIGINT", "--env==secret"], "--env takes NAME or NAME=VALUE, both not empty"),
        (["-SIGINT", "--env=A="], "--env takes NAME or NAME=VALUE, both not empty"),
        (["-SIGINT", "--env=A=secret", "8"], "takes the place of the pid"),
        (["-0", "--wait=10", "--force-after=5", "--name=a.exe"], "-0 only checks that the process exists"),
        (["-0", "--wait=10", "--trace", "8"], "or with --wait waits for it to exit"),
        (["-0", "--wait=10", "--tree", "--end-batch-prompt", "8"], "-0 only checks that the process exists"),
        (["-0", "--wait=10", "--tree", "--descendants-only", "8"], "can't be used together"),
        (["-0", "--tree", "--name=a.exe"], "-0 only checks that the process exists"),
        (["-0", "--wait=10", "--pids", "--name=a.exe"], '"matches", or --wait.'),
        (["-SIGINT", "--tree", "--allow-console-wide", "--name=a.exe"], "--tree and --descendants-only signal each"),
        (["-SIGINT", "--name=a.exe\0b"], "Argument 2 has a NUL in it."),  # main(argv) from code, not a traceback
        (["--service=a\0b"], "Argument 1 has a NUL in it."),
    ],
)
def test_the_command_checks_a_search_and_stdin(
    args: list[str], err: str, monkeypatch: pytest.MonkeyPatch, capsys: pytest.CaptureFixture[str]
) -> None:
    monkeypatch.setattr(sys, "stdin", io.TextIOWrapper(io.BytesIO(b"8")))
    assert main(args) == 1
    out, printed = capsys.readouterr()
    assert (out, printed.endswith(" Use -h for help.\n")) == ("", True)
    assert err in printed
    assert "secret" not in printed, "an --env value is never printed"


def stdin(monkeypatch: pytest.MonkeyPatch, data: bytes) -> None:
    monkeypatch.setattr(sys, "stdin", io.TextIOWrapper(io.BytesIO(data)))


@pytest.mark.parametrize(
    ("data", "err"),
    [
        (b"", "No pid on stdin."),
        (b" \r\n\t", "No pid on stdin."),
        (b"8 x", "Invalid pid on stdin: each must be a number above 0 that 4 divides."),
        (b"5", "Invalid pid on stdin: each must be a number above 0 that 4 divides."),
        (b"0", "Invalid pid on stdin: each must be a number above 0 that 4 divides."),
        (b"+8", "Invalid pid on stdin: each must be a number above 0 that 4 divides."),
        (b"8\x0b12", "Invalid pid on stdin: each must be a number above 0 that 4 divides."),  # not a separator
        (b"4294967296", "Invalid pid on stdin: each must be a number above 0 that 4 divides."),
        (b"\x1b[2J", "Invalid pid on stdin: each must be a number above 0 that 4 divides."),  # never echoed
        (" ".join(str(4 * n) for n in range(1, 65538)).encode(), "Too many pids on stdin: at most 65536."),
    ],
)
def test_the_command_reads_pids_from_stdin_as_the_exe(
    data: bytes, err: str, monkeypatch: pytest.MonkeyPatch, capsys: pytest.CaptureFixture[str]
) -> None:
    def never(*args: object) -> int:
        raise AssertionError("nothing is checked or sent")

    monkeypatch.setattr(_native, "check_not_protected", never)
    stdin(monkeypatch, data)
    assert main(["-SIGINT", "-"]) == 1
    assert capsys.readouterr() == ("", f"{err} Use -h for help.\n")


def test_the_command_stops_reading_stdin_at_the_first_bad_word(
    monkeypatch: pytest.MonkeyPatch, capsys: pytest.CaptureFixture[str]
) -> None:
    class Endless(io.RawIOBase):  # a pipe that never ends: "8 12 x" first, then "8 " forever
        def __init__(self) -> None:
            self.reads = 0

        def readable(self) -> bool:
            return True

        def readinto(self, buffer: Any) -> int:
            self.reads += 1
            data = b"8 12 x" if self.reads == 1 else b"8 "
            buffer[: len(data)] = data
            return len(data)

    raw = Endless()
    monkeypatch.setattr(sys, "stdin", io.TextIOWrapper(io.BufferedReader(raw)))
    assert main(["-SIGINT", "-"]) == 1
    assert (
        capsys.readouterr().err
        == "Invalid pid on stdin: each must be a number above 0 that 4 divides. Use -h for help.\n"
    )
    assert raw.reads == 2, "x ends at the next separator, as in the exe, and nothing after it is read"

    monkeypatch.setattr(sys, "stdin", io.StringIO("8 x"))  # no .buffer: main(argv) from code
    assert main(["-SIGINT", "-"]) == 1
    assert capsys.readouterr().err.startswith("Invalid pid on stdin")


@pytest.mark.skipif(IS_WINDOWS, reason="off Windows only (test_windows.py asks Windows)")
def test_the_command_is_no_wow64_process_off_windows() -> None:
    assert cli._is_wow64() is False


def test_the_command_sends_to_each_pid_from_stdin(
    monkeypatch: pytest.MonkeyPatch, capsys: pytest.CaptureFixture[str]
) -> None:
    checked: list[tuple[list[int], bool, bool]] = []
    status = {"value": 0}

    def check(pids: list[int], allow_unknown: bool, allow_critical: bool) -> int:
        checked.append((pids, allow_unknown, allow_critical))
        return status["value"]

    sent: list[tuple[int, object]] = []

    def stand_in(pid: int, sig: object, **options: object) -> wk.KillResult:
        sent.append((pid, sig))
        return a_result(pid=pid, signal=sig, ok=pid != 12, status="ok" if pid != 12 else "no-such-process")

    monkeypatch.setattr(_native, "check_not_protected", check)
    monkeypatch.setattr(cli, "kill", stand_in)
    stdin(monkeypatch, b"8\r\n12 8\n")
    assert main(["-SIGINT", "-"]) == 3, "the first failure's code"
    assert checked == [([8, 12], False, False)], "each once, in order, through wk_check_not_protected"
    assert sent == [(8, "SIGINT"), (12, "SIGINT")]
    out, err = capsys.readouterr()
    assert "Signal sent successfully. type: SIGINT | pid: 8" in out
    assert err == "Error: Pid doesn't exist.\n"

    stdin(monkeypatch, b"8 12")
    assert main(["-SIGINT", "--json", "--allow-unknown-ancestors", "-"]) == 3
    assert checked[-1] == ([8, 12], True, False)
    data = json.loads(capsys.readouterr().out)
    assert list(data) == ["list_status", "signal", "unopened", "win32_error", "matches", "results", "ok"]
    assert (data["list_status"], data["signal"], data["unopened"], data["matches"], data["ok"]) == (
        "ok",
        "SIGINT",
        0,
        [8, 12],
        False,
    )
    assert [r["pid"] for r in data["results"]] == [8, 12]
    assert list(data["results"][0]) == list(json.loads(cli._json(a_result(), True)))

    for number, code, err in (
        (10, 9, "Error: one of the processes is windows-kill itself"),
        (11, 9, "Error: can't tell who started windows-kill"),
        (6, 7, "Error: can't look for the processes: "),
    ):
        status["value"] = number
        stdin(monkeypatch, b"8")
        assert main(["-SIGINT", "-"]) == code
        assert capsys.readouterr().err.startswith(err)
    stdin(monkeypatch, b"8")
    status["value"] = 10
    assert main(["-SIGINT", "--json", "-"]) == 9
    assert json.loads(capsys.readouterr().out) == {
        "list_status": "protected-match",
        "signal": "SIGINT",
        "unopened": 0,
        "win32_error": None,
        "matches": [],
        "results": [],
        "ok": False,
    }
    assert len(sent) == 4, "nothing sent when refused"


@pytest.mark.skipif(not IS_WINDOWS, reason="the library loads on Windows only")
def test_the_library_checks_pids_from_stdin() -> None:
    """wk_check_not_protected through the package: a PID that 4 doesn't divide first, then (Windows) the ancestors."""
    assert _native.check_not_protected([8, 5], False, False) == 1  # WK_ERR_INVALID_ARGUMENT
    assert _native.check_not_protected([4], True, True) == 10  # PID 4: WK_ERR_PROTECTED_MATCH
    assert _native.check_not_protected([os.getpid()], True, False) == 10, "this process"


def test_the_command_sends_to_what_a_search_finds(
    monkeypatch: pytest.MonkeyPatch, capsys: pytest.CaptureFixture[str]
) -> None:
    calls: list[tuple[Any, dict[str, Any], bool, bool]] = []
    result = {"value": a_tree("ok", 0, an_entry(pid=8), an_entry(pid=12, ok=False, status="no-such-process"))}

    def stand_in(request: Any, search: dict[str, Any], all_matches: bool, allow_unknown: bool) -> wk.KillTreeResult:
        calls.append((request, search, all_matches, allow_unknown))
        return result["value"]

    monkeypatch.setattr(cli, "_send_matching", stand_in)
    assert main(["-SIGINT", "--name=a.exe", "--port=80", "--all", "--wait=100"]) == 0
    request, search, all_matches, allow_unknown = calls[-1]
    assert search == dict.fromkeys(("path", "directory", "command_line", "env_name", "env_value")) | {
        "name": "a.exe",
        "port": 80,
    }
    assert (all_matches, allow_unknown, request.pid, request.wait_ms) == (True, False, 0, 100)
    out, _ = capsys.readouterr()
    assert "Signal sent successfully. type: SIGINT | pid: 8" in out
    assert "Process 12 has already exited." in out, "one that exited before its turn is done, as in a tree"

    assert main(["-SIGINT", "--json", "--command-line=x y", "--directory=C:\\App", "--path=C:\\App\\a.exe"]) == 0
    assert calls[-1][1] == {
        "name": None,
        "path": "C:\\App\\a.exe",
        "directory": "C:\\App",
        "command_line": "x y",
        "port": 0,
        "env_name": None,
        "env_value": None,
    }
    data = json.loads(capsys.readouterr().out)
    assert (data["list_status"], data["matches"], data["ok"]) == ("ok", [8, 12], True)
    assert [r["status"] for r in data["results"]] == ["ok", "no-such-process"]
    assert "skipped" not in data["results"][0], "each as one PID's result, as the exe"

    several = an_entry(ok=False, method=None, status="several-matches")
    result["value"] = a_tree(
        "several-matches", 0, dataclasses.replace(several, pid=8), dataclasses.replace(several, pid=12)
    )
    assert main(["-SIGINT", "--name=a.exe"]) == 9
    assert capsys.readouterr() == ("", "Error: 2 processes match: 8 12. Nothing was sent: --all signals all of them.\n")
    assert main(["-SIGINT", "--json", "--name=a.exe"]) == 9
    assert json.loads(capsys.readouterr().out) == {
        "list_status": "several-matches",
        "signal": "SIGINT",
        "unopened": 0,
        "win32_error": 0,
        "matches": [8, 12],
        "results": [],
        "ok": False,
    }
    for listed, unopened, code, err in (
        ("no-such-process", 0, 3, "Error: no process matches.\n"),
        ("permission", 2, 4, "Error: 2 matching process(es) can't be opened by this process.\n"),
        ("protected-match", 0, 9, "Error: one of the processes is windows-kill itself"),
        ("ancestors-unknown", 0, 9, "Error: can't tell who started windows-kill"),
    ):
        result["value"] = a_tree(listed, unopened)
        assert main(["-SIGINT", "--name=a.exe"]) == code, listed
        assert capsys.readouterr().err.startswith(err), listed
        assert main(["-SIGINT", "--json", "--name=a.exe"]) == code, listed
        assert json.loads(capsys.readouterr().out)["list_status"] == listed

    result["value"] = a_tree("ok", 1, an_entry(pid=8))
    assert main(["-SIGINT", "--name=a.exe"]) == 4
    assert "1 matching process(es) can't be opened by this process and won't be signaled" in capsys.readouterr().err
    result["value"] = a_tree("ok", 0, an_entry(pid=8, exited=False))
    assert main(["-SIGINT", "--wait=10", "--name=a.exe"]) == 8

    result["value"] = a_tree("ok", 0, an_entry(pid=8))
    assert main(["-SIGKILL", "--name=a.exe"]) == 0
    assert not calls[-1][0].flags & _api._FLAG_ALLOW_TERMINATE, "refused by the library, as the exe, not ended"
    assert main(["-SIGKILL", "--allow-terminate", "--allow-unknown-ancestors", "--name=a.exe"]) == 0
    assert calls[-1][0].flags & _api._FLAG_ALLOW_TERMINATE
    assert calls[-1][3] is True
    assert main(["-SIGINT", "--env=WK_JOB=a=b"]) == 0
    assert (calls[-1][1]["env_name"], calls[-1][1]["env_value"]) == ("WK_JOB", "a=b"), "split at the first ="
    assert main(["-SIGINT", "--env=WK_JOB"]) == 0
    assert (calls[-1][1]["env_name"], calls[-1][1]["env_value"]) == ("WK_JOB", None), "any value"
    capsys.readouterr()
    result["value"] = a_tree("system", 0)
    monkeypatch.setattr(cli, "_is_wow64", lambda: False)
    assert main(["-SIGINT", "--env=WK_JOB=secret-value"]) == 7
    assert capsys.readouterr().err.startswith("Error: can't look for the processes: "), "a 64-bit Python"
    monkeypatch.setattr(cli, "_is_wow64", lambda: True)
    assert main(["-SIGINT", "--env=WK_JOB=secret-value"]) == 7
    assert capsys.readouterr() == (
        "",
        "Error: a 32-bit windows-kill can't read the environment of 64-bit processes: use the x64 or ARM64 one. "
        "Nothing was sent.\n",
    )
    assert main(["-SIGINT", "--name=a.exe"]) == 7
    assert capsys.readouterr().err.startswith("Error: can't look for the processes: "), "not a search by --env"


def test_the_command_with_ok_if_missing(monkeypatch: pytest.MonkeyPatch, capsys: pytest.CaptureFixture[str]) -> None:
    """--ok-if-missing: exit code 0 instead of 3, with the same output; every other code as it is."""
    status = {8: "ok", 12: "no-such-process", 16: "permission"}

    def one(pid: int, sig: object, **options: object) -> wk.KillResult:
        return a_result(pid=pid, signal=sig, ok=pid == 8, status=status[pid])

    listed = {"value": a_tree("no-such-process")}
    monkeypatch.setattr(cli, "kill", one)
    monkeypatch.setattr(cli, "kill_tree", lambda *args, **options: listed["value"])
    monkeypatch.setattr(cli, "_send_matching", lambda *args: listed["value"])
    monkeypatch.setattr(_native, "check_not_protected", lambda pids, allow_unknown, allow_critical: 0)

    def both(*args: str, pids: str = "") -> tuple[int, int]:
        """The exit codes without the flag and with it; the output must be the same."""
        codes, outputs = [], []
        for flag in ([], ["--ok-if-missing"]):
            stdin(monkeypatch, pids.encode())
            codes.append(main(["-SIGINT", *flag, *args]))
            outputs.append(tuple(capsys.readouterr()))
        assert outputs[0] == outputs[1], args
        assert any(outputs[0]) or "--quiet" in args
        return codes[0], codes[1]

    for extra in ([], ["--json"], ["--quiet"]):
        assert both("12", *extra) == (3, 0)
        assert both("16", *extra) == (4, 4)
        assert both("--tree", "12", *extra) == (3, 0)
        assert both("--descendants-only", "12", *extra) == (3, 0)
        assert both("--name=a.exe", *extra) == (3, 0)
        assert both("-", *extra, pids="12") == (3, 0)
        assert both("-", *extra, pids="12 8") == (3, 0)
        assert both("-", *extra, pids="12 16") == (3, 4), "a failure after a missing one still counts"
    assert both("-", pids="") == (1, 1)
    for name, unopened, code in (("permission", 1, 4), ("several-matches", 0, 9), ("protected-match", 0, 9)):
        listed["value"] = a_tree(name, unopened)
        assert both("--name=a.exe") == (code, code)
    listed["value"] = a_tree("ok", 0, an_entry(pid=8, exited=False))
    assert both("--wait=10", "--name=a.exe") == (8, 8)

    for args in (["-0", "8"], ["-0", "--wait=5", "8"], ["-0", "--name=a.exe"], ["--service=x"]):
        assert main([*args, "--ok-if-missing"]) == 1
        assert " goes with it" in (err := capsys.readouterr().err) or "--service takes no" in err


def test_allow_critical_reaches_the_search_and_the_send(
    monkeypatch: pytest.MonkeyPatch, capsys: pytest.CaptureFixture[str]
) -> None:
    """--allow-critical with -0 is for a search or - only; PIDs from stdin are checked with it, then sent with it."""
    checked: list[bool] = []

    def check(pids: list[int], allow_unknown: bool, allow_critical: bool) -> int:
        checked.append(allow_critical)
        return 0 if allow_critical else 10  # WK_ERR_PROTECTED_MATCH

    sent: list[object] = []

    def stand_in(pid: int, sig: object, **options: object) -> wk.KillResult:
        sent.append(options["allow_critical"])
        return a_result(pid=pid)

    monkeypatch.setattr(_native, "check_not_protected", check)
    monkeypatch.setattr(cli, "kill", stand_in)
    stdin(monkeypatch, b"8")
    assert main(["-SIGINT", "-"]) == 9
    assert sent == []
    assert "critical system process" in capsys.readouterr().err
    stdin(monkeypatch, b"8")
    assert main(["-SIGINT", "--allow-critical", "-"]) == 0
    assert (checked, sent) == ([False, True], [True])
    assert main(["-0", "--allow-critical", "8"]) == 1
    assert "--allow-critical with a search or -" in capsys.readouterr().err
    assert main(["--service=x", "--allow-critical"]) == 1


@pytest.mark.parametrize("flag", ["--tree", "--descendants-only"])
@pytest.mark.parametrize("by", ["--name=a.exe", "-"])
def test_a_critical_process_in_a_later_tree_stops_every_send(
    monkeypatch: pytest.MonkeyPatch, capsys: pytest.CaptureFixture[str], by: str, flag: str
) -> None:
    """A search or - with a tree: every tree is listed and checked before the first send, and held until the last."""
    held: set[int] = set()
    critical = {24}
    sent: list[object] = []
    below = {1008: [(12, 1012)], 1020: [(24, 1024)]}
    listing = {"status": 0}

    def hold(*processes: tuple[int, int]) -> list[tuple[int, int]]:
        held.update(handle for _, handle in processes)
        return list(processes)

    def find(**search: Any) -> tuple[str, list[Any], int]:
        return "ok", [wk.MatchedProcess(*one) for one in hold((8, 1008), (20, 1020))], 0

    def open_process(pid: int) -> tuple[_native.Outcome, int]:
        if pid == 16:  # exited: its send says so
            return _native.Outcome(pid=pid, status=2), 0
        return _native.Outcome(pid=pid), hold((pid, 1000 + pid))[0][1]

    def open_descendants(root: int) -> tuple[int, list[tuple[int, int]], int]:
        return (listing["status"], [], 0) if listing["status"] else (0, hold(*below[root]), 0)

    def check(pids: list[int], allow_unknown: bool, allow_critical: bool) -> int:
        return 10 if critical & set(pids) else 0  # WK_ERR_PROTECTED_MATCH

    def stand_in(pid: int, *args: Any, **options: Any) -> wk.KillTreeResult:
        if not options.get("allow_critical"):
            assert {1008, 1012, 1020, 1024} <= held, "held while the trees are signaled"
        sent.append(pid)
        return a_tree("ok", 0, an_entry(pid=pid))

    monkeypatch.setattr(cli, "_find", find)
    monkeypatch.setattr(cli, "kill_tree", stand_in)
    monkeypatch.setattr(_native, "open_process", open_process)
    monkeypatch.setattr(_native, "open_descendants", open_descendants)
    monkeypatch.setattr(_native, "check_not_protected", check)
    monkeypatch.setattr(_native, "close_handle", held.remove)
    extra = ["--all"] if by != "-" else []

    def command(*args: str) -> int:
        stdin(monkeypatch, b"8 16 20" if by == "-" else b"")
        code = main(["-SIGINT", flag, by, *extra, *args])
        assert not held, "every handle is closed"
        return code

    assert command() == 9
    assert "critical system process" in capsys.readouterr().err
    assert command("--json") == 9
    data = json.loads(capsys.readouterr().out)
    assert (data["list_status"], data["win32_error"]) == ("protected-match", None)
    assert sent == []
    everyone = [8, 16, 20] if by == "-" else [8, 20]
    assert command("--allow-critical") == 0
    assert sent == everyone
    sent.clear()
    critical.clear()
    assert command() == 0
    assert sent == everyone
    sent.clear()
    listing["status"] = 6  # a tree that can't be listed can't be checked
    assert command() != 0
    assert sent == []


@pytest.mark.parametrize("win32_error", [0, 5])
def test_a_critical_process_is_named_in_the_errors(win32_error: int) -> None:
    """What kill(), kill_tree() and the command say of one refused for want of allow_critical; 5: it can't be told."""
    refused = a_result(pid=8, ok=False, status="protected-match", win32_error=win32_error)
    error = _api._error_for(refused)
    assert error is not None
    assert error.code == "ERR_WINDOWS_KILL_PROTECTED_MATCH"
    assert "allow_critical" in str(error)
    assert ("can't be read (win32 error 5)" in str(error)) == (win32_error == 5)
    tree = dataclasses.replace(a_tree("protected-match", 0), win32_error=win32_error)
    tree_error = _api._tree_error_for(tree, True)
    assert tree_error is not None
    assert "can't list" not in str(tree_error)
    for whole in (tree_error, _api._matching_error(tree)):
        assert whole.win32_error == win32_error
        assert "allow_critical" in str(whole)
        assert ("(win32 error 5)" in str(whole)) == (win32_error == 5)
    outcome = _native.TreeOutcome(status=10, win32_error=win32_error, unopened=0, ok=False)
    request = _api._prepare(8, "SIGINT", wait=None, methods=None, trace=False, tree=True)
    assert _api._from_native_tree(request, outcome).win32_error == win32_error


def test_find_passes_allow_critical_on(monkeypatch: pytest.MonkeyPatch) -> None:
    seen: list[bool] = []

    def open_matching(*args: Any) -> tuple[int, list[tuple[int, int]], int]:
        seen.append(args[-1])
        return 0, [], 0

    monkeypatch.setattr(_api, "_IS_WINDOWS", True)
    monkeypatch.setattr(_native, "open_matching", open_matching)
    assert wk.find(name="a.exe") == []
    assert wk.find(name="a.exe", allow_critical=True) == []
    assert seen == [False, True]
    with pytest.raises(TypeError, match="allow_critical"):
        wk.find(name="a.exe", allow_critical=1)  # type: ignore[arg-type]
    match = _native._match("a.exe", None, None, None, None, None, 0, True, True, True)
    assert match.flags == 0x7, "WK_MATCH_ALL and both WK_MATCH_ALLOW_*"


@pytest.mark.parametrize("win32_error", [0, 5])
def test_the_command_names_a_critical_process_in_a_tree_or_search(
    win32_error: int, monkeypatch: pytest.MonkeyPatch, capsys: pytest.CaptureFixture[str]
) -> None:
    """Or says that Windows can't tell; --json has the error behind it."""
    refused = dataclasses.replace(a_tree("protected-match", 0), win32_error=win32_error)
    monkeypatch.setattr(cli, "kill_tree", lambda *args, **options: refused)
    monkeypatch.setattr(cli, "_send_matching", lambda *args: refused)
    assert main(["-SIGINT", "--tree", "8"]) == 9
    err = capsys.readouterr().err
    assert "--allow-critical signals it all the same" in err
    assert ("may be critical" in err) == (win32_error == 5)
    assert main(["-SIGINT", "--name=a.exe"]) == 9
    err = capsys.readouterr().err
    assert "or Windows can't say whether it is critical" in err
    assert ("(win32 error 5)" in err) == (win32_error == 5)
    for args in (["--tree", "8"], ["--name=a.exe"]):
        assert main(["-SIGINT", "--json", *args]) == 9
        assert json.loads(capsys.readouterr().out)["win32_error"] == win32_error


@pytest.mark.parametrize(("pids", "said"), [([8], "the tree of 8 has a critical"), ([8, 12], "nothing was sent to 12")])
def test_an_escalation_blames_no_process_it_cannot_tell(
    pids: list[int], said: str, monkeypatch: pytest.MonkeyPatch, capsys: pytest.CaptureFixture[str]
) -> None:
    refused = [an_entry(pid=pid, ok=False, status="protected-match") for pid in pids]
    monkeypatch.setattr(cli, "_escalate", lambda *args: (refused, [], 0))
    assert cli._run_escalate(pids, [], [("SIGINT", 0)], True, False, {}, False, len(pids) > 1, False) == 9
    err = capsys.readouterr().err
    assert said in err
    assert ("the tree of" in err) == (len(pids) == 1)


class HeldProcess:
    def __init__(self, pid: int) -> None:
        self.pid: int | None = pid
        self._handle = pid + 1000
        self.closed = False

    def close(self) -> None:
        self.closed = True


def test_the_command_waits_for_exits_and_sends_nothing(
    monkeypatch: pytest.MonkeyPatch, capsys: pytest.CaptureFixture[str]
) -> None:
    """-0 --wait: one wait for everything, through handles opened (or found) before it and closed after it."""
    status = {8: 0, 12: 2, 16: 3, 20: 0}
    children = {8: [28, 24], 20: []}
    unopened = {"value": 0}
    running: set[int] = set()
    held: set[int] = set()
    waits: list[tuple[list[int], int]] = []

    def open_process(pid: int) -> tuple[_native.Outcome, int]:
        if status[pid] == 0:
            held.add(pid + 1000)
        return _native.Outcome(pid=pid, status=status[pid], win32_error=5 if status[pid] == 3 else 0), (
            pid + 1000 if status[pid] == 0 else 0
        )

    def open_descendants(root: int) -> tuple[int, list[tuple[int, int]], int]:
        assert root in held
        found = [(pid, pid + 1000) for pid in children[root - 1000]]
        held.update(handle for _, handle in found)
        return 0, found, unopened["value"]

    def wait_handles(handles: list[int], wait_ms: int, cancel: object) -> list[bool]:
        assert set(handles) <= held
        waits.append((handles, wait_ms))
        return [handle - 1000 not in running for handle in handles]

    def never(*args: object, **options: object) -> None:
        raise AssertionError("nothing is sent")

    def find(**search: Any) -> tuple[str, list[Any], int]:
        held.update((1008, 1020))
        return "ok", [wk.MatchedProcess(8, 1008), wk.MatchedProcess(20, 1020)], unopened["value"]

    details = _native.ProcessDetails(elevated=-1, session=_native.SESSION_UNKNOWN, parent_pid=4320)
    monkeypatch.setattr(_native, "open_process", open_process)
    monkeypatch.setattr(_native, "open_descendants", open_descendants)
    monkeypatch.setattr(_native, "wait_handles", wait_handles)
    monkeypatch.setattr(_native, "close_handle", held.remove)
    monkeypatch.setattr(_native, "process_details", lambda handle: (0, details, "C:\\a.exe"))
    monkeypatch.setattr(_native, "check_not_protected", lambda pids, allow_unknown, allow_critical: 0)
    monkeypatch.setattr(cli, "_interruptible", lambda run, waits: run(None))
    monkeypatch.setattr(cli, "_find", find)
    for name in ("kill", "kill_tree", "_send", "_send_matching"):
        monkeypatch.setattr(cli, name, never)

    def command(*args: str) -> tuple[int, str, str]:
        waits.clear()
        code = main(["-0", *args])
        assert not held, "every handle is closed"
        return code, *capsys.readouterr()

    assert command("--wait=30s", "8") == (0, "Process 8 has exited.\n", "")
    assert waits == [([1008], 30000)]
    running.add(8)
    assert command("--wait=0", "8") == (8, "Process 8 is still running after 0 ms.\n", "")
    assert command("--wait=0", "--quiet", "8") == (8, "", "")
    code, out, _ = command("--wait=5", "--json", "8")
    data = json.loads(out)
    assert (code, data["ok"], data["signal"], data["status"], data["exited"]) == (8, True, "0", "ok", False)
    assert list(data)[-1] == "forced"
    assert command("--wait=5", "12") == (3, "", "Error: Pid doesn't exist.\n")
    code, out, _ = command("--wait=5", "--json", "12")
    assert (code, json.loads(out)["exited"], json.loads(out)["ok"]) == (3, None, False)
    code, _, err = command("--wait=5", "16")
    assert (code, "exists, but this account can't open it (win32 error 5)" in err) == (4, True)

    # Trees: every process listed at the start, deepest first.
    code, out, _ = command("--wait=5", "--tree", "8")
    assert (code, waits) == (8, [([1028, 1024, 1008], 5)])
    assert out.splitlines() == [
        "Process 28 has exited.",
        "Process 24 has exited.",
        "Process 8 is still running after 5 ms.",
    ]
    assert command("--wait=5", "--descendants-only", "8")[0] == 0
    code, out, _ = command("--wait=5", "--tree", "--json", "8")
    data = json.loads(out)
    assert list(data) == ["ok", "list_status", "pid", "signal", "unopened", "win32_error", "processes"]
    assert (code, data["ok"], data["list_status"], data["pid"]) == (8, False, "ok", 8)
    assert [(p["pid"], p["exited"], p["skipped"]) for p in data["processes"]] == [
        (28, True, False),
        (24, True, False),
        (8, False, False),
    ]
    code, _, err = command("--wait=5", "--descendants-only", "20")
    assert (code, "process 20 has no child processes, or doesn't exist" in err) == (3, True)
    code, _, err = command("--wait=5", "--tree", "12")
    assert (code, "can't wait for the tree of 12: " in err) == (3, True)
    unopened["value"] = 1
    code, _, err = command("--wait=5", "--descendants-only", "8")
    assert (code, "1 child process(es) can't be opened by this process and won't be waited for" in err) == (4, True)
    unopened["value"] = 0

    # Several: one wait for all of them, and the first failure's code.
    stdin(monkeypatch, b"12 8 20")
    code, out, err = command("--wait=5", "-")
    assert (code, waits, err) == (3, [([1008, 1020], 5)], "Error: Pid doesn't exist.\n")
    assert "Process 20 has exited." in out
    assert command("--wait=5", "--name=a.exe")[0] == 9, "several, without --all"
    code, out, _ = command("--wait=5", "--all", "--json", "--name=a.exe")
    data = json.loads(out)
    assert (code, data["ok"], data["matches"], waits) == (8, False, [8, 20], [([1008, 1020], 5)])
    assert [(r["exited"], r["path"], r["parent_pid"]) for r in data["results"]] == [
        (False, "C:\\a.exe", 4320),
        (True, "C:\\a.exe", 4320),
    ]
    running.clear()
    code, out, _ = command("--wait=5", "--all", "--tree", "--json", "--name=a.exe")
    data = json.loads(out)
    assert (code, data["ok"], waits) == (0, True, [([1028, 1024, 1008, 1020], 5)])
    assert [r["pid"] for r in data["results"]] == [8, 20]
    unopened["value"] = 1
    code, _, err = command("--wait=5", "--all", "--name=a.exe")
    assert (code, "1 matching process(es) can't be opened by this process and won't be waited for" in err) == (4, True)


def test_the_command_checks_or_sends_a_tree_to_each_match(
    monkeypatch: pytest.MonkeyPatch, capsys: pytest.CaptureFixture[str]
) -> None:
    held: list[HeldProcess] = []

    def find(**search: Any) -> tuple[str, list[HeldProcess], int]:
        assert search["name"] == "a.exe"
        held[:] = [HeldProcess(8), HeldProcess(12)]
        return "ok", held, 0

    exited: list[int] = []

    def details(handle: int) -> tuple[int, _native.ProcessDetails, str | None]:
        assert not any(p.closed for p in held), "held while checked"
        if handle == 1012:  # nothing of it can be read
            unknown = _native.ProcessDetails(elevated=-1, session=_native.SESSION_UNKNOWN, exited=-1)
            return 0, unknown, None
        known = _native.ProcessDetails(
            machine=0x8664,
            subsystem=3,
            elevated=0,
            session=0,
            parent_pid=4320,
            started=134432694001239999,
            exited=int(handle in exited),
        )
        return 0, known, "C:\\é\\a.exe"

    trees: list[int] = []

    def tree(pid: int, sig: object, **options: object) -> wk.KillTreeResult:
        trees.append(pid)
        return a_tree("ok", 0, an_entry(pid=pid))

    monkeypatch.setattr(cli, "_find", find)
    monkeypatch.setattr(_native, "process_details", details)
    monkeypatch.setattr(_native, "open_descendants", lambda root: (0, [], 0))
    monkeypatch.setattr(_native, "check_not_protected", lambda pids, allow_unknown, allow_critical: 0)
    monkeypatch.setattr(cli, "kill_tree", tree)
    assert main(["-0", "--name=a.exe"]) == 9, "several, without --all"
    assert capsys.readouterr().err == "Error: 2 processes match: 8 12. Nothing was sent: --all signals all of them.\n"
    assert all(p.closed for p in held)
    assert main(["-0", "--json", "--all", "--name=a.exe"]) == 0
    data = json.loads(capsys.readouterr().out)
    assert (data["signal"], data["matches"], [r["pid"] for r in data["results"]]) == ("0", [8, 12], [8, 12])
    fields = ["machine", "program", "elevated", "session", "started", "parent_pid", "path"]
    assert list(data["results"][0])[-8:] == ["forced", *fields], "after the fields it always had, as the exe"
    assert [data["results"][0][f] for f in fields] == [
        "x64",
        "console",
        False,
        0,
        "2027-01-01T09:30:00.123Z",
        4320,
        "C:\\é\\a.exe",
    ]
    assert [data["results"][1][f] for f in fields] == [None] * 7
    exited.append(1008)
    assert main(["-0", "--json", "--all", "--name=a.exe"]) == 3
    data = json.loads(capsys.readouterr().out)
    assert [r["status"] for r in data["results"]] == ["no-such-process", "ok"], "from the held handle"
    exited.clear()
    assert main(["-0", "--pids", "--all", "--name=a.exe"]) == 0
    assert tuple(capsys.readouterr()) == ("8\n12\n", "")
    for args, code in ((["--all"], 0), ([], 9)):
        assert main(["-0", "--quiet", "--name=a.exe", *args]) == code
        assert tuple(capsys.readouterr()) == ("", ""), "--quiet"
    for args in (["-0", "--pids", "8"], ["-SIGINT", "--pids", "--name=a.exe"], ["-0", "--quiet", "--json", "8"]):
        assert main(args) == 1
        assert "not with --json" in capsys.readouterr().err
    assert all(p.closed for p in held)
    assert main(["-SIGINT", "--tree", "--all", "--name=a.exe"]) == 0
    assert trees == [8, 12]
    assert "pid: 12" in capsys.readouterr().out
    assert main(["-SIGINT", "--descendants-only", "--json", "--all", "--name=a.exe"]) == 0
    data = json.loads(capsys.readouterr().out)
    assert [r["list_status"] for r in data["results"]] == ["ok", "ok"]


# ---- The library's load and cleanup paths, with stand-ins for the DLL ----------------------------------


def test_the_command_reports_a_missing_library(
    monkeypatch: pytest.MonkeyPatch, capsys: pytest.CaptureFixture[str]
) -> None:

    def no_library(*args: object, **kwargs: object) -> None:
        raise NativeLoadError("ERR_WINDOWS_KILL_NO_LIBRARY", "windows-kill has no library for this platform")

    monkeypatch.setattr(cli, "kill", no_library)
    assert main(["-SIGINT", "1236"]) == 7
    assert "has no library" in capsys.readouterr().err


def test_an_older_library_is_refused_before_its_exports_are_bound(
    monkeypatch: pytest.MonkeyPatch, tmp_path: Any
) -> None:

    (tmp_path / "windows_kill.dll").write_bytes(b"")

    class OldDll:  # a beta.7 DLL: wk_version_string, but not wk_send_wait
        def __init__(self) -> None:
            self.wk_version_string = lambda: b"4.0.0-beta.7"

    monkeypatch.setattr(sys, "platform", "win32")
    monkeypatch.setattr(_native, "bin_dir", lambda: tmp_path)
    monkeypatch.setattr(_native, "_library", None)
    monkeypatch.setattr(ctypes, "CDLL", lambda *args, **kwargs: OldDll(), raising=False)
    monkeypatch.setattr(ctypes, "WinDLL", lambda *args, **kwargs: object(), raising=False)
    with pytest.raises(NativeLoadError) as error:
        _native.library()
    assert error.value.code == "ERR_WINDOWS_KILL_LIBRARY_VERSION"
    assert "4.0.0-beta.7" in str(error.value)


def test_an_interrupt_as_the_tree_call_returns_still_frees_its_array(monkeypatch: pytest.MonkeyPatch) -> None:

    freed: list[object] = []

    class Lib:
        def send_tree(self, *args: object) -> int:
            raise KeyboardInterrupt  # as a signal handler would, once the DLL has filled in the array

        def free_results(self, entries: object) -> None:
            freed.append(entries)

    monkeypatch.setattr(_native, "library", Lib)
    with pytest.raises(KeyboardInterrupt):
        _native.tree(4, 2, 0, 0, True, -1)
    assert len(freed) == 1


# ---- The new note and flag: the package's bits are the header's, and they reach the result and request ----


def _header_value(name: str) -> int:
    header = pathlib.Path(__file__).resolve().parents[3] / "include" / "windows_kill.h"
    match = re.search(rf"#define {name} (0x[0-9A-Fa-f]+)u", header.read_text(encoding="utf-8"))
    assert match, name
    return int(match.group(1), 16)


def test_the_ctrl_c_note_and_end_session_flag_match_the_header() -> None:
    assert _header_value("WK_NOTE_CTRL_C_IGNORED") == _api._NOTE_CTRL_C_IGNORED
    assert _header_value("WK_NOTE_GUI_PROGRAM") == _api._NOTE_GUI_PROGRAM
    gui = _api._prepare(4, "SIGBREAK", wait=None, methods=None, trace=False, tree=False)
    assert _api._from_native(gui, _native.Outcome(pid=4, notes=_api._NOTE_GUI_PROGRAM)).gui_program
    assert _header_value("WK_FLAG_ALLOW_END_SESSION") == _api._FLAG_ALLOW_END_SESSION
    request = _api._prepare(4, "SIGTERM", wait=None, methods=None, trace=False, allow_end_session=True, tree=False)
    assert request.flags & _header_value("WK_FLAG_ALLOW_END_SESSION")
    plain = _api._prepare(4, "SIGTERM", wait=None, methods=None, trace=False, tree=False)
    assert not plain.flags & _header_value("WK_FLAG_ALLOW_END_SESSION")
    assert _header_value("WK_FLAG_ALLOW_THREAD_QUIT") == _api._FLAG_ALLOW_THREAD_QUIT
    quit_request = _api._prepare(4, "SIGTERM", wait=None, methods=None, trace=False, allow_thread_quit=True, tree=False)
    assert quit_request.flags == _header_value("WK_FLAG_ALLOW_THREAD_QUIT")
    critical = _api._prepare(4, "SIGTERM", wait=None, methods=None, trace=False, allow_critical=True, tree=False)
    assert critical.flags == _header_value("WK_FLAG_ALLOW_CRITICAL")
    assert _header_value("WK_MATCH_ALLOW_CRITICAL") == _native._MATCH_ALLOW_CRITICAL
    noted = _api._from_native(request, _native.Outcome(pid=4, notes=_header_value("WK_NOTE_CTRL_C_IGNORED")))
    assert noted.ctrl_c_ignored
    assert not noted.process_not_ended
    assert not noted.others_may_have_received
    assert not _api._from_native(request, _native.Outcome(pid=4)).ctrl_c_ignored


def test_a_tree_entry_for_no_process_keeps_pid_0() -> None:
    request = _api._prepare(4, "SIGINT", wait=None, force_after=1, methods=None, trace=False, tree=True)
    ended = _native.Outcome(pid=4, method=0x20, exited=1, forced=True)
    no_look = _native.Outcome(pid=0, status=6, win32_error=1223)
    tree = _api._from_native_tree(request, _native.TreeOutcome(entries=[ended, no_look]))
    assert [(p.pid, p.status) for p in tree.processes] == [(4, "ok"), (0, "system")]
    assert not tree.ok
    with pytest.raises(wk.WindowsKillError, match="can't look for children started later") as caught:
        _api._finish_tree(tree, True, True)
    assert caught.value.code == "ERR_WINDOWS_KILL_SYSTEM"
    assert _api._from_native(request, no_look).pid == 4  # a single send falls back to the PID it was given


def test_the_break_fallback_flag_and_note_match_the_header() -> None:
    assert _header_value("WK_FLAG_BREAK_IF_CTRL_C_IGNORED") == _api._FLAG_BREAK_IF_CTRL_C_IGNORED
    assert _header_value("WK_NOTE_SENT_BREAK") == _api._NOTE_SENT_BREAK
    flagged = _api._prepare(4, "SIGINT", wait=None, methods=None, trace=False, break_if_ctrl_c_ignored=True, tree=False)
    assert flagged.flags & _header_value("WK_FLAG_BREAK_IF_CTRL_C_IGNORED")
    assert _header_value("WK_FLAG_CTRL_C_EXIT_CODE") == _api._FLAG_CTRL_C_EXIT_CODE
    exit_code = _api._prepare(4, "SIGKILL", wait=None, methods=None, trace=False, ctrl_c_exit_code=True, tree=False)
    assert exit_code.flags & _api._FLAG_CTRL_C_EXIT_CODE
    notes = _header_value("WK_NOTE_CTRL_C_IGNORED") | _header_value("WK_NOTE_SENT_BREAK")
    sent = _api._from_native(flagged, _native.Outcome(pid=4, notes=notes))
    assert sent.sent_break
    assert sent.ctrl_c_ignored
    assert not _api._from_native(flagged, _native.Outcome(pid=4)).sent_break


@pytest.mark.parametrize("port", [-1, 65536, 2**32, 2**32 + 80])
def test_searches_refuse_a_port_out_of_range(port: int) -> None:
    # c_uint32 would wrap it: 2**32 + 80 would search port 80, and 2**32 any port
    with pytest.raises(ValueError, match="0 to 65535"):
        wk.find(port=port)
    with pytest.raises(ValueError, match="0 to 65535"):
        wk.kill_matching("SIGKILL", name="a.exe", port=port, all=True)


@pytest.mark.parametrize("field", ["name", "path", "directory", "command_line", "env_name", "env_value"])
def test_searches_refuse_text_with_nul(field: str) -> None:
    texts: dict[str, Any] = {field: "a.exe\0b"}
    with pytest.raises(ValueError, match="NUL"):  # C would read up to it and match more
        wk.find(**texts)
    with pytest.raises(ValueError, match="NUL"):
        wk.kill_matching("SIGKILL", all=True, **texts)


def test_the_match_struct_is_the_headers() -> None:
    header = (_REPO / "include" / "windows_kill.h").read_text(encoding="utf-8")
    size = re.search(r"#define WK_MATCH_SIZE_4_0 \(sizeof\(void\*\) == 8 \? (\d+)u : (\d+)u\)", header)
    assert size is not None
    assert ctypes.sizeof(_native._Match) == int(size.group(1 if ctypes.sizeof(ctypes.c_void_p) == 8 else 2))


def test_the_process_details_struct_is_the_headers() -> None:
    header = (_REPO / "include" / "windows_kill.h").read_text(encoding="utf-8")
    size = re.search(r"#define WK_PROCESS_DETAILS_SIZE_4_0 (\d+)u", header)
    assert size is not None
    assert ctypes.sizeof(_native.ProcessDetails) == int(size.group(1))
    assert _header_value("WK_SESSION_UNKNOWN") == _native.SESSION_UNKNOWN


def test_process_details_of_a_refused_handle_are_unknown(monkeypatch: pytest.MonkeyPatch) -> None:
    class Lib:
        def get_process_details(self, handle: int, details: object, path: object, capacity: int) -> int:
            assert (handle, capacity) == (100, 32768)
            return 1  # WK_ERR_INVALID_ARGUMENT, with nothing written

    monkeypatch.setattr(_native, "library", Lib)
    status, details, path = _native.process_details(100)
    assert (status, details.struct_size, path) == (1, ctypes.sizeof(_native.ProcessDetails), None)
    assert set(cli._details(details, path).values()) == {None}
    assert details.exited == -1


def test_searches_pass_port_0_and_65535_on(monkeypatch: pytest.MonkeyPatch) -> None:
    seen: list[int] = []

    def open_matching(*args: Any) -> tuple[int, list[tuple[int, int]], int]:
        seen.append(args[6])  # after the texts: name, path, directory, command_line, env_name, env_value
        return 0, [], 0

    monkeypatch.setattr(_api, "_IS_WINDOWS", True)
    monkeypatch.setattr(_native, "open_matching", open_matching)
    assert wk.find(name="a.exe", port=0) == []
    assert wk.find(port=65535) == []
    assert wk.find(name="a.exe") == []
    assert seen == [0, 65535, 0]


@pytest.mark.parametrize("port", ["80", True, 80.0])
def test_searches_refuse_a_port_that_is_not_an_int(port: Any) -> None:
    with pytest.raises(TypeError, match="port must be an int"):
        wk.find(port=port)
    with pytest.raises(TypeError, match="port must be an int"):
        wk.kill_matching("SIGKILL", name="a.exe", port=port, all=True)


def test_searches_check_their_arguments_before_the_platform(monkeypatch: pytest.MonkeyPatch) -> None:
    monkeypatch.setattr(_api, "_IS_WINDOWS", False)
    with pytest.raises(wk.WindowsKillError) as raised:
        wk.find(name="a.exe", port=80)
    assert raised.value.code == "ENOTSUP"
    with pytest.raises(wk.WindowsKillError) as raised:
        wk.kill_matching("SIGKILL", name="a.exe", port=80)
    assert raised.value.code == "ENOTSUP"


def _stop_service_awaited(name: str, **options: Any) -> wk.StopServiceResult:
    return asyncio.run(wk.stop_service_async(name, **options))


@pytest.mark.parametrize("stop", [wk.stop_service, _stop_service_awaited])
def test_stop_service_checks_its_arguments_first(stop: Callable[..., wk.StopServiceResult]) -> None:
    with pytest.raises(TypeError):
        stop("")
    with pytest.raises(ValueError, match="NUL"):
        stop("Spooler\0other")
    with pytest.raises(ValueError, match="less than force_after"):
        stop("Spooler", wait=1, force_after=2)
    with pytest.raises(TypeError):
        stop("Spooler", trace=1)
    with pytest.raises(TypeError):
        stop("Spooler", reject=1)
    if sys.platform != "win32":
        with pytest.raises(wk.WindowsKillError) as raised:
            stop("Spooler")
        assert raised.value.code == "ENOTSUP"


def test_a_service_stop_names_its_method_once_it_was_asked_for(monkeypatch: pytest.MonkeyPatch) -> None:
    assert _header_value("WK_METHOD_SERVICE_CONTROL") == 0x40
    outcome = _native.Outcome(pid=4, status=7, method=0x40)
    monkeypatch.setattr(_api, "_IS_WINDOWS", True)
    monkeypatch.setattr(_native, "stop_service", lambda *_: outcome)
    assert wk.stop_service("x").method == "service"
    for used, method in ((0x40, "service"), (0, None)):
        outcome = _native.Outcome(pid=4, status=6, method=used)
        with pytest.raises(wk.WindowsKillError) as raised:
            wk.stop_service("x")
        assert isinstance(raised.value.result, wk.StopServiceResult)
        assert raised.value.result.method == method


def test_cancelling_a_service_stop_ends_its_wait(monkeypatch: pytest.MonkeyPatch) -> None:
    asked: list[tuple[object, ...]] = []
    ended = threading.Event()

    async def run() -> None:
        loop = asyncio.get_running_loop()
        began = asyncio.Event()

        def stand_in(name: str, flags: int, wait_ms: int, force_ms: int, cancel: _native.Cancel) -> _native.Outcome:
            asked.append((name, flags, wait_ms, force_ms))
            loop.call_soon_threadsafe(began.set)
            if cancel.flag.wait(10):
                ended.set()
            return _native.Outcome(pid=4, status=7)

        monkeypatch.setattr(_native, "stop_service", stand_in)
        task = asyncio.ensure_future(wk.stop_service_async("x", force_after=1, trace=True))
        await asyncio.wait_for(began.wait(), 10)
        task.cancel()
        with pytest.raises(asyncio.CancelledError):
            await task

    monkeypatch.setattr(_api, "_IS_WINDOWS", True)
    asyncio.run(run())
    assert ended.wait(5)
    assert asked == [("x", 1, 6000, 1000)]


@pytest.mark.parametrize(
    ("win32_error", "forced", "exited", "code", "said"),
    [
        (0, False, False, 8, []),
        (1053, False, False, 8, ["did not answer the stop in time (win32 error 1053)", "Nothing was ended"]),
        (1053, True, True, 0, ["did not answer the stop in time (win32 error 1053)"]),
        (109, False, True, 0, ["ended its process while it handled the stop (win32 error 109)"]),
        (5, False, False, 8, ["had not stopped after 10 ms, and its process could not be ended (win32 error 5)"]),
    ],
)
def test_the_command_tells_of_a_service_stop_without_an_answer(
    monkeypatch: pytest.MonkeyPatch,
    capsys: pytest.CaptureFixture[str],
    win32_error: int,
    forced: bool,
    exited: bool,
    code: int,
    said: list[str],
) -> None:
    result = wk.StopServiceResult(
        ok=True,
        service="x",
        pid=4,
        method="service",
        status="requested",
        win32_error=win32_error,
        exited=exited,
        forced=forced,
    )
    monkeypatch.setattr(cli, "stop_service", lambda *_, **__: result)
    assert main(["--service=x", "--wait=20", "--force-after=10"]) == code
    lines = capsys.readouterr().err.splitlines()
    assert len(lines) == len(said) + (not exited)  # the last one then: not stopped after the wait
    assert all(text in line for text, line in zip(said, lines, strict=False))


def test_the_command_says_a_failed_service_stop_ended_its_process(
    monkeypatch: pytest.MonkeyPatch, capsys: pytest.CaptureFixture[str]
) -> None:
    result = wk.StopServiceResult(
        ok=False,
        service="x",
        pid=4,
        method="service",
        status="system",
        win32_error=8,
        exited=None,
        forced=True,
    )
    monkeypatch.setattr(cli, "stop_service", lambda *_, **__: result)
    assert main(["--service=x", "--wait=200", "--force-after=100"]) == 7
    assert capsys.readouterr().err.splitlines() == [
        "Error: could not stop service x: system error (win32 error 8).",
        "Service x had not stopped after 100 ms: its process was ended.",
    ]


def test_the_command_checks_service_arguments(capsys: pytest.CaptureFixture[str]) -> None:
    assert main(["--service=x", "-SIGINT"]) == 1
    assert main(["--service=x", "--tree"]) == 1
    assert main(["--service="]) == 1
    assert main(["--service=x", "--wait=10", "--force-after=20"]) == 1
    _, err = capsys.readouterr()
    assert "--service takes no signal or pid" in err
    assert "--service needs a service name" in err
    assert "--wait can't be less than --force-after" in err


# ---- Result names: tests/vectors/result-names.json, shared by every package's tests ----

_REPO = pathlib.Path(__file__).resolve().parents[3]


def _vectors() -> dict[str, dict[int, str]]:
    raw = json.loads((_REPO / "tests" / "vectors" / "result-names.json").read_text(encoding="utf-8"))
    return {part: {int(k): v for k, v in raw[part].items()} for part in ("statuses", "reasons")}


def _kebab(c_name: str) -> str:
    return c_name.lower().replace("_", "-")


def test_the_vectors_are_the_headers_values() -> None:
    header = (_REPO / "include" / "windows_kill.h").read_text(encoding="utf-8")
    start = header.index("WK_OK = 0")
    block = header[start : header.index("};", start)]
    statuses = {int(v): _kebab(n) for n, v in re.findall(r"\bWK_(?:ERR_)?([A-Z_]+) = (\d+)", block)}
    for left_out in (8, 9):  # buffer too small and cancelled: see the vectors' comment
        del statuses[left_out]
    reasons = {int(v): _kebab(n) for n, v in re.findall(r"\bWK_REASON_([A-Z_]+) = (\d+)", header)}
    assert _vectors() == {"statuses": statuses, "reasons": {v: n for v, n in reasons.items() if v != 0}}


def test_the_package_names_every_status_and_reason_as_the_vectors_do() -> None:
    """The library names them (on Windows the real one, off it the stand-in from the vectors); the package's
    KillStatus and KillReason must list the same names."""
    vectors = _vectors()
    assert set(typing.get_args(wk.KillStatus)) == set(vectors["statuses"].values())
    assert set(typing.get_args(wk.KillReason)) == set(vectors["reasons"].values())
    assert {v: _api._status_name(v) for v in vectors["statuses"]} == vectors["statuses"]
    assert {v: _api._reason_name(v) for v in vectors["reasons"]} == vectors["reasons"]
    assert [_api._status_name(v) for v in (8, 9, 13, -1)] == ["system"] * 4  # see the vectors' comment
    assert [_api._reason_name(v) for v in (0, 10, -1)] == [None] * 3


def test_the_names_the_package_needs_before_the_library_loads_are_the_vectors() -> None:
    """Arguments are checked off Windows too, where no library loads: those tables are the package's own."""
    names = json.loads((_REPO / "tests" / "vectors" / "names.json").read_text(encoding="utf-8"))
    assert names["signals"] == _api._SIGNAL_NUMBERS
    assert {name: int(bit) for bit, name in names["methods"].items()} == _api._METHOD_BITS
    assert {int(bit): name for bit, name in names["methods"].items()} == _api._BIT_METHODS
    for spelling, sig in names["spellings"].items():
        assert _native.signal_from_name(spelling) == sig, spelling
    for text in names["not_signals"]:
        assert _native.signal_from_name(text) == 0, text
    assert _native.signal_from_name("INT\0") == 0
    for status, code in names["exit_codes"].items():
        assert _native.exit_code(int(status)) == code


# ---- The two command lines: windows-kill.exe (cli/windows_kill_cli.cpp) and python -m windows_kill ----


def _c_text(source: str, start: int, end: int) -> str:
    """The C string literals between two offsets, joined as the compiler joins them."""
    return "".join(ast.literal_eval(f'"{s}"') for s in re.findall(r'"((?:[^"\\]|\\.)*)"', source[start:end]))


def test_the_command_lines_print_the_same_help() -> None:
    source = (_REPO / "cli" / "windows_kill_cli.cpp").read_text(encoding="utf-8")
    start = source.index("void print_help() {")
    text = _c_text(source, start, source.index("\n}\n", start))
    assert text == cli._HELP + "\n"


def test_the_command_lines_print_the_same_list_and_copyright() -> None:
    source = (_REPO / "cli" / "windows_kill_cli.cpp").read_text(encoding="utf-8")
    start = source.index("constexpr SignalHelp kSignals[] = {")
    numbers = json.loads((_REPO / "tests" / "vectors" / "names.json").read_text(encoding="utf-8"))["signals"]
    lines = ["Available signal types"]
    for name, text in re.findall(r'\{(?:0|WK_(\w+)), "([^"]*)"\}', source[start : source.index("};", start)]):
        number = numbers[name] if name else 0  # 0: -0, which sends nothing
        if number < 0x100:  # windows-kill's own range has no number (wk_signal)
            lines.append(f"\t({number}) ({name or 0}) : {text}")
        else:
            lines.append(f"\t({name}) : {text}")
    assert "\n".join(lines) == cli._LIST
    cmake = (_REPO / "CMakeLists.txt").read_text(encoding="utf-8")
    copyright_line = re.search(r'set\(WK_COPYRIGHT "([^"]*)"\)', cmake)
    assert copyright_line
    assert (
        cli._version().splitlines()[1]
        == f"{copyright_line.group(1)}. MIT License: https://github.com/ElyDotDev/windows-kill"
    )


ESCALATED = [  # as tests/cli_text_test.cpp's print_escalated
    [(0, _native.Outcome(pid=8, status=0, method=2, exited=1))],
    [
        (0, _native.Outcome(pid=12, status=0, method=2, exited=0)),
        (1, _native.Outcome(pid=12, status=0, method=2, exited=1)),
    ],
    [
        (0, _native.Outcome(pid=24, status=0, exited=0, skipped=True)),
        (1, _native.Outcome(pid=24, status=0, exited=0, skipped=True)),
        (2, _native.Outcome(pid=24, status=0, method=32, exited=1, forced=True)),
    ],
    [(2, _native.Outcome(pid=28, status=0, method=32, exited=1, forced=True))],
    [(0, _native.Outcome(pid=32, status=2))],
]


def test_the_command_reports_an_escalation(monkeypatch: pytest.MonkeyPatch, capsys: pytest.CaptureFixture[str]) -> None:
    calls: list[tuple[Any, ...]] = []
    held: list[int] = []
    result = {"value": _native.Escalation(processes=ESCALATED)}

    def open_process(pid: int) -> tuple[_native.Outcome, int]:
        if pid == 40:
            return _native.Outcome(pid=pid, status=2), 0
        held.append(pid + 1000)
        return _native.Outcome(pid=pid, status=0), pid + 1000

    def stand_in(*args: Any) -> _native.Escalation:
        assert set(args[0]) <= set(held)
        calls.append(args[:-1])
        return result["value"]

    monkeypatch.setattr(_native, "open_process", open_process)
    monkeypatch.setattr(_native, "close_handle", held.remove)
    monkeypatch.setattr(_native, "escalate", stand_in)
    monkeypatch.setattr(_native, "check_not_protected", lambda pids, allow_unknown, allow_critical: 0)
    monkeypatch.setattr(cli, "_interruptible", lambda run, waits: run(None))
    steps = "--escalate=INT:2s,Break:3000,KILL"

    def command(*args: str) -> tuple[int, str, str]:
        code = main([steps, "--allow-terminate", *args])
        assert not held, "every handle is closed"
        return code, *capsys.readouterr()

    code, out, err = command("--tree", "8")
    handles, numbers, methods, flags, tree, tree_flags = calls[-1]
    assert (handles, numbers) == ([1008], [(2, 2000), (21, 3000), (9, 5000)]), "KILL waits 5 s unless told"
    assert (methods, tree, tree_flags) == (_api._METHOD_DEFAULT, True, 0)
    assert flags & _api._FLAG_ALLOW_TERMINATE
    assert (code, err) == (0, "")
    assert out == (
        "Signal sent successfully. type: SIGINT | pid: 8 | method: kernel32\n"
        "Process 8 has exited.\n"
        "Signal sent successfully. type: SIGINT | pid: 12 | method: kernel32\n"
        "Process 12 is still running after 2000 ms.\n"
        "Signal sent successfully. type: SIGBREAK | pid: 12 | method: kernel32\n"
        "Process 12 has exited.\n"
        "Skipped process 24 (cmd.exe with child processes) for Ctrl+C and Ctrl+Break: it goes on when they exit; given "
        'one it would ask "Terminate batch job (Y/N)?" and wait.\n'
        "Signal sent successfully. type: SIGKILL | pid: 24 | method: terminate\n"
        "Process 24 has exited.\n"
        "Process 28 was started during the call by one that was ended: ending it.\n"
        "Process 28 has exited.\n"
        "Process 32 has already exited.\n"
    )
    code, out, _ = command("--tree", "--json", "8")
    data = json.loads(out)
    assert list(data) == ["ok", "list_status", "pid", "signal", "unopened", "win32_error", "processes"]
    assert (code, data["ok"], data["signal"]) == (0, True, "SIGINT")
    second = data["processes"][1]
    assert list(second)[-3:] == ["skipped", "ended_by", "steps"]
    assert (second["signal"], second["ended_by"]) == ("SIGBREAK", "SIGBREAK")
    assert [(s["signal"], s["exited"]) for s in second["steps"]] == [("SIGINT", False), ("SIGBREAK", True)]
    assert [p["ended_by"] for p in data["processes"]] == ["SIGINT", "SIGBREAK", "SIGKILL", "SIGKILL", None]
    assert command("--tree", "--quiet", "8") == (0, "", "")

    # One PID: its object alone. Still running is 8, a failed last send its own code, no such process 3.
    result["value"] = _native.Escalation(processes=[[(0, _native.Outcome(pid=8, status=0, exited=0))]])
    code, out, _ = command("--json", "8")
    assert (code, json.loads(out)["ended_by"], len(json.loads(out)["steps"])) == (8, None, 1)
    result["value"] = _native.Escalation(processes=[[(2, _native.Outcome(pid=8, status=3, exited=0))]])
    assert command("8")[0] == 4
    before = len(calls)
    assert command("40") == (3, "", "Error: Pid doesn't exist.\n")
    code, out, _ = command("--json", "--ok-if-missing", "40")
    assert (code, json.loads(out)["ok"], json.loads(out)["steps"]) == (0, False, [])
    assert len(calls) == before, "nothing is sent"

    # A tree that can't be listed, and one with a process that can't be opened.
    result["value"] = _native.Escalation(status=2)
    assert command("--descendants-only", "8") == (
        3,
        "",
        "Error: process 8 has no child processes, or doesn't exist.\n",
    )
    assert calls[-1][5] == 1
    code, out, _ = command("--tree", "--json", "8")
    assert (code, json.loads(out)["list_status"], json.loads(out)["processes"]) == (3, "no-such-process", [])
    result["value"] = _native.Escalation(unopened=1, processes=ESCALATED[:1])
    code, _, err = command("--tree", "8")
    assert (code, "1 child process(es) can't be opened" in err) == (4, True)

    # PIDs from stdin: one JSON object for them all.
    result["value"] = _native.Escalation(processes=ESCALATED[:2])
    stdin(monkeypatch, b"8 40 12")
    code, out, _ = command("--json", "-")
    data = json.loads(out)
    assert (code, data["ok"], data["matches"]) == (3, False, [8, 40, 12])
    assert [r["pid"] for r in data["results"]] == [8, 40, 12], "in the order given"
    stdin(monkeypatch, b"8 12 40")
    code, out, _ = command("--json", "--ok-if-missing", "-")
    assert (code, json.loads(out)["ok"]) == (0, False)

    # A search's matches are held by the search, and closed after it.
    def find(**search: Any) -> tuple[str, list[Any], int]:
        held.extend((1008, 1012))
        return "ok", [wk.MatchedProcess(8, 1008), wk.MatchedProcess(12, 1012)], 0

    monkeypatch.setattr(cli, "_find", find)
    code, out, _ = command("--json", "--all", "--name=a.exe")
    data = json.loads(out)
    assert (code, data["ok"], data["signal"], data["matches"]) == (0, True, "SIGINT", [8, 12])
    assert calls[-1][0] == [1008, 1012]

    # The call fails as a whole, as cli_text_test's print_failed_call: in that order too, with the first one's code.
    result["value"] = _native.Escalation(status=6)
    for args in ([], ["--tree"]):
        stdin(monkeypatch, b"8 40 12")
        code, out, _ = command("--json", *args, "-")
        assert code == 7
        assert [(r["pid"], r["status"]) for r in json.loads(out)["results"]] == [
            (8, "system"),
            (40, "no-such-process"),
            (12, "system"),
        ]


@pytest.mark.parametrize(
    ("args", "err"),
    [
        (["--escalate=INT,KILL", "8"], "Invalid --escalate=INT,KILL (each step is a signal's name"),
        (["--escalate=2:2s", "8"], "Invalid --escalate=2:2s"),
        (["--escalate=INT:2s,", "8"], "Invalid --escalate=INT:2s,"),
        (["--escalate=INT:", "8"], "Invalid --escalate=INT:"),
        (["--escalate=INT:2s", "-0", "8"], "--escalate names its own signals and waits"),
        (["--escalate=INT:2s", "--wait=5s", "8"], "--escalate names its own signals and waits"),
        (["--escalate=INT:2s", "--explain", "8"], "--escalate names its own signals and waits"),
        (["--escalate=INT:2s", "--service=x"], "--escalate names its own signals and waits"),
        (["--escalate=" + ",".join(["INT:1"] * 17), "8"], "--escalate takes at most 16 steps."),
        (["--escalate=KILL,INT:2s", "--allow-terminate", "8"], "--escalate: KILL ends the process"),
        (["--escalate=INT:2s,KILL", "8"], "--escalate: a KILL step needs --allow-terminate"),
        (["--escalate=KILL", "--allow-terminate", "--method=kernel32", "8"], "--escalate: a KILL step needs"),
        (["--escalate=INT:2s"], "Not enough argument."),
    ],
)
def test_the_command_checks_an_escalation(args: list[str], err: str, capsys: pytest.CaptureFixture[str]) -> None:
    assert main(args) == 1
    out, printed = capsys.readouterr()
    assert (out, printed.startswith(err), printed.endswith(" Use -h for help.\n")) == ("", True, True), printed


def test_the_command_refuses_an_argument_that_is_not_utf16(capsys: pytest.CaptureFixture[str]) -> None:
    assert main(["-SIGINT", "--service=A\ud800"]) == 1
    assert capsys.readouterr().err == "Argument 2 is not valid UTF-16. Use -h for help.\n"
    assert main(["-h", "--service=A\ufffd"]) == 0  # U+FFFD is valid UTF-16


def test_the_command_lines_report_the_same_usage_errors() -> None:
    source = (_REPO / "cli" / "windows_kill_cli.cpp").read_text(encoding="utf-8")
    placeholder = re.compile(r"%[lz]?l?[sdu]")
    in_c = set()
    for call in re.finditer(r"fprintf\(stderr,((?:\s*\"(?:[^\"\\]|\\.)*\")+)", source):
        text = _c_text(call.group(1), 0, len(call.group(1)))
        if text.endswith(" Use -h for help.\n"):
            in_c.add(placeholder.sub("{}", text.removesuffix(" Use -h for help.\n")))
    # Not UTF-8: Python refuses an argument that isn't valid UTF-16 first, as the exe's wmain does.
    in_c.discard("Invalid text in {} (not UTF-8).")
    tree = ast.parse(pathlib.Path(cli.__file__).read_text(encoding="utf-8"))
    in_python = set()
    for node in ast.walk(tree):
        if isinstance(node, ast.Call) and getattr(node.func, "id", None) == "_usage":
            message = node.args[0]
            parts = message.values if isinstance(message, ast.JoinedStr) else [message]
            in_python.add("".join(str(p.value) if isinstance(p, ast.Constant) else "{}" for p in parts))
    # A NUL: only main(argv) from code can pass one, never a command line.
    in_python.discard("Argument {} has a NUL in it.")
    assert in_c == in_python


# ---- More of the command: options that reach kill(), and --service from made-up results --------------------


def test_the_command_passes_its_options_on(monkeypatch: pytest.MonkeyPatch, capsys: pytest.CaptureFixture[str]) -> None:
    calls: list[dict[str, object]] = []

    def stand_in(pid: int, sig: object, **options: object) -> wk.KillResult:
        calls.append(options)
        return a_result()

    monkeypatch.setattr(cli, "kill", stand_in)
    args = [
        "--allow-end-session",
        "--allow-thread-quit",
        "--allow-critical",
        "--ctrl-c-exit-code",
        "--method=window,kernel32",
    ]
    assert main(["-SIGTERM", *args, "1236"]) == 0
    assert calls[-1]["allow_end_session"] is True
    assert calls[-1]["allow_thread_quit"] is True
    assert calls[-1]["allow_critical"] is True
    assert calls[-1]["ctrl_c_exit_code"] is True
    assert calls[-1]["methods"] == ["window", "kernel32"]
    assert main(["-SIGCLOSE", "--close-ends-process=1500", "1236"]) == 0
    assert calls[-1]["close_ends_process"] == 1.5
    assert main(["-SIGINT", "--force-after=100", "1236"]) == 0  # a wait 5 s past the force, as the C tool's
    assert calls[-1]["force_after"] == 0.1
    assert calls[-1]["wait"] == 5.1
    # At most an hour, as --wait: MS + 5000 up to 3595000, then 3600000.
    for force_ms, wait in ((3594999, 3599.999), (3595000, 3600.0), (3595001, 3600.0), (3600000, 3600.0)):
        assert main(["-SIGINT", f"--force-after={force_ms}", "1236"]) == 0
        assert calls[-1]["wait"] == wait
    timeouts: list[float] = []
    monkeypatch.setattr(cli, "set_helper_timeout", timeouts.append)
    assert main(["-SIGINT", "--helper-timeout=30000", "1236"]) == 0
    assert timeouts == [30.0]
    # A time may have a unit, as in the exe.
    assert main(["-SIGINT", "--wait=1m", "--force-after=30s", "--helper-timeout=500ms", "1236"]) == 0
    assert (calls[-1]["wait"], calls[-1]["force_after"], timeouts.pop()) == (60.0, 30.0, 0.5)
    count = len(calls)
    for bad in (
        "",
        "s",
        "ms",
        "1h",
        "1S",
        "1mss",
        "1m30s",
        "1.5s",
        "-1s",
        "+1s",
        " 1s",
        "1 s",
        "3601s",
        "61m",
        "\uff11s",
    ):
        assert main(["-SIGINT", f"--wait={bad}", "1236"]) == 1, bad
    assert main(["-SIGCLOSE", "--close-ends-process=0s", "1236"]) == 1
    assert main(["-SIGINT", "--helper-timeout=0", "1236"]) == 1
    assert main(["-SIGINT", "--helper-timeout=3600001", "1236"]) == 1
    assert main(["-0", "--helper-timeout=500", "1236"]) == 1
    assert main(["-SIGCLOSE", "--close-ends-process=0", "1236"]) == 1
    assert main(["-SIGINT", "--end-batch-prompt", "1236"]) == 1
    assert len(calls) == count  # refused before anything is sent
    err = capsys.readouterr().err
    assert "Invalid --close-ends-process=0" in err
    assert "Invalid --helper-timeout=0" in err
    assert "-0 only checks that the process exists" in err
    assert timeouts == [30.0]
    assert "--end-batch-prompt is for --tree and --descendants-only." in err


def test_the_command_takes_the_numbers_that_mean_the_same_elsewhere(
    monkeypatch: pytest.MonkeyPatch, capsys: pytest.CaptureFixture[str]
) -> None:
    sent: list[object] = []

    def stand_in(pid: int, sig: object, **options: object) -> wk.KillResult:
        sent.append(sig)
        return a_result()

    monkeypatch.setattr(cli, "kill", stand_in)
    for arg, name in (("-21", "SIGBREAK"), ("-2", "SIGINT"), ("-15", "SIGTERM"), ("-SIGCLOSE", "SIGCLOSE")):
        assert main([arg, "1236"]) == 0
        assert sent[-1] == name
    count = len(sent)
    capsys.readouterr()
    assert main(["-1", "1236"]) == 1
    assert capsys.readouterr().err == (
        "Signal type -1 not supported: -1 is SIGHUP on Linux and macOS; for Ctrl+Break use -SIGBREAK or -21."
        " Use -h for help.\n"
    )
    assert main(["-3", "1236"]) == 1
    assert "the nearest here is Ctrl+Break, -SIGBREAK. The console close event is -SIGCLOSE." in capsys.readouterr().err
    assert main(["-6", "1236"]) == 1
    assert len(sent) == count
    assert main(["-l"]) == 0
    listed = capsys.readouterr().out
    assert "\t(21) (SIGBREAK) :" in listed
    assert "\t(SIGCLOSE) :" in listed
    assert "\t(SIGSHUTDOWN) :" in listed


def test_the_command_takes_names_in_any_case_and_after_s(
    monkeypatch: pytest.MonkeyPatch, capsys: pytest.CaptureFixture[str]
) -> None:
    sent: list[object] = []

    def stand_in(pid: int, sig: object, **options: object) -> wk.KillResult:
        sent.append(sig)
        return a_result()

    monkeypatch.setattr(cli, "kill", stand_in)

    def exists_stand_in(pid: int, as_json: bool) -> int:
        sent.append("0")
        return 0

    monkeypatch.setattr(cli, "_run_exists", exists_stand_in)
    for args, name in (
        (["-int"], "SIGINT"),
        (["-Int"], "SIGINT"),
        (["-INT"], "SIGINT"),
        (["-sigint"], "SIGINT"),
        (["-SiGbReAk"], "SIGBREAK"),
        (["-term"], "SIGTERM"),
        (["-close"], "SIGCLOSE"),
        (["-SigShutdown"], "SIGSHUTDOWN"),
        (["-Kill", "--allow-terminate"], "SIGKILL"),
        (["-s", "INT"], "SIGINT"),
        (["-s", "sigint"], "SIGINT"),
        (["-s", "Break"], "SIGBREAK"),
        (["-s", "SIGCLOSE"], "SIGCLOSE"),
        (["-s", "0"], "0"),
    ):
        assert main([*args, "1236"]) == 0, args
        assert sent[-1] == name, args
    count = len(sent)
    capsys.readouterr()
    for args, message in (
        (
            ["-s", "21"],
            "Signal type -s 21 not supported: -s takes a name, as POSIX kill does (-s BREAK), or 0. "
            "A number goes alone: -21.",
        ),
        (["-s", "2"], "(-s INT), or 0. A number goes alone: -2."),
        (["-s"], "-s needs a signal name, as in -s INT."),
        (["-s", "FOO"], "Signal type -s FOO not supported."),
        (["-s", "1"], "Signal type -s 1 not supported: 1 is SIGHUP on Linux and macOS; for Ctrl+Break use -SIGBREAK"),
        (["-s", "3"], "Signal type -s 3 not supported: 3 is SIGQUIT on Linux and macOS"),
        (["-s", "6"], "Signal type -s 6 not supported: 6 is SIGABRT on Linux and macOS"),
        (["-s", "INT", "-TERM"], "Only one signal type can be given."),
        (["-SIG"], "Signal type -SIG not supported."),
        (["-SIGSIGINT"], "Signal type -SIGSIGINT not supported."),
        (["-S", "INT"], "Signal type -S not supported."),
        (["-HUP"], "Signal type -HUP not supported."),
        (["-\u017fIGINT"], "not supported."),  # U+017F: its upper() is "S"; the C command line takes ASCII only
        (["-02"], "Signal type -02 not supported."),
    ):
        assert main([*args, "1236"] if args != ["-s"] else args) == 1, args
        assert message in capsys.readouterr().err, args
    assert len(sent) == count


@pytest.mark.parametrize(
    ("changes", "args", "code", "out", "err"),
    [
        ({"exited": True, "forced": True}, ["--force-after=50"], 0, "its process was ended", ""),
        ({"exited": True}, ["--wait=100"], 0, "Service x stopped.", ""),
        ({"exited": False}, ["--wait=100"], 8, "Stop requested. service: x", "has not stopped after 100 ms"),
        ({}, [], 0, "Stop requested. service: x | pid: 4", ""),
        (
            {"ok": False, "method": None, "status": "permission", "win32_error": 5},
            [],
            4,
            "",
            "permission denied (win32 error 5)",
        ),
        (
            {"ok": False, "status": "system", "win32_error": 1072},
            ["--wait=100"],
            7,
            "",
            "system error (win32 error 1072)",
        ),
    ],
)
def test_the_command_reports_a_service(
    monkeypatch: pytest.MonkeyPatch,
    capsys: pytest.CaptureFixture[str],
    changes: dict[str, Any],
    args: list[str],
    code: int,
    out: str,
    err: str,
) -> None:
    asked: list[dict[str, object]] = []

    def stand_in(name: str, **options: object) -> wk.StopServiceResult:
        asked.append(options)
        result = wk.StopServiceResult(
            ok=True, service=name, pid=4, method="service", status="requested", win32_error=0, exited=None, forced=False
        )
        return dataclasses.replace(result, **changes)

    monkeypatch.setattr(cli, "stop_service", stand_in)
    assert main(["--service=x", *args]) == code
    said, warned = capsys.readouterr()
    assert out in said if out else said == ""
    assert err in warned if err else warned == ""
    if args == ["--force-after=50"]:
        assert asked[-1]["wait"] == 5.05
    assert main(["--service=x", *args, "--json"]) == code
    shown = json.loads(capsys.readouterr().out)
    assert shown["service"] == "x"
    assert shown["ok"] is changes.get("ok", True)
    assert shown["method"] == changes.get("method", "service")  # None: nothing was asked
    source = (_REPO / "cli" / "windows_kill_cli.cpp").read_text(encoding="utf-8")
    start = source.index("if (g_json)", source.index("int run_service("))
    exe = _c_text(source, start, source.index("return code;", start))
    assert list(shown) == re.findall(r'"([a-z0-9_]+)":', exe), "the fields of windows-kill.exe, in its order"
    assert '"method":service,' in exe, "and its name for the method"


def test_the_command_prints_a_service_name_its_output_cannot_encode() -> None:
    code = (
        "import sys, windows_kill\n"
        "from windows_kill import __main__ as cli\n"
        "cli._native.check_options = lambda *args: (0, args[4])  # no library here: the wait as given\n"
        "assert sys.stdout.errors == 'strict', 'an import leaves the output alone'\n"
        "sys.platform = 'win32'\n"
        "cli.stop_service = lambda name, **options: windows_kill.StopServiceResult(\n"
        "    ok=True, service=name, pid=4, method='service', status='requested', win32_error=0,\n"
        "    exited=False, forced=False)\n"
        "sys.exit(cli.main(['--service=caf\\xe9', *sys.argv[1:]]))\n"
    )

    def run(*args: str) -> tuple[int, str, str]:
        env = {**os.environ, "PYTHONIOENCODING": "ascii"}
        done = subprocess.run(
            [sys.executable, "-c", code, *args], check=False, capture_output=True, encoding="ascii", env=env
        )
        return done.returncode, done.stdout, done.stderr

    assert run() == (0, "Stop requested. service: caf? | pid: 4\n", "")
    assert run("--wait=1") == (
        8,
        "Stop requested. service: caf? | pid: 4\n",
        "Service caf? has not stopped after 1 ms.\n",  # "?" on stderr too, as windows-kill.exe prints it
    )
    exit_code, out, err = run("--json")
    assert (exit_code, json.loads(out)["service"], err) == (0, "caf\xe9", "")
    assert '"service":"caf\\u00e9"' in out


@pytest.mark.parametrize("stdout", [None, io.StringIO()])
def test_the_command_takes_any_stdout(monkeypatch: pytest.MonkeyPatch, stdout: io.StringIO | None) -> None:
    monkeypatch.setattr(sys, "stdout", stdout)  # None: pythonw
    assert main(["--version"]) == 0


def test_a_usage_error_needs_no_open_stdout(
    monkeypatch: pytest.MonkeyPatch, capsys: pytest.CaptureFixture[str]
) -> None:
    closed = io.TextIOWrapper(io.BytesIO())
    closed.close()
    monkeypatch.setattr(sys, "stdout", closed)
    assert main([]) == 1
    assert "Not enough argument." in capsys.readouterr().err


def test_the_command_reports_a_service_without_its_library(
    monkeypatch: pytest.MonkeyPatch, capsys: pytest.CaptureFixture[str]
) -> None:
    def missing(*args: object, **kwargs: object) -> None:
        raise NativeLoadError("ERR_WINDOWS_KILL_NO_LIBRARY", "no windows_kill.dll")

    monkeypatch.setattr(cli, "stop_service", missing)
    assert main(["--service=x"]) == 7
    assert "no windows_kill.dll" in capsys.readouterr().err


def test_a_tree_and_its_entries_are_logged(caplog: pytest.LogCaptureFixture) -> None:
    tree = a_tree("ok", 1, an_entry(pid=5), an_entry(pid=6, skipped=True))
    with caplog.at_level(logging.DEBUG, logger="windows_kill"):
        _api._finish_tree(tree, False, True)
    assert caplog.messages[0] == "kill_tree pid 4 signal SIGINT: list ok, ok False, 2 processes, 1 unopened"
    assert caplog.messages[1].startswith("kill_tree entry pid 5")
    assert caplog.messages[2].startswith("kill_tree entry (skipped) pid 6")


def test_signal_0_takes_no_wait() -> None:
    for wait in (0, 1):
        with pytest.raises(ValueError, match="wait does not apply to signal 0"):
            wk.kill(NO_SUCH_PID, 0, wait=wait)
        with pytest.raises(ValueError, match="wait does not apply to signal 0"):
            asyncio.run(wk.kill_async(NO_SUCH_PID, 0, wait=wait))


def test_kill_tree_refuses_signal_0() -> None:
    with pytest.raises(ValueError, match="does not take signal 0"):
        wk.kill_tree(NO_SUCH_PID, 0)


def test_kill_tree_names_the_signal_it_does_not_take() -> None:
    # Off Windows any PID will do: one that isn't a multiple of 4 is not what is wrong.
    with pytest.raises(wk.WindowsKillError, match="signal SIGHUP is not supported") as caught:
        wk.kill_tree(NO_SUCH_PID if IS_WINDOWS else NO_SUCH_PID + 1, "SIGHUP")
    assert caught.value.code == "EINVAL"


# ---- Option rules: tests/vectors/options.json, the library's wk_check_options ----

_OPTION_CASES = json.loads((_REPO / "tests" / "vectors" / "options.json").read_text(encoding="utf-8"))["cases"]


@pytest.mark.parametrize("case", _OPTION_CASES, ids=[case["name"] for case in _OPTION_CASES])
def test_the_package_checks_its_options_as_the_library_does(
    case: dict[str, Any], monkeypatch: pytest.MonkeyPatch
) -> None:
    # Python checks them itself, as it must off Windows, where kill() is os.kill and the library can't load.
    seconds = {key: None if case.get(key) is None else case[key] / 1000 for key in ("wait_ms", "force_after_ms")}
    options: dict[str, Any] = {
        "wait": seconds["wait_ms"],
        "force_after": seconds["force_after_ms"],
        "close_ends_process": case["close_end_ms"] / 1000 if "close_end_ms" in case else None,
        "allow_console_wide": case.get("allow_console_wide", False),
        "descendants_only": case.get("descendants_only", False),
        "end_batch_prompt": case.get("end_batch_prompt", False),
    }
    refused = r"force_after|close_ends_process|allow_console_wide|descendants_only"
    if case["problem"] != "ok":
        with pytest.raises(ValueError, match=refused):
            _api._prepare(
                NO_SUCH_PID, case["signal"], methods=None, trace=False, tree=case["call"] == "tree", **options
            )
        if case["call"] == "send":
            # kill_matching takes kill()'s options: refused before anything is searched or sent.
            monkeypatch.setattr(_api, "_IS_WINDOWS", True)
            with pytest.raises(ValueError, match=refused):
                wk.kill_matching(case["signal"], name="wk-no-such-process.exe", **options)
        return
    request = _api._prepare(
        NO_SUCH_PID, case["signal"], methods=None, trace=False, tree=case["call"] == "tree", **options
    )
    assert request.wait_ms == (-1 if case["wait"] is None else case["wait"])


@pytest.mark.parametrize("case", _OPTION_CASES, ids=[case["name"] for case in _OPTION_CASES])
def test_the_library_checks_options_as_the_vectors_say(case: dict[str, Any]) -> None:
    """wk_check_options through the package, as the command uses it; off Windows, conftest's stand-in for it."""
    problems = {"ok": 0, "close-end-range": 6, "close-end-signal": 7, "force-with-kill": 9, "wait-below-force": 10}
    problems |= {"tree-only": 11, "not-for-tree": 12}
    tree_flags = (0x1 if case.get("descendants_only") else 0) | (0x2 if case.get("end_batch_prompt") else 0)
    problem, wait = _native.check_options(
        _api._SIGNAL_NUMBERS[case["signal"]],
        _api._METHOD_DEFAULT,
        _api._FLAG_ALLOW_CONSOLE_WIDE if case.get("allow_console_wide") else 0,
        case.get("close_end_ms", 0),
        case.get("wait_ms", -1),
        case.get("force_after_ms", -1),
        tree_flags,
        case["call"] == "tree",
    )
    assert problem == problems[case["problem"]]
    if problem == 0:
        assert wait == (-1 if case["wait"] is None else case["wait"])
