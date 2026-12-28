<#
Installs a published windows-kill from each registry on a clean Windows test VM, as a user would, and sends a real
Ctrl+C with each package to a console program that this script starts; then checks the build provenance of the
downloaded files offline. Run by run-vm.sh over SSH, in Windows PowerShell 5.1:

  powershell -NoProfile -ExecutionPolicy Bypass -File published.ps1 [-Version 4.0.0-beta.22]

Run elevated (an administrator over SSH), it runs itself again as a scheduled task of the same user in that user's
desktop session, not elevated ("Limited"), and prints that run's output: the packages are tested as a user runs them
from the desktop. The user must be logged on there. A task that logs on by itself (S4U) would run elevated. Everything goes
into the folder this script is in (C:\wk\packages on the VM).

The registries: npm (the next tag, which must be -Version), PyPI, crates.io, NuGet, the Go module proxy, Maven
Central and the PowerShell Gallery. The target is target.exe, built here with the C# compiler that comes with Windows
(.NET Framework 4.8): its Console.CancelKeyPress handler writes a file and the program exits with 0. A package passes
when that file is there and the target exited with 0. Only that target, started here, is signaled, by the PID Windows
gave it, with its handle held from the start to the end.

The runtimes: zip archives from each project's own site, checked against the hashes below (the SHA-256 or SHA-512
that each project publishes), and unpacked into runtimes\. No installer runs, and nothing changes outside this folder
but the user's package caches (npm, NuGet's HTTP cache, the PowerShell module folder). Rust: rustup-init installs
the windows-gnu toolchain, each part checked by rustup against the channel's hashes; the crate compiles C++ with the
MinGW-w64 GCC from WinLibs (msvcrt, as Rust's windows-gnu target).

Provenance: the release's Sigstore bundle (windows-kill-<version>.intoto.jsonl) and SHA256SUMS.txt from GitHub, the
trusted roots from `gh attestation trusted-root` (online), then `gh attestation verify --bundle --custom-trusted-root`
with no GitHub login and a proxy that refuses every connection, on: the npm tarball, the wheel, the nupkg as NuGet
downloaded it, the x64 zip and SHA256SUMS.txt. nuget.org adds its repository signature to each package, so that
nupkg can't match the attested one: its files are compared with those of the release's nupkg instead, which is
verified first. The crate, the Go module, the JAR and the PowerShell module are attested from 4.0.0-beta.24 on, but
this script doesn't check them (docs/security.md, "Checking a download").

Exits 0 only if every package passed and every provenance check came out as expected.
#>
param([string]$Version = '4.0.0-beta.22', [switch]$Inner)
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
$here = $PSScriptRoot
$me = [Security.Principal.WindowsIdentity]::GetCurrent()
$elevated = (New-Object Security.Principal.WindowsPrincipal $me).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)

if ($elevated) {
    if ($Inner) { throw 'The scheduled task runs elevated: the packages would not be tested as a user runs them.' }
    $task = 'wk_packages'
    $log = Join-Path $here 'run.log'
    Remove-Item $log -ErrorAction SilentlyContinue
    $command = "powershell -NoProfile -ExecutionPolicy Bypass -File `"$PSCommandPath`" -Version $Version -Inner > `"$log`" 2>&1"
    $action = New-ScheduledTaskAction -Execute "$env:SystemRoot\System32\cmd.exe" -Argument "/c $command"
    $principal = New-ScheduledTaskPrincipal -UserId $me.Name -LogonType Interactive -RunLevel Limited
    $settings = New-ScheduledTaskSettingsSet -ExecutionTimeLimit (New-TimeSpan -Hours 3)
    Register-ScheduledTask -TaskName $task -Action $action -Principal $principal -Settings $settings -Force | Out-Null
    $code = 1
    try {
        Start-ScheduledTask -TaskName $task
        for ($i = 0; $i -lt 100 -and -not (Test-Path $log); $i++) { Start-Sleep -Milliseconds 100 }
        $reader = New-Object IO.StreamReader ([IO.File]::Open($log, 'Open', 'Read', 'ReadWrite, Delete'))
        do {
            Start-Sleep -Seconds 2
            $running = (Get-ScheduledTask -TaskName $task).State -eq 'Running'
            [Console]::Out.Write($reader.ReadToEnd())
        } while ($running)
        $reader.Close()
        $code = (Get-ScheduledTaskInfo -TaskName $task).LastTaskResult
    } finally {
        Stop-ScheduledTask -TaskName $task -ErrorAction SilentlyContinue
        Unregister-ScheduledTask -TaskName $task -Confirm:$false
    }
    exit $code
}

