<#
Times taskkill, Stop-Process and windows-kill ending processes this script starts itself, for docs/comparison.md.

Usage (Windows, in a desktop session): scripts/bench/taskkill.ps1 -WindowsKill path\to\windows-kill.exe [-Runs 20]

Each run starts a fresh target (one process, or a tree), opens a handle to every process in it, then times from the
call to the moment every one of those handles is signaled (the whole target gone). A call counts as failed when the
tool exits with a nonzero code or the target is still there after the timeout, and as stuck when the tool itself
hasn't exited by then. Every target process is then ended, whatever happened.

The targets are one small C# program, compiled here with the .NET Framework's csc.exe (every Windows has it), as a
console program (in a console of its own) or as a window program; a tree's processes start their children
themselves, so Windows records the parent of each. Every target ends by itself after two minutes.

Safety: only these targets are signaled. Each PID comes from a ready file the target writes in this script's own
folder, and its handle is used only if the process runs this script's target exe, so the runner's shell, its
parents and system processes can't be reached. Nothing is looked up by name.
#>
param(
    [Parameter(Mandatory)][string]$WindowsKill,
    [int]$Runs = 20,
    [int]$TimeoutMs = 10000,
    [string]$Out = (Join-Path (Split-Path -Parent (Split-Path -Parent $PSScriptRoot)) 'out\bench')
)

$ErrorActionPreference = 'Stop'
$WindowsKill = (Resolve-Path $WindowsKill).Path
$taskkill = Join-Path $env:SystemRoot 'System32\taskkill.exe'
New-Item -ItemType Directory -Force -Path $Out | Out-Null

$source = @'
using System;
using System.Diagnostics;
using System.IO;
using System.Threading;
using System.Windows.Forms;

static class Target {
    // Args: <ready dir> <fanout> <depth> <console|window>. Starts <fanout> children one level down, waits for their
    // ready files, then writes its own (its PID as the name) and waits to be ended; exits 3 after two minutes.
    [STAThread]
    static int Main(string[] args) {
        string dir = args[0];
        int fanout = int.Parse(args[1]), depth = int.Parse(args[2]);
        var children = new Process[depth > 0 ? fanout : 0];
        for (int i = 0; i < children.Length; i++) {
            var start = new ProcessStartInfo(Process.GetCurrentProcess().MainModule.FileName,
                "\"" + dir + "\" " + fanout + " " + (depth - 1) + " " + args[3]);
            start.UseShellExecute = false;
            children[i] = Process.Start(start);
        }
        foreach (var child in children) {
            while (!File.Exists(Path.Combine(dir, child.Id.ToString())) && !child.HasExited) Thread.Sleep(5);
        }
        File.WriteAllText(Path.Combine(dir, Process.GetCurrentProcess().Id.ToString()), "");
        if (args[3] == "console") {
            Thread.Sleep(120000);
            return 3;
        }
        var form = new Form { Text = "wk-bench target", WindowState = FormWindowState.Minimized };
        var timer = new System.Windows.Forms.Timer { Interval = 120000 };
        timer.Tick += delegate { Environment.Exit(3); };
        timer.Start();
        Application.Run(form);
        return 0;
    }
}
'@
$csc = Join-Path $env:SystemRoot 'Microsoft.NET\Framework64\v4.0.30319\csc.exe'
$sourceFile = Join-Path $Out 'target.cs'
Set-Content -Path $sourceFile -Value $source
$exe = @{}
foreach ($kind in 'console', 'window') {
    $exe[$kind] = Join-Path $Out "wk-bench-$kind.exe"
    $targetKind = if ($kind -eq 'console') { 'exe' } else { 'winexe' }
    & $csc -nologo -optimize "-target:$targetKind" "-out:$($exe[$kind])" -r:System.Windows.Forms.dll $sourceFile
    if ($LASTEXITCODE -ne 0) { throw "csc failed for the $kind target" }
}

# A WaitHandle on a process's own handle, for WaitAny.
function Get-WaitHandle([System.Diagnostics.Process]$Process) {
    $wait = New-Object System.Threading.ManualResetEvent $false
    $wait.SafeWaitHandle = New-Object Microsoft.Win32.SafeHandles.SafeWaitHandle $Process.Handle, $false
    $wait
}

