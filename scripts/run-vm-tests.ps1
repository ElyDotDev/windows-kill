<#
Runs the Windows integration and unit tests from a folder holding the built binaries.

It runs the tests that CMakeLists.txt registers, with the same arguments, plus x86 runs when the x86 binaries are
there. Each test is run here, so use an interactive desktop session: the console tests send real Ctrl events.

A test passes when it exits with the expected code (0 if none is given) and its output matches every expected text,
as the command line's tests do in CTest (tests/cli_expect.cmake). CTest's own PASS_REGULAR_EXPRESSION, which
cli_help uses there, ignores the exit code. A test gets -TimeoutSec seconds here; CTest allows 600 or more.
cli_tree gets 600, as in CTest: it starts some 300 processes, and takes four times as long as on a CI runner (where
Microsoft Defender's real-time scan is off) or more.

Left out:
- service: with administrator rights it installs services on the machine.
- scenarios: it needs tests/scenarios.ps1 and tests/vectors, not only the binaries.
- cli_version, cli_version_copyright: the BUILD line shows the version, and cli_help checks the license line.
- most of the command line's usage errors, and cli_list_numbers: Windows isn't asked anything, and CI runs them.

The unit tests' vector checks need tests/vectors copied to <Dir>\vectors; without it they are skipped.

Usage (in the folder with the binaries, or pass -Dir):
  powershell -ExecutionPolicy Bypass -File run-vm-tests.ps1 -Dir C:\wk [-TimeoutSec 120]

Results: <Dir>\test-results.txt. First a line about the machine, then one line per test
("name: PASS|FAIL|TIMEOUT (exit N, S s)"), each followed by indented details: the checks it skipped, the time of
each part where a test gives it ("[part: N ms]"), and for a failure its FAILED lines and the end of its output;
then a SUMMARY line and CTEST DONE. Each test's full output is in <Dir>\test-out-<name>.txt.
#>
param([string]$Dir = "C:\wk", [int]$TimeoutSec = 120)
$ErrorActionPreference = "Continue"
$scratch = Join-Path $Dir "test-scratch"
New-Item -ItemType Directory -Force $scratch | Out-Null
$resultsFile = Join-Path $Dir "test-results.txt"
$results = New-Object System.Collections.Generic.List[string]
# wk_unit_tests reads tests/vectors from here (run-vm-tests.sh copies it); without it, it skips those checks.
$env:WK_VECTORS_DIR = Join-Path $Dir "vectors"
$counts = @{ PASS = 0; FAIL = 0; TIMEOUT = 0 }
$withSkips = 0
$started = Get-Date

# The machine: which Windows (and build), its architecture, the PowerShell running this.
$os = Get-CimInstance Win32_OperatingSystem
$ubr = (Get-ItemProperty 'HKLM:\SOFTWARE\Microsoft\Windows NT\CurrentVersion' -ErrorAction SilentlyContinue).UBR
$results.Add("MACHINE: $($os.Caption) $($os.Version).$ubr, $env:PROCESSOR_ARCHITECTURE, PowerShell $($PSVersionTable.PSVersion), $env:USERNAME")
$cli = Join-Path $Dir "windows-kill.exe"
if (Test-Path $cli) { $results.Add("BUILD: $(@(& $cli --version)[0])") }

function Quote([string]$s) { if ($s -match '[\s"]') { '"' + ($s -replace '"', '\"') + '"' } else { $s } }

function Invoke-Test($name, $exe, [string[]]$testArgs, [string[]]$expect, $exitCode = 0, [int]$timeout = $TimeoutSec) {
    $exePath = Join-Path $Dir $exe
    $outFile = Join-Path $Dir "test-out-$name.txt"
    $errFile = Join-Path $Dir "test-err-$name.txt"
    $watch = [System.Diagnostics.Stopwatch]::StartNew()
    $start = @{
        FilePath = $exePath; NoNewWindow = $true; PassThru = $true
        RedirectStandardOutput = $outFile; RedirectStandardError = $errFile
    }
    if ($testArgs.Count -gt 0) { $start.ArgumentList = ($testArgs | ForEach-Object { Quote $_ }) -join ' ' }
    try {
        $process = Start-Process @start -ErrorAction Stop
    } catch {
        # a missing or unstartable program: say so, rather than wait on nothing
        $script:counts['FAIL']++
        $script:results.Add(("{0}: FAIL (did not start: {1}: {2})" -f $name, $exePath, $_.Exception.Message))
        $script:results | Set-Content -Path $resultsFile
        return
    }
    $null = $process.Handle # so ExitCode can be read after it exits
    $finished = $process.WaitForExit($timeout * 1000)
    if (-not $finished) {
        # It hangs: end it and whatever it started, so the next test starts clean.
        & taskkill.exe /T /F /PID $process.Id 2>&1 | Out-Null
        $process.WaitForExit(10000) | Out-Null
    }
    $watch.Stop()
    $code = if ($finished) { $process.ExitCode } else { 'none' }
    # @() keeps each stream's lines separate: one line alone is a string, and + would append to it.
    $out = @(Get-Content $outFile -ErrorAction SilentlyContinue) + @(Get-Content $errFile -ErrorAction SilentlyContinue)
    $out | Set-Content $outFile
    Remove-Item $errFile -ErrorAction SilentlyContinue
    $text = $out -join "`n"
    $missing = @($expect | Where-Object { $text -cnotmatch $_ })
    $status = if (-not $finished) { 'TIMEOUT' } elseif ($code -eq $exitCode -and $missing.Count -eq 0) { 'PASS' } else { 'FAIL' }
    $script:counts[$status]++
    $script:results.Add(("{0}: {1} (exit {2}, {3:N1} s)" -f $name, $status, $code, $watch.Elapsed.TotalSeconds))
    # A test program says "<check>: skipped, <why>" or "<why>: <check> skipped". Not the "skipped" of the CLI's JSON,
    # which a test may print, nor its help text, where a line ends with the word.
    $skips = if ($exe -eq 'windows-kill.exe') { @() } else { @($out | Where-Object { $_ -cmatch ': skipped, | skipped$' }) }
    if ($skips.Count -gt 0) { $script:withSkips++ }
    foreach ($line in $skips) { $script:results.Add("    skipped: $($line.Trim())") }
    foreach ($line in @($out | Where-Object { $_ -cmatch '^\[[^\]]+: \d+ ms\]$' })) { $script:results.Add("    time: $line") }
    if ($status -ne 'PASS') {
        foreach ($line in @($out | Where-Object { $_ -match '^FAILED ' })) { $script:results.Add("    $line") }
        if ($finished -and $code -ne $exitCode) { $script:results.Add("    expected exit $exitCode") }
        foreach ($pattern in $missing) { $script:results.Add("    expected output matching: $pattern") }
        foreach ($line in @($out | Select-Object -Last 15)) { $script:results.Add("    | $line") }
    }
    # Written as it goes: a run cut short still shows how far it got.
    $script:results | Set-Content -Path $resultsFile
}

Invoke-Test "unit_tests" "wk_unit_tests.exe" @() $null
Invoke-Test "cpp_wrapper" "wk_cpp_wrapper_test.exe" @() $null
Invoke-Test "c_header" "wk_c_header_test.exe" @() $null
Invoke-Test "abi" "wk_abi_test.exe" @() $null
Invoke-Test "cli_help" "windows-kill.exe" @("-h") "Copyright \(c\) .*\(ElyDotDev\)\. MIT License"
Invoke-Test "cli_list" "windows-kill.exe" @("-l") $null
Invoke-Test "cli_no_arguments" "windows-kill.exe" @() "Not enough argument" 1
Invoke-Test "cli_bad_signal" "windows-kill.exe" @("-SIGFOO", "1236") "Signal type -SIGFOO not supported" 1
Invoke-Test "cli_bad_method" "windows-kill.exe" @("--method=bogus", "-SIGINT", "1236") "Unknown method in --method=bogus" 1
Invoke-Test "cli_zero_pid" "windows-kill.exe" @("-SIGINT", "0") "Invalid pid: 0" 1
Invoke-Test "cli_unaligned_pid" "windows-kill.exe" @("-SIGINT", "1233") "never has its two low bits set" 1
Invoke-Test "cli_signal_without_pid" "windows-kill.exe" @("-SIGINT") "Not enough argument" 1
Invoke-Test "cli_negative_wait" "windows-kill.exe" @("-SIGTERM", "1236", "--wait=-1") "Invalid --wait=-1" 1
Invoke-Test "cli_zero_close_end" "windows-kill.exe" @("-SIGCLOSE", "1236", "--close-ends-process=0") "Invalid --close-ends-process=0" 1
Invoke-Test "cli_zero_helper_timeout" "windows-kill.exe" @("-SIGINT", "1236", "--helper-timeout=0") "Invalid --helper-timeout=0" 1
Invoke-Test "cli_close_end_needs_sigclose" "windows-kill.exe" @("-SIGINT", "1236", "--close-ends-process") "applies to -SIGCLOSE only" 1

# These ask Windows: a PID no process has, and services that don't exist.
$noPid = "Error: Pid doesn't exist"
Invoke-Test "cli_no_such_process" "windows-kill.exe" @("-SIGINT", "--wait=100", "4294967292") @($noPid, "--wait not applied: the signal was not sent") 3
Invoke-Test "cli_exists_missing" "windows-kill.exe" @("-0", "4294967292") $noPid 3
Invoke-Test "cli_signal_by_number" "windows-kill.exe" @("-2", "4294967292") $noPid 3
Invoke-Test "cli_sigterm_flags" "windows-kill.exe" @("-SIGTERM", "--allow-end-session", "--allow-thread-quit", "4294967292") $noPid 3
Invoke-Test "cli_close_end_value" "windows-kill.exe" @("-SIGCLOSE", "--close-ends-process=1000", "4294967292") $noPid 3
Invoke-Test "cli_method_list" "windows-kill.exe" @("--method=kernel32,helper,window", "-SIGINT", "4294967292") $noPid 3
Invoke-Test "cli_exists_missing_json" "windows-kill.exe" @("-0", "--json", "4294967292") '^\{"ok":false,"requested":false,"pid":4294967292,"signal":"0","method":null,"status":"no-such-process"' 3
Invoke-Test "cli_no_such_process_tree" "windows-kill.exe" @("-SIGINT", "--tree", "4294967292") "can't signal the tree of 4294967292: no such process" 3
Invoke-Test "cli_no_such_process_descendants" "windows-kill.exe" @("-SIGINT", "--descendants-only", "4294967292") "process 4294967292 has no child processes, or doesn't exist" 3
Invoke-Test "cli_no_such_process_tree_json" "windows-kill.exe" @("-SIGINT", "--tree", "--json", "4294967292") '^\{"ok":false,"list_status":"no-such-process","pid":4294967292,.*"processes":\[\]\}' 3
Invoke-Test "cli_explain_missing" "windows-kill.exe" @("--explain", "-SIGINT", "4294967292") "Would fail: no such process" 3
Invoke-Test "cli_explain_missing_json" "windows-kill.exe" @("--explain", "-SIGINT", "--json", "4294967292") '^\{"sent":false,"pid":4294967292,"signal":"SIGINT","would_send":null,"status":"no-such-process"' 3
Invoke-Test "cli_service_missing" "windows-kill.exe" @("--service=wk-no-such-service-here") "could not stop service wk-no-such-service-here: no such process \(win32 error 1060\)" 3
Invoke-Test "cli_service_missing_json" "windows-kill.exe" @("--service=wk-no-such-service-here", "--json") '"pid":0,"method":null,"status":"no-such-process","win32_error":1060,' 3
Invoke-Test "cli_service_force_after_missing" "windows-kill.exe" @("--service=wk-no-such-service-here", "--force-after=100") "could not stop service wk-no-such-service-here: no such process" 3
Invoke-Test "cli_service_json_escaped" "windows-kill.exe" @("--service=wk\no", "--json") '"service":"wk\\u005cno"' 2

Invoke-Test "ctrl_routine_probe" "wk_ctrl_routine_probe.exe" @() $null
if (Test-Path (Join-Path $Dir "wk_ctrl_routine_probe_x86.exe")) {
    Invoke-Test "ctrl_routine_probe_x86" "wk_ctrl_routine_probe_x86.exe" @() $null
}

Invoke-Test "helper_attach" "wk_helper_attach_test.exe" @((Join-Path $Dir "wk_ctrl_child.exe"), $scratch) $null
# A 32-bit target of this 64-bit test: KERNEL32_LOOKUP goes through wk-helper-x86.exe.
if (Test-Path (Join-Path $Dir "wk_ctrl_child_x86.exe")) {
    Invoke-Test "helper_attach_x86" "wk_helper_attach_test.exe" @((Join-Path $Dir "wk_ctrl_child_x86.exe"), $scratch) $null
}

Invoke-Test "launch_styles" "wk_launch_test.exe" @((Join-Path $Dir "wk_ctrl_child.exe"), $scratch) $null
Invoke-Test "gui_refusal" "wk_gui_test.exe" @((Join-Path $Dir "wk_gui_child.exe"), (Join-Path $Dir "wk_ctrl_child.exe"), $scratch) $null
# The 32-bit test against the 64-bit children: a 32-bit caller can't reach a 64-bit console app's close
# handler, and must say so (NOT_SUPPORTED). It sits in x86\ with the 32-bit library and helper.
if (Test-Path (Join-Path $Dir "x86\wk_gui_test.exe")) {
    Invoke-Test "gui_x86" "x86\wk_gui_test.exe" @((Join-Path $Dir "wk_gui_child.exe"), (Join-Path $Dir "wk_ctrl_child.exe"), $scratch) $null
}

Invoke-Test "cli_wait" "wk_cli_wait_test.exe" @((Join-Path $Dir "windows-kill.exe"), (Join-Path $Dir "wk_gui_child.exe"), $scratch) $null
Invoke-Test "sibling" "wk_sibling_test.exe" @((Join-Path $Dir "wk_sibling_host.exe"), (Join-Path $Dir "wk_ctrl_child.exe"), (Join-Path $Dir "windows-kill.exe"), $scratch) $null
Invoke-Test "sibling_break_all" "wk_sibling_break_test.exe" @((Join-Path $Dir "wk_sibling_host.exe"), (Join-Path $Dir "wk_ctrl_child.exe"), $scratch, "all") $null
Invoke-Test "sibling_break_group" "wk_sibling_break_test.exe" @((Join-Path $Dir "wk_sibling_host.exe"), (Join-Path $Dir "wk_ctrl_child.exe"), $scratch, "group") $null
Invoke-Test "cli_break_group" "wk_cli_break_test.exe" @((Join-Path $Dir "wk_sibling_host.exe"), (Join-Path $Dir "wk_ctrl_child.exe"), (Join-Path $Dir "windows-kill.exe"), $scratch, "group") $null
Invoke-Test "cli_break_none" "wk_cli_break_test.exe" @((Join-Path $Dir "wk_sibling_host.exe"), (Join-Path $Dir "wk_ctrl_child.exe"), (Join-Path $Dir "windows-kill.exe"), $scratch, "none") $null
Invoke-Test "cli_break_refused" "wk_cli_break_test.exe" @((Join-Path $Dir "wk_sibling_host.exe"), (Join-Path $Dir "wk_ctrl_child.exe"), (Join-Path $Dir "windows-kill.exe"), $scratch, "refused") $null
Invoke-Test "cli_single" "wk_cli_single_test.exe" @((Join-Path $Dir "windows-kill.exe"), (Join-Path $Dir "wk_ctrl_child.exe"), $scratch) $null

$treeArgs = @((Join-Path $Dir "windows-kill.exe"), (Join-Path $Dir "wk_tree_node.exe"), $scratch)
if (Test-Path (Join-Path $Dir "wk_tree_node_x86.exe")) { $treeArgs += (Join-Path $Dir "wk_tree_node_x86.exe") }
Invoke-Test "cli_tree" "wk_cli_tree_test.exe" $treeArgs $null 0 ([Math]::Max($TimeoutSec, 600))
Invoke-Test "stress" "wk_stress_test.exe" @((Join-Path $Dir "wk_ctrl_child.exe"), $scratch) $null
Invoke-Test "send_wait" "wk_send_wait_test.exe" @((Join-Path $Dir "wk_gui_child.exe"), (Join-Path $Dir "wk_tree_node.exe"), $scratch, (Join-Path $Dir "wk_sync_target.exe")) $null
Invoke-Test "explain" "wk_explain_test.exe" @((Join-Path $Dir "wk_ctrl_child.exe"), (Join-Path $Dir "wk_gui_child.exe"), (Join-Path $Dir "windows-kill.exe"), $scratch) $null

$total = $counts.PASS + $counts.FAIL + $counts.TIMEOUT
$results.Add(("SUMMARY: {0} passed, {1} failed, {2} timed out, of {3}; {4} with skipped checks; {5:N0} s" -f
        $counts.PASS, $counts.FAIL, $counts.TIMEOUT, $total, $withSkips, ((Get-Date) - $started).TotalSeconds))
$results.Add("CTEST DONE")
$results | Set-Content -Path $resultsFile
$results
