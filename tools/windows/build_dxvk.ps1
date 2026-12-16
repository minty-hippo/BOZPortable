#Requires -Version 5.1
# BOZportable: builds DXVK (Direct3D 9 on Vulkan) from source with the patches in tools\windows\dxvk-patches (background
# pipeline compiles for r_asyncShaders, with their progress for the in-game bar). Called by build-win64.ps1 from the
# MSVC x64 environment. Writes the path of the built d3d9.dll on success; on any failure it says why and writes
# nothing, and build-win64.ps1 stages the official DXVK release instead (shaders are then compiled as first drawn).
#
# Needs: Python 3 (meson is downloaded), Git, Ninja, the Vulkan SDK's glslangValidator, MSVC (cl).
param(
    [Parameter(Mandatory = $true)][string]$Version,
    [Parameter(Mandatory = $true)][string]$ObjDir,
    [string]$Ninja = ""
)
# native tools report progress on stderr, which Windows PowerShell 5.1 turns into errors: exit codes are checked
$ErrorActionPreference = "Continue"
$repo = Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
$patchDir = Join-Path $PSScriptRoot "dxvk-patches"
$patches = @(Get-ChildItem -Path $patchDir -Filter "*.patch" | Sort-Object Name)

# a build per version and patch set (a changed patch builds again)
$sha = [System.Security.Cryptography.SHA1]::Create()
$all = ($patches | ForEach-Object { Get-Content -Raw $_.FullName }) -join "`n"
$key = ([BitConverter]::ToString($sha.ComputeHash([Text.Encoding]::UTF8.GetBytes("$Version`n$all"))) -replace "-", "").Substring(0, 12).ToLower()
$out = Join-Path $ObjDir "dxvk-$Version-bo1-$key"
$dll = Join-Path $out "d3d9.dll"
if (Test-Path $dll) { Write-Output $dll; exit 0 }

function Find-Exe([string]$name, [string[]]$dirs) {
    foreach ($d in $dirs) { if ($d -and (Test-Path (Join-Path $d "$name.exe"))) { return (Join-Path $d "$name.exe") } }
    $c = Get-Command $name -ErrorAction SilentlyContinue
    if ($c) { return $c.Source }
    return $null
}

