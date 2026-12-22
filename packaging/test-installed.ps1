# Checks a windows-kill installed by a package manager, as found on PATH: it reports the expected
# version, and its Ctrl+C reaches a program on another console (through the helper) and ends it.
#
# Usage: powershell -ExecutionPolicy Bypass -File packaging\test-installed.ps1 -Version <v>
param([Parameter(Mandatory = $true)][string]$Version)
$ErrorActionPreference = 'Stop'

$command = Get-Command windows-kill -ErrorAction SilentlyContinue
if (-not $command) { throw 'windows-kill is not on PATH' }
"found $($command.Source)"
# The first line is exactly "Windows Kill <version>": 4.0.0 must not pass for 4.0.0-beta.9 found earlier on PATH.
$shown = @(& windows-kill --version)[0]
"windows-kill --version: $shown"
if ($shown -ne "Windows Kill $Version") { throw "expected Windows Kill $Version" }

# ping -t runs until Ctrl+C; Start-Process gives it a console of its own.
$target = Start-Process ping -ArgumentList '-t', '127.0.0.1' -PassThru
Start-Sleep -Seconds 2
& windows-kill -SIGINT --wait=10000 $target.Id
$code = $LASTEXITCODE
if ($code -ne 0 -or -not $target.HasExited) {
    Stop-Process -Id $target.Id -Force -ErrorAction SilentlyContinue
    throw "Ctrl+C to ping (pid $($target.Id)) failed: windows-kill exited with $code"
}
"Ctrl+C ended ping (pid $($target.Id))"
