"""The library (windows_kill.dll, next to this file in _bin/) and the Windows calls around it, through ctypes.

Windows only, and loaded on first use: importing the package loads nothing. It mirrors the Node.js add-on
(bindings/node/addon/addon.cpp): a send with a wait holds the process from before the send, and a tree is
signaled through handles held from before the first send, so a PID reused meanwhile is never signaled.
ctypes releases the GIL during each foreign call, so other Python threads run while a call blocks.
"""

from __future__ import annotations

import ctypes
import sys
import threading
from collections.abc import Callable
from dataclasses import dataclass, field
from pathlib import Path

from ._version import LIBRARY_VERSION

# wk_status values (include/windows_kill.h).
WK_OK = 0
WK_ERR_INVALID_ARGUMENT = 1
WK_ERR_NO_SUCH_PROCESS = 2
WK_ERR_PERMISSION = 3
WK_ERR_SYSTEM = 6
WK_REQUESTED = 7
WK_ERR_BUFFER_TOO_SMALL = 8

WK_SIGINT = 2
WK_SIGBREAK = 1
WK_SIGKILL = 9
_WK_METHOD_TERMINATE = 0x20
_WK_FLAG_DEBUG_TRACE = 0x01
_WK_FLAG_ALLOW_TERMINATE = 0x08

_PROCESS_TERMINATE = 0x0001

_PROCESS_QUERY_LIMITED_INFORMATION = 0x1000
_SYNCHRONIZE = 0x00100000
_WAIT_OBJECT_0 = 0
_WAIT_OBJECT_1 = 1
_WAIT_TIMEOUT = 0x102
_INFINITE = 0xFFFFFFFF
_ERROR_ACCESS_DENIED = 5
_ERROR_INVALID_PARAMETER = 87
_ERROR_NOT_ENOUGH_MEMORY = 8
_MAX_PATH = 260

# TerminateProcess returns before the process has ended: after a force, wait at least this long for it.
FORCE_GRACE_MS = 1000

# OpenProcess ignores a PID's two low bits, so 1233 would open process 1232. The library refuses such a
# PID; this module opens processes by PID itself and hands the handles on, so it refuses them too.
PID_IGNORED_BITS = 3


class _Options(ctypes.Structure):
    _fields_ = [
        ("struct_size", ctypes.c_uint32),
        ("methods", ctypes.c_uint32),
        ("flags", ctypes.c_uint32),
        ("close_end_ms", ctypes.c_uint32),
    ]


class _Result(ctypes.Structure):
    _fields_ = [
        ("struct_size", ctypes.c_uint32),
        ("status", ctypes.c_int32),
        ("method_used", ctypes.c_uint32),
        ("win32_error", ctypes.c_uint32),
        ("reason", ctypes.c_int32),
        ("notes", ctypes.c_uint32),
    ]


@dataclass
class Outcome:
    """One process's outcome, as the library reports it, plus whether it exited during the wait."""

    pid: int
    status: int = WK_OK
    method: int = 0
    win32_error: int = 0
    reason: int = 0
    notes: int = 0
    skipped: bool = False
    exited: int = -1  # -1: not waited for; 0: still running after the wait; 1: exited
    forced: bool = False  # still running at force_after_ms, and SIGKILL succeeded


@dataclass
class TreeOutcome:
    status: int = WK_OK  # of opening the process and listing its descendants
    win32_error: int = 0
    unopened: int = 0
    entries: list[Outcome] = field(default_factory=list)


