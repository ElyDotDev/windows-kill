<#
Puts the runtimes and programs that run.ps1 tests into one folder on a test VM. Zip archives from each project's own
site (and one model file), checked against the hashes below, and unpacked: no installer runs, and no setting, PATH or registry entry
changes. The Visual C++ runtime goes next to the programs that need it. To remove them, delete the folder.

  powershell -ExecutionPolicy Bypass -File install-runtimes.ps1 [-To C:\runtimes] [-From <folder>]
      [-AcceptAndroidSdkLicense]

Needs the folder mcp next to it. -From is for a VM without internet: a folder with the same archives, downloaded
elsewhere, and npm's cache in npm-cache. Every hash is checked here all the same.

-AcceptAndroidSdkLicense also puts the Android emulator, an Android 11 system image, adb and scrcpy there, for the
scrcpy recipe, and an emulator (AVD) named wk. They come under the Android Software Development Kit License
Agreement, https://developer.android.com/studio/terms: only the person who has read it and accepts it passes this.
Without it they're left out, and so are run.ps1's scrcpy cases.
#>
param([string]$To = 'C:\runtimes', [string]$From, [switch]$AcceptAndroidSdkLicense)
$ErrorActionPreference = 'Stop'
if (Test-Path $To) { throw "$To exists already. Nothing was changed." }

# folder, how many leading folders to drop from the archive (-1: not an archive, kept as it is), URL, hash (SHA-256,
# or .NET's SHA-512)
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
        '60f467265b1e312373dbcd92200c2618a74850f98d3d078e94296bb3fa2047ba'),
    @('pgsql', 1, 'https://get.enterprisedb.com/postgresql/postgresql-18.4-1-windows-x64-binaries.zip',
        '7effe34c0bf89027b3f171447d351cbc460f4566c8d0f643daec67f140787858'),
    @('luanti', 1, 'https://github.com/luanti-org/luanti/releases/download/5.18.1/luanti-5.18.1-win64.zip',
        'f83e985f3cad0ea69bc121086a15f2fdb726f282ff5e429fe998df91fa33d2fc'),
    @('llama', 0, 'https://github.com/ggml-org/llama.cpp/releases/download/b13714/llama-b13714-bin-win-cpu-x64.zip',
        'c15cddbe3fe3675b503f4b30c09d729637157284ba3d86cdf58c5b275ed906fb'),
    # A model of 19 MB, which llama.cpp's own tests use.
    @('llama', -1, 'https://huggingface.co/ggml-org/models/resolve/main/tinyllamas/stories15M-q4_0.gguf',
        '66967fbece6dbe97886593fdbb73589584927e29119ec31f08090732d1861739'),
    # The Visual C++ runtime that llama.cpp and PostgreSQL need, and Windows doesn't have: Visual Studio's own package
    # of its redistributable files (a zip), as Visual Studio 2026 18.13's manifest lists it, with its hash. Copied next
    # to them below, which Microsoft allows, instead of running vc_redist.x64.exe, which would change the system.
    @('vcruntime', 0, ('https://download.visualstudio.microsoft.com/download/pr/445e601d-e571-4267-8470-4d36c88c1105/' +
            'c8e576595e76c04bbba7ebe3e37a8312ae16ec1280c368a8c0df650ed110366a/Microsoft.VC.14.53.CRT.Redist.X64.base.vsix'),
        'c8e576595e76c04bbba7ebe3e37a8312ae16ec1280c368a8c0df650ed110366a')
)
# From Google's SDK repository, as sdkmanager would take them (emulator 37.3.10, platform-tools 37.0.3, the system
# image system-images;android-30;default;x86_64 r11, without Google APIs or Play), and scrcpy with its own adb.
if ($AcceptAndroidSdkLicense) {
    $downloads += @(
        @('android', 0, 'https://dl.google.com/android/repository/emulator-windows_x64-16970787.zip',
            'd069eab462ea1da4a18e21b0887c4f95ea240ffba26a1760db056a6f1b0c0338'),
        @('android', 0, 'https://dl.google.com/android/repository/platform-tools_r37.0.3-win.zip',
            '89d108360a3bf2924d3bea837239edaccc22fd6ff5befd3787c4348a9fe4f09d'),
        @('android\system-images\android-30\default', 0,
            'https://dl.google.com/android/repository/sys-img/android/x86_64-30_r11.zip',
            '8d591034a4244a920d7a3ec274bb1734dd6474a3d8c11d0fce902010db3a13aa'),
        @('scrcpy', 1, 'https://github.com/Genymobile/scrcpy/releases/download/v5.2/scrcpy-win64-v5.2.zip',
            'f5f70ed1f7fa09577f1b6d79743623bfd52f325c5e4d3c37eec6771d8234e0fa')
    )
}
New-Item -ItemType Directory $To | Out-Null
foreach ($download in $downloads) {
    $folder, $strip, $url, $hash = $download
    $name = $url.Split('/')[-1]
    $name
    # curl.exe and tar.exe come with Windows.
    if ($From) { $zip = Join-Path $From $name } else {
        $zip = if ($strip -lt 0) { Join-Path $To "$folder\$name" } else { Join-Path $To 'download.zip' }
        New-Item -ItemType Directory -Force (Split-Path $zip) | Out-Null
        & curl.exe -sSfL --retry 3 -o $zip $url
        if ($LASTEXITCODE -ne 0) { throw "curl failed ($LASTEXITCODE): $url" }
    }
    $algorithm = if ($hash.Length -eq 128) { 'SHA512' } else { 'SHA256' }
    if ((Get-FileHash $zip -Algorithm $algorithm).Hash -ne $hash) { throw "The hash of $url is not the one written here." }
    if ($strip -lt 0) {
        if ($From) {
            New-Item -ItemType Directory -Force (Join-Path $To $folder) | Out-Null
            Copy-Item $zip (Join-Path $To "$folder\$name")
        }
        continue
    }
    New-Item -ItemType Directory -Force (Join-Path $To $folder) | Out-Null
    & tar.exe -xf $zip -C (Join-Path $To $folder) --strip-components $strip
    if ($LASTEXITCODE -ne 0) { throw "tar failed ($LASTEXITCODE): $url" }
    if (-not $From) { Remove-Item $zip }
}
foreach ($folder in 'llama', 'pgsql\bin') {
    Copy-Item "$To\vcruntime\Contents\VC\Redist\MSVC\14.53\x64\Microsoft.VC145.CRT\*.dll" (Join-Path $To $folder)
}

