# windows-kill
![windows-kill – Send signal to process by PID in Windows, like POSIX kill](resources/windows-kill-big-banner.png?raw=true "windows-kill – Send signal to process by PID in Windows, like POSIX kill")

### Send signal to process by PID in Windows, like POSIX kill

[![CI](https://github.com/ElyDotDev/windows-kill/actions/workflows/ci.yml/badge.svg?branch=develop)](https://github.com/ElyDotDev/windows-kill/actions/workflows/ci.yml) [![npm](https://img.shields.io/npm/v/windows-kill/next)](https://www.npmjs.com/package/windows-kill) [![PyPI](https://img.shields.io/pypi/v/windows-kill)](https://pypi.org/project/windows-kill/) [![OpenSSF Scorecard](https://api.scorecard.dev/projects/github.com/ElyDotDev/windows-kill/badge)](https://scorecard.dev/viewer/?uri=github.com/ElyDotDev/windows-kill)

Windows has no process signaling mechanism like what POSIX provide using the kill command. But **windows-kill** could send signal to process by PID. :)

## Why windows-kill?
Well, I'm a node.js developer. Node has a functionality that could send signals to other process, by their ***PID***. This functionality works great on POSIX OSes but in Windows, no signal is supported (even ```SIGINT``` and ```SIGBREAK```, that node stated is supported in Windows), and sending any of those signals to any process in windows, will result in an immediate kill of those process (Even if those process have listener on sent signals). In one of my project signal sending and listening was a serious need, so I've made some research about signal sending in windows, and found an OLD (2003) project named [SendSignal](https://web.archive.org/web/20190419221403/http://www.latenighthacking.com/projects/2003/sendSignal/) (archived copy; its site is gone). Well that project doesn’t support 64bit systems and also could only send ```SIGBREAK``` (Ctrl + Break) signal. More searches lead me to an [enhanced version of SendSignal](https://github.com/walware/statet/tree/master/de.walware.statet.r.console.core/cppSendSignal), that add support of 64bit systems, but only support sending ```SIGINT``` (Ctrl + C) signal. So I've decided to write a library that support both 32bit & 64bit systems, and also both ```SIGBREAK``` and ```SIGINT``` signals. The result is the **windows-kill-library** that has all the functionality I've needed, and is the heart of **windows-kill**. The library described here is **windows-kill** 4.0 (see the [C API header](include/windows_kill.h)).


## Features
- Support **32bit** (x86), **64bit** (x64) and **ARM64** Windows, Windows 10 / Server 2016 and newer
- ```SIGINT``` (Ctrl + C) and ```SIGBREAK``` (Ctrl + Break), delivered to the target process only
- ```SIGCLOSE``` (the console close event), ```SIGTERM``` (ask the app to close) and ```SIGKILL``` (opt-in)
- A process with its child processes (```--tree```), or only its children (```--children```), each signaled on its own
- A C API library that can be used directly (#include), as a static library or a DLL, and a header-only C++17 wrapper
- Prebuilt binaries (x86, x64, ARM64) on the [releases page](https://github.com/ElyDotDev/windows-kill/releases)
- An npm package for Node.js and Electron: ```npm install windows-kill@next``` ([bindings/node](bindings/node#readme))
- A Python package: ```pip install --pre windows-kill``` ([bindings/python](bindings/python#readme))

Upgrading from v1? See [docs/migration-from-v1.md](docs/migration-from-v1.md) and the [changelog](CHANGELOG.md).

## How it works & Limitations
Each signal is delivered by one of several methods, tried in order, and only the target process is signaled:

- **Ctrl+C, Ctrl+Break and SIGCLOSE** start a thread in the target at Windows' own Ctrl handler routine (```CtrlRoutine```), with the event as its parameter. The target's handlers run as for the real event, and nothing else on its console is touched. A 64-bit caller reaches 32-bit targets through ```wk-helper-x86.exe```. This needs thread-creation access to the target, so an elevated target refuses a caller that isn't elevated.
- **Fallback for Ctrl+C and Ctrl+Break:** a helper process attaches to the target's console and generates the event there. Windows delivers that to every process on the console, so it's used only when the target is alone on its console, or when you pass ```--allow-console-wide``` (library: ```WK_FLAG_ALLOW_CONSOLE_WIDE```). Then the target's children and siblings on that console get it too, as when Ctrl+C is typed in it. The caller itself is never signaled.
- **SIGTERM** posts WM_CLOSE to the app's visible windows. A console app without one gets its close event instead.
- **SIGKILL** (opt-in) calls TerminateProcess.

The methods and their limits are described in [include/windows_kill.h](include/windows_kill.h).

## Installation
### Prebuilt binaries
Download the zip for your architecture (x86, x64 or ARM64) from the [releases page](https://github.com/ElyDotDev/windows-kill/releases). Each holds `windows-kill.exe`, `windows_kill.dll` with its import library, the helper executables and the headers; keep the helpers next to the DLL. `SHA256SUMS.txt` lists the checksums. 4.0.0 is in beta (4.0.0-beta.8), so its interface may still change. To check a download was built from this repository by its release workflow: `gh attestation verify <file> --repo ElyDotDev/windows-kill`.

`windows-kill.exe` runs on its own: the library is built into it, and it is its own helper, so you can copy just the exe. The one exception is 32-bit processes from the x64 exe: its kernel32 method reaches them through `wk-helper-x86.exe`, so keep that file next to the exe for them. Without it, Ctrl+C and Ctrl+Break still reach a 32-bit process that is alone on its console.

### npm (Node.js)
```npm install windows-kill@next``` gives Node.js 22.12+ and Electron a ```kill(pid, 'SIGINT')``` that works on Windows, and a ```killTree```, with the library prebuilt in the package. See [bindings/node](bindings/node#readme).

### PyPI (Python)
```pip install --pre windows-kill``` gives Python 3.10+ a ```kill(pid, "SIGINT")``` that works on Windows, a ```kill_tree```, and their asyncio forms, with the library in the wheel (x64, x86, ARM64). It mirrors the npm package's API. See [bindings/python](bindings/python#readme).

### Build from source (CMake)
You need CMake 3.21 or newer and a C++20 compiler. Windows 10 and Windows Server 2016 or newer are the supported systems.

Build with MinGW-w64 (cross-compiling from Linux or building on Windows), or with a Visual Studio generator on Windows:

```bash
cmake -S . -B build-mingw -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-w64-x86_64.cmake
cmake --build build-mingw
```

With Visual Studio 2022 or 2026, or its Build Tools, ```scripts/build-msvc.ps1``` builds Release DLLs for x86, x64 and ARM64 (in ```build-msvc\<arch>\Release```), with warnings as errors, and gives the x64 build the 32-bit helper:

```bash
powershell -ExecutionPolicy Bypass -File scripts\build-msvc.ps1
```

Options:
- ```BUILD_SHARED_LIBS=ON``` builds the library as a DLL (default ```OFF``` builds a static library).
- ```WK_HELPER_X86=<path>``` copies a 32-bit ```wk-helper-x86.exe``` next to the 64-bit library, so 64-bit callers can reach 32-bit targets.
- ```WK_WERROR=ON``` treats compiler warnings as errors.
- ```WK_BUILD_TESTS=OFF``` skips the tests.
- ```WK_BUILD_NODE=ON``` (MSVC) also builds the Node.js addon, into ```node-prebuild``` in the build folder with its helpers. It needs ```npm ci``` in ```bindings/node``` first, for node-api-headers; ```build-msvc.ps1 -Node``` passes it.

The helper executables (```wk-helper-x64.exe``` and ```wk-helper-x86.exe```, or ```wk-helper-arm64.exe``` for an ARM64 build) must sit in the same folder as the library code. For a DLL, that's the folder of ```windows_kill.dll```. For a static build, it's the folder of the executable that links the library. ```windows-kill.exe``` is the exception: it builds the library in and is its own native helper (run with ```--wk-helper```, which is for the library, not for people), so it only needs ```wk-helper-x86.exe```, in a 64-bit build, for 32-bit targets.

### Running the tests
The integration tests send real console signals, so run them in an interactive desktop session. ```ctest``` runs them from a Windows build directory. Without CMake on Windows, ```scripts/run-vm-tests.ps1``` runs the same tests from a folder of binaries, in a desktop session:

```powershell
powershell -ExecutionPolicy Bypass -File scripts\run-vm-tests.ps1 -Dir C:\path\to\binaries
```

## Usage Examples
Using **windows-kill** is just like POSIX kill. Navigate to the folder that contains ```windows-kill.exe``` and open a cmd there, or add that folder to your ```PATH```.
A message tells you whether the signal was sent. Errors and warnings go to stderr, and ```windows-kill -h``` lists every option.

### Sending signal to PID
```bash
> windows-kill -SIGNALTYPE PID
```

#### Sending SIGBREAK (Ctrl + Break) to sample 1236 PID
```bash
> windows-kill -SIGBREAK 1236
```
```bash
> windows-kill -1 1236
```

A process started in a new process group (```CREATE_NEW_PROCESS_GROUP```, Node's ```spawn(..., {detached: true})```), and everything it starts, ignores Ctrl+C unless it turns it back on. So do programs started from MSYS2's shell. Ctrl+C is still delivered and reported sent, but nothing happens: send SIGBREAK to such a process.

#### Sending SIGINT (Ctrl + C) to sample 1236 PID
```bash
> windows-kill -SIGINT 1236
```
```bash
> windows-kill -2 1236
```

#### Sending a console close (SIGCLOSE)
```bash
> windows-kill -SIGCLOSE 1236
```
```bash
> windows-kill --close-ends-process -SIGCLOSE 1236
```
SIGCLOSE runs the target's console close handlers (```CTRL_CLOSE_EVENT```), as if its console window were closed, but only in that process. Other processes on the same console aren't touched. A process with no handler, or whose handler returns FALSE, ends. If the handler returns TRUE, the process keeps running, unless ```--close-ends-process``` is given: then the handler gets up to 5 seconds (```--close-ends-process=MS``` for another wait) and the process is then ended, as on a real console close. If it can't be ended, the tool returns 8. In the library, that's ```wk_options.close_end_ms```.

#### Asking a window app to close (SIGTERM)
```bash
> windows-kill -SIGTERM 1236 --wait=5000
```
SIGTERM posts WM_CLOSE to the app's visible windows, or for a console app without one, sends its close event (to the target only). The app may refuse. ```--wait=MS``` waits up to MS milliseconds for the process to exit and returns 8 if it's still running. If the process can't be opened to wait for it, nothing is sent.

#### Reaching the whole console, as Ctrl+C typed in it would
```bash
> windows-kill --allow-console-wide -SIGINT 1236
```
By default only the target gets Ctrl+C. If it can't be signaled alone (for example an elevated target), ```--allow-console-wide``` lets the helper send it on the target's console, which reaches every process there: the target's children (```npm run```, batch wrappers), siblings and the shell. The tool itself is never on that console, so it isn't signaled.

#### Signaling a process tree
```bash
> windows-kill -SIGINT --tree 1236
> windows-kill -SIGINT --children 1236
```
When the program you want is a child of the PID you have (```cmd /c```, ```npm run```, nodemon), ```--tree``` signals the process and all its descendants, and ```--children``` only the descendants. Each process gets the signal on its own, to it alone, deepest first and the given process last, with one line of output per process. The exit code is 0 only if every process got it (one that exited meanwhile counts); otherwise it is the first failure's. ```--children``` on a process without children exits 3. ```--wait=MS``` waits for all of them, and ```-SIGKILL --tree --allow-terminate``` ends a whole tree. A child is recognized by its parent's PID and by starting after that parent, so a process that got a reused PID is never mistaken for one. The tool itself and the console's host (```conhost.exe```) are skipped, and a process started after the tool has looked is missed. Not with ```--allow-console-wide```, which would reach the processes on one console more than once, nor with ```--close-ends-process```.

A ```cmd.exe``` with child processes (```cmd /c```, and the ```.cmd``` wrappers such as ```npm.cmd```, ```yarn.cmd``` and ```npx.cmd```) is skipped for Ctrl+C and Ctrl+Break, and the output says so. Given Ctrl+C while running a batch file, cmd.exe asks "Terminate batch job (Y/N)?" once its child exits, and waits for an answer nobody gives. Left alone, it goes on when its children exit, as if answered N: a batch file that ends there ends, one with more lines runs them. ```--wait``` waits for it too. A ```cmd.exe``` without children (a batch file waiting at ```pause```, say) is signaled like any process, and may then wait at that prompt itself. A program that signals a tree through the library (```wk_open_descendants```) should skip such a cmd.exe the same way.

#### Forcing a process to end (SIGKILL), with the opt-in flag
```bash
> windows-kill --allow-terminate -SIGKILL 1236
```
SIGKILL ends the process at once, with no cleanup. Its child processes keep running (```--tree``` ends them too). The flag is required.

#### List supported signal types
```bash
> windows-kill -l
```

#### Usage help and version
```bash
> windows-kill -h
> windows-kill --version
```

## Library
The C API is in [include/windows_kill.h](include/windows_kill.h). It's C11-compatible and has no C++ types. It exposes ```wk_send``` (by PID), ```wk_send_handle``` (by a process handle you hold, so the PID can't be reused under you), ```wk_open_descendants``` (a process's children and their children, as handles to send to one at a time), the status and reason strings, and the version (```wk_version_string()``` gives it with its pre-release label, such as ```4.0.0-beta.8```). Both send functions return the status and fill an optional `wk_result*` with the details. Every function is `__cdecl`, and the types are fixed-width integers and plain structs, so other languages can bind to it (from C#, use `CallingConvention.Cdecl`). Read the header for the methods, the opt-in flags, and what each status means.

```c
#include <windows_kill.h>

wk_result r = {0};  /* zeroed: struct_size 0 asks for the 4.0 layout */
if (!wk_succeeded(wk_send(pid, WK_SIGINT, NULL, &r))) {  /* NULL options: default methods, target only */
    fprintf(stderr, "%s (%s)\n", wk_status_string(r.status), wk_reason_string(r.reason));
}
```

Always zero the `wk_result` you pass (`= {0}` in C, `{}` in C++). Its first field, `struct_size`, tells the library which layout you have; leftover garbage there makes the call return `WK_ERR_INVALID_ARGUMENT` without sending anything, which is easy to mistake for a bad PID.

For C++17 and later, [include/windows_kill.hpp](include/windows_kill.hpp) wraps the C API. It's header-only:

```cpp
#include <windows_kill.hpp>

wk::send(pid, wk::signal::sigint);                 // throws wk::error on failure
wk::send_handle(child_handle, wk::signal::sigint);  // by a HANDLE you hold
wk::result r = wk::try_send(pid, wk::signal::sigterm);  // never throws
if (r.requested()) { /* posted; the target may still refuse */ }

for (void* child : wk::open_descendants(pid)) {    // deepest first; closed when the list goes
    wk::try_send_handle(child, wk::signal::sigint);
}
```

## Resources
**windows-kill** started from these projects:
- [SendSignal](https://web.archive.org/web/20190419221403/http://www.latenighthacking.com/projects/2003/sendSignal/) (archived copy; its site is gone)
- [Enhanced version of SendSignal](https://github.com/walware/statet/tree/master/de.walware.statet.r.console.core/cppSendSignal)

## Code signing policy
Free code signing provided by [SignPath.io](https://about.signpath.io/), certificate by [SignPath Foundation](https://signpath.org/). Signing is being set up: releases up to 4.0.0-beta.6 are not signed yet.

Only binaries built by this repository's [release workflow](.github/workflows/release.yml) from a tagged commit are signed, and each signing request is approved by hand.

- Committers and reviewers: [ElyDotDev](https://github.com/ElyDotDev)
- Approvers: [ElyDotDev](https://github.com/ElyDotDev)

### Privacy
This program will not transfer any information to other networked systems unless specifically requested by the user or the person installing or operating it. windows-kill makes no network connections at all: it sends signals to processes on the same computer.

## Contributing
We love contributions from everyone. Please read the [contributing guide](CONTRIBUTING.md).

## License
[MIT](LICENSE). Copyright (c) 2017-2026 Alireza (Ely) Dabirinejad (ElyDotDev).