# Starts a target and returns the Process objects of all its processes, each with its handle open.
function Start-Target([string]$Kind, [int]$Fanout, [int]$Depth) {
    $ready = Join-Path $Out ("ready-" + [guid]::NewGuid())
    New-Item -ItemType Directory -Path $ready | Out-Null
    $expected = 0
    for ($i = 0; $i -le $Depth; $i++) { $expected += [math]::Pow($Fanout, $i) }
    # A console target gets a console of its own (shell execute, or CREATE_NO_WINDOW), never this script's.
    $mode = if ($Kind -eq 'window') { 'window' } else { 'console' }
    if ($Kind -eq 'hidden') {
        # A console with no window (CREATE_NO_WINDOW), as programs usually start a child: its own, not this script's.
        $start = New-Object System.Diagnostics.ProcessStartInfo $exe[$mode], "`"$ready`" $Fanout $Depth $mode"
        $start.UseShellExecute = $false
        $start.CreateNoWindow = $true
        $root = [System.Diagnostics.Process]::Start($start)
    } else {
        $root = Start-Process -FilePath $exe[$mode] -ArgumentList "`"$ready`"", $Fanout, $Depth, $mode -PassThru -WindowStyle Minimized
    }
    $deadline = [DateTime]::UtcNow.AddSeconds(60)
    while (@(Get-ChildItem $ready).Count -lt $expected) {
        if ([DateTime]::UtcNow -gt $deadline -or $root.HasExited) { throw "the $Kind target didn't get ready" }
        Start-Sleep -Milliseconds 10
    }
    $processes = foreach ($file in Get-ChildItem $ready) {
        $p = [System.Diagnostics.Process]::GetProcessById([int]$file.Name)
        $null = $p.Handle # opened now: from here on this object is that process, even if the PID is reused
        if ($p.MainModule.FileName -ne $exe[$mode]) { throw "PID $($file.Name) isn't a benchmark target" }
        $p
    }
    Remove-Item -Recurse $ready
    [pscustomobject]@{ Root = $root.Id; Processes = @($processes); Waits = @($processes | ForEach-Object { Get-WaitHandle $_ }) }
}

# The methods, each a tool's arguments ({0} is the root PID) or a script block. Graceful for windows-kill is
# -SIGINT (Ctrl+C) for a console target and -SIGTERM (WM_CLOSE) for a window target.
function Get-Method([string]$Kind) {
    $graceful = if ($Kind -eq 'window') { '-SIGTERM' } else { '-SIGINT' }
    [ordered]@{
        'taskkill /PID'                   = @($taskkill, '/PID {0}')
        'taskkill /PID /T'                = @($taskkill, '/PID {0} /T')
        'taskkill /PID /F'                = @($taskkill, '/PID {0} /F')
        'taskkill /PID /T /F'             = @($taskkill, '/PID {0} /T /F')
        'Stop-Process'                    = { param($id) Stop-Process -Id $id }
        "windows-kill $graceful"          = @($WindowsKill, "$graceful {0}")
        'windows-kill -SIGKILL'           = @($WindowsKill, '--allow-terminate -SIGKILL {0}')
        "windows-kill --tree $graceful"   = @($WindowsKill, "--tree $graceful {0}")
        'windows-kill --tree -SIGKILL'    = @($WindowsKill, '--tree --allow-terminate -SIGKILL {0}')
    }
}

# One timed call. Returns the time in ms (or $null) and the outcome: ok, failed or stuck.
function Measure-Call($Method, $Target) {
    $watch = [System.Diagnostics.Stopwatch]::StartNew()
    $tool = $null
    $output = @()
    $code = 0
    if ($Method -is [scriptblock]) {
        try { & $Method $Target.Root } catch { $code = 1 }
    } else {
        $start = New-Object System.Diagnostics.ProcessStartInfo $Method[0], ($Method[1] -f $Target.Root)
        $start.UseShellExecute = $false
        $start.CreateNoWindow = $true
        $start.RedirectStandardOutput = $true
        $start.RedirectStandardError = $true
        $tool = [System.Diagnostics.Process]::Start($start)
        $output = $tool.StandardOutput.ReadToEndAsync(), $tool.StandardError.ReadToEndAsync() # drained as it runs
    }
    # Waits for every target process and the tool at once. After a tool reports failure the target gets one more
    # second, not the whole timeout.
    $waits = New-Object 'System.Collections.Generic.List[System.Threading.WaitHandle]'
    $waits.AddRange([System.Threading.WaitHandle[]]$Target.Waits)
    $toolWait = if ($null -ne $tool) { Get-WaitHandle $tool }
    $limit = if ($code -ne 0) { $watch.ElapsedMilliseconds + 1000 } else { $TimeoutMs }
    while ($waits.Count -gt 0) {
        $left = $limit - $watch.ElapsedMilliseconds
        if ($left -le 0) { break }
        $all = [System.Threading.WaitHandle[]](@($waits) + @($toolWait | Where-Object { $_ }))
        $i = [System.Threading.WaitHandle]::WaitAny($all, [int]$left)
        if ($i -eq [System.Threading.WaitHandle]::WaitTimeout) { break }
        if ($i -lt $waits.Count) {
            $waits.RemoveAt($i)
        } else {
            $toolWait = $null
            if ($tool.ExitCode -ne 0) { $code = $tool.ExitCode; $limit = $watch.ElapsedMilliseconds + 1000 }
        }
    }
    $ms = $watch.Elapsed.TotalMilliseconds
    $outcome = 'ok'
    if ($null -ne $tool) {
        if (-not $tool.WaitForExit([int][math]::Max(0, $TimeoutMs - $watch.ElapsedMilliseconds))) {
            $outcome = 'stuck'
            try { $tool.Kill() } catch {} # the tool this script started; it may have exited meanwhile
        } elseif ($tool.ExitCode -ne 0) { $code = $tool.ExitCode }
    }
    if ($outcome -eq 'ok' -and ($code -ne 0 -or $waits.Count -gt 0)) { $outcome = 'failed' }
    foreach ($p in $Target.Processes) {
        try { if (-not $p.HasExited) { $p.Kill() } } catch {} # cleanup: it may exit between the check and Kill()
        $null = $p.WaitForExit(5000)
    }
    # What the tool printed, on one line, for a call that wasn't ok.
    $message = if ($outcome -eq 'failed') { (($output | ForEach-Object { $_.Result }) -join ' ' -replace '\s+', ' ').Trim() }
    [pscustomobject]@{ Ms = if ($outcome -eq 'ok') { $ms } else { $null }; Outcome = $outcome; Code = $code; Message = $message }
}

