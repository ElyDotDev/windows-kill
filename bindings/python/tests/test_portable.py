"""Runs on every platform: the package's shape, argument checks, and off Windows the os.kill path."""

from __future__ import annotations

import asyncio
import errno
import pickle
import signal
import subprocess
import sys
from typing import Any

import pytest
from helpers import IS_WINDOWS, NO_SUCH_PID, PYTHON, logged, start_child

import windows_kill as wk
from windows_kill._version import LIBRARY_VERSION


def test_exports() -> None:
    for name in ("kill", "kill_tree", "kill_async", "kill_tree_async"):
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
    (ValueError, (NO_SUCH_PID, -1), {}),
    (ValueError, (NO_SUCH_PID, "SIGINT"), {"methods": []}),
    (ValueError, (NO_SUCH_PID, "SIGINT"), {"methods": ["bogus"]}),
    (ValueError, (NO_SUCH_PID, "SIGINT"), {"methods": "helper"}),
    (ValueError, (NO_SUCH_PID, "SIGINT"), {"wait": -1}),
    (ValueError, (NO_SUCH_PID, "SIGINT"), {"wait": float("nan")}),
    (TypeError, (NO_SUCH_PID, "SIGINT"), {"wait": "1"}),
    (TypeError, (NO_SUCH_PID, "SIGINT"), {"trace": 1}),
    (TypeError, (NO_SUCH_PID, "SIGINT"), {"reject": "no"}),
    (ValueError, (NO_SUCH_PID, "SIGINT"), {"close_ends_process": 1}),
    (ValueError, (NO_SUCH_PID, "SIGCLOSE"), {"close_ends_process": 0}),
    (ValueError, (NO_SUCH_PID, "SIGCLOSE"), {"close_ends_process": 3601}),
    (ValueError, (NO_SUCH_PID, "SIGINT"), {"reject": False, "wait": -1}),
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
        wk.kill_tree(NO_SUCH_PID, "SIGINT", include_root=1)  # type: ignore[arg-type]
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
    result = wk.KillResult(True, False, 4, "SIGINT", "kernel32", "ok", None, 0, False, False, None)
    with pytest.raises(AttributeError):
        result.ok = False  # type: ignore[misc]
    assert pickle.loads(pickle.dumps(result)) == result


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
    for name in ("SIGBREAK", "SIGCLOSE"):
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
    process = subprocess.Popen(
        [
            PYTHON,
            "-c",
            "import signal, time; signal.signal(2, lambda *_: None); print('ready', flush=True); time.sleep(60)",
        ],
        stdout=subprocess.PIPE,
        text=True,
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
