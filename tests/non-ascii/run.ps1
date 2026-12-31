<#
Non-English Windows and a non-ASCII user name: the packages that unpack their helpers (Go, Rust, Java) and the ones
that load them from their own folder (Python, Node.js) under such a profile, wk_set_helper_dir, a service name and the
command line's output. Prepared by setup.ps1; build.sh makes the folder this runs from.

  powershell -NoProfile -ExecutionPolicy Bypass -File C:\wk\german\run.ps1

As the VM's administrator (over SSH): runs the service cases itself, then the others as the account setup.ps1 made, in
a scheduled task (run.ps1 -AsUser), and prints every result line: "case <name>: passed|failed|skipped: <detail>".
It signals only the processes it starts, and ends any of them still running.
#>
param([switch]$AsUser)
$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot
$u = [string][char]0xFC                                     # u-umlaut: in code pages 1252 and 850
$odd = -join [char[]](0x3A9, 0x436, 0x65E5, 0x672C)        # Omega, Cyrillic zhe, two CJK: in neither
$runtimes = 'C:\runtimes'                                   # tests/handlers/install-runtimes.ps1
$results = if ($AsUser) { "$root\out\user.txt" } else { "$root\out\admin.txt" }
New-Item -ItemType Directory -Force (Split-Path $results) | Out-Null
Set-Content $results '' -Encoding utf8

function Write-Result([string]$text) {
    Add-Content $results $text -Encoding utf8
    $text
}

function Invoke-Case([string]$name, [scriptblock]$body) {
    try {
        $outcome = & $body
        if ($outcome -is [array]) { $outcome = $outcome[-1] }
    } catch { $outcome = "failed: $($_.Exception.Message)" }
    Write-Result "case ${name}: $outcome"
}

# Runs a program, in this console, with arguments already quoted. Returns its exit code and output (UTF-8 kept as bytes).
function Invoke-Program([string]$file, [string]$arguments) {
    $out = "$root\out\stdout.bin"
    $err = "$root\out\stderr.txt"
    $p = Start-Process -FilePath $file -ArgumentList $arguments -NoNewWindow -Wait -PassThru `
        -RedirectStandardOutput $out -RedirectStandardError $err
    [pscustomobject]@{
        Code  = $p.ExitCode
        Bytes = [IO.File]::ReadAllBytes($out)
        Text  = ((Get-Content $out -Raw -Encoding utf8) + (Get-Content $err -Raw -ErrorAction SilentlyContinue)) -replace '\s+', ' '
    }
}

# A target this run starts: wk_ctrl_child.exe copied into $dir, on a console of its own, ready once its handler is in.
function Start-Target([string]$dir) {
    New-Item -ItemType Directory -Force $dir | Out-Null
    Copy-Item "$root\wk_ctrl_child.exe" $dir -Force
    Remove-Item "$dir\marker", "$dir\ready" -ErrorAction SilentlyContinue
    $p = Start-Process "$dir\wk_ctrl_child.exe" -ArgumentList "`"$dir\marker`"", "`"$dir\ready`"" -PassThru
    $t0 = Get-Date
    while (-not (Test-Path "$dir\ready") -and ((Get-Date) - $t0).TotalSeconds -lt 10) { Start-Sleep -Milliseconds 100 }
    $p
}

# Its handler ran, and it exited; ended here if it still runs.
function Test-Target($p, [string]$dir) {
    $exited = $p.WaitForExit(3000) # before the cleanup below, which would make any target count as exited
    $got = (Get-Content "$dir\marker" -ErrorAction SilentlyContinue) -eq 'signal'
    if (-not $exited) { Stop-Process -Id $p.Id -Force -ErrorAction SilentlyContinue }
    $got -and $exited
}

# A probe that sends Ctrl+C by the helper alone (go/, rust/, HelperProbe.java, probe.py, probe.cjs) to a new target.
function Invoke-Probe([string]$file, [string]$before, [string]$after = '') {
    $dir = "$extra\Ziel $u"
    $p = Start-Target $dir
    $r = Invoke-Program $file ("$before $($p.Id) $after").Trim()
    $handled = Test-Target $p $dir
    $verdict = if ($r.Code -eq 0 -and $handled) { 'passed' } else { 'failed' }
    "${verdict}: exit $($r.Code), target got Ctrl+C and exited: $handled; $($r.Text)"
}

# The probe with LOCALAPPDATA set to $base, and whether the helpers were unpacked under it ($pattern: the cache folder).
function Invoke-Unpack([string]$base, [string]$pattern, [string]$file, [string]$before) {
    $saved = $env:LOCALAPPDATA
    $env:LOCALAPPDATA = $base
    try { $line = Invoke-Probe $file $before } finally { $env:LOCALAPPDATA = $saved }
    $helper = Get-ChildItem "$base\windows-kill\$pattern\wk-helper-x64.exe" -ErrorAction SilentlyContinue | Select-Object -First 1
    if (-not $helper) { $line = $line -replace '^passed', 'failed' }
    "$line; unpacked: $(if ($helper) { $helper.FullName } else { "nothing in $base\windows-kill\$pattern" })"
}

