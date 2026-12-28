# Security policy

## Reporting a vulnerability

Please report security problems privately, not in a public issue: use **Report a vulnerability** on the repository's [Security tab](https://github.com/ElyDotDev/windows-kill/security/advisories/new) (GitHub's private vulnerability reporting). Only the maintainer sees the report.

Include what is affected (the library, `windows-kill.exe`, the helpers, or a package: npm, Python, .NET, Java, Go, Rust or PowerShell, and the version), how to reproduce it, and what an attacker could do with it. A fix is released as soon as it is ready, and the advisory credits you unless you'd rather it didn't.

## Official channels

- GitHub: the [releases page](https://github.com/ElyDotDev/windows-kill/releases)
- npm: `windows-kill`
- PyPI: `windows-kill`
- crates.io: `windows-kill`
- NuGet: `WindowsKill`
- Maven Central: `io.github.elydotdev:windows-kill`
- PowerShell Gallery: `WindowsKill`
- Go: `github.com/ElyDotDev/windows-kill/bindings/go/v4`

A package under another name that bundles windows-kill isn't published by this project. To check that a file was built by this repository's release workflow, run `gh attestation verify <file> --repo ElyDotDev/windows-kill`. Since 4.0.0-beta.24 it covers every package; before, only the release's files. [Checking a download](docs/security.md#checking-a-download) says which file to check for each package, and where to get it. npm and PyPI also show their own attestations for each version.

## Supported versions

| Version | Supported |
| --- | --- |
| 4.x (betas included) | yes |
| 1.x CLI, 3.x library, npm 0.3 | no |

## Scope

windows-kill starts threads in other processes and can end them, but only processes the caller could already open: it gives no rights the caller doesn't have. Of interest are, for example, signaling a process other than the one asked for, a helper that can be made to act for another program, or a crash or memory error in the library, the helpers or the npm addon.
