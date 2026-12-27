# Real programs

How real programs react to each signal, and whether the recipes in [docs/recipes.md](../../docs/recipes.md) work. The results go into [docs/signals.md](../../docs/signals.md). This is run by hand on a test VM: it's not part of any build, package or CI job.

- **The probes** are one small program per runtime. Each writes what ran (a handler, a `finally`, an exit hook) to the file that `PROBE_LOG` names, and ends by itself after 15 seconds.
- **`run.ps1`** starts each probe in a console of its own, with Ctrl+C turned back on first, and sends it `SIGINT`, `SIGBREAK`, `SIGCLOSE`, `SIGTERM`, `SIGSHUTDOWN` and `SIGCLOSE` with `--close-ends-process`. It records what the probe logged, how it ended, the Windows build and each runtime's version. For the probes it only records; a recipe passes or fails.
- **The "sender" cases** start a console program and a window in the desktop session, as the others, and send them signals from that session and from session 0: over SSH, from a scheduled task as SYSTEM (where services run), and from one as the user that runs whether the user is logged on or not. `run-vm.sh` starts `relay.ps1` in those three places (the two tasks through `relay-task.ps1`, which says why one didn't start); it runs windows-kill for `run.ps1`, and sends only to a child of this folder's `run.ps1` in another user session that runs a program from the folder or names a file in it, holding its handle from the checks to the end of the send. Without `run-vm.sh`, these cases end with "no answer from relay".
- **The recipes** are taken from docs/recipes.md itself: the `windows-kill` lines and the JavaScript blocks run as they are written there (`recipe.mjs`). The Python steps of the MCP recipe are in `mcp.py`. `session.mjs` keeps a PowerShell or Python session on a pipe, as an agent does, and sends the session recipe's line to it.

It signals only processes that it started itself, by the PID that Windows gave it for them. Each runs in a job object, which ends it and everything it started when its case is over, or when the script ends, however that happens.

## Running it

1. On the VM, once: `powershell -ExecutionPolicy Bypass -File install-runtimes.ps1`. It unpacks the runtimes into `C:\runtimes`, about 1.2 GB to download and 2.7 GB on disk. For a VM without internet, `-From` takes the same files from a folder. For the scrcpy cases, add `-AcceptAndroidSdkLicense` (see below).
2. On Linux or WSL: `tests/handlers/build.sh <artifacts>`, with the binaries of a CI run (see the script).
3. After the maintainer's yes, with the user logged on to the VM's desktop: `WK_KEY='<Windows path of the VM key>' tests/handlers/run-vm.sh <vm name>`. It takes 1 to 3 minutes, plus the emulator's boot when the scrcpy cases run. A second argument, a regex, picks cases by name. It exits with 0 only if every picked case finished and no recipe failed.

## What it uses

Test-only, and in no package:

| What | Version | From |
| --- | --- | --- |
| Python, embeddable | 3.14.11 | python.org |
| ASP.NET Core runtime, with .NET | 8.0.34 and 10.0.16 | builds.dotnet.microsoft.com |
| Eclipse Temurin JDK | 21.0.13.1+2 | github.com/adoptium |
| PowerShell | 7.7.1 | github.com/PowerShell |
| Node.js | 26.15.1 | nodejs.org |
| Electron | 45.8.2 | github.com/electron |
| ffmpeg, essentials build | 9.0.2 | github.com/GyanD (gyan.dev) |
| PostgreSQL, binaries | 18.4 | get.enterprisedb.com |
| Luanti, with the test game in `luanti/` | 5.18.1 | github.com/luanti-org |
| llama.cpp, CPU build, and the model `stories15M-q4_0.gguf` | b13714 | github.com/ggml-org, huggingface.co/ggml-org |
| Visual C++ runtime, copied next to llama.cpp and PostgreSQL | 14.53 | download.visualstudio.microsoft.com (Visual Studio's package of its redistributable files) |
| Android emulator, platform-tools (adb), system image `android-30;default;x86_64` (Android 11, no Google APIs or Play) | 37.3.10, 37.0.3, r11 | dl.google.com (Google's SDK repository) |
| scrcpy | 5.2 | github.com/Genymobile |
| `@modelcontextprotocol/server-everything` | 2.5.0 (`mcp/package-lock.json`) | npm |
| tokio, ctrlc | 1.54.2, 3.5.4 (`rust/Cargo.lock`) | crates.io |

Windows PowerShell 5.1, WinForms and WPF come with Windows. Go and Rust programs need no runtime.

Some cases run only where what they need is there, and are left out elsewhere, on the VM too: the scrcpy cases need the Android parts, which `install-runtimes.ps1` puts there only with `-AcceptAndroidSdkLicense`; the venv launcher needs a venv in `<runtimes>\venv`, made by a full Python (`python -m venv`; the embeddable one can't), and the PyInstaller one-file program needs `probe-onefile.exe` next to `run.ps1` (`pyinstaller --onefile -n probe-onefile probe.py`, on Windows).

### The scrcpy cases

The Android emulator, the system image and adb come under the [Android Software Development Kit License Agreement](https://developer.android.com/studio/terms). No script accepts it: the maintainer reads it, and accepts it by passing `-AcceptAndroidSdkLicense` to `install-runtimes.ps1`, once per runtimes folder. That adds about 1.15 GB to download (the emulator, 457 MB, and the system image, 676 MB) and about 4.5 GB on disk (up to 2 GB more once the emulator has run), and an emulator named `wk` in `<runtimes>\android\avd`, written as `avdmanager` would write it.

The emulator runs inside the VM, so the VM needs nested virtualization and, inside it, the Windows Hypervisor Platform. On the host, elevated, with the VM off: `Set-VMProcessor -VMName <vm> -ExposeVirtualizationExtensions $true` (add `-ComputerName localhost` where the Hyper-V cmdlets need it). In the VM, elevated: `Enable-WindowsOptionalFeature -Online -FeatureName HypervisorPlatform`, then a restart. `<runtimes>\android\emulator\emulator.exe -accel-check` then says whether it can use WHPX.

`run.ps1` starts the emulator once, without a window or audio, before the cases, and waits up to 5 minutes for it to boot; `results.txt` says how long it took, and `logs\emulator.txt` has its output. Each case starts `scrcpy --no-window --record` on it, once the case before it records, signals scrcpy after 5 seconds of recording, and checks with ffmpeg that the MP4 plays, and that scrcpy exited with 0. One case ends scrcpy by force instead, and checks that its MP4 doesn't play. scrcpy's output goes to `logs\<case>.txt.stderr`, and into `results.txt` when its case fails. At the end, `adb emu kill` asks the emulator to exit, and its job object ends what is left of it and the adb server. adb and the emulator keep their keys and settings in `%USERPROFILE%\.android`.

## What it doesn't cover

- An elevated server that refuses the signal: the run has no elevated process.
- GitHub Actions' Git Bash shell, which starts programs with Ctrl+C turned off.
- PowerShell in a pseudoconsole that the test makes itself. `wk_launch_test` sends to a test program in one.
- The last step of the MCP recipe (`SIGKILL`, after a Ctrl+C that couldn't be sent).
- `uvx`: only `npx` and `npm run` start servers here.
- A shell session in a pseudoconsole: `session.mjs` talks to its shell through pipes.
- A real service: the task as SYSTEM runs in the same session, with the same rights. And a target in session 0, signaled from the desktop.
- Unless it runs elevated: a service's children (the case installs a service of its own), and a scheduled task that logs on by itself (S4U; the task then runs in the user's session instead). PostgreSQL, in turn, refuses to run elevated.
