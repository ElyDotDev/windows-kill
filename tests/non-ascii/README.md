# Non-English Windows and a non-ASCII user name

Whether windows-kill works on a German Windows 11 for an account named `Jürgen`, whose profile, `%LOCALAPPDATA%` and
`%TEMP%` have a character outside ASCII. Run by hand on a test VM with a checkpoint to go back to: not part of any build,
package or CI job.

- **`setup.ps1`** makes the VM German (language pack, display language, system locale: code pages 1252 and 850),
  then, after a restart, the standard account `Jürgen` with a random password that only the VM keeps.
- **`build.sh <artifacts>`** builds the probes from one CI run's `powershell-bins`, `node-prebuilds` and
  `python-bins` into `out/non-ascii`.
- **`run.ps1`**, as the VM's administrator, from `C:\wk\german`: the service cases, then the others as `Jürgen` in a
  scheduled task. Python, Node.js and Java come from `C:\runtimes` (`tests/handlers/install-runtimes.ps1`); without
  them their cases are skipped.

Each probe sends Ctrl+C by the helper alone to a `wk_ctrl_child.exe` that `run.ps1` started in a folder with `ü`, `Ω`,
`ж`, `日本` and a space in its path, and a case passes only if the target's handler ran and it exited:

| Case | What |
| --- | --- |
| `go-`, `rust-`, `java-unpack-profile` | the package unpacks its library and helpers to `%LOCALAPPDATA%\windows-kill` in `C:\Users\Jürgen` |
| `go-`, `rust-`, `java-unpack-odd` | the same with `LOCALAPPDATA` set to a folder with characters of no code page, and a space |
| `rust-set-helper-dir` | `wk_set_helper_dir` (through `set_helper_dir`) with such a folder; nothing unpacked |
| `python-`, `node-package-odd` | the package loads its DLL or addon and helpers from such a folder |
| `cli-json-helper` | `windows-kill.exe` run from such a folder, as its own helper there, `--json` |
| `cli-search-path`, `-directory` | `--path=` and `--directory=` with such a path find exactly the target (signal 0: nothing sent) |
| `service-text` | `--service=` with a non-ASCII name: the report shows it in the console's code page, `?` for what it lacks |
| `service-json`, `service-missing-json` | the name in `--json`: ASCII only, `\uXXXX` escapes, and back exactly as given |

The cases signal only the targets that `run.ps1` started, by the PID it got from starting them, and end any of them that
still run. The service is created for the run and deleted after it.
