#Requires -Version 5.1
param(
    [switch]$InstallVcpkgPackages,
    [switch]$Clean
)

$ErrorActionPreference = "Stop"

function Test-Tool {
    param([string]$Name, [string[]]$ExtraDirs = @())
    foreach ($dir in $ExtraDirs) {
        $candidate = Join-Path $dir "$Name.exe"
        if (Test-Path $candidate) {
            $env:PATH = "$dir;$env:PATH"
            return $candidate
        }
    }
    $cmd = Get-Command $Name -ErrorAction SilentlyContinue
    if ($cmd -and ($cmd.Source -notmatch "msys2|devkitPro")) { return $cmd.Source }
    return $null
}

Write-Host "=== Checking Windows x64 build dependencies ===" -ForegroundColor Cyan

# 1. Visual Studio / Windows SDK environment first (vcvars64.bat resets PATH)
if (-not $env:INCLUDE -or -not $env:LIB) {
    $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
    if (Test-Path $vswhere) {
        $vsPath = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
        if ($vsPath) {
            $vcvars = Join-Path $vsPath "VC\Auxiliary\Build\vcvars64.bat"
            if (Test-Path $vcvars) {
                Write-Host "[..] Importing MSVC/Windows SDK x64 environment from $vcvars" -ForegroundColor Yellow
                & $env:ComSpec /c "`"$vcvars`" && set" | ForEach-Object {
                    if ($_ -match "^([^=]+)=(.*)$") {
                        [System.Environment]::SetEnvironmentVariable($matches[1], $matches[2], "Process")
                    }
                }
            }
        }
    }
}

$missing = @()
if (-not $env:INCLUDE -or -not $env:LIB) {
    $missing += "Visual Studio 2022 C++ x64 / Windows SDK environment (run from x64 Native Tools prompt or install VS Build Tools)"
} else {
    Write-Host "[OK] MSVC/Windows SDK x64 environment loaded" -ForegroundColor Green
}

# 2. CMake, Ninja, clang-cl (prepend after vcvars64 so LLVM\bin stays on PATH)
# every Visual Studio install (any edition or folder) is searched too, not only the usual paths
$vsRoots = @()
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
if (Test-Path $vswhere) { $vsRoots = @(& $vswhere -all -products * -property installationPath) | Where-Object { $_ } }
$vsCmake = @($vsRoots | ForEach-Object { Join-Path $_ "Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin" })
$vsNinja = @($vsRoots | ForEach-Object { Join-Path $_ "Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja" })
$vsLlvm  = @($vsRoots | ForEach-Object { Join-Path $_ "VC\Tools\Llvm\x64\bin" })
$cmake   = Test-Tool "cmake"    @($vsCmake + @(
    "C:\Program Files\CMake\bin",
    "C:\Program Files\Microsoft Visual Studio\2022\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin",
    "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin"
))
$ninja   = Test-Tool "ninja"    @($vsNinja + @(
    "C:\Program Files\Microsoft Visual Studio\2022\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja",
    "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja"
))
$clangCl = Test-Tool "clang-cl" @(@("C:\Program Files\LLVM\bin") + $vsLlvm + @(
    "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Tools\Llvm\x64\bin",
    "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Tools\Llvm\x64\bin"
))

if (-not $cmake)   { $missing += "cmake (>= 3.24)" }   else { Write-Host "[OK] cmake:    $cmake" -ForegroundColor Green }
if (-not $ninja)   { $missing += "ninja" }            else { Write-Host "[OK] ninja:    $ninja" -ForegroundColor Green }
if (-not $clangCl) { $missing += "clang-cl (LLVM)" }  else { Write-Host "[OK] clang-cl: $clangCl" -ForegroundColor Green }

# 3. vcpkg
$vcpkgRoot = @($env:VCPKG_ROOT, $env:VCPKG_INSTALLATION_ROOT, "C:\vcpkg", "C:\src\vcpkg", "$env:USERPROFILE\vcpkg") |
    Where-Object { $_ -and (Test-Path (Join-Path $_ "vcpkg.exe")) } |
    Select-Object -First 1

if (-not $vcpkgRoot) {
    $vcpkgCmd = Get-Command "vcpkg" -ErrorAction SilentlyContinue
    if ($vcpkgCmd) { $vcpkgRoot = Split-Path $vcpkgCmd.Source -Parent }
}

if (-not $vcpkgRoot) {
    $missing += "vcpkg (set VCPKG_ROOT or install to C:\vcpkg)"
} else {
    $env:VCPKG_ROOT = $vcpkgRoot
    $vcpkgExe = Join-Path $vcpkgRoot "vcpkg.exe"
    $toolchain = Join-Path $vcpkgRoot "scripts\buildsystems\vcpkg.cmake"
    Write-Host "[OK] vcpkg:    $vcpkgRoot" -ForegroundColor Green

    # 4. Check/install x64-windows ports (manifest mode via vcpkg.json, or classic mode)
    $manifest = Join-Path $PSScriptRoot "vcpkg.json"
    if (Test-Path $manifest) {
        Write-Host "[OK] vcpkg.json manifest found (CMake will provision sdl3, ffmpeg, libvpx for x64-windows)" -ForegroundColor Green
        if (-not $env:VCPKG_DOWNLOADS -and ($vcpkgRoot -like "$env:ProgramFiles*")) {
            $env:VCPKG_DOWNLOADS = Join-Path $env:LOCALAPPDATA "vcpkg\downloads"
            New-Item -ItemType Directory -Force -Path $env:VCPKG_DOWNLOADS | Out-Null
        }
        # Ensure shallow vcpkg clones have the manifest's builtin-baseline commit
        if (Test-Path (Join-Path $vcpkgRoot ".git\shallow")) {
            try {
                $vcpkgJson = Get-Content $manifest -Raw | ConvertFrom-Json
                $baseline = $vcpkgJson.'builtin-baseline'
                if ($baseline) {
                    & git -C $vcpkgRoot cat-file -e "$baseline^{commit}" 2>$null
                    if ($LASTEXITCODE -ne 0) {
                        Write-Host "Fetching vcpkg baseline $baseline..." -ForegroundColor Yellow
                        & git -C $vcpkgRoot fetch --depth 1 origin $baseline 2>&1 | Out-Null
                    }
                }
            } catch {}
        }
    } else {
        $prevEAP = $ErrorActionPreference
        $ErrorActionPreference = "Continue"
        $installed = (& $vcpkgExe list 2>&1) | Out-String
        $ErrorActionPreference = $prevEAP
        $requiredPorts = @(
            @{ Name = "sdl3";   Spec = "sdl3:x64-windows";                                      Pattern = "sdl3:x64-windows" },
            @{ Name = "ffmpeg"; Spec = "ffmpeg[avcodec,avformat,swresample,swscale]:x64-windows"; Pattern = "ffmpeg:x64-windows" },
            @{ Name = "libvpx"; Spec = "libvpx:x64-windows";                                    Pattern = "libvpx:x64-windows" }
        )

        $missingPorts = @()
        foreach ($p in $requiredPorts) {
            if ($installed -match [regex]::Escape($p.Pattern)) {
                Write-Host "[OK] port:     $($p.Pattern)" -ForegroundColor Green
            } else {
                Write-Host "[!!] missing:  $($p.Spec)" -ForegroundColor Red
                $missingPorts += $p.Spec
            }
        }

        if ($missingPorts.Count -gt 0) {
            if ($InstallVcpkgPackages) {
                Write-Host "Installing missing vcpkg packages..." -ForegroundColor Yellow
                & $vcpkgExe install $missingPorts
                if ($LASTEXITCODE -ne 0) { throw "vcpkg install failed." }
            } else {
                $missing += "vcpkg ports ($($missingPorts -join ', ')) -- re-run with -InstallVcpkgPackages"
            }
        }
    }
}

if ($missing.Count -gt 0) {
    Write-Host "`nMissing prerequisites:" -ForegroundColor Red
    $missing | ForEach-Object { Write-Host "  - $_" -ForegroundColor Red }
    exit 1
}

# 5. Configure & Build win-x64 preset
if ($Clean -and (Test-Path "build\obj\win-x64")) {
    Remove-Item -Recurse -Force "build\obj\win-x64"
}

# Native tools write warnings to stderr; with "Stop" PowerShell would abort on the first one (for example when
# the output is redirected). Run them with "Continue" and keep a copy of everything in build.log.
$ErrorActionPreference = "Continue"
$log = Join-Path $PSScriptRoot "build.log"

Write-Host "`n=== Configuring win-x64 preset ===" -ForegroundColor Cyan
& cmake --preset win-x64 -DCMAKE_TOOLCHAIN_FILE="$toolchain" -DCMAKE_MAKE_PROGRAM="$ninja" 2>&1 | ForEach-Object { "$_" } | Tee-Object -FilePath $log
$rc = $LASTEXITCODE
if ($rc -ne 0) { Write-Host "Configure failed ($rc); see $log" -ForegroundColor Red; exit $rc }

Write-Host "`n=== Building win-x64 preset ===" -ForegroundColor Cyan
& cmake --build --preset win-x64 -- -k 0 2>&1 | ForEach-Object { "$_" } | Tee-Object -FilePath $log -Append
$rc = $LASTEXITCODE
if ($rc -ne 0) { Write-Host "Build failed ($rc); errors are in $log (search for 'error:')" -ForegroundColor Red; exit $rc }

# 6. The portable game folder: build\win-x64 holds only what the game needs to run (the program, its DLLs, the
# shipped data and mods). The compiler's files stay in build\obj\win-x64. Folders the player's game creates there
# (main and zone with the imported game files, launcher settings, players) are left alone.
$obj = Join-Path $PSScriptRoot "build\obj\win-x64"
$run = Join-Path $PSScriptRoot "build\win-x64"
New-Item -ItemType Directory -Force -Path $run | Out-Null
# leftovers of an earlier update (files that were in use then)
Get-ChildItem -Path $run -Filter *.old -File -ErrorAction SilentlyContinue | Remove-Item -Force -ErrorAction SilentlyContinue
$stageFailed = $false
Get-ChildItem -Path $obj -File | Where-Object { $_.Extension -in ".exe", ".dll" } | ForEach-Object {
    $src  = $_.FullName
    $dest = Join-Path $run $_.Name
    try { [System.IO.File]::Copy($src, $dest, $true) }
    catch {
        # in use (the launcher that runs this update is BO1Zombies.exe and has these DLLs loaded): a file in use can
        # be renamed, so move it aside and copy the new one in; if that fails too, put the old one back
        $old = "$dest.old"
        try {
            if (Test-Path $old) { Remove-Item -Force $old -ErrorAction SilentlyContinue }
            [System.IO.File]::Move($dest, $old)
            [System.IO.File]::Copy($src, $dest, $true)
        } catch {
            if (-not (Test-Path $dest) -and (Test-Path $old)) { [System.IO.File]::Move($old, $dest) }
            Write-Host "Could not install $($_.Exception.Message)" -ForegroundColor Red
            $script:stageFailed = $true
        }
    }
    if (-not (Test-Path $dest)) { $script:stageFailed = $true }
}
if ($stageFailed) { Write-Host "Copying the game into build\win-x64 failed (see above)" -ForegroundColor Red; exit 3 }
# the Visual C++ runtime next to the game (Microsoft's app-local deployment), so the folder runs on a PC without the
# VC++ Redistributable installed
if ($env:VCToolsRedistDir) {
    $crt = Get-ChildItem -Path (Join-Path $env:VCToolsRedistDir "x64") -Directory -Filter "Microsoft.VC*.CRT" -ErrorAction SilentlyContinue |
        Select-Object -First 1
    if ($crt) {
        Get-ChildItem -Path $crt.FullName -Filter *.dll | ForEach-Object {
            try { [System.IO.File]::Copy($_.FullName, (Join-Path $run $_.Name), $true) } catch { }
        }
    } else { Write-Host "[!!] Visual C++ runtime DLLs not found under $env:VCToolsRedistDir" -ForegroundColor Yellow }
}
foreach ($f in @("localization.txt")) {
    $srcFile = Join-Path $PSScriptRoot $f
    if (Test-Path $srcFile) { Copy-Item -Force $srcFile (Join-Path $run $f) }
}
foreach ($pair in @(@("data\main", "main"), @("mods", "mods"))) {
    $from = Join-Path $PSScriptRoot $pair[0]
    if (Test-Path $from) {
        $to = Join-Path $run $pair[1]
        New-Item -ItemType Directory -Force -Path $to | Out-Null
        Copy-Item -Recurse -Force (Join-Path $from "*") $to
    }
}
# DXVK (Direct3D 9 on Vulkan) for r_backend dxvk: the official release, downloaded once into build\obj and staged as
# dxvk\d3d9.dll (the game loads it from there only when that renderer is chosen)
$dxvkVersion = "2.6.1"
$dxvkCache = Join-Path $PSScriptRoot "build\obj\dxvk-$dxvkVersion"
$dxvkDll = Join-Path $dxvkCache "x64\d3d9.dll"
if (-not (Test-Path $dxvkDll)) {
    Write-Host "[..] Downloading DXVK $dxvkVersion (Vulkan renderer)" -ForegroundColor Yellow
    try {
        $tgz = Join-Path $PSScriptRoot "build\obj\dxvk-$dxvkVersion.tar.gz"
        [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
        Invoke-WebRequest -UseBasicParsing -Uri "https://github.com/doitsujin/dxvk/releases/download/v$dxvkVersion/dxvk-$dxvkVersion.tar.gz" -OutFile $tgz
        # Windows' own tar (bsdtar): a GNU tar first on PATH (Git's) reads "C:\..." as a remote host
        $tarExe = Join-Path $env:SystemRoot "System32\tar.exe"
        if (Test-Path $tarExe) { & $tarExe -xzf $tgz -C (Join-Path $PSScriptRoot "build\obj") }
        else { & tar --force-local -xzf $tgz -C (Join-Path $PSScriptRoot "build\obj") }
        Remove-Item -Force $tgz -ErrorAction SilentlyContinue
        if (-not (Test-Path $dxvkDll)) { throw "the archive has no x64\d3d9.dll" }
    } catch {
        $msg = "[!!] DXVK download failed: the Vulkan (DXVK) renderer falls back to Direct3D 9 ($_)"
        Write-Host $msg -ForegroundColor Yellow
        $msg | Out-File -Append -FilePath $log
    }
}
# the patched build (tools\windows\build_dxvk.ps1: background shader compiles for r_asyncShaders) when the tools for it
# are installed; otherwise the official release above
$dxvkKind = "official"
try {
    $patched = & (Join-Path $PSScriptRoot "tools\windows\build_dxvk.ps1") -Version $dxvkVersion `
        -ObjDir (Join-Path $PSScriptRoot "build\obj") -Ninja $ninja | Select-Object -Last 1
    if ($LASTEXITCODE -eq 0 -and $patched -and (Test-Path $patched)) { $dxvkDll = $patched; $dxvkKind = "patched" }
} catch {
    Write-Host "[!!] Patched DXVK build skipped: $_" -ForegroundColor Yellow
}
if (Test-Path $dxvkDll) {
    $dxvkDir = Join-Path $run "dxvk"
    New-Item -ItemType Directory -Force -Path $dxvkDir | Out-Null
    try { [System.IO.File]::Copy($dxvkDll, (Join-Path $dxvkDir "d3d9.dll"), $true) } catch { Write-Host "[!!] dxvk\d3d9.dll is in use: kept the old one" -ForegroundColor Yellow }
    "DXVK $dxvkVersion (https://github.com/doitsujin/dxvk, zlib licence): Direct3D 9 on Vulkan, used when Renderer is Vulkan (DXVK)." |
        Set-Content -Encoding ascii (Join-Path $dxvkDir "README.txt")
    Write-Host "[OK] DXVK $dxvkVersion ($dxvkKind) staged (dxvk\d3d9.dll)" -ForegroundColor Green
}
git -C $PSScriptRoot rev-parse HEAD 2>$null | Set-Content -Encoding ascii (Join-Path $run "SOURCE_COMMIT")
Write-Host "Build OK: build\win-x64\BO1Zombies.exe (portable folder)" -ForegroundColor Green
exit 0