---
name: windows-signaling
description: How windows-kill delivers each signal on Windows (kernel32 thread, console helper, window close, terminate), what each architecture mix and console setup can reach, and which handler each runtime runs. Use when changing or explaining delivery behavior, a reason or status, signal semantics, or a claim in docs/signals.md.
---

# Windows signaling in windows-kill

Read the source of truth rather than this summary:

- `docs/architecture.md`, "How a send works": open and hold the handle, read the target, try the methods
  in order, wait and force, report.
- `src/core/dispatch.cpp`: the order of the delivery methods and the checks before each.
- `README.md`, "How it works": the architecture mixes and what the others lose.
- `docs/signals.md`: which handler each runtime runs for each signal. Its "Tested" table holds only what
  was run; "From the documentation, not tested here" is the rest.
- `include/windows_kill.h`: each signal, method, flag, reason and note, with its exact rules.

## The methods, briefly

- **kernel32:** a thread in the target at Windows' `CtrlRoutine`. Same architecture as the caller, or x64
  to a 32-bit target through `wk-helper-x86.exe`. Only this one avoids touching other processes on the
  console.
- **helper:** attaches to the target's console and raises the event for the whole console; used only when
  the target is alone there, or with `WK_FLAG_ALLOW_CONSOLE_WIDE`.
- **window:** `SIGTERM` posts `WM_CLOSE` to the target's own windows; a console program without one gets
  the close event (which needs the kernel32 method).
- **terminate:** `SIGKILL` only, with `WK_FLAG_ALLOW_TERMINATE`.

## Traps

- Ctrl+C to a process started with `CREATE_NEW_PROCESS_GROUP` and no console of its own may be ignored;
  the send still succeeds. The library reports it (`WK_NOTE_CTRL_C_IGNORED`) when it can read the flag.
- A program without a console (detached, or `consoleAllocationPolicy=detached`) can't get Ctrl+C or
  Ctrl+Break through the helper (`not-attached`).
- Handlers have limited time: see `docs/signals.md`, "How long a handler has".
- A status of `requested` (window close, WM_QUIT) means asked, not done: only a wait tells whether the
  process exited.

## Making a claim

A statement about what a runtime or Windows version does goes in the "Tested" table only after a real run
on Windows, with the windows-kill version, the Windows build and the target. Otherwise it goes under "From
the documentation", or is reported as not tested. Agent-driven runs follow `CLAUDE.md`'s process rules and
the `windows-test-debug` skill.
