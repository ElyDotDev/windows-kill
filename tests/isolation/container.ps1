<#
What windows-kill's signals do to a target in a process-isolated Windows container (Docker, --isolation=process),
sent from the host by the target's PID, and from inside the container. Each host case also runs with no container,
as the control. Windows Server with the Containers feature and Docker, elevated (Docker's pipe needs it), in a
logged-on user's session. See README.md in this folder.

  powershell -ExecutionPolicy Bypass -File container.ps1 [-Image <image matching the host's build>] [-Only <regex>]

It signals only processes that it started: a probe it starts itself, or the probe in the container this case started,
by the PID that probe writes to its own log, and only once `docker top` lists that PID in that container. Each case
then ends what is left: the probe, then the container (docker rm -f). Writes results.txt here, and each case's files
in logs\.
#>
param([string]$Image = 'mcr.microsoft.com/windows/nanoserver:ltsc2025', [string]$Only = '.')

$ErrorActionPreference = 'Stop'
$here = $PSScriptRoot
$bin = Join-Path $here 'bin'
$logs = Join-Path $here 'logs'
$results = Join-Path $here 'results.txt'
$wk = Join-Path $bin 'windows-kill.exe'
$probe = Join-Path $bin 'wk_isolation_probe.exe'
Add-Type -Path (Join-Path $here 'OwnProbe.cs')
$since = [DateTime]::UtcNow.ToFileTimeUtc() # a target from a file must have started after this

if (Test-Path $logs) { Remove-Item $logs -Recurse -Force }
New-Item -ItemType Directory $logs | Out-Null
if (Test-Path $results) { Remove-Item $results -Force }
function Out-Result([string]$line) { Add-Content -Path $results -Value $line; $line }

# How a probe ended (wk_isolation_probe.exe's exit codes).
function Get-Ending([string]$code) {
    $names = @{ '100' = 'ctrl-c'; '101' = 'ctrl-break'; '102' = 'close'; '106' = 'shutdown'; '1' = 'exit 1'; '3' = 'timed out' }
    if ($names.ContainsKey($code)) { $names[$code] } elseif ($code -match '^-?\d+$') { 'exit 0x{0:X8}' -f ([int64]$code -band 4294967295) } else { $code }
}

# windows-kill with its JSON in <log>.wk: "<exit code> status=... method=... reason=...".
function Send-Signal([string]$arguments, [int]$id, [string]$log) {
    $ErrorActionPreference = 'Continue' # its stderr, if any, isn't an error here
    $json = & $wk --json ($arguments -split ' ') $id 2>$null
    $code = $LASTEXITCODE
    Set-Content -Path "$log.wk" -Value $json
    "$code $(Get-Summary "$log.wk")"
}

function Get-Summary([string]$file) {
    $text = if (Test-Path $file) { (Get-Content $file -Raw) } else { '' }
    try {
        $r = $text | ConvertFrom-Json
        "status=$($r.status) method=$($r.method) reason=$($r.reason)"
    } catch { "output: $("$text".Trim() -replace '\s+', ' ')" }
}

function Invoke-Docker {
    $ErrorActionPreference = 'Continue'
    & docker @args 2>&1 | ForEach-Object { "$_" }
}

# The PID in a probe's log ("ready <pid>"), or 0 if it doesn't come within 30 s. $running says whether to keep waiting.
function Wait-Ready([string]$file, [scriptblock]$running) {
    for ($i = 0; $i -lt 300; $i++) {
        if (Test-Path $file) {
            $found = Select-String -Path $file -Pattern '^ready (\d+)$' | Select-Object -First 1
            if ($found) { return [int]$found.Matches[0].Groups[1].Value }
        }
        if (-not (& $running)) { break }
        Start-Sleep -Milliseconds 100
    }
    0
}

# One container, process-isolated, running one command from the probe's folder, with logs\ writable as C:\wk-logs.
# ContainerAdministrator: ContainerUser can't write to a folder of the host's.
function Start-Container([string]$name, [string[]]$command) {
    Invoke-Docker run -d --name $name --isolation=process --user ContainerAdministrator -v "${bin}:C:\wk-bin:ro" `
        -v "${logs}:C:\wk-logs" $Image @command
}

<#
A case: name; where (host: no container; container: the target in the container, the sender on the host; inside: both
in the container); send (windows-kill's arguments, without the PID); expect (how the target should end under the
prediction in README.md); exit (windows-kill's expected exit code, 0 by default); reason (in its JSON, if given).
#>
$cases = New-Object System.Collections.Generic.List[hashtable]
$mismatch = @{ expect = 'running'; exit = 6; reason = 'routine-mismatch' }
$outside = [ordered]@{
    '-SIGINT'                         = @{ expect = 'ctrl-c' }
    '-SIGINT --method=kernel32'       = @{ expect = 'ctrl-c' }
    '-SIGINT --method=helper'         = @{ expect = 'ctrl-c' }
    '-SIGBREAK --method=kernel32'     = @{ expect = 'ctrl-break' }
    '-SIGBREAK --method=helper'       = @{ expect = 'ctrl-break' }
    '-SIGCLOSE'                       = @{ expect = 'close' }
    '-SIGSHUTDOWN'                    = @{ expect = 'shutdown' }
    '-SIGTERM'                        = @{ expect = 'close' }
    '-SIGKILL --allow-terminate'      = @{ expect = 'exit 1' }
    '--explain -SIGINT --method=kernel32' = @{ expect = 'running' }
}
# In the container, kernelbase.dll is the image's own file, loaded at another address: the kernel32 method and the
# close and shutdown events refuse with routine-mismatch. The helper's attach is refused with error 5 (seen on
# Windows Server 2025, 2026-12-27), so Ctrl+C and Ctrl+Break by default end with permission.
$refused = @{ expect = 'running'; exit = 4 }
$inContainer = @{
    '-SIGINT'                             = $refused
    '-SIGINT --method=helper'             = $refused
    '-SIGBREAK --method=helper'           = $refused
    '-SIGINT --method=kernel32'           = $mismatch
    '-SIGBREAK --method=kernel32'         = $mismatch
    '-SIGCLOSE'                           = $mismatch
    '-SIGSHUTDOWN'                        = $mismatch
    '-SIGTERM'                            = $mismatch
    '--explain -SIGINT --method=kernel32' = $mismatch
}
foreach ($where in 'host', 'container') {
    foreach ($send in $outside.Keys) {
        $p = if ($where -eq 'container' -and $inContainer.ContainsKey($send)) { $inContainer[$send] } else { $outside[$send] }
        $cases.Add(@{ name = "$where | $send"; where = $where; send = $send; expect = $p.expect; exit = $p.exit; reason = $p.reason })
    }
}
$inside = [ordered]@{ '-SIGINT' = 'ctrl-c'; '-SIGBREAK' = 'ctrl-break'; '-SIGCLOSE' = 'close'; '-SIGKILL --allow-terminate' = 'exit 1' }
foreach ($send in $inside.Keys) { $cases.Add(@{ name = "inside | $send"; where = 'inside'; send = $send; expect = $inside[$send] }) }

$build = Get-ItemProperty 'HKLM:\SOFTWARE\Microsoft\Windows NT\CurrentVersion'
$admin = (New-Object Security.Principal.WindowsPrincipal ([Security.Principal.WindowsIdentity]::GetCurrent())).IsInRole(
    'Administrators')
Out-Result "Windows $($build.DisplayVersion) $($build.CurrentBuild).$($build.UBR); elevated: $admin; $(& $wk --version)" | Out-Null
$server = (Invoke-Docker version --format '{{.Server.Version}} {{.Server.Os}}') -join ' '
if ($LASTEXITCODE -ne 0) { Out-Result "DONE: 0 of $($cases.Count) cases: no Docker engine: $server"; exit 1 }
$imageBuild = (Invoke-Docker image inspect --format '{{.OsVersion}}' $Image) -join ' '
if ($LASTEXITCODE -ne 0) { Out-Result "DONE: 0 of $($cases.Count) cases: no image $Image (docker pull it first)"; exit 1 }
Out-Result "Docker $server; $Image $imageBuild" | Out-Null

$done = 0
$differ = 0
$n = 0
foreach ($case in $cases) {
    if ($case.name -notmatch $Only) { continue }
    $n++
    $tag = '{0:D3}' -f $n
    $log = Join-Path $logs "$tag.log"
    $name = "wk_container_$tag"
    $want = if ($case.exit) { $case.exit } else { 0 }
    $target = $null
    $held = $null
    $started = $false
    $sent = 'not sent'
    $ending = 'not started'
    try {
        if ($case.where -eq 'host') {
            $target = Start-Process -FilePath $probe -ArgumentList "run `"$log`" 60" -WindowStyle Minimized -PassThru
            $id = Wait-Ready $log { -not $target.HasExited }
            if ($id -eq $target.Id) {
                $sent = Send-Signal $case.send $id $log
                $ending = if ($target.WaitForExit(5000)) { Get-Ending "$($target.ExitCode)" } else { 'running' }
            }
        } elseif ($case.where -eq 'inside') {
            $out = Start-Container $name (@('C:\wk-bin\wk_isolation_probe.exe', 'inside', "C:\wk-logs\$tag.log",
                    'C:\wk-bin\windows-kill.exe') + ($case.send -split ' ') + '--json')
            $started = $LASTEXITCODE -eq 0
            if (-not $started) { $ending = "not started: $($out -join ' ')" }
            for ($i = 0; $started -and $i -lt 450; $i++) {
                if ((Test-Path $log) -and (Select-String -Path $log -Pattern '^child-exit |not-started|not-ready' -Quiet)) { break }
                Start-Sleep -Milliseconds 100
            }
            $lines = if (Test-Path $log) { Get-Content $log } else { @() }
            $wkExit = ($lines | Where-Object { $_ -like 'wk-exit *' }) -replace '^wk-exit ', ''
            $child = ($lines | Where-Object { $_ -like 'child-exit *' }) -replace '^child-exit ', ''
            if ($wkExit) { $sent = "$wkExit $(Get-Summary "$log.wk")" } elseif ($lines) { $sent = $lines -join '; ' }
            if ($child) { $ending = Get-Ending $child }
        } else {
            $out = Start-Container $name @('C:\wk-bin\wk_isolation_probe.exe', 'run', "C:\wk-logs\$tag.log", '60')
            $started = $LASTEXITCODE -eq 0
            if (-not $started) { $ending = "not started: $($out -join ' ')" }
            $id = if ($started) { Wait-Ready $log { (Invoke-Docker inspect -f '{{.State.Running}}' $name) -eq 'true' } } else { 0 }
            # The PID came from a file the container wrote: only one docker top lists in this case's container, and
            # only this run's probe, held open from the check through the send. Its image path is the container's.
            $listed = $id -and (Invoke-Docker top $name | Where-Object { $_ -match "^\S+\s+$id\s" })
            if ($id -and -not $listed) { $sent = "refused: $id is not in $name" }
            if ($listed) {
                $why = $null
                $held = [OwnProbe]::Open($id, 'wk_isolation_probe.exe', $since, [ref]$why)
                if ($held -eq [IntPtr]::Zero) { $sent = "refused: $id is not this run's probe: $why" } else {
                    $sent = Send-Signal $case.send $id $log
                    $code = [OwnProbe]::ExitCode($held, 5000)
                    $ending = if ($null -eq $code) { 'running' } else { Get-Ending "$code" }
                }
            }
        }
        $done++
    } catch {
        $sent = "error: $($_.Exception.Message)"
    } finally {
        if ($target -and -not $target.HasExited) { try { $target.Kill() } catch {} } # exited meanwhile
        if ($held -and $held -ne [IntPtr]::Zero) { [OwnProbe]::Kill($held); [OwnProbe]::Close($held) }
        if ($started) { Invoke-Docker rm -f $name | Out-Null }
    }
    $match = ($ending -like "$($case.expect)*") -and ($sent -like "$want *") -and
    (-not $case.reason -or $sent -like "*reason=$($case.reason)*")
    if (-not $match) { $differ++ }
    $predicted = "$($case.expect), wk $want$(if ($case.reason) { " $($case.reason)" })"
    Out-Result ("{0} | wk {1} | {2} | predicted: {3} | {4}" -f $case.name, $sent, $ending, $predicted,
        $(if ($match) { 'as predicted' } else { 'DIFFERS' }))
}
Out-Result "DONE: $done of $n cases, $differ differ from the prediction"
