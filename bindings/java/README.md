# windows-kill for Java

[![Maven Central](https://img.shields.io/maven-central/v/io.github.elydotdev/windows-kill)](https://central.sonatype.com/artifact/io.github.elydotdev/windows-kill)
[![Javadoc](https://img.shields.io/badge/Javadoc-reference-ED8B00?logo=openjdk)](https://javadoc.io/doc/io.github.elydotdev/windows-kill)
[![CI](https://img.shields.io/github/actions/workflow/status/ElyDotDev/windows-kill/ci.yml?branch=develop&label=CI)](https://github.com/ElyDotDev/windows-kill/actions/workflows/ci.yml)
[![Java](https://img.shields.io/badge/Java-%E2%89%A58-ED8B00)](#api)
[![Windows](https://img.shields.io/badge/Windows-x64%20%7C%20x86%20%7C%20arm64-0078D4)](#the-library-and-its-helpers)
[![License: MIT](https://img.shields.io/github/license/ElyDotDev/windows-kill)](https://github.com/ElyDotDev/windows-kill/blob/develop/LICENSE)

On Windows, `Process.destroy()` and `ProcessHandle.destroy()` end a process on the spot: no chance to save, flush or clean up. windows-kill asks it to stop the way Ctrl+C in its window would, and only that process gets it, not the rest of its console. Java 8 and later, on x86, x64 and ARM64 Windows 10 / Server 2016 and newer.

```xml
<dependency>
  <groupId>io.github.elydotdev</groupId>
  <artifactId>windows-kill</artifactId>
  <version>4.0.0-beta.22</version>
</dependency>
```

```java
import io.github.elydotdev.windowskill.*;
import java.time.Duration;

Process p = new ProcessBuilder("my-server.exe").start();
// Ctrl+C, wait up to 10 s, and end it if it's still running after 5.
KillResult o = ProcessKiller.kill(p, Signal.INT,
        KillOptions.defaults().waitFor(Duration.ofSeconds(10)).forceAfter(Duration.ofSeconds(5)));
System.out.println(o.exited() + " " + o.forced());
```

## API

- `ProcessKiller.kill(process or pid, signal[, options])` sends one signal. A `Process` works on Java 8 too, which has no `Process.pid()`; for any other process, pass its PID. `killTree` sends it to the process and all its descendants, deepest first (for a program started through `cmd /c` or a launcher). A process started after the listing isn't signaled, but when its parent is ended by force (`Signal.KILL` or `forceAfter`), it is ended too (since 4.0.0-beta.22). It then comes after the given process in `processes()`, with the method `Method.TERMINATE`. A `cmd.exe` with children is skipped for Ctrl+C and Ctrl+Break, so it doesn't ask "Terminate batch job?"; if a child of it ends by Ctrl+C it asks all the same, and `KillOptions.endBatchPrompt()` ends it then (not for an interactive `cmd.exe`, which it would close). With a `Process` that has exited, the children it left running are signaled, and its own entry has `NO_SUCH_PROCESS`: while Java holds its handle, no other process gets its PID. Under Git Bash, MSYS2 or Cygwin it misses what bash started through `sh`, a script or another MSYS program, such as npm's `npm`: [what to do](https://github.com/ElyDotDev/windows-kill/blob/develop/docs/recipes.md#a-tree-started-from-git-bash-msys2-or-cygwin).
- `exists(pid)` tells whether a process exists, as POSIX `kill(pid, 0)` does, without sending anything: true also for one this account can't open (another user's, or an elevated one). Added in 4.0.0-beta.16.
- `killAsync` and `killTreeAsync` return a `CompletableFuture`; cancelling it ends the wait at once, and nothing is forced after it. Cancelled before the signal is sent, even while a tree is still being listed, nothing is sent. A signal already on its way still arrives: once a tree's first signal is sent, the rest go on (`Signal.KILL` included), and a single send's `closeEndsProcess` (for single sends only; a tree refuses it) still ends the process after the close handler. Wrong arguments (a PID of 0, a negative time, `null`) throw from the call itself, with the same exceptions as `kill` (since 4.0.0-beta.22; `stopServiceAsync` too). A `WindowsKillException` completes the future instead: no such process, permission denied, and what the library refuses (`INVALID_ARGUMENT`, as for a `forceAfter` longer than the `waitFor`).
- `stopService(name[, options])` (and `stopServiceAsync`) stops a Windows service through the Service Control Manager, as `sc stop` does; `name` is its service name, as `sc query` shows. `waitFor` waits for it to stop; `forceAfter` ends its process if it hasn't, only for a service with a process of its own. With `forceAfter`, the call is refused, with nothing sent, for a service that shares its process (`svchost`), a driver, and a service already starting or stopping, whose process ID Windows doesn't vouch for then. A service that doesn't answer the stop holds the call up: Windows gives it 30 seconds, on some machines minutes, and a cancel doesn't shorten that. The stop then counts as asked for, and `waitFor` and `forceAfter` start. `forceAfter` then ends the process only if the service reports that it is stopping: one that hangs without reporting that is left running, and `forced()` and `exited()` are both false (`trace` says why) (since 4.0.0-beta.22). The result's `method()` is `Method.SERVICE` once the stop was asked for, in an exception's `result()` too; null there means that nothing was asked. `Method.SERVICE` is only for results: in `KillOptions.methods`, the library refuses it with `INVALID_ARGUMENT`, so don't pass `EnumSet.allOf(Method.class)` (added in 4.0.0-beta.22). A stop usually needs administrator rights; added in 4.0.0-beta.15.
- `Signal`: `INT` (Ctrl+C), `BREAK` (Ctrl+Break), `CLOSE` (the console close), `SHUTDOWN` (the shutdown event, as when Windows shuts down: a JVM runs its shutdown hooks, .NET apps on the Generic Host stop gracefully, and a program without a handler for it is ended), `TERM` (asks the app to close, as clicking X would; it may refuse: `requested()`), `KILL` (ends it at once).
- `KillOptions`: `waitFor`, `forceAfter`, `allowConsoleWide`, `allowEndSession` (SIGTERM to an app with only hidden windows, such as a tray app: the end-session messages an installer sends to ask it to close), `allowThreadQuit` (SIGTERM to a GUI program with no top-level window, only a message loop: WM_QUIT to its threads, so it may exit; wait to know. Message-only windows don't count; a console program gets its close event instead; without it, such a program is refused with `NO_WINDOW`. Added in 4.0.0-beta.15), `breakIfCtrlCIgnored`, `ctrlCExitCode` (`Signal.KILL` and `forceAfter` end the process with exit code 0xC000013A, as Ctrl+C does, instead of 1), `closeEndsProcess` (`Signal.CLOSE` only: wait up to this long for the close handler, then end the process if it's still running; above zero, and a positive time under 1 ms is 1 ms; zero throws `IllegalArgumentException`, and with another signal or for a tree the call fails with `INVALID_ARGUMENT` and sends nothing), `descendantsOnly`, `endBatchPrompt` (trees only: see `killTree` above), `methods`, `trace`. Immutable; each returns a changed copy. Each on/off option also takes a boolean, as `ProcessBuilder.redirectErrorStream(boolean)` does, so a variable can set it (`.trace(verbose)`); the form without one means `true` (added in 4.0.0-beta.16).
- A signal that wasn't sent throws `WindowsKillException` (unchecked), with `status()` (`NO_SUCH_PROCESS`, `PERMISSION`, ...), `reason()`, `win32Error()` and `result()`. `SYSTEM` can also mean a helper ran but its outcome is unknown: the signal may have been sent, `result().method()` is that method, and sending again could signal the process twice. `result()` has what else is known, as `forced()` for a stopped service whose status then couldn't be read; it is null for a tree that couldn't be listed (added in 4.0.0-beta.21). A process still running after the wait is no error: `exited()` is false. `killTree` throws when nothing was sent: the tree couldn't be listed, the options don't suit a tree, or with `descendantsOnly` there are no descendants. A process it couldn't signal has its exception in `KillTreeEntry.error()`, and `KillTreeResult.ok()` is false, except for `NO_SUCH_PROCESS`: one that exited before its turn counts as done. A descendant that couldn't be opened isn't in the list at all: `unopened()` counts them, and `ok()` is false.

A process started in a new process group without a console of its own (and anything it starts) ignores Ctrl+C: it is delivered and reported sent, but nothing happens, and `ctrlCIgnored()` says so (when it can be read). `Signal.BREAK` reaches it; `KillOptions.breakIfCtrlCIgnored()` sends it in that case, and `sentBreak()` says so. A process without a Ctrl+Break handler is ended at once, with no cleanup. PowerShell (pwsh and powershell.exe) doesn't end on Ctrl+Break: it stops in its debugger and waits at a `[DBG]` prompt. Send `Signal.CLOSE` or `Signal.TERM` to end it. A console signal (Ctrl+C, Ctrl+Break, close, shutdown) to a GUI program runs its own Ctrl handler if it set one up (a Python signal handler does; Electron 45 didn't run its `process.on()` signal handlers); if not, Windows ends it at once (exit code 0xC000013A), with no chance to save. `guiProgram()` tells you the target was a GUI program; `Signal.TERM` asks it to close instead.

## The library and its helpers

The JAR carries `windows_kill.dll` and its helper programs (`wk-helper-*.exe`) for each architecture, and loads them through [JNA](https://github.com/java-native-access/jna). On first use it writes the ones for your JVM's architecture to `%LOCALAPPDATA%\windows-kill\java-<version>-<arch>-<hash>\` (each checked byte for byte) and loads the DLL from there. A process running elevated or with `uiAccess` never uses that folder, since the user's other programs can write there and could swap the DLL for one that would then run with its rights: give it a folder only administrators can write, holding the DLL and helpers, with `-Dwindowskill.dir=<folder>`. That property also works for anyone who keeps the files elsewhere. Without `LOCALAPPDATA` it writes nothing and throws an `IllegalStateException`: it never uses the temp folder, where other users may be able to swap the files. It does the same if `LOCALAPPDATA` or `windowskill.dir` isn't an absolute path, or starts with `\\?\` or `\\.\`.

JNA has a DLL of its own, `jnidispatch.dll`, and by default it unpacks that one to the user's temp folder, where the user's unelevated programs can write too. A process that runs elevated or with `uiAccess` needs two more settings, on the `java` command line, since JNA reads them when it loads:

- `-Djna.boot.library.path=<folder>`: JNA loads `jnidispatch.dll` from this folder. Only administrators should be able to write there; it can be the same folder as above.
- `-Djna.nounpack=true`: if the DLL isn't there or can't be loaded, JNA fails instead of unpacking its own copy.

Copy `jnidispatch.dll` from the `jna-<version>.jar` your program uses (a JAR is a zip file), and again when you update JNA. In the JAR it is in `com/sun/jna/win32-x86-64/` for x64 Java, `com/sun/jna/win32-x86/` for x86 and `com/sun/jna/win32-aarch64/` for ARM64.

On Java 24 and later, JNA's native access prints a warning unless the JVM runs with `--enable-native-access=ALL-UNNAMED`.

## Code signing policy

Free code signing provided by [SignPath.io](https://about.signpath.io/), certificate by [SignPath Foundation](https://signpath.org/). Signing is being set up, so releases are not signed yet. The Windows files in this package are built from source in the windows-kill repository; its [code signing policy](https://github.com/ElyDotDev/windows-kill#code-signing-policy) names the team and has the privacy statement.

## License

MIT
