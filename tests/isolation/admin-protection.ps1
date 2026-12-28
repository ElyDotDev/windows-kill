<#
What windows-kill can signal under Windows Administrator protection, where an elevated program runs under a separate,
system-managed admin account: A, from a caller that isn't elevated to an elevated target (the prediction: refused,
with permission, and nothing sent); B, from an elevated caller to targets that aren't elevated; C, from an elevated
caller to elevated targets. Windows only, in the desktop session of a user in Administrators, started without
elevation. It asks for elevation once: someone at the machine's console has to allow it. See README.md here.

  powershell -ExecutionPolicy Bypass -File admin-protection.ps1

It signals only processes that it started. The elevated part (this script with -Part elevated) starts its own
targets, and gets the PIDs of the others from the part that started them, through files in logs\. Every target ends
by itself after 150 s, and each part ends what it started that still runs. Writes results.txt here.
#>
param([ValidateSet('user', 'elevated')][string]$Part = 'user', [long]$Since = 0)

$ErrorActionPreference = 'Stop'
$here = $PSScriptRoot
$logs = Join-Path $here 'logs'
$wk = Join-Path $here 'bin\windows-kill.exe'
$probe = Join-Path $here 'bin\wk_isolation_probe.exe'
Add-Type -Path (Join-Path $here 'OwnProbe.cs')
# A target from a file must have started after this: the user part's start, which it gives the elevated part.
if ($Since -eq 0) { $Since = [DateTime]::UtcNow.ToFileTimeUtc() }
# Each signal, and how a target that gets it ends (wk_isolation_probe.exe's exit codes, README.md).
$signals = [ordered]@{
    '-SIGINT'                    = 'ctrl-c'
    '-SIGBREAK'                  = 'ctrl-break'
    '-SIGCLOSE'                  = 'close'
    '-SIGTERM'                   = 'close'
    '-SIGKILL --allow-terminate' = 'exit 1'
    '-SIGINT --method=helper'    = 'ctrl-c'
}
$sends = @($signals.Keys)

function Get-Ending([string]$code) {
    $names = @{ '100' = 'ctrl-c'; '101' = 'ctrl-break'; '102' = 'close'; '106' = 'shutdown'; '1' = 'exit 1'; '3' = 'timed out' }
    if ($names.ContainsKey($code)) { $names[$code] } else { 'exit 0x{0:X8}' -f ([int64]$code -band 4294967295) }
}

# windows-kill with its JSON in <log>.wk: "<exit code> status=... method=... reason=...".
function Send-Signal([string]$arguments, [int]$id, [string]$log) {
    $ErrorActionPreference = 'Continue' # its stderr, if any, isn't an error here
    $json = & $wk --json ($arguments -split ' ') $id 2>$null
    $code = $LASTEXITCODE
    Set-Content -Path "$log.wk" -Value $json
    try {
        $r = "$json" | ConvertFrom-Json
        "$code status=$($r.status) method=$($r.method) reason=$($r.reason)"
    } catch { "$code output: $json" }
}

# A send to a PID from a file that the other part wrote: only to this run's probe, held open from the check through
# the send. Otherwise "refused: ...", and nothing is sent.
function Send-Checked([string]$arguments, [int]$id, [string]$log) {
    $why = $null
    $held = [OwnProbe]::Open($id, $probe, $Since, [ref]$why)
    if ($held -eq [IntPtr]::Zero) { return "refused: $id is not this run's probe: $why" }
    try { Send-Signal $arguments $id $log } finally { [OwnProbe]::Close($held) }
}

