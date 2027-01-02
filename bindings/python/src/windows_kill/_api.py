"""The public API: kill, kill_tree, their async forms, the results and WindowsKillError.

Mirrors the npm package (bindings/node/src/kill.ts) in Python naming: the same signals, options,
statuses, reasons and error codes, with `wait` in seconds.
"""

from __future__ import annotations

import asyncio
import contextlib
import errno as _errno
import logging
import math
import os
import select
import signal as _signal
import subprocess
import sys
import threading
import time
from collections.abc import Callable, Sequence
from dataclasses import dataclass, replace
from typing import Any, Literal, Protocol, TypeVar, Union, get_args, runtime_checkable

from . import _native

__all__ = [
    "KillCheck",
    "KillExplanation",
    "KillMethod",
    "KillMethodCheck",
    "KillReason",
    "KillResult",
    "KillSignal",
    "KillStatus",
    "KillTarget",
    "KillTreeEntry",
    "KillTreeListStatus",
    "KillTreeResult",
    "MatchedProcess",
    "TraceEvent",
    "TraceOutcome",
    "WindowsKillError",
    "WindowsKillErrorCode",
    "WindowsSignal",
    "exists",
    "explain",
    "find",
    "kill",
    "kill_async",
    "kill_matching",
    "kill_tree",
    "kill_tree_async",
    "set_helper_timeout",
    "set_trace",
]

WindowsSignal = Literal["SIGINT", "SIGBREAK", "SIGTERM", "SIGKILL", "SIGCLOSE", "SIGSHUTDOWN"]
"""The signals windows-kill sends on Windows."""

KillSignal = Union[str, int]
"""A signal name ('SIGINT', ...), a signal.Signals member, or a number (2, 21, 15, 9; 0 checks the process
exists). Off Windows, any signal os.kill takes."""

KillMethod = Literal["kernel32", "helper", "window", "terminate"]
"""A delivery method on Windows."""

KillStatus = Literal[
    "ok",
    "requested",
    "invalid-argument",
    "no-such-process",
    "permission",
    "not-attached",
    "method-unavailable",
    "system",
    "protected-match",
    "ancestors-unknown",
    "several-matches",
]
"""'protected-match' and 'ancestors-unknown': a search that was refused (see find), or for 'protected-match' also a
send or a tree refused for a critical system process (see kill's allow_critical; since 4.0.0b27); 'several-matches':
an entry of kill_matching's when several match without all=True, nothing sent. Added in 4.0.0b24."""
KillTreeListStatus = Literal[
    "ok",
    "no-such-process",
    "permission",
    "invalid-argument",
    "system",
    "protected-match",
    "ancestors-unknown",
    "several-matches",
]
"""Of listing a process and its descendants, or of kill_matching's search: 'ok' (found; KillTreeResult.ok is the
outcome), or why nothing was sent."""

KillReason = Literal[
    "not-supported",
    "flag-required",
    "helper-missing",
    "shared-console",
    "no-window",
    "helper-mismatch",
    "others-on-console",
    "routine-mismatch",
    "other-session",
]

TraceOutcome = Literal["delivered", "not-attempted", "failed", "requested", "unknown"]
"""What a traced attempt came to: 'delivered' (sent, or this attempt ended the process), 'not-attempted' (the
method doesn't apply here, or lacks what it needs), 'failed' (tried, and nothing was sent, or it didn't end the
process), 'requested' (asked for; the target may still refuse) or 'unknown' (a helper's outcome is unknown: it may
have been sent)."""

KillCheck = Literal["not-tried", "passed", "unsure", "refused"]
"""What explain says of one method: 'not-tried' (not enabled for this send, or the process couldn't be opened),
'passed' (nothing seen would stop it), 'unsure' (the same, but only the attempt tells whether it works), or
'refused' (it would not send: reason or win32_error says why)."""

WindowsKillErrorCode = Literal[
    "ESRCH",  # no such process
    "EPERM",  # not allowed to signal it (an elevated process, say)
    "EINVAL",  # a PID Windows never gives out, or a signal this platform doesn't take
    "ETIMEDOUT",  # still running after `wait` (or after close_ends_process)
    "ENOTSUP",  # not on this platform (kill_tree off Windows, ...)
    "ERR_WINDOWS_KILL_NOT_ATTACHED",  # the target has no console this can reach
    "ERR_WINDOWS_KILL_NO_METHOD",  # no delivery method could send it; see error.reason
    "ERR_WINDOWS_KILL_SYSTEM",  # an unexpected Windows error; see error.win32_error
    "ERR_WINDOWS_KILL_PROTECTED_MATCH",  # a critical system process, or a search matched this process, PID 0 or 4...
    "ERR_WINDOWS_KILL_ANCESTORS_UNKNOWN",  # a search can't tell who started this process (Git Bash)
    "ERR_WINDOWS_KILL_SEVERAL_MATCHES",  # several processes match, without all=True
]


@runtime_checkable
class _HasPid(Protocol):
    @property
    def pid(self) -> int | None: ...


KillTarget = Union[int, _HasPid]
"""A process ID, or anything with a `pid`: subprocess.Popen, asyncio.subprocess.Process."""


@dataclass(frozen=True, slots=True, kw_only=True)
class KillResult:
    ok: bool
    """The signal was delivered, or (requested) the request was posted."""
    requested: bool
    """SIGTERM: the close request was posted, and the program may still refuse it."""
    pid: int
    signal: str | int
    """As given."""
    method: KillMethod | Literal["os.kill"] | None
    """How it was delivered: a Windows method, 'os.kill' (off Windows), or None."""
    status: KillStatus
    reason: KillReason | None
    """Why no method could deliver it (status 'method-unavailable')."""
    win32_error: int
    """The Windows error of the failing step, 0 if none."""
    others_may_have_received: bool
    """Helper method: a process joined the target's console during the send and may have received it too."""
    process_not_ended: bool
    """SIGCLOSE with close_ends_process: the process was still running afterwards and could not be ended."""
    ctrl_c_ignored: bool
    """SIGINT sent, but the process ignores Ctrl+C (started in a new process group, or it turned Ctrl+C off), so
    nothing happens: SIGBREAK reaches it. False when that couldn't be read (added in 4.0.0b11)."""
    sent_break: bool
    """break_if_ctrl_c_ignored: the process ignores Ctrl+C, so SIGBREAK was sent instead (added in 4.0.0b12)."""
    gui_program: bool
    """A console signal went to a GUI program: its own Ctrl handler ran if it set one up; if not, Windows ended it at
    once (exit code 0xC000013A), with no chance to save. SIGTERM asks it to close instead (added in 4.0.0b16)."""
    exited: bool | None
    """With wait: whether the process exited in time; None without wait."""
    forced: bool
    """With force_after: it was still running then, and SIGKILL was sent."""


@dataclass(frozen=True, slots=True, kw_only=True)
class KillTreeEntry(KillResult):
    """One process of a tree. pid is 0 in an entry for no process: a forced end couldn't look for children started
    later, so some may still be running (status 'system', added in 4.0.0b22)."""

    skipped: bool
    """Not signaled: a cmd.exe with child processes, for SIGINT and SIGBREAK. Running a batch file, it would
    ask "Terminate batch job (Y/N)?" and wait; left alone, it goes on when its children exit. It still asks if
    a child of it ends by Ctrl+C: with end_batch_prompt it is then ended, and forced is True (added in
    4.0.0b14)."""


@dataclass(frozen=True, slots=True, kw_only=True)
class KillTreeResult:
    ok: bool
    """The outcome: every process was signaled (or skipped, or had exited), and with wait, every one exited."""
    list_status: KillTreeListStatus
    """Of listing the process and its descendants, not the outcome: 'ok' when they were found, even if some
    couldn't be signaled (check ok). Otherwise why nothing was sent; processes is then empty."""
    pid: int
    signal: str | int
    unopened: int
    """Descendants this process can't open (an elevated process, say): not signaled."""
    win32_error: int = 0
    """The Windows error behind list_status, 0 if none. With 'protected-match', 0 is a critical process (or, in a
    search, one it never picks); any other is why Windows couldn't say whether one is. Added in 4.0.0b27."""
    processes: tuple[KillTreeEntry, ...]
    """Deepest first, then the process itself (unless descendants_only), then children a forced end found later."""


@dataclass(frozen=True, slots=True, kw_only=True)
class KillMethodCheck:
    """One method's check in a KillExplanation."""

    check: KillCheck
    reason: KillReason | None
    """'refused': why, unless win32_error says it."""
    win32_error: int
    """'refused': the Windows error, such as 5 (access denied); 0 if none."""


@dataclass(frozen=True, slots=True, kw_only=True)
class KillExplanation:
    """What kill() would do with the same arguments, as the library's wk_explain tells; nothing was sent. ok means
    only that nothing seen would stop the send: look at the check of `method`, which is 'unsure' when only the attempt
    can tell. No promise: the process can change before a send (added in 4.0.0b22)."""

    ok: bool
    """Nothing seen would stop the send (status 'ok' or 'requested')."""
    requested: bool
    """SIGTERM: the close request would be posted, and the program may still refuse it."""
    pid: int
    signal: str | int
    """As given."""
    method: KillMethod | None
    """The method that would go first; None if none would."""
    status: KillStatus
    """The status the send would give: an error is one it is known to give."""
    reason: KillReason | None
    win32_error: int
    ctrl_c_ignored: bool
    """SIGINT would be delivered, but the process ignores Ctrl+C, so nothing would happen."""
    sent_break: bool
    """break_if_ctrl_c_ignored: SIGBREAK would go instead of SIGINT."""
    gui_program: bool
    """A console signal would go to a GUI program (see KillResult.gui_program)."""
    machine: int
    """What the process runs: IMAGE_FILE_MACHINE_AMD64 (0x8664), _I386 (0x14C), _ARM64 (0xAA64), ...; 0: unknown."""
    subsystem: int
    """2: a GUI program; 3: a console program; 0: unknown."""
    ignores_ctrl_c: bool | None
    """Whether the process ignores Ctrl+C, whatever the signal; None: unknown."""
    others_on_console: bool | None
    """None: not checked (always so in this version)."""
    kernel32: KillMethodCheck
    """The methods' checks, in the order they would be tried."""
    helper: KillMethodCheck
    window: KillMethodCheck
    terminate: KillMethodCheck


