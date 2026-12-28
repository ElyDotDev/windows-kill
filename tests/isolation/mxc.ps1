<#
What windows-kill's signals do to a target inside a microsoft/mxc process container (the ProcessContainer backend:
an AppContainer process that Windows starts through PSEC), sent from outside the container and from inside it. Each
case outside it runs on the host too, with no container, as the control. Windows only, in a logged-on user's desktop
session. See README.md in this folder.

  powershell -ExecutionPolicy Bypass -File mxc.ps1 [-Mxc C:\wk\mxc\x64\wxc-exec.exe] [-Only <regex on the case names>]

It signals only processes that it started: a probe it starts itself, or the probe that wxc-exec starts for it, by the
PID that probe writes to its own log, and only once Windows confirms that wxc-exec is that process's parent. Inside
the container, the probe signals only the child it started. Each case then ends what is left: the probe, then
wxc-exec, whose job object ends whatever still runs in the container. Writes results.txt here, and each case's files
in logs\.
#>
param([string]$Mxc = 'C:\wk\mxc\x64\wxc-exec.exe', [string]$Only = '.')

$ErrorActionPreference = 'Stop'
$here = $PSScriptRoot
$bin = Join-Path $here 'bin'
$logs = Join-Path $here 'logs'
$results = Join-Path $here 'results.txt'
$wk = Join-Path $bin 'windows-kill.exe'
$probe = Join-Path $bin 'wk_isolation_probe.exe'
$gui = Join-Path $bin 'wk_gui_child.exe'
Add-Type -Path (Join-Path $here 'OwnProbe.cs')
$since = [DateTime]::UtcNow.ToFileTimeUtc() # a target from a file must have started after this

if (Test-Path $logs) { Remove-Item $logs -Recurse -Force }
New-Item -ItemType Directory $logs | Out-Null
if (Test-Path $results) { Remove-Item $results -Force }
function Out-Result([string]$line) { Add-Content -Path $results -Value $line; $line }

