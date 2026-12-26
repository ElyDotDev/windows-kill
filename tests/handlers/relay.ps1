<#
Runs windows-kill from another session, for run.ps1's "sender" cases. run-vm.sh starts it over SSH and as two
scheduled tasks (as SYSTEM, and as the user without a stored password), all of them in session 0, while run.ps1 runs
in the user's desktop session. See README.md in this folder.

  powershell -ExecutionPolicy Bypass -File relay.ps1 -Name <name>

run.ps1 writes relay\<name>\<n>.req, one line: windows-kill's options and the PID of a target it started. This writes
<n>.res next to it: windows-kill's exit code, then its output. It sends only options, and only to a process that
run.ps1 in this folder started: in a user session other than its own (never a service, a system process, sshd, the
task scheduler or itself), a child of run.ps1, and running a program from this folder or naming a file in it. It holds
the process's handle from the checks to the end of the send, so that its PID can't go to another process. It writes
relay\<name>.txt, what it runs as, and ends once run.ps1 has written results.txt, or after 10 minutes.
#>
param([Parameter(Mandatory = $true)][string]$Name)

$ErrorActionPreference = 'Stop'
$here = $PSScriptRoot
$folder = Join-Path $here "relay\$Name"
New-Item -ItemType Directory -Force $folder | Out-Null
$session = (Get-Process -Id $PID).SessionId
$me = [Security.Principal.WindowsIdentity]::GetCurrent()
$elevated = (New-Object Security.Principal.WindowsPrincipal $me).IsInRole('Administrators')
$who = if ($me.IsSystem) { 'SYSTEM' } elseif ($elevated) { 'the user, elevated' } else { 'the user, not elevated' }
Set-Content "$folder.txt" "relay ${Name}: session $session, $who"

# Why process $id isn't one that run.ps1 in this folder started, or nothing if it is.
function Get-NotStartedReason([int]$id) {
    $process = Get-CimInstance Win32_Process -Filter "ProcessId = $id"
    $parent = if ($process) { Get-CimInstance Win32_Process -Filter "ProcessId = $($process.ParentProcessId)" }
    # Started after its parent: a parent's PID that went to another process doesn't count.
    $child = $parent -and $parent.CreationDate -le $process.CreationDate
    if (-not $child -or $parent.CommandLine -notlike "*$here\run.ps1*") {
        return "$id is not a child of $here\run.ps1"
    }
    $line = "$($process.ExecutablePath) $($process.CommandLine)".ToLowerInvariant()
    $named = @(Get-ChildItem $here -File | Where-Object { $line.Contains($_.Name.ToLowerInvariant()) })
    if ($process.ExecutablePath -notlike "$here\*" -and $named.Count -eq 0) {
        return "$id runs nothing from $here and names no file there"
    }
}

# windows-kill's exit code and output for one request, or -1 and why it was refused.
function Invoke-Request([string]$request) {
    $words = @(-split $request)
    $id = 0
    if ($words.Count -lt 2 -or -not [int]::TryParse($words[-1], [ref]$id)) { return -1, "refused: no PID in '$request'" }
    $bad = @($words[0..($words.Count - 2)] | Where-Object { $_ -notmatch '^--?[A-Za-z][A-Za-z0-9=-]*$' })
    if ($bad.Count -gt 0) { return -1, "refused: not an option: $bad" }
    $target = Get-Process -Id $id -ErrorAction SilentlyContinue
    if (-not $target) { return -1, "refused: no process $id" }
    try {
        try { $null = $target.Handle } # held from here on, so the PID stays its own: every check is about it
        catch { return -1, "refused: $id can't be held open: $($_.Exception.Message)" }
        $now = (Get-Process -Id $id).SessionId # Get-Process's own is from before the handle
        if ($now -eq $session -or $now -eq 0) { return -1, "refused: $id is not in another user session" }
        $why = Get-NotStartedReason $id
        if ($why) { return -1, "refused: $why" }
        return Send-Signal $words
    } finally {
        $target.Dispose()
    }
}

# windows-kill with these arguments: its exit code and output.
function Send-Signal([string[]]$words) {
    $info = New-Object Diagnostics.ProcessStartInfo (Join-Path $here 'windows-kill.exe'), ($words -join ' ')
    $info.UseShellExecute = $false
    $info.CreateNoWindow = $true
    $info.RedirectStandardOutput = $true
    $info.RedirectStandardError = $true
    $cli = [Diagnostics.Process]::Start($info)
    $stdout = $cli.StandardOutput.ReadToEndAsync()
    $stderr = $cli.StandardError.ReadToEndAsync()
    if (-not $cli.WaitForExit(90000)) { $cli.Kill(); $cli.WaitForExit() }
    return $cli.ExitCode, ($stdout.Result + $stderr.Result)
}

$results = Join-Path $here 'results.txt'
$clock = [Diagnostics.Stopwatch]::StartNew()
while (-not (Test-Path $results) -and $clock.Elapsed.TotalMinutes -lt 10) {
    foreach ($file in @(Get-ChildItem $folder -Filter *.req)) {
        try { $code, $output = Invoke-Request ([IO.File]::ReadAllText($file.FullName)) }
        catch { $code, $output = -1, "relay error: $_" }
        $answer = [IO.Path]::ChangeExtension($file.FullName, 'res')
        [IO.File]::WriteAllText("$answer.tmp", "$code`n$output")
        Move-Item "$answer.tmp" $answer # whole, or not there
        Remove-Item $file.FullName
    }
    Start-Sleep -Milliseconds 200
}
