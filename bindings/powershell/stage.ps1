# Copies windows-kill.exe (and for x64, wk-helper-x86.exe, for 32-bit targets) of each architecture from an
# MSVC build (scripts/build-msvc.ps1 -Out <Build>) into WindowsKill\bin\<arch>, as the module ships them.
# Usage: stage.ps1 -Build <build-msvc folder>
param([Parameter(Mandatory = $true)][string]$Build)
$ErrorActionPreference = 'Stop'
$files = @{ x86 = @('windows-kill.exe'); x64 = @('windows-kill.exe', 'wk-helper-x86.exe'); arm64 = @('windows-kill.exe') }
foreach ($arch in $files.Keys) {
    $to = Join-Path $PSScriptRoot "WindowsKill\bin\$arch"
    New-Item -ItemType Directory -Force $to | Out-Null
    foreach ($f in $files[$arch]) { Copy-Item (Join-Path $Build "$arch\Release\$f") $to }
}
Get-ChildItem -Recurse (Join-Path $PSScriptRoot 'WindowsKill\bin') -File | ForEach-Object { $_.FullName }
