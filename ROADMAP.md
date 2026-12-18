# Roadmap

What windows-kill plans for the next year or so, and what it won't do. Plans change; [GOVERNANCE.md](GOVERNANCE.md) says how they're decided, and the [CHANGELOG](CHANGELOG.md) says what shipped.

## 4.0.0

The first stable release of the rewrite: the C library, the command line, and the npm, Python, Rust, Go, .NET, Java and PowerShell packages, all released together and equally supported. It ships once the binaries are signed through SignPath. After 4.0.0 the API follows semantic versioning: no breaking change before 5.0.0.

## 4.0.x: fixes and docs

- More recipes: game servers that save on Ctrl+C, kiosk and SCADA restarts, task runners that wait for their tree, services' child processes.
- Migration notes for users of ctrlc-windows (npm) and dotnet-stop.
- The packages in more places: Chocolatey, Scoop, winget, vcpkg, Conan Center, MSYS2.

## 4.1: small library features, each opt-in

- A tree send that takes the root's handle (`wk_send_tree_handle`), so no package has to pass a PID for a process it holds.
- A tracing callback, in place of today's trace to stderr.
- Proposed, not yet decided: a dry run that reports what would be sent and why (the console, the process group, Ctrl+C ignored, the architecture, the method), sending nothing; and choosing targets by port or name, or reading PIDs from stdin.
- `WM_QUIT` to a program's threads, only if a test shows a program it reaches that the window close doesn't.

## 4.2: process lifetime

- Start a process so it can be stopped cleanly later: its own console or group as needed, in a job object that ends the whole tree as a last resort, even after its first process has exited.
- `windows-kill run -- <command>`: run a command, pass Ctrl+C to its tree, end it on a second Ctrl+C or a timeout, and exit with its exit code.
- Package helpers on top: an object that stops its process when it goes out of scope (Rust, .NET, Java, Python), and Go's `exec.Cmd.Cancel` ready-made.

## 5.0.0

Removes what 4.x keeps only for old users: the npm package's 0.3 interface (deprecated in 4.0) and the `includeRoot` option.

## What windows-kill won't do

- **Work around Windows security.** It acts only on processes the caller can already open; it won't elevate, inject drivers, or take privileges it wasn't given.
- **Signals Windows doesn't have.** It sends Ctrl+C, Ctrl+Break, the console close and shutdown events, a window close, and a forced end. There's no `SIGUSR1` or `SIGHUP` of its own on Windows.
- **Replace the OS elsewhere.** On Linux and macOS the packages call the system's own `kill`; the library is for Windows.
- **Support Windows before 10 / Server 2016**, or the 0.3 and 1.x versions.
