# Make your program stop cleanly on Windows

Windows has no `SIGTERM` that every program gets. To ask a program to stop, it sends one of a few events, and a program that doesn't handle the one it gets is ended on the spot, without saving. This page says which handler to add in each language so that each event ends in a clean exit, whoever sends it: a user at the keyboard, a terminal, Windows itself, a container stop, or [windows-kill](../README.md).

[Which handler each signal reaches](signals.md) is the other side: what each runtime did when windows-kill sent it each event, tested on Windows. This page builds on it. Where something here wasn't part of that test, it says so and names the runtime's docs it comes from.

## What Windows sends, and who sends it

| Event | Sent when | windows-kill |
|---|---|---|
| Ctrl+C (`CTRL_C_EVENT`) | the user presses Ctrl+C in the console; a program calls `GenerateConsoleCtrlEvent` | `-SIGINT` |
| Ctrl+Break (`CTRL_BREAK_EVENT`) | the user presses Ctrl+Break; a program calls `GenerateConsoleCtrlEvent` | `-SIGBREAK` |
| The console close event (`CTRL_CLOSE_EVENT`) | the user closes the console window | `-SIGCLOSE`, and `-SIGTERM` to a console program without a window |
| The logoff and shutdown events (`CTRL_LOGOFF_EVENT`, `CTRL_SHUTDOWN_EVENT`) | the user logs off, Windows shuts down | `-SIGSHUTDOWN` |
| `WM_CLOSE`, to a window | the user clicks X or presses Alt+F4; `taskkill` without `/F` | `-SIGTERM` |
| A forced end (`TerminateProcess`) | `taskkill /F`, `Stop-Process`, `Process.Kill` | `-SIGKILL` |

The first four reach a console program through its console control handlers; a window app gets `WM_CLOSE` in its window procedure. A forced end runs no code at all in the program: nothing on this page can catch it, so save often enough that losing the last moments is acceptable.