class _Library:
    def __init__(self, dll: ctypes.CDLL, kernel32: ctypes.CDLL) -> None:
        handle = ctypes.c_void_p
        u32 = ctypes.c_uint32
        i32 = ctypes.c_int32

        self.send = dll.wk_send
        self.send.argtypes = [u32, i32, ctypes.POINTER(_Options), ctypes.POINTER(_Result)]
        self.send.restype = i32
        self.send_handle = dll.wk_send_handle
        self.send_handle.argtypes = [handle, i32, ctypes.POINTER(_Options), ctypes.POINTER(_Result)]
        self.send_handle.restype = i32
        self.open_descendants_handle = dll.wk_open_descendants_handle
        self.open_descendants_handle.argtypes = [
            handle,
            ctypes.POINTER(handle),
            u32,
            ctypes.POINTER(u32),
            ctypes.POINTER(u32),
        ]
        self.open_descendants_handle.restype = i32
        self.close_handles = dll.wk_close_handles
        self.close_handles.argtypes = [ctypes.POINTER(handle), u32]
        self.close_handles.restype = None
        self.version_string = dll.wk_version_string
        self.version_string.argtypes = []
        self.version_string.restype = ctypes.c_char_p

        self.OpenProcess = kernel32.OpenProcess
        self.OpenProcess.argtypes = [u32, ctypes.c_int, u32]
        self.OpenProcess.restype = handle
        self.CloseHandle = kernel32.CloseHandle
        self.CloseHandle.argtypes = [handle]
        self.CloseHandle.restype = ctypes.c_int
        self.WaitForSingleObject = kernel32.WaitForSingleObject
        self.WaitForSingleObject.argtypes = [handle, u32]
        self.WaitForSingleObject.restype = u32
        self.GetProcessId = kernel32.GetProcessId
        self.GetProcessId.argtypes = [handle]
        self.GetProcessId.restype = u32
        self.GetTickCount64 = kernel32.GetTickCount64
        self.GetTickCount64.argtypes = []
        self.GetTickCount64.restype = ctypes.c_uint64
        self.QueryFullProcessImageNameW = kernel32.QueryFullProcessImageNameW
        self.QueryFullProcessImageNameW.argtypes = [handle, u32, ctypes.c_wchar_p, ctypes.POINTER(u32)]
        self.QueryFullProcessImageNameW.restype = ctypes.c_int
        self.WaitForMultipleObjects = kernel32.WaitForMultipleObjects
        self.WaitForMultipleObjects.argtypes = [u32, ctypes.POINTER(handle), ctypes.c_int, u32]
        self.WaitForMultipleObjects.restype = u32
        self.CreateEventW = kernel32.CreateEventW
        self.CreateEventW.argtypes = [ctypes.c_void_p, ctypes.c_int, ctypes.c_int, ctypes.c_wchar_p]
        self.CreateEventW.restype = handle
        self.SetEvent = kernel32.SetEvent
        self.SetEvent.argtypes = [handle]
        self.SetEvent.restype = ctypes.c_int


_lock = threading.Lock()
_library: _Library | None = None


class NativeLoadError(OSError):
    """The DLL is missing or doesn't match this package. Carries `code` as WindowsKillError does."""

    def __init__(self, code: str, message: str) -> None:
        super().__init__(message)
        self.code = code


def bin_dir() -> Path:
    return Path(__file__).resolve().parent / "_bin"


def library() -> _Library:
    """The library, loaded on first use. Windows only."""
    global _library
    with _lock:
        if _library is not None:
            return _library
        if sys.platform != "win32":
            raise NativeLoadError("ENOTSUP", "windows-kill's library is for Windows only")
        path = bin_dir() / "windows_kill.dll"
        if not path.is_file():
            raise NativeLoadError(
                "ERR_WINDOWS_KILL_NO_LIBRARY",
                f"windows-kill has no library for this platform (looked for {path}). Wheels exist for "
                "Windows x64, x86 (win32) and ARM64; this install has none of them.",
            )
        dll = ctypes.CDLL(str(path))
        kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
        loaded = _Library(dll, kernel32)
        raw = loaded.version_string()
        found = raw.decode("ascii", "replace") if raw is not None else "unknown"
        if found != LIBRARY_VERSION:
            raise NativeLoadError(
                "ERR_WINDOWS_KILL_LIBRARY_VERSION",
                f"windows-kill: the library is version {found} but the package is {LIBRARY_VERSION}; reinstall it.",
            )
        _library = loaded
        return loaded


def _wait_ms(ms: int) -> int:
    return _INFINITE - 1 if ms >= _INFINITE else ms


class Cancel:
    """Ends a call's wait at once, from another thread: an async call's task was cancelled. `flag` is for
    waits off Windows; on Windows a manual-reset event is waited on beside the process."""

    def __init__(self) -> None:
        self.flag = threading.Event()
        self._lock = threading.Lock()
        self.event: int | None = library().CreateEventW(None, 1, 0, None) if sys.platform == "win32" else None
        if sys.platform == "win32" and not self.event:  # a wait nothing could end: fail before anything is sent
            raise ctypes.WinError(ctypes.get_last_error())

    def set(self) -> None:
        with self._lock:
            self.flag.set()
            if self.event:
                library().SetEvent(self.event)

    def unless_set(self, run: Callable[[], bool]) -> bool:
        """run(), unless set() came first: False then. Held under the lock set() takes, so a force never
        starts after a cancel, and a cancel waits for a force under way."""
        with self._lock:
            return False if self.flag.is_set() else run()

    def close(self) -> None:
        with self._lock:
            if self.event:
                library().CloseHandle(self.event)
                self.event = None


def _wait_for(lib: _Library, process: int, cancel: Cancel | None, ms: int) -> str:
    """Waits up to ms for the process to exit: 'exited', 'timeout' or 'cancelled'."""
    if cancel is None or not cancel.event:
        exited = lib.WaitForSingleObject(process, _wait_ms(ms)) == _WAIT_OBJECT_0
        return "exited" if exited else "timeout"
    handles = (ctypes.c_void_p * 2)(process, cancel.event)
    r = lib.WaitForMultipleObjects(2, handles, 0, _wait_ms(ms))
    return "exited" if r == _WAIT_OBJECT_0 else "cancelled" if r == _WAIT_OBJECT_1 else "timeout"