try {
    # tools
    $python = $null
    $pyCandidates = @()
    foreach ($p in @("python", "python3", "py")) {
        $c = Get-Command $p -ErrorAction SilentlyContinue
        if ($c -and $c.Source -notmatch "WindowsApps") { $pyCandidates += $c.Source }
    }
    foreach ($root in @("$env:LOCALAPPDATA\Programs\Python", "$env:ProgramFiles", "C:\")) {
        if ($root -and (Test-Path $root)) {
            Get-ChildItem -Path $root -Directory -Filter "Python*" -ErrorAction SilentlyContinue | Sort-Object Name -Descending | ForEach-Object {
                $exe = Join-Path $_.FullName "python.exe"
                if (Test-Path $exe) { $pyCandidates += $exe }
            }
        }
    }
    foreach ($cand in $pyCandidates) {
        & $cand -c "import sys; sys.exit(0 if sys.version_info >= (3,7) else 1)" 2>&1 | Out-Null
        if ($LASTEXITCODE -eq 0) { $python = $cand; break }
    }
    if (-not $python) { throw "Python 3 not found (install Python 3 to build the patched DXVK)" }
    $git = Find-Exe "git" @("C:\Program Files\Git\cmd")
    if (-not $git) { throw "Git not found" }
    $sdkBins = @()
    if ($env:VULKAN_SDK) { $sdkBins += (Join-Path $env:VULKAN_SDK "Bin") }
    if (Test-Path "C:\VulkanSDK") {
        $sdkBins += @(Get-ChildItem "C:\VulkanSDK" -Directory | Sort-Object Name -Descending | ForEach-Object { Join-Path $_.FullName "Bin" })
    }
    $glslang = Find-Exe "glslangValidator" $sdkBins
    if (-not $glslang) { throw "glslangValidator not found (install the Vulkan SDK)" }
    $env:PATH = "$(Split-Path $glslang -Parent);$env:PATH"
    if ($Ninja) { $env:PATH = "$(Split-Path $Ninja -Parent);$env:PATH" }
    if (-not (Get-Command cl -ErrorAction SilentlyContinue)) { throw "the MSVC compiler (cl) is not on PATH" }

    $work = Join-Path $ObjDir "dxvk-src"
    New-Item -ItemType Directory -Force -Path $work -ErrorAction Stop | Out-Null

    # meson (pure Python: the release archive is run as is)
    $mesonVersion = "1.6.1"
    $mesonDir = Join-Path $work "meson-$mesonVersion"
    if (-not (Test-Path (Join-Path $mesonDir "meson.py"))) {
        Write-Host "[..] Downloading meson $mesonVersion" -ForegroundColor Yellow
        [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
        $tgz = Join-Path $work "meson.tar.gz"
        Invoke-WebRequest -UseBasicParsing -Uri "https://github.com/mesonbuild/meson/releases/download/$mesonVersion/meson-$mesonVersion.tar.gz" -OutFile $tgz -ErrorAction Stop
        $tarExe = Join-Path $env:SystemRoot "System32\tar.exe"
        & $tarExe -xzf $tgz -C $work 2>&1 | Out-Null
        Remove-Item -Force $tgz -ErrorAction SilentlyContinue
        if (-not (Test-Path (Join-Path $mesonDir "meson.py"))) { throw "the meson download could not be unpacked" }
    }
    $meson = Join-Path $mesonDir "meson.py"

    # DXVK source at the release tag with its submodules, patched
    $src = Join-Path $work "dxvk-$key"
    if (Test-Path $src) { Remove-Item -Recurse -Force $src -ErrorAction SilentlyContinue }
    Write-Host "[..] Fetching DXVK $Version source" -ForegroundColor Yellow
    & $git -c advice.detachedHead=false clone --quiet --depth 1 --recursive --shallow-submodules --branch "v$Version" "https://github.com/doitsujin/dxvk.git" $src 2>&1 | Out-Null
    if ($LASTEXITCODE -ne 0) { throw "git clone failed ($LASTEXITCODE)" }
    foreach ($p in $patches) {
        & $git -C $src apply --ignore-whitespace --whitespace=nowarn $p.FullName 2>&1 | Out-Null
        if ($LASTEXITCODE -ne 0) { throw "patch $($p.Name) did not apply" }
    }

    # build (d3d9 only)
    $bld = Join-Path $work "build-$key"
    if (Test-Path $bld) { Remove-Item -Recurse -Force $bld -ErrorAction SilentlyContinue }
    Write-Host "[..] Building DXVK $Version (patched) with MSVC" -ForegroundColor Yellow
    $log = Join-Path $work "build-$key.log"
    & $python $meson setup $bld $src --backend ninja --buildtype release `
        -Denable_d3d9=true -Denable_d3d8=false -Denable_d3d10=false -Denable_d3d11=false -Denable_dxgi=false *>&1 |
        Tee-Object -FilePath $log | Out-Null
    if ($LASTEXITCODE -ne 0) { throw "meson setup failed (see $log)" }
    & $python $meson compile -C $bld *>&1 | Tee-Object -FilePath $log -Append | Out-Null
    if ($LASTEXITCODE -ne 0) { throw "the DXVK build failed (see $log)" }
    $built = Join-Path $bld "src\d3d9\d3d9.dll"
    if (-not (Test-Path $built)) { throw "no d3d9.dll was built (see $log)" }

    New-Item -ItemType Directory -Force -Path $out | Out-Null
    Copy-Item -Force $built $dll
    Remove-Item -Recurse -Force $src, $bld -ErrorAction SilentlyContinue
    Write-Host "[OK] DXVK $Version built with the BOZportable patches" -ForegroundColor Green
    Write-Output $dll
    exit 0
} catch {
    Write-Host "[!!] Patched DXVK not built: $_ (the official DXVK is used; shaders are compiled as first drawn)" -ForegroundColor Yellow
    exit 1
}
