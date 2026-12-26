<#
What windows-kill does with a target that may be opened by PID with query access but not SYNCHRONIZE, next to one
left as Windows made it (open), one that grants only PROCESS_QUERY_LIMITED_INFORMATION (query) and one that grants all
but PROCESS_TERMINATE (noterm). Each target is wk_sync_target.exe, which sets its own DACL and logs the console events
it gets. Records; asserts nothing about windows-kill. Windows only, in a desktop session.

  powershell -ExecutionPolicy Bypass -File sync_experiment.ps1 <windows-kill.exe> <wk_sync_target.exe>[,<another>]
             [-Out <results file>]

For each target program (an x86 build too, say), each DACL and each call (a plain -SIGINT, --wait, --force-after,
--tree, --tree --wait, -0, --explain), with and without --json: starts a fresh target, runs windows-kill on its PID,
and prints one line: the exit code, the output, the events the target logged and whether it ended. Then the same
--tree calls with an open root and a nosync child. When this process has SeDebugPrivilege (elevated), which the CLI
turns on and which opens any process, it takes the privilege away from itself and runs all again: that is an elevated
caller that doesn't turn it on, as every package is.

It signals only the targets it starts, by the PID that CreateProcess gave it. Each target starts in a console and a
job object of its own; closing the job ends it and its child when its case is over, or when this script ends.
Exit code: how many targets didn't get ready, or didn't get the DACL they were meant to (0: the results are usable).
#>
param([Parameter(Mandatory)] [string] $Cli, [Parameter(Mandatory)] [string[]] $Target, [string] $Out)

$ErrorActionPreference = 'Stop'

Add-Type -TypeDefinition @'
using System;
using System.ComponentModel;
using System.Runtime.InteropServices;
using System.Text;

// A process in a console of its own and in a job object that ends it, and what it starts, once closed.
public sealed class SyncTarget : IDisposable {
    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    struct Startup {
        public int Size; public string Reserved, Desktop, Title;
        public int X, Y, Width, Height, Columns, Rows, Fill, Flags; public short Show, Reserved2;
        public IntPtr Reserved3, In, Out, Err;
    }
    [StructLayout(LayoutKind.Sequential)]
    struct Info { public IntPtr Process, Thread; public int Id, ThreadId; }
    [StructLayout(LayoutKind.Sequential, Pack = 4)] // TOKEN_PRIVILEGES with one entry: the LUID right after the count
    struct Privilege { public int Count; public long Luid; public int Attributes; }