def _force(lib: _Library, process: int, flags: int, cancel: Cancel | None) -> bool:
    """SIGKILL (TerminateProcess) through the held handle, with the request's trace flag; never once cancelled."""

    def run() -> bool:
        opts = _options(_WK_METHOD_TERMINATE, (flags & _WK_FLAG_DEBUG_TRACE) | _WK_FLAG_ALLOW_TERMINATE, 0)
        result = _Result(ctypes.sizeof(_Result))
        status = lib.send_handle(process, WK_SIGKILL, ctypes.byref(opts), ctypes.byref(result))
        return status in (WK_OK, WK_REQUESTED)

    return cancel.unless_set(run) if cancel is not None else run()


def _left_until(lib: _Library, deadline: int) -> int:
    now: int = lib.GetTickCount64()
    return max(0, deadline - now)


def _status_for_open_error(error: int) -> int:
    if error == _ERROR_INVALID_PARAMETER:
        return WK_ERR_NO_SUCH_PROCESS
    if error == _ERROR_ACCESS_DENIED:
        return WK_ERR_PERMISSION
    return WK_ERR_SYSTEM


def _options(methods: int, flags: int, close_end_ms: int) -> _Options:
    return _Options(ctypes.sizeof(_Options), methods, flags, close_end_ms)


def _fill(out: Outcome, result: _Result) -> None:
    out.status = result.status
    out.method = result.method_used
    out.win32_error = result.win32_error
    out.reason = result.reason
    out.notes = result.notes


def _last_error() -> int:
    if sys.platform == "win32":
        return ctypes.get_last_error()
    return 0


def _open(lib: _Library, pid: int, to_force: bool = False) -> tuple[int | None, int]:
    """OpenProcess for waiting: (handle, 0), or (None, the Windows error). To force it, with PROCESS_TERMINATE
    too, so the SIGKILL goes to this same process; one that refuses that right is held without it."""
    access = _PROCESS_QUERY_LIMITED_INFORMATION | _SYNCHRONIZE
    if to_force:
        handle: int | None = lib.OpenProcess(access | _PROCESS_TERMINATE, 0, pid)
        if handle:
            return handle, 0
        error = _last_error()
        if error != _ERROR_ACCESS_DENIED:
            return None, error
    handle = lib.OpenProcess(access, 0, pid)
    if not handle:
        return None, _last_error()
    return handle, 0


def send(
    pid: int,
    sig: int,
    methods: int,
    flags: int,
    close_end_ms: int,
    wait_ms: int,
    force_after_ms: int = -1,
    cancel: Cancel | None = None,
) -> Outcome:
    """One send; with wait_ms >= 0, waits on a handle held from before the send. With force_after_ms >= 0, a
    process still running by then is sent SIGKILL through that handle, then waited for (at least
    FORCE_GRACE_MS, past wait_ms if need be)."""
    lib = library()
    out = Outcome(pid=pid)
    result = _Result(ctypes.sizeof(_Result))
    opts = _options(methods, flags, close_end_ms)
    if wait_ms < 0:
        lib.send(pid, sig, ctypes.byref(opts), ctypes.byref(result))
        _fill(out, result)
        return out
    if pid & PID_IGNORED_BITS:
        out.status = WK_ERR_INVALID_ARGUMENT
        return out
    held, error = _open(lib, pid, force_after_ms >= 0)
    if held is None:
        out.status = _status_for_open_error(error)
        out.win32_error = error
        return out
    try:
        lib.send_handle(held, sig, ctypes.byref(opts), ctypes.byref(result))
        _fill(out, result)
        if out.status in (WK_OK, WK_REQUESTED):
            deadline = lib.GetTickCount64() + wait_ms
            if force_after_ms >= 0:
                first = _wait_for(lib, held, cancel, force_after_ms)
                if first != "timeout":
                    out.exited = 1 if first == "exited" else 0
                    return out
                out.forced = _force(lib, held, flags, cancel)
            left = _left_until(lib, deadline)
            waited = _wait_for(lib, held, cancel, max(left, FORCE_GRACE_MS) if out.forced else left)
            out.exited = 1 if waited == "exited" else 0
    finally:
        lib.CloseHandle(held)
    return out


def exists(pid: int) -> Outcome:
    """Signal 0: whether the process exists, as POSIX kill(pid, 0) tells. Nothing is sent."""
    lib = library()
    out = Outcome(pid=pid)
    held, error = _open(lib, pid)
    if held is None:
        out.status = _status_for_open_error(error)
        out.win32_error = error
        return out
    try:
        if lib.WaitForSingleObject(held, 0) == _WAIT_OBJECT_0:
            out.status = WK_ERR_NO_SUCH_PROCESS
    finally:
        lib.CloseHandle(held)
    return out


