# Targets behind a security boundary

What windows-kill can signal when the target runs inside an agent sandbox, in a Windows container, or elevated under Administrator protection. Run by hand on a test VM, prepared for it as below: not part of any build, package or CI job. **The mxc and Administrator protection drivers haven't run yet:** their predictions below come from the documentation and the source cited, and nothing in the docs changes until a run confirms them. The container driver has run (below).

- **`probe.cpp`** (`wk_isolation_probe.exe`) is the target: a console program that uses kernel32 alone, so it also starts where Win32k is off. It writes `ready <pid>` to its log once its handler is in place. On a console event it logs `event <n>` and exits with 100 + n: 100 Ctrl+C, 101 Ctrl+Break, 102 close, 106 shutdown. It ends by itself with 3 after a set time. With `inside`, it starts a copy of itself, runs windows-kill on that child, and logs both outcomes.
- **`mxc.ps1`**: a target inside a [microsoft/mxc](https://github.com/microsoft/mxc) process container, signaled from outside it and from inside it. Each outside case also runs with no container, as the control.
- **`container.ps1`**: a target in a process-isolated Docker container, signaled from the host by its PID and from inside the container, with the same target on the host as the control.
- **`admin-protection.ps1`**: Administrator protection, in three directions: from a caller that isn't elevated to an elevated target, from an elevated caller to one that isn't, and between two elevated processes.
- **`build.sh <artifacts>`** builds the targets with MinGW and puts them, the drivers and the `windows-kill.exe` of a CI run (`powershell-bins`) into `out/isolation`. **`run-vm.sh <vm> mxc|admin-protection|container`** runs one driver on a VM, as `tests/handlers/run-vm.sh` does, in the user's desktop session, not elevated (`container` elevated, for Docker's pipe), and prints `results.txt`. It exits with 0 only if every case ran as predicted.

Each result line is: the case, windows-kill's exit code and JSON status, how the target ended, the prediction, and `as predicted` or `DIFFERS`.

The drivers signal only processes that they started: never one found by name, the caller or its parents. A PID that comes from a file (a target's ready file, or the other part's list under Administrator protection) is checked first by `OwnProbe.cs`. The process must run this run's target program (full path, case ignored) and must have started after the run began. Its handle, with query-limited access only, stays open from the check through the send, so the PID can't pass to another process in between. Otherwise the line says `refused: <pid> is not this run's probe` and nothing is sent. A target in the container must also be a child of the `wxc-exec.exe` the driver started. Every target ends by itself (60 s in mxc, 150 s under Administrator protection), and each case ends what it started that still runs. For mxc, ending `wxc-exec.exe` also ends everything in its container: mxc keeps the container's processes in a job object that ends them when `wxc-exec.exe` ends ([process termination](https://github.com/microsoft/mxc/blob/main/docs/backends/process-container/process-termination.md)).

## mxc

How mxc runs a command, from its source and docs (v1.3.0, December 2026):