# A real MCP server for the recipe, from npm, as mcp\package-lock.json has it: npm checks each package's hash. No
# package's install script runs.
'@modelcontextprotocol/server-everything'
$env:PATH = "$To\node;$env:PATH"
Copy-Item -Recurse (Join-Path $PSScriptRoot 'mcp') "$To\mcp"
$offline = if ($From) { '--offline', '--cache', (Join-Path $From 'npm-cache') }
& "$To\node\npm.cmd" ci --prefix "$To\mcp" --ignore-scripts --no-audit --no-fund @offline
if ($LASTEXITCODE -ne 0) { throw "npm failed ($LASTEXITCODE)" }
if ($AcceptAndroidSdkLicense) {
    # The AVD, as avdmanager writes one; run.ps1 points ANDROID_SDK_ROOT and ANDROID_AVD_HOME here.
    'AVD wk'
    # UTF-8 without a BOM, as they say: Windows PowerShell's Set-Content writes ANSI, or with -Encoding UTF8 a BOM.
    # .NET's own UTF-8 is without one, and .NET needs a full path.
    New-Item -ItemType Directory "$To\android\avd\wk.avd" | Out-Null
    $avd = Convert-Path "$To\android\avd"
    [IO.File]::WriteAllText("$avd\wk.ini", "avd.ini.encoding=UTF-8`r`npath=$avd\wk.avd`r`ntarget=android-30`r`n")
    [IO.File]::WriteAllText("$avd\wk.avd\config.ini", @'
avd.ini.encoding=UTF-8
AvdId=wk
avd.ini.displayname=wk
target=android-30
tag.id=default
abi.type=x86_64
hw.cpu.arch=x86_64
hw.cpu.ncore=2
hw.ramSize=2048
disk.dataPartition.size=2G
hw.lcd.width=480
hw.lcd.height=800
hw.lcd.density=240
hw.gpu.enabled=yes
hw.gpu.mode=swiftshader_indirect
hw.audioInput=no
hw.audioOutput=no
PlayStore.enabled=no
image.sysdir.1=system-images\android-30\default\x86_64\

'@)
}
Set-Content "$To\ready.txt" 'install-runtimes.ps1 finished'
"done: $To"