    [DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    static extern bool CreateProcessW(string app, StringBuilder command, IntPtr a, IntPtr b, bool inherit, int flags,
        IntPtr environment, string folder, ref Startup startup, out Info info);
    [DllImport("kernel32.dll", SetLastError = true)] static extern IntPtr CreateJobObjectW(IntPtr a, IntPtr name);
    [DllImport("kernel32.dll", SetLastError = true)]
    static extern bool SetInformationJobObject(IntPtr job, int kind, byte[] data, int size);
    [DllImport("kernel32.dll", SetLastError = true)] static extern bool AssignProcessToJobObject(IntPtr job, IntPtr process);
    [DllImport("kernel32.dll", SetLastError = true)] static extern bool TerminateProcess(IntPtr process, uint code);
    [DllImport("kernel32.dll", SetLastError = true)] static extern int ResumeThread(IntPtr thread);
    [DllImport("kernel32.dll", SetLastError = true)] static extern bool GetExitCodeProcess(IntPtr process, out uint code);
    [DllImport("kernel32.dll")] static extern int WaitForSingleObject(IntPtr handle, int ms);
    [DllImport("kernel32.dll")] static extern bool CloseHandle(IntPtr handle);
    [DllImport("kernel32.dll")] static extern IntPtr GetCurrentProcess();
    [DllImport("advapi32.dll", SetLastError = true)] static extern bool OpenProcessToken(IntPtr process, int access, out IntPtr token);
    [DllImport("advapi32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    static extern bool LookupPrivilegeValueW(string system, string name, out long luid);
    [DllImport("advapi32.dll", SetLastError = true)]
    static extern bool AdjustTokenPrivileges(IntPtr token, bool none, ref Privilege state, int size, IntPtr a, IntPtr b);

    IntPtr job, process;
    public int Id { get; private set; }

    static void Check(bool ok) { if (!ok) throw new Win32Exception(); }

    // Takes SeDebugPrivilege away from this process for good (SE_PRIVILEGE_REMOVED); what it starts then has it no
    // more. False if it didn't have it.
    public static bool RemoveDebugPrivilege() {
        IntPtr token;
        Check(OpenProcessToken(GetCurrentProcess(), 0x20, out token)); // TOKEN_ADJUST_PRIVILEGES
        try {
            var p = new Privilege { Count = 1, Attributes = 4 };
            Check(LookupPrivilegeValueW(null, "SeDebugPrivilege", out p.Luid));
            Check(AdjustTokenPrivileges(token, false, ref p, 0, IntPtr.Zero, IntPtr.Zero));
            return Marshal.GetLastWin32Error() == 0; // 1300, ERROR_NOT_ALL_ASSIGNED: not in the token
        } finally {
            CloseHandle(token);
        }
    }

    public SyncTarget(string command) {
        job = CreateJobObjectW(IntPtr.Zero, IntPtr.Zero);
        Check(job != IntPtr.Zero);
        try {
            var limits = new byte[IntPtr.Size == 8 ? 144 : 112]; // JOBOBJECT_EXTENDED_LIMIT_INFORMATION
            BitConverter.GetBytes(0x2000).CopyTo(limits, 16); // JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE
            Check(SetInformationJobObject(job, 9, limits, limits.Length));
            var startup = new Startup();
            startup.Size = Marshal.SizeOf(startup);
            startup.Flags = 1; // STARTF_USESHOWWINDOW
            startup.Show = 4; // SW_SHOWNOACTIVATE
            Info info;
            // CREATE_NEW_CONSOLE, CREATE_SUSPENDED: it runs once it's in the job.
            Check(CreateProcessW(null, new StringBuilder(command), IntPtr.Zero, IntPtr.Zero, false, 0x10 | 4,
                IntPtr.Zero, null, ref startup, out info));
            process = info.Process;
            Id = info.Id;
            try {
                Check(AssignProcessToJobObject(job, process));
                Check(ResumeThread(info.Thread) != -1);
            } catch {
                TerminateProcess(process, 1); // still suspended, perhaps outside the job
                throw;
            } finally {
                CloseHandle(info.Thread);
            }
        } catch {
            Dispose();
            throw;
        }
    }

    public bool Exited { get { return WaitForSingleObject(process, 0) == 0; } }
    public uint ExitCode { get { uint code; Check(GetExitCodeProcess(process, out code)); return code; } }

    public void Dispose() {
        if (job != IntPtr.Zero) CloseHandle(job);
        if (process != IntPtr.Zero) CloseHandle(process);
        job = process = IntPtr.Zero;
    }
}
'@

$Cli = (Resolve-Path $Cli).Path
$Target = @($Target -split ',' | ForEach-Object { (Resolve-Path $_).Path }) # -File passes a,b as one string
$scratch = Join-Path ([IO.Path]::GetTempPath()) "wk-sync-$PID"
New-Item -ItemType Directory -Force $scratch | Out-Null
$calls = [ordered]@{
    'send' = '-SIGINT'; 'wait' = '-SIGINT --wait=3000'; 'force-after' = '-SIGINT --force-after=1000'
    'tree' = '-SIGINT --tree'; 'tree-wait' = '-SIGINT --tree --wait=3000'; 'exists' = '-0'; 'explain' = '--explain -SIGINT'
}
$script:n = 0
$script:bad = 0

# A log's lines, but for the ready line ("" if none).
function Get-TargetEvent([string]$file) {
    (@(Get-Content $file -ErrorAction SilentlyContinue) | Where-Object { $_ -notlike 'ready *' }) -join ', '
}

# One fresh target, one windows-kill call on its PID; returns the result line.
function Invoke-Case([string]$exe, [string]$dacl, [string]$child, [string]$call, [bool]$json) {
    $script:n++
    $log = Join-Path $scratch ('{0:D3}.txt' -f $script:n)
    $mode = if ($call -eq 'force-after') { 'stay' } else { 'exit' } # force-after: one that stays, to be forced
    $command = "`"$exe`" $dacl $mode `"$log`""
    if ($child) { $command += " $child" }
    $arguments = $calls[$call] + $(if ($json) { ' --json' } else { '' })
    $name = '{0,-6} {1,-20} {2}' -f $(if ($child) { "$dacl+" } else { $dacl }), $call, $arguments.Trim()
    $t = New-Object SyncTarget $command
    try {
        $clock = [Diagnostics.Stopwatch]::StartNew()
        do {
            Start-Sleep -Milliseconds 50
            $ready = @(Get-Content $log -ErrorAction SilentlyContinue) | Where-Object { $_ -like 'ready *' } | Select-Object -First 1
        } until ($ready -or $t.Exited -or $clock.Elapsed.TotalSeconds -gt 15)
        if (-not $ready -or $ready -notmatch 'check=ok') {
            $script:bad++
            return "$name | target not ready or its DACL not as meant: $(@(Get-Content $log -ErrorAction SilentlyContinue) -join '; ')"
        }
        $self = $ready -replace '^.*self: ', ''
        $info = New-Object Diagnostics.ProcessStartInfo $Cli, "$arguments $($t.Id)"
        $info.UseShellExecute = $false
        $info.CreateNoWindow = $true
        $info.RedirectStandardOutput = $true
        $info.RedirectStandardError = $true
        $p = [Diagnostics.Process]::Start($info)
        $stdout = $p.StandardOutput.ReadToEndAsync()
        $stderr = $p.StandardError.ReadToEndAsync()
        if (-not $p.WaitForExit(30000)) { $p.Kill() } # windows-kill, which this script started
        $p.WaitForExit()
        Start-Sleep -Milliseconds 500 # for the target's handler to log, and Windows to end it
        $output = ($stdout.Result + ' ' + $stderr.Result).Trim() -replace '\s+', ' '
        $state = if ($t.Exited) { 'ended 0x{0:X8}' -f $t.ExitCode } else { 'running' }
        $line = "$name | exit $($p.ExitCode) | $output | target: $state, got: $(Get-TargetEvent $log)"
        if ($child) { $line += " | child got: $(Get-TargetEvent "$log.child")" }
        "$line | target self-open: $self"
    } finally {
        $t.Dispose()
    }
}

function Invoke-Pass([string]$pass) {
    foreach ($exe in $Target) {
        "== $pass, target $(Split-Path -Leaf $exe)"
        foreach ($dacl in 'open', 'nosync', 'query', 'noterm') {
            foreach ($call in $calls.Keys) { foreach ($json in $false, $true) { Invoke-Case $exe $dacl '' $call $json } }
        }
        foreach ($call in 'tree', 'tree-wait') { foreach ($json in $false, $true) { Invoke-Case $exe 'open' 'nosync' $call $json } }
    }
}

$windows = Get-ItemProperty 'HKLM:\SOFTWARE\Microsoft\Windows NT\CurrentVersion'
$elevated = (New-Object Security.Principal.WindowsPrincipal ([Security.Principal.WindowsIdentity]::GetCurrent())).IsInRole(
    [Security.Principal.WindowsBuiltInRole]::Administrator)
$results = New-Object System.Collections.Generic.List[string]
function Add-Result { process { $results.Add($_); $_ } }
try {
    "Windows $($windows.EditionID) $($windows.DisplayVersion), build $($windows.CurrentBuild).$($windows.UBR)" | Add-Result
    "windows-kill: $((& $Cli --version) | Select-Object -First 1)" | Add-Result
    "caller: elevated=$elevated, SeDebugPrivilege=$([bool](whoami /priv | Select-String 'SeDebugPrivilege'))" | Add-Result
    'each line: dacl call arguments | exit code | output | the target at the end and the events it logged | what it may open of itself' |
        Add-Result
    Invoke-Pass 'as started' | Add-Result
    if ([SyncTarget]::RemoveDebugPrivilege()) { Invoke-Pass 'SeDebugPrivilege removed' | Add-Result }
    "DONE: $script:n cases, $script:bad without a usable target" | Add-Result
} finally {
    if ($Out) { $results | Set-Content $Out }
    Remove-Item -Recurse -Force $scratch -ErrorAction SilentlyContinue
}
exit $script:bad
