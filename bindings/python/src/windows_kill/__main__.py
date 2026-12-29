"""The windows-kill command: `python -m windows_kill`, and the `windows-kill` script pip installs. Windows only.

The arguments of windows-kill.exe for a PID or a service, with its exit codes and --json output, through this package's
kill, kill_tree and stop_service. Not yet the searches (--name, --port, --path, --directory, --command-line, --all,
--allow-unknown-ancestors) or - (PIDs from stdin): it refuses those. The messages follow the exe's, but some errors are
worded differently. Unlike the exe, it doesn't turn on the debug privilege.
"""

from __future__ import annotations

import dataclasses
import io
import json
import sys
from collections.abc import Sequence

from . import _native
from ._api import (
    _FLAG_ALLOW_TERMINATE,
    _REASON_NAMES,
    _STATUS_NAMES,
    KillExplanation,
    KillMethodCheck,
    KillReason,
    KillResult,
    KillTreeResult,
    _describe,
    _explain,
    _finish_tree,
    _prepare,
    _send,
    _tree,
    kill,
    kill_tree,
    set_helper_timeout,
    stop_service,
)
from ._native import NativeLoadError
from ._version import LIBRARY_VERSION

# What follows the dash of -SIGNAL, or the argument of -s: a number as written (2, not 02), or a name, which
# _signal_for takes in any case, with or without SIG, as POSIX kill does.
_NUMBERS = {"0": "0", "21": "SIGBREAK", "2": "SIGINT", "15": "SIGTERM", "9": "SIGKILL"}
_NAMES = ("SIGBREAK", "SIGINT", "SIGCLOSE", "SIGSHUTDOWN", "SIGTERM", "SIGKILL")
# Numbers that name another signal elsewhere (and were ours before 4.0.0-beta.22): refused, with what to use.
_OLD_NUMBERS = {
    "1": "SIGHUP on Linux and macOS; for Ctrl+Break use -SIGBREAK or -21",
    "3": "SIGQUIT on Linux and macOS; the nearest here is Ctrl+Break, -SIGBREAK. The console close event is -SIGCLOSE",
    "6": "SIGABRT on Linux and macOS; for the shutdown event use -SIGSHUTDOWN",
}


def _signal_for(text: str) -> str | None:
    if text in _NUMBERS:
        return _NUMBERS[text]
    if not text.isascii():  # str.upper() turns some other letters into ASCII ones (U+017F into "S")
        return None
    upper = text.upper()
    name = upper[3:] if upper.startswith("SIG") else upper
    return f"SIG{name}" if name and f"SIG{name}" in _NAMES else None


_METHODS = ("helper", "kernel32", "window", "terminate")
_EXIT_CODES = {
    "ok": 0,
    "requested": 0,
    "invalid-argument": 2,
    "no-such-process": 3,
    "permission": 4,
    "not-attached": 5,
    "method-unavailable": 6,
    "system": 7,
}
_USAGE = 1
_STILL_RUNNING = 8
_MAX_WAIT_MS = 3_600_000
_MAX_CLOSE_END_MS = 3_600_000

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
                     otherwise. Only --json goes with it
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
  --break-if-ctrl-c-ignored  with -SIGINT, send Ctrl+Break instead to a
                     process that ignores Ctrl+C. One without a Ctrl+Break handler
                     is ended at once, with no cleanup; PowerShell stops in its
                     debugger instead (end it with -SIGCLOSE or -SIGTERM)
  --wait=MS          after a successful send or request, wait up to MS (at most 3600000)
                     for the process to exit; exit 8 if it is still running
  --force-after=MS   if the process is still running MS after the signal, end it
                     (TerminateProcess), then wait for it to exit. --wait defaults
                     to MS + 5000. With --tree, MS counts from the last send, and
                     it ends each process the signal reached, except a skipped
                     cmd.exe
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
  --explain          say what the send would do and why, and send nothing: is the
                     process there, does it ignore Ctrl+C, which methods would be
                     tried. Exit 0 if nothing seen would stop the send, or else the
                     code it would fail with (3, 4, 6 or 7). No promise: the process
                     can change. --wait and --force-after are checked as for the send,
                     then not used. Not with --tree, --descendants-only,
                     --end-batch-prompt, --service, --trace, -0, a search or -
  --trace            print each delivery attempt to stderr
  --json             print the result as one JSON object, for scripts; the exit
                     code is the same. "signal" is the one asked for: SIGINT, with
                     "sent_break": true, when Ctrl+Break went instead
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


