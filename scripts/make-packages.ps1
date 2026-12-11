# Fills in the Chocolatey, Scoop and winget templates in packaging\ for one release.
#
# Usage: powershell -ExecutionPolicy Bypass -File scripts\make-packages.ps1 [-Version <v>] [-Sums <file>] [-Out <dir>] [-ReleaseDate yyyy-mm-dd]
#   -Version      a published release, such as 4.0.0 (default: the version in include\windows_kill.h)
#   -Sums         the release's SHA256SUMS.txt (default: downloaded from the GitHub release)
#   -Out          where the packages go (default: <repo>\dist\packages)
#   -ReleaseDate  for winget (default: today)
#
# Without -Version, the version comes from include\windows_kill.h, as in package-release.ps1. Output:
#   chocolatey\   windows-kill.nuspec and tools\, for `choco pack`
#   scoop\        windows-kill.json, for a bucket
#   winget\       manifests\e\ElyDotDev\WindowsKill\<version>\, for winget-pkgs
#   vcpkg\        ports\windows-kill\, for microsoft/vcpkg (or an overlay: --overlay-ports=<that folder>)
#   msys2\        mingw-w64-windows-kill\PKGBUILD, for msys2/MINGW-packages
param(
    [string]$Version = '',
    [string]$Sums = '',
    [string]$Out = '',
    [string]$ReleaseDate = ''
)
$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent $PSScriptRoot
if (-not $Out) { $Out = Join-Path $repo 'dist\packages' }
if (-not $ReleaseDate) { $ReleaseDate = Get-Date -Format 'yyyy-MM-dd' }

if ($Version) {
    if ($Version -notmatch '^[0-9]+\.[0-9]+\.[0-9]+(-[0-9A-Za-z.]+)?$') { throw "not a version: $Version" }
    $version = $Version
} else {
    $header = Get-Content (Join-Path $repo 'include\windows_kill.h')
    function Get-Define([string]$pattern, [string]$what) {
        foreach ($line in $header) {
            if ($line -match $pattern) { return $Matches[1] }
        }
        throw "$what not found in include\windows_kill.h"
    }
    $parts = foreach ($p in 'MAJOR', 'MINOR', 'PATCH') { Get-Define "^#define WK_VERSION_$p +([0-9]+)$" "WK_VERSION_$p" }
    $label = Get-Define '^#define WK_VERSION_PRERELEASE +"([0-9A-Za-z.]*)"$' 'WK_VERSION_PRERELEASE'
    $version = $parts -join '.'
    if ($label) { $version += '-' + $label }
}

# The checksums of the three zips, from SHA256SUMS.txt.
if ($Sums) {
    $sumLines = Get-Content $Sums
} else {
    [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
    $url = "https://github.com/ElyDotDev/windows-kill/releases/download/v$version/SHA256SUMS.txt"
    $content = (Invoke-WebRequest -UseBasicParsing $url).Content
    # Windows PowerShell 5.1 returns a download it doesn't see as text as bytes.
    if ($content -is [byte[]]) { $content = [System.Text.Encoding]::UTF8.GetString($content) }
    $sumLines = $content -split "`r?`n"
}
$tokens = @{ '@VERSION@' = $version; '@RELEASE_DATE@' = $ReleaseDate }

# vcpkg checks the release's source archive (GitHub's tarball of the tag) by SHA-512.
$tarball = Join-Path ([System.IO.Path]::GetTempPath()) "windows-kill-v$version.tar.gz"
[Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
Invoke-WebRequest -UseBasicParsing "https://github.com/ElyDotDev/windows-kill/archive/v$version.tar.gz" -OutFile $tarball
$tokens['@SOURCE_SHA512@'] = (Get-FileHash $tarball -Algorithm SHA512).Hash.ToLowerInvariant()
$tokens['@SOURCE_SHA256@'] = (Get-FileHash $tarball -Algorithm SHA256).Hash.ToLowerInvariant() # MSYS2
# pacman's version has no '-': 4.0.0-beta.10 is 4.0.0beta10, which pacman orders before 4.0.0. A label
# that starts with a digit (4.0.0-1.2) gets 'pre' (4.0.0pre12), as pacman orders 4.0.0.12 after 4.0.0.
$pkgver = $version
if ($version -match '^([0-9.]+)-(.+)$') {
    $core = $Matches[1] # the -match below replaces $Matches
    $pkglabel = $Matches[2] -replace '[^A-Za-z0-9]', ''
    if ($pkglabel -match '^[0-9]') { $pkglabel = "pre$pkglabel" }
    $pkgver = $core + $pkglabel
}
$tokens['@PKGVER@'] = $pkgver
Remove-Item $tarball
foreach ($arch in 'x86', 'x64', 'arm64') {
    $name = "windows-kill-$version-$arch.zip"
    $hash = foreach ($line in $sumLines) {
        if ($line -match "^([0-9a-f]{64})  $([regex]::Escape($name))$") { $Matches[1] }
    }
    if (-not $hash) { throw "no checksum for $name" }
    $tokens["@SHA256_$($arch.ToUpper())@"] = $hash
}

# Copies a template with every token replaced; a token left over fails the script.
function Write-Filled([string]$from, [string]$to) {
    $text = [System.IO.File]::ReadAllText($from)
    foreach ($key in $tokens.Keys) { $text = $text.Replace($key, $tokens[$key]) }
    if ($text -match '@[A-Z0-9_]+@') { throw "$from still has $($Matches[0])" }
    New-Item -ItemType Directory -Force (Split-Path -Parent $to) | Out-Null
    [System.IO.File]::WriteAllText($to, $text, (New-Object System.Text.UTF8Encoding $false))
}

if (Test-Path $Out) { Remove-Item -Recurse -Force $Out }
$templates = Join-Path $repo 'packaging'
Write-Filled "$templates\chocolatey\windows-kill.nuspec" "$Out\chocolatey\windows-kill.nuspec"
Write-Filled "$templates\chocolatey\tools\chocolateyinstall.ps1" "$Out\chocolatey\tools\chocolateyinstall.ps1"
Write-Filled "$templates\scoop\windows-kill.json" "$Out\scoop\windows-kill.json"
$wingetDir = "$Out\winget\manifests\e\ElyDotDev\WindowsKill\$version"
foreach ($file in Get-ChildItem "$templates\winget\*.yaml") {
    Write-Filled $file.FullName (Join-Path $wingetDir $file.Name)
}
foreach ($file in Get-ChildItem "$templates\vcpkg\windows-kill" -File) {
    Write-Filled $file.FullName "$Out\vcpkg\ports\windows-kill\$($file.Name)"
}
# LF: makepkg reads it as a bash script.
$pkgbuild = "$Out\msys2\mingw-w64-windows-kill\PKGBUILD"
Write-Filled "$templates\msys2\PKGBUILD" $pkgbuild
[System.IO.File]::WriteAllText($pkgbuild, ([System.IO.File]::ReadAllText($pkgbuild) -replace "`r`n", "`n"), (New-Object System.Text.UTF8Encoding $false))
"version $version"
Get-ChildItem -Recurse -File $Out | ForEach-Object { 'wrote ' + $_.FullName.Substring((Get-Item $Out).FullName.Length + 1) }
