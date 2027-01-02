"""The library (windows_kill.dll, next to this file in _bin/) and the Windows calls around it, through ctypes.

Windows only, and loaded on first use: importing the package loads nothing. The waits, the forced end and
trees are the library's (wk_send_wait, wk_send_tree): it holds each process from before the send, so a PID
reused meanwhile is never signaled. ctypes releases the GIL during each foreign call, so other Python threads
run while a call blocks.
"""

from __future__ import annotations

import contextlib
import ctypes
import functools
import sys
import threading
from collections.abc import Callable
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any

from ._version import LIBRARY_VERSION

# Values from include/windows_kill.h.
WK_OK = 0
WK_ERR_NO_SUCH_PROCESS = 2
SESSION_UNKNOWN = 0xFFFFFFFF  # WK_SESSION_UNKNOWN
_NO_WAIT = 0xFFFFFFFF  # WK_NO_WAIT and WK_NO_FORCE
_MAX_WAIT = 0xFFFFFFFE  # WK_MAX_WAIT
_METHOD_DEFAULT = 0x80000000  # WK_METHOD_DEFAULT
_TREE_DESCENDANTS_ONLY = 0x1
_TREE_END_BATCH_PROMPT = 0x2


# Off Windows, after a forced SIGKILL: wait at least this long for the process to be seen exiting (the
# library does the same on Windows).
FORCE_GRACE_MS = 1000

# OpenProcess ignores a PID's two low bits, so 1233 would open process 1232. The library refuses such a
# PID, wk_process_exists too.
PID_IGNORED_BITS = 3


class _Options(ctypes.Structure):
    _fields_ = [
        ("struct_size", ctypes.c_uint32),
        ("methods", ctypes.c_uint32),
        ("flags", ctypes.c_uint32),
        ("close_end_ms", ctypes.c_uint32),
    ]


class _WaitOptions(ctypes.Structure):
    _fields_ = [
        ("struct_size", ctypes.c_uint32),
        ("wait_ms", ctypes.c_uint32),
        ("force_after_ms", ctypes.c_uint32),
        ("tree_flags", ctypes.c_uint32),
    ]


