"""What the tests share: test processes that say when they are ready, and their logs."""

from __future__ import annotations

import contextlib
import os
import queue
import subprocess
import sys
import tempfile
import threading
import time
from collections.abc import Sequence
from pathlib import Path
from typing import Any

if sys.platform == "win32":
    import _winapi  # subprocess's own: a handle, without ctypes

IS_WINDOWS = sys.platform == "win32"

CHILD = str(Path(__file__).with_name("fixtures") / "child.py")

# A venv's python.exe on Windows is a launcher that runs the base interpreter as a child process of its
# own: its PID would not be the test process's. The fixtures need only the standard library.
PYTHON: str = getattr(sys, "_base_executable", None) or sys.executable

# A PID no process has. Not that of a process that just exited: Windows may give it to a new process at
# once, and the test would signal that one. Windows and Linux never hand out one this large.
NO_SUCH_PID = 0x3FFFFFFC

# A process that handles Ctrl+C by doing nothing.
STAYS = (
    "import os, signal, time\n"
    "signal.signal(signal.SIGINT, lambda *_: None)\n"
    "print('ready', os.getpid(), flush=True)\n"
    "while True: time.sleep(1)\n"
)


# The processes the tests started, by PID, for cleanup(): a Popen, or on Windows a handle to one that only an output
# told of. Windows gives no PID to another process while a handle to its process is open.
_running: dict[int, subprocess.Popen[str] | int] = {}


def scratch() -> Path:
    return Path(tempfile.mkdtemp(prefix="wk-py-test-"))


def lines(path: Path) -> list[str]:
    return [line for line in path.read_text(encoding="utf-8").split("\n") if line] if path.exists() else []


def logged(log: Path) -> list[str]:
    """The signals the processes logged: lines "<pid> <signal>", from the file each one writes (<log>.<pid>),
    in PID order."""
    files = sorted(log.parent.glob(f"{log.name}.*"), key=lambda path: int(path.suffix[1:]))
    return [line for path in files for line in lines(path)]


def own(process: subprocess.Popen[str]) -> subprocess.Popen[str]:
    """Notes a process a test started, for cleanup()."""
    _running[process.pid] = process
    return process


def _hold(pid: int) -> None:
    """Notes a process that just told its PID. The process that started it holds it: the PID is still its own."""
    if pid in _running:
        return
    if sys.platform == "win32":
        _running[pid] = _winapi.OpenProcess(0x0001, False, pid)  # PROCESS_TERMINATE
    else:
        raise AssertionError(f"{pid} is not a child of the tests, which start nothing else off Windows")


def start_ready(args: Sequence[str], count: int, **options: Any) -> tuple[subprocess.Popen[str], list[int]]:
    """Starts args and returns (process, pids) once it printed `count` "ready <pid>" lines (deepest process
    first, the started one last)."""
    process = own(subprocess.Popen(list(args), stdout=subprocess.PIPE, text=True, **options))
    lines: queue.Queue[str] = queue.Queue()

    def read() -> None:
        assert process.stdout is not None
        for line in process.stdout:
            lines.put(line)
        lines.put("")

    threading.Thread(target=read, daemon=True).start()
    pids: list[int] = []
    deadline = time.monotonic() + 30
    try:
        while len(pids) < count:
            try:
                line = lines.get(timeout=max(0.0, deadline - time.monotonic()))
            except queue.Empty:
                raise AssertionError(f"not ready in time: {pids}") from None
            if not line:
                raise AssertionError(f"exited with {process.wait()} before ready: {pids}")
            if line.startswith("ready "):
                pid = int(line.split()[1])
                _hold(pid)
                pids.append(pid)
    except BaseException:
        cleanup([*pids, process.pid])
        raise
    return process, pids


def start_child(signals: str = "SIGINT", depth: int = 0) -> tuple[subprocess.Popen[str], list[int], Path]:
    """child.py with handlers for `signals`: (process, pids, log)."""
    log = scratch() / "log.txt"
    process, pids = start_ready([PYTHON, CHILD, signals, str(depth), str(log)], depth + 1)
    return process, pids, log


def start_stays() -> tuple[subprocess.Popen[str], int]:
    process, pids = start_ready([PYTHON, "-c", STAYS], 1)
    return process, pids[0]


def start_in_own_console(signals: str, log: Path) -> int:
    """Windows: child.py in a console of its own (hidden); its PID once it is ready."""
    ready = scratch() / "ready.txt"
    startup = subprocess.STARTUPINFO()  # type: ignore[attr-defined,unused-ignore]
    startup.dwFlags |= subprocess.STARTF_USESHOWWINDOW  # type: ignore[attr-defined,unused-ignore]
    startup.wShowWindow = 0  # SW_HIDE
    process = own(
        subprocess.Popen(
            [PYTHON, CHILD, signals, "0", str(log)],
            creationflags=subprocess.CREATE_NEW_CONSOLE,  # type: ignore[attr-defined,unused-ignore]
            startupinfo=startup,
            stdin=subprocess.DEVNULL,
            env={**os.environ, "WK_READY_FILE": str(ready)},
            text=True,
        )
    )
    deadline = time.monotonic() + 30
    while time.monotonic() < deadline:
        found = lines(ready)
        if found:
            pid = int(found[0].split()[1])
            _hold(pid)
            return pid
        time.sleep(0.05)
    cleanup([process.pid])
    raise AssertionError("the process in its own console did not get ready in time")


def cleanup(pids: Sequence[int]) -> None:
    """Ends whatever is left of a test's processes, each through its Popen or handle, so never one that got its PID."""
    for pid in pids:
        process = _running.pop(pid, None)
        if isinstance(process, subprocess.Popen):
            process.kill()  # nothing, once it has exited
        elif process is not None and sys.platform == "win32":
            with contextlib.suppress(PermissionError):  # it has exited already
                _winapi.TerminateProcess(process, 1)
            _winapi.CloseHandle(process)