$pep440 = $Version -replace '-alpha\.', 'a' -replace '-beta\.', 'b' -replace '-rc\.', 'rc'
$gallery = $Version -replace '-(\w+)\.(\d+)$', '-$1$2' # 4.0.0-beta.22 is 4.0.0-beta22 there
$runtimes = Join-Path $here 'runtimes'
$work = Join-Path $here 'work'
$evidence = Join-Path $here 'provenance'
foreach ($folder in $work, $evidence) {
    if (Test-Path $folder) { Remove-Item -Recurse -Force $folder }
    New-Item -ItemType Directory $folder | Out-Null
}
"windows-kill $Version, $((Get-CimInstance Win32_OperatingSystem).Caption) $([Environment]::OSVersion.Version), as $($me.Name), elevated: $elevated"

# A native command's exit code, as an exception.
function Invoke-Native([string]$What, [scriptblock]$Do) {
    & $Do
    if ($LASTEXITCODE -ne 0) { throw "$What failed (exit code $LASTEXITCODE)" }
}

# folder, how many leading folders to drop from the archive (-1: not an archive), URL, hash (SHA-256, or SHA-512)
$downloads = @(
    @('node', 1, 'https://nodejs.org/dist/v26.15.1/node-v26.15.1-win-x64.zip',
        'd2547f11d5f9b9d227c73ae32ce7c47ea9acfdf1fe77421268909c5e0c37de1e'),
    # The full Python (with pip), as python.org publishes it on nuget.org; the hash is nuget.org's.
    @('python', 0, 'https://api.nuget.org/v3-flatcontainer/python/3.15.3/python.3.15.3.nupkg',
        '40d93f6d0de6830054454907359b9a19ec4697c6400d55423f05312630d1ecabf3b6024e277f3dcb496a42e269d5c181f463ccdc8f406ead59f2bc42b608d1e3'),
    @('dotnet', 0, 'https://builds.dotnet.microsoft.com/dotnet/Sdk/10.0.405/dotnet-sdk-10.0.405-win-x64.zip',
        '0f6f74b00a3a610520f722ae54ef00fdd5039df797eae23f42ed705a0d7d156759ca4aedbf888f5039d60d75e9a547e330e03e3f73a567a06c519fb09237c282'),
    @('go', 1, 'https://go.dev/dl/go1.27.5.windows-amd64.zip',
        'd32fac0b088b92c35df5c230fd5e8a71f3b68c5196c5c53dd349cbcb989e1847'),
    @('java', 1, 'https://github.com/adoptium/temurin21-binaries/releases/download/jdk-21.0.13.1%2B2/OpenJDK21U-jdk_x64_windows_hotspot_21.0.13.1_2.zip',
        'bbebea1469996b276683c9299c227b294f85c847039c82633218186a4ad4fbf2'),
    @('maven', 1, 'https://repo.maven.apache.org/maven2/org/apache/maven/apache-maven/3.9.16/apache-maven-3.9.16-bin.zip',
        'ed41650d42485cfc243fad22158caf9cbb5dc408ce7a09ddb94dd42a019de929ca43065bfa450612cf12bf78b5cafa3884b96c090de326ff590448c933454af3'),
    @('pwsh', 0, 'https://github.com/PowerShell/PowerShell/releases/download/v7.7.1/PowerShell-7.7.1-win-x64.zip',
        '8f4c3878c8da9a5a599c23294fd585ab3c4269a4ec140cf18b7904cdca132a48'),
    @('rustup', -1, 'https://static.rust-lang.org/rustup/archive/1.29.4/x86_64-pc-windows-msvc/rustup-init.exe',
        '0dc87b5146cae6cc2f7dd73ba0c44d5937cdbb50b3937d6a5bb3b9a8f303876b'),
    @('mingw', 1, 'https://github.com/brechtsanders/winlibs_mingw/releases/download/16.2.0posix-14.0.0-msvcrt-r2/winlibs-x86_64-posix-seh-gcc-16.2.0-mingw-w64msvcrt-14.0.0-r2.zip',
        '1b90ec73c96e6905a913746b56fb6b20122422787029810d3afc6a3b440f2322'),
    @('gh', 0, 'https://github.com/cli/cli/releases/download/v2.108.0/gh_2.108.0_windows_amd64.zip',
        'fbf16c540c4c167fd0b55da15e52cd62ee47a36bdb54e3092583699eff301ef7')
)
# A folder is kept from an earlier run only if its ok.txt names exactly what is pinned here: a pin changed, it is
# downloaded again.
function Test-Ready([string]$Folder, [string]$Stamp) {
    [string](Get-Content "$Folder\ok.txt" -ErrorAction SilentlyContinue) -eq $Stamp
}
foreach ($download in $downloads) {
    $folder, $strip, $url, $hash = $download
    $to = Join-Path $runtimes $folder
    if (Test-Ready $to "$url $hash") { continue }
    if (Test-Path $to) { Remove-Item -Recurse -Force $to }
    New-Item -ItemType Directory $to | Out-Null
    "download $url"
    # curl.exe and tar.exe come with Windows.
    $file = if ($strip -lt 0) { Join-Path $to $url.Split('/')[-1] } else { Join-Path $runtimes 'download.zip' }
    Invoke-Native "curl $url" { curl.exe -sSfL --retry 3 -o $file $url }
    $algorithm = if ($hash.Length -eq 128) { 'SHA512' } else { 'SHA256' }
    if ((Get-FileHash $file -Algorithm $algorithm).Hash -ne $hash) { throw "The hash of $url is not the one written here." }
    if ($strip -ge 0) {
        Invoke-Native "tar $url" { tar.exe -xf $file -C $to --strip-components $strip }
        Remove-Item $file
    }
    Set-Content "$to\ok.txt" "$url $hash"
}