_ERRNOS: dict[str, int] = {
    "ESRCH": _errno.ESRCH,
    "EPERM": _errno.EPERM,
    "EINVAL": _errno.EINVAL,
    "ETIMEDOUT": _errno.ETIMEDOUT,
    "ENOTSUP": getattr(_errno, "ENOTSUP", _errno.ENOSYS),
}


class WindowsKillError(OSError):
    """A failed kill. `code` is a WindowsKillErrorCode; `errno` is set for the POSIX ones.

    Raised as a subclass that is also ProcessLookupError (ESRCH), PermissionError (EPERM) or TimeoutError
    (ETIMEDOUT), so code written for os.kill's errors keeps working.
    """

    code: WindowsKillErrorCode
    pid: int | None
    result: KillResult | KillTreeResult | StopServiceResult | None
    reason: KillReason | None
    win32_error: int

    def __init__(
        self,
        code: WindowsKillErrorCode,
        message: str,
        pid: int | None = None,
        result: KillResult | KillTreeResult | StopServiceResult | None = None,
    ) -> None:
        super().__init__(message)
        self.errno = _ERRNOS.get(code)
        self.strerror = message
        self.code = code
        self.pid = pid
        self.result = result
        self.reason = result.reason if isinstance(result, KillResult) else None
        self.win32_error = result.win32_error if result is not None else 0

    def __str__(self) -> str:
        return self.strerror or ""

    def __reduce__(self) -> tuple[object, ...]:
        return (_rebuild_error, (self.code, self.strerror, self.pid, self.result))


class _NoSuchProcessError(WindowsKillError, ProcessLookupError):
    pass


class _PermissionError(WindowsKillError, PermissionError):
    pass


class _TimeoutError(WindowsKillError, TimeoutError):
    pass


_ERROR_CLASSES: dict[str, type[WindowsKillError]] = {
    "ESRCH": _NoSuchProcessError,
    "EPERM": _PermissionError,
    "ETIMEDOUT": _TimeoutError,
}


def _error(
    code: WindowsKillErrorCode,
    message: str,
    pid: int | None = None,
    result: KillResult | KillTreeResult | StopServiceResult | None = None,
) -> WindowsKillError:
    return _ERROR_CLASSES.get(code, WindowsKillError)(code, message, pid, result)


def _rebuild_error(
    code: WindowsKillErrorCode,
    message: str,
    pid: int | None,
    result: KillResult | KillTreeResult | StopServiceResult | None,
) -> WindowsKillError:
    return _error(code, message, pid, result)


@dataclass(frozen=True, slots=True, kw_only=True)
class TraceEvent:
    """One line of the debug trace (trace=True), as set_trace's callback gets it: an attempt with one method, a
    forced end, a cmd.exe ended at its question, or a service stop. The library's wk_trace_event (added in
    4.0.0b22)."""

    pid: int
    """The process this attempt was for: in a tree, that entry's; for a service, its process, or 0 if it has none."""
    signal: WindowsSignal | None
    """What this attempt was to send; None for a service stop, which sends none."""
    method: KillMethod | Literal["service"] | None
    """A forced end is 'terminate', a service stop 'service'."""
    outcome: TraceOutcome
    win32_error: int
    """The attempt's own Windows error, 0 if none is known."""
    others_may_have_received: bool
    """As in KillResult, for this attempt alone."""
    process_not_ended: bool
    """As in KillResult, for this attempt alone."""
    text: str
    """The line stderr would get, without its end. For people to read: its words can change in any release."""


# ---- Arguments ----------------------------------------------------------------------------------------

_IS_WINDOWS = sys.platform == "win32"

# The library's numbers (WK_SIG*).
_SIGNAL_NUMBERS: dict[str, int] = {
    "SIGBREAK": 21,
    "SIGINT": 2,
    "SIGCLOSE": 0x101,
    "SIGSHUTDOWN": 0x102,
    "SIGKILL": 9,
    "SIGTERM": 15,
}
# The numbers a caller may pass: the library's, which are Node's on Windows and, for SIGINT, SIGBREAK and SIGTERM,
# Python's signal module's. SIGCLOSE and SIGSHUTDOWN have none.
_NUMBER_NAMES: dict[int, str] = {2: "SIGINT", 9: "SIGKILL", 15: "SIGTERM", 21: "SIGBREAK"}
# signal.CTRL_C_EVENT and CTRL_BREAK_EVENT, as os.kill takes them on Windows.
_CTRL_EVENT_NAMES: dict[str, str] = {"CTRL_C_EVENT": "SIGINT", "CTRL_BREAK_EVENT": "SIGBREAK"}

_METHOD_BITS: dict[str, int] = {"helper": 0x01, "kernel32": 0x02, "window": 0x10, "terminate": 0x20}
_BIT_METHODS: dict[int, KillMethod] = {bit: name for name, bit in _METHOD_BITS.items()}  # type: ignore[misc]
_METHOD_DEFAULT = 0x80000000
_METHOD_SERVICE = 0x40  # results only, so not in _METHOD_BITS
_FLAG_TRACE = 0x01
_FLAG_ALLOW_TERMINATE = 0x08
_FLAG_ALLOW_CONSOLE_WIDE = 0x10
_FLAG_ALLOW_END_SESSION = 0x20
_FLAG_ALLOW_THREAD_QUIT = 0x100
_FLAG_ALLOW_CRITICAL = 0x200
_FLAG_BREAK_IF_CTRL_C_IGNORED = 0x40
_FLAG_CTRL_C_EXIT_CODE = 0x80
_NOTE_OTHERS_MAY_HAVE_RECEIVED = 0x01
_NOTE_PROCESS_NOT_ENDED = 0x02
_NOTE_CTRL_C_IGNORED = 0x04
_NOTE_SENT_BREAK = 0x08
_NOTE_GUI_PROGRAM = 0x10
_MAX_WAIT_MS = 0xFFFFFFFE
_MAX_CLOSE_END_MS = 3_600_000

# The names come from the library (wk_status_name, wk_reason_name). A status this package's KillStatus lacks is
# "system": 8 and 9 never reach a result (see tests/vectors/result-names.json), and newer statuses are only errors.
_KILL_STATUSES: frozenset[str] = frozenset(get_args(KillStatus))
_KILL_REASONS: frozenset[str] = frozenset(get_args(KillReason))
_ERROR_CODES: dict[str, WindowsKillErrorCode | None] = {
    "ok": None,
    "requested": None,
    "invalid-argument": "EINVAL",
    "no-such-process": "ESRCH",
    "permission": "EPERM",
    "not-attached": "ERR_WINDOWS_KILL_NOT_ATTACHED",
    "method-unavailable": "ERR_WINDOWS_KILL_NO_METHOD",
    "system": "ERR_WINDOWS_KILL_SYSTEM",
    "protected-match": "ERR_WINDOWS_KILL_PROTECTED_MATCH",
    "ancestors-unknown": "ERR_WINDOWS_KILL_ANCESTORS_UNKNOWN",
    "several-matches": "ERR_WINDOWS_KILL_SEVERAL_MATCHES",
}


def _has_exited(target: object) -> bool:
    """A Popen (or asyncio Process) whose returncode is set has exited: its PID may be another process's
    by now. Nothing is signaled then. The caller's object is only read: poll() is never called."""
    if isinstance(target, int):
        return False
    return getattr(target, "returncode", None) is not None


def _pid_of(target: object) -> int:
    if isinstance(target, bool):
        raise TypeError("The target must be a PID or an object with a pid, not a bool")
    pid = target if isinstance(target, int) else getattr(target, "pid", None)
    if isinstance(pid, bool) or not isinstance(pid, int):
        if isinstance(target, int) or not hasattr(target, "pid"):
            raise TypeError("The target must be a PID (int) or an object with a pid")
        raise TypeError("The target has no pid (a process that failed to start?)")
    # Windows PIDs are 32-bit unsigned; os.kill() elsewhere takes a 32-bit signed one.
    if pid <= 0 or pid > (0xFFFFFFFF if _IS_WINDOWS else 0x7FFFFFFF):
        raise ValueError(f"The pid must be a positive integer. Received {pid}")
    return pid


def _check_signal(sig: object) -> str | int:
    """The signal as given: a name or a number. A signal.Signals member counts as its name."""
    if isinstance(sig, _signal.Signals):
        return _CTRL_EVENT_NAMES.get(sig.name, sig.name)
    if isinstance(sig, bool):
        raise TypeError("The signal must be a name or a number, not a bool")
    if isinstance(sig, int):
        if sig < 0:
            raise ValueError(f"The signal must be a non-negative integer. Received {sig}")
        return sig
    if not isinstance(sig, str):
        raise TypeError("The signal must be a name (str) or a number (int)")
    return sig


def _check_ms(name: str, seconds: object, max_ms: int, *, min_ms: int = 0) -> int:
    """Seconds as whole milliseconds, rounded up."""
    if isinstance(seconds, bool) or not isinstance(seconds, (int, float)):
        raise TypeError(f"The {name} option must be a number of seconds")
    if seconds == math.inf and max_ms == _MAX_WAIT_MS:
        return _MAX_WAIT_MS
    if math.isnan(seconds) or seconds < 0:
        raise ValueError(f"The {name} option must be a number of seconds from 0. Received {seconds}")
    # Checked before rounding too: a time near the float maximum is infinite in milliseconds, which ceil can't take.
    in_range = seconds * 1000 <= max_ms + 1
    ms = math.ceil(round(seconds * 1000, 6)) if in_range else 0  # 2.007 s is 2007 ms, not 2008
    if seconds > 0:
        ms = max(ms, 1)  # rounding never turns a positive time into 0
    if not in_range or ms < min_ms or ms > max_ms:
        raise ValueError(
            f"The {name} option must be from {min_ms / 1000} to {max_ms / 1000} seconds. Received {seconds}"
        )
    return ms