# How a probe ended (wk_isolation_probe.exe's exit codes; wk_gui_child.exe exits with 0 on WM_CLOSE).
function Get-Ending([string]$code) {
    $names = @{ '100' = 'ctrl-c'; '101' = 'ctrl-break'; '102' = 'close'; '105' = 'logoff'; '106' = 'shutdown'
        '0' = 'exit 0'; '1' = 'exit 1'; '3' = 'timed out'
    }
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

# The PID in a target's ready file ("ready <pid>", or the PID alone), or 0 if it doesn't come within 20 s.
function Wait-Ready([string]$file, $starter) {
    for ($i = 0; $i -lt 200; $i++) {
        if (Test-Path $file) {
            $found = Select-String -Path $file -Pattern '^(?:ready )?(\d+)$' | Select-Object -First 1
            if ($found) { return [int]$found.Matches[0].Groups[1].Value }
        }
        if ($starter.HasExited) { break }
        Start-Sleep -Milliseconds 100
    }
    0
}

# wxc-exec with a request for one command. Its output to files, as an SDK's pipes: the command then gets a console of
# its own (CREATE_NO_WINDOW). With -SharedConsole, wxc-exec runs in a console of its own, which the command shares.
function Start-Container([string]$command, [string]$log, [bool]$ui, [bool]$sharedConsole) {
    $request = [ordered]@{
        version     = '1.0.0'
        containment = 'processcontainer'
        process     = [ordered]@{ commandLine = $command; timeout = 90000 }
        filesystem  = [ordered]@{ readonlyPaths = @($bin); readwritePaths = @($logs) }
        ui          = @{ disable = -not $ui }
    }
    [IO.File]::WriteAllText("$log.request.json", ($request | ConvertTo-Json -Depth 5))
    if ($sharedConsole) {
        Start-Process -FilePath $Mxc -ArgumentList "`"$log.request.json`"" -WindowStyle Minimized -PassThru
    } else {
        Start-Process -FilePath $Mxc -ArgumentList "`"$log.request.json`"" -NoNewWindow -PassThru `
            -RedirectStandardOutput "$log.out" -RedirectStandardError "$log.err"
    }
}

<#
A case: name; where (host: no container; container: the target in mxc, the sender outside; inside: both in mxc);
send (windows-kill's arguments, without the PID); expect (how the target should end under the prediction in
README.md); exit (windows-kill's expected exit code, 0 by default). Optional: gui (the target is wk_gui_child.exe,
with Win32k on in the container), ui (Win32k on in the container), shared (wxc-exec's console is the target's).
#>
$cases = New-Object System.Collections.Generic.List[hashtable]
$outside = [ordered]@{
    '-SIGINT'                    = 'ctrl-c'
    '-SIGINT --method=kernel32'  = 'ctrl-c'
    '-SIGINT --method=helper'    = 'ctrl-c'
    '-SIGBREAK'                  = 'ctrl-break'
    '-SIGBREAK --method=helper'  = 'ctrl-break'
    '-SIGCLOSE'                  = 'close'
    '-SIGSHUTDOWN'               = 'shutdown'
    '-SIGTERM'                   = 'close'
    '-SIGKILL --allow-terminate' = 'exit 1'
}
foreach ($where in 'host', 'container') {
    foreach ($send in $outside.Keys) { $cases.Add(@{ name = "$where | $send"; where = $where; send = $send; expect = $outside[$send] }) }
    $cases.Add(@{ name = "$where | --explain -SIGINT"; where = $where; send = '--explain -SIGINT'; expect = 'running' })
    $cases.Add(@{ name = "$where, a window | -SIGTERM"; where = $where; send = '-SIGTERM'; expect = 'exit 0'; gui = $true })
}
# wxc-exec is on the target's console too: the helper refuses it, and the kernel32 method doesn't need it.
$cases.Add(@{ name = 'container, shared console | -SIGINT'; where = 'container'; send = '-SIGINT'; expect = 'ctrl-c'; shared = $true })
$cases.Add(@{ name = 'container, shared console | -SIGINT --method=helper'; where = 'container'; send = '-SIGINT --method=helper'
        expect = 'running'; exit = 6; shared = $true
    })
$inside = [ordered]@{
    '-SIGINT'                    = 'ctrl-c'
    '-SIGINT --method=helper'    = 'ctrl-c'
    '-SIGBREAK'                  = 'ctrl-break'
    '-SIGCLOSE'                  = 'close'
    '-SIGTERM'                   = 'close'
    '-SIGKILL --allow-terminate' = 'exit 1'
}
foreach ($send in $inside.Keys) { $cases.Add(@{ name = "inside | $send"; where = 'inside'; send = $send; expect = $inside[$send] }) }
# The same with Win32k on: tells a windows-kill.exe that can't start without it (user32) from the container itself.
$cases.Add(@{ name = 'inside, Win32k on | -SIGINT'; where = 'inside'; send = '-SIGINT'; expect = 'ctrl-c'; ui = $true })

$build = Get-ItemProperty 'HKLM:\SOFTWARE\Microsoft\Windows NT\CurrentVersion'
$admin = (New-Object Security.Principal.WindowsPrincipal ([Security.Principal.WindowsIdentity]::GetCurrent())).IsInRole(
    'Administrators')
Out-Result "Windows $($build.DisplayVersion) $($build.CurrentBuild).$($build.UBR); elevated: $admin; $(& $wk --version)" | Out-Null
if (-not (Test-Path $Mxc)) { Out-Result "DONE: 0 of $($cases.Count) cases: no wxc-exec at $Mxc"; exit 1 }
Out-Result "wxc-exec $((Get-Item $Mxc).VersionInfo.FileVersion) at $Mxc" | Out-Null
# --probe only detects: what this Windows offers to ProcessContainer.
$ErrorActionPreference = 'Continue'
& $Mxc --probe *> (Join-Path $logs 'probe.txt')
Out-Result "wxc-exec --probe: exit $LASTEXITCODE (logs\probe.txt)" | Out-Null
$ErrorActionPreference = 'Stop'

$done = 0
$differ = 0
$n = 0
foreach ($case in $cases) {
    if ($case.name -notmatch $Only) { continue }
    $n++
    $log = Join-Path $logs ('{0:D3}.log' -f $n)
    $ready = if ($case.gui) { "$log.ready" } else { $log }
    $start = if ($case.gui) { "`"$gui`" `"$log.marker`" `"$log.ready`"" } else { "`"$probe`" run `"$log`" 60" }
    $want = if ($case.exit) { $case.exit } else { 0 }
    $starter = $null
    $target = $null
    $held = $null
    $sent = 'not sent'
    $ending = 'not started'
    try {
        if ($case.where -eq 'inside') {
            $starter = Start-Container "`"$probe`" inside `"$log`" `"$wk`" $($case.send) --json" $log ([bool]$case.ui) $false
            for ($i = 0; $i -lt 450 -and -not $starter.HasExited; $i++) {
                if ((Test-Path $log) -and (Select-String -Path $log -Pattern '^child-exit |not-started|not-ready' -Quiet)) { break }
                Start-Sleep -Milliseconds 100
            }
            $lines = if (Test-Path $log) { Get-Content $log } else { @() }
            $wkExit = ($lines | Where-Object { $_ -like 'wk-exit *' }) -replace '^wk-exit ', ''
            $child = ($lines | Where-Object { $_ -like 'child-exit *' }) -replace '^child-exit ', ''
            if ($wkExit) { $sent = "$wkExit $(Get-Summary "$log.wk")" } elseif ($lines) { $sent = $lines -join '; ' }
            if ($child) { $ending = Get-Ending $child }
        } else {
            if ($case.where -eq 'host') {
                $file, $arguments = if ($case.gui) { $gui, "`"$log.marker`" `"$log.ready`"" } else { $probe, "run `"$log`" 60" }
                $starter = Start-Process -FilePath $file -ArgumentList $arguments -WindowStyle Minimized -PassThru
                $id = Wait-Ready $ready $starter
                if ($id -eq $starter.Id) { $target = $starter }
            } else {
                $starter = Start-Container $start $log ([bool]($case.ui -or $case.gui)) ([bool]$case.shared)
                $id = Wait-Ready $ready $starter
                if (-not $id -and (Test-Path "$log.err")) {
                    $ending = "not started: $((Get-Content "$log.err" -Raw) -replace '\s+', ' ')"
                }
                # The PID came from a file in the container's folder: only wxc-exec's own child, and only this run's
                # probe, held open from the check through the send.
                $parent = if ($id) { (Get-CimInstance Win32_Process -Filter "ProcessId=$id").ParentProcessId }
                if ($id -and $parent -ne $starter.Id) { $sent = "refused: $id is not wxc-exec's child" }
                if ($id -and $parent -eq $starter.Id) {
                    $why = $null
                    $held = [OwnProbe]::Open($id, $(if ($case.gui) { $gui } else { $probe }), $since, [ref]$why)
                    if ($held -eq [IntPtr]::Zero) { $sent = "refused: $id is not this run's probe: $why" } else {
                        $sent = Send-Signal $case.send $id $log
                        $code = [OwnProbe]::ExitCode($held, 5000)
                        $ending = if ($null -eq $code) { 'running' } else { Get-Ending "$code" }
                    }
                }
            }
            if ($target) {
                $sent = Send-Signal $case.send $id $log
                $ending = if ($target.WaitForExit(5000)) { Get-Ending "$($target.ExitCode)" } else { 'running' }
            }
        }
        if ($case.gui -and (Test-Path "$log.marker")) { $ending += " ($((Get-Content "$log.marker" -Raw).Trim()))" }
        $done++
    } catch {
        $sent = "error: $($_.Exception.Message)"
    } finally {
        if ($target -and -not $target.HasExited) { try { $target.Kill() } catch {} } # exited meanwhile
        if ($held -and $held -ne [IntPtr]::Zero) { [OwnProbe]::Kill($held); [OwnProbe]::Close($held) }
        if ($starter -and -not $starter.HasExited) { try { $starter.Kill() } catch {} } # wxc-exec: its job ends the rest
    }
    $match = ($ending -like "$($case.expect)*") -and ($sent -like "$want *")
    if (-not $match) { $differ++ }
    Out-Result ("{0} | wk {1} | {2} | predicted: {3}, wk {4} | {5}" -f $case.name, $sent, $ending, $case.expect, $want,
        $(if ($match) { 'as predicted' } else { 'DIFFERS' }))
}
Out-Result "DONE: $done of $n cases, $differ differ from the prediction"