function Start-Probe([string]$log) {
    $process = Start-Process -FilePath $probe -ArgumentList "run `"$log`" 150" -WindowStyle Minimized -PassThru
    for ($i = 0; $i -lt 100 -and -not $process.HasExited; $i++) {
        if ((Test-Path $log) -and (Select-String -Path $log -Pattern "^ready $($process.Id)$" -Quiet)) { return $process }
        Start-Sleep -Milliseconds 100
    }
    throw "the probe $log did not get ready"
}

# How a target ended, within 5 s, and whether its handler logged an event.
function Get-State($process, [string]$log) {
    $ending = if ($process.WaitForExit(5000)) { Get-Ending "$($process.ExitCode)" } else { 'running' }
    $events = @(Select-String -Path $log -Pattern '^event ' | ForEach-Object { $_.Line })
    if ($events) { "$ending, logged: $($events -join ', ')" } else { "$ending, no event logged" }
}

function Format-Result([string]$name, [string]$sent, [string]$state, [string]$expect, [int]$want) {
    $match = ($state -like "$expect*") -and ($sent -like "$want *")
    '{0} | wk {1} | {2} | predicted: {3}, wk {4} | {5}' -f $name, $sent, $state, $expect, $want,
    $(if ($match) { 'as predicted' } else { 'DIFFERS' })
}

function Wait-File([string]$file, [int]$seconds) {
    for ($i = 0; $i -lt $seconds * 10 -and -not (Test-Path $file); $i++) { Start-Sleep -Milliseconds 100 }
    Test-Path $file
}

function Stop-Own($processes) {
    foreach ($p in $processes) { if ($p -and -not $p.HasExited) { try { $p.Kill() } catch {} } } # exited meanwhile
}

$identity = [Security.Principal.WindowsIdentity]::GetCurrent()
$elevated = (New-Object Security.Principal.WindowsPrincipal $identity).IsInRole('Administrators')
$label = ((whoami /groups) -match 'Mandatory Label') -replace '\s{2,}.*', ''
$who = "$($identity.Name) ($($identity.User.Value)), elevated: $elevated, $label"

if ($Part -eq 'elevated') {
    $out = Join-Path $logs 'elevated.txt'
    $own = New-Object System.Collections.Generic.List[object]
    try {
        Add-Content $out "elevated part: $who"
        if (-not (Wait-File (Join-Path $logs 'u-pids.txt') 60)) { throw 'no u-pids.txt from the other part' }
        $ids = @(Get-Content (Join-Path $logs 'u-pids.txt'))
        # B: to the targets of the part that isn't elevated, which records how they end. The debug privilege, as
        # windows-kill.exe turns it on, lets the check open them when they belong to another account.
        try { [Diagnostics.Process]::EnterDebugMode() } catch {}
        for ($i = 0; $i -lt $sends.Count; $i++) {
            Set-Content (Join-Path $logs "b-$i.sent") (Send-Checked $sends[$i] ([int]$ids[$i]) (Join-Path $logs "b-$i"))
        }
        # C: to targets that this part started.
        for ($i = 0; $i -lt $sends.Count; $i++) {
            $log = Join-Path $logs "c-$i.log"
            $target = Start-Probe $log
            $own.Add($target)
            $sent = Send-Signal $sends[$i] $target.Id $log
            Add-Content $out (Format-Result "C elevated -> elevated | $($sends[$i])" $sent (Get-State $target $log) $signals[$sends[$i]] 0)
        }
        # A: targets for the other part to signal; this part records whether anything reached them.
        $targets = @(for ($i = 0; $i -lt $sends.Count + 1; $i++) { Start-Probe (Join-Path $logs "a-$i.log") })
        $own.AddRange($targets)
        Set-Content "$logs\a-pids.tmp" ($targets | ForEach-Object { $_.Id })
        Move-Item "$logs\a-pids.tmp" "$logs\a-pids.txt"
        if (-not (Wait-File (Join-Path $logs 'a-done') 300)) { Add-Content $out 'the other part did not finish A' }
        for ($i = 0; $i -lt $targets.Count; $i++) {
            Set-Content (Join-Path $logs "a-$i.state") (Get-State $targets[$i] (Join-Path $logs "a-$i.log"))
        }
    } catch {
        Add-Content $out "elevated part stopped: $($_.Exception.Message)"
    } finally {
        Stop-Own $own
        Set-Content (Join-Path $logs 'elevated-done') ''
    }
    exit 0
}

$results = Join-Path $here 'results.txt'
function Out-Result([string]$line) { Add-Content -Path $results -Value $line; $line }
if (Test-Path $logs) { Remove-Item $logs -Recurse -Force }
New-Item -ItemType Directory $logs | Out-Null
if (Test-Path $results) { Remove-Item $results -Force }

$build = Get-ItemProperty 'HKLM:\SOFTWARE\Microsoft\Windows NT\CurrentVersion'
Out-Result "Windows $($build.DisplayVersion) $($build.CurrentBuild).$($build.UBR); $(& $wk --version)" | Out-Null
Out-Result "this part: $who" | Out-Null
$policy = Get-ItemProperty 'HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Policies\System'
$values = $policy.PSObject.Properties | Where-Object { $_.Name -match 'AdminApproval|Administrator|ConsentPrompt|EnableLUA' }
Out-Result "UAC policy values: $(($values | ForEach-Object { "$($_.Name)=$($_.Value)" }) -join ', ')" | Out-Null
if ($elevated) { Out-Result 'DONE: not run: this part must start without elevation'; exit 1 }
if (-not ((whoami /groups) -match 'S-1-5-32-544')) { Out-Result 'DONE: not run: the user is not in Administrators'; exit 1 }

$own = New-Object System.Collections.Generic.List[object]
$lines = New-Object System.Collections.Generic.List[string]
try {
    try {
        $null = Start-Process powershell.exe -Verb RunAs -WindowStyle Minimized -ArgumentList @(
            '-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', "`"$PSCommandPath`"", '-Part', 'elevated', '-Since', $Since)
    } catch { throw "no elevation (refused or cancelled?): $($_.Exception.Message)" }
    # B's targets, for the elevated part to signal.
    $targets = @(for ($i = 0; $i -lt $sends.Count; $i++) { Start-Probe (Join-Path $logs "u-$i.log") })
    $own.AddRange($targets)
    Set-Content "$logs\u-pids.tmp" ($targets | ForEach-Object { $_.Id })
    Move-Item "$logs\u-pids.tmp" "$logs\u-pids.txt"

    # A: to the elevated part's targets, checked first. A send that isn't refused counts, whatever reached the target.
    if (-not (Wait-File (Join-Path $logs 'a-pids.txt') 300)) { throw 'no a-pids.txt from the elevated part' }
    $ids = @(Get-Content (Join-Path $logs 'a-pids.txt'))
    $aSends = $sends + '--explain -SIGINT'
    $aSent = @(for ($i = 0; $i -lt $ids.Count; $i++) { Send-Checked $aSends[$i] ([int]$ids[$i]) (Join-Path $logs "a-$i") })
    Set-Content (Join-Path $logs 'a-done') ''
    if (-not (Wait-File (Join-Path $logs 'elevated-done') 120)) { throw 'the elevated part did not finish' }
    for ($i = 0; $i -lt $ids.Count; $i++) {
        $state = Get-Content (Join-Path $logs "a-$i.state") -ErrorAction SilentlyContinue
        # As the runs of 2026-12-29 showed, with classic UAC and with Administrator protection: terminate goes through,
        # and --explain reports the helper as unsure (exit 0). Every other signal is refused with permission.
        $expect, $want = switch ($aSends[$i]) {
            '-SIGKILL --allow-terminate' { 'exit 1', 0 }
            '--explain -SIGINT' { 'running, no event logged', 0 }
            default { 'running, no event logged', 4 }
        }
        $lines.Add((Format-Result "A not elevated -> elevated | $($aSends[$i])" $aSent[$i] "$state" $expect $want))
    }
    for ($i = 0; $i -lt $sends.Count; $i++) {
        $sent = Get-Content (Join-Path $logs "b-$i.sent") -ErrorAction SilentlyContinue
        $state = Get-State $targets[$i] (Join-Path $logs "u-$i.log")
        $lines.Add((Format-Result "B elevated -> not elevated | $($sends[$i])" "$sent" $state $signals[$sends[$i]] 0))
    }
} catch {
    $lines.Add("stopped: $($_.Exception.Message)")
} finally {
    Stop-Own $own
}
foreach ($line in $lines) { Out-Result $line | Out-Null }
if (Test-Path (Join-Path $logs 'elevated.txt')) { Get-Content (Join-Path $logs 'elevated.txt') | ForEach-Object { Out-Result $_ | Out-Null } }
$all = @(Get-Content $results | Where-Object { $_ -match '\| (as predicted|DIFFERS)$' })
Out-Result "DONE: $($all.Count) of $(3 * $sends.Count + 1) cases, $(@($all | Where-Object { $_ -like '*DIFFERS' }).Count) differ from the prediction"
