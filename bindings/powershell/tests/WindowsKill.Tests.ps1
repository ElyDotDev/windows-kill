# Pester 5 tests of the WindowsKill module, on Windows, in Windows PowerShell 5.1 and PowerShell 7. The module
# needs bin\<arch>\windows-kill.exe (CI copies the build there). Targets: ping in a console of its own; it ends
# on Ctrl+C, and on Ctrl+Break prints its statistics and goes on, so it is a process that ignores the signal.

BeforeAll {
    $module = Join-Path $PSScriptRoot '..\WindowsKill\WindowsKill.psd1'
    Import-Module $module -Force

    # ping in a hidden console of its own (CreateNoWindow), returned once it printed its first reply: it sets its
    # Ctrl handler after its header, the first line that isn't empty, and before that reply.
    function Start-Target {
        $info = [System.Diagnostics.ProcessStartInfo]::new('ping', '-n 60 127.0.0.1')
        $info.UseShellExecute = $false
        $info.CreateNoWindow = $true
        $info.RedirectStandardOutput = $true
        $p = [System.Diagnostics.Process]::Start($info)
        $script:started.Add($p)
        for ($texts = 0; $texts -lt 2) {
            $line = $p.StandardOutput.ReadLineAsync()
            if (-not $line.Wait(30000)) { throw "ping printed $texts of 2 lines, and nothing more within 30 s" }
            if ($null -eq $line.Result) { throw 'ping ended before it printed a reply' }
            if ($line.Result -ne '') { $texts++ }
        }
        $p
    }
    $script:started = [System.Collections.Generic.List[System.Diagnostics.Process]]::new()
}

AfterAll {
    # Only the targets these tests started, left running by a failed test.
    foreach ($p in $script:started) {
        try { if (-not $p.HasExited) { $p.Kill() } } catch { } # it may exit between the check and Kill()
        $p.Dispose()
    }
}

Describe 'The module' {
    It 'has the version in include/windows_kill.h' {
        $header = Get-Content (Join-Path $PSScriptRoot '..\..\..\include\windows_kill.h') -Raw
        $parts = 'MAJOR', 'MINOR', 'PATCH' | ForEach-Object { [regex]::Match($header, "#define WK_VERSION_$_ +(\d+)").Groups[1].Value }
        $label = [regex]::Match($header, '#define WK_VERSION_PRERELEASE +"([^"]*)"').Groups[1].Value
        $manifest = Import-PowerShellDataFile $module
        $manifest.ModuleVersion | Should -Be ($parts -join '.')
        $manifest.PrivateData.PSData.Prerelease | Should -Be ($label -replace '\.', '') # beta.10 is beta10 on the Gallery
    }

    It 'passes Test-ModuleManifest' {
        Test-ModuleManifest $module | Should -Not -BeNullOrEmpty
    }
}

