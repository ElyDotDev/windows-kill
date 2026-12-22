$ErrorActionPreference = 'Stop'
# From packaging/chocolatey in the windows-kill repository, filled in by scripts/make-packages.ps1.

$toolsDir = Split-Path -Parent $MyInvocation.MyCommand.Definition
$version = '@VERSION@'
$base = "https://github.com/ElyDotDev/windows-kill/releases/download/v$version"
$checksums = @{
    x86   = '@SHA256_X86@'
    x64   = '@SHA256_X64@'
    arm64 = '@SHA256_ARM64@'
}

# The build for this system. Chocolatey itself only tells 32-bit from 64-bit, and an x64 build on
# ARM64 can't signal ARM64 processes, so ARM64 is read from the system's own setting, which holds
# the native architecture even in an emulated PowerShell.
$native = (Get-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Control\Session Manager\Environment').PROCESSOR_ARCHITECTURE
if ($env:ChocolateyForceX86 -eq 'true') {
    $arch = 'x86'
} elseif ($native -eq 'ARM64') {
    # before the width check: some Chocolatey versions call ARM64 32-bit
    $arch = 'arm64'
} elseif (Get-OSArchitectureWidth 32) {
    $arch = 'x86'
} else {
    $arch = 'x64'
}

$packageArgs = @{
    packageName   = $env:ChocolateyPackageName
    unzipLocation = $toolsDir
    url           = "$base/windows-kill-$version-$arch.zip"
    checksum      = $checksums[$arch]
    checksumType  = 'sha256'
}
Install-ChocolateyZipPackage @packageArgs

# Only windows-kill.exe gets a shim on PATH. The helpers are run by windows-kill from its own folder.
Get-ChildItem -Path $toolsDir -Recurse -Filter 'wk-helper-*.exe' | ForEach-Object {
    New-Item -ItemType File -Force -Path "$($_.FullName).ignore" | Out-Null
}
