<#
Sends each signal to each probe in this folder, and runs every recipe of docs/recipes.md that can run here.
Windows only, in a logged-on user's desktop session. See README.md in this folder.

  powershell -ExecutionPolicy Bypass -File run.ps1 [-Runtimes C:\runtimes] [-Only <regex on the case names>]

It signals only processes that it started, by the PID that CreateProcess gave it, while it holds their handle.
Each one starts in a job object, which ends it and all that it started when its case is over, or when this script
ends, however it ends. Writes results.txt here, and each case's own log in logs\.
#>
param([string]$Runtimes = 'C:\runtimes', [string]$Only = '.')

$ErrorActionPreference = 'Stop'
$here = $PSScriptRoot
$logs = Join-Path $here 'logs'
$results = Join-Path $here 'results.txt'
$wk = Join-Path $here 'windows-kill.exe'
$atOnce = 12

Add-Type -TypeDefinition @'
using System;
using System.ComponentModel;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;

// A process in a console of its own and in a job object of its own.
public sealed class Target : IDisposable {
    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    struct Startup {
        public int Size; public string Reserved, Desktop, Title;
        public int X, Y, Width, Height, Columns, Rows, Fill, Flags; public short Show, Reserved2;
        public IntPtr Reserved3, In, Out, Err;
    }
    [StructLayout(LayoutKind.Sequential)]
    struct Info { public IntPtr Process, Thread; public int Id, ThreadId; }

