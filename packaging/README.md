# Packages

Templates for the Chocolatey, Scoop and winget packages. Each one downloads the zips of a GitHub release and checks them against the release's `SHA256SUMS.txt`.

## Making the packages for a release

After the release is published, on Windows:

```
powershell -ExecutionPolicy Bypass -File scripts\make-packages.ps1
```

The version comes from `include\windows_kill.h`, and the checksums from the release's `SHA256SUMS.txt`. The packages go to `dist\packages`:

| Folder | What it is | Where it goes |
|---|---|---|
| `chocolatey\` | `windows-kill.nuspec` and `tools\` | `choco pack`, then `choco push windows-kill.<version>.nupkg --source https://push.chocolatey.org/` with the API key of the `windows-kill` package's owner |
| `scoop\` | `windows-kill.json` | a pull request to a Scoop bucket, or a bucket of our own |
| `winget\` | `manifests\e\ElyDotDev\WindowsKill\<version>\` | a pull request to [microsoft/winget-pkgs](https://github.com/microsoft/winget-pkgs), checked first with `winget validate --manifest <folder>` |

## vcpkg and Conan (the C library)

- `vcpkg/windows-kill/`: the port for [microsoft/vcpkg](https://github.com/microsoft/vcpkg). `make-packages.ps1` fills in the version and the SHA-512 of the tag's source archive, into `dist\packages\vcpkg\ports\windows-kill`. Try it with `vcpkg install windows-kill --overlay-ports=dist\packages\vcpkg\ports`, then submit it as a pull request (with `vcpkg x-add-version`).
- `conan/`: a recipe that builds this checkout: `conan create packaging/conan --build=missing` (add `-o "&:shared=True"` for the DLL). For [ConanCenter](https://github.com/conan-io/conan-center-index), the same recipe with a `source()` that downloads the release.
- `consumer-test/`: a program using the installed package (`find_package`, `windows_kill_copy_helpers`) that sends Ctrl+C through the helper; both packages' tests build and run it.

## MSYS2

`msys2/PKGBUILD` is the recipe for [msys2/MINGW-packages](https://github.com/msys2/MINGW-packages), as `mingw-w64-windows-kill/PKGBUILD`. `make-packages.ps1` fills in the version (pacman's spelling has no `-`: `4.0.0beta10`) and the SHA-256 of the tag's source archive. It builds the library as a DLL, with the headers, the CMake package (`find_package(windows_kill)`), the helper and `windows-kill.exe`. As with any MinGW build, an x64 package has no `wk-helper-x86.exe`.

## Testing

CI's `vcpkg` and `conan` jobs build the port (from the commit, not a release) and the recipe, static and as a DLL, and run `consumer-test`. Its `packages` and `winget` jobs fill in the templates for the newest published release (`make-packages.ps1 -Version <v>`), install it with each of the three package managers on Windows, and run `test-installed.ps1`: the version, and a Ctrl+C to a program on another console.

## Notes

- **Pre-releases.** Package managers install a beta for everyone who asks for `windows-kill`, so packages are published for final versions only.
- **The helpers.** `windows-kill.exe` has the library built in and runs itself as the native helper, so it needs no DLL. A 64-bit build also runs `wk-helper-x86.exe` from its own folder, for 32-bit targets (it resolves a symbolic link to itself to find that folder).
  - Chocolatey and Scoop put a shim on PATH that runs the exe from its folder. Chocolatey's helpers get `.ignore` files so they don't get shims too.
  - winget's manifest sets `ArchiveBinariesDependOnPath`, so winget puts the package folder itself on PATH rather than a link to the exe. The link would work too; the setting keeps the exe next to its helper with nothing to resolve, and the CI test passes with it.
- **vcpkg and Conan** build `wk-helper-x86.exe` too in an x64 MSVC package, with a second CMake build for Win32 (MSBuild), so a 64-bit program can signal 32-bit processes.
- **ARM64.** Scoop and winget pick the ARM64 zip themselves. Chocolatey only tells 32-bit from 64-bit, so its install script reads the system's architecture.
- **Scoop updates.** `checkver` and `autoupdate` let a bucket pick up later releases, with the checksums from `SHA256SUMS.txt`.