def _ms(text: str, low: int, high: int) -> int | None:
    """Milliseconds from digits only, as the exe takes them."""
    if not text.isascii() or not text.isdigit() or len(text) > 9:
        return None
    value = int(text)
    return value if low <= value <= high else None


def _usage(message: str) -> int:
    print(f"{message} Use -h for help.", file=sys.stderr)
    return _USAGE


def _json(value: KillResult | KillTreeResult, ok: bool) -> str:
    data = dataclasses.asdict(value)
    data["ok"] = ok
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
    elif (hint := _hint(result.reason, result.signal)) is not None:
        print(f"Error: {hint}", file=sys.stderr)
    elif result.status != "method-unavailable" and result.pid != 0:  # pid 0: a tree's entry for no process
        print(f"Error: {_status_text(result.status)} (win32 error {result.win32_error})", file=sys.stderr)
    else:
        print(f"Error: {_describe(result)}.", file=sys.stderr)


def _status_text(status: str) -> str:
    """The library's wk_status_string, as the exe prints it."""
    return _native.status_text(_STATUS_NAMES.index(status))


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


def _run_exists(pid: int, as_json: bool) -> int:
    """-0: whether the process exists; nothing is sent."""
    result = dataclasses.replace(kill(pid, 0, reject=False), signal="0", method=None)
    if as_json:
        print(_json(result, result.ok))
    elif result.ok:
        print(f"Process {pid} exists.")
    elif result.status == "permission":
        print(
            f"Process {pid} exists, but this account can't open it (win32 error {result.win32_error}).", file=sys.stderr
        )
    else:
        _report(result)
    return _EXIT_CODES[result.status]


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
        line = f"Would fail: {_native.status_text(_STATUS_NAMES.index(e.status))}"
        if e.reason is not None:
            line += f": {_native.reason_text(_REASON_NAMES.index(e.reason))}"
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
    code = _EXIT_CODES[e.status]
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
    code = _EXIT_CODES[result.status]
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
        code = _EXIT_CODES[result.list_status]
    elif result.unopened:
        code = _EXIT_CODES["permission"]
    elif not result.processes:
        code = _EXIT_CODES["no-such-process"]
    for entry in result.processes:
        if code == 0 and not entry.skipped and entry.status != "no-such-process":
            code = _STILL_RUNNING if _not_ended(entry) else _EXIT_CODES[entry.status]
    if code == 0 and wait_ms is not None and any(p.exited is False for p in result.processes):
        code = _STILL_RUNNING
    if as_json:
        print(_json(result, code == 0))
        return code

    if result.list_status == "no-such-process" and not include_root:
        print(f"Error: process {pid} has no child processes, or doesn't exist.", file=sys.stderr)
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
    try:
        r = stop_service(
            name,
            wait=None if wait_ms is None else wait_ms / 1000,
            force_after=None if force_after_ms is None else force_after_ms / 1000,
            reject=False,
            ctrl_c_exit_code=bool(options.get("ctrl_c_exit_code")),
            trace=bool(options.get("trace")),
        )
    except NativeLoadError as error:
        print(f"Error: {error}", file=sys.stderr)
        return _EXIT_CODES["system"]
    code = _EXIT_CODES.get(r.status, 0) if not r.ok else 0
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
    if not args:
        return _usage("Not enough argument.")
    sig: str | None = None
    pid_text: str | None = None
    wait_ms: int | None = None
    force_after_ms: int | None = None
    close_end_ms = 0
    helper_timeout_ms = 0
    tree = children = as_json = explain = False
    service: str | None = None
    options: dict[str, object] = {"allow_terminate": False}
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
            if not all(name in _METHODS for name in names):
                return _usage(f"Unknown method in {arg}.")
            options["methods"] = names
        elif arg == "--allow-console-wide":
            options["allow_console_wide"] = True
        elif arg == "--allow-end-session":
            options["allow_end_session"] = True
        elif arg == "--allow-thread-quit":
            options["allow_thread_quit"] = True
        elif arg == "--break-if-ctrl-c-ignored":
            options["break_if_ctrl_c_ignored"] = True
        elif arg == "--ctrl-c-exit-code":
            options["ctrl_c_exit_code"] = True
        elif arg == "--allow-terminate":
            options["allow_terminate"] = True
        elif arg.startswith("--wait="):
            wait_ms = _ms(arg[len("--wait=") :], 0, _MAX_WAIT_MS)
            if wait_ms is None:
                return _usage(f"Invalid {arg} (use 0 to {_MAX_WAIT_MS} milliseconds).")
        elif arg.startswith("--force-after="):
            force_after_ms = _ms(arg[len("--force-after=") :], 0, _MAX_WAIT_MS)
            if force_after_ms is None:
                return _usage(f"Invalid {arg} (use 0 to {_MAX_WAIT_MS} milliseconds).")
        elif arg == "--close-ends-process":
            close_end_ms = 5000
        elif arg.startswith("--close-ends-process="):
            value = _ms(arg[len("--close-ends-process=") :], 1, _MAX_CLOSE_END_MS)
            if value is None:
                return _usage(f"Invalid {arg} (use 1 to {_MAX_CLOSE_END_MS} milliseconds).")
            close_end_ms = value
        elif arg.startswith("--helper-timeout="):
            value = _ms(arg[len("--helper-timeout=") :], 1, _MAX_CLOSE_END_MS)
            if value is None:
                return _usage(f"Invalid {arg} (use 1 to {_MAX_CLOSE_END_MS} milliseconds).")
            helper_timeout_ms = value
        elif arg.startswith("--service="):
            service = arg[len("--service=") :]
            if not service:
                return _usage("--service needs a service name.")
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
        elif arg.startswith("--"):  # every signal name has one dash
            return _usage(f"Unknown option {arg}. A value goes after =, as in --wait=5000.")
        elif arg.startswith("-"):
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
            if found is not None and after_s and found != "0" and text in _NUMBERS:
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

    if explain and (
        service is not None or tree or children or options.get("end_batch_prompt") or options.get("trace") or sig == "0"
    ):  # --wait and --force-after are checked as for the send, below, then not used
        return _usage(
            "--explain is about one send, and sends nothing: not with --tree, --descendants-only, "
            "--end-batch-prompt, --service, --trace or -0."
        )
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
        ):
            return _usage(
                "--service takes no signal or pid, and of the options only --wait, --force-after, "
                "--ctrl-c-exit-code, --trace and --json."
            )
        if force_after_ms is not None:
            if wait_ms is None:
                wait_ms = force_after_ms + 5000  # as the library's default, past --wait's one-hour cap
            elif wait_ms < force_after_ms:
                return _usage("--wait can't be less than --force-after.")
        return _run_service(service, wait_ms, force_after_ms, options, as_json)
    if sig is None or pid_text is None:
        return _usage("Not enough argument.")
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
        tree
        or children
        or close_end_ms
        or helper_timeout_ms
        or wait_ms is not None
        or force_after_ms is not None
        or set(options) - {"allow_terminate"}
        or options["allow_terminate"]
    ):
        return _usage("-0 only checks that the process exists: no option but --json goes with it.")
    if close_end_ms and sig != "SIGCLOSE":
        return _usage("--close-ends-process applies to -SIGCLOSE only.")
    if tree and children:
        return _usage("--tree and --descendants-only can't be used together.")
    if options.get("end_batch_prompt") and not (tree or children):
        return _usage("--end-batch-prompt is for --tree and --descendants-only.")
    if (tree or children) and close_end_ms:
        return _usage("--close-ends-process can't be used with --tree or --descendants-only.")
    if (tree or children) and options.get("allow_console_wide"):
        return _usage("--tree and --descendants-only signal each process alone: not with --allow-console-wide.")
    if force_after_ms is not None:
        if sig == "SIGKILL":
            return _usage("--force-after doesn't apply to -SIGKILL.")
        if wait_ms is None:
            wait_ms = force_after_ms + 5000  # as the library's default, past the one-hour cap of --wait itself
        elif wait_ms < force_after_ms:
            return _usage("--wait can't be less than --force-after.")
        options["force_after"] = force_after_ms / 1000
    if close_end_ms:
        options["close_ends_process"] = close_end_ms / 1000
    try:
        if helper_timeout_ms:
            set_helper_timeout(helper_timeout_ms / 1000)
        if explain:
            return _run_explain(pid, sig, options, as_json)
        if sig == "0":
            return _run_exists(pid, as_json)
        if tree or children:
            return _run_tree(pid, sig, tree, wait_ms, force_after_ms, options, as_json)
        return _run_one(pid, sig, wait_ms, force_after_ms, options, as_json)
    except NativeLoadError as error:  # no library, or the wrong one: what to reinstall, not a traceback
        print(f"Error: {error}", file=sys.stderr)
        return _EXIT_CODES["system"]


if __name__ == "__main__":
    sys.exit(main())