- The Windows backend, `processcontainer`, starts the command with `CreateProcessW` and a process security environment (`PROC_THREAD_ATTRIBUTE_SECURITY_ENVIRONMENT`, from `processmodel.dll`): an AppContainer process, with no fallback to a plain AppContainer ([schema](https://github.com/microsoft/mxc/blob/main/docs/schema.md#containment-backends), [`secenv.rs`](https://github.com/microsoft/mxc/blob/main/src/mxc-sdk/src/backends/process_container/common/secenv.rs)).
- When `wxc-exec.exe`'s output is a pipe or a file, as from every SDK, the command starts with `CREATE_NO_WINDOW`: a console of its own, alone on it. When `wxc-exec.exe`'s output is a console, the command shares that console ([`base_container_runner.rs`](https://github.com/microsoft/mxc/blob/main/src/mxc-sdk/src/backends/process_container/common/base_container_runner.rs)).
- The command is created suspended, put in a job object (`JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE` and UI limits), then resumed.
- By default (`ui.disable`, true), Win32k system calls are off in it: it can't make windows. With Win32k on, `ui.isolation` (by default `container`) still sets `JOB_OBJECT_UILIMIT_HANDLES`, which keeps processes in the job from using windows outside it; nothing limits windows the other way ([UI policy](https://github.com/microsoft/mxc/blob/main/docs/backends/process-container/UIPolicy_Schema.md)).
- Windows 11 26H2 needs build 26300.9550 or later for it ([OS support](https://github.com/microsoft/mxc/blob/main/docs/backends/process-container/os-version-support.md)).

The prediction for a sender outside the container, as the same user, not elevated: an AppContainer process runs at low integrity, and its process object grants its user full access, so a caller at medium integrity opens it with every right windows-kill asks for. Nothing in mxc's source protects the process from the host: its limits keep the container from reaching out. So every method works as on the host:

| Case | Predicted |
| --- | --- |
| `-SIGINT`, `-SIGBREAK` (kernel32 thread) | its handler runs: `ctrl-c`, `ctrl-break` |
| `--method=helper` | the helper attaches to the target's console, alone on it, and its handler runs |
| `-SIGCLOSE`, `-SIGSHUTDOWN` | `close`, `shutdown` |
| `-SIGTERM`, Win32k off | no window, so the close event: `close` |
| `-SIGTERM` to a window (Win32k on, `wk_gui_child.exe`) | `WM_CLOSE` reaches it (a lower integrity window takes messages from a higher one): `exit 0`, marker `close` |
| `-SIGKILL --allow-terminate` | `exit 1` |
| shared console, `-SIGINT` | `ctrl-c` (kernel32 thread) |
| shared console, `--method=helper` | refused, exit 6: `wxc-exec.exe` is on the console too |

From inside the container (the probe signals its own child, both in the container): the same token on both sides, so the same outcomes, with the helper started inside it too. If the case with Win32k off fails and the one with it on works, `windows-kill.exe` can't start without Win32k (it loads user32).

Unknowns that would show as `DIFFERS`: whether a process security environment adds protection to the process object, whether a console host in the container lets a helper outside it attach, and whether `kernelbase.dll` loads at the same address in the container (`routine-mismatch` otherwise).

## Administrator protection

From Microsoft's documentation ([Administrator protection](https://learn.microsoft.com/windows/security/application-security/application-control/administrator-protection/)): an elevated program gets a token from a hidden, system-managed, profile-separated account, and each elevation needs the user to authorize it interactively, with Windows Hello. It is off by default, needs KB5120998 or later, and is turned on by the policy "User Account Control: Configure type of Admin Approval Mode" set to "Admin Approval Mode with Administrator protection" (CSP `LocalPoliciesSecurityOptions/UserAccountControl_TypeOfAdminApprovalMode` = 2, [Policy CSP](https://learn.microsoft.com/windows/client-management/mdm/policy-csp-localpoliciessecurityoptions)), then a restart. The docs don't say what an elevated process may do to the user's processes, or the other way round.

The driver starts without elevation, asks for elevation once for its elevated part, and the two parts trade PIDs through files, each checked before a send as above. The elevated part turns on its debug privilege first, as `windows-kill.exe` does, so that it can open the other account's targets for the check. If Windows refuses even query-limited access to an elevated target, an A line says `refused: ... can't be opened` and shows as `DIFFERS`. windows-kill opens its target with that same access first, so it would have got `permission` too, but the run hasn't shown that. The prediction:

| Direction | Predicted |
| --- | --- |
| A: not elevated → elevated | every signal refused: exit 4, `permission`; the target logs nothing and keeps running. `--explain` says so too. |
| B: elevated → not elevated | delivered: the elevated process runs as another account, which the target's process object doesn't grant, but `windows-kill.exe` turns on the debug privilege of an elevated caller |
| C: elevated → elevated | delivered |

Not covered: a library caller that doesn't turn on the debug privilege. B may then be refused under Administrator protection (another account), where classic UAC allows it (the same account). The same driver on a VM with classic UAC is the control: A and C as above, B delivered.

## A process-isolated container

`container.ps1` runs each probe with `docker run --isolation=process --user ContainerAdministrator` (ContainerUser can't write to the host's log folder), with `bin\` mounted read-only and `logs\` writable. A probe in the container writes its host PID: process-isolated containers share the host's PID space. Before a send, the PID must be one that `docker top` lists in that case's container, and `OwnProbe.cs` must match it by file name and start time; its full path is the container's (`C:\wk-bin\...`). Each case ends with `docker rm -f`.

To prepare a VM (Windows Server only: Microsoft supports Windows containers in a VM with a Windows Server host), take a checkpoint, then, elevated: Microsoft's [`install-docker-ce.ps1`](https://github.com/microsoft/Windows-Containers/tree/Main/helpful_tools/Install-DockerCE) with `-NoRestart` (it installs the Containers feature), a restart, the same script again (it installs Docker CE as the `docker` service), and `docker pull` of a Nano Server image of the host's build (`-Image`, by default `nanoserver:ltsc2025`).

Ran on 2026-12-27 on Windows Server 2025 Server Core (26100.33438, 1 GB of memory), Docker 29.9.3, `nanoserver:ltsc2025` (26100.34034), windows-kill 4.0.0-beta.23 x64, elevated. 24 of 24 cases as below:

| Case | From the host, target on the host | From the host, target in the container | Both in the container |
| --- | --- | --- | --- |
| `-SIGINT` | `ctrl-c` | exit 4, `permission`; keeps running | `ctrl-c` |
| `-SIGINT --method=kernel32`, `-SIGBREAK --method=kernel32` | `ctrl-c`, `ctrl-break` | exit 6, `routine-mismatch`; keeps running | |
| `-SIGINT --method=helper`, `-SIGBREAK --method=helper` | `ctrl-c`, `ctrl-break` | exit 4, `permission` (Win32 error 5 on attach); keeps running | |
| `-SIGBREAK` | | | `ctrl-break` |
| `-SIGCLOSE`, `-SIGSHUTDOWN`, `-SIGTERM` | `close`, `shutdown`, `close` | exit 6, `routine-mismatch`; keeps running | `close` (`-SIGCLOSE`) |
| `--explain -SIGINT --method=kernel32` | exit 0 | exit 6, `routine-mismatch` | |
| `-SIGKILL --allow-terminate` | exit 1 | exit 1 | exit 1 |

In the probe, as the host saw it, `ntdll.dll` was at the host's address and `kernelbase.dll` at another one, and `kernel32.dll` was Nano Server's `forwarders\KERNEL32.dll`. Not tried: a caller that isn't elevated, Hyper-V isolation, a Server Core image, an image of exactly the host's revision, and `docker run -t` (a pseudo console).
