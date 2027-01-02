"""The windows-kill command: `python -m windows_kill`, and the `windows-kill` script pip installs. Windows only.

The arguments of windows-kill.exe, with its exit codes and --json output, through this package's kill, kill_tree,
stop_service and kill_matching: a PID, a service, a search (--name, --port, --path, --directory, --command-line,
--env) or - (PIDs from stdin). The messages follow the exe's, but some errors are worded differently. Unlike the
exe, it doesn't turn on the debug privilege.
"""

from __future__ import annotations

import contextlib
import ctypes
import dataclasses
import datetime
import io
import json
import re
import sys
from collections.abc import Sequence
from typing import Any

from . import _native
from ._api import (
    _FLAG_ALLOW_CONSOLE_WIDE,
    _FLAG_ALLOW_CRITICAL,
    _FLAG_ALLOW_END_SESSION,
    _FLAG_ALLOW_TERMINATE,
    _FLAG_ALLOW_THREAD_QUIT,
    _FLAG_BREAK_IF_CTRL_C_IGNORED,
    _FLAG_CTRL_C_EXIT_CODE,
    _FLAG_TRACE,
    _METHOD_DEFAULT,
    _SIGNAL_NUMBERS,
    KillExplanation,
    KillMethodCheck,
    KillReason,
    KillResult,
    KillTreeEntry,
    KillTreeResult,
    MatchedProcess,
    _check_search,
    _describe,
    _entry,
    _explain,
    _find,
    _finish_tree,
    _from_native,
    _interruptible,
    _prepare,
    _send,
    _send_matching,
    _status_name,
    _tree,
    _tree_status,
    kill,
    kill_tree,
    set_helper_timeout,
    stop_service,
)
from ._native import NativeLoadError
from ._version import LIBRARY_VERSION

# Numbers that name another signal elsewhere (and were ours before 4.0.0-beta.22): refused, with what to use.
_OLD_NUMBERS = {
    "1": "SIGHUP on Linux and macOS; for Ctrl+Break use -SIGBREAK or -21",
    "3": "SIGQUIT on Linux and macOS; the nearest here is Ctrl+Break, -SIGBREAK. The console close event is -SIGCLOSE",
    "6": "SIGABRT on Linux and macOS; for the shutdown event use -SIGSHUTDOWN",
}


def _signal_for(text: str) -> str | None:
    """The signal what follows the dash of -SIGNAL, or the argument of -s, names, as windows-kill.exe takes it (the
    library's wk_signal_from_name: INT, sigint, 2), or "0"; None for none."""
    return "0" if text == "0" else _native.signal_name(_native.signal_from_name(text))


def _exit_code(status: str) -> int:
    """windows-kill.exe's exit code for a status (the library's wk_exit_code)."""
    return _native.exit_code(_native.status_names().index(status))


def _unless_missing(code: int, ok_if_missing: bool) -> int:
    """The exit code with --ok-if-missing: 0 when there was nothing to signal."""
    return 0 if ok_if_missing and code == _NO_SUCH_PROCESS else code


_USAGE = 1
_NO_SUCH_PROCESS = 3
_STILL_RUNNING = 8
_SYSTEM = 7  # wk_exit_code(WK_ERR_SYSTEM), for when the library can't load
_MAX_WAIT_MS = 3_600_000
_MAX_CLOSE_END_MS = 3_600_000
_KILL_WAIT_MS = 5000  # --escalate's KILL without a time
_MAX_STEPS = 16  # WK_MAX_STEPS
_MAX_STDIN_PIDS = 65536  # far more processes than Windows runs at once

_HELP = """You should give the signal type and the pid to send the signal.
Example: windows-kill -SIGINT 1236
Or stop a Windows service, as `sc stop` does: windows-kill --service=NAME
Options:
  -SIGINT | -2       CTRL + C, to the target only (see --allow-console-wide)
  -SIGBREAK | -21    CTRL + Break, to the target only (see --allow-console-wide)
  -SIGCLOSE          console close event (CTRL_CLOSE_EVENT), to the target only. If its
                     handler returns TRUE, the process keeps running unless
                     --close-ends-process is given
  -SIGSHUTDOWN       shutdown event (CTRL_SHUTDOWN_EVENT), to the target only, as when
                     Windows shuts down or a container stops. .NET apps on the Generic
                     Host (ASP.NET Core) stop gracefully on it
  -l                 list of signal types
  --version          print the version and exit
  -h                 this help
  -SIGTERM | -15     graceful close: WM_CLOSE to the app's windows, or for a console
                     app, its close event (to the target only). The app may refuse
  -SIGKILL | -9      forced kill (TerminateProcess; needs --allow-terminate)
  -0                 nothing is sent: exit 0 if the process exists, 3 if not, 4 if it
                     exists but this account can't open it, 7 if opening it failed
                     otherwise. With --wait, wait up to MS for it to exit: 0 once it has,
                     8 if it is still running. --tree or --descendants-only (only with
                     --wait) waits for the processes in the tree at the start. Else only
                     --json, --quiet and --pids go with it
  -s NAME            the signal by name, as POSIX kill takes it: -s INT, -s SIGINT,
                     or -s 0. Names go in any case, with or without SIG: -INT, -int
  --method=LIST      methods to try: helper, kernel32, window, terminate.
                     The list is used as given; --allow-* adds a method only without it
  --close-ends-process[=MS]  with -SIGCLOSE, wait up to MS (default 5000, as Windows
                     does) for the handler, then end the process if it is still running
  --helper-timeout=MS  wait up to MS (1 to 3600000, default 10000) for a helper process
                     to start and send the event; then end it and exit 7
  --allow-terminate  allow the terminate method (for -SIGKILL)
  --allow-console-wide  let -SIGINT / -SIGBREAK reach every process on the target's
                     console, as typing Ctrl+C there would (its children too). Used only
                     when the target can't be signaled alone
  --allow-end-session  let -SIGTERM ask an app with no visible window (a tray app)
                     to close, as an installer does: the end-session messages
  --allow-thread-quit  let -SIGTERM post WM_QUIT to a GUI program with no top-level
                     window (a message loop only): its loop may end and it exit.
                     Message-only windows don't count; a console program gets its
                     close event instead. Without it, such a program is refused
                     (no-window)
  --allow-critical   signal a critical system process too (csrss, wininit,
                     services): its end crashes Windows. Without it, any signal to
                     one is refused (exit 9), and nothing is sent to a tree or a
                     search's matches if one of them is critical
  --break-if-ctrl-c-ignored  with -SIGINT, send Ctrl+Break instead to a
                     process that ignores Ctrl+C. One without a Ctrl+Break handler
                     is ended at once, with no cleanup; PowerShell stops in its
                     debugger instead (end it with -SIGCLOSE or -SIGTERM)
  --wait=MS          after a successful send or request, wait up to MS (at most 3600000)
                     for the process to exit; exit 8 if it is still running. With -0,
                     nothing is sent before the wait
  --force-after=MS   if the process is still running MS after the signal, end it
                     (TerminateProcess), then wait for it to exit. --wait defaults
                     to MS + 5000. With --tree, MS counts from the last send, and
                     it ends each process the signal reached, except a skipped
                     cmd.exe
  --escalate=STEPS   instead of a signal: several in turn, each with a wait, as in
                     --escalate=INT:2s,BREAK:3s,KILL --allow-terminate. A step is a
                     signal's name and how long to wait for an exit before the next one,
                     which goes only to a process still running. A step that can't be
                     sent is reported, and the next one tried at once. KILL can only be
                     last, and waits 5s unless told. At most 16 steps. Exit 0 if every
                     process has exited, 8 if one is still running, or the code of the
                     last step's failure. Not with a signal, --wait, --force-after,
                     --close-ends-process, --explain or --service
  --ctrl-c-exit-code  end a process (-SIGKILL, --force-after) with exit code
                     0xC000013A, as Ctrl+C does, instead of 1: its parent sees it
                     as interrupted
  --tree             signal the process and all its descendants (children, their
                     children...), deepest first, each to it alone. Exit 0 only if all
                     got it. A cmd.exe with child processes is skipped for Ctrl+C
                     and Ctrl+Break (it goes on when they exit). When one is ended by
                     force, what it started meanwhile is ended too. Not with
                     --allow-console-wide or --close-ends-process
  --descendants-only signal its descendants only; exit 3 if it has none
  --end-batch-prompt  with --tree or --descendants-only: if a child of a skipped cmd.exe
                     ends by Ctrl+C, that cmd.exe asks "Terminate batch job (Y/N)?";
                     end it then (watched for --wait, or 5000 ms without it). Not for
                     an interactive cmd.exe, which it would close
  --service=NAME     instead of a signal and pid: stop the Windows service NAME (its
                     service name, as `sc query` shows) through the Service Control
                     Manager. --wait waits for it to stop; --force-after ends its
                     process, if it has one of its own. Usually needs admin rights
  --name=NAME        instead of a pid: the processes whose program has this file
                     name (node.exe), case ignored, without wildcards
  --port=PORT        instead of a pid: the process that listens on this TCP port
  --path=PATH        instead of a pid: the processes whose program is at this path
  --directory=DIR    instead of a pid: the processes whose program is in this
                     folder, at any depth (C:\\App, not C:\\App2)
  --command-line=TEXT  instead of a pid: the processes whose command line contains
                     TEXT, case ignored
  --env=NAME[=VALUE]  instead of a pid: the processes with the variable NAME
                     in their environment (inherited: a program and what it
                     started), with exactly VALUE if given. Others can see VALUE
                     on this command line: use a variable that holds no secret
                     Together, a process must match each of these. Several matches
                     are refused (exit 9) unless --all is given. Never windows-kill
                     itself, a program that started it, or PID 0 or 4, nor a
                     critical system process without --allow-critical: if one of
                     them matches, nothing is sent (exit 9). --command-line and
                     --env skip windows-kill and the programs that started it
                     instead: TEXT is in their command lines, NAME in their
                     environments
  --all              signal every process that matches
  --allow-unknown-ancestors  search even when who started windows-kill can't be
                     told: under Git Bash, MSYS2 or Cygwin, the program that started
                     the shell may then be found. Refused without it (exit 9)
  -                  in place of the pid: pids from stdin, separated by spaces or new
                     lines. The same rules as for a search, but several are taken
  --ok-if-missing    exit 0 instead of 3 when there is nothing to signal: no process
                     matches, no such pid, or no child for --descendants-only. The output
                     is the same, --json too, and so is every other exit code. Not with
                     -0 or --service
  --explain          say what the send would do and why, and send nothing: is the
                     process there, does it ignore Ctrl+C, which methods would be
                     tried. Exit 0 if nothing seen would stop the send, or else the
                     code it would fail with (3, 4, 6, 7 or 9). No promise: the process
                     can change. --wait, --force-after and --helper-timeout are
                     checked as for the send, then not used. Not with --tree,
                     --descendants-only, --end-batch-prompt, --service, --trace, -0,
                     a search or -
  --trace            print each delivery attempt to stderr
  --json             print the result as one JSON object, for scripts; the exit
                     code is the same. "signal" is the one asked for: SIGINT, with
                     "sent_break": true, when Ctrl+Break went instead
  --pids             with -0 and a search: print only the pids found, one per line.
                     Errors still go to stderr. Several still need --all. Not with --wait
  --quiet            print no result and no error of a send or a search: only the exit
                     code tells. Usage errors and --trace still go to stderr. Not
                     with --json or --pids
MS is milliseconds, or a whole number with a unit: 500ms, 30s, 5m
A process started in a new process group without a console of its own (and
anything it starts) ignores Ctrl+C: it is delivered and reported sent, but
nothing happens. -SIGBREAK (or --break-if-ctrl-c-ignored) reaches such a process."""