class _OptionCheck(ctypes.Structure):
    _fields_ = [
        ("struct_size", ctypes.c_uint32),
        ("problem", ctypes.c_uint32),
        ("wait_ms", ctypes.c_uint32),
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


class _ProcessResult(ctypes.Structure):
    _fields_ = [
        ("struct_size", ctypes.c_uint32),
        ("pid", ctypes.c_uint32),
        ("status", ctypes.c_int32),
        ("method_used", ctypes.c_uint32),
        ("win32_error", ctypes.c_uint32),
        ("reason", ctypes.c_int32),
        ("notes", ctypes.c_uint32),
        ("exited", ctypes.c_int32),
        ("forced", ctypes.c_uint32),
        ("skipped", ctypes.c_uint32),
    ]


class _TreeResult(ctypes.Structure):
    _fields_ = [
        ("struct_size", ctypes.c_uint32),
        ("status", ctypes.c_int32),
        ("win32_error", ctypes.c_uint32),
        ("count", ctypes.c_uint32),
        ("unopened", ctypes.c_uint32),
        ("entry_size", ctypes.c_uint32),
        ("ok", ctypes.c_uint32),  # 4.0.0-beta.24
    ]


class _Step(ctypes.Structure):
    _fields_ = [("sig", ctypes.c_int32), ("wait_ms", ctypes.c_uint32)]


class _Match(ctypes.Structure):
    _fields_ = [
        ("struct_size", ctypes.c_uint32),
        ("flags", ctypes.c_uint32),
        ("port", ctypes.c_uint32),
        ("name", ctypes.c_wchar_p),
        ("path", ctypes.c_wchar_p),
        ("directory", ctypes.c_wchar_p),
        ("command_line", ctypes.c_wchar_p),
        ("env_name", ctypes.c_wchar_p),
        ("env_value", ctypes.c_wchar_p),
    ]


class _MethodCheck(ctypes.Structure):
    _fields_ = [("check", ctypes.c_uint32), ("reason", ctypes.c_int32), ("win32_error", ctypes.c_uint32)]


class Explanation(ctypes.Structure):
    """wk_explanation, as the library fills it."""

    _fields_ = [
        ("struct_size", ctypes.c_uint32),
        ("status", ctypes.c_int32),
        ("method", ctypes.c_uint32),
        ("win32_error", ctypes.c_uint32),
        ("reason", ctypes.c_int32),
        ("notes", ctypes.c_uint32),
        ("machine", ctypes.c_uint32),
        ("subsystem", ctypes.c_uint32),
        ("ignores_ctrl_c", ctypes.c_int32),
        ("others_on_console", ctypes.c_int32),
        ("kernel32", _MethodCheck),
        ("helper", _MethodCheck),
        ("window", _MethodCheck),
        ("terminate", _MethodCheck),
    ]


class ProcessDetails(ctypes.Structure):
    """wk_process_details, as the library fills it. Unknown: 0, but elevated and exited -1, session SESSION_UNKNOWN."""

    _fields_ = [
        ("struct_size", ctypes.c_uint32),
        ("machine", ctypes.c_uint32),
        ("subsystem", ctypes.c_uint32),
        ("elevated", ctypes.c_int32),
        ("session", ctypes.c_uint32),
        ("parent_pid", ctypes.c_uint32),
        ("started", ctypes.c_uint64),
        ("exited", ctypes.c_int32),
        ("path_size", ctypes.c_uint32),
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


class TraceEvent(ctypes.Structure):
    """wk_trace_event: one line of the debug trace."""

    _fields_ = [
        ("struct_size", ctypes.c_uint32),
        ("pid", ctypes.c_uint32),
        ("signal", ctypes.c_int32),
        ("method", ctypes.c_uint32),
        ("outcome", ctypes.c_int32),
        ("win32_error", ctypes.c_uint32),
        ("notes", ctypes.c_uint32),
        ("text", ctypes.c_char_p),
    ]


_TRACE_FN = ctypes.CFUNCTYPE(None, ctypes.POINTER(TraceEvent), ctypes.c_void_p)  # wk_trace_fn, __cdecl


@dataclass
class TreeOutcome:
    status: int = WK_OK  # of opening the process and listing its descendants
    win32_error: int = 0
    unopened: int = 0
    entries: list[Outcome] = field(default_factory=list)
    ok: bool = False  # the library's wk_tree_result.ok


@dataclass
class Escalation:
    """What wk_escalate did."""

    status: int = WK_OK
    win32_error: int = 0
    unopened: int = 0
    processes: list[list[tuple[int, Outcome]]] = field(default_factory=list)
    """Per process, the steps run for it: (the step's index, its outcome). Never empty."""


class _Library:
    def __init__(self, dll: ctypes.CDLL) -> None:
        handle = ctypes.c_void_p
        u32 = ctypes.c_uint32
        i32 = ctypes.c_int32

        self.send_wait = dll.wk_send_wait
        self.send_wait.argtypes = [
            u32,
            i32,
            ctypes.POINTER(_Options),
            ctypes.POINTER(_WaitOptions),
            handle,
            ctypes.POINTER(_ProcessResult),
        ]
        self.send_wait.restype = i32
        self.send_wait_handle = dll.wk_send_wait_handle
        self.send_wait_handle.argtypes = [handle, *self.send_wait.argtypes[1:]]
        self.send_wait_handle.restype = i32
        self.send_tree = dll.wk_send_tree
        self.send_tree.argtypes = [
            u32,
            i32,
            ctypes.POINTER(_Options),
            ctypes.POINTER(_WaitOptions),
            handle,
            ctypes.POINTER(ctypes.POINTER(_ProcessResult)),
            ctypes.POINTER(_TreeResult),
        ]
        self.send_tree.restype = i32
        self.send_tree_handle = dll.wk_send_tree_handle
        self.send_tree_handle.argtypes = [handle, *self.send_tree.argtypes[1:]]
        self.send_tree_handle.restype = i32
        self.stop_service = dll.wk_stop_service
        self.stop_service.argtypes = [
            ctypes.c_wchar_p,
            ctypes.POINTER(_Options),
            ctypes.POINTER(_WaitOptions),
            handle,
            ctypes.POINTER(_ProcessResult),
        ]
        self.stop_service.restype = i32
        self.open_matching = dll.wk_open_matching
        self.open_matching.argtypes = [
            ctypes.POINTER(_Match),
            ctypes.POINTER(handle),
            u32,
            ctypes.POINTER(u32),
            ctypes.POINTER(u32),
        ]
        self.open_matching.restype = i32
        self.send_matching = dll.wk_send_matching
        self.send_matching.argtypes = [
            ctypes.POINTER(_Match),
            i32,
            ctypes.POINTER(_Options),
            ctypes.POINTER(_WaitOptions),
            handle,
            ctypes.POINTER(ctypes.POINTER(_ProcessResult)),
            ctypes.POINTER(_TreeResult),
        ]
        self.send_matching.restype = i32
        self.check_not_protected = dll.wk_check_not_protected
        self.check_not_protected.argtypes = [ctypes.POINTER(u32), u32, u32]
        self.check_not_protected.restype = i32
        self.check_options = dll.wk_check_options
        self.check_options.argtypes = [
            i32,
            ctypes.POINTER(_Options),
            ctypes.POINTER(_WaitOptions),
            u32,
            ctypes.POINTER(_OptionCheck),
        ]
        self.check_options.restype = i32
        self.close_handles = dll.wk_close_handles
        self.close_handles.argtypes = [ctypes.POINTER(handle), u32]
        self.close_handles.restype = None
        self.free_results = dll.wk_free_results
        self.free_results.argtypes = [ctypes.POINTER(_ProcessResult)]
        self.free_results.restype = None
        self.cancel_create = dll.wk_cancel_create
        self.cancel_create.argtypes = []
        self.cancel_create.restype = handle
        self.cancel_set = dll.wk_cancel_set
        self.cancel_set.argtypes = [handle]
        self.cancel_set.restype = None
        self.cancel_free = dll.wk_cancel_free
        self.cancel_free.argtypes = [handle]
        self.cancel_free.restype = None
        self.version_string = dll.wk_version_string
        self.version_string.argtypes = []
        self.version_string.restype = ctypes.c_char_p

        self.process_exists = dll.wk_process_exists
        self.process_exists.argtypes = [u32, ctypes.POINTER(_Result)]
        self.process_exists.restype = i32
        self.open_process = dll.wk_open_process
        self.open_process.argtypes = [u32, ctypes.POINTER(handle), ctypes.POINTER(_Result)]
        self.open_process.restype = i32
        self.open_descendants_handle = dll.wk_open_descendants_handle
        self.open_descendants_handle.argtypes = [
            handle,
            ctypes.POINTER(handle),
            u32,
            ctypes.POINTER(u32),
            ctypes.POINTER(u32),
        ]
        self.open_descendants_handle.restype = i32
        self.wait_handles = dll.wk_wait_handles
        self.wait_handles.argtypes = [ctypes.POINTER(handle), u32, u32, handle, ctypes.POINTER(i32)]
        self.wait_handles.restype = i32
        self.escalate = dll.wk_escalate
        self.escalate.argtypes = [
            ctypes.POINTER(handle),
            u32,
            ctypes.POINTER(_Step),
            u32,
            ctypes.POINTER(_Options),
            u32,
            u32,
            handle,
            ctypes.POINTER(ctypes.POINTER(_ProcessResult)),
            ctypes.POINTER(_TreeResult),
        ]
        self.escalate.restype = i32
        self.explain = dll.wk_explain
        self.explain.argtypes = [u32, i32, ctypes.POINTER(_Options), ctypes.POINTER(Explanation)]
        self.explain.restype = i32
        self.get_process_details = dll.wk_get_process_details
        self.get_process_details.argtypes = [handle, ctypes.POINTER(ProcessDetails), ctypes.c_wchar_p, u32]
        self.get_process_details.restype = i32
        self.status_string = dll.wk_status_string
        self.status_string.argtypes = [i32]
        self.status_string.restype = ctypes.c_char_p
        self.reason_string = dll.wk_reason_string
        self.reason_string.argtypes = [i32]
        self.reason_string.restype = ctypes.c_char_p
        self.set_trace = dll.wk_set_trace
        self.set_trace.argtypes = [ctypes.c_void_p, ctypes.c_void_p]  # a _TRACE_FN's address, or None (NULL)
        self.set_trace.restype = None
        self.set_helper_timeout = dll.wk_set_helper_timeout
        self.set_helper_timeout.argtypes = [u32]
        self.set_helper_timeout.restype = i32
        self.status_name = dll.wk_status_name
        self.status_name.argtypes = [i32]
        self.status_name.restype = ctypes.c_char_p
        self.reason_name = dll.wk_reason_name
        self.reason_name.argtypes = [i32]
        self.reason_name.restype = ctypes.c_char_p
        self.signal_name = dll.wk_signal_name
        self.signal_name.argtypes = [i32]
        self.signal_name.restype = ctypes.c_char_p
        self.signal_from_name = dll.wk_signal_from_name
        self.signal_from_name.argtypes = [ctypes.c_char_p]
        self.signal_from_name.restype = i32
        self.method_from_name = dll.wk_method_from_name
        self.method_from_name.argtypes = [ctypes.c_char_p]
        self.method_from_name.restype = u32
        self.exit_code = dll.wk_exit_code
        self.exit_code.argtypes = [i32]
        self.exit_code.restype = i32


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
        dll = ctypes.CDLL(str(path), use_last_error=True)
        # The version first: an older DLL lacks the newer exports, and binding them would fail unexplained.
        version = getattr(dll, "wk_version_string", None)
        raw = None
        if version is not None:
            version.restype = ctypes.c_char_p
            version.argtypes = []
            raw = version()
        found = raw.decode("ascii", "replace") if raw is not None else "unknown"
        if found != LIBRARY_VERSION:
            raise NativeLoadError(
                "ERR_WINDOWS_KILL_LIBRARY_VERSION",
                f"windows-kill: the library is version {found} but the package is {LIBRARY_VERSION}; reinstall it.",
            )
        loaded = _Library(dll)
        _library = loaded
        return loaded


class Cancel:
    """Ends a call's wait at once, from another thread: an async call's task was cancelled. On Windows a
    wk_cancel, which the library waits on beside the process; `flag` is for the waits off Windows."""

    def __init__(self) -> None:
        self.flag = threading.Event()
        self._lock = threading.Lock()
        self.native: int | None = None
        if sys.platform == "win32":
            self.native = library().cancel_create()
            if not self.native:  # a wait nothing could end: fail before anything is sent
                raise ctypes.WinError(ctypes.get_last_error())

    def set(self) -> None:
        with self._lock:
            self.flag.set()
            if self.native:
                library().cancel_set(self.native)

    def unless_set(self, run: Callable[[], bool]) -> bool:
        """run(), unless set() came first: False then. Held under the lock set() takes, so a force never
        starts after a cancel, and a cancel waits for a force under way. Off Windows; the library does this
        for its own forced ends."""
        with self._lock:
            return False if self.flag.is_set() else run()

    def close(self) -> None:
        with self._lock:
            if self.native:
                library().cancel_free(self.native)
                self.native = None


def _options(methods: int, flags: int, close_end_ms: int) -> _Options:
    return _Options(ctypes.sizeof(_Options), methods, flags, close_end_ms)


def _wait_options(wait_ms: int, force_after_ms: int, tree_flags: int = 0) -> _WaitOptions:
    wait = _NO_WAIT if wait_ms < 0 else min(wait_ms, _MAX_WAIT)
    force = _NO_WAIT if force_after_ms < 0 else min(force_after_ms, _MAX_WAIT)
    return _WaitOptions(ctypes.sizeof(_WaitOptions), wait, force, tree_flags)


def _outcome(r: _ProcessResult) -> Outcome:
    return Outcome(
        pid=r.pid,
        status=r.status,
        method=r.method_used,
        win32_error=r.win32_error,
        reason=r.reason,
        notes=r.notes,
        skipped=bool(r.skipped),
        exited=r.exited,
        forced=bool(r.forced),
    )


def send(
    pid: int,
    sig: int,
    methods: int,
    flags: int,
    close_end_ms: int,
    wait_ms: int,
    force_after_ms: int = -1,
    cancel: Cancel | None = None,
    handle: int | None = None,
) -> Outcome:
    """wk_send_wait: one send; with wait_ms >= 0, a wait on a handle held from before the send, and with
    force_after_ms >= 0, SIGKILL to a process still running then (then, if ended, at least 1 s more to see it exit).
    With handle, wk_send_wait_handle through it instead of pid."""
    lib = library()
    opts = _options(methods, flags, close_end_ms)
    wait = _wait_options(wait_ms, force_after_ms)
    result = _ProcessResult(ctypes.sizeof(_ProcessResult))
    native = cancel.native if cancel is not None else None
    send, target = (lib.send_wait, pid) if handle is None else (lib.send_wait_handle, handle)
    send(target, sig, ctypes.byref(opts), ctypes.byref(wait), native, ctypes.byref(result))
    return _outcome(result)


def stop_service(name: str, flags: int, wait_ms: int, force_after_ms: int, cancel: Cancel | None = None) -> Outcome:
    """wk_stop_service: the service's SCM stop; with wait_ms >= 0, a wait for it to stop, and with force_after_ms >= 0,
    its process ended if it hasn't stopped by then."""
    lib = library()
    opts = _options(_METHOD_DEFAULT, flags, 0)
    wait = _wait_options(wait_ms, force_after_ms)
    result = _ProcessResult(ctypes.sizeof(_ProcessResult))
    native = cancel.native if cancel is not None else None
    lib.stop_service(name, ctypes.byref(opts), ctypes.byref(wait), native, ctypes.byref(result))
    return _outcome(result)


def exists(pid: int) -> Outcome:
    """Signal 0, wk_process_exists: whether the process exists, as POSIX kill(pid, 0) tells. Nothing is sent."""
    result = _Result(ctypes.sizeof(_Result))
    library().process_exists(pid, ctypes.byref(result))
    return Outcome(pid=pid, status=result.status, win32_error=result.win32_error, reason=result.reason)


def open_process(pid: int) -> tuple[Outcome, int]:
    """wk_open_process: (as exists; the process, held, or 0 if it couldn't be). close_handle it."""
    result = _Result(ctypes.sizeof(_Result))
    held = ctypes.c_void_p()
    library().open_process(pid, ctypes.byref(held), ctypes.byref(result))
    outcome = Outcome(pid=pid, status=result.status, win32_error=result.win32_error, reason=result.reason)
    return outcome, held.value or 0


def wait_handles(handles: list[int], wait_ms: int, cancel: Cancel | None = None) -> list[bool]:
    """wk_wait_handles: one wait for all these processes to exit, nothing sent; whether each has."""
    exited = (ctypes.c_int32 * len(handles))()
    native = cancel.native if cancel is not None else None
    library().wait_handles((ctypes.c_void_p * len(handles))(*handles), len(handles), wait_ms, native, exited)
    return [e == 1 for e in exited]


def escalate(
    handles: list[int],
    steps: list[tuple[int, int]],
    methods: int,
    flags: int,
    tree: bool,
    tree_flags: int,
    cancel: Cancel | None = None,
) -> Escalation:
    """wk_escalate: each step's signal (sig, wait_ms) to the processes still running, or to their trees, then one wait
    for all of them."""
    lib = library()
    opts = _options(methods, flags, 0)
    native = cancel.native if cancel is not None else None
    entries = ctypes.POINTER(_ProcessResult)()
    result = _TreeResult(ctypes.sizeof(_TreeResult), entry_size=ctypes.sizeof(_ProcessResult))
    try:  # the call inside: an interrupt as it returns must not leak the array it filled in
        lib.escalate(
            (ctypes.c_void_p * len(handles))(*handles),
            len(handles),
            (_Step * len(steps))(*(_Step(sig, wait_ms) for sig, wait_ms in steps)),
            len(steps),
            ctypes.byref(opts),
            1 if tree else 0,  # WK_FOR_TREE, WK_FOR_SEND
            tree_flags,
            native,
            ctypes.byref(entries),
            ctypes.byref(result),
        )
        out = Escalation(status=result.status, win32_error=result.win32_error, unopened=result.unopened)
        for i in range(result.count):
            row = [entries[i * len(steps) + s] for s in range(len(steps))]
            out.processes.append([(s, _outcome(r)) for s, r in enumerate(row) if r.struct_size])  # 0: not run
    finally:
        lib.free_results(entries)
    return out


def process_details(handle: int) -> tuple[int, ProcessDetails, str | None]:
    """wk_get_process_details: (status, what the process behind the handle is, its program's full path; None if
    unknown)."""
    # Unknown from the start: the library writes nothing if it refuses the handle.
    details = ProcessDetails(ctypes.sizeof(ProcessDetails), elevated=-1, session=SESSION_UNKNOWN, exited=-1)
    path = ctypes.create_unicode_buffer(32768)  # enough for any path
    status = library().get_process_details(handle, ctypes.byref(details), path, len(path))
    return status, details, path.value or None


def explain(pid: int, sig: int, methods: int, flags: int, close_end_ms: int) -> Explanation:
    """wk_explain: what wk_send would do with these arguments. Nothing is sent."""
    opts = _options(methods, flags, close_end_ms)
    result = Explanation(ctypes.sizeof(Explanation))
    library().explain(pid, sig, ctypes.byref(opts), ctypes.byref(result))
    return result


def status_text(status: int) -> str:
    """wk_status_string: the library's words for a status, as windows-kill.exe prints them."""
    return bytes(library().status_string(status)).decode("ascii", "replace")


def reason_text(reason: int) -> str:
    """wk_reason_string."""
    return bytes(library().reason_string(reason)).decode("ascii", "replace")


def _names(name_of: Callable[[int], bytes | None], first: int) -> tuple[str | None, ...]:
    """The library's names by value, from `first` up to the first value it doesn't know (it numbers them without a
    gap); None below `first`."""
    names: list[str | None] = [None] * first
    while (name := name_of(len(names))) is not None:
        names.append(name.decode("ascii"))
    return tuple(names)


@functools.cache
def status_names() -> tuple[str | None, ...]:
    """wk_status_name of each status, by value: 'ok', 'invalid-argument', ..."""
    return _names(library().status_name, 0)


@functools.cache
def reason_names() -> tuple[str | None, ...]:
    """wk_reason_name of each reason, by value: None for 0 (none), then 'not-supported', ..."""
    return _names(library().reason_name, 1)


def signal_from_name(text: str) -> int:
    """wk_signal_from_name: the signal windows-kill.exe takes for `text` (INT, sigint, 2), or 0 for none."""
    if "\0" in text:  # C would read only what comes before it
        return 0
    return int(library().signal_from_name(text.encode("utf-8", "replace")))


def signal_name(sig: int) -> str | None:
    """wk_signal_name: 'SIGINT', ...; None for a value that isn't a signal."""
    name = library().signal_name(sig)
    return None if name is None else bytes(name).decode("ascii")


def method_from_name(name: str) -> int:
    """wk_method_from_name: the method's bit, or 0 for a name wk_options doesn't take."""
    if "\0" in name:
        return 0
    return int(library().method_from_name(name.encode("utf-8", "replace")))


def exit_code(status: int) -> int:
    """wk_exit_code: windows-kill.exe's exit code for a status."""
    return int(library().exit_code(status))


def tree(
    pid: int,
    sig: int,
    methods: int,
    flags: int,
    include_root: bool,
    wait_ms: int,
    force_after_ms: int = -1,
    cancel: Cancel | None = None,
    end_batch_prompt: bool = False,
    handle: int | None = None,
) -> TreeOutcome:
    """wk_send_tree: the process's descendants, deepest first, then (include_root) the process, each signaled
    on its own through a handle held from before the sends. Mirrors the CLI's --tree and --descendants-only. With
    handle, wk_send_tree_handle from the root it holds instead of pid."""
    lib = library()
    opts = _options(methods, flags, 0)
    tree_flags = (0 if include_root else _TREE_DESCENDANTS_ONLY) | (_TREE_END_BATCH_PROMPT if end_batch_prompt else 0)
    wait = _wait_options(wait_ms, force_after_ms, tree_flags)
    native = cancel.native if cancel is not None else None
    entries = ctypes.POINTER(_ProcessResult)()
    result = _TreeResult(ctypes.sizeof(_TreeResult), entry_size=ctypes.sizeof(_ProcessResult))
    send, target = (lib.send_tree, pid) if handle is None else (lib.send_tree_handle, handle)
    try:  # the call inside: an interrupt as it returns must not leak the array it filled in
        send(target, sig, ctypes.byref(opts), ctypes.byref(wait), native, ctypes.byref(entries), ctypes.byref(result))
        out = TreeOutcome(
            status=result.status, win32_error=result.win32_error, unopened=result.unopened, ok=result.ok != 0
        )
        if result.status == WK_OK and entries:
            out.entries = [_outcome(entries[i]) for i in range(result.count)]
    finally:
        lib.free_results(entries)
    return out


_MATCH_ALLOW_UNKNOWN_ANCESTORS = 0x1
_MATCH_ALL = 0x2
_MATCH_ALLOW_CRITICAL = 0x4
_BUFFER_TOO_SMALL = 8


def _allow_flags(unknown_ancestors: bool, critical: bool) -> int:
    return (_MATCH_ALLOW_UNKNOWN_ANCESTORS if unknown_ancestors else 0) | (_MATCH_ALLOW_CRITICAL if critical else 0)


def _match(
    name: str | None,
    path: str | None,
    directory: str | None,
    command_line: str | None,
    env_name: str | None,
    env_value: str | None,
    port: int,
    all_matches: bool,
    allow_unknown_ancestors: bool,
    allow_critical: bool = False,
) -> _Match:
    flags = (_MATCH_ALL if all_matches else 0) | _allow_flags(allow_unknown_ancestors, allow_critical)
    return _Match(ctypes.sizeof(_Match), flags, port, name, path, directory, command_line, env_name, env_value)


def open_matching(
    name: str | None,
    path: str | None,
    directory: str | None,
    command_line: str | None,
    env_name: str | None,
    env_value: str | None,
    port: int,
    allow_unknown_ancestors: bool,
    allow_critical: bool,
) -> tuple[int, list[tuple[int, int]], int]:
    """wk_open_matching with WK_MATCH_ALL: (status, [(pid, handle)], unopened). The handles are held; close_handle
    each."""
    lib = library()
    match = _match(
        name, path, directory, command_line, env_name, env_value, port, True, allow_unknown_ancestors, allow_critical
    )
    return _open_all(lambda *slots: lib.open_matching(ctypes.byref(match), *slots))


def open_descendants(root: int) -> tuple[int, list[tuple[int, int]], int]:
    """wk_open_descendants_handle: what open_matching returns, for the descendants of the process `root` holds, deepest
    first."""
    lib = library()
    return _open_all(lambda *slots: lib.open_descendants_handle(root, *slots))


def _open_all(open_some: Callable[..., int]) -> tuple[int, list[tuple[int, int]], int]:
    count, unopened = ctypes.c_uint32(), ctypes.c_uint32()
    capacity = 16
    for attempt in range(5):
        handles = (ctypes.c_void_p * capacity)()
        status = open_some(handles, capacity, ctypes.byref(count), ctypes.byref(unopened))
        if status != _BUFFER_TOO_SMALL or attempt == 4:
            break
        capacity = count.value + 16  # the list may grow meanwhile
    if status != WK_OK:
        return status, [], 0
    if sys.platform != "win32":  # library() has refused already; this tells mypy
        return status, [], 0
    get_pid = ctypes.WinDLL("kernel32").GetProcessId
    get_pid.argtypes, get_pid.restype = [ctypes.c_void_p], ctypes.c_uint32
    return status, [(get_pid(h), h) for h in handles[: count.value] if h], unopened.value


def send_matching(
    name: str | None,
    path: str | None,
    directory: str | None,
    command_line: str | None,
    env_name: str | None,
    env_value: str | None,
    port: int,
    all_matches: bool,
    allow_unknown_ancestors: bool,
    sig: int,
    methods: int,
    flags: int,
    close_end_ms: int,
    wait_ms: int,
    force_after_ms: int = -1,
    cancel: Cancel | None = None,
) -> TreeOutcome:
    """wk_send_matching: the matches, each sent the signal through the handle the search holds. The entries come
    with WK_ERR_SEVERAL_MATCHES too: they say which processes match."""
    lib = library()
    match = _match(name, path, directory, command_line, env_name, env_value, port, all_matches, allow_unknown_ancestors)
    opts = _options(methods, flags, close_end_ms)
    wait = _wait_options(wait_ms, force_after_ms)
    native = cancel.native if cancel is not None else None
    entries = ctypes.POINTER(_ProcessResult)()
    result = _TreeResult(ctypes.sizeof(_TreeResult), entry_size=ctypes.sizeof(_ProcessResult))
    try:  # the call inside: an interrupt as it returns must not leak the array it filled in
        lib.send_matching(
            ctypes.byref(match),
            sig,
            ctypes.byref(opts),
            ctypes.byref(wait),
            native,
            ctypes.byref(entries),
            ctypes.byref(result),
        )
        out = TreeOutcome(
            status=result.status, win32_error=result.win32_error, unopened=result.unopened, ok=result.ok != 0
        )
        if entries:
            out.entries = [_outcome(entries[i]) for i in range(result.count)]
    finally:
        lib.free_results(entries)
    return out


def check_not_protected(pids: list[int], allow_unknown_ancestors: bool, allow_critical: bool) -> int:
    """wk_check_not_protected: WK_OK, or the status a search's rules refuse one of these PIDs with (the command
    line's -)."""
    flags = _allow_flags(allow_unknown_ancestors, allow_critical)
    return int(library().check_not_protected((ctypes.c_uint32 * len(pids))(*pids), len(pids), flags))


def check_options(
    sig: int,
    methods: int,
    flags: int,
    close_end_ms: int,
    wait_ms: int,
    force_after_ms: int,
    tree_flags: int,
    tree: bool,
) -> tuple[int, int]:
    """wk_check_options, for wk_send_tree (tree) or the other sends: (the rule broken, WK_OPTION_OK 0 for none; the
    wait the send would use, -1 for none). wait_ms and force_after_ms -1: none."""
    check = _OptionCheck(ctypes.sizeof(_OptionCheck))
    opts = _options(methods, flags, close_end_ms)
    wait = _wait_options(wait_ms, force_after_ms, tree_flags)
    library().check_options(sig, ctypes.byref(opts), ctypes.byref(wait), 1 if tree else 0, ctypes.byref(check))
    return check.problem, -1 if check.problem or check.wait_ms == _NO_WAIT else check.wait_ms


def close_handle(handle: int) -> None:
    library().close_handles((ctypes.c_void_p * 1)(handle), 1)


@functools.cache
def _duplicate() -> Any:
    """kernel32's DuplicateHandle, its prototype set once. Windows only."""
    if sys.platform != "win32":  # duplicate_handle checks; this tells mypy
        raise OSError("duplicate_handle is supported on Windows only")
    duplicate = ctypes.WinDLL("kernel32", use_last_error=True).DuplicateHandle
    pointer = ctypes.c_void_p
    duplicate.argtypes = [
        pointer,
        pointer,
        pointer,
        ctypes.POINTER(pointer),
        ctypes.c_uint32,
        ctypes.c_int,
        ctypes.c_uint32,
    ]
    duplicate.restype = ctypes.c_int
    return duplicate


def duplicate_handle(handle: int) -> int:
    """A copy of a process handle, with the same rights, for one send to hold: a close() of the original meanwhile
    leaves it open. Closed with close_handle. OSError if Windows refuses (out of handles)."""
    if sys.platform != "win32":  # the caller checks; this tells mypy
        raise OSError("duplicate_handle is supported on Windows only")
    duplicate = _duplicate()
    pointer = ctypes.c_void_p
    current = pointer(-1)  # GetCurrentProcess()'s pseudo-handle
    copy = pointer()
    if not duplicate(current, handle, current, ctypes.byref(copy), 0, 0, 2):  # 2: DUPLICATE_SAME_ACCESS
        raise ctypes.WinError(ctypes.get_last_error())
    return copy.value or 0


_trace: Callable[[TraceEvent], object] | None = None
_trace_lock = threading.Lock()


def _deliver(event: Any, _context: object) -> None:
    """What the library calls, on the thread that sends, with the GIL taken by ctypes. Nothing may leave it: the
    library is in the middle of a send."""
    callback = _trace
    if callback is not None:
        with contextlib.suppress(Exception):  # dropped, as set_trace says; the send goes on
            callback(event.contents)


# One for the life of the process, never freed: a send already under way may still call it after set_trace(None).
_on_trace = _TRACE_FN(_deliver)
_on_trace_address = ctypes.cast(_on_trace, ctypes.c_void_p).value


def set_helper_timeout(ms: int) -> None:
    """wk_set_helper_timeout, with ms in its range."""
    library().set_helper_timeout(ms)


def set_trace(callback: Callable[[TraceEvent], object] | None) -> None:
    """wk_set_trace: the debug trace's lines to callback, or (None) to stderr again."""
    global _trace
    lib = library()
    with _trace_lock:  # the two together, or two calls at once could leave them apart
        _trace = callback
        lib.set_trace(_on_trace_address if callback is not None else None, None)
