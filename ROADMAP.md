# Roadmap

What windows-kill plans for the next year or so, and what it won't do. Plans change; the maintainers decide them in issues and pull requests, and the [CHANGELOG](CHANGELOG.md) says what shipped.

## 4.0.0

The first stable release of the rewrite: the C library, the command line, and the npm, Python, Rust, Go, .NET, Java and PowerShell packages, all released together and equally supported. After 4.0.0 the API follows semantic versioning: no breaking change before 5.0.0. A later 4.x may raise a package's minimum runtime version (Node.js, Python, .NET, Java, Go, Rust, PowerShell) once upstream support for that version has ended: in a minor release, with a CHANGELOG line, and users of the older runtime keep the last 4.x that supported it. Windows Server 2016 stays supported for all of 4.x.

Also planned for 4.0.0, but not certain, as some designs aren't settled yet. Each new feature is opt-in.

- Choosing targets by name, port, path, folder or command line in the packages: in the C library (`wk_open_matching`) and the command line (with `-` for PIDs from stdin) since 4.0.0-beta.22.
- More recipes: kiosk and SCADA restarts, task runners that wait for their tree, services' child processes.

## After 4.0.0

- The packages in more places: Chocolatey, Scoop, winget, vcpkg, Conan Center, MSYS2. They need the published release.
- Start a process so it can be stopped cleanly later: its own console or group as needed, in a job object that ends the whole tree as a last resort, even after its first process has exited.
- `windows-kill run -- <command>`: run a command, pass Ctrl+C to its tree, end it on a second Ctrl+C or a timeout, and exit with its exit code.
- Package helpers on top: an object that stops its process when it goes out of scope (Rust, .NET, Java, Python), and Go's `exec.Cmd.Cancel` ready-made.

## 5.0.0

Removes what 4.x keeps only for old users: the npm package's 0.3 interface (deprecated in 4.0), and its check that refuses the old `includeRoot` option (which throws in 4.x, so it is not ignored and the root signaled).

## What windows-kill won't do

- **Work around Windows security.** It acts only with rights the caller already has; it won't elevate, inject drivers, or take privileges it wasn't given. The command line turns on the debug privilege only if its user has it, and the library never does.
- **Suspend and resume.** Pausing a process and letting it go on, as `SIGSTOP` and `SIGCONT` do, is out of scope.
- **Signals Windows doesn't have.** It sends Ctrl+C, Ctrl+Break, the console close and shutdown events, a window close, and a forced end. There's no `SIGUSR1` or `SIGHUP` of its own on Windows.
- **Replace the OS elsewhere.** The library is for Windows. On Linux and macOS the npm and Python packages call the system's own `kill`; the others report that they work on Windows only.
- **Support Windows before 10 / Server 2016**, or the 0.3 and 1.x versions.