_LIST = """Available signal types
\t(0) (0) : check that the process exists; nothing is sent
\t(21) (SIGBREAK) : CTRL + Break
\t(2) (SIGINT) : CTRL + C
\t(SIGCLOSE) : console close event, to the target only
\t(SIGSHUTDOWN) : shutdown event, to the target only
\t(15) (SIGTERM) : graceful close: ask the app to close
\t(9) (SIGKILL) : forced kill (TerminateProcess; needs --allow-terminate)"""


def _version() -> str:
    return (
        f"Windows Kill {LIBRARY_VERSION}\n"
        "Copyright (c) 2017-2026 Alireza (Ely) Dabirinejad (ElyDotDev). MIT License: "
        "https://github.com/ElyDotDev/windows-kill"
    )


def _number(text: str, low: int, high: int) -> int | None:
    """A whole number from digits only, as the exe takes it."""
    if not text.isascii() or not text.isdigit() or len(text) > 9:
        return None
    value = int(text)
    return value if low <= value <= high else None


def _ms(text: str, low: int, high: int) -> int | None:
    """Milliseconds from a whole number, alone or with ms, s or m right after it, as the exe takes them."""
    digits = text.rstrip("ms")
    scale = {"": 1, "ms": 1, "s": 1000, "m": 60_000}.get(text[len(digits) :])
    value = None if scale is None else _number(digits, 0, high // scale)
    return None if scale is None or value is None or value * scale < low else value * scale


def _steps(text: str) -> list[tuple[str, int]] | None:
    """--escalate's INT:2s,BREAK:3s,KILL as (signal, milliseconds), as the exe takes it: names only, and a time for each
    but KILL. Whether KILL is last is the caller's to check."""
    steps = []
    for step in text.split(","):
        name, colon, time = step.partition(":")
        sig = None if name[:1].isdigit() else _native.signal_name(_native.signal_from_name(name))
        wait_ms = _ms(time, 0, _MAX_WAIT_MS) if colon else _KILL_WAIT_MS if sig == "SIGKILL" else None
        if sig is None or wait_ms is None:
            return None
        steps.append((sig, wait_ms))
    return steps


def _usage(message: str) -> int:
    print(f"{message} Use -h for help.", file=sys.stderr)
    return _USAGE


# The library's flag for each option of the command's that sets one.
_OPTION_FLAGS = {
    "trace": _FLAG_TRACE,
    "allow_terminate": _FLAG_ALLOW_TERMINATE,
    "allow_console_wide": _FLAG_ALLOW_CONSOLE_WIDE,
    "allow_end_session": _FLAG_ALLOW_END_SESSION,
    "allow_thread_quit": _FLAG_ALLOW_THREAD_QUIT,
    "allow_critical": _FLAG_ALLOW_CRITICAL,
    "break_if_ctrl_c_ignored": _FLAG_BREAK_IF_CTRL_C_IGNORED,
    "ctrl_c_exit_code": _FLAG_CTRL_C_EXIT_CODE,
}


def _methods_and_flags(options: dict[str, object]) -> tuple[int, int]:
    """The library's method and flag bits for the command's options."""
    methods = 0 if "methods" in options else _METHOD_DEFAULT
    for name in options.get("methods", ()):  # type: ignore[attr-defined]
        methods |= _native.method_from_name(name)
    return methods, sum(bit for key, bit in _OPTION_FLAGS.items() if options.get(key))


def _tree_flags(children: bool, options: dict[str, object]) -> int:
    return (0x1 if children else 0) | (0x2 if options.get("end_batch_prompt") else 0)  # WK_TREE_*


def _check_options(
    sig: str,
    options: dict[str, object],
    close_end_ms: int,
    wait_ms: int | None,
    force_after_ms: int | None,
    tree: bool,
    children: bool,
) -> tuple[int, int | None]:
    """The library's option rules (wk_check_options), as the exe checks them: (the rule broken, 0 for none; the wait the
    send uses: --wait, or --force-after + 5000 without it)."""
    if wait_ms is None and force_after_ms is not None:  # the default, capped as --wait is: at most an hour
        wait_ms = min(force_after_ms + 5000, _MAX_WAIT_MS)
    methods, flags = _methods_and_flags(options)
    problem, wait = _native.check_options(
        _SIGNAL_NUMBERS[sig],
        methods,
        flags,
        close_end_ms,
        -1 if wait_ms is None else wait_ms,
        -1 if force_after_ms is None else force_after_ms,
        _tree_flags(children, options),
        tree or children,
    )
    return problem, None if wait < 0 else wait


def _refuse_options(problem: int, close_end_ms: int) -> int:
    """The exe's words for an option rule wk_check_options found broken."""
    if problem == 7:  # WK_OPTION_CLOSE_END_SIGNAL
        return _usage("--close-ends-process applies to -SIGCLOSE only.")
    if problem == 9:  # WK_OPTION_FORCE_WITH_KILL
        return _usage("--force-after doesn't apply to -SIGKILL.")
    if problem == 10:  # WK_OPTION_WAIT_BELOW_FORCE
        return _usage("--wait can't be less than --force-after.")
    if problem == 11:  # WK_OPTION_TREE_ONLY
        return _usage("--end-batch-prompt is for --tree and --descendants-only.")
    if problem == 12 and close_end_ms:  # WK_OPTION_NOT_FOR_TREE
        return _usage("--close-ends-process can't be used with --tree or --descendants-only.")
    if problem == 12:
        return _usage("--tree and --descendants-only signal each process alone: not with --allow-console-wide.")
    # The parser builds options that break no other rule; this is for a rule added later.
    print(f"Invalid options (the library's rule {problem}).", file=sys.stderr)
    return _USAGE


def _json(value: KillResult | KillTreeResult, ok: bool, details: dict[str, object] | None = None) -> str:
    data = dataclasses.asdict(value)
    data["ok"] = ok
    data.pop("skipped", None)  # a search's match is reported as one PID, not as a tree's entry
    data.update(details or {})
    return json.dumps(data, separators=(",", ":"))


def _hint(reason: KillReason | None, sig: str | int) -> str | None:
    """What the option that would help says, for the failures that have one."""
    if reason == "others-on-console":
        return (
            "the target can't be signaled alone, and other processes share its console. --allow-console-wide "
            "signals all of them (try --trace)."
        )
    if reason == "flag-required" and sig == "SIGKILL":
        return "-SIGKILL needs --allow-terminate."
    if reason == "flag-required" and sig == "SIGTERM":
        return "the app has no visible window. --allow-end-session asks it to close the way an installer does."
    if reason == "no-window" and sig == "SIGTERM":
        return (
            "the target has no window that SIGTERM can close. If it has no top-level window at all and runs a "
            "message loop, --allow-thread-quit posts WM_QUIT to it (no help for a window that ignores WM_CLOSE)."
        )
    if reason == "other-session":
        return (
            "the target runs in another session, and a window in another session can't be reached from this one "
            "(nor can --allow-thread-quit reach it). Run windows-kill in that session to close it with -SIGTERM. "
            "From here, -SIGKILL --allow-terminate ends it, and a console program takes -SIGINT, -SIGBREAK or "
            "-SIGCLOSE."
        )
    return None


def _not_ended(result: KillResult) -> bool:
    """--close-ends-process couldn't end the process, and it wasn't seen to exit within the wait either."""
    return result.process_not_ended and not result.exited


def _critical_text(win32_error: int) -> str:
    """What a process is that is refused for want of --allow-critical, as the exe says it."""
    if win32_error == 0:
        return "a critical system process, whose end crashes Windows"
    return "a process that may be critical to Windows (that can't be read)"


def _report(result: KillResult) -> None:
    """One process's line, as the exe prints it."""
    sent = "SIGBREAK" if result.sent_break else result.signal
    line = f"type: {sent} | pid: {result.pid} | method: {result.method or 'none'}"
    if result.requested:
        confirmed = result.exited and not result.forced  # it closed on its own, not by --force-after
        print(f"Signal sent successfully{'' if confirmed else ' (the app may still refuse)'}. {line}")
    elif result.ok and _not_ended(result):
        print(f"Signal sent. {line}")
        print(
            f"Error: the process is still running and could not be ended (win32 error {result.win32_error}).",
            file=sys.stderr,
        )
    elif result.ok:
        print(f"Signal sent successfully. {line}")
        if result.others_may_have_received:
            print(
                "Warning: another process joined the target's console during the send and may have received "
                "the signal too.",
                file=sys.stderr,
            )
        if result.sent_break:
            print(
                "Note: the process ignores Ctrl+C, so Ctrl+Break was sent instead (--break-if-ctrl-c-ignored).",
                file=sys.stderr,
            )
        elif result.ctrl_c_ignored:
            print(
                "Warning: the process ignores Ctrl+C (started in a new process group, or it turned Ctrl+C off), "
                "so nothing happens. -SIGBREAK or --break-if-ctrl-c-ignored reaches it.",
                file=sys.stderr,
            )
        if result.gui_program and (result.sent_break or not result.ctrl_c_ignored):
            print(
                "Note: the target is a GUI program. Unless it set up a Ctrl handler of its own, Windows ended it at "
                "once (0xC000013A), without asking it to save. -SIGTERM asks it to close.",
                file=sys.stderr,
            )
    elif result.status == "no-such-process":
        print("Error: Pid doesn't exist.", file=sys.stderr)
    elif result.status == "permission":
        print("Not enough permission to send the signal.", file=sys.stderr)
    elif result.status == "not-attached":
        print("Error: the target process isn't attached to a console this tool can reach.", file=sys.stderr)
    elif result.status == "protected-match":
        print(
            f"Error: process {result.pid} is {_critical_text(result.win32_error)}. Nothing was sent to it: "
            "--allow-critical signals it all the same.",
            file=sys.stderr,
        )
    elif (hint := _hint(result.reason, result.signal)) is not None:
        print(f"Error: {hint}", file=sys.stderr)
    elif result.status != "method-unavailable" and result.pid != 0:  # pid 0: a tree's entry for no process
        print(f"Error: {_status_text(result.status)} (win32 error {result.win32_error})", file=sys.stderr)
    else:
        print(f"Error: {_describe(result)}.", file=sys.stderr)


def _status_text(status: str) -> str:
    """The library's wk_status_string, as the exe prints it."""
    return _native.status_text(_native.status_names().index(status))


def _late(result: KillResult) -> bool:
    """Started after the tree was listed, under a process --force-after ended: ended too, never sent the signal."""
    return result.ok and result.method == "terminate" and result.signal != "SIGKILL"


def _report_wait(result: KillResult, wait_ms: int, force_after_ms: int | None) -> None:
    if result.forced and force_after_ms is not None:  # not a cmd.exe ended at its batch prompt
        print(f"Process {result.pid} was still running after {force_after_ms} ms: ending it.")
    elif force_after_ms is not None and result.exited is False:
        print(
            f"Error: process {result.pid} was still running after {force_after_ms} ms and could not be ended.",
            file=sys.stderr,
        )
    if result.exited:
        print(f"Process {result.pid} has exited.")
    else:
        print(f"Process {result.pid} is still running after {wait_ms} ms.")


def _details(d: _native.ProcessDetails, path: str | None) -> dict[str, object]:
    """What -0 --json adds for a search's match, as the exe names it; None for what can't be read."""
    machine = _MACHINES.get(d.machine)
    started = None
    if d.started:  # 100 ns units since 1601, UTC
        utc = datetime.datetime(1601, 1, 1) + datetime.timedelta(microseconds=d.started // 10)
        started = utc.isoformat(timespec="milliseconds") + "Z"
    return {
        "machine": machine[0] if machine else None,
        "program": _PROGRAMS.get(d.subsystem),
        "elevated": None if d.elevated < 0 else d.elevated != 0,
        "session": None if d.session == _native.SESSION_UNKNOWN else d.session,
        "started": started,
        "parent_pid": d.parent_pid or None,
        "path": path,
    }


def _run_exists(pid: int, as_json: bool, pids_only: bool = False, handle: int | None = None) -> int:
    """-0: whether the process exists; nothing is sent. `pids_only`: --pids, its PID alone. `handle`: the one a search
    holds on it, which then tells, with --json's details."""
    details = None
    if handle is None:
        result = kill(pid, 0, reject=False)
    else:
        status, native, path = _native.process_details(handle)
        if status == _native.WK_OK and native.exited == 1:
            status = _native.WK_ERR_NO_SUCH_PROCESS
        request = _prepare(pid, 0, wait=None, methods=None, trace=False, tree=False)
        result = _from_native(request, _native.Outcome(pid=pid, status=status))
        details = _details(native, path)
    result = dataclasses.replace(result, signal="0", method=None)
    if as_json:
        print(_json(result, result.ok, details))
    elif result.ok and pids_only:
        print(pid)
    else:
        _report_exists(result)
    return _exit_code(result.status)


def _report_exists(result: KillResult) -> None:
    if result.ok:
        print(f"Process {result.pid} exists.")
    elif result.status == "permission":
        print(
            f"Process {result.pid} exists, but this account can't open it (win32 error {result.win32_error}).",
            file=sys.stderr,
        )
    else:
        _report(result)


def _run_exit_wait(
    pids: list[int], found: list[MatchedProcess], tree: bool, children: bool, wait_ms: int, as_json: bool
) -> list[tuple[int, Any]]:
    """-0 --wait: one wait for all of these to exit, or with --tree or --descendants-only for the processes in their
    trees now; nothing is sent. `found`: a search's matches, held; else each PID is opened here, before the wait. Prints
    the text; returns each one's exit code and --json result."""
    held: list[MatchedProcess] = []  # closed here, unlike `found`
    targets: list[tuple[KillResult, list[MatchedProcess], int, dict[str, object] | None]] = []
    try:
        opened: list[tuple[KillResult, MatchedProcess | None]] = []
        for i, pid in enumerate(pids):
            outcome, root = _native.Outcome(pid=pid), found[i] if found else None
            if root is None:
                outcome, handle = _native.open_process(pid)
                if handle:
                    root = MatchedProcess(pid, handle)
                    held.append(root)
            request = _prepare(pid, 0, wait=None, methods=None, trace=False, tree=False)
            opened.append((dataclasses.replace(_from_native(request, outcome), signal="0", method=None), root))
        for start, root in opened:
            result = start
            waited: list[MatchedProcess] = []
            unopened, details = 0, None
            if root is not None and (tree or children):
                status, listed, unopened = _native.open_descendants(root._handle)
                waited = [MatchedProcess(pid, handle) for pid, handle in listed]
                held += waited
                if status == _native.WK_OK and children and not waited and not unopened:
                    status = _native.WK_ERR_NO_SUCH_PROCESS
                result = dataclasses.replace(result, ok=status == _native.WK_OK, status=_status_name(status))
            elif root is not None and found and as_json:  # now: an exited process's path can't be read
                details = _details(*_native.process_details(root._handle)[1:])
            if root is not None and result.ok and not children:
                waited = [*waited, root]
            targets.append((result, waited, unopened, details))
        handles = [process._handle for _, waited, _, _ in targets for process in waited]
        exited = iter(_interruptible(lambda cancel: _native.wait_handles(handles, wait_ms, cancel), wait_ms > 0))
        reports = []
        for result, waited, unopened, details in targets:
            entries = [dataclasses.replace(result, pid=p._pid, exited=next(exited)) for p in waited]
            code = _exit_code("permission" if unopened and result.ok else result.status)
            if code == 0 and not all(entry.exited for entry in entries):
                code = _STILL_RUNNING
            reports.append((code, _report_exit_wait(result, entries, unopened, details, tree, children, code, as_json)))
            for entry in () if as_json else entries:
                _report_wait(entry, wait_ms, None)
        return reports
    finally:
        for process in held:
            process.close()


def _report_exit_wait(
    result: KillResult,
    entries: list[KillResult],
    unopened: int,
    details: dict[str, object] | None,
    tree: bool,
    children: bool,
    code: int,
    as_json: bool,
) -> dict[str, Any] | None:
    """The --json result of one PID's -0 --wait, or its errors, printed as the exe words them."""
    if as_json:
        if not (tree or children):
            single = entries[0] if entries else result
            return dict(json.loads(_json(single, single.ok, details)))
        processes = [{**dataclasses.asdict(entry), "skipped": False} for entry in entries]
        return {
            "ok": code == 0,
            "list_status": result.status,
            "pid": result.pid,
            "signal": "0",
            "unopened": unopened,
            "win32_error": result.win32_error,
            "processes": processes,
        }
    if result.status == "no-such-process" and children:
        print(f"Error: process {result.pid} has no child processes, or doesn't exist.", file=sys.stderr)
    elif not result.ok and (tree or children):
        print(
            f"Error: can't wait for the tree of {result.pid}: {_status_text(result.status)} (win32 error "
            f"{result.win32_error}).",
            file=sys.stderr,
        )
    elif not result.ok:
        _report_exists(result)
    if unopened:
        print(
            f"Error: {unopened} child process(es) can't be opened by this process and won't be waited for.",
            file=sys.stderr,
        )
    return None


def _escalate(
    pids: list[int],
    found: list[MatchedProcess],
    steps: list[tuple[str, int]],
    tree: bool,
    children: bool,
    options: dict[str, object],
) -> tuple[list[KillTreeEntry], list[list[tuple[int, KillTreeEntry]]], int]:
    """--escalate (wk_escalate): the steps to all of these, or with --tree or --descendants-only to their trees.
    `found`: a search's matches, held; else each PID is opened here, before the first step. Returns the ones no step was
    run for, each process's steps, and how many of the trees' processes couldn't be opened."""
    requests = [_prepare(4, sig, wait=None, methods=None, trace=False, tree=False) for sig, _ in steps]
    failed: list[KillTreeEntry] = []
    held: list[MatchedProcess] = []  # closed here, unlike `found`
    try:
        for pid in [] if found else pids:
            outcome, handle = _native.open_process(pid)
            if handle:
                held.append(MatchedProcess(pid, handle))
            else:
                failed.append(_entry(requests[0], outcome))
        targets = found or held
        if not targets:
            return failed, [], 0
        numbers = [(_SIGNAL_NUMBERS[sig], wait_ms) for sig, wait_ms in steps]
        methods, flags = _methods_and_flags(options)
        done = _interruptible(
            lambda cancel: _native.escalate(
                [p._handle for p in targets],
                numbers,
                methods,
                flags,
                tree or children,
                _tree_flags(children, options),
                cancel,
            ),
            True,
        )
        if done.status != _native.WK_OK:
            for p in targets:
                outcome = _native.Outcome(pid=p._pid, status=done.status, win32_error=done.win32_error)
                failed.append(_entry(requests[0], outcome))
        return failed, [[(s, _entry(requests[s], o)) for s, o in row] for row in done.processes], done.unopened
    finally:
        for process in held:
            process.close()


def _run_escalate(
    pids: list[int],
    found: list[MatchedProcess],
    steps: list[tuple[str, int]],
    tree: bool,
    children: bool,
    options: dict[str, object],
    as_json: bool,
    many: bool,
    ok_if_missing: bool,
    unopened: int = 0,
) -> int:
    """--escalate, with its report, as the exe's run_escalate. `many`: a search or PIDs from stdin, whose one JSON
    object it prints too; `unopened`: the search's."""
    failed, processes, tree_unopened = _escalate(pids, found, steps, tree, children, options)
    first = steps[0][0]
    codes = [_exit_code("permission")] if unopened else []
    if tree_unopened:
        codes.append(_exit_code("permission"))
        if not as_json:
            print(
                f"Error: {tree_unopened} child process(es) can't be opened by this process and won't be signaled.",
                file=sys.stderr,
            )
    several = tree or children or many
    results: list[Any] = []
    # In the order of `pids`. A tree's processes have no place there: they come after the failed ones.
    place = {pid: i for i, pid in enumerate(pids)}
    rows = [*(([(0, entry)], True) for entry in failed), *((row, False) for row in processes)]
    for row, failed_open in sorted(
        rows, key=lambda r: len(pids) if (tree or children) and not r[1] else place[r[0][0][1].pid]
    ):
        entry = row[-1][1]
        codes.append(_exit_code(entry.status) if failed_open else _escalated_code(entry, several))
        if as_json:
            if not failed_open:
                results.append(_escalated_json(row))
            elif many or not (tree or children):  # a tree's own failure is its list_status
                results.append({**dataclasses.asdict(entry), "ended_by": None, "steps": []})
        elif not failed_open:
            _report_escalated(row, steps, several)
        elif children and entry.status == "no-such-process":
            print(f"Error: process {entry.pid} has no child processes, or doesn't exist.", file=sys.stderr)
        elif len(pids) > 1 and entry.status == "protected-match":  # which one isn't known
            print(
                f"Error: nothing was sent to {entry.pid}: one of the processes, or of their trees, is or may be "
                "critical to Windows. --allow-critical signals it all the same.",
                file=sys.stderr,
            )
        elif (tree or children) and entry.status == "protected-match":
            print(
                f"Error: the tree of {entry.pid} has {_critical_text(entry.win32_error)}. Nothing was sent: "
                "--allow-critical signals it all the same.",
                file=sys.stderr,
            )
        elif tree or children:
            print(
                f"Error: can't signal the tree of {entry.pid}: {_status_text(entry.status)} (win32 error "
                f"{entry.win32_error}); nothing sent.",
                file=sys.stderr,
            )
        else:
            _report(entry)
    code = next((c for c in (_unless_missing(c, many and ok_if_missing) for c in codes) if c), 0)
    if as_json:
        if many:
            print(_search_json("ok", first, unopened + tree_unopened, pids, results, not any(codes)))
        elif tree or children:
            data = {
                "ok": code == 0,
                "list_status": _tree_status(failed[0].status) if failed else "ok",
                "pid": pids[0],
                "signal": first,
                "unopened": tree_unopened,
                "win32_error": failed[0].win32_error if failed else 0,
                "processes": results,
            }
            print(json.dumps(data, separators=(",", ":")))
        else:
            print(json.dumps(results[0], separators=(",", ":")))
    return code


def _escalated_json(row: list[tuple[int, KillTreeEntry]]) -> dict[str, Any]:
    """One process of --escalate: its last step's result, which step it exited after, and every step run for it."""
    outcome = row[-1][1]
    return {
        **dataclasses.asdict(outcome),
        "ended_by": outcome.signal if outcome.exited else None,
        "steps": [dataclasses.asdict(entry) for _, entry in row],
    }


def _escalated_code(outcome: KillTreeEntry, several: bool) -> int:
    """The exit code for one process of --escalate, from its last step: 0 once it has exited. `several`: one of a tree
    or a search, where one that exited before its turn is done."""
    if outcome.exited or (several and outcome.status == "no-such-process"):
        return 0
    return _STILL_RUNNING if outcome.ok else _exit_code(outcome.status)


def _report_escalated(row: list[tuple[int, KillTreeEntry]], steps: list[tuple[str, int]], several: bool) -> None:
    """One process of --escalate, step by step, as the exe prints it."""
    outcome = row[-1][1]
    pid = outcome.pid
    if several and outcome.status == "no-such-process":
        print(f"Process {pid} has already exited.")
    elif row[0][0] > 0 and outcome.status == "ok":  # started after the listing, under a process KILL ended: ended too
        print(f"Process {pid} was started during the call by one that was ended: ending it.")
    else:
        skipped = False
        for s, entry in row:
            if not entry.skipped:
                _report(entry)
            elif not skipped:
                print(
                    f"Skipped process {pid} (cmd.exe with child processes) for Ctrl+C and Ctrl+Break: it goes on when "
                    'they exit; given one it would ask "Terminate batch job (Y/N)?" and wait.'
                )
                skipped = True
            if entry.skipped and entry.forced:
                print(
                    f"Ending process {pid}: a child of it ended by Ctrl+C, so it was waiting at "
                    '"Terminate batch job (Y/N)?".'
                )
            if entry is not outcome and entry.ok and not entry.skipped:
                print(f"Process {pid} is still running after {steps[s][1]} ms.")
    if outcome.exited is not None:
        print(f"Process {pid} {'has exited' if outcome.exited else 'is still running'}.")


# windows-kill.exe's names for IMAGE_FILE_MACHINE_* (in --json, then in text) and IMAGE_SUBSYSTEM_*.
_MACHINES = {
    0x8664: ("x64", "64-bit"),
    0x014C: ("x86", "32-bit"),
    0xAA64: ("arm64", "ARM64"),
    0x01C4: ("arm", "32-bit ARM"),
}
_PROGRAMS = {2: "gui", 3: "console"}


def _would(e: KillExplanation, sig: str, unsure: bool, close_end_ms: int) -> str:
    """The line on the send as a whole. `unsure`: only the attempt tells whether the first method works."""
    if not e.ok:
        hint = _hint(e.reason, sig)
        if hint is not None:
            return f"Would fail: {hint}"
        if e.status == "protected-match":
            return f"Would fail: it is {_critical_text(e.win32_error)}. --allow-critical signals it all the same."
        line = f"Would fail: {_native.status_text(_native.status_names().index(e.status))}"
        if e.reason is not None:
            line += f": {_native.reason_text(_native.reason_names().index(e.reason))}"
        if e.win32_error:
            line += f" (win32 error {e.win32_error})"
        return line + "."
    line = f"Would {'try to send' if unsure else 'send'} {sig} with: {e.method or 'none'}."
    if e.sent_break:
        line += " Not SIGINT, which it ignores (--break-if-ctrl-c-ignored)."
    elif e.ctrl_c_ignored:
        line += " Nothing would happen: use -SIGBREAK, or --break-if-ctrl-c-ignored."
    if e.gui_program and (e.sent_break or not e.ctrl_c_ignored):
        line += (
            " Unless this GUI program set up a Ctrl handler of its own, Windows would end it at once, without asking"
            " it to save: -SIGTERM asks it to close."
        )
    if e.requested:
        line += " The app may still refuse."
    if close_end_ms:
        line += f" Then its process would be ended, once its handler returns or after {close_end_ms} ms."
    return line


def _run_explain(pid: int, sig: str, options: dict[str, object], as_json: bool) -> int:
    """--explain: what the send would do (wk_explain); nothing is sent."""
    allowed = options.pop("allow_terminate")
    methods = options.pop("methods", None)
    request = _prepare(pid, sig, wait=None, methods=methods, trace=False, tree=False, **options)
    # As the executable: the terminate flag is --allow-terminate's, not what naming SIGKILL sets in kill().
    request.flags = request.flags & ~_FLAG_ALLOW_TERMINATE | (_FLAG_ALLOW_TERMINATE if allowed else 0)
    e = _explain(pid, request)
    would = "SIGBREAK" if e.sent_break else sig
    checks = {"kernel32": e.kernel32, "helper": e.helper, "window": e.window, "terminate": e.terminate}
    machine = _MACHINES.get(e.machine)
    code = _exit_code(e.status)
    if as_json:
        data = {
            "sent": False,
            "pid": pid,
            "signal": sig,
            "would_send": would if e.ok else None,
            "status": e.status,
            "method": e.method,
            "reason": e.reason,
            "win32_error": e.win32_error,
            "machine": machine[0] if machine else None,
            "program": _PROGRAMS.get(e.subsystem),
            "ctrl_c_ignored": e.ignores_ctrl_c,
            "others_on_console": "not-checked",
            "methods": {name: dataclasses.asdict(c) for name, c in checks.items()},
        }
        print(json.dumps(data, separators=(",", ":")))
    else:
        _print_explain(pid, e, would, checks, machine, request.close_end_ms)
    return code


def _print_explain(
    pid: int,
    e: KillExplanation,
    would: str,
    checks: dict[str, KillMethodCheck],
    machine: tuple[str, str] | None,
    close_end_ms: int,
) -> None:
    """--explain's text output."""
    # All not tried, and nothing known of it: it doesn't exist, or can't be opened.
    opened = any(c.check != "not-tried" for c in checks.values()) or e.machine != 0 or e.subsystem != 0
    if opened:
        program = {2: "GUI program", 3: "console program"}.get(e.subsystem, "program")
        ctrl_c = {None: "Whether it ignores Ctrl+C can't be read.", True: "It ignores Ctrl+C."}.get(
            e.ignores_ctrl_c, "It doesn't ignore Ctrl+C."
        )
        print(f"PID {pid}: {machine[1] + ' ' if machine else ''}{program}. {ctrl_c}")
    unsure = e.method is not None and checks[e.method].check == "unsure"
    print(_would(e, would, unsure, close_end_ms))
    if opened:
        first = True
        for name, c in checks.items():
            if c.check in ("passed", "unsure"):
                then = "first" if first else "if those before it fail"
                only = "; only the attempt tells whether it works" if c.check == "unsure" else ""
                print(f"  {name:<10} would be tried {then}{only}")
                first = False
            elif c.check == "refused" and (c.reason is not None or c.win32_error == 0):
                print(f"  {name:<10} would not send ({c.reason or 'not-supported'})")
            elif c.check == "refused":
                print(f"  {name:<10} would fail (win32 error {c.win32_error})")
            else:
                print(f"  {name:<10} not enabled")
        print("Others on its console: not checked.")
    print("Nothing was sent.")


def _run_one(
    pid: int, sig: str, wait_ms: int | None, force_after_ms: int | None, options: dict[str, object], as_json: bool
) -> int:
    allowed = options.pop("allow_terminate")
    wait = None if wait_ms is None else wait_ms / 1000
    if sig == "SIGKILL" and not allowed:
        # As the executable: sent without the terminate flag that naming SIGKILL sets in kill, so the library
        # refuses it, with --method and --trace as given.
        request = _prepare(
            pid,
            sig,
            wait=wait,
            tree=False,
            methods=options.pop("methods", None),
            trace=options.pop("trace", False),
            **options,  # type: ignore[arg-type,unused-ignore]
        )
        request.flags &= ~_FLAG_ALLOW_TERMINATE
        result = _send(pid, request)
    else:
        result = kill(pid, sig, wait=wait, reject=False, **options)  # type: ignore[arg-type]
    return _report_one(result, wait_ms, force_after_ms, as_json)


def _report_one(result: KillResult, wait_ms: int | None, force_after_ms: int | None, as_json: bool) -> int:
    """One process's send, and with --wait what became of it, as the exe reports it. Returns the exit code."""
    code = _exit_code(result.status)
    if _not_ended(result) or (wait_ms is not None and result.ok and result.exited is False):
        code = _STILL_RUNNING
    if as_json:
        print(_json(result, result.ok))
        return code
    _report(result)
    if wait_ms is not None and result.ok and not _not_ended(result):
        _report_wait(result, wait_ms, force_after_ms)
    elif wait_ms is not None and not result.ok:
        print(f"--wait not applied: the signal was not sent (status {_status_text(result.status)}).", file=sys.stderr)
    return code


def _report_match(entry: KillResult, wait_ms: int | None, force_after_ms: int | None, as_json: bool) -> int:
    """One match of a search's send, reported as one PID. One that exited before its signal is done, as in a tree."""
    if entry.status != "no-such-process":
        return _report_one(entry, wait_ms, force_after_ms, as_json)
    if as_json:
        _report_one(entry, None, None, as_json)
    else:
        print(f"Process {entry.pid} has already exited.")
    return 0


def _read_stdin_pids() -> list[int] | None:
    """The PIDs on stdin, separated by white space, as the exe reads them; None, with a message, for anything else or
    none. Not echoed: stdin can hold terminal escapes."""
    stdin = sys.stdin if sys.stdin is not None else io.StringIO()
    # What has come so far, not waiting for more (read1): it stops at the first bad word, or past the cap, as the exe.
    buffer = getattr(stdin, "buffer", None)  # none in an io.StringIO, from main(argv) in code
    read = buffer.read1 if isinstance(buffer, io.BufferedIOBase) else lambda n: stdin.read(n).encode("utf-8", "replace")
    pids: dict[int, None] = {}  # each once, in order
    rest = b""
    while True:
        chunk = read(65536)
        words = re.split(rb"[ \t\r\n]+", rest + chunk)
        rest = words.pop()[:11] if chunk else b""  # may go on in the next chunk; past 10 bytes it's refused anyway
        for word in words:
            if not word:
                continue
            value = int(word) if len(word) <= 10 and word.isdigit() else 0
            if value == 0 or value > 0xFFFFFFFF or value & 3:
                _usage("Invalid pid on stdin: each must be a number above 0 that 4 divides.")
                return None
            if value not in pids and len(pids) == _MAX_STDIN_PIDS:
                _usage(f"Too many pids on stdin: at most {_MAX_STDIN_PIDS}.")
                return None
            pids[value] = None
        if not chunk:
            break
    if not pids:
        _usage("No pid on stdin.")
        return None
    return list(pids)


def _search_json(
    status: str,
    sig: str,
    unopened: int,
    pids: list[int],
    results: list[Any],
    ok: bool,
    win32_error: int | None = 0,
) -> str:
    """The one JSON object of a search or of PIDs from stdin. win32_error None: not known."""
    data = {
        "list_status": status,
        "signal": sig,
        "unopened": unopened,
        "win32_error": win32_error,
        "matches": pids,
        "results": results,
        "ok": ok,
    }
    return json.dumps(data, separators=(",", ":"))


def _is_wow64() -> bool:
    """Whether this is a 32-bit Python on 64-bit Windows, as the exe asks: IsWow64Process, not an environment variable
    that a cleaned environment lacks."""
    if sys.platform != "win32":  # tells mypy
        return False
    kernel32 = ctypes.WinDLL("kernel32")
    kernel32.GetCurrentProcess.restype = ctypes.c_void_p
    kernel32.IsWow64Process.argtypes = [ctypes.c_void_p, ctypes.POINTER(ctypes.c_int)]
    wow64 = ctypes.c_int()
    return bool(kernel32.IsWow64Process(kernel32.GetCurrentProcess(), ctypes.byref(wow64))) and bool(wow64.value)


def _refuse(status: str, sig: str, as_json: bool, win32_error: int | None = None, by_environment: bool = False) -> int:
    """Why nothing was sent, when the library refused the search or the PIDs. win32_error None: the library gave only a
    status."""
    if as_json:
        print(_search_json(status, sig, 0, [], [], False, win32_error))
    elif status == "protected-match":
        why = f" (win32 error {win32_error})" if win32_error else ""
        print(
            "Error: one of the processes is windows-kill itself, a program that started it, PID 0 or 4 (System: "
            "Windows' web server, http.sys, listens as PID 4), or a critical system process, whose end crashes "
            f"Windows, or Windows can't say whether it is critical{why}. Nothing was sent: --allow-critical takes a "
            "process that is or may be critical.",
            file=sys.stderr,
        )
    elif status == "ancestors-unknown":
        print(
            "Error: can't tell who started windows-kill: an MSYS2 or Cygwin program above it (Git Bash) has a parent "
            "that has exited, so a process found could be one that started it. Nothing was sent. "
            "--allow-unknown-ancestors searches all the same.",
            file=sys.stderr,
        )
    elif status == "system" and by_environment and _is_wow64():
        print(
            "Error: a 32-bit windows-kill can't read the environment of 64-bit processes: use the x64 or ARM64 one. "
            "Nothing was sent.",
            file=sys.stderr,
        )
    else:
        print(f"Error: can't look for the processes: {_status_text(status)}. Nothing was sent.", file=sys.stderr)
    return _exit_code(status)


def _send_found(
    search: dict[str, Any],
    all_matches: bool,
    allow_unknown: bool,
    sig: str,
    wait_ms: int | None,
    options: dict[str, object],
) -> KillTreeResult:
    """A search's send (kill_matching's wk_send_matching): every match first, then one wait for all of them."""
    allowed = options.pop("allow_terminate")
    request = _prepare(
        4,
        sig,
        wait=None if wait_ms is None else wait_ms / 1000,
        tree=False,
        methods=options.pop("methods", None),
        trace=options.pop("trace", False),
        **options,  # type: ignore[arg-type,unused-ignore]
    )
    request.pid = 0  # 4 above only passes the PID checks: no PID is given
    if sig == "SIGKILL" and not allowed:
        request.flags &= ~_FLAG_ALLOW_TERMINATE  # as for one PID: each match refused, not ended
    # The port as kill_matching passes it: 0 for any.
    return _send_matching(request, {**search, "port": _check_search(**search)}, all_matches, allow_unknown)


def _check_trees(pids: list[int], found: list[MatchedProcess], allow_unknown: bool, held: list[MatchedProcess]) -> str:
    """Before the first of several trees is signaled: "protected-match" if a process in any of them is critical, or why
    one couldn't be listed. `found`: a search's matches; else each PID is opened here. What it opens goes to `held`:
    kept until the last send, so that no PID checked here can be reused."""
    listed: list[int] = []
    for i, pid in enumerate(pids):
        root = found[i]._handle if found else _native.open_process(pid)[1]
        if not root:
            continue  # nothing can be sent to it either: its send says why
        if not found:
            held.append(MatchedProcess(pid, root))
        status, below, _ = _native.open_descendants(root)
        held += [MatchedProcess(child, handle) for child, handle in below]
        if status != _native.WK_OK:
            return _status_name(status)
        listed += [child for child, _ in below]
    return _status_name(_native.check_not_protected(listed, allow_unknown, False))


def _run_many(
    search: dict[str, Any] | None,
    all_matches: bool,
    allow_unknown: bool,
    sig: str,
    tree: bool,
    children: bool,
    wait_ms: int | None,
    force_after_ms: int | None,
    options: dict[str, object],
    as_json: bool,
    pids_only: bool,
    ok_if_missing: bool,
    steps: list[tuple[str, int]],
) -> int:
    """A search, or (search None) PIDs from stdin: the processes, then the signal to each as to one PID. Returns the
    exit code: as --tree's, the first failure's (--ok-if-missing: of those that aren't a missing process), or 0.
    --json's "ok" doesn't depend on --ok-if-missing."""
    allow_critical = bool(options.get("allow_critical"))
    found: list[MatchedProcess] = []
    in_trees: list[MatchedProcess] = []
    sent: KillTreeResult | None = None
    unopened = 0
    try:
        if search is None:
            pids = _read_stdin_pids()
            if pids is None:
                return _USAGE
            listed: str = _status_name(_native.check_not_protected(pids, allow_unknown, allow_critical))
            if listed != "ok":
                return _refuse(listed, sig, as_json)
        elif sig != "0" and not (tree or children or steps):
            sent = _send_found(search, all_matches, allow_unknown, sig, wait_ms, dict(options))
            listed, unopened, pids = sent.list_status, sent.unopened, [p.pid for p in sent.processes]
        else:
            # -0, --escalate, --tree and --descendants-only, which wk_send_matching doesn't do: held while sent.
            listed, found, unopened = _find(
                **search, allow_unknown_ancestors=allow_unknown, allow_critical=allow_critical
            )
            pids = [m.pid or 0 for m in found]
            if len(found) > 1 and not all_matches:
                listed = "several-matches"  # wk_open_matching's rule without WK_MATCH_ALL, which _find sets
        if listed == "several-matches":
            if as_json:
                print(_search_json(listed, sig, unopened, pids, [], False))
            else:
                which = " ".join(str(pid) for pid in pids)
                print(
                    f"Error: {len(pids)} processes match: {which}. Nothing was sent: --all signals all of them.",
                    file=sys.stderr,
                )
            return _exit_code(listed)
        if listed not in ("ok", "no-such-process", "permission"):
            return _refuse(
                listed,
                sig,
                as_json,
                sent.win32_error if sent is not None else None,
                search is not None and search["env_name"] is not None,
            )
        if not pids:
            listed = "permission" if unopened else "no-such-process"
            if as_json:
                print(_search_json(listed, sig, unopened, [], [], False))
            elif unopened:
                print(f"Error: {unopened} matching process(es) can't be opened by this process.", file=sys.stderr)
            else:
                print("Error: no process matches.", file=sys.stderr)
            return _unless_missing(_exit_code(listed), ok_if_missing)
        # Each tree is its own call below, which checks only itself; --escalate is one call for all of them.
        if sig != "0" and (tree or children) and not steps and not allow_critical:
            checked = _check_trees(pids, found, allow_unknown, in_trees)
            if checked != "ok":
                return _refuse(checked, sig, as_json)

        code = 0
        all_done = True
        if unopened:
            if not as_json:
                missed = "waited for" if sig == "0" and wait_ms is not None else "signaled"
                print(
                    f"Error: {unopened} matching process(es) can't be opened by this process and won't be {missed}.",
                    file=sys.stderr,
                )
            code = _exit_code("permission")
        if steps:
            return _run_escalate(
                pids, found, steps, tree, children, options, as_json, True, ok_if_missing, unopened=unopened
            )
        results: list[Any] = []
        exit_wait = sig == "0" and wait_ms is not None  # one wait for all, not one each
        if exit_wait:
            for one, data in _run_exit_wait(pids, found, tree, children, wait_ms or 0, as_json):
                results.append(data)
                code = code or one
        for i, pid in enumerate([] if exit_wait else pids):
            with contextlib.redirect_stdout(io.StringIO()) if as_json else contextlib.nullcontext() as out:
                if sent is not None:
                    one = _report_match(sent.processes[i], wait_ms, force_after_ms, as_json)
                elif sig == "0":
                    one = _run_exists(pid, as_json, pids_only, found[i]._handle if found else None)
                elif tree or children:
                    one = _run_tree(pid, sig, tree, wait_ms, force_after_ms, dict(options), as_json)
                else:
                    one = _run_one(pid, sig, wait_ms, force_after_ms, dict(options), as_json)
            if out is not None:
                results.append(json.loads(out.getvalue()))
            all_done = all_done and one == 0
            if code == 0:
                code = _unless_missing(one, ok_if_missing)
        if code == 0 and sent is not None and not sent.ok:  # the library's rule: with the rest fine, one still runs
            code = _STILL_RUNNING
        if as_json:
            print(_search_json("ok", sig, unopened, pids, results, code == 0 and all_done))
        return code
    finally:
        for process in found + in_trees:
            process.close()


def _run_tree(
    pid: int,
    sig: str,
    include_root: bool,
    wait_ms: int | None,
    force_after_ms: int | None,
    options: dict[str, object],
    as_json: bool,
) -> int:
    allowed = options.pop("allow_terminate")
    end_prompt = bool(options.pop("end_batch_prompt", False))
    options.pop("allow_console_wide", None)
    options.pop("close_ends_process", None)
    wait = None if wait_ms is None else wait_ms / 1000
    if sig == "SIGKILL" and not allowed:
        # As the executable: the tree is listed and each process refused, without the terminate flag that
        # naming SIGKILL sets in kill_tree.
        request = _prepare(
            pid,
            sig,
            wait=wait,
            descendants_only=not include_root,
            end_batch_prompt=end_prompt,
            tree=True,
            methods=options.pop("methods", None),
            trace=options.pop("trace", False),
            **options,  # type: ignore[arg-type,unused-ignore]
        )
        request.flags &= ~_FLAG_ALLOW_TERMINATE
        result = _finish_tree(_tree(pid, request), False, include_root)
    else:
        result = kill_tree(
            pid,
            sig,
            descendants_only=not include_root,
            end_batch_prompt=end_prompt,
            wait=wait,
            reject=False,
            **options,  # type: ignore[arg-type]
        )
    code = 0
    if result.list_status != "ok":
        code = _exit_code(result.list_status)
    elif result.unopened:
        code = _exit_code("permission")
    elif not result.processes:
        code = _exit_code("no-such-process")
    for entry in result.processes:
        if code == 0 and not entry.skipped and entry.status != "no-such-process":
            code = _STILL_RUNNING if _not_ended(entry) else _exit_code(entry.status)
    if code == 0 and not result.ok:  # the library's rule: with the rest fine, one is still running
        code = _STILL_RUNNING
    if as_json:
        print(_json(result, code == 0))
        return code

    if result.list_status == "no-such-process" and not include_root:
        print(f"Error: process {pid} has no child processes, or doesn't exist.", file=sys.stderr)
    elif result.list_status == "protected-match":
        print(
            f"Error: the tree of {pid} has {_critical_text(result.win32_error)}. Nothing was sent: "
            "--allow-critical signals it all the same.",
            file=sys.stderr,
        )
    elif result.list_status != "ok":
        print(f"Error: can't signal the tree of {pid} ({result.list_status}); nothing sent.", file=sys.stderr)
    if result.unopened:
        print(
            f"Error: {result.unopened} child process(es) can't be opened by this process and won't be signaled.",
            file=sys.stderr,
        )
    for entry in result.processes:
        if entry.skipped:
            print(
                f"Skipped process {entry.pid} (cmd.exe with child processes): it goes on when they exit; given {sig} "
                'it would ask "Terminate batch job (Y/N)?" and wait.'
            )
            if entry.forced:
                print(
                    f"Ending process {entry.pid}: a child of it ended by Ctrl+C, so it was waiting at "
                    '"Terminate batch job (Y/N)?".'
                )
        elif entry.status == "no-such-process":
            print(f"Process {entry.pid} has already exited.")
        elif _late(entry):
            print(f"Process {entry.pid} was started during the call by one that was ended: ending it.")
        else:
            _report(entry)
    if wait_ms is not None:
        for entry in result.processes:
            if entry.exited is not None:  # a skipped cmd.exe is never forced at force_after_ms
                _report_wait(entry, wait_ms, None if entry.skipped or _late(entry) else force_after_ms)
    return code


def _run_service(
    name: str, wait_ms: int | None, force_after_ms: int | None, options: dict[str, object], as_json: bool
) -> int:
    r = stop_service(
        name,
        wait=None if wait_ms is None else wait_ms / 1000,
        force_after=None if force_after_ms is None else force_after_ms / 1000,
        reject=False,
        ctrl_c_exit_code=bool(options.get("ctrl_c_exit_code")),
        trace=bool(options.get("trace")),
    )
    code = _exit_code(r.status) if not r.ok else 0
    if r.ok and wait_ms is not None:
        code = 0 if r.exited else _STILL_RUNNING
    if as_json:
        print(
            json.dumps(
                {
                    "ok": r.ok,
                    "requested": r.status == "requested",
                    "service": name,
                    "pid": r.pid,
                    "method": r.method,
                    "status": r.status,
                    "win32_error": r.win32_error,
                    "exited": r.exited,
                    "forced": r.forced,
                },
                separators=(",", ":"),
            )
        )
        return code
    if not r.ok:
        print(
            f"Error: could not stop service {name}: {_status_text(r.status)} (win32 error {r.win32_error}).",
            file=sys.stderr,
        )
        if r.forced:  # ended at force_after, then the wait for the stop failed
            print(f"Service {name} had not stopped after {force_after_ms} ms: its process was ended.", file=sys.stderr)
        return code
    print(f"Stop requested. service: {name} | pid: {r.pid}")
    if r.win32_error:  # asked, but with no answer (see wk_stop_service), or the forced end failed
        what = {1053: "did not answer the stop in time", 109: "ended its process while it handled the stop"}.get(
            r.win32_error, f"had not stopped after {force_after_ms} ms, and its process could not be ended"
        )
        print(f"Service {name} {what} (win32 error {r.win32_error}).", file=sys.stderr)
        if r.win32_error in (1053, 109) and force_after_ms is not None and not r.forced and r.exited is False:
            print(
                "Nothing was ended: the service does not report that it is stopping in that process.", file=sys.stderr
            )
    if r.forced:
        print(f"Service {name} had not stopped after {force_after_ms} ms: its process was ended.")
    if wait_ms is not None:
        if r.exited:
            print(f"Service {name} stopped.")
        else:
            print(f"Service {name} has not stopped after {wait_ms} ms.", file=sys.stderr)
    return code


def main(argv: Sequence[str] | None = None) -> int:
    """Runs the command with argv (sys.argv[1:] by default) and returns its exit code."""
    try:
        return _main(argv)
    except NativeLoadError as error:  # no library, or the wrong one: what to reinstall, not a traceback
        print(f"Error: {error}", file=sys.stderr)
        return _SYSTEM


def _main(argv: Sequence[str] | None) -> int:
    if sys.platform != "win32":  # kill() works here; the command's options and output are Windows'
        print("windows-kill: this command works on Windows only. Here, use kill.", file=sys.stderr)
        return 1
    # A service name the output's encoding lacks shows as "?", as windows-kill.exe prints it, not as a traceback after
    # the stop was asked for (stdout), or as \u0100 (stderr, which Python escapes). Both are None under pythonw.
    for stream in (sys.stdout, sys.stderr):
        if isinstance(stream, io.TextIOWrapper) and not stream.closed:
            stream.reconfigure(errors="replace")
    args = sys.argv[1:] if argv is None else list(argv)
    for i, arg in enumerate(args, 1):
        try:
            arg.encode("utf-16-le")
        except UnicodeEncodeError:  # a lone surrogate: as U+FFFD it could name another service
            return _usage(f"Argument {i} is not valid UTF-16.")
        if "\0" in arg:  # only main(argv) from code can pass one; C would read a text up to it
            return _usage(f"Argument {i} has a NUL in it.")
    if not args:
        return _usage("Not enough argument.")
    sig: str | None = None
    pid_text: str | None = None
    wait_ms: int | None = None
    force_after_ms: int | None = None
    close_end_ms = 0
    helper_timeout_ms = 0
    tree = children = as_json = explain = pids_only = quiet = False
    service: str | None = None
    search: dict[str, Any] = dict.fromkeys(
        ("name", "path", "directory", "command_line", "port", "env_name", "env_value")
    )
    all_matches = allow_unknown = ok_if_missing = False
    options: dict[str, object] = {"allow_terminate": False}
    steps: list[tuple[str, int]] = []
    rest = iter(args)
    for arg in rest:
        if arg == "-h":
            print(_version())
            print(_HELP)
            return 0
        if arg == "--version":
            print(_version())
            return 0
        if arg == "-l":
            if len(args) != 1:
                return _usage("-l goes alone, with no other argument.")
            print(_LIST)
            return 0
        if arg.startswith("--method="):
            names = arg[len("--method=") :].split(",")
            if not all(_native.method_from_name(name) for name in names):
                return _usage(f"Unknown method in {arg}.")
            options["methods"] = names
        elif arg == "--allow-console-wide":
            options["allow_console_wide"] = True
        elif arg == "--allow-end-session":
            options["allow_end_session"] = True
        elif arg == "--allow-thread-quit":
            options["allow_thread_quit"] = True
        elif arg == "--allow-critical":
            options["allow_critical"] = True
        elif arg == "--break-if-ctrl-c-ignored":
            options["break_if_ctrl_c_ignored"] = True
        elif arg == "--ctrl-c-exit-code":
            options["ctrl_c_exit_code"] = True
        elif arg == "--allow-terminate":
            options["allow_terminate"] = True
        elif arg.startswith("--wait="):
            wait_ms = _ms(arg[len("--wait=") :], 0, _MAX_WAIT_MS)
            if wait_ms is None:
                return _usage(f"Invalid {arg} (use 0 to {_MAX_WAIT_MS} milliseconds, or a unit: 500ms, 30s, 5m).")
        elif arg.startswith("--force-after="):
            force_after_ms = _ms(arg[len("--force-after=") :], 0, _MAX_WAIT_MS)
            if force_after_ms is None:
                return _usage(f"Invalid {arg} (use 0 to {_MAX_WAIT_MS} milliseconds, or a unit: 500ms, 30s, 5m).")
        elif arg.startswith("--escalate="):
            given_steps = _steps(arg[len("--escalate=") :])
            if given_steps is None:
                return _usage(
                    f"Invalid {arg} (each step is a signal's name and a time of 0 to {_MAX_WAIT_MS} milliseconds, or "
                    "with a unit, as in INT:2s,BREAK:3s,KILL; only KILL can go without)."
                )
            steps = given_steps
        elif arg == "--close-ends-process":
            close_end_ms = 5000
        elif arg.startswith("--close-ends-process="):
            value = _ms(arg[len("--close-ends-process=") :], 1, _MAX_CLOSE_END_MS)
            if value is None:
                return _usage(f"Invalid {arg} (use 1 to {_MAX_CLOSE_END_MS} milliseconds, or a unit: 500ms, 30s, 5m).")
            close_end_ms = value
        elif arg.startswith("--helper-timeout="):
            value = _ms(arg[len("--helper-timeout=") :], 1, _MAX_CLOSE_END_MS)
            if value is None:
                return _usage(f"Invalid {arg} (use 1 to {_MAX_CLOSE_END_MS} milliseconds, or a unit: 500ms, 30s, 5m).")
            helper_timeout_ms = value
        elif arg.startswith("--service="):
            service = arg[len("--service=") :]
            if not service:
                return _usage("--service needs a service name.")
        elif arg.startswith("--port="):
            search["port"] = _number(arg[len("--port=") :], 1, 65535)
            if search["port"] is None:
                return _usage(f"Invalid {arg} (use 1 to 65535).")
        elif arg.startswith(("--name=", "--path=", "--directory=", "--command-line=", "--env=")):
            option, _, given = arg.partition("=")
            if option == "--env" and search["env_name"] is not None:
                return _usage("--env can be given once: a search looks for one variable.")
            if not given:
                return _usage(f"{arg} needs a value.")
            search["env_name" if option == "--env" else option[2:].replace("-", "_")] = given
        elif arg == "--all":
            all_matches = True
        elif arg == "--allow-unknown-ancestors":
            allow_unknown = True
        elif arg == "--ok-if-missing":
            ok_if_missing = True
        elif arg == "--tree":
            tree = True
        elif arg == "--descendants-only":
            children = True
        elif arg == "--end-batch-prompt":
            options["end_batch_prompt"] = True
        elif arg == "--explain":
            explain = True
        elif arg == "--trace":
            options["trace"] = True
        elif arg == "--json":
            as_json = True
        elif arg == "--pids":
            pids_only = True
        elif arg == "--quiet":
            quiet = True
        elif arg.startswith("--"):  # every signal name has one dash
            return _usage(f"Unknown option {arg}. A value goes after =, as in --wait=5000.")
        elif arg.startswith("-") and arg != "-":  # - alone: PIDs from stdin, in place of the PID
            # -s NAME as POSIX kill takes it: a name, or 0. -s never means anything else.
            after_s = arg == "-s"
            text = next(rest, None) if after_s else arg[1:]
            if text is None:
                return _usage("-s needs a signal name, as in -s INT.")
            shown = f"-s {text}" if after_s else arg
            found = _signal_for(text)
            if text in _OLD_NUMBERS:
                number = text if after_s else arg
                return _usage(f"Signal type {shown} not supported: {number} is {_OLD_NUMBERS[text]}.")
            if found is not None and after_s and found != "0" and text[0] in "123456789":
                return _usage(
                    f"Signal type {shown} not supported: -s takes a name, as POSIX kill does (-s {found[3:]}), "
                    f"or 0. A number goes alone: {'-' + text}."
                )
            if found is None:
                return _usage(f"Signal type {shown} not supported.")
            if sig is not None:
                return _usage("Only one signal type can be given.")
            sig = found
        elif pid_text is not None:
            return _usage("Only one pid can be given.")
        else:
            pid_text = arg

    if steps:
        if sig or wait_ms is not None or force_after_ms is not None or close_end_ms or explain or service is not None:
            return _usage(
                "--escalate names its own signals and waits: not with a signal, --wait, --force-after, "
                "--close-ends-process, --explain or --service."
            )
        if len(steps) > _MAX_STEPS:
            return _usage(f"--escalate takes at most {_MAX_STEPS} steps.")
        kills = [name == "SIGKILL" for name, _ in steps]
        if any(kills[:-1]):
            return _usage("--escalate: KILL ends the process, so it can only be the last step.")
        # Before the first signal, not once the others have failed.
        methods: Any = options.get("methods", ["terminate"])
        if kills[-1] and not (options["allow_terminate"] and "terminate" in methods):
            return _usage(
                "--escalate: a KILL step needs --allow-terminate, and terminate in --method if that is given."
            )
        sig = steps[0][0]
    if explain and (
        service is not None or tree or children or options.get("end_batch_prompt") or options.get("trace") or sig == "0"
    ):  # --wait and --force-after are checked as for the send, below, then not used
        return _usage(
            "--explain is about one send, and sends nothing: not with --tree, --descendants-only, "
            "--end-batch-prompt, --service, --trace or -0."
        )
    searching = any(value is not None for value in search.values())
    from_stdin = pid_text == "-"
    if explain and (searching or from_stdin):
        return _usage("--explain explains one send to one pid: not with a search or -.")
    if searching and pid_text is not None:
        return _usage(
            "A search (--name, --port, --path, --directory, --command-line, --env) takes the place of the pid: give "
            "one or the other."
        )
    if all_matches and not searching:
        return _usage("--all is for a search: --name, --port, --path, --directory, --command-line or --env.")
    if allow_unknown and not searching and not from_stdin:
        return _usage("--allow-unknown-ancestors is for a search or pids from stdin (-).")
    if quiet and (as_json or pids_only):
        return _usage("--quiet prints no result: not with --json or --pids.")
    if pids_only and (as_json or sig != "0" or not searching or wait_ms is not None):
        return _usage(
            "--pids lists what a search finds: only with -0 and a search, and not with --json, which has the pids in "
            '"matches", or --wait.'
        )
    if quiet:  # as --json, whose text is for usage errors only, with the JSON dropped
        with contextlib.redirect_stdout(io.StringIO()):
            return _main(["--json" if arg == "--quiet" else arg for arg in args])
    if service is not None:
        allowed = {"allow_terminate", "trace", "ctrl_c_exit_code"}
        if (
            sig
            or pid_text
            or tree
            or children
            or close_end_ms
            or helper_timeout_ms
            or set(options) - allowed
            or options["allow_terminate"]
            or searching
            or all_matches
            or allow_unknown
            or ok_if_missing  # a service that isn't there is more likely a wrong name than nothing to stop
        ):
            return _usage(
                "--service takes no signal or pid, and of the options only --wait, --force-after, "
                "--ctrl-c-exit-code, --trace, --json and --quiet."
            )
        # As wk_stop_service checks its wait: for SIGTERM, with no options.
        problem, wait_ms = _check_options("SIGTERM", {}, 0, wait_ms, force_after_ms, False, False)
        if problem:
            return _refuse_options(problem, 0)
        return _run_service(service, wait_ms, force_after_ms, options, as_json)
    if sig is None or (pid_text is None and not searching):
        return _usage("Not enough argument.")
    many = searching or from_stdin
    pid = 0  # none for a search or PIDs from stdin
    if pid_text is not None and not many:
        digits = pid_text.lstrip("0") if pid_text.isascii() and pid_text.isdigit() else ""
        pid = int(digits) if 0 < len(digits) <= 10 else 0  # longer can't be a PID (and int() may refuse it)
        if not 0 < pid <= 0xFFFFFFFF:
            print(f"Invalid pid: {pid_text}", file=sys.stderr)
            return _USAGE
        if pid & 3:
            print(f"Invalid pid: {pid_text} (a Windows process ID never has its two low bits set)", file=sys.stderr)
            return _USAGE
        if pid == 4 and sig != "0":  # -0 only asks whether it exists
            print(
                f"Invalid pid: {pid_text} (the System process, which can't be signaled; http.sys, Windows' "
                "web server, listens on its ports as PID 4)",
                file=sys.stderr,
            )
            return _USAGE
    if sig == "0" and (
        ((tree or children) and wait_ms is None)
        or close_end_ms
        or helper_timeout_ms
        or force_after_ms is not None
        or set(options) - ({"allow_terminate", "allow_critical"} if many else {"allow_terminate"})
        or options["allow_terminate"]
        or ok_if_missing  # the exit code is -0's answer
    ):
        return _usage(
            "-0 only checks that the process exists, or with --wait waits for it to exit: no option but --wait (with "
            "it, --tree or --descendants-only), --json, --quiet and --pids goes with it, and --allow-critical "
            "with a search or -."
        )
    if tree and children:
        return _usage("--tree and --descendants-only can't be used together.")
    for name, step_ms in steps:
        problem, _ = _check_options(name, options, 0, step_ms, None, tree, children)
        if problem:
            return _refuse_options(problem, 0)
    if sig != "0" and not steps:  # -0's options are checked above, and it is no signal of the library's
        problem, wait_ms = _check_options(sig, options, close_end_ms, wait_ms, force_after_ms, tree, children)
        if problem:
            return _refuse_options(problem, close_end_ms)
    if force_after_ms is not None:
        options["force_after"] = force_after_ms / 1000
    if close_end_ms:
        options["close_ends_process"] = close_end_ms / 1000
    if helper_timeout_ms:
        set_helper_timeout(helper_timeout_ms / 1000)
    if searching and search["env_name"] is not None and "=" in search["env_name"]:
        # --env=NAME=VALUE: a name can't hold =, so the first one ends it. Neither part is ever echoed.
        search["env_name"], _, search["env_value"] = search["env_name"].partition("=")
        if not search["env_name"] or not search["env_value"]:
            return _usage("--env takes NAME or NAME=VALUE, both not empty (NAME alone for any value).")
    if many:
        return _run_many(
            search if searching else None,
            all_matches,
            allow_unknown,
            sig,
            tree,
            children,
            wait_ms,
            force_after_ms,
            options,
            as_json,
            pids_only,
            ok_if_missing,
            steps,
        )
    if steps:
        code = _run_escalate([pid], [], steps, tree, children, options, as_json, False, ok_if_missing)
        return _unless_missing(code, ok_if_missing)
    if explain:
        return _unless_missing(_run_explain(pid, sig, options, as_json), ok_if_missing)
    if sig == "0" and wait_ms is not None:
        [(code, data)] = _run_exit_wait([pid], [], tree, children, wait_ms, as_json)
        if as_json:
            print(json.dumps(data, separators=(",", ":")))
        return code
    if sig == "0":
        return _run_exists(pid, as_json)
    if tree or children:
        code = _run_tree(pid, sig, tree, wait_ms, force_after_ms, options, as_json)
    else:
        code = _run_one(pid, sig, wait_ms, force_after_ms, options, as_json)
    return _unless_missing(code, ok_if_missing)


if __name__ == "__main__":
    sys.exit(main())
