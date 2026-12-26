<#
Runs windows-kill from another session, for run.ps1's "sender" cases. run-vm.sh starts it over SSH and as two
scheduled tasks (as SYSTEM, and as the user without a stored password), all of them in session 0, while run.ps1 runs
in the user's desktop session. See README.md in this folder.

  powershell -ExecutionPolicy Bypass -File relay.ps1 -Name <name>

run.ps1 writes relay\<name>\<n>.req, one line: windows-kill's options and the PID of a target it started. This writes
<n>.res next to it: windows-kill's exit code, then its output. It sends only options, and only to a process in a
session other than its own: never to a service, a system process, sshd, the task scheduler or itself. It writes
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

# windows-kill's exit code and output for one request, or -1 and why it was refused.
function Invoke-Request([string]$request) {
    $words = @(-split $request)
    $id = 0
    if ($words.Count -lt 2 -or -not [int]::TryParse($words[-1], [ref]$id)) { return -1, "refused: no PID in '$request'" }
    $bad = @($words[0..($words.Count - 2)] | Where-Object { $_ -notmatch '^--?[A-Za-z][A-Za-z0-9=-]*$' })
    if ($bad.Count -gt 0) { return -1, "refused: not an option: $bad" }
    $target = Get-Process -Id $id -ErrorAction SilentlyContinue
    if (-not $target -or $target.SessionId -eq $session -or $target.SessionId -eq 0) {
        return -1, "refused: $id is not in another user session"
    }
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