def _check_bool(name: str, value: object) -> bool:
    if not isinstance(value, bool):
        raise TypeError(f"The {name} option must be a bool")
    return value


@dataclass
class _Request:
    pid: int
    signal: str | int  # as given, for the result
    wk_signal: int | None  # the library's number; None when it has none, or os.kill sends it
    methods: int
    flags: int
    close_end_ms: int
    wait_ms: int  # -1: no wait
    force_after_ms: int  # -1: never forced
    include_root: bool
    end_batch_prompt: bool
    exists_check: bool  # signal 0 on Windows
    unsupported: bool  # a signal this platform doesn't send, or a PID Windows never gives out


def _prepare(
    target: object,
    sig: object,
    *,
    wait: object,
    force_after: object = None,
    methods: object,
    trace: object,
    allow_console_wide: object = False,
    allow_end_session: object = False,
    allow_thread_quit: object = False,
    allow_critical: object = False,
    break_if_ctrl_c_ignored: object = False,
    ctrl_c_exit_code: object = False,
    close_ends_process: object = None,
    descendants_only: object = False,
    end_batch_prompt: object = False,
    tree: bool,
) -> _Request:
    pid = _pid_of(target)
    given = _check_signal(sig)
    wait_ms = -1 if wait is None else _check_ms("wait", wait, _MAX_WAIT_MS)
    force_ms = -1 if force_after is None else _check_ms("force_after", force_after, _MAX_WAIT_MS)
    if force_ms >= 0:
        if given in ("SIGKILL", 9, 0):
            raise ValueError("force_after does not apply to SIGKILL or signal 0")
        if wait is None:
            wait_ms = min(force_ms + 5000, _MAX_WAIT_MS)
        elif wait_ms < force_ms:
            raise ValueError("The wait option must not be less than force_after")
    if given == 0 and wait_ms >= 0:
        raise ValueError("wait does not apply to signal 0")
    request = _Request(
        pid=pid,
        signal=given,
        wk_signal=None,
        methods=_METHOD_DEFAULT,
        flags=0,
        close_end_ms=0,
        wait_ms=wait_ms,
        force_after_ms=force_ms,
        include_root=not _check_bool("descendants_only", descendants_only),
        end_batch_prompt=_check_bool("end_batch_prompt", end_batch_prompt),
        exists_check=False,
        unsupported=False,
    )
    if not tree and (not request.include_root or request.end_batch_prompt):
        raise ValueError("descendants_only and end_batch_prompt are for kill_tree only")
    if _check_bool("trace", trace):
        request.flags |= _FLAG_TRACE
    if _check_bool("allow_console_wide", allow_console_wide):
        if tree:
            raise ValueError(
                "kill_tree signals each process alone: allow_console_wide would signal a console's processes twice"
            )
        request.flags |= _FLAG_ALLOW_CONSOLE_WIDE
    if _check_bool("allow_end_session", allow_end_session):
        request.flags |= _FLAG_ALLOW_END_SESSION
    if _check_bool("allow_thread_quit", allow_thread_quit):
        request.flags |= _FLAG_ALLOW_THREAD_QUIT
    if _check_bool("allow_critical", allow_critical):
        request.flags |= _FLAG_ALLOW_CRITICAL
    if _check_bool("break_if_ctrl_c_ignored", break_if_ctrl_c_ignored):
        request.flags |= _FLAG_BREAK_IF_CTRL_C_IGNORED
    if _check_bool("ctrl_c_exit_code", ctrl_c_exit_code):
        request.flags |= _FLAG_CTRL_C_EXIT_CODE
    if methods is not None:
        if isinstance(methods, str) or not isinstance(methods, Sequence) or len(methods) == 0:
            raise ValueError("The methods option must be a non-empty sequence of method names")
        request.methods = 0
        for method in methods:
            bit = _METHOD_BITS.get(method) if isinstance(method, str) else None
            if bit is None:
                raise ValueError(f"Unknown method {method!r}; the methods are {', '.join(_METHOD_BITS)}")
            request.methods |= bit

    # The library's number for the signal, for a tree on every platform: trees are Windows only. Else off Windows,
    # os.kill sends it.
    by_library = _IS_WINDOWS or tree
    name = (_NUMBER_NAMES.get(given) if by_library else None) if isinstance(given, int) else given
    wk_signal = _SIGNAL_NUMBERS.get(name) if name is not None else None
    request.wk_signal = wk_signal if by_library else None
    # SIGKILL terminates, as os.kill does; naming it is the opt-in the library's flag stands for.
    if wk_signal == _SIGNAL_NUMBERS["SIGKILL"]:
        request.flags |= _FLAG_ALLOW_TERMINATE
    if close_ends_process is not None and close_ends_process is not False:
        if tree:
            raise ValueError("kill_tree does not take close_ends_process")
        if wk_signal != _SIGNAL_NUMBERS["SIGCLOSE"]:
            raise ValueError("close_ends_process applies to SIGCLOSE only")
        request.close_end_ms = (
            5000
            if close_ends_process is True
            else _check_ms("close_ends_process", close_ends_process, _MAX_CLOSE_END_MS, min_ms=1)
        )
    if given == 0:
        if tree:
            raise ValueError("kill_tree does not take signal 0")
        request.exists_check = _IS_WINDOWS
        # OpenProcess ignores a PID's two low bits: it would answer for pid & ~3.
        request.unsupported = _IS_WINDOWS and pid & _native.PID_IGNORED_BITS != 0
    elif by_library:
        request.unsupported = wk_signal is None
    else:
        # A number is the system's to judge, and Linux looks for the process first.
        request.unsupported = isinstance(given, str) and given not in _signal.Signals.__members__
    return request


# ---- Results ------------------------------------------------------------------------------------------


def _status_name(status: int) -> KillStatus:
    names = _native.status_names()
    name = names[status] if 0 <= status < len(names) else None
    return name if name in _KILL_STATUSES else "system"  # type: ignore[return-value]


def _from_native(request: _Request, o: _native.Outcome) -> KillResult:
    status = _status_name(o.status)
    return KillResult(
        ok=status in ("ok", "requested"),
        requested=status == "requested",
        pid=o.pid or request.pid,
        signal=request.signal,
        method=_BIT_METHODS.get(o.method),
        status=status,
        reason=_reason_name(o.reason),
        win32_error=o.win32_error,
        others_may_have_received=o.notes & _NOTE_OTHERS_MAY_HAVE_RECEIVED != 0,
        process_not_ended=o.notes & _NOTE_PROCESS_NOT_ENDED != 0,
        ctrl_c_ignored=o.notes & _NOTE_CTRL_C_IGNORED != 0,
        sent_break=o.notes & _NOTE_SENT_BREAK != 0,
        gui_program=o.notes & _NOTE_GUI_PROGRAM != 0,
        exited=None if o.exited < 0 else o.exited == 1,
        forced=o.forced,
    )


def _tree_status(status: KillStatus) -> KillTreeListStatus:
    if status in (
        "ok",
        "no-such-process",
        "permission",
        "invalid-argument",
        "protected-match",
        "ancestors-unknown",
        "several-matches",
    ):
        return status
    return "system"


def _entry(request: _Request, o: _native.Outcome) -> KillTreeEntry:
    r = _from_native(request, o)
    return KillTreeEntry(
        ok=r.ok,
        requested=r.requested,
        pid=o.pid,  # the library's own, 0 too: that entry is no process, least of all the root
        signal=r.signal,
        method=r.method,
        status=r.status,
        reason=r.reason,
        win32_error=r.win32_error,
        others_may_have_received=r.others_may_have_received,
        process_not_ended=r.process_not_ended,
        ctrl_c_ignored=r.ctrl_c_ignored,
        sent_break=r.sent_break,
        gui_program=r.gui_program,
        exited=r.exited,
        forced=r.forced,
        skipped=o.skipped,
    )


def _from_native_tree(request: _Request, t: _native.TreeOutcome) -> KillTreeResult:
    listed = _tree_status(_status_name(t.status))
    processes = tuple(_entry(request, e) for e in t.entries)
    return KillTreeResult(
        ok=t.ok,
        list_status=listed,
        pid=request.pid,
        signal=request.signal,
        unopened=t.unopened,
        win32_error=t.win32_error,
        processes=processes,
    )


