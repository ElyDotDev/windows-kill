# Installs a Windows service of its own that starts probe.py, then stops it as docs/recipes.md says: Ctrl+C to the
# service's children with windows-kill, then the service stop. Started by run.ps1, elevated only, in Windows
# PowerShell 5.1.
#
#   service.ps1 <python.exe> <windows-kill's arguments for the children, without the PID>
#
# The service runs as LocalSystem, in session 0, so its child has no desktop. Only the PID that the Service Control
# Manager gives for this service is signaled. The service is stopped and deleted when this script ends; if this script
# is ended first, the probe still ends by itself after 15 seconds. What happened goes to <PROBE_LOG>.service.
# No [Parameter]: then the arguments that start with - (windows-kill's) stay in $args.
param([string]$Python)
$Send = $args
$ErrorActionPreference = 'Stop'
$log = $env:PROBE_LOG
$out = "$log.service"
$name = 'wk_probe_' + [guid]::NewGuid().ToString('N')
$exe = "$log.service.exe"
Add-Type -OutputAssembly $exe -OutputType ConsoleApplication -ReferencedAssemblies System.ServiceProcess -TypeDefinition @'
using System.Diagnostics;
using System.ServiceProcess;

// Arguments: the probe's log, python.exe, probe.py. On start, runs the probe; on stop, does nothing more.
public sealed class ProbeService : ServiceBase {
    readonly string[] args;
    ProbeService(string[] args) { this.args = args; }
    protected override void OnStart(string[] unused) {
        var info = new ProcessStartInfo(args[1], "\"" + args[2] + "\" handlers") { UseShellExecute = false };
        info.EnvironmentVariables["PROBE_LOG"] = args[0];
        Process.Start(info).Dispose();
    }
    public static void Main(string[] args) { Run(new ProbeService(args)); }
}
'@
New-Service -Name $name -StartupType Manual -BinaryPathName "`"$exe`" `"$log`" `"$Python`" `"$PSScriptRoot\probe.py`"" |
    Out-Null
try {
    Start-Service $name
    for ($i = 0; $i -lt 300 -and -not (Test-Path "$log.ready"); $i++) { Start-Sleep -Milliseconds 100 }
    $id = (Get-CimInstance Win32_Service -Filter "Name = '$name'").ProcessId
    $ErrorActionPreference = 'Continue' # windows-kill's errors go to stderr
    $result = & "$PSScriptRoot\windows-kill.exe" @Send $id 2>&1
    Add-Content $out "children: windows-kill exit $LASTEXITCODE $result"
    $result = & "$PSScriptRoot\windows-kill.exe" "--service=$name" --wait=30000 2>&1
    Add-Content $out "service: windows-kill exit $LASTEXITCODE $result"
} catch {
    Add-Content $out "failed: $_"
} finally {
    Stop-Service $name -Force -ErrorAction SilentlyContinue
    & sc.exe delete $name | Out-Null
}
