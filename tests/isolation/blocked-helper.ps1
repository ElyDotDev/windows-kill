<#
A helper that a policy keeps from starting: windows-kill reports helper-missing with Windows' own error in
win32_error, and sends nothing. The missing folder (3) and the damaged file (193) are in the integration test
helper_attach; these need a policy, so they run by hand on a test VM. Windows only, in a logged-on user's desktop
session, not elevated. See README.md in this folder.

  powershell -ExecutionPolicy Bypass -File blocked-helper.ps1 [-Only <regex on the case names>]

Each case has a folder here with windows-kill.exe and its helpers, and runs `windows-kill --method=kernel32 -SIGINT`
on an x86 probe it started. The x64 windows-kill.exe is its own native helper, and --method=helper uses it; the one
separate file it starts is wk-helper-x86.exe, for the kernel32 method on an x86 target. Only the case's own copy of
that file is blocked.

  none       no policy, the control: the helper runs, the probe gets Ctrl+C
  deny       an ACE that denies Everyone execute, which this driver adds and takes away: 5 (access denied)
  applocker  an AppLocker rule, from blocked-policy.ps1: 1260 (blocked by policy)
  wdac       an App Control for Business (WDAC) policy, from blocked-policy.ps1: 4551

A case whose policy blocked-policy.ps1 didn't apply (applied.txt) is skipped. It signals only the probes it started,
and ends each one that still runs. Writes results.txt here, and each case's files in logs\.
#>
param([string]$Only = '.')

$ErrorActionPreference = 'Stop'
$here = $PSScriptRoot
$bin = Join-Path $here 'bin'
$logs = Join-Path $here 'logs'
$results = Join-Path $here 'results.txt'
$probe = Join-Path $bin 'wk_isolation_probe_x86.exe'
$applied = @(Get-Content (Join-Path $here 'applied.txt') -ErrorAction SilentlyContinue)

if (Test-Path $logs) { Remove-Item $logs -Recurse -Force }
New-Item -ItemType Directory $logs | Out-Null
if (Test-Path $results) { Remove-Item $results -Force }
function Out-Result([string]$line) { Add-Content -Path $results -Value $line; $line }

# The probe's PID from its log ("ready <pid>"), or 0 if it doesn't come within 20 s.
function Wait-Ready([string]$file, $starter) {
    for ($i = 0; $i -lt 200 -and -not $starter.HasExited; $i++) {
        # Test-Path first: Select-String on a missing file throws under Stop, whatever -ErrorAction says.
        $found = if (Test-Path $file) { Select-String -Path $file -Pattern '^ready (\d+)$' | Select-Object -First 1 }
        if ($found) { return [int]$found.Matches[0].Groups[1].Value }
        Start-Sleep -Milliseconds 100
    }
    0
}

# name, expected win32_error (0: the control, delivered).
$cases = [ordered]@{ none = 0; deny = 5; applocker = 1260; wdac = 4551 }

$build = Get-ItemProperty 'HKLM:\SOFTWARE\Microsoft\Windows NT\CurrentVersion'
$admin = (New-Object Security.Principal.WindowsPrincipal ([Security.Principal.WindowsIdentity]::GetCurrent())).IsInRole(
    'Administrators')
Out-Result "Windows $($build.EditionID) $($build.DisplayVersion) $($build.CurrentBuild).$($build.UBR); elevated: $admin; $(& (Join-Path $bin 'windows-kill.exe') --version); policies applied: $($applied -join ' ')" | Out-Null

$done = 0
$differ = 0
$n = 0
$skipped = @()
foreach ($name in $cases.Keys) {
    if ($name -notmatch $Only) { continue }
    if ($name -notin 'none', 'deny' -and $name -notin $applied) { $skipped += $name; continue }
    $n++
    $winError = $cases[$name]
    $want = if ($winError) { '6 status=method-unavailable reason=helper-missing win32=' + $winError } else { '0 status=ok' }
    $expect = if ($winError) { 'running' } else { 'ctrl-c' }
    $folder = Join-Path $here $name
    $helper = Join-Path $folder 'wk-helper-x86.exe'
    $log = Join-Path $logs "$name.log"
    $target = $null
    $denied = $false
    $sent = 'not sent'
    $ending = 'not started'
    try {
        New-Item -ItemType Directory $folder -Force | Out-Null
        Copy-Item (Join-Path $bin 'windows-kill.exe'), (Join-Path $bin 'wk-helper-x86.exe') $folder -Force
        if ($name -eq 'deny') {
            # This user owns the copy, so it may change its ACL without elevation.
            icacls $helper /deny '*S-1-1-0:(X)' | Out-Null
            if ($LASTEXITCODE) { throw "icacls /deny: exit $LASTEXITCODE" }
            $denied = $true
        }
        $target = Start-Process -FilePath $probe -ArgumentList "run `"$log`" 30" -WindowStyle Minimized -PassThru
        $id = Wait-Ready $log $target
        if ($id -ne $target.Id) { throw "the probe didn't get ready (PID $id, started $($target.Id))" }
        $ErrorActionPreference = 'Continue' # windows-kill's stderr, if any, isn't an error here
        $json = & (Join-Path $folder 'windows-kill.exe') --json --method=kernel32 -SIGINT $id 2>$null
        $code = $LASTEXITCODE
        $ErrorActionPreference = 'Stop'
        Set-Content -Path "$log.wk" -Value $json
        try {
            $r = $json | ConvertFrom-Json
            $sent = "$code status=$($r.status)" + $(if ($r.status -ne 'ok') { " reason=$($r.reason) win32=$($r.win32_error)" })
        } catch { $sent = "$code output: $("$json".Trim() -replace '\s+', ' ')" }
        $ending = if (-not $target.WaitForExit(2000)) { 'running' } elseif ($target.ExitCode -eq 100) { 'ctrl-c' } else {
            "exit $($target.ExitCode)"
        }
        $done++
    } catch {
        $sent = "error: $($_.Exception.Message)"
    } finally {
        if ($target -and -not $target.HasExited) { try { $target.Kill() } catch {} } # exited meanwhile
        if ($denied) { icacls $helper /remove:d '*S-1-1-0' | Out-Null }
    }
    $match = ($sent -eq $want) -and ($ending -eq $expect)
    if (-not $match) { $differ++ }
    Out-Result ('{0} | wk {1} | {2} | predicted: wk {3}, {4} | {5}' -f $name, $sent, $ending, $want, $expect,
        $(if ($match) { 'as predicted' } else { 'DIFFERS' }))
}
$tail = if ($skipped) { "; skipped, policy not applied: $($skipped -join ' ')" } else { '' }
Out-Result "DONE: $done of $n cases, $differ differ from the prediction$tail"
