#requires -Version 5
# check-win-deps.ps1 - make sure every DLL a packaged exe/dll needs is either in
# the package or a real OS DLL, BEFORE the zip is uploaded.
#
# Why: v2.33.x-v2.34.1 zips shipped without libcrypto-3-x64.dll (SQLCipher's
# OpenSSL) and without the VC runtime. icmg.exe then died with
# STATUS_DLL_NOT_FOUND on clean machines, while the release box ran fine because
# those DLLs happened to sit on its PATH.
#
# Rules (per dependency of every *.exe / *.dll in -Dir):
#   in the package                   -> ok
#   api-ms-win-* / ext-ms-win-*      -> ok (OS API sets)
#   VC redist (msvcp/vcruntime/...)  -> MUST be in the package (not OS)
#   present in System32              -> ok (OS DLL)
#   anything else                    -> MISSING
# -Resolve <dirs>: copy MISSING DLLs from these trusted dirs (first hit wins),
# repeat until stable. Never resolves from PATH, ~/bin or System32.
#
# Usage:
#   pwsh -File scripts/check-win-deps.ps1 -Dir C:\Temp\icmg-pkg-2.34.2
#   pwsh -File scripts/check-win-deps.ps1 -Dir <pkg> -Resolve 'C:\vcpkg\...\bin,<redist>'
# Exit: 0 all resolved, 1 MISSING deps (lines "MISSING: x (needed by y)"), 2 setup error.
param(
    [Parameter(Mandatory)][string]$Dir,
    [string[]]$Resolve = @(),
    [switch]$WithVcRedist
)
$ErrorActionPreference = 'Stop'
$Resolve = @($Resolve | ForEach-Object { $_ -split ',' } | Where-Object { $_ })

# --- constants (single place) -------------------------------------------------
$ApiSetRegex   = '^(api|ext)-ms-win-'
$RedistRegex   = '^(msvcp|vcruntime|vcomp|concrt|vccorlib)\d'
$System32      = Join-Path $env:WINDIR 'System32'
$DumpbinGlob   = 'VC\Tools\MSVC\*\bin\Hostx64\x64\dumpbin.exe'
$VsWhere       = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$RedistGlob    = 'VC\Redist\MSVC\*\x64\Microsoft.VC*.*'   # CRT + OpenMP (app-local deploy is allowed)
$MaxPasses     = 10

function Get-VsRoots {
    $roots = @()
    if (Test-Path $VsWhere) { $roots += & $VsWhere -latest -prerelease -products * -property installationPath }
    $roots += Get-ChildItem "$env:ProgramFiles\Microsoft Visual Studio\*\*" -Directory -ErrorAction SilentlyContinue | ForEach-Object FullName
    return $roots | Where-Object { $_ } | Select-Object -Unique
}

# Newest VC redist CRT + OpenMP folders of the first VS install that has them.
function Get-VcRedistDirs {
    foreach ($r in Get-VsRoots) {
        $dirs = Get-ChildItem (Join-Path $r $RedistGlob) -Directory -ErrorAction SilentlyContinue |
            Where-Object { $_.Name -match '\.(CRT|OpenMP)$' } |
            Sort-Object { [version]($_.Parent.Parent.Name -replace '[^\d.]', '') } -Descending
        if ($dirs) {
            $newest = $dirs[0].Parent.Parent.Name
            return @($dirs | Where-Object { $_.Parent.Parent.Name -eq $newest } | ForEach-Object FullName)
        }
    }
    return @()
}

function Find-Dumpbin {
    $onPath = Get-Command dumpbin.exe -ErrorAction SilentlyContinue
    if ($onPath) { return $onPath.Source }
    foreach ($r in Get-VsRoots) {
        $hit = Get-ChildItem (Join-Path $r $DumpbinGlob) -ErrorAction SilentlyContinue |
            Sort-Object FullName -Descending | Select-Object -First 1
        if ($hit) { return $hit.FullName }
    }
    return $null
}

function Get-Deps([string]$dumpbin, [string]$file) {
    & $dumpbin /nologo /dependents $file |
        Where-Object { $_ -match '^\s+(\S+\.dll)\s*$' } | ForEach-Object { $Matches[1] }
}

# Returns @{ dll(lower) = 'needed-by' } for every unresolved dependency.
function Get-Missing([string]$dumpbin) {
    $have = @{}
    Get-ChildItem $Dir -File | ForEach-Object { $have[$_.Name.ToLower()] = $true }
    $missing = [ordered]@{}
    foreach ($bin in Get-ChildItem $Dir -File -Include *.exe, *.dll -Recurse) {
        foreach ($dep in Get-Deps $dumpbin $bin.FullName) {
            $d = $dep.ToLower()
            if ($have.ContainsKey($d)) { continue }
            if ($d -match $ApiSetRegex) { continue }
            if (($d -notmatch $RedistRegex) -and (Test-Path (Join-Path $System32 $d))) { continue }
            if (-not $missing.Contains($d)) { $missing[$d] = $bin.Name }
        }
    }
    return $missing
}

if (-not (Test-Path $Dir)) { Write-Host "deps: no such dir $Dir" -ForegroundColor Red; exit 2 }
$dumpbin = Find-Dumpbin
if (-not $dumpbin) { Write-Host 'deps: dumpbin.exe not found (install VS C++ tools) - refusing to skip the gate' -ForegroundColor Red; exit 2 }
if ($WithVcRedist) {
    $vc = Get-VcRedistDirs
    if (-not $vc) { Write-Host 'deps: -WithVcRedist but no VC\Redist\MSVC folder found' -ForegroundColor Red; exit 2 }
    $Resolve += $vc
}
$Resolve = @($Resolve | Where-Object { Test-Path $_ })

for ($pass = 1; $pass -le $MaxPasses; $pass++) {
    $missing = Get-Missing $dumpbin
    if ($missing.Count -eq 0) { Write-Host 'deps: OK - every dependency is packaged or an OS DLL' -ForegroundColor Green; exit 0 }
    $added = 0
    foreach ($d in @($missing.Keys)) {
        $src = $Resolve | ForEach-Object { Join-Path $_ $d } | Where-Object { Test-Path $_ } | Select-Object -First 1
        if ($src) { Copy-Item $src $Dir -Force; Write-Host "deps: bundled $d (from $(Split-Path $src -Parent))"; $added++ }
    }
    if ($added -eq 0) { break }
}
foreach ($k in $missing.Keys) { Write-Host "MISSING: $k (needed by $($missing[$k]))" -ForegroundColor Red }
exit 1
