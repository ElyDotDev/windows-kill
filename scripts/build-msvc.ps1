# Builds windows-kill with MSVC (Visual Studio 2022 or newer, or its Build Tools) for x86, x64 and ARM64.
#
# Usage: powershell -ExecutionPolicy Bypass -File scripts\build-msvc.ps1 [-Source <repo>] [-Out <dir>] [-Arch x86,x64,arm64] [-Node]
#   -Source  the repository folder (default: this script's parent folder)
#   -Out     where the build trees go, one per architecture (default: <Source>\out\msvc)
#   -Arch    which architectures to build (default: all three)
#   -Node    also build the Node.js addon (<Out>\<arch>\node-prebuild), against
#            bindings\node\node_modules\node-api-headers (npm ci in bindings\node first)
#
# Release builds, DLL, warnings as errors. x86 is built first so the x64 build can ship its
# wk-helper-x86.exe (a 64-bit caller uses it for 32-bit targets). Writes build-msvc.log in -Out and
# ends with "BUILD DONE" or "BUILD FAILED".
param(
    [string]$Source = (Split-Path -Parent $PSScriptRoot),
    [string]$Out = '',
    [string[]]$Arch = @('x86', 'x64', 'arm64'),
    [switch]$Node
)
$ErrorActionPreference = 'Stop'
# "-Arch x86,x64" arrives as one string through powershell -File; split it, and refuse a name this
# script doesn't build rather than build nothing and report success.
$Arch = @($Arch | ForEach-Object { $_ -split ',' } | ForEach-Object { $_.Trim() } | Where-Object { $_ })
$unknown = @($Arch | Where-Object { @('x86', 'x64', 'arm64') -notcontains $_ })
if ($unknown.Count -gt 0 -or $Arch.Count -eq 0) { throw "-Arch takes x86, x64 and arm64; got '$($Arch -join ',')'" }
if (-not $Out) { $Out = Join-Path $Source 'out\msvc' }
New-Item -ItemType Directory -Force $Out | Out-Null
$log = Join-Path $Out 'build-msvc.log'
Remove-Item $log -ErrorAction SilentlyContinue

$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { throw 'No Visual Studio with the C++ tools found (vswhere).' }
# The CMake generator names the Visual Studio release: 17 is 2022, 18 is 2026.
$vsMajor = (& $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationVersion).Split('.')[0]
$vsYear = @{ '17' = '2022'; '18' = '2026' }[$vsMajor]
if (-not $vsYear) { throw "Visual Studio version $vsMajor is not known to this script; add its year." }
$generator = "Visual Studio $vsMajor $vsYear"
$cmake = Join-Path $vs 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe'
if (-not (Test-Path $cmake)) { $cmake = 'cmake' }
# dumpbin for the import check below: this machine's own, else the x64 one (emulated on ARM64).
$native = @{ AMD64 = 'x64'; ARM64 = 'arm64'; x86 = 'x86' }[$env:PROCESSOR_ARCHITECTURE]
$dumpbin = foreach ($hostDir in @("Host$native\$native", 'Hostx64\x64')) {
    & $vswhere -latest -products * -find "VC\Tools\MSVC\**\bin\$hostDir\dumpbin.exe"
}
$dumpbin = @($dumpbin | Where-Object { $_ })[0]
if (-not $dumpbin) { throw 'No dumpbin.exe found in Visual Studio (vswhere).' }

$platform = @{ x86 = 'Win32'; x64 = 'x64'; arm64 = 'ARM64' }
$ok = $true
foreach ($a in @('x86', 'x64', 'arm64') | Where-Object { $Arch -contains $_ }) {
    $dir = Join-Path $Out $a
    $extra = @()
    $x86Helper = Join-Path $Out 'x86\Release\wk-helper-x86.exe'
    if ($a -eq 'x64' -and (Test-Path $x86Helper)) { $extra += "-DWK_HELPER_X86=$x86Helper" }
    $x86TreeNode = Join-Path $Out 'x86\Release\wk_tree_node.exe'
    if ($a -eq 'x64' -and (Test-Path $x86TreeNode)) { $extra += "-DWK_TEST_TREE_NODE_X86=$x86TreeNode" }
    if ($Node) { $extra += '-DWK_BUILD_NODE=ON' }
    "== $a" | Tee-Object -FilePath $log -Append
    & $cmake -S $Source -B $dir -G $generator -A $platform[$a] -DBUILD_SHARED_LIBS=ON -DWK_WERROR=ON @extra *>> $log
    if ($LASTEXITCODE -ne 0) { "configure failed for $a" | Tee-Object -FilePath $log -Append; $ok = $false; continue }
    & $cmake --build $dir --config Release --parallel *>> $log
    if ($LASTEXITCODE -ne 0) { "build failed for $a" | Tee-Object -FilePath $log -Append; $ok = $false; continue }
    "built $a" | Tee-Object -FilePath $log -Append
    # A shipped binary that imports user32.dll can't start where Win32k is off (scripts/check.sh checks MinGW's too).
    foreach ($exe in @(Get-ChildItem (Join-Path $dir 'Release') -File | Where-Object { $_.Name -in 'windows_kill.dll', 'windows-kill.exe' -or $_.Name -like 'wk-helper-*.exe' })) {
        $imports = & $dumpbin /nologo /imports $exe.FullName
        if ($LASTEXITCODE -ne 0) { "dumpbin failed on $($exe.Name)" | Tee-Object -FilePath $log -Append; $ok = $false; continue }
        $dlls = @($imports | Where-Object { $_ -match '^    \S+\.dll$' } | ForEach-Object { $_.Trim() })
        "imports $a\$($exe.Name): $($dlls -join ' ')" | Tee-Object -FilePath $log -Append
        if ($dlls -contains 'user32.dll') { "$a\$($exe.Name) imports user32.dll" | Tee-Object -FilePath $log -Append; $ok = $false }
    }
}
if ($ok) { 'BUILD DONE' | Tee-Object -FilePath $log -Append } else { 'BUILD FAILED' | Tee-Object -FilePath $log -Append; exit 1 }
