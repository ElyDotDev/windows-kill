# Runs probe5.ps1 as a scheduled task of this user, then stops it: with Task Scheduler's End (schtasks /End), or with
# windows-kill. Started by run.ps1, in Windows PowerShell 5.1.
#
#   task.ps1 end
#   task.ps1 send <windows-kill's arguments, without the PID>
#
# Elevated, the task logs on by itself (S4U: no desktop, as "Run whether user is logged on or not"); otherwise it runs
# in this user's desktop session. Its script writes its PID first, and only that PID is signaled. The task is ended and
# deleted when this script ends; if this script is ended first, the probe still ends by itself after 15 seconds.
# What happened goes to <PROBE_LOG>.task: the probe's own log is the probe's alone.
# No [Parameter]: then the arguments that start with - (windows-kill's) stay in $args.
param([string]$How)
$Send = $args
$ErrorActionPreference = 'Stop'
$log = $env:PROBE_LOG
$out = "$log.task"
$name = 'wk_probe_' + [guid]::NewGuid().ToString('N')
$me = [Security.Principal.WindowsIdentity]::GetCurrent()
$logon = if ((New-Object Security.Principal.WindowsPrincipal $me).IsInRole('Administrators')) { 'S4U' } else { 'Interactive' }
Add-Content $out "logon $logon"

$script = "`$env:PROBE_LOG = '$log'; Set-Content '$log.pid' `$PID; & '$PSScriptRoot\probe5.ps1'"
$action = New-ScheduledTaskAction -Execute "$PSHOME\powershell.exe" `
    -Argument "-NoProfile -ExecutionPolicy Bypass -Command `"$script`""
$principal = New-ScheduledTaskPrincipal -UserId $me.Name -LogonType $logon
Register-ScheduledTask -TaskName $name -Action $action -Principal $principal | Out-Null
try {
    Start-ScheduledTask -TaskName $name
    for ($i = 0; $i -lt 300 -and -not (Test-Path "$log.ready"); $i++) { Start-Sleep -Milliseconds 100 }
    $id = [int](Get-Content "$log.pid")
    $process = Get-Process -Id $id
    $null = $process.Handle # held from here on, so the PID stays its own
    # The PID came from the task: check that it is the task's PowerShell before signaling it.
    $line = (Get-CimInstance Win32_Process -Filter "ProcessId = $id").CommandLine
    if ($line -notlike "*$log.pid*") { throw "PID $id is not the task's process: $line" }
    if ($How -eq 'end') {
        & schtasks.exe /End /TN $name | Out-Null
        Add-Content $out "schtasks /End exit $LASTEXITCODE"
    } else {
        $ErrorActionPreference = 'Continue' # its errors go to stderr
        $result = & "$PSScriptRoot\windows-kill.exe" @Send $id 2>&1
        Add-Content $out "windows-kill exit $LASTEXITCODE $result"
    }
    $gone = $process.WaitForExit(20000)
    Add-Content $out ("exited {0}{1}" -f $gone, $(if ($gone) { ', code 0x{0:X8}' -f $process.ExitCode }))
} catch {
    Add-Content $out "failed: $_"
} finally {
    & schtasks.exe /End /TN $name 2>&1 | Out-Null
    Unregister-ScheduledTask -TaskName $name -Confirm:$false
}
