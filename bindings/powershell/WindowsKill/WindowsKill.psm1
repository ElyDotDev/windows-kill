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
    8 = 'the process is still running after the wait'
}

function ConvertTo-PascalCase([string]$name) {
    -join ($name -split '_' | ForEach-Object { $_.Substring(0, 1).ToUpperInvariant() + $_.Substring(1) })
}

# The JSON object as a PowerShell object: PascalCase properties, its own type name for formatting.
function ConvertTo-Result($json, [string]$typeName) {
    $properties = [ordered]@{ PSTypeName = $typeName }
    foreach ($p in $json.PSObject.Properties) {
        $value = $p.Value
        if ($p.Name -eq 'processes') { $value = @($value | ForEach-Object { ConvertTo-Result $_ 'WindowsKill.Result' }) }
        $properties[(ConvertTo-PascalCase $p.Name)] = $value
    }
    [pscustomobject]$properties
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

    .PARAMETER Signal
    SIGINT (Ctrl+C), SIGBREAK (Ctrl+Break), SIGCLOSE (the console close event), SIGSHUTDOWN (the shutdown
    event, as when Windows shuts down; .NET apps on the Generic Host stop gracefully on it), SIGTERM (asks the
    app to close: WM_CLOSE to its windows, or for a console app its close event) or SIGKILL (ends it at once).

    .PARAMETER Tree
    Signal the process and all its descendants, deepest first, each alone.

    .PARAMETER ChildrenOnly
    Signal only its descendants.

    .PARAMETER EndBatchPrompt
    With -Tree or -ChildrenOnly: a skipped cmd.exe asks "Terminate batch job (Y/N)?" when a child of it ends by
    Ctrl+C, and waits. This ends it then (watched for within -Wait, or for 5 s without it). Not for an
    interactive cmd.exe, which it would close.

    .PARAMETER Wait
    Seconds to wait for the process to exit after the signal. Still running then is an error.

    .PARAMETER ForceAfter
    Seconds after which a process still running is ended (TerminateProcess). Waits for it too.

    .PARAMETER AllowConsoleWide
    Let SIGINT and SIGBREAK reach every process on the target's console when the target can't be signaled
    alone, as pressing Ctrl+C there would.

    .PARAMETER AllowEndSession
    SIGTERM to an app with no visible window (a tray app): ask it to close the way an installer does, with the
    end-session messages to its hidden windows.

    .PARAMETER AllowThreadQuit
    SIGTERM to a program with no window at all, only a message loop: post WM_QUIT to its threads, so the loop
    ends and it exits on its own. Never sent to a program with a window. Added in 4.0.0-beta.15.

    .PARAMETER BreakIfCtrlCIgnored
    With SIGINT: if the process ignores Ctrl+C, send SIGBREAK instead (SentBreak says so). A process without
    a Ctrl+Break handler is ended at once, with no cleanup.

    .PARAMETER CtrlCExitCode
    SIGKILL and -ForceAfter end the process with exit code 0xC000013A, as Ctrl+C does, instead of 1, so its
    parent sees it as interrupted.

    .PARAMETER CloseEndsProcess
    With SIGCLOSE: end the process after its close handler returns, as a real console close does.

    .EXAMPLE
    Send-ProcessSignal -Id 1234 -Signal SIGINT -Wait 10

    .EXAMPLE
    Get-Process node | Send-ProcessSignal -Signal SIGINT -Tree -ForceAfter 5
    #>
    [CmdletBinding(SupportsShouldProcess = $true)]
    [OutputType('WindowsKill.Result', 'WindowsKill.TreeResult')]
    param(
        [Parameter(Mandatory = $true, Position = 0, ValueFromPipeline = $true, ValueFromPipelineByPropertyName = $true)]
        [int[]]$Id,
        [Parameter(Position = 1)]
        [ValidateSet('SIGINT', 'SIGBREAK', 'SIGCLOSE', 'SIGSHUTDOWN', 'SIGTERM', 'SIGKILL')]
        [string]$Signal = 'SIGTERM',
        [switch]$Tree,
        [switch]$ChildrenOnly,
        [switch]$EndBatchPrompt,
        [ValidateRange(0, 3600)]
        [double]$Wait = -1,
        [ValidateRange(0.001, 3600)]
        [double]$ForceAfter = -1,
        [switch]$AllowConsoleWide,
        [switch]$AllowEndSession,
        [switch]$AllowThreadQuit,
        [switch]$BreakIfCtrlCIgnored,
        [switch]$CtrlCExitCode,
        [switch]$CloseEndsProcess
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
        if ($ChildrenOnly) { $options.Add('--children') }
        if ($EndBatchPrompt) { $options.Add('--end-batch-prompt') }
        if ($AllowConsoleWide) { $options.Add('--allow-console-wide') }
        if ($AllowEndSession) { $options.Add('--allow-end-session') }
        if ($AllowThreadQuit) { $options.Add('--allow-thread-quit') }
        if ($BreakIfCtrlCIgnored) { $options.Add('--break-if-ignored') }
        if ($CtrlCExitCode) { $options.Add('--ctrl-c-exit-code') }
        $action = "send $Signal"
        if ($BreakIfCtrlCIgnored -and $Signal -eq 'SIGINT') {
            $action += ' (SIGBREAK instead if it ignores Ctrl+C; one without a Ctrl+Break handler ends without cleanup)'
        }
        if ($EndBatchPrompt -and ($Tree -or $ChildrenOnly) -and $Signal -in 'SIGINT', 'SIGBREAK') {
            $action += ', and end a cmd.exe left at "Terminate batch job (Y/N)?"'
        }
        if ($CloseEndsProcess) { $options.Add('--close-ends-process') }
        # Whole milliseconds, a positive time never 0, as the other packages round.
        if ($PSBoundParameters.ContainsKey('Wait')) { $options.Add("--wait=$([math]::Ceiling($Wait * 1000))") }
        if ($PSBoundParameters.ContainsKey('ForceAfter')) { $options.Add("--force-after=$([math]::Ceiling($ForceAfter * 1000))") }
    }
    process {
        foreach ($processId in $Id) {
            if (-not $PSCmdlet.ShouldProcess("process $processId", $action)) { continue }
            $info = [System.Diagnostics.ProcessStartInfo]::new($script:Exe)
            $info.Arguments = (@($options) + "$processId") -join ' ' # only fixed words and numbers
            $info.UseShellExecute = $false
            $info.RedirectStandardOutput = $true
            $info.RedirectStandardError = $true
            # Shares this console, so Ctrl+C here ends a long wait too (nothing is forced after it).
            $run = [System.Diagnostics.Process]::Start($info)
            try {
                $stderr = $run.StandardError.ReadToEndAsync()
                $stdoutTask = $run.StandardOutput.ReadToEndAsync()
                # Short waits, not one long call: a stop takes effect between statements, so finally runs at once.
                while (-not $run.WaitForExit(100)) { }
                $run.WaitForExit() # and the output read to its end
                $stdout = $stdoutTask.Result
                $code = $run.ExitCode
            } finally {
                # The command stopped some other way (a host's stop button, a job stopped): end the wait, and with
                # it -ForceAfter, as Ctrl+C would.
                if (-not $run.HasExited) { try { $run.Kill() } catch { } }
                $run.Dispose()
            }
            $result = $null
            if ($stdout.Trim()) {
                $json = $stdout | ConvertFrom-Json
                $result = ConvertTo-Result $json $(if ($Tree -or $ChildrenOnly) { 'WindowsKill.TreeResult' } else { 'WindowsKill.Result' })
            }
            # Before the exit code: one that ignores Ctrl+C often outlasts -Wait, and the timeout alone wouldn't say why.
            if ($result) {
                $ignored = if ($result.PSObject.Properties['Processes']) { @($result.Processes | Where-Object CtrlCIgnored) } else { @($result | Where-Object CtrlCIgnored) }
                foreach ($r in $ignored | Where-Object { -not $_.SentBreak }) {
                    Write-Warning "process $($r.Pid) ignores Ctrl+C (started in a new process group, or it turned Ctrl+C off), so nothing happens. -Signal SIGBREAK or -BreakIfCtrlCIgnored reaches it."
                }
            }
            if ($code -eq 0) {
                $result
                continue
            }
            $message = $script:ExitMessages[$code]
            if (-not $message) { $message = "exit code $code" }
            if ($result -and $result.PSObject.Properties['Reason'] -and $result.Reason) { $message += " ($($result.Reason))" }
            $detail = $stderr.Result.Trim()
            if ($detail) { $message += ": $detail" }
            $category = switch ($code) {
                { $_ -in 1, 2 } { 'InvalidArgument' } 3 { 'ObjectNotFound' } 4 { 'PermissionDenied' }
                8 { 'OperationTimeout' } default { 'NotSpecified' }
            }
            $record = [System.Management.Automation.ErrorRecord]::new(
                [System.ComponentModel.Win32Exception]::new("windows-kill: process ${processId}: $message"),
                "WindowsKill.Exit$code", [System.Management.Automation.ErrorCategory]::$category, $result)
            $PSCmdlet.WriteError($record)
        }
    }
}

Export-ModuleMember -Function Send-ProcessSignal