Describe 'Send-ProcessSignal' {
    It 'sends Ctrl+C and waits for the exit' {
        $target = Start-Target
        $result = Send-ProcessSignal -Id $target.Id -Signal SIGINT -Wait 10
        $result.Ok | Should -BeTrue
        $result.Pid | Should -Be $target.Id
        $result.Signal | Should -Be 'SIGINT'
        $result.Exited | Should -BeTrue
        $result.Forced | Should -BeFalse
        $result.PSObject.TypeNames[0] | Should -Be 'WindowsKill.KillResult'
    }

    It 'takes the signal name in any case' {
        $target = Start-Target
        (Send-ProcessSignal -Id $target.Id -Signal sigint -Wait 10).Exited | Should -BeTrue
    }

    It 'takes processes from the pipeline' {
        $target = Start-Target
        $result = Get-Process -Id $target.Id | Send-ProcessSignal -Signal SIGINT -Wait 10
        $result.Exited | Should -BeTrue
    }

    It 'ends one that ignores the signal after -ForceAfter' {
        $target = Start-Target
        $result = Send-ProcessSignal $target.Id SIGBREAK -ForceAfter 0.5
        $result.Forced | Should -BeTrue
        $result.Exited | Should -BeTrue
    }

    It 'reports a process still running after -Wait as an error, with the result' {
        $target = Start-Target
        $err = $null
        $result = Send-ProcessSignal $target.Id SIGBREAK -Wait 0.5 -ErrorVariable err -ErrorAction SilentlyContinue
        $result | Should -BeNullOrEmpty
        $err[0].CategoryInfo.Category | Should -Be 'OperationTimeout'
        $err[0].TargetObject.Exited | Should -BeFalse
        Stop-Process -Id $target.Id -Force
    }

    It 'ends a process with SIGKILL, with no extra switch' {
        $target = Start-Target
        (Send-ProcessSignal $target.Id SIGKILL -Wait 5).Exited | Should -BeTrue
    }

    It 'reports a missing process, and stops on it with -ErrorAction Stop' {
        { Send-ProcessSignal 0x7FFFFFF0 SIGINT -ErrorAction Stop } | Should -Throw '*no such process*'
        $err = $null
        Send-ProcessSignal 0x7FFFFFF0 SIGINT -ErrorVariable err -ErrorAction SilentlyContinue
        $err[0].CategoryInfo.Category | Should -Be 'ObjectNotFound'
    }

    It 'refuses an ID below 1 before running the command line' {
        { Send-ProcessSignal 0 SIGINT } | Should -Throw -ErrorId 'ParameterArgumentValidationError,Send-ProcessSignal'
        { Send-ProcessSignal -2 SIGINT } | Should -Throw -ErrorId 'ParameterArgumentTransformationError,Send-ProcessSignal'
    }

    It 'takes any 32-bit unsigned ID, in every cmdlet that takes -Id' {
        foreach ($name in 'Send-ProcessSignal', 'Test-Process', 'Get-ProcessSignalExplanation') {
            $id = (Get-Command $name).Parameters['Id']
            $id.ParameterType | Should -Be ([uint32[]])
            $range = $id.Attributes | Where-Object { $_ -is [System.Management.Automation.ValidateRangeAttribute] }
            $range.MinRange | Should -Be 1
            $range.MaxRange | Should -Be ([uint32]::MaxValue)
            { & $name 0 } | Should -Throw -ErrorId "ParameterArgumentValidationError,$name"
        }
        # No process has an ID this high: the command line says so (before 4.0.0-beta.23, refused above [int]::MaxValue).
        Test-Process 4294967292 | Should -BeFalse
        { Send-ProcessSignal 4294967292 SIGINT -ErrorAction Stop } | Should -Throw '*no such process*'
    }

    It 'passes -AllowEndSession, -AllowThreadQuit, -AllowCritical, -BreakIfCtrlCIgnored, -EndBatchPrompt, -CtrlCExitCode, -CloseEndsProcess and -HelperTimeout to the command line' {
        # A stand-in for the CLI that records its arguments and prints its JSON (redirect first: "4>" would name a handle).
        $stub = Join-Path $TestDrive 'wk-stub.cmd'
        Set-Content $stub -Encoding Ascii -Value '@echo off', '> "%~dp0args.txt" echo %*', ('echo {"ok":true,"requested":true,"pid":4,"signal":"SIGTERM","method":"window","status":"requested",' +
            '"reason":null,"win32_error":0,"others_may_have_received":false,"process_not_ended":false,' +
            '"ctrl_c_ignored":false,"sent_break":false,"gui_program":false,"exited":null,"forced":false}')
        InModuleScope WindowsKill -Parameters @{ stub = $stub } {
            $saved = $script:Exe
            $script:Exe = $stub
            try {
                Send-ProcessSignal 4 SIGTERM | Out-Null
                Get-Content (Join-Path (Split-Path $stub) 'args.txt') | Should -Not -Match '--allow-end-session'
                Send-ProcessSignal 4 SIGTERM -AllowEndSession | Out-Null
                Get-Content (Join-Path (Split-Path $stub) 'args.txt') | Should -Match '--allow-end-session'
                Get-Content (Join-Path (Split-Path $stub) 'args.txt') | Should -Not -Match '--allow-thread-quit'
                Send-ProcessSignal 4 SIGTERM -AllowThreadQuit | Out-Null
                Get-Content (Join-Path (Split-Path $stub) 'args.txt') | Should -Match '--allow-thread-quit'
                Get-Content (Join-Path (Split-Path $stub) 'args.txt') | Should -Not -Match '--allow-critical'
                Send-ProcessSignal 4 SIGTERM -AllowCritical | Out-Null
                Get-Content (Join-Path (Split-Path $stub) 'args.txt') | Should -Match '--allow-critical'
                Get-Content (Join-Path (Split-Path $stub) 'args.txt') | Should -Not -Match '--break-if-ctrl-c-ignored'
                Send-ProcessSignal 4 SIGINT -BreakIfCtrlCIgnored | Out-Null
                Get-Content (Join-Path (Split-Path $stub) 'args.txt') | Should -Match '--break-if-ctrl-c-ignored'
                Send-ProcessSignal 4 SIGINT -Tree -EndBatchPrompt | Out-Null
                Get-Content (Join-Path (Split-Path $stub) 'args.txt') | Should -Match '--tree --end-batch-prompt'
                Send-ProcessSignal 4 SIGKILL -CtrlCExitCode | Out-Null
                Get-Content (Join-Path (Split-Path $stub) 'args.txt') | Should -Match '--ctrl-c-exit-code'
                Send-ProcessSignal 4 SIGCLOSE -CloseEndsProcess 2.5 | Out-Null
                Get-Content (Join-Path (Split-Path $stub) 'args.txt') | Should -Match '--close-ends-process=2500'
                Get-Content (Join-Path (Split-Path $stub) 'args.txt') | Should -Not -Match '--helper-timeout'
                Send-ProcessSignal 4 SIGINT -HelperTimeout 30 | Out-Null
                Get-Content (Join-Path (Split-Path $stub) 'args.txt') | Should -Match '--helper-timeout=30000'
                # The confirmation text names the possible Ctrl+Break (-Verbose shows it; -WhatIf's goes to the host).
                $said = Send-ProcessSignal 4 SIGINT -BreakIfCtrlCIgnored -Verbose 4>&1 | Out-String
                $said | Should -Match 'SIGBREAK instead'
                Send-ProcessSignal 4 SIGINT -Tree -Verbose 4>&1 | Out-String | Should -Not -Match 'Terminate batch job'
                Send-ProcessSignal 4 SIGINT -Tree -EndBatchPrompt -Verbose 4>&1 | Out-String | Should -Match 'Terminate batch job'
                # -WhatIf doesn't run the command line.
                Remove-Item (Join-Path (Split-Path $stub) 'args.txt')
                Send-ProcessSignal 4 SIGINT -BreakIfCtrlCIgnored -WhatIf | Out-Null
                Join-Path (Split-Path $stub) 'args.txt' | Should -Not -Exist
            } finally {
                $script:Exe = $saved
            }
        }
    }

    It 'warns that a process ignores Ctrl+C only when the signal was sent' {
        $json = '"pid":4,"signal":"SIGINT","method":"kernel32","reason":null,"win32_error":0,"others_may_have_received":false,' +
        '"process_not_ended":false,"ctrl_c_ignored":true,"sent_break":false,"gui_program":false,"exited":null,"forced":false}'
        $sent = Join-Path $TestDrive 'wk-sent.cmd'
        Set-Content $sent -Encoding Ascii -Value '@echo off', ('echo {"ok":true,"requested":false,"status":"ok",' + $json)
        $failed = Join-Path $TestDrive 'wk-failed.cmd'
        Set-Content $failed -Encoding Ascii -Value '@echo off', ('echo {"ok":false,"requested":false,"status":"permission",' + $json), 'exit /b 4'
        InModuleScope WindowsKill -Parameters @{ sent = $sent; failed = $failed } {
            $saved = $script:Exe
            try {
                $script:Exe = $sent
                Send-ProcessSignal 4 SIGINT 3>&1 | Out-String | Should -Match 'ignores Ctrl\+C'
                $script:Exe = $failed
                Send-ProcessSignal 4 SIGINT -BreakIfCtrlCIgnored -ErrorAction SilentlyContinue 3>&1 | Out-String |
                    Should -Not -Match 'ignores Ctrl\+C'
            } finally {
                $script:Exe = $saved
            }
        }
    }

    It 'keeps the Windows error of a tree or search refused as whether a process is critical is not known' {
        $tree = Join-Path $TestDrive 'wk-tree-refused.cmd'
        Set-Content $tree -Encoding Ascii -Value '@echo off', 'echo {"ok":false,"list_status":"protected-match","pid":4,"signal":"SIGINT","unopened":0,"win32_error":5,"processes":[]}', 'exit /b 9'
        $search = Join-Path $TestDrive 'wk-search-refused.cmd'
        Set-Content $search -Encoding Ascii -Value '@echo off', 'echo {"list_status":"protected-match","signal":"SIGINT","unopened":0,"win32_error":null,"matches":[],"results":[],"ok":false}', 'exit /b 9'
        InModuleScope WindowsKill -Parameters @{ tree = $tree; search = $search } {
            $saved = $script:Exe
            try {
                $script:Exe = $tree
                Send-ProcessSignal 4 SIGINT -Tree -ErrorAction SilentlyContinue -ErrorVariable err
                $err[0].TargetObject.Win32Error | Should -Be 5
                $err[0].Exception.NativeErrorCode | Should -Be 5
                $script:Exe = $search # null: not known
                Send-ProcessSignal -Name a.exe -Signal SIGINT -ErrorAction SilentlyContinue -ErrorVariable err
                $err[0].TargetObject.Win32Error | Should -BeNullOrEmpty
                $err[0].Exception.NativeErrorCode | Should -Be 0
            } finally {
                $script:Exe = $saved
            }
        }
    }

    It 'passes -Method, -Trace and -ForceAfter 0, and shows the trace' {
        # Stand-ins for the CLI: each writes a trace line to stderr. One succeeds, the other fails.
        $line = '>&2 echo [windows-kill] method=stub'
        $sent = Join-Path $TestDrive 'wk-trace-stub.cmd'
        Set-Content $sent -Encoding Ascii -Value '@echo off', '> "%~dp0args.txt" echo %*', $line, '>&2 echo [windows-kill] method=stub2', 'echo {"ok":true,"pid":4,"ctrl_c_ignored":false}'
        $failed = Join-Path $TestDrive 'wk-failing-stub.cmd'
        Set-Content $failed -Encoding Ascii -Value '@echo off', $line, 'exit /b 6'
        InModuleScope WindowsKill -Parameters @{ sent = $sent; failed = $failed } {
            $saved = $script:Exe
            $argsFile = Join-Path (Split-Path $sent) 'args.txt'
            try {
                $script:Exe = $sent
                Send-ProcessSignal 4 SIGINT -InformationVariable shown | Out-Null
                Get-Content $argsFile | Should -Not -Match '--method|--trace|--force-after'
                $shown | Should -BeNullOrEmpty
                (Send-ProcessSignal 4 SIGINT -Method Helper, kernel32 -ForceAfter 0 -Trace -InformationVariable shown 6>$null).Ok | Should -BeTrue
                Get-Content $argsFile | Should -Match '--method=helper,kernel32 --trace --force-after=0 4'
                # A record for each line, tagged.
                $shown.MessageData | Should -Be '[windows-kill] method=stub', '[windows-kill] method=stub2'
                $shown | ForEach-Object { $_.Tags | Should -Contain 'WindowsKill.Trace' }
                (Send-ServiceStop x -ForceAfter 0 -Trace -InformationVariable shown 6>$null).Ok | Should -BeTrue
                Get-Content $argsFile | Should -Match '--trace --force-after=0 "--service=x"'
                $shown.MessageData | Should -Be '[windows-kill] method=stub', '[windows-kill] method=stub2'

                $script:Exe = $failed
                { Send-ProcessSignal 4 SIGINT -Trace -ErrorAction Stop } | Should -Throw '*method=stub*'
                { Send-ServiceStop x -Trace -ErrorAction Stop } | Should -Throw '*method=stub*'
            } finally {
                $script:Exe = $saved
            }
        }
    }

    It 'refuses an unknown or empty -Method and a negative -ForceAfter' {
        $refused = 'ParameterArgumentValidationError,Send-ProcessSignal'
        { Send-ProcessSignal 4 SIGINT -Method service } | Should -Throw -ErrorId $refused
        { Send-ProcessSignal 4 SIGINT -Method @() } | Should -Throw -ErrorId $refused
        { Send-ProcessSignal 4 SIGINT -ForceAfter -1 } | Should -Throw -ErrorId $refused
        { Send-ServiceStop x -ForceAfter -1 } | Should -Throw -ErrorId 'ParameterArgumentValidationError,Send-ServiceStop'
    }

    It 'refuses a quote or a NUL in the search texts, and a port outside 1 to 65535, before running the command line' {
        $refused = 'ParameterArgumentValidationError,Send-ProcessSignal'
        foreach ($text in 'a"b', "a`0b") {
            { Send-ProcessSignal -Name $text -Signal SIGINT } | Should -Throw -ErrorId $refused
            { Send-ProcessSignal -Path $text -Signal SIGINT } | Should -Throw -ErrorId $refused
            { Send-ProcessSignal -Directory $text -Signal SIGINT } | Should -Throw -ErrorId $refused
            { Send-ProcessSignal -CommandLine $text -Signal SIGINT } | Should -Throw -ErrorId $refused
        }
        { Send-ProcessSignal -Port 0 -Signal SIGINT } | Should -Throw -ErrorId $refused
        { Send-ProcessSignal -Port 65536 -Signal SIGINT } | Should -Throw -ErrorId $refused
    }

    It 'sends with the -Method it is given, and says so with -Trace' {
        $target = Start-Target
        $result = Send-ProcessSignal $target.Id SIGINT -Method helper -Trace -Wait 10 -InformationVariable shown 6>$null
        $result.Method | Should -Be 'helper'
        $result.Exited | Should -BeTrue
        "$shown" | Should -Match 'helper'
    }

    It 'ends one that ignores the signal at once with -ForceAfter 0' {
        $target = Start-Target
        $result = Send-ProcessSignal $target.Id SIGBREAK -ForceAfter 0
        $result.Forced | Should -BeTrue
        $result.Exited | Should -BeTrue
    }

    It 'Send-ServiceStop passes the name, -Wait and -ForceAfter to the command line' {
        $stub = Join-Path $TestDrive 'wk-service-stub.cmd'
        Set-Content $stub -Encoding Ascii -Value '@echo off', '> "%~dp0args.txt" echo %*', ('echo {"ok":true,"requested":true,"service":"My Svc","pid":4,' +
            '"method":"service","status":"requested","win32_error":0,"exited":true,"forced":false}')
        InModuleScope WindowsKill -Parameters @{ stub = $stub } {
            $saved = $script:Exe
            $script:Exe = $stub
            try {
                $result = Send-ServiceStop 'My Svc' -Wait 2 -ForceAfter 1
                $result.PSObject.TypeNames[0] | Should -Be 'WindowsKill.StopServiceResult'
                $result.Method | Should -Be 'service'
                $result.Exited | Should -BeTrue
                Get-Content (Join-Path (Split-Path $stub) 'args.txt') | Should -Match '--wait=2000 --force-after=1000 "--service=My Svc"'
                # Rounded up after rounding to 6 places, as the other packages: 2.007 * 1000 is 2007.0000000000002.
                Send-ServiceStop 'My Svc' -Wait 2.007 -ForceAfter 0.0011 | Out-Null
                Get-Content (Join-Path (Split-Path $stub) 'args.txt') | Should -Match '--wait=2007 --force-after=2 "--service=My Svc"'
                { Send-ServiceStop 'a"b' } | Should -Throw
                { Send-ServiceStop "a`0b" } | Should -Throw
            } finally {
                $script:Exe = $saved
            }
        }
    }

    It 'Send-ServiceStop of a missing service is ObjectNotFound' {
        Send-ServiceStop 'wk-no-such-service-here' -ErrorVariable err -ErrorAction SilentlyContinue
        $err[0].CategoryInfo.Category | Should -Be 'ObjectNotFound'
        $err[0].TargetObject.PSObject.Properties.Name | Should -Contain 'Method'
        $err[0].TargetObject.Method | Should -BeNullOrEmpty # nothing was asked
    }

    It 'Test-Process tells whether a process exists, and refuses a PID with its low bits set' {
        $p = Start-Target
        Test-Process $p.Id | Should -BeTrue
        Test-Process 4 | Should -BeTrue # System: exists, though this account may not open it
        Test-Process 0x7FFFFFF0 | Should -BeFalse
        Test-Process 1233 -ErrorVariable err -ErrorAction SilentlyContinue | Should -BeNullOrEmpty
        $err[0].CategoryInfo.Category | Should -Be 'InvalidArgument'
        @($p.Id, 0x7FFFFFF0) | Test-Process | Should -Be @($true, $false)
    }

    It 'rounds seconds up to milliseconds as the other packages do' {
        InModuleScope WindowsKill {
            (2.007, 0.001, 1.5, 0.0001, 0, 4.0000001) | ForEach-Object { ConvertTo-Millisecond $_ } | Should -Be @(2007, 1, 1500, 1, 0, 4001)
        }
    }

    It 'gives an error the Win32 error of the result, and a text for each exit code' {
        InModuleScope WindowsKill {
            $result = [pscustomobject]@{ Win32Error = 5 }
            (New-WindowsKillError 'process 8' 4 $result '').Exception.NativeErrorCode | Should -Be 5
            (New-WindowsKillError 'process 8' 7 $null '').Exception.NativeErrorCode | Should -Be 0
            (New-WindowsKillError 'process 8' 9 $null '').Exception.Message | Should -BeLike '*refused for safety*'
        }
    }

    It 'turns the JSON ctrl_c_ignored into CtrlCIgnored' {
        $json = '{"pid":4,"ok":true,"ctrl_c_ignored":true}' | ConvertFrom-Json
        InModuleScope WindowsKill -Parameters @{ json = $json } {
            (ConvertTo-Result $json 'WindowsKill.KillResult').CtrlCIgnored | Should -BeTrue
        }
    }

    It 'signals a tree, and -DescendantsOnly with no children is no such process' {
        $target = Start-Target
        $tree = Send-ProcessSignal $target.Id SIGINT -Tree -Wait 10
        $tree.Ok | Should -BeTrue
        $tree.PSObject.TypeNames[0] | Should -Be 'WindowsKill.KillTreeResult'
        @($tree.Processes).Count | Should -Be 1
        $tree.Processes[0].Exited | Should -BeTrue

        $lone = Start-Target
        { Send-ProcessSignal $lone.Id SIGINT -DescendantsOnly -ErrorAction Stop } | Should -Throw '*no such process*'
        Stop-Process -Id $lone.Id -Force
    }

    It 'sends SIGSHUTDOWN through kernel32' {
        $target = Start-Target
        $result = Send-ProcessSignal $target.Id SIGSHUTDOWN -Wait 10
        $result.Method | Should -Be 'kernel32'
        $result.Exited | Should -BeTrue
    }

    It 'Get-ProcessSignalExplanation says what a send would do, and sends nothing' {
        $target = Start-Target
        $e = Get-ProcessSignalExplanation $target.Id SIGINT
        $e.PSObject.TypeNames[0] | Should -Be 'WindowsKill.KillExplanation'
        $e.Sent | Should -BeFalse
        ($e.Pid, $e.Signal, $e.WouldSend, $e.Status, $e.Method) | Should -Be @($target.Id, 'SIGINT', 'SIGINT', 'ok', 'kernel32')
        $e.Program | Should -Be 'console'
        $e.Methods.Kernel32.Check | Should -Be 'passed'
        $e.Methods.Terminate.Check | Should -Be 'not-tried'
        (Get-ProcessSignalExplanation $target.Id SIGKILL).Methods.Terminate.Check | Should -Be 'passed' # no extra switch
        $gone = Get-ProcessSignalExplanation 0x7FFFFFF0 SIGINT # a send that would fail is the answer, not an error
        ($gone.Status, $gone.WouldSend) | Should -Be @('no-such-process', $null)
        Start-Sleep -Milliseconds 500
        $target.HasExited | Should -BeFalse
        Stop-Process -Id $target.Id -Force
    }

    It 'Get-ProcessSignalExplanation passes its options to the command line' {
        $stub = Join-Path $TestDrive 'wk-explain-stub.cmd'
        Set-Content (Join-Path $TestDrive 'explain.json') -Encoding Ascii -Value ('{"sent":false,"pid":4,"signal":"SIGCLOSE",' +
            '"would_send":null,"status":"method-unavailable","method":null,"reason":"not-supported","win32_error":0,"machine":"x64",' +
            '"program":"gui","ctrl_c_ignored":null,"others_on_console":"not-checked","methods":{"kernel32":{"check":"refused",' +
            '"reason":"not-supported","win32_error":0},"helper":{"check":"not-tried","reason":null,"win32_error":0},' +
            '"window":{"check":"refused","reason":null,"win32_error":5},"terminate":{"check":"not-tried","reason":null,"win32_error":0}}}')
        Set-Content $stub -Encoding Ascii -Value '@echo off', '> "%~dp0args.txt" echo %*', 'type "%~dp0explain.json"', 'exit /b 6'
        InModuleScope WindowsKill -Parameters @{ stub = $stub } {
            $saved = $script:Exe
            $script:Exe = $stub
            try {
                $e = Get-ProcessSignalExplanation 4 SIGCLOSE -CloseEndsProcess 2.5 -Method window, kernel32 -AllowEndSession -Wait 3 -ForceAfter 2 -ErrorAction Stop
                $passed = Get-Content (Join-Path (Split-Path $stub) 'args.txt')
                $passed | Should -Match '^--explain -SIGCLOSE --json '
                $passed | Should -Match '--allow-end-session'
                $passed | Should -Match '--method=window,kernel32'
                $passed | Should -Match '--close-ends-process=2500 --wait=3000 --force-after=2000 4$' # checked by the exe, then not used
                ($e.Status, $e.Reason, $e.Machine, $e.CtrlCIgnored) | Should -Be @('method-unavailable', 'not-supported', 'x64', $null)
                $e.Methods.PSObject.TypeNames[0] | Should -Be 'WindowsKill.MethodChecks'
                ($e.Methods.Window.Check, $e.Methods.Window.Win32Error) | Should -Be @('refused', 5)
                $e.Methods.Kernel32.PSObject.TypeNames[0] | Should -Be 'WindowsKill.MethodCheck'
            } finally {
                $script:Exe = $saved
            }
        }
    }

    It 'searches by -CommandLine, refuses several matches without -All, and signals them with it' {
        # A token only these processes' command lines hold: a search never names a common program.
        $token = "wk-match-$PID-$([guid]::NewGuid().ToString('N'))"
        $targets = 1..2 | ForEach-Object {
            $info = [System.Diagnostics.ProcessStartInfo]::new('cmd', "/d /c ping -n 30 127.0.0.1 >nul & rem $token")
            $info.UseShellExecute = $false
            $info.CreateNoWindow = $true
            $p = [System.Diagnostics.Process]::Start($info)
            $script:started.Add($p)
            $p
        }
        $ids = @($targets.Id | Sort-Object)
        $err = $null
        Send-ProcessSignal -CommandLine $token -Signal SIGKILL -ErrorVariable err -ErrorAction SilentlyContinue | Should -BeNullOrEmpty
        $err[0].FullyQualifiedErrorId | Should -BeLike 'WindowsKill.Exit9*'
        $err[0].TargetObject.ListStatus | Should -Be 'several-matches'
        @($err[0].TargetObject.Matches | Sort-Object) | Should -Be $ids
        $targets | ForEach-Object { $_.HasExited | Should -BeFalse } # nothing was sent
        # -Tree: each cmd.exe and its ping, through the handles the search holds.
        $result = Send-ProcessSignal -CommandLine $token -All -Tree -Signal SIGKILL -Wait 10
        $result.Ok | Should -BeTrue
        @($result.Matches | Sort-Object) | Should -Be $ids
        $result.Results | ForEach-Object { $_.Ok | Should -BeTrue }
        $targets | ForEach-Object { $_.WaitForExit(5000) | Should -BeTrue }
        Send-ProcessSignal -CommandLine $token -Signal SIGKILL -ErrorVariable err -ErrorAction SilentlyContinue | Should -BeNullOrEmpty
        $err[0].CategoryInfo.Category | Should -Be 'ObjectNotFound'
    }

    It 'refuses a search with no text or port, and a quote in a text' {
        { Send-ProcessSignal -All -Signal SIGINT } | Should -Throw '*at least one of*'
        { Send-ProcessSignal -Name 'a"b' -Signal SIGINT } | Should -Throw -ErrorId 'ParameterArgumentValidationError,Send-ProcessSignal'
    }

    It 'does nothing with -WhatIf' {
        $target = Start-Target
        Send-ProcessSignal $target.Id SIGKILL -WhatIf | Should -BeNullOrEmpty
        $target.HasExited | Should -BeFalse
        Stop-Process -Id $target.Id -Force
    }
}
