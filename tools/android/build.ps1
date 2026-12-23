# Build BOZportable for Android (arm64) on Windows: tools\android\build.ps1 [-Release] [-Install]
#   Needs Android Studio (its SDK, an NDK and CMake from Studio's SDK Manager, its Java) and vcpkg (as for the Windows
#   build). The APK goes to build\android\BOZportable-<debug|release>.apk; -Install puts it on a device connected
#   with USB debugging (adb).
#   The first build also builds FFmpeg, libvpx and shaderc for Android with vcpkg: that takes a while (once).
param([switch]$Release, [switch]$Install)
$ErrorActionPreference = "Stop"
$repo = Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
$ndkVersion = "27.2.12479018"
$cmakeVersion = "3.31.6"

# the Android SDK (Android Studio's default place, or ANDROID_HOME / ANDROID_SDK_ROOT)
$sdk = @($env:ANDROID_HOME, $env:ANDROID_SDK_ROOT, "$env:LOCALAPPDATA\Android\Sdk") |
    Where-Object { $_ -and (Test-Path $_) } | Select-Object -First 1
if (-not $sdk) { throw "No Android SDK: install Android Studio (it puts the SDK in $env:LOCALAPPDATA\Android\Sdk)." }
$ndk = Join-Path $sdk "ndk\$ndkVersion"
$sdkManager = Get-ChildItem "$sdk\cmdline-tools\*\bin\sdkmanager.bat" -ErrorAction SilentlyContinue | Select-Object -First 1
# Java: Android Studio's own
$jbr = @($env:JAVA_HOME, "$env:ProgramFiles\Android\Android Studio\jbr", "$env:LOCALAPPDATA\Programs\Android Studio\jbr") |
    Where-Object { $_ -and (Test-Path "$_\bin\java.exe") } | Select-Object -First 1
if (-not $jbr) { throw "No Java: install Android Studio (its jbr folder), or set JAVA_HOME." }
$env:JAVA_HOME = $jbr

# the NDK and CMake versions the app builds with (installed through the SDK manager when missing)
$missing = @()
if (-not (Test-Path "$ndk\build\cmake\android.toolchain.cmake")) { $missing += "ndk;$ndkVersion" }
if (-not (Test-Path "$sdk\cmake\$cmakeVersion\bin\cmake.exe")) { $missing += "cmake;$cmakeVersion" }
if ($missing.Count -gt 0) {
    if (-not $sdkManager) {
        throw "Missing $($missing -join ', '): in Android Studio, Settings > Languages & Frameworks > Android SDK > SDK Tools, tick 'Show Package Details' and install NDK $ndkVersion and CMake $cmakeVersion (and 'Android SDK Command-line Tools')."
    }
    Write-Host "== installing $($missing -join ', ')" -ForegroundColor Cyan
    # through Windows' cmd.exe with each package quoted: sdkmanager is a batch file, and batch splits "ndk;27..." at
    # the semicolon (and "cmd" on PATH can be another program, e.g. MSYS's)
    $pkgs = ($missing | ForEach-Object { "`"$_`"" }) -join " "
    & $env:ComSpec /c "`"$($sdkManager.FullName)`" --sdk_root=`"$sdk`" $pkgs" | Out-Host
}
$env:ANDROID_NDK_HOME = $ndk   # vcpkg's Android triplets
# the SDK's CMake (and its Ninja) first on PATH: vcpkg runs "cmake" from PATH, and an MSYS / devkitPro cmake there turns
# Windows paths into "C;/..." (vcpkg then fails detecting the host compiler)
# (and no MSYS2 / devkitPro folders at all for this build: their pkg-config, cmake and ninja mangle Windows paths too)
$env:PATH = "$sdk\cmake\$cmakeVersion\bin;" + (($env:PATH -split ';' | Where-Object { $_ -and $_ -notmatch 'msys|devkitPro' }) -join ';')

# vcpkg (as build-win64.ps1 finds it)
$vcpkg = @($env:VCPKG_ROOT, $env:VCPKG_INSTALLATION_ROOT, "C:\vcpkg", "C:\src\vcpkg", "$env:USERPROFILE\vcpkg") |
    Where-Object { $_ -and (Test-Path (Join-Path $_ "vcpkg.exe")) } | Select-Object -First 1
if (-not $vcpkg) {   # Visual Studio's own vcpkg (on PATH in a developer shell), as build-win64.ps1 finds it
    $vcpkgCmd = Get-Command "vcpkg" -ErrorAction SilentlyContinue
    if ($vcpkgCmd) { $vcpkg = Split-Path $vcpkgCmd.Source -Parent }
}
if (-not $vcpkg) {   # or the one inside the Visual Studio installation (VC\vcpkg)
    $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
    if (Test-Path $vswhere) {
        $vs = & $vswhere -latest -property installationPath
        if ($vs -and (Test-Path "$vs\VC\vcpkg\vcpkg.exe")) { $vcpkg = "$vs\VC\vcpkg" }
    }
}
if (-not $vcpkg) { throw "No vcpkg: set VCPKG_ROOT (the Windows build's vcpkg)." }
$env:VCPKG_ROOT = $vcpkg

# local.properties: where the SDK is (Gradle reads it; never committed)
$android = Join-Path $repo "android"
"sdk.dir=$($sdk -replace '\\','\\\\')`nvcpkg.dir=$($vcpkg -replace '\\','\\\\')" | Set-Content -Encoding ascii (Join-Path $android "local.properties")

$task = if ($Release) { "assembleRelease" } else { "assembleDebug" }
$kind = if ($Release) { "release" } else { "debug" }
Write-Host "== gradle $task (SDK $sdk, NDK $ndkVersion, vcpkg $vcpkg)" -ForegroundColor Cyan
Push-Location $android
# Gradle and Java print warnings on stderr: with "Stop", PowerShell would end the build on the first one when the
# output is redirected. Gradle's exit code says whether it worked
$ErrorActionPreference = "Continue"
try {
    & .\gradlew.bat --no-daemon $task
    if ($LASTEXITCODE -ne 0) { throw "gradle $task failed ($LASTEXITCODE)" }
} finally { Pop-Location; $ErrorActionPreference = "Stop" }

$apk = Get-ChildItem "$android\app\build\outputs\apk\$kind\*.apk" | Select-Object -First 1
$out = Join-Path $repo "build\android"
New-Item -ItemType Directory -Force $out | Out-Null
$dest = Join-Path $out "BOZportable-$kind.apk"
Copy-Item $apk.FullName $dest -Force
Write-Host "APK: $dest" -ForegroundColor Green
if ($Install) {
    & "$sdk\platform-tools\adb.exe" install -r $dest
}
