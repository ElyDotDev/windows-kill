# Runs tests/vectors/scenarios.json against the CLI: each scenario's target is started by wk_scenario_target.exe,
# signaled with windows-kill.exe --json, and the result and exit code compared. Exit code: the failures.
# Usage: scenarios.ps1 <windows-kill.exe> <wk_scenario_target.exe>
param([Parameter(Mandatory)] [string] $Cli, [Parameter(Mandatory)] [string] $Target)

# Stop on a missing or broken file (only here: script-wide, 5.1 would also stop on the CLI's stderr lines).
$vectors = Get-Content (Join-Path $PSScriptRoot 'vectors/scenarios.json') -Raw -ErrorAction Stop | ConvertFrom-Json -ErrorAction Stop
$scenarios = @($vectors.scenarios) # a null entry, or no "scenarios" key (@($null) counts 1), fails the name check
if ($scenarios.Count -eq 0 -or @($scenarios | Where-Object { -not $_.name }).Count) {
    'tests/vectors/scenarios.json has no scenarios, or one without a name'; exit 1
}
$failures = 0
$started = @()
foreach ($s in $scenarios) {
    $tpid = [int]((& $Target $s.target) | Select-Object -First 1)
    $started += $tpid
    $arguments = @('--json')
    if ($s.call -eq 'exists') { $arguments += '-0' } else { $arguments += "-$($s.signal)" }
    if ($s.signal -eq 'SIGKILL') { $arguments += '--allow-terminate' }
    if ($s.call -eq 'tree') { $arguments += $(if ($s.descendants_only) { '--descendants-only' } else { '--tree' }) }
    if ($null -ne $s.wait_ms) { $arguments += "--wait=$($s.wait_ms)" }
    if ($null -ne $s.force_after_ms) { $arguments += "--force-after=$($s.force_after_ms)" }
    if ($s.methods) { $arguments += "--method=$($s.methods)" }
    if ($s.break_if_ctrl_c_ignored) { $arguments += '--break-if-ctrl-c-ignored' }
    $json = (& $Cli @arguments $tpid 2>$null) -join ''
    $code = $LASTEXITCODE
    $wrong = @()
    try { $r = $json | ConvertFrom-Json -ErrorAction Stop } catch { $r = $null }
    if ($null -eq $r) { $wrong += "no JSON result: '$json'" }
    if ($s.PSObject.Properties.Name -contains 'cli_exit' -and $code -ne $s.cli_exit) { $wrong += "exit $code, not $($s.cli_exit)" }
    $actual = @{
        ok = $r.ok; status = $r.status; method = $r.method; exited = $r.exited; forced = $r.forced
        ctrl_c_ignored = $r.ctrl_c_ignored; sent_break = $r.sent_break; exists = $code -eq 0
    }
    if ($s.call -eq 'tree') {
        $actual.count = @($r.processes).Count
        foreach ($p in $r.processes) {
            if (-not $p.ok -or $p.exited -ne $true) { $wrong += "process $($p.pid): ok $($p.ok), exited $($p.exited)" }
        }
    }
    foreach ($key in 'ok', 'status', 'method', 'exited', 'forced', 'ctrl_c_ignored', 'sent_break', 'count', 'exists') {
        if ($s.PSObject.Properties.Name -contains $key -and "$($actual[$key])" -ne "$($s.$key)") {
            $wrong += "$key $($actual[$key]), not $($s.$key)"
        }
    }
    if ($wrong) { $failures++; "FAIL $($s.name): $($wrong -join '; ') ($json)" } else { "ok   $($s.name)" }
}
# Targets a scenario leaves running (a tree's root, Ctrl+C ignored) end here; they'd end after 60 s anyway. Only
# processes still running this program: a PID may belong to another process by now.
Get-CimInstance Win32_Process -Filter "Name='wk_scenario_target.exe'" |
    Where-Object { $started -contains $_.ProcessId -or $started -contains $_.ParentProcessId } |
    ForEach-Object { Stop-Process -Id $_.ProcessId -Force -ErrorAction SilentlyContinue }
"$failures of $($scenarios.Count) scenarios failed"
exit $failures