    [DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    static extern bool CreateProcessW(string app, StringBuilder command, IntPtr a, IntPtr b, bool inherit, int flags,
        IntPtr environment, string folder, ref Startup startup, out Info info);
    [DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    static extern IntPtr CreateJobObjectW(IntPtr a, string name);
    [DllImport("kernel32.dll", SetLastError = true)]
    static extern bool SetInformationJobObject(IntPtr job, int kind, byte[] data, int size);
    [DllImport("kernel32.dll", SetLastError = true)]
    static extern bool QueryInformationJobObject(IntPtr job, int kind, byte[] data, int size, IntPtr needed);
    [DllImport("kernel32.dll", SetLastError = true)] static extern bool AssignProcessToJobObject(IntPtr job, IntPtr process);
    [DllImport("kernel32.dll", SetLastError = true)] static extern bool TerminateProcess(IntPtr process, uint code);
    [DllImport("kernel32.dll", SetLastError = true)] static extern int ResumeThread(IntPtr thread);
    [DllImport("kernel32.dll", SetLastError = true)] static extern bool GetExitCodeProcess(IntPtr process, out uint code);
    [DllImport("kernel32.dll")] static extern int WaitForSingleObject(IntPtr handle, int ms);
    [DllImport("kernel32.dll")] static extern bool CloseHandle(IntPtr handle);
    [DllImport("kernel32.dll", SetLastError = true)] static extern bool SetConsoleCtrlHandler(IntPtr handler, bool add);
    [DllImport("kernel32.dll", SetLastError = true)] static extern bool SetHandleInformation(IntPtr handle, int mask, int flags);

    IntPtr job, process;
    public int Id { get; private set; }

    // Children inherit "ignore Ctrl+C": turn it off here before any is started.
    public static void ClearCtrlCIgnore() { Check(SetConsoleCtrlHandler(IntPtr.Zero, false)); }

    static void Check(bool ok) { if (!ok) throw new Win32Exception(); }

    public Target(string command, string folder, int console) : this(command, folder, console, null) { }

    // console: CREATE_NEW_CONSOLE (0x10), CREATE_NO_WINDOW (0x8000000), DETACHED_PROCESS (0x8), with any other flag.
    // output: a file that its stdout and stderr go to, appended, instead of its console; null or "" for none.
    public Target(string command, string folder, int console, string output) {
        job = CreateJobObjectW(IntPtr.Zero, null);
        Check(job != IntPtr.Zero);
        FileStream file = null;
        try {
            var limits = new byte[144]; // JOBOBJECT_EXTENDED_LIMIT_INFORMATION, 64-bit
            BitConverter.GetBytes(0x2000).CopyTo(limits, 16); // JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE
            Check(SetInformationJobObject(job, 9, limits, limits.Length));
            var startup = new Startup();
            startup.Size = Marshal.SizeOf(startup);
            startup.Flags = 1; // STARTF_USESHOWWINDOW
            startup.Show = 4; // SW_SHOWNOACTIVATE
            if (!string.IsNullOrEmpty(output)) {
                file = new FileStream(output, FileMode.Append, FileAccess.Write, FileShare.ReadWrite | FileShare.Delete);
                var handle = file.SafeFileHandle.DangerousGetHandle();
                Check(SetHandleInformation(handle, 1, 1)); // HANDLE_FLAG_INHERIT
                startup.Flags |= 0x100; // STARTF_USESTDHANDLES, with no stdin
                startup.Out = startup.Err = handle;
            }
            Info info;
            // CREATE_SUSPENDED: it runs once it's in the job. shortcut: with an output file it also inherits whatever
            // else this process has made inheritable; use PROC_THREAD_ATTRIBUTE_HANDLE_LIST if that ever matters.
            Check(CreateProcessW(null, new StringBuilder(command), IntPtr.Zero, IntPtr.Zero, file != null, console | 4,
                IntPtr.Zero, folder, ref startup, out info));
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
        } finally {
            if (file != null) file.Dispose(); // the target has its own handle
        }
    }

    public bool Exited { get { return WaitForSingleObject(process, 0) == 0; } }
    public uint ExitCode { get { uint code; Check(GetExitCodeProcess(process, out code)); return code; } }

    // How many of the job's processes run: the target and all that it started.
    public int Running {
        get {
            var data = new byte[48]; // JOBOBJECT_BASIC_ACCOUNTING_INFORMATION
            Check(QueryInformationJobObject(job, 1, data, data.Length, IntPtr.Zero));
            return BitConverter.ToInt32(data, 40); // ActiveProcesses
        }
    }

    public void Dispose() {
        if (job != IntPtr.Zero) CloseHandle(job);
        if (process != IntPtr.Zero) CloseHandle(process);
        job = process = IntPtr.Zero;
    }
}
'@

$python = "$Runtimes\python\python.exe"
$dotnet = "$Runtimes\dotnet\dotnet.exe"
$java = "$Runtimes\java\bin\java.exe"
$pwsh = "$Runtimes\pwsh\pwsh.exe"
$node = "$Runtimes\node\node.exe"
$electron = "$Runtimes\electron\electron.exe"
$ffmpeg = "$Runtimes\ffmpeg\bin\ffmpeg.exe"
$ps5 = "$env:SystemRoot\System32\WindowsPowerShell\v1.0\powershell.exe"
$pgsql = "$Runtimes\pgsql\bin"
$luanti = "$Runtimes\luanti\bin\luanti.exe"
$llama = "$Runtimes\llama"
$venv = "$Runtimes\venv\Scripts\python.exe" # made by hand from a full Python: the embeddable one has no venv
$scrcpy = "$Runtimes\scrcpy\scrcpy.exe" # with the Android parts: install-runtimes.ps1 -AcceptAndroidSdkLicense
$android = "$Runtimes\android"
$adb = "$android\platform-tools\adb.exe"
$emulatorExe = "$android\emulator\emulator.exe"
$admin = (New-Object Security.Principal.WindowsPrincipal ([Security.Principal.WindowsIdentity]::GetCurrent())).IsInRole(
    'Administrators')
$env:PATH = "$Runtimes\node;$env:PATH" # npm and npx, for this script and what it starts
$env:POWERSHELL_TELEMETRY_OPTOUT = '1'
$env:POWERSHELL_UPDATECHECK = 'Off'
$env:LUANTI_GAME_PATH = Join-Path $here 'luanti' # its test game
$env:ANDROID_SDK_ROOT = $android
$env:ANDROID_AVD_HOME = "$android\avd"
$env:ADB = $adb # for scrcpy: its own adb is another version, which would restart the server

# A native program's first line of output, for the versions.
function Get-FirstLine([string]$file, [string[]]$arguments) {
    try {
        $ErrorActionPreference = 'Continue' # java -version writes to stderr
        # As text: Windows PowerShell wraps a line from stderr in an error record.
        "$(& $file $arguments 2>&1 | Select-Object -First 1)".Trim()
    } catch { "not found ($file)" }
}

# Whether a server listens on the port, without connecting: a connection to a closed port takes Windows 2 seconds, which
# a ready check would take from the other cases.
function Test-Listening([int]$port) {
    [Net.NetworkInformation.IPGlobalProperties]::GetIPGlobalProperties().GetActiveTcpListeners().Port -contains $port
}

# Whether a video plays: ffmpeg reads all of it without an error.
function Test-Video([string]$file) {
    $ErrorActionPreference = 'Continue' # its errors go to stderr
    & $ffmpeg -v error -i $file -f null NUL 2>&1 | Out-Null
    $LASTEXITCODE -eq 0
}

# The windows-kill lines of a recipe's sh blocks, without the program's name and the <pid>.
$recipes = ([IO.File]::ReadAllText((Join-Path $here 'recipes.md')) -replace "`r", '') -split "`n## "
function Get-RecipeCommand([string]$heading, [int]$index = 0) {
    $section = @($recipes | Where-Object { $_.StartsWith($heading) })
    $found = if ($section.Count -eq 1) { [regex]::Matches($section[0], '(?m)^windows-kill (.+) <pid>$') }
    if (-not $found -or $found.Count -le $index) { throw "docs/recipes.md has no command $index under '$heading'" }
    $found[$index].Groups[1].Value
}

<#
A case: name; start (the command line); send (windows-kill's arguments, without the PID; none if the target does
the sending itself). Optional:
  want     a recipe's expected log, as a regex (the log's lines are joined with "; "). Without it, the case only
           records what happens
  exit     windows-kill's expected exit code, 0 by default
  stays    the target must still run at the end
  limit    how many seconds the target gets, after the send, to exit
  check    a script block, given the case's log path and the target: more to test, $true if it's fine
  ready    seconds to wait instead of for the .ready file, or a script block, given the case, that returns $true
           once the target is ready
  before   a script block, given the case's log path, run before the target starts
  output   the target's stdout and stderr go to <log>.stderr instead of its console
  apart    it starts only once no other case with apart runs, and, if it's a script block, once that returns $true
  console  the target's console flags for CreateProcess: 0x10 (a console of its own) by default
  childFolder  where recipe.mjs starts its child
  via      which relay.ps1 sends the signal, from another session: ssh, system or user
In start, <LOG> is the case's log path and <N> its number in three digits (n in the case).
#>
$cases = New-Object System.Collections.Generic.List[hashtable]

$probes = [ordered]@{
    'Python, no handlers'           = "`"$python`" probe.py default"
    'Python, signal.signal()'       = "`"$python`" probe.py handlers"
    '.NET 8, CancelKeyPress'        = "`"$dotnet`" net8.0\Probe.dll cancelkey"
    '.NET 8, PosixSignal'           = "`"$dotnet`" net8.0\Probe.dll posix"
    '.NET 8, Generic Host'          = "`"$dotnet`" net8.0\Probe.dll host"
    '.NET 10, CancelKeyPress'       = "`"$dotnet`" net10.0\Probe.dll cancelkey"
    '.NET 10, PosixSignal'          = "`"$dotnet`" net10.0\Probe.dll posix"
    '.NET 10, Generic Host'         = "`"$dotnet`" net10.0\Probe.dll host"
    'Go, no Notify'                 = "`"$here\probe-go.exe`" default"
    'Go, signal.Notify'             = "`"$here\probe-go.exe`" notify"
    'Java, shutdown hook'           = "`"$java`" -cp . Probe"
    'PowerShell 7'                  = "`"$pwsh`" -NoProfile -ExecutionPolicy Bypass -File probe7.ps1"
    'Windows PowerShell 5.1'        = "`"$ps5`" -NoProfile -ExecutionPolicy Bypass -File probe5.ps1"
    'Node.js, no handlers'          = "`"$node`" probe.cjs default"
    'Node.js, process.on()'         = "`"$node`" probe.cjs handlers"
    'Rust, no handlers'             = "`"$here\probe-rust.exe`" default"
    'Rust, tokio::signal::windows'  = "`"$here\probe-rust.exe`" tokio"
    'Rust, ctrlc'                   = "`"$here\probe-rust.exe`" ctrlc"
    'Electron, no signal handlers'  = "`"$electron`" probe.cjs default"
    'Electron, process.on()'        = "`"$electron`" probe.cjs handlers"
}
foreach ($probe in $probes.Keys) {
    foreach ($signal in '-SIGINT', '-SIGBREAK', '-SIGCLOSE', '-SIGTERM', '-SIGSHUTDOWN', '-SIGCLOSE --close-ends-process') {
        $cases.Add(@{ name = "$probe | $signal"; start = $probes[$probe]; send = "$signal --json"; limit = 20 })
    }
}

# A console program and a window in this session, signaled from here and, through relay.ps1, from session 0.
$senders = [ordered]@{ '' = 'here'; ssh = 'SSH'; system = 'a task as SYSTEM'; user = 'a task as the user' }
$targets = [ordered]@{
    'console program' = $probes['Node.js, process.on()'], '-SIGINT', '-SIGBREAK', '-SIGCLOSE', '-SIGTERM'
    'window'          = "`"$here\probe-windows.exe`" forms", '-SIGTERM', '-SIGTERM --allow-thread-quit',
    '-SIGKILL --allow-terminate'
}
foreach ($via in $senders.Keys) {
    foreach ($target in $targets.Keys) {
        $start, $signals = $targets[$target]
        foreach ($signal in $signals) {
            $name = "sender $($senders[$via]) | $target | $signal"
            $cases.Add(@{ name = $name; start = $start; send = "$signal --json"; limit = 20; via = $via })
        }
    }
}

function Add-Recipe([string]$name, [string]$start, [string]$send, [string]$want, [hashtable]$more = @{}) {
    $cases.Add(@{ name = "recipe: $name"; start = $start; send = $send; want = $want } + $more)
}

$send = Get-RecipeCommand 'Stop a PowerShell script'
Add-Recipe 'PowerShell script, 5.1' $probes['Windows PowerShell 5.1'] $send '^finally$'
Add-Recipe 'PowerShell script, 7' $probes['PowerShell 7'] $send '^clean; finally$'

# An encode in real time, so that it is still running when the signal comes. Ended by force, the same check has to
# fail: it shows that the check can tell.
$encode = "`"$ffmpeg`" -y -re -f lavfi -i testsrc=size=320x240:rate=30 -t 60 `"<LOG>.mp4`""
Add-Recipe 'ffmpeg' $encode (Get-RecipeCommand 'Stop a recording') '^$' @{
    ready = 5; check = { param($log) Test-Video "$log.mp4" }
}
Add-Recipe 'ffmpeg, ended by force instead' $encode '-SIGKILL --allow-terminate --wait=5000' '^$' @{
    ready = 5; check = { param($log) -not (Test-Video "$log.mp4") }
}

$send = Get-RecipeCommand 'Stop a server so it saves'
Add-Recipe 'server, Generic Host' $probes['.NET 10, Generic Host'] $send '^ApplicationStopping; ApplicationStopped'
Add-Recipe 'server that ignores Ctrl+C is ended' "`"$node`" server.js stubborn" $send '^SIGINT$' @{ limit = 70 }
Add-Recipe 'server that saves on a console close' "`"$node`" server.js close" '-SIGCLOSE --close-ends-process=60000' `
    '^SIGHUP; saved$' @{ limit = 70 }

$send = Get-RecipeCommand 'Close a desktop app'
Add-Recipe 'Electron window' $probes['Electron, no signal handlers'] $send `
    '^window close; window-all-closed; before-quit; exit event$'
Add-Recipe 'WinForms' "`"$here\probe-windows.exe`" forms" $send '^FormClosing TaskManagerClosing$'
Add-Recipe 'WPF' "`"$here\probe-windows.exe`" wpf" $send '^Closing$'
Add-Recipe 'window that refuses is ended' "`"$electron`" probe.cjs refuse" $send '^window close$'
# 6: refused, with nothing forced.
Add-Recipe 'tray app is refused' "`"$electron`" probe.cjs tray" $send '^$' @{ exit = 6; stays = $true; limit = 3 }
# Electron tells the window, then ends its process at once: nothing more is logged. One ended by force logs nothing.
Add-Recipe 'tray app, --allow-end-session' "`"$electron`" probe.cjs tray" "$send --allow-end-session" '^session-end$'

$npm = 'cmd.exe /d /c npm run -s' # as a shell starts npm: cmd.exe, node, cmd.exe, node
$recipe = "`"$node`" recipe.mjs recipes.md"
$heading = 'Stop a whole tree'
$send = Get-RecipeCommand $heading 1 # the one with --end-batch-prompt
Add-Recipe 'tree, npm run' "$npm save" (Get-RecipeCommand $heading) '^SIGINT; saved$'
Add-Recipe 'tree, a server without a handler' "$npm plain" $send '^$'
Add-Recipe 'tree, a server that ignores Ctrl+C is ended' "$npm stubborn" $send '^SIGINT$'
# The watcher gets the Ctrl+C too, and may end the server before it has saved.
Add-Recipe 'tree, node --watch' "$npm watch" $send '^SIGINT(; saved)?$'
Add-Recipe 'tree, in Node.js' "$recipe `"$heading`" $npm plain" '' 'recipe done'

$run = "$recipe `"Stop an MCP server`""
Add-Recipe 'MCP, a server that saves' "$run $npm save" '' '^SIGINT; .*saved.*recipe done$'
Add-Recipe 'MCP, a server without a handler' "$run $npm plain" '' 'recipe done'
Add-Recipe 'MCP, a server that ignores Ctrl+C' "$run $npm stubborn" '' '^SIGINT; .*recipe done'
Add-Recipe 'MCP, server-everything through npx' "$run cmd.exe /d /c npx --no-install mcp-server-everything" '' `
    '^MCP server answered; .*recipe done' @{ childFolder = "$Runtimes\mcp" }
Add-Recipe 'MCP, in Python' "`"$python`" mcp.py python $npm save" '' '^SIGINT; .*saved.*recipe done$'

Add-Recipe 'a shutdown handler under test' "$recipe `"Test a shutdown handler`"" '' '^SIGINT; saved; recipe done$'

$send = Get-RecipeCommand 'Test what a program does at shutdown'
Add-Recipe 'shutdown event, .NET 10 Generic Host' $probes['.NET 10, Generic Host'] $send '^ApplicationStopping; ApplicationStopped'
Add-Recipe 'shutdown event, Go signal.Notify' $probes['Go, signal.Notify'] $send '^Notify terminated$'

# session.mjs sends the recipe's line itself, to the shell it keeps a pipe to.
$session = "`"$node`" session.mjs `"$(Get-RecipeCommand 'Interrupt a command')`""
$want = '^windows-kill 0; state=42; exited 7$'
Add-Recipe 'session, PowerShell 7' "$session powershell `"$pwsh`" -NoLogo -NoProfile -Command -" '' $want
Add-Recipe 'session, Windows PowerShell 5.1' "$session powershell `"$ps5`" -NoLogo -NoProfile -Command -" '' $want
# Once it has had a KeyboardInterrupt, Python exits with 0xC000013A, whatever code it's given.
Add-Recipe 'session, Python' "$session python `"$python`" -q -i" '' ($want -replace ' 7', ' 3221225786')

# Launchers that start the real program as a child. Only where they were made: see README.md.
$send = Get-RecipeCommand 'Stop a program behind a launcher'
$launchers = [ordered]@{
    'venv python'          = "`"$Runtimes\venv\Scripts\python.exe`" probe.py default"
    'PyInstaller one-file' = "`"$here\probe-onefile.exe`" default"
}
foreach ($name in $launchers.Keys) {
    if (-not (Test-Path ($launchers[$name] -split '"')[1])) { continue }
    Add-Recipe "launcher, $name" $launchers[$name] $send '^KeyboardInterrupt; atexit$'
    # What the PID alone does: the cases behind the recipe's warning.
    foreach ($signal in '-SIGINT --wait=5000', '-SIGKILL --allow-terminate --wait=5000') {
        $cases.Add(@{ name = "$name, the launcher alone | $signal"; start = $launchers[$name]; send = "$signal --json"; limit = 20 })
    }
}

# The dump goes to the JVM's stdout: here, to a file as well.
$dumping = "`"$java`" -XX:+UnlockDiagnosticVMOptions -XX:+LogVMOutput -XX:LogFile=`"<LOG>.dump`" -cp . Probe"
Add-Recipe 'thread dump' $dumping (Get-RecipeCommand 'Get a thread dump from') '^$' @{
    stays = $true; limit = 2; check = { param($log, $target)
        (Select-String -Path "$log.dump" -Pattern 'Full thread dump' -Quiet) -and
        ((& "$Runtimes\java\bin\jcmd.exe" $target.Id Thread.print | Out-String) -match 'Full thread dump')
    }
}

# A recipe's code block, as written there, after a prelude that logs what runs, in a file of its own here.
function Save-RecipeCode([string]$heading, [string]$language, [string]$file, [string]$prelude, [hashtable]$replace = @{}) {
    $section = @($recipes | Where-Object { $_.StartsWith($heading) })
    $found = if ($section.Count -eq 1) { [regex]::Match($section[0], '(?s)```' + $language + '\n(.*?)```') }
    if (-not $found -or -not $found.Success) { throw "docs/recipes.md has no $language block under '$heading'" }
    $code = $found.Groups[1].Value
    foreach ($line in $replace.Keys) {
        if (-not $code.Contains($line)) { throw "the recipe no longer has the line: $line" }
        $code = $code.Replace($line, $replace[$line])
    }
    [IO.File]::WriteAllText((Join-Path $here $file), $prelude + $code)
}

Add-Recipe 'ffmpeg, q on its stdin' ("cmd.exe /d /s /c `"(ping -n 6 127.0.0.1 >nul & echo q) | `"$ffmpeg`" -y -re -f " +
    "lavfi -i testsrc=size=320x240:rate=30 -t 60 `"<LOG>.mp4`"`"") '' '^$' @{ check = { param($log) Test-Video "$log.mp4" } }

$heading = 'Stop a scheduled task'
$task = "`"$ps5`" -NoProfile -ExecutionPolicy Bypass -File task.ps1"
Add-Recipe 'scheduled task' "$task send $(Get-RecipeCommand $heading)" '' '^finally$' @{
    limit = 90; check = { param($log) (Get-Content "$log.task" -Raw) -match '(?s)windows-kill exit 0 .*exited True' }
}
Add-Recipe 'scheduled task, End skips finally' "$task end" '' '^$' @{
    limit = 60; check = { param($log) (Get-Content "$log.task" -Raw) -match '(?s)schtasks /End exit 0.*exited True' }
}

# Luanti, with the test game in luanti\: a world of its own for each case, with a file in it once the server is up,
# and another from its shutdown hook. Its Windows build is a GUI program: --console gives it a console (this script's).
$heading = 'Stop a game server'
$send = Get-RecipeCommand $heading
$server = "`"$luanti`" --server --gameid wktest --world `"<LOG>.world`" --port 31<N> --logfile `"<LOG>.luanti`""
$up = { param($case) Test-Path "$($case.log).world\ready.txt" }
$saved = { param($log) (Test-Path "$log.world\shutdown.txt") -and (Test-Path "$log.world\env_meta.txt") }
$unsaved = { param($log) -not (Test-Path "$log.world\shutdown.txt") }
Add-Recipe 'game server, Luanti --console' "$server --console" $send '^$' @{ ready = $up; check = $saved; limit = 70 }
Add-Recipe 'game server, Luanti --console ignores Ctrl+Break' "$server --console" '-SIGBREAK --wait=5000' '^$' @{
    ready = $up; exit = 8; stays = $true; limit = 3
}
Add-Recipe 'game server, Luanti without a console is ended unsaved' $server $send '^$' @{ ready = $up; check = $unsaved }
Add-Recipe 'game server, Luanti, ended by force instead' "$server --console" '-SIGKILL --allow-terminate --wait=5000' `
    '^$' @{ ready = $up; check = $unsaved }

$send = Get-RecipeCommand 'Stop a program that has no window'
$want = '^SIGINT handler; atexit$'
Add-Recipe 'no window, Python' $probes['Python, signal.signal()'] $send $want @{ console = 0x8000000 }
Add-Recipe 'no console, Python' $probes['Python, signal.signal()'] $send $want @{ console = 8 }

# A data folder of its own for each case. What the next start sees: the state in pg_control, and what a start in
# single-user mode (which exits at the end of its input) logs.
$heading = 'Stop PostgreSQL'
$pgServer = "`"$pgsql\postgres.exe`" -D `"<LOG>.pg`" -p 33<N>"
$pgInit = {
    param($log)
    $ErrorActionPreference = 'Continue' # its progress goes to stderr
    & "$pgsql\initdb.exe" -D "$log.pg" -U postgres -A trust --no-sync 2>&1 | Out-File "$log.initdb"
}
$pgUp = {
    param($case)
    if (-not (Test-Listening "33$($case.n)")) { return $false }
    & "$pgsql\pg_isready.exe" -q -h 127.0.0.1 -p "33$($case.n)"
    $LASTEXITCODE -eq 0
}
function Get-PgNextStart([string]$log) {
    $ErrorActionPreference = 'Continue'
    $state = "$(& "$pgsql\pg_controldata.exe" -D "$log.pg" | Select-String 'cluster state')"
    $start = "$(& cmd.exe /d /c "`"$pgsql\postgres.exe`" --single -D `"$log.pg`" postgres < NUL 2>&1")"
    Set-Content "$log.next-start" "$state`r`n$start"
    if ($state -match 'shut down$' -and $start -notmatch 'automatic recovery') { 'clean' }
    elseif ($state -match 'in production$' -and $start -match 'automatic recovery in progress') { 'recovery' }
}
Add-Recipe 'PostgreSQL' $pgServer (Get-RecipeCommand $heading) '^$' @{
    before = $pgInit; ready = $pgUp; limit = 70; check = { param($log) (Get-PgNextStart $log) -eq 'clean' }
}
Add-Recipe 'PostgreSQL, ended by force instead' $pgServer '-SIGKILL --allow-terminate --wait=5000' '^$' @{
    before = $pgInit; ready = $pgUp; check = { param($log) (Get-PgNextStart $log) -eq 'recovery' }
}

# Ready once it has answered a prompt, which it then holds in its RAM cache.
$heading = 'Stop `llama-server`'
$send = Get-RecipeCommand $heading
$llamaServer = "`"$llama\llama-server.exe`" -m `"$llama\stories15M-q4_0.gguf`" --port 32<N> -c 512 -np 1 -t 2 " +
"--cache-ram 256 --cache-disk `"<LOG>.cache`" --cache-disk-min-tokens 16"
$cacheFolder = { param($log) New-Item -ItemType Directory "$log.cache" | Out-Null }
$answered = {
    param($case)
    if (-not (Test-Listening "32$($case.n)")) { return $false }
    $prompt = 'Once upon a time there was a little cat who lived in a big house with a garden full of flowers, and'
    $body = @{ prompt = $prompt; n_predict = 8 } | ConvertTo-Json
    try {
        Invoke-RestMethod "http://127.0.0.1:32$($case.n)/completion" -Method Post -ContentType 'application/json' `
            -Body $body -TimeoutSec 30 | Out-Null
        $true
    } catch { $false }
}
$cached = { param($log) @(Get-ChildItem "$log.cache" -File | Where-Object Extension -NE '.lock').Count -gt 0 }
$llamaCase = @{ before = $cacheFolder; ready = $answered; check = $cached; limit = 70 }
$group = 0x200 # a new process group on this script's console, which turns Ctrl+C off
Add-Recipe 'llama-server' $llamaServer $send '^$' $llamaCase
Add-Recipe 'llama-server, Ctrl+C' $llamaServer $send.Replace('-SIGBREAK', '-SIGINT') '^$' $llamaCase
Add-Recipe 'llama-server, new process group' $llamaServer $send '^$' ($llamaCase + @{ console = $group })
Add-Recipe 'llama-server, new process group ignores Ctrl+C' $llamaServer '-SIGINT --wait=5000' '^$' @{
    before = $cacheFolder; ready = $answered; console = $group; exit = 8; stays = $true; limit = 3
}
Add-Recipe 'llama-server, ended by force instead' $llamaServer '-SIGKILL --allow-terminate --wait=5000' '^$' @{
    before = $cacheFolder; ready = $answered; check = { param($log) -not (& $cached $log) }
}

# scrcpy records the Android emulator, which is started once for these cases, below. Only where install-runtimes.ps1
# put it. Recording for 5 seconds, its file begun, before the send.
if (Test-Path $scrcpy) {
    $send = Get-RecipeCommand 'Stop `scrcpy`'
    $record = "`"$scrcpy`" --serial=emulator-5554 --no-window --no-audio --record=`"<LOG>.mp4`""
    $recording = {
        param($case)
        $case.since.Elapsed.TotalSeconds -ge 5 -and (Test-Path "$($case.log).mp4") -and (Get-Item "$($case.log).mp4").Length -gt 0
    }
    $finished = { param($log, $target) (Test-Video "$log.mp4") -and $target.ExitCode -eq 0 }
    # One at a time, and only once the last one's server on the device has exited: a scrcpy that starts while another
    # records, or right after one stopped, fails ("Aborted", then "Server connection failed"). [y]: so that pgrep doesn't
    # find the shell that runs it. Its output is the only trace of a failed start.
    # Only a PID holds it back: an adb that fails lets the case start, and fail where it shows.
    $serverGone = {
        (Get-FirstLine $adb '-s', 'emulator-5554', 'shell', 'pgrep', '-f', "'com.genymobile.scrcp[y]'") -notmatch '^\d+$'
    }
    $scrcpyCase = @{ ready = $recording; output = $true; apart = $serverGone }
    Add-Recipe 'scrcpy' $record $send '^$' ($scrcpyCase + @{ check = $finished })
    Add-Recipe 'scrcpy, Ctrl+Break' $record $send.Replace('-SIGINT', '-SIGBREAK') '^$' ($scrcpyCase + @{ check = $finished })
    # --tree: with it, the adb that scrcpy started, which could outlive it here by more than the 3 s a case allows.
    Add-Recipe 'scrcpy, ended by force instead' $record '-SIGKILL --allow-terminate --tree --wait=5000' '^$' (
        $scrcpyCase + @{ check = { param($log) -not (Test-Video "$log.mp4") } })
}

$send = Get-RecipeCommand 'Restart a kiosk'
Add-Recipe 'kiosk, WinForms' "`"$here\probe-windows.exe`" forms" $send '^FormClosing TaskManagerClosing$'
Add-Recipe 'kiosk, window that refuses is ended' "`"$electron`" probe.cjs refuse" $send '^window close$'
Add-Recipe 'kiosk, tray app is refused' "`"$electron`" probe.cjs tray" $send '^$' @{ exit = 6; stays = $true; limit = 3 }

if (Test-Path $venv) {
    $send = Get-RecipeCommand 'Stop a program behind a launcher'
    Add-Recipe 'venv launcher, --tree' "`"$venv`" probe.py handlers" $send '^SIGINT handler; atexit$'
    Add-Recipe 'venv launcher, without --tree nothing happens' "`"$venv`" probe.py handlers" '-SIGINT --wait=3000' '^$' @{
        exit = 8; stays = $true; limit = 3
    }
}

# It installs a service: elevated only.
if ($admin) {
    $send = Get-RecipeCommand 'Stop the programs a Windows service started'
    Add-Recipe 'service children' "`"$ps5`" -NoProfile -ExecutionPolicy Bypass -File service.ps1 `"$python`" $send" '' `
        '^SIGINT handler; atexit$' @{ limit = 90; check = { param($log)
            (Get-Content "$log.service" -Raw) -match '(?s)children: windows-kill exit 0 .*service: windows-kill exit 0'
        }
    }
}

$heading = 'Let asyncio code clean up'
Save-RecipeCode $heading 'python' 'recipe-asyncio.py' @'
# The recipe's serve() and save(), which log what runs. The recipe follows.
import asyncio as _asyncio
import os as _os


def _log(text):
    with open(_os.environ["PROBE_LOG"], "a") as f:
        f.write(text + "\n")


async def serve():
    open(_os.environ["PROBE_LOG"] + ".ready", "w").close()
    await _asyncio.sleep(15)
    _log("slept to the end")


async def save():
    _log("cancelled")
    await _asyncio.sleep(1)
    _log("saved")


'@
Add-Recipe 'asyncio' "`"$python`" recipe-asyncio.py" (Get-RecipeCommand $heading) '^cancelled; saved$'

$heading = 'Stop a Node.js program with worker threads'
Save-RecipeCode $heading 'js' 'recipe-worker.mjs' @'
// Logs what runs; the recipe follows. Imports are hoisted, so its own come first all the same.
import { appendFileSync as wkAppend, writeFileSync as wkWrite } from 'node:fs';
import { isMainThread as wkMain } from 'node:worker_threads';

const wkLog = (text) => wkAppend(process.env.PROBE_LOG, text + '\n');
globalThis.save = async () => {
  wkLog('stop');
  await new Promise((resolve) => setTimeout(resolve, 1000));
  wkLog('saved');
};
if (wkMain) setTimeout(() => wkWrite(process.env.PROBE_LOG + '.ready', ''), 1000);

'@ @{ "// ... finish and save the worker's work ..." = 'await globalThis.save();' }
Add-Recipe 'Node.js worker threads' "`"$node`" recipe-worker.mjs" (Get-RecipeCommand $heading) '^stop; saved$'

function Start-Case([hashtable]$case) {
    $env:PROBE_LOG = $case.log
    $env:PROBE_CWD = $case.childFolder
    if (-not $case.limit) { $case.limit = 30 }
    $case.state = 'starting'
    $case.since = [Diagnostics.Stopwatch]::StartNew()
    $console = if ($case.console) { $case.console } else { 0x10 }
    $output = if ($case.output) { "$($case.log).stderr" } else { '' }
    $case.target = New-Object Target $case.start.Replace('<LOG>', $case.log).Replace('<N>', $case.n), $here, $console,
    $output
}

function Send-Signal([hashtable]$case) {
    if ($case.via) {
        # relay.ps1 sends it from another session and answers in <n>.res.
        $request = Join-Path $here "relay\$($case.via)\$([IO.Path]::GetFileNameWithoutExtension($case.log))"
        New-Item -ItemType Directory -Force (Split-Path $request) | Out-Null
        [IO.File]::WriteAllText("$request.tmp", "$($case.send) $($case.target.Id)")
        Move-Item "$request.tmp" "$request.req" # whole, or not there
        $case.answer = "$request.res"
        return
    }
    $info = New-Object Diagnostics.ProcessStartInfo $wk, "$($case.send) $($case.target.Id)"
    $info.UseShellExecute = $false
    $info.CreateNoWindow = $true
    $info.RedirectStandardOutput = $true
    $info.RedirectStandardError = $true
    $case.cli = [Diagnostics.Process]::Start($info)
    # Read while it runs: with a full pipe it would wait for a reader and never exit.
    $case.stdout = $case.cli.StandardOutput.ReadToEndAsync()
    $case.stderr = $case.cli.StandardError.ReadToEndAsync()
}

# Moves a case one step on; $true once it's over.
function Step-Case([hashtable]$case) {
    $seconds = $case.since.Elapsed.TotalSeconds
    $gone = $case.target.Exited
    if ($case.state -eq 'starting') {
        if (-not $case.send) { $ready = $true }
        elseif ($case.ready -is [scriptblock]) { $ready = & $case.ready $case }
        elseif ($case.ready) { $ready = $seconds -ge $case.ready }
        else { $ready = Test-Path "$($case.log).ready" }
        # Without a send (its target does the sending), it may be over already: no failure to start.
        if ($ready -and (-not $gone -or -not $case.send)) {
            $case.state = 'ready'
            $case.since.Restart()
        } elseif ($gone -or $seconds -gt 60) {
            $case.outcome = 'never got ready'
            return $true
        }
        return $false
    }
    if ($case.state -eq 'ready') {
        if ($seconds -lt 0.5) { return $false } # into its sleep
        if ($case.send) { Send-Signal $case }
        $case.state = 'sent'
        $case.since.Restart()
        return $false
    }
    if ($gone -and -not $case.outcome) { $case.outcome = 'exited 0x{0:X8} after {1:N1} s' -f $case.target.ExitCode, $seconds }
    # No answer within a minute: no relay runs (run.ps1 without run-vm.sh), or it refused to start.
    if ($case.answer -and -not (Test-Path $case.answer) -and $seconds -lt 60) { return $false }
    if ($case.cli -and -not $case.cli.HasExited) {
        # Its own waits end within a minute; one that hangs is ended, and shows as cli -1.
        if ($seconds -gt $case.limit + 60) { $case.cli.Kill() }
        return $false
    }
    # What the target started gets 3 seconds to go, too.
    if ($gone) {
        if (-not $case.goneAt) { $case.goneAt = $seconds }
        return $case.target.Running -eq 0 -or $seconds -gt $case.goneAt + 3
    }
    if ($seconds -le $case.limit) { return $false }
    $case.outcome = "still running after $($case.limit) s"
    $true
}

function Get-Result([hashtable]$case) {
    $log = @(Get-Content $case.log -ErrorAction SilentlyContinue) -join '; '
    $left = if ($case.target.Exited) { $case.target.Running } else { 0 }
    $line = "$($case.name) | $($case.outcome) | log: $log"
    if ($left -gt 0) { $line += " | $left left running" }
    if ($case.cli) {
        $output = ($case.stdout.Result + $case.stderr.Result).Trim() -replace '\s+', ' '
        $line += " | cli $($case.cli.ExitCode): $output"
    }
    if ($case.answer) {
        $code, $output = -1, "no answer from relay $($case.via)"
        if (Test-Path $case.answer) { $code, $output = [IO.File]::ReadAllText($case.answer) -split "`n", 2 }
        $line += " | cli ${code}: $($output.Trim() -replace '\s+', ' ')"
    }
    if ($case.name -notlike 'recipe: *') { return $line }
    $ok = $case.outcome -ne 'never got ready' -and $case.target.Exited -ne [bool]$case.stays -and $left -eq 0 -and
    $log -match $case.want -and (-not $case.cli -or $case.cli.ExitCode -eq [int]$case.exit) -and
    (-not $case.check -or (& $case.check $case.log $case.target))
    # What a server that never answered wrote to stderr is the only trace of why.
    $stderr = "$($case.log).stderr"
    if (-not $ok -and (Test-Path $stderr)) {
        # Get-Content: the target, or what it started, may still hold the file open for writing.
        $line += " | stderr: $("$(Get-Content -Raw $stderr)".Trim() -replace '\s+', ' ')"
    }
    "$(if ($ok) { 'PASS' } else { 'FAIL' }) $line"
}

