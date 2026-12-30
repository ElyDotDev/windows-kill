# Moves the release's Windows executables out to be code-signed, and the signed ones back.
#
# Usage: pwsh scripts/signing.ps1 -Collect -Build <dir> -Out <dir>
#        pwsh scripts/signing.ps1 -Apply -Build <dir> -From <dir>
#   -Build  the -Out folder of build-msvc.ps1 (built with -Node)
#   -Collect  copies each architecture's files to <Out>\<arch>\, in the layout
#             .signpath\artifact-configuration.xml names. The Node.js addon goes as windows_kill.node.dll:
#             SignPath signs PE files by their extension, and .node is not one it lists. The .NET package's
#             own WindowsKill.dll, the same for every architecture, goes to <Out>\dotnet\: build it first
#             (dotnet build -c Release), and pack it after -Apply with --no-build.
#   -Apply    copies the signed files from <From>\<arch>\ back over the build, checks every one has a
#             valid Authenticode signature, and refreshes the copies made from them: the helpers in
#             node-prebuild\, and x64's wk-helper-x86.exe (the x86 build's).
#   -Test     with -Apply: a test certificate's signature passes too. Windows doesn't trust its root, so the
#             signature is there and intact but not Valid. For a release dry run only.
#
# The release workflow runs -Collect in its build job and -Apply in its packaging job, on the build handed over, before
# anything is packaged, so the zips and every package carry signed files.
param(
    [switch]$Collect,
    [switch]$Apply,
    [Parameter(Mandatory = $true)][string]$Build,
    [string]$Out = '',
    [string]$From = '',
    [switch]$Test
)
$ErrorActionPreference = 'Stop'
if ($Collect -eq $Apply) { throw 'Pass -Collect or -Apply' }

# Signed once each: the files each architecture's build makes itself.
$release = @{
    x86   = @('windows-kill.exe', 'windows_kill.dll', 'wk-helper-x86.exe')
    x64   = @('windows-kill.exe', 'windows_kill.dll', 'wk-helper-x64.exe')
    arm64 = @('windows-kill.exe', 'windows_kill.dll', 'wk-helper-arm64.exe')
}
$addon = 'windows_kill.node'
$addonToSign = 'windows_kill.node.dll'
$managed = Join-Path $PSScriptRoot '..\bindings\dotnet\WindowsKill\bin\Release\net8.0\WindowsKill.dll'

if ($Collect) {
    if (-not $Out) { throw '-Collect needs -Out' }
    foreach ($arch in 'x86', 'x64', 'arm64') {
        $to = Join-Path $Out $arch
        New-Item -ItemType Directory -Force $to | Out-Null
        foreach ($f in $release[$arch]) { Copy-Item (Join-Path $Build "$arch\Release\$f") $to }
        Copy-Item (Join-Path $Build "$arch\node-prebuild\$addon") (Join-Path $to $addonToSign)
    }
    New-Item -ItemType Directory -Force (Join-Path $Out 'dotnet') | Out-Null
    Copy-Item $managed (Join-Path $Out 'dotnet')
    Get-ChildItem -Recurse -File $Out | ForEach-Object FullName
    return
}

if (-not $From) { throw '-Apply needs -From' }
# UnknownError and NotTrusted: signed and intact, by a certificate whose root Windows doesn't trust.
$accepted = if ($Test) { @('Valid', 'UnknownError', 'NotTrusted') } else { @('Valid') }
function Test-Signed([string]$path) {
    $signature = Get-AuthenticodeSignature $path
    if ($signature.Status -notin $accepted -or -not $signature.SignerCertificate) { return [string]$signature.Status }
    return ''
}
$bad = @()
foreach ($arch in 'x86', 'x64', 'arm64') {
    $signed = Join-Path $From $arch
    foreach ($f in $release[$arch] + $addonToSign) {
        $status = Test-Signed (Join-Path $signed $f)
        if ($status) { $bad += "$arch\$f`: $status" }
    }
}
$signedManaged = Join-Path $From 'dotnet\WindowsKill.dll'
$status = Test-Signed $signedManaged
if ($status) { $bad += "dotnet\WindowsKill.dll: $status" }
if ($bad.Count -gt 0) { throw "not validly signed:`n$($bad -join "`n")" }
Copy-Item -Force $signedManaged $managed
"signed: dotnet\WindowsKill.dll"
foreach ($arch in 'x86', 'x64', 'arm64') {
    $signed = Join-Path $From $arch
    $rel = Join-Path $Build "$arch\Release"
    foreach ($f in $release[$arch]) { Copy-Item -Force (Join-Path $signed $f) $rel }
    Copy-Item -Force (Join-Path $signed $addonToSign) (Join-Path $Build "$arch\node-prebuild\$addon")
}
# The copies: x64 ships the x86 helper, and node-prebuild\ holds the helpers next to the addon.
Copy-Item -Force (Join-Path $Build 'x86\Release\wk-helper-x86.exe') (Join-Path $Build 'x64\Release')
foreach ($arch in 'x86', 'x64', 'arm64') {
    foreach ($helper in Get-ChildItem (Join-Path $Build "$arch\node-prebuild") -Filter 'wk-helper-*.exe') {
        Copy-Item -Force (Join-Path $Build "$arch\Release\$($helper.Name)") $helper.FullName
    }
}
foreach ($arch in 'x86', 'x64', 'arm64') {
    $files = @($release[$arch] | ForEach-Object { Get-Item (Join-Path $Build "$arch\Release\$_") })
    if ($arch -eq 'x64') { $files += Get-Item (Join-Path $Build 'x64\Release\wk-helper-x86.exe') }
    $files += Get-ChildItem -File (Join-Path $Build "$arch\node-prebuild")
    foreach ($file in $files) {
        $status = Test-Signed $file.FullName
        if ($status) { throw "$($file.FullName) is $status after signing" }
        "signed: $arch\$($file.Directory.Name)\$($file.Name)"
    }
}