For a container stop, the .NET docs name `docker stop` as a sender of `SIGTERM`, which .NET on Windows maps to the shutdown event (see [.NET](#net-the-close-and-shutdown-events-posixsignalregistration)). Which event a Windows container's processes get, and for how long, wasn't tested here: check your container runtime's docs.

## The rules for every language

These come from Windows itself ([HandlerRoutine](https://learn.microsoft.com/en-us/windows/console/handlerroutine), [SetConsoleCtrlHandler](https://learn.microsoft.com/en-us/windows/console/setconsolectrlhandler)), so they hold under every runtime, which only wraps them.

- **What returning `TRUE` means.** A console control handler returns `TRUE` for "handled": no other handler runs. For Ctrl+C and Ctrl+Break the program then keeps running, and it's up to the program to stop. Returning `FALSE` passes the event to the next handler (the last one registered runs first), and the last of all, Windows' own, ends the program.
- **The close, logoff and shutdown events give a few seconds, then Windows ends the program**, whatever the handler returned: once the handler returns, or once the time-out is over if it hasn't. The time-out is 5 seconds for the close and logoff events, and for the shutdown event 5 seconds, or 20 in a service's process (by default: they're system parameters, which a machine can change). **So the cleanup has to happen inside the handler, before it returns**, not after, on another thread or in the main loop. windows-kill's `SIGCLOSE` is the exception: it doesn't end the program unless you add `--close-ends-process` (see [How long a handler has](signals.md#how-long-a-handler-has)).
- **The handler runs on a new thread** that Windows starts in the program. Your main thread is still doing whatever it was doing.
- **A program started in a new process group ignores Ctrl+C**, and so does everything it starts: `CREATE_NEW_PROCESS_GROUP` turns Ctrl+C off for the whole group ([process creation flags](https://learn.microsoft.com/en-us/windows/win32/procthread/process-creation-flags)), as Node's `spawn(..., { detached: true })` does too. Ctrl+Break still arrives, so **handle Ctrl+Break as you handle Ctrl+C**. A program that must stop on Ctrl+C anyway can turn it back on with `SetConsoleCtrlHandler(NULL, FALSE)` ([Ctrl+C that seems to do nothing](../README.md#ctrlc-that-seems-to-do-nothing) has more).
- **A GUI program gets console events only through a handler it set up itself;** without one, Windows ends it at once on any of them, with exit code 0xC000013A. Handle `WM_CLOSE` instead (see [C and C++](#handle-wm_close-in-a-window-procedure)). In a console program that loads `user32.dll` or `gdi32.dll`, as any program with a window does, the handler doesn't get the logoff and shutdown events from Windows: Microsoft's advice is a hidden window that handles `WM_QUERYENDSESSION` and `WM_ENDSESSION`.

Which event to handle, at the least:

- **A console program: Ctrl+C and Ctrl+Break**, which are what people and tools send to ask it to stop, **and the close event**, which comes when its console window is closed. Add the shutdown event if it should save when Windows shuts down.
- **A window app: `WM_CLOSE`**, and `WM_QUERYENDSESSION` with `WM_ENDSESSION` for logoff and shutdown.

## C and C++: SetConsoleCtrlHandler

One handler sees every console event. Ctrl+C and Ctrl+Break only ask the main thread to stop; the close, logoff and shutdown events save at once, since Windows ends the program once the handler returns.

```c
#include <stdio.h>
#include <windows.h>

static HANDLE stop; // set when the program should stop

static void save(void) { puts("saved"); }

static BOOL WINAPI on_console_event(DWORD event)
{
    switch (event) {
    case CTRL_C_EVENT:
    case CTRL_BREAK_EVENT:
        SetEvent(stop); // the main thread saves and returns
        return TRUE;    // handled: Windows leaves the program running
    case CTRL_CLOSE_EVENT:
    case CTRL_LOGOFF_EVENT:
    case CTRL_SHUTDOWN_EVENT:
        save(); // here: Windows ends the program once this returns
        return TRUE;
    default:
        return FALSE; // the next handler; the last one, Windows' own, ends the program
    }
}

int main(void)
{
    stop = CreateEventW(NULL, TRUE, FALSE, NULL);
    SetConsoleCtrlHandler(NULL, FALSE); // optional: take Ctrl+C even when started in a new process group
    SetConsoleCtrlHandler(on_console_event, TRUE);
    WaitForSingleObject(stop, INFINITE); // your program's work goes here
    save();
    return 0;
}
```

Keep the work in the handler short and safe to run alongside your main thread: it's another thread. Microsoft's docs warn that console functions, and C run-time functions that call them, may not work reliably while the close, logoff or shutdown event is handled. The C run-time's `signal(SIGINT, ...)` works too, but sees less; `SetConsoleCtrlHandler` is the one that tells the events apart. This part is from Microsoft's docs: C and C++ programs weren't part of the test in [signals.md](signals.md).

### Handle WM_CLOSE in a window procedure

A window gets `WM_CLOSE` when the user clicks X, from `taskkill` without `/F`, and from windows-kill's `SIGTERM`. [DefWindowProc](https://learn.microsoft.com/en-us/windows/win32/winmsg/wm-close) destroys the window; handle it yourself to save or ask first. Logoff and shutdown come as [WM_QUERYENDSESSION](https://learn.microsoft.com/en-us/windows/win32/shutdown/wm-queryendsession) and then `WM_ENDSESSION`, also from an installer that closes the app through Restart Manager, and from windows-kill's `--allow-end-session`.

```c
#include <windows.h>

static void save(void) {}

static BOOL may_close(HWND window) // FALSE: the user chose to keep the app open
{
    return MessageBoxW(window, L"Close without saving?", L"App", MB_OKCANCEL) == IDOK;
}

static LRESULT CALLBACK window_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
{
    switch (message) {
    case WM_CLOSE: // X, Alt+F4, taskkill without /F, windows-kill -SIGTERM
        if (may_close(window))
            DestroyWindow(window);
        return 0; // without DestroyWindow, the window stays open
    case WM_QUERYENDSESSION: // logoff, shutdown, an installer closing the app
        return TRUE;         // TRUE: the session may end
    case WM_ENDSESSION:
        if (wparam)
            save(); // it is ending: the program can be ended once this returns
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    default:
        return DefWindowProcW(window, message, wparam, lparam);
    }
}
```

Don't ask the user anything in `WM_ENDSESSION`: the session ends anyway. Frameworks wrap the same messages: a WinForms form gets `FormClosing`, where `CloseReason` is `TaskManagerClosing` for windows-kill's `SIGTERM`, not `UserClosing`, so a form that saves only on `UserClosing` won't save then. Electron runs its window's `close` event, then `window-all-closed` and `before-quit` (tested; see [signals.md](signals.md)), but no `process.on()` signal listener of its main process: a console event ends an Electron app at once.

## Handle Ctrl+C in a .NET console app

[`Console.CancelKeyPress`](https://learn.microsoft.com/en-us/dotnet/api/system.consolecanceleventargs.cancel) runs on Ctrl+C and Ctrl+Break, and on nothing else (tested on .NET 8 and 10). `e.Cancel = true` keeps the program running so it can stop by itself; without it, the program ends when the handler returns.

```csharp
using var stop = new CancellationTokenSource();
Console.CancelKeyPress += (_, e) =>
{
    e.Cancel = true; // keep running: the code below saves and returns
    stop.Cancel();
};
try { await Task.Delay(Timeout.Infinite, stop.Token); } // your program's work
catch (OperationCanceledException) { }
Console.WriteLine("saved");
```

### .NET: the close and shutdown events (PosixSignalRegistration)

[`PosixSignalRegistration`](https://learn.microsoft.com/en-us/dotnet/api/system.runtime.interopservices.posixsignalregistration.create) sees all of them, under POSIX names: on Windows, `SIGINT` is Ctrl+C, `SIGQUIT` Ctrl+Break, `SIGHUP` the close event, and `SIGTERM` the shutdown event ([the runtime's source](https://github.com/dotnet/runtime/blob/main/src/libraries/System.Private.CoreLib/src/System/Runtime/InteropServices/PosixSignalRegistration.Windows.cs); the test saw the same). Setting `Cancel` keeps the program running after Ctrl+C and Ctrl+Break; after the close and shutdown events Windows ends it anyway (see [the rules](#the-rules-for-every-language)), so save in the handler.

```csharp
using System.Runtime.InteropServices;

using var stop = new CancellationTokenSource();
void Stop(PosixSignalContext context)
{
    context.Cancel = true; // keep running: the code below saves and returns
    stop.Cancel();
}
using var ctrlC = PosixSignalRegistration.Create(PosixSignal.SIGINT, Stop);
using var ctrlBreak = PosixSignalRegistration.Create(PosixSignal.SIGQUIT, Stop);
// The close and shutdown events: Windows ends the program once the handler returns, so save in it.
using var close = PosixSignalRegistration.Create(PosixSignal.SIGHUP, _ => Save());
using var shutdown = PosixSignalRegistration.Create(PosixSignal.SIGTERM, _ => Save());

try { await Task.Delay(Timeout.Infinite, stop.Token); } // your program's work
catch (OperationCanceledException) { }
Save();

static void Save() => Console.WriteLine("saved");
```

**Don't rely on `AppDomain.ProcessExit` for the close event.** It followed the close event on .NET 8 and didn't run at all on .NET 10 (tested): .NET 10 dropped the runtime's own handlers for the close and shutdown events.

### .NET Generic Host: graceful shutdown on Windows (ASP.NET Core, worker services)

A Generic Host app (`Host.CreateDefaultBuilder`, `WebApplication`) needs no handler of its own for Ctrl+C, Ctrl+Break and the shutdown event: each runs the host's graceful stop, `IHostApplicationLifetime.ApplicationStopping` and each hosted service's `StopAsync` (tested on .NET 8 and 10; [the host's docs](https://learn.microsoft.com/en-us/dotnet/core/extensions/generic-host)). Put the cleanup there.

**The close event runs no graceful stop**: on .NET 8 only `ProcessExit`, and on .NET 10 nothing at all (tested). The host listens for `SIGTERM`, which on Windows is the shutdown event, not the close event. A host app that must save when its console window is closed needs a `PosixSignalRegistration` for `SIGHUP` too, which ran on .NET 10 (tested), saving in the handler as above.

## Go: os/signal on Windows

```go
package main

import (
	"fmt"
	"os"
	"os/signal"
	"syscall"
)

func main() {
	c := make(chan os.Signal, 1)
	// os.Interrupt: Ctrl+C and Ctrl+Break. syscall.SIGTERM: the close, logoff and shutdown events.
	signal.Notify(c, os.Interrupt, syscall.SIGTERM)
	s := <-c // your program's work runs meanwhile, in other goroutines
	fmt.Println("saved, on", s)
}
```

Without `signal.Notify`, each event ends a Go program at once; with it, Ctrl+C and Ctrl+Break arrive as `os.Interrupt` and the close event as `syscall.SIGTERM` (tested). [The `os/signal` docs](https://pkg.go.dev/os/signal) add that `Notify` keeps the program running on Ctrl+C and Ctrl+Break only: after the close, logoff or shutdown event, "the process will still get terminated unless it exits", so save quickly and exit.

## Java: shutdown hooks on Windows

```java
public class App {
    public static void main(String[] args) throws InterruptedException {
        Runtime.getRuntime().addShutdownHook(new Thread(() -> System.out.println("saved")));
        Thread.sleep(Long.MAX_VALUE); // your program's work
    }
}
```

[A shutdown hook](https://docs.oracle.com/en/java/javase/21/docs/api/java.base/java/lang/Runtime.html#addShutdownHook(java.lang.Thread)) ran on Ctrl+C, the close event and the shutdown event (tested on Java 21). The traps:

- **Ctrl+Break doesn't stop Java:** HotSpot prints a thread dump and keeps running, unless started with `-Xrs`. Ctrl+C is the key that stops it.
- **Java's console handler returns at once,** and the hook runs after. In the test, ending the program when that handler returned, as a real console close does, ended it before the hook ran. So expect a real console close or a logoff to cut the hook short or skip it (this part wasn't tested with a real console window). The Java docs warn that at logoff and shutdown the system "may only allow a limited amount of time": keep the hook short.

## Node.js SIGINT on Windows

```js
const save = () => console.log('saved');

// SIGINT: Ctrl+C. SIGBREAK: Ctrl+Break. SIGHUP: the console close event.
for (const name of ['SIGINT', 'SIGBREAK', 'SIGHUP']) {
  process.on(name, () => {
    save();
    process.exit(0);
  });
}
```

Without a listener, each event ends Node.js at once, without even its `'exit'` event; with one, [the default is removed](https://nodejs.org/api/process.html#signal-events) and the program has to exit by itself. The traps (tested on Node.js 26, unless the Node.js docs are named):

- **Listen for `'SIGHUP'`, not `'SIGTERM'`, for the close event.** Node.js accepts a `'SIGTERM'` listener on Windows, but Windows never raises it. After `'SIGHUP'`, the Node.js docs say Windows ends Node.js about 10 seconds later.
- **The shutdown event reaches no listener:** Node.js ends at once, so a Node.js console program can't save on it.
- **A file watcher can end your program first:** under `node --watch`, a Ctrl+C sent to the whole tree ran the program's `'SIGINT'` listener, but the program was gone before a save of 1 second was done.
- **Electron's main process runs none of these listeners;** handle its window's `close` event instead (see [WM_CLOSE](#handle-wm_close-in-a-window-procedure)).

## Python: KeyboardInterrupt on Windows

Ctrl+C raises `KeyboardInterrupt` in the main thread, so `finally` blocks and `atexit` run (tested). For Ctrl+Break and the close and shutdown events, install a `SIGBREAK` handler: without one, each ends Python at once, without `atexit`. With one, all three ran the `SIGBREAK` handler (tested on Python 3.14). A `SIGTERM` handler is accepted on Windows, but ran for none of them.

```python
import atexit
import signal
import sys
import time


def save() -> None:
    print("saved")


def on_break(signum: int, frame: object) -> None:
    sys.exit(0)  # raises SystemExit: finally blocks and atexit run


atexit.register(save)
signal.signal(signal.SIGBREAK, on_break)  # Ctrl+Break, the close event, the shutdown event
try:
    while True:
        time.sleep(1)  # your program's work, in short steps
except KeyboardInterrupt:  # Ctrl+C
    pass
```

The traps:

- **Python runs a signal handler only when its main thread next runs Python code** ([the `signal` docs](https://docs.python.org/3/library/signal.html)). Ctrl+C cuts `time.sleep()` and most blocking calls short; the others don't: with the `SIGBREAK` handler installed, Ctrl+Break, the close event and the shutdown event each waited for a 15-second sleep to end (tested). Keep the main thread's blocking calls short, as above, or send `SIGINT`.
- **A real console close may not wait for your handler.** Python's own console handler returns at once, and in the test, ending Python when that handler returned, as a real console close does, ended it before the `SIGBREAK` handler ran. Expect a closed console window to skip your cleanup (this part wasn't tested with a real console window); save as you go.
- **Only the main thread gets `KeyboardInterrupt`;** other threads keep running unless they're daemon threads or the main thread stops them.

## Rust: Ctrl+C on Windows (ctrlc, tokio)

With [the `ctrlc` crate](https://docs.rs/ctrlc/latest/ctrlc/):

```rust
use std::{process, thread, time::Duration};

fn main() {
    ctrlc::set_handler(|| {
        println!("saved");
        process::exit(0);
    })
    .expect("a handler was already set");
    loop {
        thread::sleep(Duration::from_secs(1)); // your program's work
    }
}
```

Its docs promise Ctrl+C and Ctrl+Break on Windows; in the test (ctrlc 3.5.4), its handler ran for the close and shutdown events too. With tokio, [`tokio::signal::windows`](https://docs.rs/tokio/latest/tokio/signal/windows/index.html) has one listener per event, and each ran for its own event (tested on tokio 1.54):

```rust
use tokio::signal::windows::{ctrl_break, ctrl_c, ctrl_close, ctrl_shutdown};

#[tokio::main]
async fn main() -> std::io::Result<()> {
    let (mut c, mut b) = (ctrl_c()?, ctrl_break()?);
    let (mut close, mut shutdown) = (ctrl_close()?, ctrl_shutdown()?);
    tokio::select! {
        _ = c.recv() => {}
        _ = b.recv() => {}
        _ = close.recv() => {}
        _ = shutdown.recv() => {}
    }
    println!("saved");
    Ok(())
}
```

Without a handler, each event ends a Rust program at once (tested). Calling `SetConsoleCtrlHandler` yourself, through the `windows-sys` or `windows` crate, works as in [C](#c-and-c-setconsolectrlhandler), with the same rules.

## PowerShell: run cleanup on Ctrl+C (try/finally and clean)

```powershell
function Invoke-Work {
    process {
        Start-Sleep -Seconds 3600 # the script's work
    }
    clean {
        'clean' | Write-Host # PowerShell 7.3 and later
    }
}

try {
    Invoke-Work
} finally {
    'saved' | Write-Host
}
```

Ctrl+C stops the running command, then runs the `clean` block ([added in PowerShell 7.3](https://learn.microsoft.com/en-us/powershell/module/microsoft.powershell.core/about/about_functions_advanced_methods)) and `finally` (Windows PowerShell 5.1 too), and PowerShell exits (tested on 5.1 and 7.7). That's the only event that runs them:

- **Ctrl+Break puts PowerShell in its debugger,** where it waits at a `[DBG]` prompt.
- **The close event, `SIGTERM` and the shutdown event end it without running `finally` or `clean`** (tested). The test found no block that runs for them.

So stop a PowerShell script with Ctrl+C ([the recipe](recipes.md#stop-a-powershell-script-so-its-finally-and-clean-blocks-run)).

## A program with no window and no console: a named event

A background worker built as a GUI program, with no window and no console, has nothing that a close request can reach: Ctrl+C ends it at once unless it set up a handler, and `SIGTERM` finds no window (`no-window`). Give it a stop signal of its own: the program creates a named event and waits on it, and whoever wants it to stop opens that event and sets it. Put the PID in the name, so that each copy of the program has its own.

In C:

```c
#include <stdio.h>
#include <windows.h>

int WINAPI WinMain(HINSTANCE instance, HINSTANCE previous, LPSTR command_line, int show)
{
    wchar_t name[64];
    swprintf(name, 64, L"Local\\myapp-shutdown-%lu", GetCurrentProcessId());
    HANDLE stop = CreateEventW(NULL, TRUE, FALSE, name); // manual reset: it stays set for every thread
    if (stop == NULL || GetLastError() == ERROR_ALREADY_EXISTS)
        return 1; // no event, or one that another program made
    while (WaitForSingleObject(stop, 1000) == WAIT_TIMEOUT) {
        // a piece of your program's work, once a second
    }
    // save here
    CloseHandle(stop);
    return 0;
}
```

In .NET:

```csharp
using var stop = new EventWaitHandle(false, EventResetMode.ManualReset,
    $@"Local\myapp-shutdown-{Environment.ProcessId}", out bool created);
if (!created) return 1; // another program made it
while (!stop.WaitOne(1000))
{
    // a piece of your program's work, once a second
}
// save here
return 0;
```

To stop it, here from PowerShell; in C, `OpenEventW(EVENT_MODIFY_STATE, FALSE, name)` and `SetEvent`:

```powershell
$id = 4320 # the program's PID
$stop = [Threading.EventWaitHandle]::OpenExisting("Local\myapp-shutdown-$id")
[void]$stop.Set()
$stop.Dispose()
Wait-Process -Id $id -Timeout 10 # an error if it's still running then
```

- **windows-kill doesn't set events today.** The program and whoever stops it agree on the name themselves. windows-kill can still end the program if it doesn't stop: `windows-kill -SIGKILL --allow-terminate <pid>`.
- **`Local\` is the session's own namespace.** To stop the program from another session (a service, SSH), name the event `Global\...` on both sides ([Kernel object namespaces](https://learn.microsoft.com/en-us/windows/win32/termserv/kernel-object-namespaces)).
- **Who may set it** is up to the event's security descriptor. By default that is about the program's own user, and a program that isn't elevated can't set an elevated one's event ([access rights](https://learn.microsoft.com/en-us/windows/win32/sync/synchronization-object-security-and-access-rights)).
- **A console program doesn't need this**, even without a console: its Ctrl handler still runs when windows-kill sends Ctrl+C ([Programs without a console](signals.md#programs-without-a-console)).

These examples follow Microsoft's docs; they weren't part of the test in [signals.md](signals.md).

## Test your handler

Start your program in a console of its own and send it each event by its PID, then check that it saved. [windows-kill](../README.md#get-it) sends each one to that process only, so nothing else on its console notices:

```sh
windows-kill -SIGINT --wait=10000 <pid>        # Ctrl+C
windows-kill -SIGBREAK --wait=10000 <pid>      # Ctrl+Break
windows-kill -SIGCLOSE --close-ends-process <pid>  # the close event, ended after 5 seconds as a real close is
windows-kill -SIGSHUTDOWN --wait=10000 <pid>   # the shutdown event
windows-kill -SIGTERM --wait=10000 <pid>       # WM_CLOSE to its windows
```

`--wait` waits for the program to exit, and windows-kill exits with 8 if it's still running then. With Python and Java, `--close-ends-process` ends the program before their handler runs, as a real close would; leave it out to see the handler run at all ([How long a handler has](signals.md#how-long-a-handler-has) says why). To run such a test in CI, see [Test a shutdown handler on Windows CI](recipes.md#test-a-shutdown-handler-on-windows-ci).