def _plain_result(request: _Request, status: KillStatus, method: Literal["os.kill"] | None) -> KillResult:
    return KillResult(
        ok=status == "ok",
        requested=False,
        pid=request.pid,
        signal=request.signal,
        method=method if status == "ok" else None,
        status=status,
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


def _via_os_kill(request: _Request, pidfd: int | None = None) -> KillResult:
    """os.kill(), as a KillResult (off Windows), or through a pidfd when there is one."""
    number = request.signal if isinstance(request.signal, int) else _signal.Signals[request.signal].value
    try:
        _signal_off_windows(request.pid, number, pidfd)
    except ProcessLookupError:
        return _plain_result(request, "no-such-process", None)
    except PermissionError:
        return _plain_result(request, "permission", None)
    except (OSError, ValueError, OverflowError):
        return _plain_result(request, "invalid-argument", None)
    return _plain_result(request, "ok", "os.kill")


def _not_windows_signal(sig: str | int) -> bool:
    return _IS_WINDOWS and isinstance(sig, str) and sig not in _SIGNAL_NUMBERS


def _describe(result: KillResult) -> str:
    if result.pid == 0:
        return f"can't look for children started later, so some may still be running (win32 error {result.win32_error})"
    if result.status == "no-such-process":
        return f"no process {result.pid}"
    if result.status == "permission":
        return f"not allowed to signal process {result.pid}"
    if result.status == "invalid-argument":
        if _IS_WINDOWS and result.pid & _native.PID_IGNORED_BITS:
            return f"{result.pid} is not a PID Windows gives out"
        if _not_windows_signal(result.signal):
            return (
                f"signal {result.signal} is not supported on Windows; use SIGINT, SIGBREAK, SIGTERM, "
                "SIGKILL, SIGCLOSE or SIGSHUTDOWN"
            )
        return f"invalid argument (signal {result.signal}, pid {result.pid})"
    if result.status == "not-attached":
        return f"process {result.pid} has no console this can reach"
    if result.status == "method-unavailable":
        why = (
            "unknown reason"
            if result.reason is None
            else _native.reason_text(_native.reason_names().index(result.reason))
        )
        return f"no delivery method succeeded for process {result.pid}: {why}"
    if result.status == "protected-match":
        unread = f", or that can't be read (win32 error {result.win32_error})" if result.win32_error else ""
        return f"process {result.pid} is critical to Windows{unread}; allow_critical signals it all the same"
    return f"process {result.pid}: {result.status} (win32 error {result.win32_error})"


def _error_for(result: KillResult) -> WindowsKillError | None:
    """The error kill() raises for this result, or None when it succeeded."""
    if not result.ok:
        code = _ERROR_CODES[result.status] or "ERR_WINDOWS_KILL_SYSTEM"
        return _error(code, f"kill {code}: {_describe(result)}", result.pid, result)
    if result.process_not_ended and not result.exited:  # it may still have exited within the wait
        return _error(
            "ETIMEDOUT",
            f"kill ETIMEDOUT: process {result.pid} was still running after "
            f"close_ends_process and could not be ended (win32 error {result.win32_error})",
            result.pid,
            result,
        )
    if result.exited is False:
        return _error(
            "ETIMEDOUT", f"kill ETIMEDOUT: process {result.pid} is still running after the wait", result.pid, result
        )
    return None


def _tree_error_for(result: KillTreeResult, include_root: bool) -> WindowsKillError | None:
    if result.ok:
        return None
    listed = result.list_status
    if listed != "ok":
        code = _ERROR_CODES[listed] or "ERR_WINDOWS_KILL_SYSTEM"
        if listed == "no-such-process":
            text = (
                f"no process {result.pid}"
                if include_root
                else f"process {result.pid} has no child processes, or doesn't exist"
            )
        elif listed == "invalid-argument":
            text = (
                f"{result.pid} is not a PID Windows gives out"
                if _IS_WINDOWS and result.pid & _native.PID_IGNORED_BITS
                else f"signal {result.signal} is not supported on Windows; use SIGINT, SIGBREAK, SIGTERM, "
                "SIGKILL, SIGCLOSE or SIGSHUTDOWN"
            )
        elif listed == "protected-match":
            unread = f", or that can't be read (win32 error {result.win32_error})" if result.win32_error else ""
            text = (
                f"a process of the tree of {result.pid} is critical to Windows{unread}; allow_critical signals it all "
                "the same"
            )
        else:
            text = f"can't list the child processes of {result.pid}"
        return _error(code, f"kill {code}: {text}; nothing sent", result.pid, result)
    failed = next((p for p in result.processes if not p.ok and not p.skipped and p.status != "no-such-process"), None)
    if failed is not None:
        code = _ERROR_CODES[failed.status] or "ERR_WINDOWS_KILL_SYSTEM"
        return _error(code, f"kill {code}: {_describe(failed)}", result.pid, result)
    if result.unopened:
        return _error(
            "EPERM",
            f"kill EPERM: {result.unopened} child process(es) of {result.pid} can't be "
            "opened by this process and were not signaled",
            result.pid,
            result,
        )
    return _error(
        "ETIMEDOUT",
        f"kill ETIMEDOUT: processes of the tree of {result.pid} are still running after the wait",
        result.pid,
        result,
    )


# ---- Waiting off Windows ------------------------------------------------------------------------------


def _is_running(pid: int) -> bool:
    try:
        os.kill(pid, 0)
    except PermissionError:
        return True
    except OSError:
        return False
    # A zombie (exited, not yet reaped by its parent) still answers kill(pid, 0). Linux shows it in /proc.
    try:
        with open(f"/proc/{pid}/stat", encoding="ascii", errors="replace") as stat:
            return stat.read().rpartition(")")[2].split()[0] != "Z"
    except (OSError, IndexError):
        return True


def _wait_kqueue(pid: int, ms: float) -> bool | None:
    """macOS: whether the process exited within ms, from kqueue's exit event, which comes when
    it exits, before its parent reaps it. None elsewhere."""
    if sys.platform != "darwin":
        return None
    queue = select.kqueue()
    try:
        change = select.kevent(
            pid,
            filter=select.KQ_FILTER_PROC,
            flags=select.KQ_EV_ADD | select.KQ_EV_ONESHOT,
            fflags=select.KQ_NOTE_EXIT,
        )
        try:
            events = queue.control([change], 1, ms / 1000)
        except ProcessLookupError:
            return True  # gone, or a zombie: exited
        if events and events[0].flags & select.KQ_EV_ERROR:
            if events[0].data == _errno.ESRCH:
                return True
            raise OSError(events[0].data, os.strerror(events[0].data))
        return bool(events)
    finally:
        queue.close()


def _open_pidfd(target: object, pid: int) -> int | None:
    """Linux: a pidfd for the process, opened before the signal, so the signal, the wait and a forced SIGKILL
    all reach this process, never one given its PID later. None elsewhere, for a Popen (which guards its own
    PID), and on a kernel without pidfds. Raises ProcessLookupError when there is no such process."""
    if sys.platform != "linux" or isinstance(target, subprocess.Popen):
        return None
    pidfd_open = getattr(os, "pidfd_open", None)  # missing from a Python built without it
    if pidfd_open is None:
        return None
    try:
        fd: int = pidfd_open(pid)
    except ProcessLookupError:
        raise
    except OSError:  # no pidfds here (Linux before 5.3), or not allowed: by PID, as before
        return None
    return fd


def _signal_off_windows(pid: int, number: int, pidfd: int | None) -> None:
    if pidfd is not None and sys.platform == "linux":
        _signal.pidfd_send_signal(pidfd, number)
    else:
        os.kill(pid, number)


def _exited_within(target: object, pid: int, ms: float, pidfd: int | None = None) -> bool:
    """Whether the process exited within ms. A subprocess.Popen is waited for with its own wait(), a pidfd by
    polling it: it becomes readable when the process exits."""
    if pidfd is not None and sys.platform == "linux":
        poller = select.poll()
        poller.register(pidfd, select.POLLIN)
        deadline = time.monotonic() + ms / 1000
        while True:  # poll() takes at most INT_MAX ms; wait=math.inf is longer
            left_ms = max(0, math.ceil((deadline - time.monotonic()) * 1000))
            if poller.poll(min(left_ms, 0x7FFFFFFF)):
                return True
            if left_ms <= 0x7FFFFFFF:
                return False
    wait = getattr(target, "wait", None)
    if callable(wait) and hasattr(target, "poll"):
        try:
            wait(timeout=ms / 1000)
        except subprocess.TimeoutExpired:
            return False
        return True
    # A zombie (exited, not yet reaped by its parent) still answers kill(pid, 0): macOS has no /proc to tell
    # it apart, but kqueue's exit event comes on exit.
    exited = _wait_kqueue(pid, ms)
    if exited is not None:
        return exited
    deadline = time.monotonic() + ms / 1000
    while True:
        if not _is_running(pid):
            return True
        left = deadline - time.monotonic()
        if left <= 0:
            return False
        time.sleep(min(0.025, left))


def _wait_off_windows(
    target: object, pid: int, ms: int, cancel: _native.Cancel | None, pidfd: int | None = None
) -> str:
    """Waits up to ms for the process to exit: 'exited', 'timeout' or 'cancelled'. With a cancel, in steps of
    50 ms, checking it between them."""
    deadline = time.monotonic() + ms / 1000
    while True:
        if cancel is not None and cancel.flag.is_set():
            return "cancelled"
        left = max(0.0, deadline - time.monotonic())
        step = left if cancel is None else min(left, 0.05)
        if _exited_within(target, pid, step * 1000, pidfd):
            return "exited"
        if step >= left:
            return "timeout"


def _force_off_windows(target: object, pid: int, pidfd: int | None, cancel: _native.Cancel | None) -> bool:
    """SIGKILL, never once cancelled. A subprocess.Popen gets what its own send_signal gives: nothing once it
    has been reaped (when its PID may be another process's), barring another thread reaping it at the same
    moment. A pidfd reaches only its process. A bare PID on macOS can't be guarded."""

    def run() -> bool:
        if sys.platform == "win32":
            return False
        try:
            if isinstance(target, subprocess.Popen):
                # As send_signal() does, but telling an exited child (nothing sent) from a forced one.
                if target.poll() is not None:
                    return False
                os.kill(target.pid, _signal.SIGKILL)
            else:
                _signal_off_windows(pid, _signal.SIGKILL, pidfd)
        except OSError:
            return False
        return True

    return cancel.unless_set(run) if cancel is not None else run()


def _finish_off_windows(
    target: object, request: _Request, result: KillResult, cancel: _native.Cancel | None, pidfd: int | None
) -> KillResult:
    """The wait after os.kill(), and with force_after, SIGKILL to a process still running then."""
    forced = False
    if request.force_after_ms >= 0:
        first = _wait_off_windows(target, request.pid, request.force_after_ms, cancel, pidfd)
        if first != "timeout":
            return replace(result, exited=first == "exited")
        forced = _force_off_windows(target, request.pid, pidfd, cancel)
        left = request.wait_ms - request.force_after_ms
        left = max(left, _native.FORCE_GRACE_MS) if forced else left
        waited = _wait_off_windows(target, request.pid, left, cancel, pidfd)
    else:
        waited = _wait_off_windows(target, request.pid, request.wait_ms, cancel, pidfd)
    return replace(result, exited=waited == "exited", forced=forced)


def _not_on_this_platform(what: str, pid: int) -> WindowsKillError:
    return _error("ENOTSUP", f"kill ENOTSUP: {what} on {sys.platform}", pid)


# ---- The API ------------------------------------------------------------------------------------------


def _send(
    target: object, request: _Request, cancel: _native.Cancel | None = None, copy: MatchedProcess | None = None
) -> KillResult:
    """copy: _copy_of(target), made by the caller before it hands this to another thread; closed here. Else made
    here (Python's windows-kill command, by PID)."""
    with copy or contextlib.nullcontext():
        if request.unsupported:  # wrong arguments first, then the process: the library's order
            return _plain_result(request, "invalid-argument", None)
        if _has_exited(target):
            return _plain_result(request, "no-such-process", None)
        if request.exists_check:
            return _from_native(request, _native.exists(request.pid))
        if request.wk_signal is None:
            try:
                pidfd = _open_pidfd(target, request.pid) if request.wait_ms >= 0 else None
            except ProcessLookupError:
                return _plain_result(request, "no-such-process", None)
            try:
                result = _via_os_kill(request, pidfd)
                if result.ok and request.wait_ms >= 0:
                    result = _finish_off_windows(target, request, result, cancel, pidfd)
            finally:
                if pidfd is not None:
                    os.close(pidfd)
            return result
        copy = copy or _copy_of(target, request)
        try:
            outcome = _native.send(
                request.pid,
                request.wk_signal,
                request.methods,
                request.flags,
                request.close_end_ms,
                request.wait_ms,
                request.force_after_ms,
                cancel,
                copy._handle if copy else None,
            )
        finally:
            if copy is not None:
                copy.close()
        return _from_native(request, outcome)


_log = logging.getLogger("windows_kill")


def _log_result(name: str, result: KillResult) -> None:
    _log.debug(
        "%s pid %d signal %s: %s, method %s, win32 error %d, exited %s, forced %s",
        name,
        result.pid,
        result.signal,
        result.status,
        result.method,
        result.win32_error,
        result.exited,
        result.forced,
    )


def _finish(result: KillResult, reject: bool) -> KillResult:
    if _log.isEnabledFor(logging.DEBUG):
        _log_result("kill", result)
    error = _error_for(result) if reject else None
    if error is not None:
        raise error
    return result


def _interruptible(
    run: Callable[[_native.Cancel | None], _T], waits: bool, unused: Callable[[], object] | None = None
) -> _T:
    """run(cancel), where Ctrl+C can end its wait. On Windows the wait is one native call, during which Python
    can't raise KeyboardInterrupt: so it runs on a worker thread while this one waits in short slices, and an
    exception here (Ctrl+C) sets cancel, which ends the wait at once (nothing is forced after it), then goes on.
    Without a wait, or off Windows (where the wait is Python's own), run(None) here. unused() if run never runs
    (Ctrl+C before it began): it frees what was made for run."""
    if not (_IS_WINDOWS and waits):
        return run(None)
    try:
        cancel = _native.Cancel()
    except BaseException:
        if unused is not None:
            unused()
        raise
    outcome: list[Any] = []
    done = threading.Event()
    started = threading.Event()
    aborted = False

    def worker() -> None:
        started.wait()  # start() returned: from here the worker owns the cancel
        if aborted:
            return
        try:
            if not cancel.flag.is_set():  # Ctrl+C came before it began: nothing is sent
                outcome.append((run(cancel), None))
            elif unused is not None:
                unused()
        except BaseException as caught:  # noqa: BLE001 - re-raised in the calling thread
            outcome.append((None, caught))
        finally:
            # The worker frees the cancel, after the native call: an interrupted join() can make a running
            # thread look finished (CPython before 3.13), so this thread never decides that.
            cancel.close()
            done.set()

    try:
        threading.Thread(target=worker, name="windows-kill", daemon=False).start()
        started.set()
        while not done.wait(0.1):
            pass
    except BaseException:
        if not started.is_set():  # interrupted before the handoff: the worker, if it began, returns at once
            aborted = True
            started.set()
            cancel.close()
            if unused is not None:
                unused()
            raise
        cancel.set()
        started.set()  # again: Ctrl+C inside the first set() can come before it woke the worker
        done.wait()
        raise
    value, error = outcome[0]
    if error is not None:
        raise error
    return value  # type: ignore[no-any-return]


def kill(
    target: KillTarget,
    signal: KillSignal = "SIGTERM",
    *,
    wait: float | None = None,
    force_after: float | None = None,
    reject: bool = True,
    allow_console_wide: bool = False,
    close_ends_process: float | bool | None = None,
    methods: Sequence[KillMethod] | None = None,
    trace: bool = False,
    allow_end_session: bool = False,
    allow_thread_quit: bool = False,
    allow_critical: bool = False,
    break_if_ctrl_c_ignored: bool = False,
    ctrl_c_exit_code: bool = False,
) -> KillResult:
    """Sends a signal, like os.kill(). Returns the result when it was delivered (or, for SIGTERM, requested),
    and with `wait` (seconds), once the process exited. Raises a WindowsKillError otherwise, unless reject is
    False: then it returns the result either way (check result.ok). Blocks until done: see kill_async.

    With `force_after` (seconds), a process still running that long after the signal is sent SIGKILL, then
    waited for (at least 1 s more if it was ended); result.forced tells. Only once the signal was delivered.
    On Windows the SIGKILL goes through the handle held from before the signal, so never to
    another process given the PID.
    `wait` then defaults to force_after + 5 and can't be less than it. With ctrl_c_exit_code, SIGKILL and
    force_after end the process with exit code 0xC000013A (STATUS_CONTROL_C_EXIT, as Ctrl+C does) instead
    of 1, so its parent sees it as interrupted (added in 4.0.0b14).

    A critical system process (csrss, wininit, services: its end crashes Windows), or one whose criticality can't be
    read, is refused with ERR_WINDOWS_KILL_PROTECTED_MATCH for any signal unless allow_critical (Windows; added in
    4.0.0b27)."""
    reject = _check_bool("reject", reject)
    request = _prepare(
        target,
        signal,
        wait=wait,
        force_after=force_after,
        methods=methods,
        trace=trace,
        allow_end_session=allow_end_session,
        allow_thread_quit=allow_thread_quit,
        allow_critical=allow_critical,
        break_if_ctrl_c_ignored=break_if_ctrl_c_ignored,
        ctrl_c_exit_code=ctrl_c_exit_code,
        allow_console_wide=allow_console_wide,
        close_ends_process=close_ends_process,
        tree=False,
    )
    copy = _copy_of(target, request)  # here: with a wait the send runs on a worker thread, after a close() could come
    result = _interruptible(
        lambda cancel: _send(target, request, cancel, copy), request.wait_ms >= 0, None if copy is None else copy.close
    )
    return _finish(result, reject)


def exists(target: KillTarget) -> bool:
    """Whether the process exists, as POSIX kill(pid, 0) tells; nothing is sent. kill(target, 0) as a bool:
    True also for a process this account may not open (another user's, or an elevated one). Raises a
    WindowsKillError for a PID Windows never gives out (either of its two low bits set) or an open that failed
    otherwise. The answer can be out of date at once: the process may exit. Off Windows, os.kill(pid, 0).
    Added in 4.0.0b22.

    Not os.kill(pid, 0) on Windows: signal.CTRL_C_EVENT is 0 there, so that sends Ctrl+C to every process on
    the caller's console. Here 0 is the check, and signal.CTRL_C_EVENT passed as the enum member is SIGINT."""
    result = kill(target, 0, reject=False)
    if result.status in ("ok", "permission"):
        return True
    if result.status == "no-such-process":
        return False
    raise _error_for(result) or _error("ERR_WINDOWS_KILL_SYSTEM", "kill: no answer", result.pid, result)


# ---- Searches -----------------------------------------------------------------------------------------


class MatchedProcess:
    """A process find() found, held open: while it is, its PID can't go to another process, so kill(),
    kill_tree() and explain() given it reach the process that was found. kill() and kill_tree() send through the
    handle (since 4.0.0b25), which a call under way keeps holding until it ends, even if close() is called
    meanwhile. close() it, or use it in a with block, when done; pid is None from then on. Added in 4.0.0b24."""

    __slots__ = ("_handle", "_lock", "_pid")

    def __init__(self, pid: int, handle: int) -> None:
        self._pid = pid
        self._handle = handle
        self._lock = threading.Lock()

    @property
    def pid(self) -> int | None:
        return self._pid if self._handle else None

    def _copy(self) -> MatchedProcess:
        """A copy, with a handle of its own, for one send to hold and close: a close() of this one meanwhile leaves
        the process held. Under the lock, so the handle copied is never one close() has just closed."""
        with self._lock:
            if not self._handle:
                raise TypeError("The target has no pid (a process that failed to start?)")
            return MatchedProcess(self._pid, _native.duplicate_handle(self._handle))

    def close(self) -> None:
        with self._lock:
            handle, self._handle = self._handle, 0
        if handle:
            _native.close_handle(handle)

    def __enter__(self) -> MatchedProcess:
        return self

    def __exit__(self, *_: object) -> None:
        self.close()

    def __del__(self) -> None:
        with contextlib.suppress(Exception):
            self.close()

    def __repr__(self) -> str:
        return f"MatchedProcess(pid={self.pid})"


def _copy_of(target: object, request: _Request) -> MatchedProcess | None:
    """A copy of a MatchedProcess for one send (see MatchedProcess._copy); None for any other target, and for a
    request that sends nothing through it (signal 0, a signal Windows doesn't have), so those never fail on it."""
    sends = _IS_WINDOWS and request.wk_signal is not None and not request.exists_check
    return target._copy() if sends and isinstance(target, MatchedProcess) else None


def _check_search(
    name: str | None,
    path: str | None,
    directory: str | None,
    command_line: str | None,
    port: int | None,
    env_name: str | None = None,
    env_value: str | None = None,
) -> int:
    """The port to pass (0: any), once the texts and the port are checked: c_uint32 would wrap a port out of range."""
    texts = (
        ("name", name),
        ("path", path),
        ("directory", directory),
        ("command_line", command_line),
        ("env_name", env_name),
        ("env_value", env_value),
    )
    for field, text in texts:
        if isinstance(text, str) and "\0" in text:
            raise ValueError(f"The {field} must not contain NUL")  # C would read only up to it, and match more
    if port is None:
        return 0
    if isinstance(port, bool) or not isinstance(port, int):
        raise TypeError("The port must be an int")
    if not 0 <= port <= 65535:
        raise ValueError(f"The port must be an integer from 0 to 65535 (0: any). Received {port}")
    return port


def _find(
    name: str | None,
    path: str | None,
    directory: str | None,
    command_line: str | None,
    port: int | None,
    allow_unknown_ancestors: bool,
    env_name: str | None = None,
    env_value: str | None = None,
    allow_critical: bool = False,
) -> tuple[KillTreeListStatus, list[MatchedProcess], int]:
    port = _check_search(name, path, directory, command_line, port, env_name, env_value)
    allow_unknown = _check_bool("allow_unknown_ancestors", allow_unknown_ancestors)
    allow_critical = _check_bool("allow_critical", allow_critical)
    if not _IS_WINDOWS:
        raise _not_on_this_platform("find is supported on Windows only", 0)
    status, found, unopened = _native.open_matching(
        name, path, directory, command_line, env_name, env_value, port, allow_unknown, allow_critical
    )
    return _tree_status(_status_name(status)), [MatchedProcess(pid, handle) for pid, handle in found], unopened


def _search_error(status: KillTreeListStatus, win32_error: int = 0) -> WindowsKillError:
    code = _ERROR_CODES.get(status) or "ERR_WINDOWS_KILL_SYSTEM"
    why = f" (win32 error {win32_error})" if win32_error else ""
    texts = {
        "protected-match": "a process that matches is this process, one that started it, PID 0 or 4, or a critical "
        f"system process, or Windows can't say whether it is critical{why}; allow_critical takes the last two",
        "ancestors-unknown": "can't tell who started this process (an MSYS2 or Cygwin program above it has a "
        "parent that has exited), so a match could be one of them; allow_unknown_ancestors searches all the same",
        "invalid-argument": "set at least one of name, path, directory, command_line, env_name and port (0 is "
        "unset), none of them empty; env_value only with env_name, which can't contain =",
        "system": "can't look for the processes (a search by env_name needs a 64-bit Python on 64-bit Windows)",
    }
    text = texts.get(status, "can't look for the processes")
    return _error(code, f"find {code}: {text}; nothing sent")


def find(
    *,
    name: str | None = None,
    path: str | None = None,
    directory: str | None = None,
    command_line: str | None = None,
    port: int | None = None,
    allow_unknown_ancestors: bool = False,
    env_name: str | None = None,
    env_value: str | None = None,
    allow_critical: bool = False,
) -> list[MatchedProcess]:
    """The processes that match every argument given (at least one), held (see MatchedProcess): name, the
    program's file name ('node.exe'); path, its full path; directory, a folder it is in at any depth; command_line,
    text its command line contains; port, a TCP port it listens on; env_name, a variable in its environment (name
    case ignored), with exactly env_value if given (added in 4.0.0b24). Case ignored, no wildcards. No match is [].

    Never found: this process, the processes that started it, PID 0 and 4. If one of them matches, it raises
    ERR_WINDOWS_KILL_PROTECTED_MATCH and finds nothing; a search by command_line or env_name skips them instead. A
    critical system process that matches raises it in any search, unless allow_critical (added in 4.0.0b27); a send
    to one needs kill's. It raises ERR_WINDOWS_KILL_ANCESTORS_UNKNOWN when who started this process can't be told
    (Git Bash), unless allow_unknown_ancestors. Processes this account can't open (or, for env_name, read) are left
    out. Windows only: raises ENOTSUP elsewhere; env_name needs a 64-bit Python on 64-bit Windows. Added in 4.0.0b24."""
    status, found, _ = _find(
        name, path, directory, command_line, port, allow_unknown_ancestors, env_name, env_value, allow_critical
    )
    if status != "ok":
        raise _search_error(status)
    return found


def kill_matching(
    signal: KillSignal = "SIGTERM",
    *,
    name: str | None = None,
    path: str | None = None,
    directory: str | None = None,
    command_line: str | None = None,
    port: int | None = None,
    all: bool = False,  # the command line's --all
    allow_unknown_ancestors: bool = False,
    reject: bool = True,
    env_name: str | None = None,
    env_value: str | None = None,
    **options: Any,
) -> KillTreeResult:
    """Sends a signal to the processes find() finds with these arguments, each as kill() does (the library's
    wk_send_matching); `options` are kill()'s, and `wait` and `force_after` have one deadline for them all. Several
    matches are refused unless all=True, as the command line's --all: list_status 'several-matches', nothing sent,
    and an entry per match says which. No match is 'no-such-process' ('permission' if some couldn't be opened).
    Raises a WindowsKillError, with the KillTreeResult as `result`, when nothing was sent or a process wasn't
    signaled; with reject False it returns the KillTreeResult either way. pid is 0. Windows only. Added in
    4.0.0b24."""
    reject = _check_bool("reject", reject)
    all_matches = _check_bool("all", all)
    allow_unknown = _check_bool("allow_unknown_ancestors", allow_unknown_ancestors)
    port = _check_search(name, path, directory, command_line, port, env_name, env_value)
    if not _IS_WINDOWS:
        raise _not_on_this_platform("kill_matching is supported on Windows only", 0)
    request = _prepare(4, signal, tree=False, **{"wait": None, "methods": None, "trace": False, **options})
    request.pid = 0  # 4 above only passes the PID checks: no PID is given
    if request.exists_check:
        raise ValueError("kill_matching does not take signal 0: find() says which processes are there")
    search = {"name": name, "path": path, "directory": directory, "command_line": command_line, "port": port}
    search |= {"env_name": env_name, "env_value": env_value}
    result = _send_matching(request, search, all_matches, allow_unknown)
    if reject and not result.ok:
        raise _matching_error(result)
    return result


def _send_matching(request: _Request, search: dict[str, Any], all_matches: bool, allow_unknown: bool) -> KillTreeResult:
    """kill_matching's send (wk_send_matching), its other arguments checked; search holds find()'s arguments."""
    wk_signal = request.wk_signal
    if wk_signal is None:
        raise ValueError(f"signal {request.signal} is not supported on Windows")

    def run(cancel: _native.Cancel | None) -> KillTreeResult:
        outcome = _native.send_matching(
            search["name"],
            search["path"],
            search["directory"],
            search["command_line"],
            search["env_name"],
            search["env_value"],
            search["port"],
            all_matches,
            allow_unknown,
            wk_signal,
            request.methods,
            request.flags,
            request.close_end_ms,
            request.wait_ms,
            request.force_after_ms,
            cancel,
        )
        return _from_native_tree(request, outcome)

    return _interruptible(run, request.wait_ms >= 0)


def _matching_error(result: KillTreeResult) -> WindowsKillError:
    listed = result.list_status
    code = _ERROR_CODES[listed] or "ERR_WINDOWS_KILL_SYSTEM"
    if listed == "several-matches":
        pids = ", ".join(str(p.pid) for p in result.processes)
        text = f"{len(result.processes)} processes match ({pids}); nothing sent: all=True signals all of them"
        return _error(code, f"kill_matching {code}: {text}", None, result)
    if listed in ("no-such-process", "permission"):
        text = (
            "no process matches"
            if listed == "no-such-process"
            else f"{result.unopened} matching process(es) can't be opened"
        )
        return _error(code, f"kill_matching {code}: {text}; nothing sent", None, result)
    if listed != "ok":
        error = _search_error(listed, result.win32_error)
        return _error(error.code, str(error).replace("find ", "kill_matching ", 1), None, result)
    failed = next((p for p in result.processes if not p.ok and p.status != "no-such-process"), None)
    if failed is not None:
        code = _ERROR_CODES[failed.status] or "ERR_WINDOWS_KILL_SYSTEM"
        return _error(code, f"kill_matching {code}: {_describe(failed)}", failed.pid, result)
    if result.unopened:
        return _error(
            "EPERM",
            f"kill_matching EPERM: {result.unopened} matching process(es) can't be opened by this process and were "
            "not signaled",
            None,
            result,
        )
    return _error(
        "ETIMEDOUT", "kill_matching ETIMEDOUT: matching processes are still running after the wait", None, result
    )


_TRACE_OUTCOMES: tuple[TraceOutcome, ...] = ("delivered", "not-attempted", "failed", "requested", "unknown")
_SIGNAL_NAMES: dict[int, WindowsSignal] = {n: name for name, n in _SIGNAL_NUMBERS.items()}  # type: ignore[misc]


def _trace_event(e: Any) -> TraceEvent:
    return TraceEvent(
        pid=e.pid,
        signal=_SIGNAL_NAMES.get(e.signal),
        method="service" if e.method == _METHOD_SERVICE else _BIT_METHODS.get(e.method),
        outcome=_TRACE_OUTCOMES[e.outcome] if 0 <= e.outcome < len(_TRACE_OUTCOMES) else "unknown",
        win32_error=e.win32_error,
        others_may_have_received=e.notes & _NOTE_OTHERS_MAY_HAVE_RECEIVED != 0,
        process_not_ended=e.notes & _NOTE_PROCESS_NOT_ENDED != 0,
        text=bytes(e.text or b"").decode("utf-8", "replace"),
    )


def set_trace(callback: Callable[[TraceEvent], object] | None) -> None:
    """Gives the debug trace's lines (trace=True) to callback instead of stderr, for a program that has no stderr to
    look at, such as a GUI program or a service; None goes back to stderr. One for the whole process: it replaces the
    one before. The library's wk_set_trace (added in 4.0.0b22).

    callback runs on the thread that sends, before the call returns: the caller's, or for a call with a wait and the
    async forms, the thread the package runs it on. When several threads send, it runs on several at once. An
    exception from it is dropped: that line is lost, and the send goes on. It must not call windows-kill (a traced
    send in it would call it again), and should return quickly: the send waits for it, so the next process of a
    tree gets its signal later. A send already running may still call the one before for a moment after this
    returns. Off Windows nothing is traced, and this does nothing."""
    if callback is not None and not callable(callback):
        raise TypeError("set_trace takes a function, or None")
    if not _IS_WINDOWS:
        return
    _native.set_trace(None if callback is None else lambda e: callback(_trace_event(e)))


def set_helper_timeout(seconds: float | None) -> None:
    """How long a send waits for a helper program to start and send the event, in seconds, instead of 10: for a
    machine whose security software holds up new programs. None goes back to 10. At most 3600; a positive time is
    rounded up to whole milliseconds. A helper that takes longer is ended, and the send fails with status "system"
    (win32_error 1460); no other method is tried, as the signal may have gone out. One for the whole process, for the
    sends that start after this returns. The library's wk_set_helper_timeout (added in 4.0.0b24). Off Windows nothing
    runs a helper, and this only checks seconds."""
    ms = 0 if seconds is None else _check_ms("helper_timeout", seconds, _MAX_CLOSE_END_MS, min_ms=1)
    if _IS_WINDOWS:
        _native.set_helper_timeout(ms)  # in the library's range: checked above


_CHECK_NAMES: tuple[KillCheck, ...] = ("not-tried", "passed", "unsure", "refused")


def _reason_name(reason: int) -> KillReason | None:
    names = _native.reason_names()
    name = names[reason] if 0 <= reason < len(names) else None
    return name if name in _KILL_REASONS else None  # type: ignore[return-value]


def _method_check(c: Any) -> KillMethodCheck:
    check: KillCheck = _CHECK_NAMES[c.check] if c.check < len(_CHECK_NAMES) else "refused"
    return KillMethodCheck(check=check, reason=_reason_name(c.reason), win32_error=c.win32_error)


def _explanation(request: _Request, e: Any) -> KillExplanation:
    status = _status_name(e.status)
    return KillExplanation(
        ok=status in ("ok", "requested"),
        requested=status == "requested",
        pid=request.pid,
        signal=request.signal,
        method=_BIT_METHODS.get(e.method),
        status=status,
        reason=_reason_name(e.reason),
        win32_error=e.win32_error,
        ctrl_c_ignored=e.notes & _NOTE_CTRL_C_IGNORED != 0,
        sent_break=e.notes & _NOTE_SENT_BREAK != 0,
        gui_program=e.notes & _NOTE_GUI_PROGRAM != 0,
        machine=e.machine,
        subsystem=e.subsystem,
        ignores_ctrl_c=None if e.ignores_ctrl_c < 0 else e.ignores_ctrl_c != 0,
        others_on_console=None if e.others_on_console < 0 else e.others_on_console != 0,
        kernel32=_method_check(e.kernel32),
        helper=_method_check(e.helper),
        window=_method_check(e.window),
        terminate=_method_check(e.terminate),
    )


def _explain(target: object, request: _Request) -> KillExplanation:
    if request.wk_signal is None:  # wrong arguments first, then the process, as in _send
        return _explanation(request, _native.Explanation(status=1, ignores_ctrl_c=-1, others_on_console=-1))
    if _has_exited(target):
        return _explanation(request, _native.Explanation(status=2, ignores_ctrl_c=-1, others_on_console=-1))
    return _explanation(
        request, _native.explain(request.pid, request.wk_signal, request.methods, request.flags, request.close_end_ms)
    )


def explain(
    target: KillTarget,
    signal: KillSignal = "SIGTERM",
    *,
    wait: float | None = None,
    force_after: float | None = None,
    allow_console_wide: bool = False,
    close_ends_process: float | bool | None = None,
    methods: Sequence[KillMethod] | None = None,
    trace: bool = False,
    allow_end_session: bool = False,
    allow_thread_quit: bool = False,
    allow_critical: bool = False,
    break_if_ctrl_c_ignored: bool = False,
    ctrl_c_exit_code: bool = False,
) -> KillExplanation:
    """What kill(target, signal, ...) would do with the same options, and why; nothing is sent, no helper started and
    no process ended. The process is opened and read. A send that would fail is the answer, not an error: this raises
    only for wrong arguments (signal 0: use exists), the options kill() would refuse included. wait, force_after and
    trace are checked as kill() checks them, then don't apply, as nothing is sent (added in 4.0.0b24). Windows only:
    raises a WindowsKillError ENOTSUP elsewhere, where kill() is os.kill. The library's wk_explain (added in
    4.0.0b22)."""
    request = _prepare(
        target,
        signal,
        wait=wait,
        force_after=force_after,
        methods=methods,
        trace=trace,
        allow_end_session=allow_end_session,
        allow_thread_quit=allow_thread_quit,
        allow_critical=allow_critical,
        break_if_ctrl_c_ignored=break_if_ctrl_c_ignored,
        ctrl_c_exit_code=ctrl_c_exit_code,
        allow_console_wide=allow_console_wide,
        close_ends_process=close_ends_process,
        tree=False,
    )
    if request.signal == 0:
        raise ValueError("explain does not take signal 0: exists() checks that a process exists")
    if not _IS_WINDOWS:
        raise _not_on_this_platform("explain is supported on Windows only", request.pid)
    return _explain(target, request)


def _check_tree(target: object, request: _Request) -> KillTreeResult | int:
    """The library's signal number to go on, or the result when nothing can be sent. Off Windows it raises
    ENOTSUP for a signal that trees take, reject or not: there is no tree to report on."""

    def nothing_sent(status: KillTreeListStatus) -> KillTreeResult:
        return KillTreeResult(
            ok=False, list_status=status, pid=request.pid, signal=request.signal, unopened=0, processes=()
        )

    if request.wk_signal is None:
        return nothing_sent("invalid-argument")  # first, as in _send
    # An exited process: its PID may be another process's now, and so would the tree found from it.
    if _has_exited(target):
        return nothing_sent("no-such-process")
    if not _IS_WINDOWS:
        raise _not_on_this_platform("kill_tree is supported on Windows only", request.pid)
    return request.wk_signal


def _finish_tree(result: KillTreeResult, reject: bool, include_root: bool) -> KillTreeResult:
    if _log.isEnabledFor(logging.DEBUG):
        _log.debug(
            "kill_tree pid %d signal %s: list %s, ok %s, %d processes, %d unopened",
            result.pid,
            result.signal,
            result.list_status,
            result.ok,
            len(result.processes),
            result.unopened,
        )
        for entry in result.processes:
            _log_result("kill_tree entry (skipped)" if entry.skipped else "kill_tree entry", entry)
    error = _tree_error_for(result, include_root) if reject else None
    if error is not None:
        raise error
    return result


def _tree(
    target: object, request: _Request, cancel: _native.Cancel | None = None, copy: MatchedProcess | None = None
) -> KillTreeResult:
    """copy: as for _send."""
    with copy or contextlib.nullcontext():
        checked = _check_tree(target, request)
        if isinstance(checked, KillTreeResult):
            return checked
        copy = copy or _copy_of(target, request)
        try:
            outcome = _native.tree(
                request.pid,
                checked,
                request.methods,
                request.flags,
                request.include_root,
                request.wait_ms,
                request.force_after_ms,
                cancel,
                request.end_batch_prompt,
                copy._handle if copy else None,
            )
        finally:
            if copy is not None:
                copy.close()
        return _from_native_tree(request, outcome)


def kill_tree(
    target: KillTarget,
    signal: KillSignal = "SIGTERM",
    *,
    descendants_only: bool = False,
    wait: float | None = None,
    force_after: float | None = None,
    reject: bool = True,
    methods: Sequence[KillMethod] | None = None,
    trace: bool = False,
    allow_end_session: bool = False,
    allow_thread_quit: bool = False,
    allow_critical: bool = False,
    break_if_ctrl_c_ignored: bool = False,
    ctrl_c_exit_code: bool = False,
    end_batch_prompt: bool = False,
) -> KillTreeResult:
    """Signals a process and its descendants, as the CLI's --tree: deepest first, the process itself last,
    each one alone. A cmd.exe with child processes is skipped for SIGINT and SIGBREAK; if a child of it then
    ends by Ctrl+C, it asks "Terminate batch job (Y/N)?" and waits. end_batch_prompt=True ends it then (watched
    for within wait, or for 5 s without one); not for an interactive cmd.exe, which it would close (added in
    4.0.0b14). A process that exits
    before its turn counts as done. Raises a WindowsKillError, with the KillTreeResult as `result`, if any
    process could not be signaled, could not be opened, or (with wait) was still running; with reject False
    it returns the KillTreeResult either way (check ok, and list_status for why nothing was sent). A critical system
    process in the tree refuses it whole, unless allow_critical (see kill; added in 4.0.0b27).
    Windows only: raises ENOTSUP elsewhere."""
    reject = _check_bool("reject", reject)
    request = _prepare(
        target,
        signal,
        wait=wait,
        force_after=force_after,
        methods=methods,
        trace=trace,
        allow_end_session=allow_end_session,
        allow_thread_quit=allow_thread_quit,
        allow_critical=allow_critical,
        break_if_ctrl_c_ignored=break_if_ctrl_c_ignored,
        ctrl_c_exit_code=ctrl_c_exit_code,
        descendants_only=descendants_only,
        end_batch_prompt=end_batch_prompt,
        tree=True,
    )
    # Without a wait, end_batch_prompt may still watch a skipped cmd.exe for a few seconds.
    watches = request.wait_ms >= 0 or request.end_batch_prompt
    copy = _copy_of(target, request)  # as in kill
    result = _interruptible(
        lambda cancel: _tree(target, request, cancel, copy), watches, None if copy is None else copy.close
    )
    return _finish_tree(result, reject, request.include_root)


_T = TypeVar("_T")


class _CancellingFuture(asyncio.Future):  # type: ignore[type-arg]
    """Sets the call's cancel the moment task.cancel() cancels this future, not when the awaiting coroutine
    resumes later: in between, the worker could still reach force_after and force."""

    def __init__(self, cancel: _native.Cancel, loop: asyncio.AbstractEventLoop) -> None:
        super().__init__(loop=loop)
        self._wk_cancel = cancel

    def cancel(self, msg: Any | None = None) -> bool:
        self._wk_cancel.set()
        return super().cancel(msg=msg)


async def _on_own_thread(run: Callable[[_native.Cancel], _T], unused: Callable[[], object] | None = None) -> _T:
    """run(cancel) on a thread of its own, awaited: a long wait never holds up the event loop or its executor.
    Cancelling the awaiting task sets cancel, which ends the thread's wait at once (nothing is forced after
    it); the signal, once sent, can't be taken back. The thread is not a daemon. unused() if run never runs
    (cancelled before it began, or the thread didn't start), as for _interruptible."""
    loop = asyncio.get_running_loop()
    try:
        cancel = _native.Cancel()
    except BaseException:
        if unused is not None:
            unused()
        raise
    future: asyncio.Future[_T] = _CancellingFuture(cancel, loop)

    def settle(value: _T | None, error: BaseException | None) -> None:
        if future.cancelled():
            return
        if error is not None:
            future.set_exception(error)
        else:
            future.set_result(value)  # type: ignore[arg-type]

    started = threading.Event()
    aborted = False

    def worker() -> None:
        value: _T | None = None
        error: BaseException | None = None
        started.wait()  # start() returned: the cancel stays alive while native code uses it
        if aborted:
            return
        try:
            if not cancel.flag.is_set():  # cancelled before it began: nothing is sent
                value = run(cancel)
            elif unused is not None:
                unused()
        except BaseException as caught:  # noqa: BLE001 - handed to the awaiting coroutine
            error = caught
        finally:
            cancel.close()
        with contextlib.suppress(RuntimeError):  # the event loop has closed: nobody is waiting any more
            loop.call_soon_threadsafe(settle, value, error)

    try:
        threading.Thread(target=worker, name="windows-kill", daemon=False).start()
        started.set()
    except BaseException:  # interrupted before the handoff: the worker, if it began, returns without native code
        if not started.is_set():
            aborted = True
            started.set()
            cancel.close()
            if unused is not None:
                unused()
        raise
    try:
        return await future
    except asyncio.CancelledError:
        cancel.set()
        raise


async def kill_async(
    target: KillTarget,
    signal: KillSignal = "SIGTERM",
    *,
    wait: float | None = None,
    force_after: float | None = None,
    reject: bool = True,
    allow_console_wide: bool = False,
    close_ends_process: float | bool | None = None,
    methods: Sequence[KillMethod] | None = None,
    trace: bool = False,
    allow_end_session: bool = False,
    allow_thread_quit: bool = False,
    allow_critical: bool = False,
    break_if_ctrl_c_ignored: bool = False,
    ctrl_c_exit_code: bool = False,
) -> KillResult:
    """kill(), awaitable: the call runs on a thread of its own. Invalid arguments raise before it starts.
    Cancelling the task ends a wait at once, and nothing is forced after it; the signal was sent already."""
    reject = _check_bool("reject", reject)
    request = _prepare(
        target,
        signal,
        wait=wait,
        force_after=force_after,
        methods=methods,
        trace=trace,
        allow_end_session=allow_end_session,
        allow_thread_quit=allow_thread_quit,
        allow_critical=allow_critical,
        break_if_ctrl_c_ignored=break_if_ctrl_c_ignored,
        ctrl_c_exit_code=ctrl_c_exit_code,
        allow_console_wide=allow_console_wide,
        close_ends_process=close_ends_process,
        tree=False,
    )
    copy = _copy_of(target, request)  # as in kill: the send runs on a thread of its own
    result = await _on_own_thread(
        lambda cancel: _send(target, request, cancel, copy), None if copy is None else copy.close
    )
    return _finish(result, reject)


async def kill_tree_async(
    target: KillTarget,
    signal: KillSignal = "SIGTERM",
    *,
    descendants_only: bool = False,
    wait: float | None = None,
    force_after: float | None = None,
    reject: bool = True,
    methods: Sequence[KillMethod] | None = None,
    trace: bool = False,
    allow_end_session: bool = False,
    allow_thread_quit: bool = False,
    allow_critical: bool = False,
    break_if_ctrl_c_ignored: bool = False,
    ctrl_c_exit_code: bool = False,
    end_batch_prompt: bool = False,
) -> KillTreeResult:
    """kill_tree(), awaitable: the call runs on a thread of its own. Invalid arguments raise before it starts."""
    reject = _check_bool("reject", reject)
    request = _prepare(
        target,
        signal,
        wait=wait,
        force_after=force_after,
        methods=methods,
        trace=trace,
        allow_end_session=allow_end_session,
        allow_thread_quit=allow_thread_quit,
        allow_critical=allow_critical,
        break_if_ctrl_c_ignored=break_if_ctrl_c_ignored,
        ctrl_c_exit_code=ctrl_c_exit_code,
        descendants_only=descendants_only,
        end_batch_prompt=end_batch_prompt,
        tree=True,
    )
    checked = _check_tree(target, request)  # ENOTSUP off Windows, before any thread starts
    if isinstance(checked, KillTreeResult):
        return _finish_tree(checked, reject, request.include_root)
    copy = _copy_of(target, request)  # as in kill_async
    result = await _on_own_thread(
        lambda cancel: _tree(target, request, cancel, copy), None if copy is None else copy.close
    )
    return _finish_tree(result, reject, request.include_root)


@dataclass(frozen=True, slots=True, kw_only=True)
class StopServiceResult:
    """What stop_service did (added in 4.0.0b15)."""

    ok: bool
    """The stop was asked for. The service decides how to stop, so it may still be running."""
    service: str
    pid: int
    """The service's process, 0 if it couldn't be read."""
    method: Literal["service"] | None
    """'service' once the stop was asked for, also when the call then failed; None: nothing was asked. Only for
    results: it is no KillMethod, and the methods option refuses it (added in 4.0.0b22)."""
    status: KillStatus
    """'requested' when ok; 'no-such-process' for a service that doesn't exist or isn't running."""
    win32_error: int
    exited: bool | None
    """With wait: whether the service reached the stopped state in time; None without wait."""
    forced: bool
    """With force_after: it hadn't stopped by then, and its process was ended."""


def _prepare_service(
    name: object, wait: object, force_after: object, ctrl_c_exit_code: object, trace: object
) -> tuple[int, int, int]:
    """The arguments, checked: the flags, and the two times in milliseconds (-1: none)."""
    if not isinstance(name, str) or not name:
        raise TypeError("The service name must be a non-empty str")
    if "\0" in name:
        raise ValueError("The service name must not contain NUL")  # C would read only up to it
    wait_ms = -1 if wait is None else _check_ms("wait", wait, _MAX_WAIT_MS)
    force_ms = -1 if force_after is None else _check_ms("force_after", force_after, _MAX_WAIT_MS)
    if force_ms >= 0:
        if wait is None:
            wait_ms = min(force_ms + 5000, _MAX_WAIT_MS)
        elif wait_ms < force_ms:
            raise ValueError("The wait option must not be less than force_after")
    flags = (_FLAG_TRACE if _check_bool("trace", trace) else 0) | (
        _FLAG_CTRL_C_EXIT_CODE if _check_bool("ctrl_c_exit_code", ctrl_c_exit_code) else 0
    )
    if not _IS_WINDOWS:
        raise _error("ENOTSUP", f"stop_service ENOTSUP: Windows services on {sys.platform}")
    return flags, wait_ms, force_ms


def _finish_service(name: str, o: _native.Outcome, reject: bool) -> StopServiceResult:
    status = _status_name(o.status)
    result = StopServiceResult(
        ok=status in ("ok", "requested"),
        service=name,
        pid=o.pid,
        method="service" if o.method == _METHOD_SERVICE else None,
        status=status,
        win32_error=o.win32_error,
        exited=None if o.exited < 0 else o.exited == 1,
        forced=o.forced,
    )
    if reject and not result.ok:
        code = _ERROR_CODES[status] or "ERR_WINDOWS_KILL_SYSTEM"
        raise _error(
            code,
            f"stop_service {code}: service {name}: {status} (win32 error {result.win32_error})",
            result.pid,
            result,
        )
    if reject and result.exited is False:
        raise _error(
            "ETIMEDOUT", f"stop_service ETIMEDOUT: service {name} has not stopped after the wait", o.pid, result
        )
    return result


def stop_service(
    name: str,
    *,
    wait: float | None = None,
    force_after: float | None = None,
    reject: bool = True,
    ctrl_c_exit_code: bool = False,
    trace: bool = False,
) -> StopServiceResult:
    """Stops a Windows service through the Service Control Manager, as `sc stop` does. `name` is its service name,
    as `sc query` shows. With `wait` (seconds), waits for the service to stop: a service that shares its process
    (svchost) stops without the process exiting. With `force_after` (seconds), ends its process if it hasn't
    stopped by then; only for a service with a process of its own, and after a stop it didn't answer only if it
    reports that it is stopping. Usually needs administrator rights. Raises a
    WindowsKillError on failure (ESRCH: no such service, or not running; ETIMEDOUT: still running after the wait),
    unless reject is False. Windows only (added in 4.0.0b15)."""
    reject = _check_bool("reject", reject)
    flags, wait_ms, force_ms = _prepare_service(name, wait, force_after, ctrl_c_exit_code, trace)
    o = _interruptible(lambda cancel: _native.stop_service(name, flags, wait_ms, force_ms, cancel), wait_ms >= 0)
    return _finish_service(name, o, reject)


async def stop_service_async(
    name: str,
    *,
    wait: float | None = None,
    force_after: float | None = None,
    reject: bool = True,
    ctrl_c_exit_code: bool = False,
    trace: bool = False,
) -> StopServiceResult:
    """stop_service(), awaitable: the call runs on a thread of its own. Invalid arguments raise before it starts.
    Cancelling the task ends a wait at once, and nothing is forced after it; the stop was asked for already (added in
    4.0.0b22)."""
    reject = _check_bool("reject", reject)
    flags, wait_ms, force_ms = _prepare_service(name, wait, force_after, ctrl_c_exit_code, trace)
    o = await _on_own_thread(lambda cancel: _native.stop_service(name, flags, wait_ms, force_ms, cancel))
    return _finish_service(name, o, reject)
