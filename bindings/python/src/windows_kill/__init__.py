"""os.kill that works on Windows: real Ctrl+C, Ctrl+Break, close and terminate, to the target only.

On Windows, os.kill(pid, signal.CTRL_C_EVENT) reaches every process on the caller's console, and any other
signal ends the target at once. windows_kill.kill(pid, "SIGINT") sends a real Ctrl+C to that process alone:
its handlers run, and no other process on its console is touched. Off Windows it is os.kill.

Importing the package loads nothing; the library is loaded on the first call that needs it.
"""

from ._api import (
    KillCheck,
    KillExplanation,
    KillMethod,
    KillMethodCheck,
    KillReason,
    KillResult,
    KillSignal,
    KillStatus,
    KillTarget,
    KillTreeEntry,
    KillTreeListStatus,
    KillTreeResult,
    MatchedProcess,
    StopServiceResult,
    TraceEvent,
    TraceOutcome,
    WindowsKillError,
    WindowsKillErrorCode,
    WindowsSignal,
    exists,
    explain,
    find,
    kill,
    kill_async,
    kill_matching,
    kill_tree,
    kill_tree_async,
    set_helper_timeout,
    set_trace,
    stop_service,
    stop_service_async,
)
from ._version import __version__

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
    "StopServiceResult",
    "TraceEvent",
    "TraceOutcome",
    "WindowsKillError",
    "WindowsKillErrorCode",
    "WindowsSignal",
    "__version__",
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
    "stop_service",
    "stop_service_async",
]