$scenarios = @(
    @{ Name = 'console, 1 process'; Kind = 'console'; Fanout = 0; Depth = 0; Tree = $false },
    @{ Name = 'console without a window, 1 process'; Kind = 'hidden'; Fanout = 0; Depth = 0; Tree = $false },
    @{ Name = 'window, 1 process'; Kind = 'window'; Fanout = 0; Depth = 0; Tree = $false },
    @{ Name = 'console tree, 4 processes'; Kind = 'console'; Fanout = 3; Depth = 1; Tree = $true },
    @{ Name = 'console tree, 13 processes'; Kind = 'console'; Fanout = 3; Depth = 2; Tree = $true },
    @{ Name = 'console tree, 31 processes'; Kind = 'console'; Fanout = 5; Depth = 2; Tree = $true },
    @{ Name = 'console tree without a window, 13 processes'; Kind = 'hidden'; Fanout = 3; Depth = 2; Tree = $true },
    @{ Name = 'window tree, 13 processes'; Kind = 'window'; Fanout = 3; Depth = 2; Tree = $true }
)

$results = New-Object System.Collections.Generic.List[object]
for ($run = 1; $run -le $Runs; $run++) {
    foreach ($s in $scenarios) {
        $methods = Get-Method $s.Kind
        # On a tree only the tree methods: the others leave the children, by design.
        $names = @($methods.Keys | Where-Object { -not $s.Tree -or $_ -match '/T|--tree' })
        if ($run % 2 -eq 0) { [array]::Reverse($names) } # alternate the order, so drift doesn't favor one
        foreach ($name in $names) {
            $target = Start-Target $s.Kind $s.Fanout $s.Depth
            Start-Sleep -Milliseconds 200 # let the starts settle
            $r = Measure-Call $methods[$name] $target
            $results.Add([pscustomobject]@{ Scenario = $s.Name; Method = $name; Run = $run; Ms = $r.Ms; Outcome = $r.Outcome; Code = $r.Code; Message = $r.Message })
        }
    }
    Write-Information "run $run of $Runs done" -InformationAction Continue
}
$results | Export-Csv -NoTypeInformation -Path (Join-Path $Out 'results.csv')

function Get-Median([double[]]$Sorted) {
    ($Sorted[[math]::Floor(($Sorted.Count - 1) / 2)] + $Sorted[[math]::Ceiling(($Sorted.Count - 1) / 2)]) / 2
}
$reg = { param($key, $name) [Microsoft.Win32.Registry]::GetValue("HKEY_LOCAL_MACHINE\$key", $name, '') }
$cpu = (& $reg 'HARDWARE\DESCRIPTION\System\CentralProcessor\0' 'ProcessorNameString').Trim()
$os = 'ProductName', 'CurrentBuild', 'UBR' | ForEach-Object { & $reg 'SOFTWARE\Microsoft\Windows NT\CurrentVersion' $_ }
''
"Machine: $($os[0]) build $($os[1]).$($os[2]), image $env:ImageOS $env:ImageVersion, $cpu, $([Environment]::ProcessorCount) logical CPUs"
"taskkill.exe $((Get-Item $taskkill).VersionInfo.ProductVersion); windows-kill $(& $WindowsKill --version); PowerShell $($PSVersionTable.PSVersion)"
"$Runs runs each, timeout $TimeoutMs ms. Times in ms from the call to the whole target gone."
''
'| Target | Method | Median | Min | Max | OK | Failed | Stuck |'
'|---|---|--:|--:|--:|--:|--:|--:|'
foreach ($g in $results | Group-Object Scenario, Method) {
    $first = $g.Group[0]
    $times = [double[]]@($g.Group | Where-Object Outcome -EQ 'ok' | ForEach-Object Ms | Sort-Object)
    $count = { param($o) @($g.Group | Where-Object Outcome -EQ $o).Count }
    $stats = if ($times.Count) { '{0:N0} | {1:N0} | {2:N0}' -f (Get-Median $times), $times[0], $times[-1] } else { '- | - | -' }
    "| $($first.Scenario) | ``$($first.Method)`` | $stats | $(& $count 'ok') | $(& $count 'failed') | $(& $count 'stuck') |"
}
$codes = $results | Where-Object Outcome -NE 'ok' | Group-Object Scenario, Method, Code, Message | ForEach-Object { "$($_.Name): $($_.Count)" }
if ($codes) { ''; 'Not ok (target, method, exit code, output: count):'; $codes }
