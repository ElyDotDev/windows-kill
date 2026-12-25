# Packages MSVC builds into release zips, one per architecture, with SHA-256 checksums.
#
# Usage: powershell -ExecutionPolicy Bypass -File scripts\package-release.ps1 -Build <dir> [-Out <dir>] [-Tag <tag>]
#   -Build  the -Out folder of build-msvc.ps1 (holds x86\Release, x64\Release, arm64\Release)
#   -Out    where the zips and SHA256SUMS.txt go (default: <repo>\out\dist)
#   -Tag    a release tag such as v4.0.0-beta.1; refused unless it is "v" + the version in the header
#
# The version comes from include\windows_kill.h. Every architecture must be built: a missing file
# fails the script rather than leaving it out of the zip.
param(
    [Parameter(Mandatory = $true)][string]$Build,
    [string]$Out = '',
    [string]$Tag = ''
)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.IO.Compression, System.IO.Compression.FileSystem
$repo = Split-Path -Parent $PSScriptRoot
if (-not $Out) { $Out = Join-Path $repo 'out\dist' }

# The version, as the CLI and the version resources show it: 4.0.0, or 4.0.0-beta.1.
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
if ($Tag -and $Tag -ne "v$version") { throw "tag $Tag does not match the header's version $version (expected v$version)" }

# What each zip holds, from that architecture's build. The x64 zip also carries the 32-bit helper,
# which a 64-bit caller uses for 32-bit targets.
$binaries = @{
    x86   = @('windows-kill.exe', 'windows_kill.dll', 'windows_kill.lib', 'wk-helper-x86.exe')
    x64   = @('windows-kill.exe', 'windows_kill.dll', 'windows_kill.lib', 'wk-helper-x64.exe', 'wk-helper-x86.exe')
    arm64 = @('windows-kill.exe', 'windows_kill.dll', 'windows_kill.lib', 'wk-helper-arm64.exe')
}
$docs = @('LICENSE', 'README.md', 'CHANGELOG.md')
$headers = @('windows_kill.h', 'windows_kill.hpp')

# Every zip entry gets the same time, so the same commit gives the same zips: SOURCE_DATE_EPOCH if set, else the
# commit's time. UTC, whatever the machine's time zone: the zip stores the clock time of this offset.
$epoch = $env:SOURCE_DATE_EPOCH
if (-not $epoch) {
    $epoch = git -C $repo log -1 --format=%ct
    if ($LASTEXITCODE -ne 0 -or -not $epoch) { throw 'no commit time from git; set SOURCE_DATE_EPOCH' }
}
$stamp = [DateTimeOffset]::FromUnixTimeSeconds([long]$epoch)

New-Item -ItemType Directory -Force $Out | Out-Null
$stage = Join-Path $Out 'stage'
if (Test-Path $stage) { Remove-Item -Recurse -Force $stage }
$zips = @()
foreach ($arch in 'x86', 'x64', 'arm64') {
    $name = "windows-kill-$version-$arch"
    $dir = Join-Path $stage $name
    New-Item -ItemType Directory -Force (Join-Path $dir 'include') | Out-Null
    $from = Join-Path $Build "$arch\Release"
    foreach ($f in $binaries[$arch]) { Copy-Item (Join-Path $from $f) $dir }
    foreach ($f in $headers) { Copy-Item (Join-Path $repo "include\$f") (Join-Path $dir 'include') }
    foreach ($f in $docs) { Copy-Item (Join-Path $repo $f) $dir }
    $zip = Join-Path $Out "$name.zip"
    if (Test-Path $zip) { Remove-Item $zip }
    # Entries are named here, with '/': under Windows PowerShell 5.1, Compress-Archive and
    # ZipFile.CreateFromDirectory write '\', which the ZIP format doesn't allow and other platforms'
    # tools extract as file names with backslashes in them.
    $root = (Get-Item $dir).FullName
    $archive = [System.IO.Compression.ZipFile]::Open($zip, [System.IO.Compression.ZipArchiveMode]::Create)
    try {
        foreach ($file in Get-ChildItem -Recurse -File $root) {
            $entry = $name + '/' + $file.FullName.Substring($root.Length + 1).Replace('\', '/')
            $item = $archive.CreateEntry($entry, [System.IO.Compression.CompressionLevel]::Optimal)
            $item.LastWriteTime = $stamp
            $to = $item.Open()
            try {
                $in = [System.IO.File]::OpenRead($file.FullName)
                try { $in.CopyTo($to) } finally { $in.Dispose() }
            } finally {
                $to.Dispose()
            }
        }
    } finally {
        $archive.Dispose()
    }
    $zips += $zip
}
Remove-Item -Recurse -Force $stage

# sha256sum's format, so `sha256sum -c SHA256SUMS.txt` checks the downloads.
$sums = foreach ($zip in $zips) {
    '{0}  {1}' -f (Get-FileHash -Algorithm SHA256 $zip).Hash.ToLower(), (Split-Path -Leaf $zip)
}
[System.IO.File]::WriteAllLines((Join-Path $Out 'SHA256SUMS.txt'), [string[]]$sums)
"version $version"
$zips | ForEach-Object { "packaged $(Split-Path -Leaf $_)" }
