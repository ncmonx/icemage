#requires -Version 5
# release-win.ps1 - build + package + upload the Windows binary to its GH release.
#
# Why this exists: CI auto-builds Linux + macOS on tag push, but Windows is built
# locally (MSVC + sccache + Vulkan). This script makes the local half a ONE-LINER
# and guarantees the uploaded EXE's --version matches the tag (catches the
# "shipped stale binary" class of bug before upload).
#
# Version is read from src/core/version.hpp (the single C++ source of truth) -
# NOT from a param - so the zip name + tag can never drift from the compiled EXE.
#
# Usage:
#   pwsh -File scripts/release-win.ps1                 # build + package + upload to v<ver>
#   pwsh -File scripts/release-win.ps1 -NoBuild        # package + upload an already-built EXE
#   pwsh -File scripts/release-win.ps1 -NoUpload       # build + package only (no gh upload)
#   pwsh -File scripts/release-win.ps1 -Repo ncmonx/icemage
#   pwsh -File scripts/release-win.ps1 -RequireSign    # abort if no signing cert
# Signing: scripts/sign-win.ps1 (cert via ICMG_SIGN_THUMBPRINT or ICMG_SIGN_PFX);
# without a cert the release still ships, UNSIGNED, with a warning.
param(
    [switch]$NoBuild,
    [switch]$NoUpload,
    [switch]$RequireSign,
    [string]$Repo = 'ncmonx/icemage'
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
Set-Location $root

# --- version: single source of truth = src/core/version.hpp -------------------
$verLine = Get-Content 'src\core\version.hpp' | Select-String 'ICMG_VERSION\s*=\s*"' | Select-Object -First 1
if (-not $verLine) { throw 'cannot find ICMG_VERSION in src/core/version.hpp' }
$Version = ([regex]::Match($verLine.Line, '"([^"]+)"')).Groups[1].Value
Write-Host "version.hpp -> $Version" -ForegroundColor Cyan

# sanity: CMakeLists + .rc must agree (else build name/EXE drift)
$cmakeVer = ([regex]::Match((Get-Content 'CMakeLists.txt' -Raw), 'project\(icmg VERSION (\d+\.\d+\.\d+)')).Groups[1].Value
$rcVer    = ([regex]::Match((Get-Content 'src\icmg.rc'    -Raw), 'VALUE "FileVersion",\s+"([^"]+)"')).Groups[1].Value
if ($cmakeVer -ne $Version -or $rcVer -ne $Version) {
    throw "version drift: version.hpp=$Version CMakeLists=$cmakeVer icmg.rc=$rcVer. Run: pwsh scripts/bump-version.ps1 $Version"
}
Write-Host "CMakeLists + icmg.rc agree ($Version)" -ForegroundColor Green

# --- build --------------------------------------------------------------------
if (-not $NoBuild) {
    Write-Host "building (build.ps1 -Reconfigure)..." -ForegroundColor Cyan
    & pwsh -NoProfile -File (Join-Path $root 'build.ps1') -Reconfigure
    if ($LASTEXITCODE -ne 0) { throw "build.ps1 failed (exit $LASTEXITCODE)" }
}

# --- locate built EXE ---------------------------------------------------------
$bd = 'C:\icmg-build\build-msvc-full'      # build.ps1 binaryDir (off-D: clutter)
$exe = @("$root\build-msvc-full\Release\icmg.exe", "$bd\Release\icmg.exe", "$bd\icmg.exe") |
    Where-Object { Test-Path $_ } | Select-Object -First 1
if (-not $exe) { throw "icmg.exe not found - build first (omit -NoBuild)" }

# --- guard: EXE --version MUST match $Version (the whole point) ----------------
$pkg = "C:\Temp\icmg-pkg-$Version"
if (Test-Path $pkg) { Remove-Item $pkg -Recurse -Force }
New-Item -ItemType Directory $pkg | Out-Null
Copy-Item $exe "$pkg\icmg.exe" -Force

# DLL bundle (MSVC + ONNX + llama/ggml + Vulkan). Layout per build.ps1:
foreach ($d in 'libwinpthread-1.dll','onnxruntime.dll','onnxruntime_providers_shared.dll') {
    if (Test-Path "$bd\$d") { Copy-Item "$bd\$d" $pkg }
}
Get-ChildItem "$bd\bin\*.dll" -EA SilentlyContinue | Copy-Item -Destination $pkg   # ggml*, llama
if (Test-Path 'C:\Windows\System32\vulkan-1.dll') { Copy-Item 'C:\Windows\System32\vulkan-1.dll' $pkg }

# WASM runtime DLLs (wasmtime + its libzstd dep). build.ps1 drops these next to the
# raw build-dir exe; ship them so WASM skills/extractors work out-of-the-box (else
# the runtime dynamically no-ops - filters/extractors silently unavailable on end-user boxes).
$exeDir = Split-Path $exe -Parent
foreach ($d in 'wasmtime.dll','libzstd.dll') {
    $src = @("$exeDir\$d", "$bd\$d", "$bd\Release\$d") | Where-Object { Test-Path $_ } | Select-Object -First 1
    if ($src) { Copy-Item $src $pkg -Force } else { Write-Host "WARN: $d not found (WASM runtime will be unavailable in this bundle)" -ForegroundColor Yellow }
}

# --- dependency gate: every DLL the package needs must be IN the package ----------
# (libcrypto-3-x64.dll for SQLCipher, VC runtime, ...). Missing ones are pulled only
# from trusted dirs (build output, vcpkg, VC\Redist); anything still missing fails
# the release. v2.33.x-v2.34.1 shipped without libcrypto + VC runtime.
$vcpkgBin = Join-Path $(if ($env:ICMG_VCPKG_ROOT) { $env:ICMG_VCPKG_ROOT } else { 'C:\vcpkg\installed\x64-windows' }) 'bin'
& pwsh -NoProfile -File (Join-Path $PSScriptRoot 'check-win-deps.ps1') -Dir $pkg `
    -Resolve (@($exeDir, $bd, $vcpkgBin) -join ',') -WithVcRedist
if ($LASTEXITCODE -ne 0) { throw "dependency gate failed (check-win-deps.ps1 exit $LASTEXITCODE) - see MISSING lines above" }

# --- Authenticode sign (before the version check + zip, so both see the signed bytes)
$toSign = @(Get-ChildItem $pkg -Include *.exe, *.dll -Recurse | ForEach-Object FullName)
$signArgs = @('-NoProfile', '-File', (Join-Path $PSScriptRoot 'sign-win.ps1'), '-Files', ($toSign -join ','))
if ($RequireSign) { $signArgs += '-Require' }
& pwsh @signArgs
if ($LASTEXITCODE -ne 0) { throw "signing failed (sign-win.ps1 exit $LASTEXITCODE)" }

# verify version from the PACKAGED exe (DLLs colocated) with a CLEAN PATH, so a DLL
# that only exists on this box (~/bin, msys64, PHP, ...) cannot hide a missing one.
$savedPath = $env:PATH
$env:PATH = "$env:WINDIR\System32;$env:WINDIR"
Push-Location $pkg
try { $reported = (& '.\icmg.exe' --version 2>&1 | Select-Object -First 1); $verExit = $LASTEXITCODE }
finally { Pop-Location; $env:PATH = $savedPath }
if ($verExit -eq -1073741515) { throw "packaged icmg.exe cannot start: STATUS_DLL_NOT_FOUND (0xC0000135) with a clean PATH" }
Write-Host "packaged exe reports: $reported" -ForegroundColor Cyan
if ($reported -notmatch [regex]::Escape($Version)) {
    throw "STALE BINARY: exe reports '$reported' but expected $Version. Rebuild with -Reconfigure (version.hpp TU must recompile)."
}
Write-Host "version match OK" -ForegroundColor Green

# --- zip + sha256 -------------------------------------------------------------
$zip = "C:\Temp\icmg-$Version-win-x64.zip"
if (Test-Path $zip) { Remove-Item $zip -Force }
Compress-Archive -Path "$pkg\*" -DestinationPath $zip
$hash = (Get-FileHash $zip -Algorithm SHA256).Hash.ToLower()
$sha = "$zip.sha256"
[IO.File]::WriteAllText($sha, "$hash  icmg-$Version-win-x64.zip", [Text.ASCIIEncoding]::new())
Write-Host "zip: $zip" -ForegroundColor Green
Write-Host "sha256: $hash" -ForegroundColor Green
Get-ChildItem $pkg | Select-Object Name | Format-Table -HideTableHeaders

# --- upload -------------------------------------------------------------------
if ($NoUpload) {
    Write-Host "skip upload (-NoUpload). Artifacts staged at $zip" -ForegroundColor Yellow
    return
}
$tag = "v$Version"
Write-Host "uploading to $Repo $tag (--clobber)..." -ForegroundColor Cyan
& gh release upload $tag $zip $sha --repo $Repo --clobber
if ($LASTEXITCODE -ne 0) { throw "gh release upload failed (exit $LASTEXITCODE) - does release $tag exist?" }
Write-Host "uploaded $tag win-x64 zip + sha256." -ForegroundColor Green
& gh release view $tag --repo $Repo --json assets --jq '.assets[].name'

# --- auto-prune temp release scratch (keep latest 2 versions) -----------------
# Each release writes icmg-pkg-* / icmg-*.zip(.sha256) into the temp staging dir;
# without this they accumulate (hundreds over time). Keep the two newest versions'
# artifacts, drop older ones. Never touch icmg-public / icmg-wire (live infra).
# Best-effort: a cleanup failure must never fail the release.
try {
    $tmpRoot  = Split-Path $zip -Parent
    $keepDirs = @('icmg-public','icmg-wire')
    $rel = Get-ChildItem $tmpRoot -Force -ErrorAction SilentlyContinue | Where-Object {
        ($keepDirs -notcontains $_.Name) -and ($_.Name -match '^icmg(-pkg)?-\d+\.\d+\.\d+')
    }
    $keep = $rel | ForEach-Object { if ($_.Name -match '(\d+\.\d+\.\d+)') { $Matches[1] } } |
            Sort-Object { [version]$_ } -Unique -Descending | Select-Object -First 2
    $rel | Where-Object { ($_.Name -match '(\d+\.\d+\.\d+)') -and ($keep -notcontains $Matches[1]) } |
        Remove-Item -Recurse -Force -ErrorAction SilentlyContinue
    Write-Host "temp prune: kept versions $($keep -join ', ')" -ForegroundColor DarkGray
} catch { Write-Host "temp prune skipped: $_" -ForegroundColor DarkGray }
