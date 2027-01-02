# Security software: what it may see, and how to allow windows-kill

Some of what windows-kill does to reach a program looks, from outside, like what malware does: it can start a thread in another process. Antivirus and EDR products may flag or block that, and Sysmon can log it. This page lists what they can see and why it happens, so that you can recognize it and allow it. It comes from the source code and the products' docs: no EDR product was tested.

## What it does, and why

| What a tool may see | When | Why |
| --- | --- | --- |
| A thread started in the target (`CreateRemoteThread`; [Sysmon](https://learn.microsoft.com/en-us/sysinternals/downloads/sysmon) event 8) | `-SIGINT`, `-SIGBREAK`, `-SIGCLOSE` and `-SIGSHUTDOWN`, whether the target has a window or not; `-SIGTERM` only to a console program without a window of its own | The thread starts at `CtrlRoutine`, Windows' own Ctrl handler in `kernelbase.dll` (`kernel32.dll` on older builds), with the event's number as its argument. The target reacts as to the real key, and nothing else on its console notices. |
| The target opened (Sysmon event 10), and a handle to it with the rights to start a thread and to read and write its memory | The open: every send. Those rights: before that thread | The process is held for the whole send, so that its PID can't be reused, and `CreateRemoteThread` needs these rights. The one read here is the first 32 bytes at `CtrlRoutine`, compared with windows-kill's own: if they differ, no thread is started. |
| A small read of the target's memory | `-SIGINT`, `--explain -SIGINT` | Its process parameters say whether it ignores Ctrl+C. |
| A helper started: `wk-helper-x64.exe`, `wk-helper-x86.exe`, `wk-helper-arm64.exe`, or `windows-kill.exe` starting itself with `--wk-helper` (Sysmon event 1) | A 32-bit target of the x64 build, or Ctrl+C and Ctrl+Break when the thread can't be started, or on a Windows that doesn't export `CtrlRoutine` | The x86 helper starts the thread in a 32-bit program. Where `CtrlRoutine` isn't exported, the native helper finds it, by raising Ctrl+Break on a console of its own, and starts the thread. When the thread can't be started, a helper attaches to the target's console and raises the event there, which has to be done from a separate process. The helper has no window, and exits once it has answered. |
| A process attached to another program's console (`AttachConsole`, `GenerateConsoleCtrlEvent`) | Ctrl+C and Ctrl+Break when the thread can't be started, or `--method=helper` | It raises Ctrl+C or Ctrl+Break without a thread in the target. |
| Window messages to another program | `-SIGTERM` | `WM_CLOSE` to its windows, as `taskkill` without `/F` does. With `--allow-end-session`, the end-session messages an installer sends; with `--allow-thread-quit`, `WM_QUIT`. |
| Many processes opened in a row | `--tree`, `--descendants-only`, and searches (`--name`, `--port`, `--path`, `--directory`, `--command-line`, `--env`) | Each process that may belong to the tree or match is opened, so that its PID can't be reused, then checked. A search also asks for the right to end them, for `--force-after`. |
| Other processes' memory read | `--env` | Windows has no documented call for another process's environment, so it is read from memory. Only the variable asked for is compared; nothing read is printed or kept ([more](security.md#what-you-can-expect)). |
| A process ended (`TerminateProcess`) | `-SIGKILL --allow-terminate`, `--escalate` with `KILL`, `--force-after`, `--close-ends-process`, `--end-batch-prompt` | You asked for it. A helper that doesn't answer in time is ended too. |
| The debug privilege turned on (`SeDebugPrivilege`) | `windows-kill.exe` or npm's `windows-kill` command, run elevated | So that an administrator can reach other accounts' processes. The library never does this ([more](security.md#what-you-can-expect)). |

windows-kill writes nothing into another process's memory, loads no DLL into one, installs no driver or service, and makes no network connections.

**In a package, the source is your own program.** npm, Python, .NET, Go, Java and Rust load the library into `node.exe`, `python.exe` or your program, so that is the process a tool sees starting the thread, or `wk-helper-x86.exe` for a 32-bit target of a 64-bit program. A rule for `windows-kill.exe` covers neither. The PowerShell module runs `windows-kill.exe`.

To see which way a send took, add `--trace`. `--explain` says which it would take, and starts no thread and no helper.

## Do without the thread

```sh
windows-kill -SIGINT --method=helper 4320
```

This sends Ctrl+C or Ctrl+Break through the target's console only, with no thread in the target. The target must have a console and be alone on it, or you add `--allow-console-wide`, and then everything on that console gets the signal. If windows-kill itself (or the program that calls the library) is on that console, the helper refuses, also with `--allow-console-wide`: run it from another console. The close and shutdown events have no such way. If a scan holds the helper up, `--helper-timeout=MS` waits longer than 10 seconds ([How it works](../README.md#how-it-works)).

## Allow it

Prefer a rule for the one detection that fired, for the files or programs that need it, over turning a protection off. An antivirus exclusion may not cover the EDR's own detections: products usually keep the two apart.

**By path.** Put `windows-kill.exe` (and `wk-helper-x86.exe`, on x64) in a folder only administrators can write to, such as one under `C:\Program Files`, and allow those files there. A path rule trusts whatever is at that path, so don't make one for a folder the user can write to. That includes `%LOCALAPPDATA%\windows-kill`, where the Go, Java and Rust packages unpack their files by default: each one's README says how to use another folder.

**By hash.** This is the strictest rule, and it has to be renewed with each release. The release's `SHA256SUMS.txt` has the hashes of the downloads (the zips and packages), not of the programs inside. So check the zip first, then take the hashes of what you unpacked from it:

```powershell
Get-FileHash windows-kill-4.0.0-beta.27-x64.zip    # must be the one in SHA256SUMS.txt
Expand-Archive windows-kill-4.0.0-beta.27-x64.zip -DestinationPath unpacked
Get-ChildItem unpacked -Recurse -Include *.exe, *.dll | Get-FileHash    # the hashes to allow
```

`gh attestation verify` also proves that the zip was built from this repository ([Checking a download](security.md#checking-a-download)).

**By publisher: not yet.** Releases aren't code-signed today, so there is no publisher to allow ([code signing policy](../README.md#code-signing-policy)). Once they are, the certificate will be SignPath Foundation's, which signs other projects too: a rule should then also name the product or the file.

In Microsoft's products:

- **Defender Antivirus:** a [file or folder exclusion](https://learn.microsoft.com/en-us/defender-endpoint/configure-exclusions-microsoft-defender-antivirus).
- **Defender for Endpoint:** an ["allow" indicator for the file's hash](https://learn.microsoft.com/en-us/defender-endpoint/indicator-file).
- **Attack surface reduction:** the [rule against executables that aren't common, old or trusted enough](https://learn.microsoft.com/en-us/defender-endpoint/attack-surface-reduction-rules-reference) may stop a new release that isn't signed; exclude the files from that rule.
- **Sysmon** only logs: if the events are noise, exclude only the ones you see. Events 8 and 10 have the program in `SourceImage`, and event 1 (a helper started) in `Image` and `ParentImage`. Name the full path, and the target too where you can: an exclusion for `node.exe` or `python.exe` as the source also hides what every other script in it does.
