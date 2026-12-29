# The shared scenarios (tests/vectors/scenarios.json), each a real send through this module. They run where
# WK_SCENARIO_TARGETS names the folder of wk_scenario_target.exe per architecture (CI's Windows jobs); elsewhere
# they're skipped, or fail with WK_SCENARIOS_REQUIRED. The target is the machine's architecture, as the
# module's windows-kill.exe is.

BeforeDiscovery {
    $vectors = Get-Content (Join-Path $PSScriptRoot '..\..\..\tests\vectors\scenarios.json') -Raw | ConvertFrom-Json
    $script:scenarios = @($vectors.scenarios | ForEach-Object { @{ S = $_; Name = $_.name } })
    $script:skip = -not $env:WK_SCENARIO_TARGETS -and -not $env:WK_SCENARIOS_REQUIRED
}

BeforeAll {
    if (-not $env:WK_SCENARIO_TARGETS) {
        if ($env:WK_SCENARIOS_REQUIRED) { throw 'WK_SCENARIO_TARGETS is not set' }
        return # all skipped; older Pester versions run this all the same
    }
    Import-Module (Join-Path $PSScriptRoot '..\WindowsKill\WindowsKill.psd1') -Force
    $native = (Get-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Control\Session Manager\Environment').PROCESSOR_ARCHITECTURE
    $arch = switch ($native) { 'ARM64' { 'arm64' } 'AMD64' { 'x64' } default { 'x86' } }
    $script:target = Join-Path $env:WK_SCENARIO_TARGETS "$arch\wk_scenario_target.exe"
}

# No clean-up: a target left running ends by itself within 60 s, and a PID may be another process's by then.
Describe 'Shared scenarios' {
    It '<Name>' -ForEach $script:scenarios -Skip:($script:skip) {
        # A match scenario: a variable of this run's, which only the target gets (set around its start, then removed).
        $envName = "WK_SCENARIO_${PID}_$([guid]::NewGuid().ToString('N').Substring(0, 8))"
        $envValue = [guid]::NewGuid().ToString('N')
        if ($S.call -eq 'match') { Set-Item "env:$envName" $envValue }
        $tpid = [int]((& $script:target $S.target) | Select-Object -First 1)
        $started = $LASTEXITCODE
        if ($S.call -eq 'match') { Remove-Item "env:$envName" }
        $started | Should -Be 0
        $actual = @{}
        if ($S.call -eq 'exists') {
            $actual.exists = Test-Process $tpid
        } else {
            $params = @{ Id = $tpid; Signal = $S.signal; ErrorAction = 'SilentlyContinue'; ErrorVariable = 'failed' }
            if ($S.call -eq 'match') {
                $params.Remove('Id')
                $params.EnvName = $envName
                $params.EnvValue = $envValue
                $params.All = $true
            }
            if ($null -ne $S.wait_ms) { $params.Wait = $S.wait_ms / 1000 }
            if ($null -ne $S.force_after_ms) { $params.ForceAfter = $S.force_after_ms / 1000 }
            if ($S.methods) { $params.Method = $S.methods -split ',' }
            if ($S.break_if_ctrl_c_ignored) { $params.BreakIfCtrlCIgnored = $true }
            if ($S.call -eq 'tree') { if ($S.descendants_only) { $params.DescendantsOnly = $true } else { $params.Tree = $true } }
            $r = Send-ProcessSignal @params 3>$null
            # A failure is an error whose target is the result, and whose ID names the CLI's exit code.
            $code = 0
            if ($failed) {
                $r = $failed[0].TargetObject
                $code = [int]($failed[0].FullyQualifiedErrorId -replace '^WindowsKill\.Exit(\d+).*', '$1')
            }
            $code | Should -Be $S.cli_exit
            $actual = @{
                ok = $r.Ok; status = $r.Status; method = $r.Method; exited = $r.Exited; forced = $r.Forced
                ctrl_c_ignored = $r.CtrlCIgnored; sent_break = $r.SentBreak
            }
            if ($S.call -eq 'match') {
                $actual.status = $r.ListStatus
                $actual.count = @($r.Matches).Count
                "$(@($r.Matches) -join ',')" | Should -Be "$tpid" # the target, not its console's host
                foreach ($p in $r.Results) { "$($p.Pid) $($p.Ok) $($p.Exited)" | Should -Be "$($p.Pid) True True" }
            }
            if ($S.call -eq 'tree') {
                $actual.count = @($r.Processes).Count
                foreach ($p in $r.Processes) { "$($p.Pid) $($p.Ok) $($p.Exited)" | Should -Be "$($p.Pid) True True" }
            }
        }
        foreach ($key in 'ok', 'status', 'method', 'exited', 'forced', 'ctrl_c_ignored', 'sent_break', 'count', 'exists') {
            if ($S.PSObject.Properties[$key]) { "${key}: $($actual[$key])" | Should -Be "${key}: $($S.$key)" }
        }
    }
}