$nls = Get-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Control\Nls\CodePage'
$cp = [Console]::OutputEncoding.CodePage
Write-Result ("as $(whoami), profile $env:USERPROFILE, LOCALAPPDATA $env:LOCALAPPDATA; system locale $((Get-WinSystemLocale).Name), " +
    "UI $((Get-UICulture).Name), ACP $($nls.ACP), OEMCP $($nls.OEMCP), console output code page $cp")

if ($AsUser) {
    $base = $env:LOCALAPPDATA
    $extra = "$base\wk test $odd" # a space and characters of no code page, under the profile's own non-ASCII path
    Remove-Item -Recurse -Force $extra -ErrorAction SilentlyContinue
    New-Item -ItemType Directory $extra | Out-Null
    $java = "$runtimes\java\bin\java.exe"
    $classes = "`"$root\java\classes;$root\java\*`""

    Invoke-Case go-unpack-profile { Invoke-Unpack $base 'go-*' "$root\probe-go.exe" '' }
    Invoke-Case go-unpack-odd { Invoke-Unpack $extra 'go-*' "$root\probe-go.exe" '' }
    Invoke-Case rust-unpack-profile { Invoke-Unpack $base '4.*' "$root\probe-rust.exe" '' }
    Invoke-Case rust-unpack-odd { Invoke-Unpack $extra '4.*' "$root\probe-rust.exe" '' }
    # wk_set_helper_dir with such a path: the helpers copied there, and nothing unpacked (LOCALAPPDATA points to an empty folder).
    Invoke-Case rust-set-helper-dir {
        $helpers = "$extra\Helfer $u $odd"
        $empty = "$extra\leer"
        New-Item -ItemType Directory -Force $helpers, $empty | Out-Null
        Copy-Item "$root\helpers\*" $helpers
        $saved = $env:LOCALAPPDATA
        $env:LOCALAPPDATA = $empty
        try { $line = Invoke-Probe "$root\probe-rust.exe" '' "`"$helpers`"" } finally { $env:LOCALAPPDATA = $saved }
        $written = @(Get-ChildItem -Recurse $empty).Count
        if ($written) { $line = $line -replace '^passed', 'failed' }
        "$line; files unpacked meanwhile: $written"
    }
    if (Test-Path $java) {
        Invoke-Case java-unpack-profile { Invoke-Unpack $base 'java-*' $java "-cp $classes HelperProbe" }
        Invoke-Case java-unpack-odd { Invoke-Unpack $extra 'java-*' $java "-cp $classes HelperProbe" }
    } else {
        Write-Result "case java-unpack-profile: skipped: no $java"
        Write-Result "case java-unpack-odd: skipped: no $java"
    }
    if (Test-Path "$runtimes\python\python.exe") {
        Invoke-Case python-package-odd {
            Copy-Item -Recurse "$root\python" "$extra\python"
            Invoke-Probe "$runtimes\python\python.exe" "-X utf8 `"$root\probe.py`" `"$extra\python`""
        }
    } else { Write-Result "case python-package-odd: skipped: no $runtimes\python\python.exe" }
    if (Test-Path "$runtimes\node\node.exe") {
        Invoke-Case node-package-odd {
            Copy-Item -Recurse "$root\node" "$extra\node"
            Invoke-Probe "$runtimes\node\node.exe" "`"$root\probe.cjs`" `"$extra\node`""
        }
    } else { Write-Result "case node-package-odd: skipped: no $runtimes\node\node.exe" }

    # The command line from such a folder: its own helper (it is wk-helper-x64.exe too) runs from there.
    $cliDir = "$extra\cli $u"
    New-Item -ItemType Directory -Force $cliDir | Out-Null
    Copy-Item "$root\windows-kill.exe" $cliDir
    $cli = "$cliDir\windows-kill.exe"
    Invoke-Case cli-json-helper {
        $dir = "$extra\Ziel $u"
        $p = Start-Target $dir
        $r = Invoke-Program $cli "--json --method=helper -SIGINT $($p.Id)"
        $json = [Text.Encoding]::UTF8.GetString($r.Bytes) | ConvertFrom-Json
        $handled = Test-Target $p $dir
        $verdict = if ($r.Code -eq 0 -and $json.ok -and $json.method -eq 'helper' -and $handled) { 'passed' } else { 'failed' }
        "${verdict}: exit $($r.Code), target got Ctrl+C and exited: $handled; $($r.Text)"
    }
    # A search by a non-ASCII path or folder (signal 0: nothing is sent); it must find exactly this run's target.
    foreach ($search in 'path', 'directory') {
        Invoke-Case "cli-search-$search" {
            $dir = "$extra\Ziel $u $odd"
            $p = Start-Target $dir
            $value = if ($search -eq 'path') { "$dir\wk_ctrl_child.exe" } else { $dir }
            $r = Invoke-Program $cli "--json -0 `"--$search=$value`""
            $json = [Text.Encoding]::UTF8.GetString($r.Bytes) | ConvertFrom-Json
            Stop-Process -Id $p.Id -Force -ErrorAction SilentlyContinue
            $verdict = if ($r.Code -eq 0 -and "$($json.matches)" -eq "$($p.Id)") { 'passed' } else { 'failed' }
            "${verdict}: exit $($r.Code), target $($p.Id); $($r.Text)"
        }
    }
    return
}

# The administrator's part: a service with a non-ASCII name (stopping one needs rights a standard user hasn't).
$service = "wk-Dienst-J${u}rgen-$odd"
$serviceDir = "$root\Dienst $u"
New-Item -ItemType Directory -Force $serviceDir | Out-Null
Copy-Item "$root\wk_test_service.exe" $serviceDir -Force
$cli = "$root\windows-kill.exe"
$task = 'wk-german-user'
try {
    New-Service -Name $service -BinaryPathName "`"$serviceDir\wk_test_service.exe`" stops" -StartupType Manual | Out-Null
    # The text report: the name in the console's code page, '?' for what it lacks, never a look-alike letter.
    Invoke-Case service-text {
        Start-Service -Name $service
        $r = Invoke-Program $cli "--wait=10000 `"--service=$service`""
        $page = [Text.Encoding]::GetEncoding($cp, [Text.EncoderReplacementFallback]::new('?'), [Text.DecoderReplacementFallback]::new('?'))
        $expected = $page.GetBytes("service: $service |")
        $shown = [BitConverter]::ToString($r.Bytes) -like "*$([BitConverter]::ToString($expected))*"
        $verdict = if ($r.Code -eq 0 -and $shown) { 'passed' } else { 'failed' }
        "${verdict}: exit $($r.Code), name shown in code page ${cp} as expected: $shown; $($page.GetString($r.Bytes) -replace '\s+', ' ')"
    }
    # --json: pure ASCII, every other character as \uXXXX, and the name back exactly as given.
    Invoke-Case service-json {
        Start-Service -Name $service
        $r = Invoke-Program $cli "--json --wait=10000 `"--service=$service`""
        $ascii = -not ($r.Bytes | Where-Object { $_ -ge 0x80 })
        $json = [Text.Encoding]::ASCII.GetString($r.Bytes) | ConvertFrom-Json
        $verdict = if ($r.Code -eq 0 -and $ascii -and $json.ok -and $json.service -ceq $service) { 'passed' } else { 'failed' }
        "${verdict}: exit $($r.Code), ASCII only: $ascii, name round-trips: $($json.service -ceq $service); $($r.Text)"
    }
    Invoke-Case service-missing-json {
        $missing = "wk-fehlt-$u-$odd"
        $r = Invoke-Program $cli "--json `"--service=$missing`""
        $json = [Text.Encoding]::ASCII.GetString($r.Bytes) | ConvertFrom-Json
        $verdict = if ($r.Code -eq 3 -and -not $json.ok -and $json.service -ceq $missing) { 'passed' } else { 'failed' }
        "${verdict}: exit $($r.Code), name round-trips: $($json.service -ceq $missing); $($r.Text)"
    }

    # The rest as the account setup.ps1 made: a scheduled task with its password, which never leaves this machine.
    $account = Import-Clixml "$root\account.xml"
    $action = New-ScheduledTaskAction -Execute 'powershell.exe' `
        -Argument "-NoProfile -ExecutionPolicy Bypass -File $root\run.ps1 -AsUser"
    # A VM on a laptop host sees the host's battery; a new task's defaults won't start on battery.
    $settings = New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries
    Register-ScheduledTask -TaskName $task -Action $action -Settings $settings -User "$env:COMPUTERNAME\$($account.UserName)" `
        -Password $account.GetNetworkCredential().Password -RunLevel Limited | Out-Null
    Start-ScheduledTask -TaskName $task
    $deadline = (Get-Date).AddMinutes(5)
    # 267011: not run yet. Wait until it has run and is no longer running.
    do { Start-Sleep 1 } while (((Get-ScheduledTask -TaskName $task).State -eq 'Running' -or
            (Get-ScheduledTaskInfo -TaskName $task).LastTaskResult -eq 267011) -and (Get-Date) -lt $deadline)
    Write-Result "user task: result $((Get-ScheduledTaskInfo -TaskName $task).LastTaskResult), state $((Get-ScheduledTask -TaskName $task).State)"
    if (Test-Path "$root\out\user.txt") { Get-Content "$root\out\user.txt" -Encoding utf8 } else { Write-Result 'no user results' }
} finally {
    $ErrorActionPreference = 'Continue' # every cleanup step runs
    Unregister-ScheduledTask -TaskName $task -Confirm:$false -ErrorAction SilentlyContinue
    Stop-Service -Name $service -ErrorAction SilentlyContinue
    sc.exe delete $service | Out-Null
    Write-Result "cleanup: service $(if (Get-Service -Name $service -ErrorAction SilentlyContinue) { 'STILL THERE' } else { 'deleted' }), task $(if (Get-ScheduledTask -TaskName $task -ErrorAction SilentlyContinue) { 'STILL THERE' } else { 'deleted' })"
}