$env:PATH = (@("$runtimes\node", "$runtimes\python\tools", "$runtimes\dotnet",
        "$runtimes\go\bin", "$runtimes\java\bin", "$runtimes\maven\bin", "$runtimes\pwsh", "$runtimes\rust\cargo\bin",
        "$runtimes\mingw\bin", "$runtimes\gh\bin") -join ';') + ";$env:PATH"
$env:DOTNET_ROOT = "$runtimes\dotnet"
$env:DOTNET_CLI_TELEMETRY_OPTOUT = '1'
$env:DOTNET_NOLOGO = '1'
$env:NUGET_PACKAGES = "$work\nuget-packages" # the nupkg as downloaded, for the provenance check
$env:JAVA_HOME = "$runtimes\java"
$env:CARGO_HOME = "$runtimes\rust\cargo"
$env:RUSTUP_HOME = "$runtimes\rust\rustup"
$env:GOPATH = "$work\gopath"
$env:GOTOOLCHAIN = 'local'
$env:GOFLAGS = '-modcacherw' # so the next run can delete it
$env:CGO_ENABLED = '0' # the Go package needs no cgo; MinGW's gcc is on PATH for Rust
$env:PIP_DISABLE_PIP_VERSION_CHECK = '1'
$env:npm_config_update_notifier = 'false'
$env:npm_config_fund = 'false'
$env:npm_config_audit = 'false'
$env:POWERSHELL_TELEMETRY_OPTOUT = '1'
$env:POWERSHELL_UPDATECHECK = 'Off'

