# Send-ProcessSignal: Ctrl+C, Ctrl+Break, a console close, a window close or a forced end to a Windows
# process or process tree. It runs windows-kill.exe from bin\<architecture> with --json, so the library does
# the work and the results are the command line's.

Set-StrictMode -Version 3.0

# The build for this machine, not this PowerShell: an x64 PowerShell on ARM64 must still run the ARM64 exe to
# reach ARM64 processes. The registry holds the native architecture even in an emulated process.
$native = (Get-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Control\Session Manager\Environment' -ErrorAction SilentlyContinue).PROCESSOR_ARCHITECTURE
$arch = switch ($native) { 'ARM64' { 'arm64' } 'AMD64' { 'x64' } default { 'x86' } }
$script:Exe = Join-Path $PSScriptRoot "bin\$arch\windows-kill.exe"

# The command line's exit codes, for the error message when --json printed nothing.
$script:ExitMessages = @{
    1 = 'usage error'; 2 = 'invalid argument'; 3 = 'no such process'; 4 = 'permission denied'
    5 = 'not attached to a console'; 6 = 'no method could send the signal'; 7 = 'system error'
    8 = 'the process is still running after the wait'; 9 = 'refused for safety'
}

# Seconds as the command line's milliseconds, rounded up, as the other packages do: rounded to 6 places first, so
# 2.007 (2006.9999... after the multiplication) is 2007, not 2008.
function ConvertTo-Millisecond([double]$seconds) {
    [long][math]::Ceiling([math]::Round($seconds * 1000, 6))
}

function ConvertTo-PascalCase([string]$name) {
    -join ($name -split '_' | ForEach-Object { $_.Substring(0, 1).ToUpperInvariant() + $_.Substring(1) })
}

# The JSON object as a PowerShell object: PascalCase properties, its own type name for formatting.
function ConvertTo-Result($json, [string]$typeName) {
    $properties = [ordered]@{ PSTypeName = $typeName }
    foreach ($p in $json.PSObject.Properties) {
        $value = $p.Value
        if ($p.Name -eq 'processes') { $value = @($value | ForEach-Object { ConvertTo-Result $_ 'WindowsKill.KillResult' }) }
        # A search's results: one per process, a tree's result with -Tree.
        if ($p.Name -eq 'results') {
            $value = @($value | ForEach-Object { ConvertTo-Result $_ $(if ($_.PSObject.Properties['processes']) { 'WindowsKill.KillTreeResult' } else { 'WindowsKill.KillResult' }) })
        }
        if ($p.Name -eq 'methods') { $value = ConvertTo-Result $value 'WindowsKill.MethodChecks' }
        if ($typeName -eq 'WindowsKill.MethodChecks') { $value = ConvertTo-Result $value 'WindowsKill.MethodCheck' }
        $properties[(ConvertTo-PascalCase $p.Name)] = $value
    }
    [pscustomobject]$properties
}

# Runs the command line with these arguments (fixed words, numbers, or a quoted name with no quote in it):
# its stdout, stderr and exit code. It shares this console, so Ctrl+C here ends a long wait too.
function Invoke-WindowsKill([string]$arguments) {
    $info = [System.Diagnostics.ProcessStartInfo]::new($script:Exe)
    $info.Arguments = $arguments
    $info.UseShellExecute = $false
    $info.RedirectStandardOutput = $true
    $info.RedirectStandardError = $true
    $run = [System.Diagnostics.Process]::Start($info)
    try {
        $stderr = $run.StandardError.ReadToEndAsync()
        $stdoutTask = $run.StandardOutput.ReadToEndAsync()
        # Short waits, not one long call: a stop takes effect between statements, so finally runs at once.
        while (-not $run.WaitForExit(100)) { }
        $run.WaitForExit() # and the output read to its end
        [pscustomobject]@{ Stdout = $stdoutTask.Result; Stderr = $stderr.Result; Code = $run.ExitCode }
    } finally {
        # The command stopped some other way (a host's stop button, a job stopped): end the wait, and with
        # it -ForceAfter, as Ctrl+C would.
        if (-not $run.HasExited) { try { $run.Kill() } catch { } }
        $run.Dispose()
    }
}

# -Trace: what the command line wrote to stderr, on the information stream, a record for each line, tagged
# WindowsKill.Trace. A failure has it in its error message.
function Write-Trace([string]$stderr) {
    foreach ($line in $stderr -split '\r?\n' | Where-Object { $_.Trim() }) {
        Write-Information $line -Tags 'WindowsKill.Trace' -InformationAction Continue
    }
}

# The command line's failure as an ErrorRecord, its category from the exit code.
function New-WindowsKillError([string]$what, [int]$code, $result, [string]$stderr) {
    $message = if ($code -eq 3 -and $what -like 'service *') { 'no such service, or it is not running' } else { $script:ExitMessages[$code] }
    if (-not $message) { $message = "exit code $code" }
    if ($result -and $result.PSObject.Properties['Reason'] -and $result.Reason) { $message += " ($($result.Reason))" }
    if ($result -and $result.PSObject.Properties['ListStatus'] -and $result.ListStatus -ne 'ok') { $message += " ($($result.ListStatus))" }
    $detail = $stderr.Trim()
    if ($detail) { $message += ": $detail" }
    $category = switch ($code) {
        { $_ -in 1, 2 } { 'InvalidArgument' } 3 { 'ObjectNotFound' } 4 { 'PermissionDenied' }
        8 { 'OperationTimeout' } 9 { 'InvalidOperation' } default { 'NotSpecified' }
    }
    # The Win32 error given, never 0 by default: Win32Exception(string) would take this thread's last error.
    $win32 = if ($result -and $result.PSObject.Properties['Win32Error']) { [int]$result.Win32Error } else { 0 }
    [System.Management.Automation.ErrorRecord]::new(
        [System.ComponentModel.Win32Exception]::new($win32, "windows-kill: ${what}: $message"),
        "WindowsKill.Exit$code", [System.Management.Automation.ErrorCategory]::$category, $result)
}

function Send-ProcessSignal {
    <#
    .SYNOPSIS
    Sends Ctrl+C, Ctrl+Break, a console close, a window close or a forced end to a Windows process.

    .DESCRIPTION
    Unlike Stop-Process, which ends a process at once, this asks it to stop the way Ctrl+C in its window
    would, so it can save its work and clean up. Only the target gets the signal, not the rest of its
    console. With -Wait the command waits for it to exit; with -ForceAfter it ends it if it is still
    running then. Each process gives one result; a failure is a non-terminating error (use
    -ErrorAction Stop to stop on it).

    .PARAMETER Id
    The process ID. Process objects from Get-Process bind to it from the pipeline.

    .PARAMETER Name
    Instead of -Id: the processes whose program has this file name, with its extension (node.exe, not Get-Process's
    node). The search parameters (-Name, -Port, -Path, -Directory, -CommandLine, -EnvName) go together: a process must
    match each one given. Case is ignored, with no wildcards. Never windows-kill itself, a program that started it, or
    PID 0 or 4: if one of them matches, nothing is sent (exit code 9; a search by -CommandLine or -EnvName skips them
    instead). Nor a critical system process, without -AllowCritical. The search
    gives one result, with ListStatus, Matches (the PIDs) and Results (one per process). Added in 4.0.0-beta.24.

    .PARAMETER Port
    Instead of -Id: the process that listens on this TCP port (not clients connected to it).

    .PARAMETER Path
    Instead of -Id: the processes whose program is at this full path.

    .PARAMETER Directory
    Instead of -Id: the processes whose program is in this folder, at any depth (C:\App finds C:\App\bin\b.exe,
    not C:\App2\c.exe).

    .PARAMETER CommandLine
    Instead of -Id: the processes whose command line contains this text.

    .PARAMETER EnvName
    Instead of -Id: the processes with this variable in their environment (its name compared as Windows does, case
    ignored). Children inherit it, so a program started with MY_JOB=123 is found with what it started. A process whose
    environment can't be read (another user's, an elevated one) isn't found. Needs the 64-bit windows-kill.exe, which
    a 64-bit Windows gets. Added in 4.0.0-beta.24.

    .PARAMETER EnvValue
    With -EnvName: only where the variable has exactly this value (case counts). It goes on windows-kill.exe's command
    line, where other programs on the machine can see it: use a variable that holds no secret.

    .PARAMETER All
    Signal every process a search finds. Without it, several matches are refused, and nothing is sent.

    .PARAMETER AllowUnknownAncestors
    Search even when who started windows-kill can't be told (under Git Bash, whose launcher may have exited).
    Without it, such a search is refused, and nothing is sent.

    .PARAMETER Signal
    SIGINT (Ctrl+C), SIGBREAK (Ctrl+Break), SIGCLOSE (the console close event), SIGSHUTDOWN (the shutdown
    event, as when Windows shuts down; .NET apps on the Generic Host stop gracefully on it), SIGTERM (asks the
    app to close: WM_CLOSE to its windows, or for a console app its close event) or SIGKILL (ends it at once).

    .PARAMETER Tree
    Signal the process and all its descendants, deepest first, each alone.

    .PARAMETER DescendantsOnly
    Signal only its descendants.

    .PARAMETER EndBatchPrompt
    With -Tree or -DescendantsOnly: a skipped cmd.exe asks "Terminate batch job (Y/N)?" when a child of it ends by
    Ctrl+C, and waits. This ends it then (watched for within -Wait, or for 5 s without it). Not for an
    interactive cmd.exe, which it would close.

    .PARAMETER Wait
    Seconds to wait for the process to exit after the signal. Still running then is an error.

    .PARAMETER ForceAfter
    Seconds after which a process still running is ended (TerminateProcess); 0 is right after the signal. Waits for
    it too.

    .PARAMETER AllowConsoleWide
    Let SIGINT and SIGBREAK reach every process on the target's console when the target can't be signaled
    alone, as pressing Ctrl+C there would.

    .PARAMETER AllowEndSession
    SIGTERM to an app with no visible window (a tray app): ask it to close the way an installer does, with the
    end-session messages to its hidden windows.

    .PARAMETER AllowThreadQuit
    SIGTERM to a GUI program with no top-level window, only a message loop: post WM_QUIT to its threads, so the loop
    may end and it exit (wait to know). Never sent to a program with a top-level window (message-only windows don't count); a console program gets its close event instead. Without it, such a program is refused with reason no-window. Added in 4.0.0-beta.15.

    .PARAMETER AllowCritical
    Signal a critical system process too (csrss, wininit, services): its end crashes Windows. Without it, any signal to
    one is refused (exit code 9), and so is a whole tree or search with one in it: nothing is sent. Added in
    4.0.0-beta.27.

    .PARAMETER BreakIfCtrlCIgnored
    With SIGINT: if the process ignores Ctrl+C, send SIGBREAK instead (SentBreak says so). A process without
    a Ctrl+Break handler is ended at once, with no cleanup.

    .PARAMETER CtrlCExitCode
    SIGKILL and -ForceAfter end the process with exit code 0xC000013A, as Ctrl+C does, instead of 1, so its
    parent sees it as interrupted.

    .PARAMETER CloseEndsProcess
    With SIGCLOSE: seconds to wait for the close handler to return, then end the process if it's still running, as a
    real console close does (Windows gives it 5).

    .PARAMETER HelperTimeout
    Seconds to wait for a helper process to start and send the event, instead of 10, at most 3600. One that takes longer
    is ended, and the command fails with a system error. Added in 4.0.0-beta.24.

    .PARAMETER Method
    The delivery methods to allow, instead of the default ones, which are right for nearly everyone: kernel32, helper,
    window, terminate. Where security software blocks the usual method, helper alone sends Ctrl+C and Ctrl+Break
    without it. Added in 4.0.0-beta.22.

    .PARAMETER Trace
    Show each delivery attempt: on the information stream, a record for each line, tagged WindowsKill.Trace
    (-InformationVariable collects them), or in the error's message when the command fails. Added in 4.0.0-beta.22.

    .EXAMPLE
    Send-ProcessSignal -Id 1234 -Signal SIGINT -Wait 10

    .EXAMPLE
    Get-Process node | Send-ProcessSignal -Signal SIGINT -Tree -ForceAfter 5

    .EXAMPLE
    Send-ProcessSignal -Port 3000 -Signal SIGINT -Wait 10
    #>
    [CmdletBinding(SupportsShouldProcess = $true, DefaultParameterSetName = 'Id')]
    [OutputType('WindowsKill.KillResult', 'WindowsKill.KillTreeResult', 'WindowsKill.SearchResult')]
    param(
        [Parameter(Mandatory = $true, Position = 0, ValueFromPipeline = $true, ValueFromPipelineByPropertyName = $true, ParameterSetName = 'Id')]
        [ValidateRange(1, [uint32]::MaxValue)]
        [uint32[]]$Id,
        # The search's texts go to the command line in quotes: none may hold one, or a NUL, which would end it there.
        [Parameter(ParameterSetName = 'Match')]
        [ValidatePattern('^[^"\x00]+$')]
        [string]$Name,
        [Parameter(ParameterSetName = 'Match')]
        [ValidateRange(1, 65535)]
        [int]$Port,
        [Parameter(ParameterSetName = 'Match')]
        [ValidatePattern('^[^"\x00]+$')]
        [string]$Path,
        [Parameter(ParameterSetName = 'Match')]
        [ValidatePattern('^[^"\x00]+$')]
        [string]$Directory,
        [Parameter(ParameterSetName = 'Match')]
        [ValidatePattern('^[^"\x00]+$')]
        [string]$CommandLine,
        [Parameter(ParameterSetName = 'Match')]
        [ValidatePattern('^[^"=\x00]+$')] # no =: --env=NAME=VALUE splits at the first one
        [string]$EnvName,
        [Parameter(ParameterSetName = 'Match')]
        [ValidatePattern('^[^"\x00]+$')]
        [string]$EnvValue,
        [Parameter(ParameterSetName = 'Match')]
        [switch]$All,
        [Parameter(ParameterSetName = 'Match')]
        [switch]$AllowUnknownAncestors,
        [Parameter(Position = 1)]
        [ValidateSet('SIGINT', 'SIGBREAK', 'SIGCLOSE', 'SIGSHUTDOWN', 'SIGTERM', 'SIGKILL')]
        [string]$Signal = 'SIGTERM',
        [switch]$Tree,
        [switch]$DescendantsOnly,
        [switch]$EndBatchPrompt,
        [ValidateRange(0, 3600)]
        [double]$Wait = -1,
        [ValidateRange(0, 3600)]
        [double]$ForceAfter = -1,
        [switch]$AllowConsoleWide,
        [switch]$AllowEndSession,
        [switch]$AllowThreadQuit,
        [switch]$AllowCritical,
        [switch]$BreakIfCtrlCIgnored,
        [switch]$CtrlCExitCode,
        [ValidateRange(0.001, 3600)]
        [double]$CloseEndsProcess = -1,
        [ValidateRange(0.001, 3600)]
        [double]$HelperTimeout = -1,
        [ValidateNotNullOrEmpty()]
        [ValidateSet('kernel32', 'helper', 'window', 'terminate')]
        [string[]]$Method,
        [switch]$Trace
    )
    begin {
        if (-not (Test-Path -LiteralPath $script:Exe)) {
            throw "windows-kill: $($script:Exe) is missing; reinstall the module."
        }
        $options = [System.Collections.Generic.List[string]]::new()
        $options.Add("-$($Signal.ToUpperInvariant())") # ValidateSet lets sigint through; the CLI wants -SIGINT
        $options.Add('--json')
        if ($Signal -eq 'SIGKILL') { $options.Add('--allow-terminate') } # naming SIGKILL is the opt-in
        if ($Tree) { $options.Add('--tree') }
        if ($DescendantsOnly) { $options.Add('--descendants-only') }
        if ($EndBatchPrompt) { $options.Add('--end-batch-prompt') }
        if ($AllowConsoleWide) { $options.Add('--allow-console-wide') }
        if ($AllowEndSession) { $options.Add('--allow-end-session') }
        if ($AllowThreadQuit) { $options.Add('--allow-thread-quit') }
        if ($AllowCritical) { $options.Add('--allow-critical') }
        if ($BreakIfCtrlCIgnored) { $options.Add('--break-if-ctrl-c-ignored') }
        if ($CtrlCExitCode) { $options.Add('--ctrl-c-exit-code') }
        if ($Method) { $options.Add("--method=$(($Method -join ',').ToLowerInvariant())") } # as -Signal: any case gets through
        if ($Trace) { $options.Add('--trace') }
        $action = "send $Signal"
        if ($BreakIfCtrlCIgnored -and $Signal -eq 'SIGINT') {
            $action += ' (SIGBREAK instead if it ignores Ctrl+C; one without a Ctrl+Break handler ends without cleanup)'
        }
        if ($EndBatchPrompt -and ($Tree -or $DescendantsOnly) -and $Signal -in 'SIGINT', 'SIGBREAK') {
            $action += ', and end a cmd.exe left at "Terminate batch job (Y/N)?"'
        }
        # Whole milliseconds, a positive time never 0, as the other packages round.
        if ($PSBoundParameters.ContainsKey('Wait')) { $options.Add("--wait=$(ConvertTo-Millisecond $Wait)") }
        if ($PSBoundParameters.ContainsKey('ForceAfter')) { $options.Add("--force-after=$(ConvertTo-Millisecond $ForceAfter)") }
        if ($PSBoundParameters.ContainsKey('CloseEndsProcess')) {
            $options.Add("--close-ends-process=$(ConvertTo-Millisecond $CloseEndsProcess)")
        }
        if ($PSBoundParameters.ContainsKey('HelperTimeout')) {
            $options.Add("--helper-timeout=$(ConvertTo-Millisecond $HelperTimeout)")
        }
    }
    process {
        $targets = $Id
        if ($PSCmdlet.ParameterSetName -eq 'Match') {
            $search = [System.Collections.Generic.List[string]]::new()
            foreach ($text in @{ name = $Name; path = $Path; directory = $Directory; 'command-line' = $CommandLine }.GetEnumerator()) {
                # A quoted argument: backslashes before its closing quote doubled, so they stay backslashes.
                if ($text.Value) { $search.Add("`"--$($text.Key)=$($text.Value -replace '(\\+)$', '$1$1')`"") }
            }
            if ($Port) { $search.Add("--port=$Port") }
            if ($EnvValue -and -not $EnvName) { throw 'windows-kill: -EnvValue goes with -EnvName.' }
            # What -WhatIf, -Confirm and errors show: the search without the variable's value, which may be a secret.
            $shown = [System.Collections.Generic.List[string]]::new($search)
            if ($EnvName) {
                $pair = if ($EnvValue) { "$EnvName=$EnvValue" } else { $EnvName }
                $search.Add("`"--env=$($pair -replace '(\\+)$', '$1$1')`"")
                $shown.Add($(if ($EnvValue) { "--env=$EnvName=..." } else { "--env=$EnvName" }))
            }
            if ($search.Count -eq 0) {
                throw 'windows-kill: give -Id, or at least one of -Name, -Port, -Path, -Directory, -CommandLine and -EnvName.'
            }
            foreach ($list in $search, $shown) {
                if ($All) { $list.Add('--all') }
                if ($AllowUnknownAncestors) { $list.Add('--allow-unknown-ancestors') }
            }
            $targets = @($search -join ' ')
        }
        foreach ($processId in $targets) {
            $what = if ($PSCmdlet.ParameterSetName -eq 'Match') { "processes matching $($shown -join ' ')" } else { "process $processId" }
            if (-not $PSCmdlet.ShouldProcess($what, $action)) { continue }
            $run = Invoke-WindowsKill ((@($options) + "$processId") -join ' ')
            $stdout = $run.Stdout
            $code = $run.Code
            $result = $null
            if ($stdout.Trim()) {
                $json = $stdout | ConvertFrom-Json
                $type = if ($PSCmdlet.ParameterSetName -eq 'Match') { 'WindowsKill.SearchResult' } elseif ($Tree -or $DescendantsOnly) { 'WindowsKill.KillTreeResult' } else { 'WindowsKill.KillResult' }
                $result = ConvertTo-Result $json $type
            }
            # Before the exit code: one that ignores Ctrl+C often outlasts -Wait, and the timeout alone wouldn't say why.
            # Only where the signal was sent, as the command line warns: a failed send may set the note too.
            if ($result) {
                $each = if ($result.PSObject.Properties['Results']) { @($result.Results) } else { @($result) }
                $ignored = @($each | ForEach-Object { if ($_.PSObject.Properties['Processes']) { $_.Processes } else { $_ } } | Where-Object { $_.PSObject.Properties['CtrlCIgnored'] -and $_.CtrlCIgnored })
                foreach ($r in $ignored | Where-Object { $_.Status -eq 'ok' -and -not $_.SentBreak }) {
                    Write-Warning "process $($r.Pid) ignores Ctrl+C (started in a new process group, or it turned Ctrl+C off), so nothing happens. -Signal SIGBREAK or -BreakIfCtrlCIgnored reaches it."
                }
            }
            if ($code -eq 0) {
                if ($Trace) { Write-Trace $run.Stderr }
                $result
                continue
            }
            $PSCmdlet.WriteError((New-WindowsKillError $what $code $result $run.Stderr))
        }
    }
}

function Send-ServiceStop {
    <#
    .SYNOPSIS
    Stops a Windows service through the Service Control Manager, waits for it to stop, and ends its process if it
    has not.

    .DESCRIPTION
    Asks the service to stop, as Stop-Service and sc stop do, by its service name (as sc query shows it). -Wait waits
    for it to stop; a service that shares its process (svchost) stops without the process exiting. -ForceAfter ends
    its process if it has not stopped by then, only for a service with a process of its own, and after a stop it did
    not answer only if it reports that it is stopping. It runs
    windows-kill.exe --service with --json, and returns its result: Ok, Requested, Service, Pid, Method, Status,
    Win32Error, Exited, Forced. Method is 'service' once the stop was asked for, also when the command then failed,
    and $null if nothing was asked (added in 4.0.0-beta.22). -Trace shows what was done, as Send-ProcessSignal's does. Usually needs an elevated PowerShell.
    Added in 4.0.0-beta.15.

    .EXAMPLE
    Send-ServiceStop MyService -Wait 30 -ForceAfter 20
    #>
    [CmdletBinding(SupportsShouldProcess = $true)]
    [OutputType('WindowsKill.StopServiceResult')]
    param(
        [Parameter(Mandatory = $true, Position = 0, ValueFromPipeline = $true, ValueFromPipelineByPropertyName = $true)]
        [ValidatePattern('^[^"\\/\x00]+$')] # a NUL would end the command line there, naming another service
        [string[]]$Name,
        [ValidateRange(0, 3600)]
        [double]$Wait = -1,
        [ValidateRange(0, 3600)]
        [double]$ForceAfter = -1,
        [switch]$CtrlCExitCode,
        [switch]$Trace
    )
    begin {
        if (-not (Test-Path -LiteralPath $script:Exe)) {
            throw "windows-kill: $($script:Exe) is missing; reinstall the module."
        }
        $options = [System.Collections.Generic.List[string]]::new()
        $options.Add('--json')
        if ($CtrlCExitCode) { $options.Add('--ctrl-c-exit-code') }
        if ($Trace) { $options.Add('--trace') }
        if ($PSBoundParameters.ContainsKey('Wait')) { $options.Add("--wait=$(ConvertTo-Millisecond $Wait)") }
        if ($PSBoundParameters.ContainsKey('ForceAfter')) { $options.Add("--force-after=$(ConvertTo-Millisecond $ForceAfter)") }
    }
    process {
        foreach ($service in $Name) {
            if (-not $PSCmdlet.ShouldProcess("service $service", 'stop')) { continue }
            $run = Invoke-WindowsKill ((@($options) + "`"--service=$service`"") -join ' ') # no quote in it: ValidatePattern
            $result = if ($run.Stdout.Trim()) { ConvertTo-Result ($run.Stdout | ConvertFrom-Json) 'WindowsKill.StopServiceResult' }
            if ($run.Code -eq 0) {
                if ($Trace) { Write-Trace $run.Stderr }
                $result
                continue
            }
            $PSCmdlet.WriteError((New-WindowsKillError "service $service" $run.Code $result $run.Stderr))
        }
    }
}

function Test-Process {
    <#
    .SYNOPSIS
    Tells whether a process exists, as POSIX kill(pid, 0) does. Nothing is sent.

    .DESCRIPTION
    True for a running process, also one this account may not open (another user's, or an elevated one); false when
    no process has that ID. A PID Windows never gives out (one of its two low bits set) or a failed open is an error.
    It runs windows-kill.exe -0 --json. The answer can be out of date at once: the process may exit. Added in
    4.0.0-beta.16.

    .EXAMPLE
    if (Test-Process 1236) { Send-ProcessSignal 1236 SIGINT -Wait 10 }
    #>
    [CmdletBinding()]
    [OutputType([bool])]
    param(
        [Parameter(Mandatory = $true, Position = 0, ValueFromPipeline = $true, ValueFromPipelineByPropertyName = $true)]
        [ValidateRange(1, [uint32]::MaxValue)]
        [uint32[]]$Id
    )
    begin {
        if (-not (Test-Path -LiteralPath $script:Exe)) {
            throw "windows-kill: $($script:Exe) is missing; reinstall the module."
        }
    }
    process {
        foreach ($processId in $Id) {
            $run = Invoke-WindowsKill "-0 --json $processId"
            switch ($run.Code) {
                { $_ -in 0, 4 } { $true; break } # 4: it exists, but this account can't open it
                3 { $false; break }
                default {
                    $result = if ($run.Stdout.Trim()) { ConvertTo-Result ($run.Stdout | ConvertFrom-Json) 'WindowsKill.KillResult' }
                    $PSCmdlet.WriteError((New-WindowsKillError "process $processId" $run.Code $result $run.Stderr))
                }
            }
        }
    }
}

function Get-ProcessSignalExplanation {
    <#
    .SYNOPSIS
    Tells what Send-ProcessSignal would do, and why, without sending anything.

    .DESCRIPTION
    Looks at the process and says what Send-ProcessSignal with the same -Signal and options would do: which method
    would go first, why the others wouldn't, whether the process ignores Ctrl+C, and the Status and Reason the send
    would give. Nothing is sent, no helper started and no process ended. It runs windows-kill.exe --explain --json and
    returns its result: Sent (always false), Pid, Signal, WouldSend (the signal that would go, $null if none), Status,
    Method, Reason, Win32Error, Machine (x64, x86, arm64, arm or $null), Program (gui, console or $null),
    CtrlCIgnored ($null: unknown), OthersOnConsole ('not-checked'), and Methods: Kernel32, Helper, Window and
    Terminate, each with Check (not-tried, passed, unsure or refused), Reason and Win32Error. A send that would fail
    is the answer, not an error. Status ok means only that nothing seen would stop it: 'unsure' marks a method only
    the attempt can tell about. No promise: the process can change before a send. Added in 4.0.0-beta.22.

    .PARAMETER Id
    The process ID. Process objects from Get-Process bind to it from the pipeline.

    .PARAMETER Signal
    As for Send-ProcessSignal.

    .PARAMETER Wait
    As for Send-ProcessSignal: checked as the send checks it (with -ForceAfter, not less than it), then not used, as
    nothing is sent. Added in 4.0.0-beta.24.

    .PARAMETER ForceAfter
    As for Send-ProcessSignal: checked as the send checks it (not with SIGKILL), then not used. Added in
    4.0.0-beta.24.

    .EXAMPLE
    Get-ProcessSignalExplanation 1234 SIGINT

    .EXAMPLE
    (Get-ProcessSignalExplanation 1234 SIGINT).Methods.Helper.Check
    #>
    [CmdletBinding()]
    [OutputType('WindowsKill.KillExplanation')]
    param(
        [Parameter(Mandatory = $true, Position = 0, ValueFromPipeline = $true, ValueFromPipelineByPropertyName = $true)]
        [ValidateRange(1, [uint32]::MaxValue)]
        [uint32[]]$Id,
        [Parameter(Position = 1)]
        [ValidateSet('SIGINT', 'SIGBREAK', 'SIGCLOSE', 'SIGSHUTDOWN', 'SIGTERM', 'SIGKILL')]
        [string]$Signal = 'SIGTERM',
        [switch]$AllowConsoleWide,
        [switch]$AllowEndSession,
        [switch]$AllowThreadQuit,
        [switch]$AllowCritical,
        [switch]$BreakIfCtrlCIgnored,
        [switch]$CtrlCExitCode,
        [ValidateRange(0, 3600)]
        [double]$Wait = -1,
        [ValidateRange(0, 3600)]
        [double]$ForceAfter = -1,
        [ValidateRange(0.001, 3600)]
        [double]$CloseEndsProcess = -1,
        [ValidateNotNullOrEmpty()]
        [ValidateSet('kernel32', 'helper', 'window', 'terminate')]
        [string[]]$Method
    )
    begin {
        if (-not (Test-Path -LiteralPath $script:Exe)) {
            throw "windows-kill: $($script:Exe) is missing; reinstall the module."
        }
        $options = [System.Collections.Generic.List[string]]::new()
        $options.Add('--explain')
        $options.Add("-$($Signal.ToUpperInvariant())")
        $options.Add('--json')
        if ($Signal -eq 'SIGKILL') { $options.Add('--allow-terminate') } # as Send-ProcessSignal
        if ($AllowConsoleWide) { $options.Add('--allow-console-wide') }
        if ($AllowEndSession) { $options.Add('--allow-end-session') }
        if ($AllowThreadQuit) { $options.Add('--allow-thread-quit') }
        if ($AllowCritical) { $options.Add('--allow-critical') }
        if ($BreakIfCtrlCIgnored) { $options.Add('--break-if-ctrl-c-ignored') }
        if ($CtrlCExitCode) { $options.Add('--ctrl-c-exit-code') }
        if ($Method) { $options.Add("--method=$(($Method -join ',').ToLowerInvariant())") }
        if ($PSBoundParameters.ContainsKey('CloseEndsProcess')) {
            $options.Add("--close-ends-process=$(ConvertTo-Millisecond $CloseEndsProcess)")
        }
        # Checked by windows-kill.exe as for the send, then not used (since 4.0.0-beta.24).
        if ($PSBoundParameters.ContainsKey('Wait')) { $options.Add("--wait=$(ConvertTo-Millisecond $Wait)") }
        if ($PSBoundParameters.ContainsKey('ForceAfter')) { $options.Add("--force-after=$(ConvertTo-Millisecond $ForceAfter)") }
    }
    process {
        foreach ($processId in $Id) {
            $run = Invoke-WindowsKill ((@($options) + "$processId") -join ' ')
            # The exit code is the one the send would fail with: the answer, not an error.
            if ($run.Stdout.Trim()) {
                ConvertTo-Result ($run.Stdout | ConvertFrom-Json) 'WindowsKill.KillExplanation'
                continue
            }
            $PSCmdlet.WriteError((New-WindowsKillError "process $processId" $run.Code $null $run.Stderr))
        }
    }
}

Export-ModuleMember -Function Send-ProcessSignal, Send-ServiceStop, Test-Process, Get-ProcessSignalExplanation
