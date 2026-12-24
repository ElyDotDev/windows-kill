<#
Puts the runtimes that run.ps1 tests into one folder on a test VM. Zip archives from each project's own site, checked
against the hashes published with them, and unpacked: no installer runs, and no setting, PATH or registry entry
changes. To remove them, delete the folder.

  powershell -ExecutionPolicy Bypass -File install-runtimes.ps1 [-To C:\runtimes] [-From <folder>]

Needs the folder mcp next to it. -From is for a VM without internet: a folder with the same archives, downloaded
elsewhere, and npm's cache in npm-cache. Every hash is checked here all the same.
#>
param([string]$To = 'C:\runtimes', [string]$From)
$ErrorActionPreference = 'Stop'
if (Test-Path $To) { throw "$To exists already. Nothing was changed." }

# folder, how many leading folders to drop from the archive, URL, hash (SHA-256, or .NET's SHA-512)
$downloads = @(
    @('python', 0, 'https://www.python.org/ftp/python/3.14.11/python-3.14.11-embed-amd64.zip',
        '52b9775fe08eb7344068fb2ea161482cd78fdccbbe921603271cd60aaaec5964'),
    @('dotnet', 0, 'https://builds.dotnet.microsoft.com/dotnet/aspnetcore/Runtime/8.0.34/aspnetcore-runtime-8.0.34-win-x64.zip',
        'c19f5562ffff4dcbf4781e85d0d4601d7d5b557bdbdc3ebdeeeef0c87f5a1f6075cb8b47d230d385918309440bc12387b70b595305b492dc4d71bd40c7b17b01'),
    @('dotnet', 0, 'https://builds.dotnet.microsoft.com/dotnet/aspnetcore/Runtime/10.0.16/aspnetcore-runtime-10.0.16-win-x64.zip',
        'f269067d5c062825b6fde8a098fe04454827dc33f61a553214526b436199d717dd800e601e4c357deb49662614ce30a1cc7e809b6d12ee0e6c8bacf94beb6c8f'),
    @('java', 1, 'https://github.com/adoptium/temurin21-binaries/releases/download/jdk-21.0.13.1%2B2/OpenJDK21U-jdk_x64_windows_hotspot_21.0.13.1_2.zip',
        'bbebea1469996b276683c9299c227b294f85c847039c82633218186a4ad4fbf2'),
    @('pwsh', 0, 'https://github.com/PowerShell/PowerShell/releases/download/v7.7.1/PowerShell-7.7.1-win-x64.zip',
        '8f4c3878c8da9a5a599c23294fd585ab3c4269a4ec140cf18b7904cdca132a48'),
    @('node', 1, 'https://nodejs.org/dist/v26.15.1/node-v26.15.1-win-x64.zip',
        'd2547f11d5f9b9d227c73ae32ce7c47ea9acfdf1fe77421268909c5e0c37de1e'),
    @('electron', 0, 'https://github.com/electron/electron/releases/download/v45.8.2/electron-v45.8.2-win32-x64.zip',
        '995589212d0daceb6e37e828dcc565765c343aba9bf2b7acbc4f912c8b1be3b3'),
    @('ffmpeg', 1, 'https://github.com/GyanD/codexffmpeg/releases/download/9.0.2/ffmpeg-9.0.2-essentials_build.zip',
        '60f467265b1e312373dbcd92200c2618a74850f98d3d078e94296bb3fa2047ba')
)
New-Item -ItemType Directory $To | Out-Null
foreach ($download in $downloads) {
    $folder, $strip, $url, $hash = $download
    $name = $url.Split('/')[-1]
    $name
    # curl.exe and tar.exe come with Windows.
    if ($From) { $zip = Join-Path $From $name } else {
        $zip = Join-Path $To 'download.zip'
        & curl.exe -sSfL --retry 3 -o $zip $url
        if ($LASTEXITCODE -ne 0) { throw "curl failed ($LASTEXITCODE): $url" }
    }
    $algorithm = if ($hash.Length -eq 128) { 'SHA512' } else { 'SHA256' }
    if ((Get-FileHash $zip -Algorithm $algorithm).Hash -ne $hash) { throw "The hash of $url is not the published one." }
    New-Item -ItemType Directory -Force (Join-Path $To $folder) | Out-Null
    & tar.exe -xf $zip -C (Join-Path $To $folder) --strip-components $strip
    if ($LASTEXITCODE -ne 0) { throw "tar failed ($LASTEXITCODE): $url" }
    if (-not $From) { Remove-Item $zip }
}

# A real MCP server for the recipe, from npm, as mcp\package-lock.json has it: npm checks each package's hash. No
# package's install script runs.
'@modelcontextprotocol/server-everything'
$env:PATH = "$To\node;$env:PATH"
Copy-Item -Recurse (Join-Path $PSScriptRoot 'mcp') "$To\mcp"
$offline = if ($From) { '--offline', '--cache', (Join-Path $From 'npm-cache') }
& "$To\node\npm.cmd" ci --prefix "$To\mcp" --ignore-scripts --no-audit --no-fund @offline
if ($LASTEXITCODE -ne 0) { throw "npm failed ($LASTEXITCODE)" }
Set-Content "$To\ready.txt" 'install-runtimes.ps1 finished'
"done: $To"
