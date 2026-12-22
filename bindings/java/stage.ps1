# Copies each architecture's windows_kill.dll and helpers into the JAR's resources, from a folder laid out as
# CI's python-bins artifact (win_amd64, win32, win_arm64; bindings/python/scripts/stage_bin.py makes it).
# Usage: stage.ps1 -From <folder>
param([Parameter(Mandatory = $true)][string]$From)
$ErrorActionPreference = 'Stop'
$map = @{ win_amd64 = 'x64'; win32 = 'x86'; win_arm64 = 'arm64' }
foreach ($wheel in $map.Keys) {
    $to = Join-Path $PSScriptRoot "src\main\resources\io\github\elydotdev\windowskill\native\$($map[$wheel])"
    New-Item -ItemType Directory -Force $to | Out-Null
    Copy-Item (Join-Path $From "$wheel\*") $to
}
Get-ChildItem -Recurse (Join-Path $PSScriptRoot 'src\main\resources') -File | ForEach-Object { $_.FullName }