if (Test-Path $logs) { Remove-Item -Recurse -Force $logs }
New-Item -ItemType Directory $logs | Out-Null
[Target]::ClearCtrlCIgnore()
Add-Type -Path (Join-Path $here 'windows.cs') -OutputAssembly (Join-Path $here 'probe-windows.exe') `
    -OutputType WindowsApplication -ReferencedAssemblies System.Windows.Forms, PresentationFramework, PresentationCore, WindowsBase, System.Xaml

$windows = Get-ItemProperty 'HKLM:\SOFTWARE\Microsoft\Windows NT\CurrentVersion'
$out = New-Object System.Collections.Generic.List[string]
$out.Add("Windows $($windows.EditionID) $($windows.DisplayVersion), build $($windows.CurrentBuild).$($windows.UBR)")
$out.Add("windows-kill: $(Get-FirstLine $wk '--version')")
$out.Add("Python: $(Get-FirstLine $python '--version')")
$out.Add(".NET: $((& $dotnet --list-runtimes | ForEach-Object { ($_ -split ' ')[0, 1] -join ' ' }) -join ', ')")
$out.Add("Java: $(Get-FirstLine $java '-version')")
$out.Add("PowerShell: $(Get-FirstLine $pwsh '--version'), Windows PowerShell $($PSVersionTable.PSVersion)")
$out.Add("Node.js: $(Get-FirstLine $node '--version')")
$out.Add("Electron: $((Get-Content "$Runtimes\electron\version" -ErrorAction SilentlyContinue))")
$out.Add("ffmpeg: $(Get-FirstLine $ffmpeg '-version')")
$out.Add("PostgreSQL: $(Get-FirstLine "$pgsql\postgres.exe" '--version')")
$out.Add("Luanti: $((Get-Item $luanti -ErrorAction SilentlyContinue).VersionInfo.ProductVersion)")
$out.Add("llama.cpp: $(& { $ErrorActionPreference = 'Continue'; "$(& "$llama\llama-server.exe" --version 2>&1 | Select-String '^version')" })")
$out.Add("Python venv: $(if (Test-Path $venv) { Get-FirstLine $venv '--version' } else { 'none' })")
$out.Add("Android: $(if (Test-Path $scrcpy) { "$(Get-FirstLine $scrcpy '--version'); $(Get-FirstLine $emulatorExe '-version')" } else { 'none' })")
$out.Add((Get-Content (Join-Path $here 'versions.txt'))) # what build.sh built with
$out.Add('')

# The recipes first: one of them waits 55 seconds, and the others run meanwhile.
$selected = @($cases | Where-Object { $_.name -match $Only } | Where-Object { $_.name -like 'recipe: *' }) +
@($cases | Where-Object { $_.name -match $Only } | Where-Object { $_.name -notlike 'recipe: *' })
$running = @()
$next = 0
$terminal = 'not seen'
$clock = [Diagnostics.Stopwatch]::StartNew()
$adbServer = $emulator = $null
try {
    # Each case's number and log, and what must be there before it starts (PostgreSQL's data folder, say), all made
    # first: some take seconds, which the loop below would spend away from the cases running.
    for ($i = 0; $i -lt $selected.Count; $i++) {
        $case = $selected[$i]
        $case.n = '{0:D3}' -f ($i + 1)
        $case.log = Join-Path $logs "$($case.n).txt"
        if ($case.before) { & $case.before $case.log }
    }
    # The Android emulator for the scrcpy cases, started once: it takes minutes to boot. In job objects, as the cases'
    # targets are, with the adb server that scrcpy uses, started first so that no adb starts one outside a job.
    if (@($selected | Where-Object { $_.name -like 'recipe: scrcpy*' }).Count) {
        $adbServer = New-Object Target "`"$adb`" start-server", $here, 0x8000000
        # It exits once the server runs; up to a minute, then the boot wait below tells whether the emulator came up.
        $wait = [Diagnostics.Stopwatch]::StartNew()
        while (-not $adbServer.Exited -and $wait.Elapsed.TotalSeconds -lt 60) { Start-Sleep -Milliseconds 200 }
        $emulator = New-Object Target ("cmd.exe /d /s /c `"`"$emulatorExe`" -avd wk -port 5554 -no-window -no-audio " +
            "-no-snapshot -no-boot-anim -gpu swiftshader_indirect > `"$logs\emulator.txt`" 2>&1`""), $here, 0x8000000
        # adb wait-for-device, then boot complete, with a limit: 5 minutes, as relay.ps1 waits 10 for all.
        $boot = [Diagnostics.Stopwatch]::StartNew()
        $booted = $false
        # Running: the emulator's launcher may hand over to its qemu and exit.
        while (-not $booted -and $emulator.Running -gt 0 -and $boot.Elapsed.TotalSeconds -lt 300) {
            Start-Sleep 2
            $booted = (Get-FirstLine $adb '-s', 'emulator-5554', 'shell', 'getprop', 'sys.boot_completed') -eq '1'
        }
        $state = if ($booted) { 'booted in {0:N0} s' -f $boot.Elapsed.TotalSeconds } elseif ($emulator.Running -eq 0) { 'exited' }
        else { 'not booted after 300 s' }
        $out.Insert($out.Count - 1, "Android emulator: $state (logs\emulator.txt)")
    }
    while ($next -lt $selected.Count -or $running.Count -gt 0) {
        # One start a round: on a cold VM a start can take seconds, and twelve in a row once took longer than the first
        # ones' targets wait, ready, before ending by themselves.
        $case = if ($next -lt $selected.Count -and $running.Count -lt $atOnce) { $selected[$next] }
        if ($case.apart -and (@($running | Where-Object { $_.apart }).Count -or
                ($case.apart -is [scriptblock] -and -not (& $case.apart)))) {
            $case = $null
        }
        if ($case) {
            $running += $case # before it starts: the cleanup below sees it
            $next++
            Start-Case $case
            # Only looked at: with a visible window, a new console may open in Windows Terminal.
            if (Get-Process WindowsTerminal -ErrorAction SilentlyContinue) { $terminal = 'seen' }
        }
        foreach ($case in $running) {
            if (Step-Case $case) {
                $case.result = Get-Result $case
                $case.target.Dispose()
            }
        }
        $running = @($running | Where-Object { -not $_.result })
        Start-Sleep -Milliseconds 50
    }
} finally {
    foreach ($case in $running) { if ($case.target) { $case.target.Dispose() } }
    # The emulator is asked to exit, and gets 30 s; ending its job ends what is left, and the adb server.
    if ($emulator) {
        Get-FirstLine $adb '-s', 'emulator-5554', 'emu', 'kill' | Out-Null
        $end = [Diagnostics.Stopwatch]::StartNew()
        while ($emulator.Running -gt 0 -and $end.Elapsed.TotalSeconds -lt 30) { Start-Sleep -Milliseconds 200 }
        $emulator.Dispose()
    }
    if ($adbServer) { $adbServer.Dispose() }
    $out.Insert($out.Count - 1, "Windows Terminal: $terminal")
    $out.Insert($out.Count - 1, "run.ps1: session $((Get-Process -Id $PID).SessionId)")
    foreach ($relay in @(Get-ChildItem (Join-Path $here 'relay') -Filter *.txt -ErrorAction SilentlyContinue)) {
        $out.Insert($out.Count - 1, [IO.File]::ReadAllText($relay.FullName).Trim())
    }
    foreach ($case in $selected) { if ($case.result) { $out.Add($case.result) } }
    $out.Add(('DONE: {0} of {1} cases, {2} recipes failed, {3:N0} s' -f @($selected | Where-Object { $_.result }).Count,
            $selected.Count, @($selected | Where-Object { $_.result -like 'FAIL *' }).Count, $clock.Elapsed.TotalSeconds))
    $out | Set-Content $results
}
$out
