<#
Checks the repository's PowerShell (the files git tracks) with PSScriptAnalyzer and PSScriptAnalyzerSettings.psd1:
its rules, then its formatting (Invoke-Formatter). With -Fix, formats the files in place instead of failing on
formatting. Exit code: 1 when any problem is left (each is printed).

Needs the PSScriptAnalyzer module: Install-Module PSScriptAnalyzer -RequiredVersion 1.25.0 -Scope CurrentUser
#>
param([switch]$Fix)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$settings = Join-Path $root 'PSScriptAnalyzerSettings.psd1'
Import-Module PSScriptAnalyzer -MinimumVersion 1.25.0

$files = @(git -C $root ls-files '*.ps1' '*.psm1' '*.psd1' | ForEach-Object { Join-Path $root $_ })
if ($LASTEXITCODE -ne 0 -or $files.Count -eq 0) { throw 'git ls-files found no PowerShell files' }
$problems = 0
foreach ($file in $files) {
    $text = [System.IO.File]::ReadAllText($file)
    $formatted = Invoke-Formatter -ScriptDefinition $text -Settings $settings
    if ($formatted -ne $text) {
        if ($Fix) {
            $bom = [System.IO.File]::ReadAllBytes($file)[0] -eq 0xEF # Windows PowerShell 5.1 needs one for non-ASCII
            [System.IO.File]::WriteAllText($file, $formatted, (New-Object System.Text.UTF8Encoding $bom))
        } else {
            "${file}: not formatted (scripts/format.sh powershell formats it)"
            $problems++
        }
    }
    foreach ($r in Invoke-ScriptAnalyzer -Path $file -Settings $settings) {
        "$($file):$($r.Line): $($r.RuleName): $($r.Message)"
        $problems++
    }
}
exit [int]($problems -gt 0) # not the count: exit codes wrap at 256
