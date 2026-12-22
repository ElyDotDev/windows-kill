# Runs the module's Pester tests in this PowerShell (run it with powershell.exe for 5.1, pwsh for 7), with
# Pester 5, installed for the current user if missing. Exits non-zero on a failure. -CoverageFile writes the
# module's line coverage there, as JaCoCo XML (for Codecov).
param([string] $CoverageFile)
$ErrorActionPreference = 'Stop'
if (-not (Get-Module -ListAvailable Pester | Where-Object { $_.Version -ge [version]'5.5' })) {
    if ($PSVersionTable.PSEdition -eq 'Desktop') { [Net.ServicePointManager]::SecurityProtocol = 'Tls12' }
    Install-Module Pester -MinimumVersion 5.5 -Scope CurrentUser -Force -SkipPublisherCheck
}
Import-Module Pester -MinimumVersion 5.5
"PowerShell $($PSVersionTable.PSVersion) ($($PSVersionTable.PSEdition))"
$config = New-PesterConfiguration
$config.Run.Path = Join-Path $PSScriptRoot 'tests'
$config.Run.Exit = $true
$config.Output.Verbosity = 'Detailed'
if ($CoverageFile) {
    $config.CodeCoverage.Enabled = $true
    $config.CodeCoverage.Path = Join-Path $PSScriptRoot 'WindowsKill/WindowsKill.psm1'
    $config.CodeCoverage.OutputFormat = 'JaCoCo'
    $config.CodeCoverage.OutputPath = $CoverageFile
    $config.CodeCoverage.UseBreakpoints = $false # the tracer: breakpoints would slow the timed sends
}
Invoke-Pester -Configuration $config