# The toolchain, and the rustup-init that installed it (its URL and hash).
$rust = "1.101.0 x86_64-pc-windows-gnu $(Get-Content "$runtimes\rustup\ok.txt")"
if (-not (Test-Ready "$runtimes\rust" $rust)) {
    if (Test-Path "$runtimes\rust") { Remove-Item -Recurse -Force "$runtimes\rust" }
    'rustup: Rust 1.101.0, x86_64-pc-windows-gnu'
    Invoke-Native 'rustup-init' {
        & "$runtimes\rustup\rustup-init.exe" -y -q --no-modify-path --profile minimal --default-toolchain 1.101.0 `
            --default-host x86_64-pc-windows-gnu
    }
    Set-Content "$runtimes\rust\ok.txt" $rust
}

# The target: a console program with a Ctrl+C handler.
Set-Content "$work\target.cs" @'
using System;
using System.IO;
using System.Runtime.InteropServices;
using System.Threading;

static class Target {
    [DllImport("kernel32.dll")] static extern bool SetConsoleCtrlHandler(IntPtr handler, bool add);

    static int Main(string[] args) {
        SetConsoleCtrlHandler(IntPtr.Zero, false); // Ctrl+C on, whatever this process inherited
        var got = new ManualResetEvent(false);
        Console.CancelKeyPress += (sender, e) => {
            if (e.SpecialKey != ConsoleSpecialKey.ControlC) return;
            e.Cancel = true;
            File.WriteAllText(args[0], "Ctrl+C handler ran");
            got.Set();
        };
        File.WriteAllText(args[0] + ".ready", "");
        return got.WaitOne(30000) ? 0 : 3;
    }
}
'@
Invoke-Native 'csc' {
    & "$env:SystemRoot\Microsoft.NET\Framework64\v4.0.30319\csc.exe" /nologo "/out:$work\target.exe" "$work\target.cs"
}

# Starts the target in a console of its own, runs $Send with its PID, and checks that its handler ran.
function Test-Signal([string]$Package, [scriptblock]$Send) {
    $marker = Join-Path $work "$($Package -replace '\W', '-').handler.txt"
    $target = Start-Process "$work\target.exe" -ArgumentList "`"$marker`"" -PassThru
    $null = $target.Handle # held from here on, so the PID stays its own
    try {
        for ($i = 0; $i -lt 100 -and -not (Test-Path "$marker.ready"); $i++) { Start-Sleep -Milliseconds 100 }
        if (-not (Test-Path "$marker.ready")) { throw 'the target did not start' }
        "send Ctrl+C to PID $($target.Id)"
        Invoke-Native 'the send' { & $Send $target.Id }
        if (-not $target.WaitForExit(15000)) { throw 'the target still runs 15 s after the send' }
        $ran = Test-Path $marker
        if ($target.ExitCode -ne 0 -or -not $ran) {
            throw ('the target exited with 0x{0:X8}, handler ran: {1}' -f $target.ExitCode, $ran)
        }
        "the target's handler ran, and it exited with 0"
    } finally {
        if (-not $target.HasExited) { $target.Kill() }
    }
}

$results = [ordered]@{}
# One package: its install and its send. A failure is recorded, and the next package goes on.
function Test-Package([string]$Name, [scriptblock]$Steps) {
    "`n== $Name"
    $folder = Join-Path $work ($Name -replace '\W', '-')
    New-Item -ItemType Directory $folder | Out-Null
    Push-Location $folder
    try {
        & $Steps
        $results[$Name] = 'passed'
    } catch {
        "FAILED: $_"
        $results[$Name] = "failed: $_"
    } finally {
        Pop-Location
    }
}

Test-Package 'npm' {
    $next = (npm view windows-kill@next version | Out-String).Trim()
    if ($next -ne $Version) { throw "npm's next tag is $next, not $Version" }
    Invoke-Native 'npm init' { npm init -y *> $null }
    Invoke-Native 'npm install' { npm install "windows-kill@$Version" } # what next was checked to be
    Set-Content sender.mjs "import { kill } from 'windows-kill';`nconsole.log(await kill(Number(process.argv[2]), 'SIGINT'));"
    Test-Signal 'npm' { param($id) node sender.mjs $id }
}

Test-Package 'PyPI' {
    Invoke-Native 'pip install' { python -m pip install --no-cache-dir "windows-kill==$pep440" }
    Set-Content sender.py "import sys, windows_kill`nprint(windows_kill.__version__, windows_kill.kill(int(sys.argv[1]), 'SIGINT'))"
    Test-Signal 'PyPI' { param($id) python sender.py $id }
}

Test-Package 'crates.io' {
    Invoke-Native 'cargo new' { cargo new -q --vcs none sender }
    Set-Location sender
    Invoke-Native 'cargo add' { cargo add -q "windows-kill@=$Version" }
    Set-Content src\main.rs @'
use windows_kill::{kill, Options, Signal};

fn main() {
    let pid: u32 = std::env::args().nth(1).unwrap().parse().unwrap();
    println!("{} {:?}", windows_kill::library_version(), kill(pid, Signal::Int, &Options::new()).unwrap());
}
'@
    Invoke-Native 'cargo build' { cargo build -q }
    Test-Signal 'crates.io' { param($id) .\target\debug\sender.exe $id }
}

Test-Package 'NuGet' {
    Invoke-Native 'dotnet new' { dotnet new console -o sender -v q }
    Set-Location sender
    Invoke-Native 'dotnet add package' { dotnet add package WindowsKill --version $Version }
    Set-Content Program.cs @'
var r = WindowsKill.ProcessKiller.Kill(int.Parse(args[0]), WindowsKill.Signal.Int);
System.Console.WriteLine($"{WindowsKill.ProcessKiller.LibraryVersion} {r}");
'@
    Invoke-Native 'dotnet build' { dotnet build -v q -nologo }
    Test-Signal 'NuGet' { param($id) dotnet run --no-build -- $id }
}

Test-Package 'Go' {
    Invoke-Native 'go mod init' { go mod init example.com/sender }
    Set-Content main.go @'
package main

import (
	"context"
	"fmt"
	"os"
	"strconv"

	windowskill "github.com/ElyDotDev/windows-kill/bindings/go/v4"
)

func main() {
	pid, err := strconv.ParseUint(os.Args[1], 10, 32)
	if err != nil {
		panic(err)
	}
	v, _ := windowskill.LibraryVersion()
	out, err := windowskill.Kill(context.Background(), uint32(pid), windowskill.SigInt, nil)
	fmt.Println(v, out, err)
	if err != nil {
		os.Exit(1)
	}
}
'@
    Invoke-Native 'go get' { go get "github.com/ElyDotDev/windows-kill/bindings/go/v4@v$Version" }
    Invoke-Native 'go build' { go build -o sender.exe . }
    Test-Signal 'Go' { param($id) .\sender.exe $id }
}

Test-Package 'Maven Central' {
    $m2 = "$work\m2"
    Invoke-Native 'mvn dependency:get' {
        mvn -B -q -ntp "-Dmaven.repo.local=$m2" dependency:get "-Dartifact=io.github.elydotdev:windows-kill:$Version"
    }
    $jar = "$m2\io\github\elydotdev\windows-kill\$Version\windows-kill-$Version.jar"
    $jna = (Get-ChildItem "$m2\net\java\dev\jna\jna" -Recurse -Filter 'jna-*.jar' | Select-Object -First 1).FullName
    Set-Content Sender.java @'
import io.github.elydotdev.windowskill.*;

public class Sender {
    public static void main(String[] args) {
        System.out.println(ProcessKiller.libraryVersion() + " " + ProcessKiller.kill(Long.parseLong(args[0]), Signal.INT));
    }
}
'@
    Test-Signal 'Maven Central' { param($id) java -cp "$jar;$jna" Sender.java $id }
}

Test-Package 'PowerShell Gallery' {
    # PowerShell 7's PSResourceGet: Windows PowerShell 5.1's PowerShellGet 1.0 installs no prerelease.
    # From PSGallery alone: PSResourceGet 1.3 also asks the Microsoft Artifact Registry, whose Not Found would stop it.
    Invoke-Native 'Install-PSResource' {
        pwsh -NoProfile -Command "Install-PSResource WindowsKill -Repository PSGallery -Version '$gallery' -Prerelease -TrustRepository -Scope CurrentUser -Reinstall -ErrorAction Stop"
    }
    Test-Signal 'PowerShell Gallery' {
        param($id)
        pwsh -NoProfile -Command "Import-Module WindowsKill -ErrorAction Stop; (Get-Module WindowsKill).PrivateData.PSData.Prerelease; Send-ProcessSignal -Id $id -Signal SIGINT -ErrorAction Stop"
    }
}

"`n== Provenance"
$provenance = [ordered]@{}
try {
    $release = "https://github.com/ElyDotDev/windows-kill/releases/download/v$Version"
    $bundle = "$evidence\windows-kill-$Version.intoto.jsonl"
    foreach ($name in "windows-kill-$Version.intoto.jsonl", 'SHA256SUMS.txt', "windows-kill-$Version-x64.zip", "WindowsKill.$Version.nupkg") {
        $to = Join-Path $evidence $(if ($name -like '*.nupkg') { "release-$name" } else { $name })
        Invoke-Native "download $name" { curl.exe -sSfL --retry 3 -o $to "$release/$name" }
    }
    Invoke-Native 'npm pack' { npm pack "windows-kill@$Version" --pack-destination $evidence }
    Invoke-Native 'pip download' { python -m pip download --no-cache-dir --no-deps -d $evidence "windows-kill==$pep440" }
    $nupkg = "$env:NUGET_PACKAGES\windowskill\$($Version.ToLower())\windowskill.$($Version.ToLower()).nupkg"
    if (Test-Path $nupkg) { Copy-Item $nupkg "$evidence\nuget-WindowsKill.$Version.nupkg" }
    $env:GH_CONFIG_DIR = "$evidence\gh-config" # no login: none is needed
    Remove-Item Env:\GH_TOKEN, Env:\GITHUB_TOKEN -ErrorAction SilentlyContinue
    # Through cmd: Windows PowerShell's > would write UTF-16.
    Invoke-Native 'gh attestation trusted-root' { cmd /c "gh attestation trusted-root > `"$evidence\trusted_root.jsonl`"" }

    # Offline from here: every connection goes to a port where nothing listens.
    $env:HTTPS_PROXY = $env:HTTP_PROXY = 'http://127.0.0.1:9'
    function Test-Attestation([string]$File) {
        $out = & gh attestation verify $File --repo ElyDotDev/windows-kill --bundle $bundle `
            --custom-trusted-root "$evidence\trusted_root.jsonl" `
            --signer-workflow ElyDotDev/windows-kill/.github/workflows/release.yml --source-ref "refs/tags/v$Version" `
            --format json
        $LASTEXITCODE -eq 0 -and $null -ne (($out -join "`n") | ConvertFrom-Json)[0].verificationResult
    }
    $files = @("windows-kill-$Version.tgz", "windows_kill-$pep440-py3-none-win_amd64.whl", "windows-kill-$Version-x64.zip",
        'SHA256SUMS.txt', "release-WindowsKill.$Version.nupkg")
    foreach ($name in $files) {
        $file = Join-Path $evidence $name
        $provenance[$name] = if (-not (Test-Path $file)) { 'failed: not downloaded' }
        elseif (Test-Attestation $file) { 'verified' } else { 'failed: not verified' }
    }
    # NuGet's copy: its files against the release's nupkg's, but nuget.org's signature.
    $name = "nuget-WindowsKill.$Version.nupkg"
    $provenance[$name] = if (-not (Test-Path "$evidence\$name")) { 'failed: not downloaded' }
    elseif (Test-Attestation "$evidence\$name") { 'verified as it is (unexpected: nuget.org signs each package)' }
    else {
        Add-Type -AssemblyName System.IO.Compression.FileSystem
        $entries = foreach ($nupkg in "$evidence\release-WindowsKill.$Version.nupkg", "$evidence\$name") {
            $zip = [IO.Compression.ZipFile]::OpenRead($nupkg)
            $sha = [Security.Cryptography.SHA256]::Create()
            $list = foreach ($entry in $zip.Entries | Where-Object FullName -NE '.signature.p7s' | Sort-Object FullName) {
                $stream = $entry.Open()
                "$($entry.FullName) $([BitConverter]::ToString($sha.ComputeHash($stream)))"
                $stream.Close()
            }
            $zip.Dispose()
            , $list
        }
        $differ = Compare-Object $entries[0] $entries[1]
        $same = $provenance["release-WindowsKill.$Version.nupkg"] -eq 'verified' -and $entries[0].Count -gt 0 -and -not $differ
        if ($same) { "not verified as it is (nuget.org's signature); its $($entries[0].Count) files are the verified release nupkg's" }
        else { 'failed: its files differ from the verified release nupkg''s' }
    }
} catch {
    "FAILED: $_"
    $provenance['provenance check'] = "failed: $_"
} finally {
    Remove-Item Env:\HTTPS_PROXY, Env:\HTTP_PROXY -ErrorAction SilentlyContinue
}

"`n== Results"
foreach ($key in $results.Keys) { "{0,-20} {1}" -f $key, $results[$key] }
"`n== Provenance (offline, the release's attestation)"
foreach ($key in $provenance.Keys) { "{0,-46} {1}" -f $key, $provenance[$key] }
foreach ($name in 'crates.io', 'Go', 'Maven Central', 'PowerShell Gallery') { "{0,-46} {1}" -f $name, 'attested from 4.0.0-beta.24 on; not checked here' }
$failed = @($results.Values + $provenance.Values | Where-Object { $_ -like 'failed*' }).Count
"`nDONE: $($results.Count - @($results.Values | Where-Object { $_ -ne 'passed' }).Count) of 7 packages passed, $failed failures"
exit [int]($failed -gt 0 -or $results.Count -ne 7)