def _is_cmd_with_children(lib: _Library, process: int) -> bool:
    """A cmd.exe with child processes: sent Ctrl+C or Ctrl+Break while it runs a batch file, it asks
    "Terminate batch job (Y/N)?" once the child exits and waits for an answer. The CLI's --tree rule."""
    buffer = ctypes.create_unicode_buffer(_MAX_PATH)
    size = ctypes.c_uint32(_MAX_PATH)
    if not lib.QueryFullProcessImageNameW(process, 0, buffer, ctypes.byref(size)):
        return False
    name = buffer.value.replace("/", "\\").rsplit("\\", 1)[-1]
    if name.lower() != "cmd.exe":
        return False
    children = ctypes.c_uint32(0)
    unopened = ctypes.c_uint32(0)
    status = lib.open_descendants_handle(process, None, 0, ctypes.byref(children), ctypes.byref(unopened))
    return status == WK_OK and (children.value != 0 or unopened.value != 0)


def tree(
    pid: int,
    sig: int,
    methods: int,
    flags: int,
    include_root: bool,
    wait_ms: int,
    force_after_ms: int = -1,
    cancel: Cancel | None = None,
) -> TreeOutcome:
    """The process's descendants, deepest first, then (include_root) the process, each signaled on its own
    through a handle held from before the sends. Mirrors the CLI's --tree and --children."""
    lib = library()
    out = TreeOutcome()
    if pid & PID_IGNORED_BITS:
        out.status = WK_ERR_INVALID_ARGUMENT
        return out
    target, error = _open(lib, pid, force_after_ms >= 0)
    if target is None:
        out.status = _status_for_open_error(error)
        out.win32_error = error
        return out

    handles: list[int] = []
    root_held = True
    try:
        count = ctypes.c_uint32(0)
        unopened = ctypes.c_uint32(0)
        status = WK_ERR_BUFFER_TOO_SMALL
        capacity = 64
        array = (ctypes.c_void_p * 0)()
        for _ in range(5):
            if status != WK_ERR_BUFFER_TOO_SMALL:
                break
            array = (ctypes.c_void_p * capacity)()
            status = lib.open_descendants_handle(target, array, capacity, ctypes.byref(count), ctypes.byref(unopened))
            capacity = count.value + 16
        out.unopened = unopened.value
        if status != WK_OK:
            out.status = status
            return out
        handles = [h for h in array[: count.value] if h]
        if include_root:
            handles.append(target)
            root_held = False  # closed with the rest

        # Decided before anything is sent: once its children have exited, a cmd.exe has none left to tell by.
        skip = [sig in (WK_SIGINT, WK_SIGBREAK) and _is_cmd_with_children(lib, h) for h in handles]
        opts = _options(methods, flags, 0)
        waited: list[int] = []  # entries to wait for: signaled or skipped
        for i, handle in enumerate(handles):
            entry = Outcome(pid=lib.GetProcessId(handle))
            out.entries.append(entry)
            if skip[i]:
                entry.skipped = True
                waited.append(i)
                continue
            result = _Result(ctypes.sizeof(_Result))
            lib.send_handle(handle, sig, ctypes.byref(opts), ctypes.byref(result))
            _fill(entry, result)
            if entry.status in (WK_OK, WK_REQUESTED):
                waited.append(i)

        if wait_ms >= 0:
            # Two passes, so a process that outlives its wait (a skipped cmd.exe still running its batch file,
            # or one that couldn't be forced) can't hold up the others: first force every process still running
            # at the one force deadline, then wait for them all by the one overall deadline.
            started = lib.GetTickCount64()
            deadline = started + wait_ms
            if force_after_ms >= 0:
                forced_any = False
                for i in waited:
                    entry = out.entries[i]
                    if entry.skipped:
                        continue  # never forced: it ends when its children do
                    first = _wait_for(lib, handles[i], cancel, _left_until(lib, started + force_after_ms))
                    if first == "cancelled":
                        return out
                    if first == "timeout":
                        entry.forced = _force(lib, handles[i], flags, cancel)
                        forced_any = forced_any or entry.forced
                if forced_any:  # one grace for all of them, from when the last one was forced
                    deadline = max(deadline, lib.GetTickCount64() + FORCE_GRACE_MS)
            for i in waited:
                waited_for = _wait_for(lib, handles[i], cancel, _left_until(lib, deadline))
                out.entries[i].exited = 1 if waited_for == "exited" else 0
                if waited_for == "cancelled":
                    break
        return out
    finally:
        if handles:
            array_out = (ctypes.c_void_p * len(handles))(*handles)
            lib.close_handles(array_out, len(handles))
        if root_held:
            lib.CloseHandle(target)


def is_windows() -> bool:
    return sys.platform == "win32"
