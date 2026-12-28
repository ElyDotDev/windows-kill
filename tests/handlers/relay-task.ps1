<#
Registers and starts relay.ps1 as the scheduled task wk_handlers_<name>, in session 0, for run-vm.sh: as SYSTEM, or as
the user running this with no stored password (S4U, "Run whether user is logged on or not"), not elevated. Fails,
saying why, unless the relay has started within 20 seconds: Task Scheduler takes the start, and only the task's last
result tells that its logon failed.

  powershell -ExecutionPolicy Bypass -File relay-task.ps1 -Name system|user

Register-ScheduledTask rather than schtasks /RU <user> /NP: it takes the logon type as given, and never prompts for a
password, which over SSH has no answer.
#>
param([Parameter(Mandatory = $true)][ValidateSet('system', 'user')][string]$Name)

$ErrorActionPreference = 'Stop'
$task = "wk_handlers_$Name"
$action = New-ScheduledTaskAction -Execute 'powershell.exe' `
    -Argument "-NoProfile -ExecutionPolicy Bypass -File `"$PSScriptRoot\relay.ps1`" -Name $Name"
$principal = if ($Name -eq 'system') {
    New-ScheduledTaskPrincipal -UserId 'SYSTEM' -LogonType ServiceAccount
} else {
    New-ScheduledTaskPrincipal -UserId ([Security.Principal.WindowsIdentity]::GetCurrent().Name) -LogonType S4U `
        -RunLevel Limited
}
# No trigger: it starts only here.
Register-ScheduledTask -TaskName $task -Action $action -Principal $principal -Force | Out-Null
Start-ScheduledTask -TaskName $task
$started = Join-Path $PSScriptRoot "relay\$Name.txt" # relay.ps1's first write
$clock = [Diagnostics.Stopwatch]::StartNew()
while (-not (Test-Path $started) -and $clock.Elapsed.TotalSeconds -lt 20) { Start-Sleep -Milliseconds 250 }
if (-not (Test-Path $started)) {
    $info = Get-ScheduledTaskInfo -TaskName $task
    throw ("{0} has not started relay.ps1 within 20 s: state {1}, last result 0x{2:X8}" -f
        $task, (Get-ScheduledTask -TaskName $task).State, $info.LastTaskResult)
}
