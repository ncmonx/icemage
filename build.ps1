#requires -Version 5
# build.ps1 ” MSVC 2026 (VS 18) ship build for icemage
# C++23, Ninja, vcpkg manifest, full features + Vulkan
#
# Usage:
#   powershell -File build.ps1                              # build icmg (default)
#   powershell -File build.ps1 -Target both                 # icmg + icmg_test
#   powershell -File build.ps1 -Target test                 # icmg_test only
#   powershell -File build.ps1 -Target both -RunTests       # build + run full ctest
#   powershell -File build.ps1 -Target both -RunTests -TestFilter "updating_lock"  # filter
#   powershell -File build.ps1 -RunTests -TestFilter ".*"   # run tests (skip build if already built)
#   powershell -File build.ps1 -Reconfigure                 # re-configure (never touches third_party)
#   powershell -File build.ps1 -ShowLog                     # dump last log, no build
#   powershell -File build.ps1 -ShowLog -Lines 50           # last N lines
#
# Logs (real-time tee, readable any time without rebuild):
#   %USERPROFILE%\.icmg\build-logs\msvc-build-latest.log
#   %USERPROFILE%\.icmg\build-logs\msvc-build-<ts>.log

param(
    [ValidateSet('icmg','test','both')] [string]$Target = 'icmg',
    [switch]$Reconfigure,
    [switch]$RunTests,      # run ctest after build (requires -Target test or both)
    [string]$TestFilter,   # ctest -R regex filter, e.g. "test_updating_lock"
    [switch]$ShowLog,
    [int]$Lines = 0
)
$ErrorActionPreference = 'Stop'

# ”” constants ””””””””””””””””””””””””””””””””””””””””””””””””””””””””””””””””””
$VS       = 'C:\Program Files\Microsoft Visual Studio\18\Enterprise'   # VS 2026
$vcvars   = "$VS\VC\Auxiliary\Build\vcvars64.bat"
$cmakeBin = "$VS\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin"
$ninjaBin = "$VS\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja"
$LogDir   = "$env:USERPROFILE\.icmg\build-logs"
$LogFile  = "$LogDir\msvc-build-latest.log"
$Jobs     = [Environment]::ProcessorCount          # auto parallel jobs

# Build dir on C:\ (not D:\) ” faster IO, no D:\ artifact clutter.
# Source stays on D:\; only compiled .obj/.exe go to C:\icmg-build\.
$BuildDir = 'C:\icmg-build\build-msvc-full'

Set-Location $PSScriptRoot

# Suppress MSYS/Git-Bash path-conversion so cmd.exe children never get a
# B:/ "insert disk" modal. Must be set BEFORE vcvars + ninja launch so
# all grandchild processes inherit these. (icmg main.cpp sets them too,
# but that only covers icmg-spawned children, not the build chain itself.)
$env:MSYS_NO_PATHCONV    = '1'
$env:MSYS2_ARG_CONV_EXCL = '*'

# ”” auto-read version from CMakeLists.txt (single source of truth) ””””””””””””
function Get-IcmgVersion {
    $line = Get-Content 'CMakeLists.txt' | Select-String 'project\(icmg VERSION' | Select-Object -First 1
    if ($line -match 'VERSION\s+([\d.]+)') { return $Matches[1] }
    return 'unknown'
}
$Version = Get-IcmgVersion

# ”” show-log shortcut ”””””””””””””””””””””””””””””””””””””””””””””””””””””””””
if ($ShowLog) {
    if (-not (Test-Path $LogFile)) { Write-Host 'No log yet.'; exit 0 }
    if ($Lines -gt 0) { Get-Content $LogFile -Tail $Lines } else { Get-Content $LogFile }
    exit 0
}

if (-not (Test-Path $vcvars)) { throw "VS 2026 not found: $vcvars" }

# ”” log setup ”””””””””””””””””””””””””””””””””””””””””””””””””””””””””””””””””
New-Item -ItemType Directory -Force $LogDir | Out-Null
$LogTs  = "$LogDir\msvc-build-$(Get-Date -Format 'yyyyMMdd-HHmmss').log"
$sw1    = [IO.StreamWriter]::new($LogFile, $false, [Text.Encoding]::UTF8)
$sw2    = [IO.StreamWriter]::new($LogTs,   $false, [Text.Encoding]::UTF8)
function logline([string]$s) { Write-Host $s; $sw1.WriteLine($s); $sw1.Flush(); $sw2.WriteLine($s); $sw2.Flush() }
function close-logs { $sw1.Close(); $sw2.Close() }

# ”” vcvars: inject VS 2026 env vars into this PS session ””””””””””””””””””””””
function Set-VcVars {
    $tmp = [IO.Path]::GetTempFileName()
    cmd /c "`"$vcvars`" >nul && set" 2>$null | Set-Content $tmp -Encoding UTF8
    Get-Content $tmp | Where-Object { $_ -match '^([^=]+)=(.*)$' } | ForEach-Object {
        $k,$v = $Matches[1], $Matches[2]
        [Environment]::SetEnvironmentVariable($k, $v, 'Process')
    }
    Remove-Item $tmp -ErrorAction SilentlyContinue
}

# ”” run command, stream output line-by-line to tee ””””””””””””””””””””””””””””
function Invoke-Build([string]$Cmd) {
    $psi = [Diagnostics.ProcessStartInfo]::new('cmd.exe', "/c $Cmd 2>&1")
    $psi.UseShellExecute        = $false
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError  = $false
    $psi.CreateNoWindow         = $true
    $p = [Diagnostics.Process]::Start($psi)
    while (-not $p.StandardOutput.EndOfStream) { logline $p.StandardOutput.ReadLine() }
    $p.WaitForExit()
    return $p.ExitCode
}

# ”” Vulkan .obj guard ”””””””””””””””””””””””””””””””””””””””””””””””””””””””””
# mul_mm.comp.cpp = 147 MB †’ MSVC C1060 (out of heap).
# If stamp missing, mark .obj newer than .cpp so ninja skips recompile.
function Protect-VulkanObjs {
    $base  = "$BuildDir\third_party\llama.cpp\ggml\src\ggml-vulkan"
    $stamp = "$base\vulkan-shaders-gen-prefix\src\vulkan-shaders-gen-stamp\vulkan-shaders-gen-build"
    if (Test-Path $stamp) { return }
    logline '[vulkan-guard] stamp missing ” skipping 147MB shader recompile'
    New-Item -ItemType File -Force $stamp | Out-Null
    $now = Get-Date; $old = $now.AddHours(-1)
    Get-ChildItem $base -Filter '*.comp.cpp'   -ErrorAction SilentlyContinue | % { $_.LastWriteTime = $old }
    Get-ChildItem "$base\CMakeFiles\ggml-vulkan.dir" -Filter '*.comp.cpp.obj' -ErrorAction SilentlyContinue | % { $_.LastWriteTime = $now }
    logline '[vulkan-guard] done'
}


# -- Icon resource guard ------------------------------------------------------
# 2026-10-15: icmg.exe shipped with NO icon/version/manifest resources. Cause:
# -Target test exported ICMG_SKIP_RC=1 (which only gates icmg.rc on the icmg
# target -- icmg_test never had an .rc), and any cmake regenerate during that
# test build wrote a build.ninja without icmg.rc, so every later icmg build
# silently lost its icon. Now: never set it for test, re-configure if the
# generated graph lost icmg.rc, and fail the build / refuse install when the
# exe has no RT_GROUP_ICON.
function Get-IconGroupCount([string]$exe) {
    if (-not ('IcmgRes' -as [type])) {
        Add-Type -TypeDefinition @"
using System; using System.Runtime.InteropServices;
public static class IcmgRes {
  [DllImport("kernel32.dll", SetLastError=true, CharSet=CharSet.Unicode)] static extern IntPtr LoadLibraryEx(string f, IntPtr h, uint fl);
  [DllImport("kernel32.dll")] static extern bool FreeLibrary(IntPtr h);
  public delegate bool EnumNameProc(IntPtr h, IntPtr t, IntPtr n, IntPtr p);
  [DllImport("kernel32.dll")] static extern bool EnumResourceNames(IntPtr h, IntPtr t, EnumNameProc cb, IntPtr p);
  public static int Count(string f, int type) {
    IntPtr h = LoadLibraryEx(f, IntPtr.Zero, 0x22); if (h == IntPtr.Zero) return -1;
    int n = 0; EnumResourceNames(h, (IntPtr)type, (a,b,c,d) => { n++; return true; }, IntPtr.Zero);
    FreeLibrary(h); return n; }
}
"@
    }
    return [IcmgRes]::Count($exe, 14)   # 14 = RT_GROUP_ICON
}

function Test-NinjaHasRc {
    $ninja = Join-Path $BuildDir 'build.ninja'
    if (-not (Test-Path $ninja)) { return $true }   # fresh configure will add it
    return [bool](Select-String -Path $ninja -Pattern 'icmg.rc' -SimpleMatch -Quiet)
}

# -- Install live bin (rename-kill-replace) ----------------------------------
# Windows cannot overwrite an exe that is open. Safe sequence:
#   1. Rename old -> .old  (NTFS allows rename on open handle)
#   2. Copy new  -> icmg.exe  (slot is now free)
#   3. Kill any running icmg processes
#   4. Delete .old  (safe now that processes are gone)
function Install-LiveBin([string]$src) {
    $dest = "$env:USERPROFILE\bin\icmg.exe"
    $old  = "$env:USERPROFILE\bin\icmg.exe.old"
    if (-not (Test-Path (Split-Path $dest))) { return }
    if ((Get-IconGroupCount $src) -lt 1) {
        logline "[install] REFUSED: $src has no icon resource -- not replacing the live exe"
        return
    }

    if (Test-Path $dest) {
        if (Test-Path $old) { Remove-Item $old -Force -ErrorAction SilentlyContinue }
        Rename-Item $dest $old -Force
        logline '[install] renamed old -> icmg.exe.old'
    }

    Copy-Item $src $dest -Force
    logline "[install] copied new exe -> $dest"

    $procs = Get-Process -Name icmg -ErrorAction SilentlyContinue
    if ($procs) {
        $procs | Stop-Process -Force
        logline "[install] killed $($procs.Count) running icmg process(es)"
    }

    Remove-Item $old -Force -ErrorAction SilentlyContinue
    logline '[install] live bin updated'
}

# ”” main ”””””””””””””””””””””””””””””””””””””””””””””””””””””””””””””””””””””””
$ts = Get-Date -Format 'yyyyMMdd-HHmmss'
logline "=== icemage v$Version MSVC2026 [$ts] target=$Target jobs=$Jobs ==="
logline "log: $LogFile"
logline "archive: $LogTs"

$env:PATH = "$cmakeBin;$ninjaBin;$env:PATH"
$env:VCPKG_ROOT = 'C:\vcpkg'

logline '--- inject VS 2026 environment ---'
Set-VcVars

$clCmd = Get-Command cl.exe -ErrorAction SilentlyContinue
$cl = if ($clCmd) { $clCmd.Source } else { '(not found)' }
logline "cl: $cl"

# configure if needed (uses $BuildDir on C:\)
logline "build dir: $BuildDir"
New-Item -ItemType Directory -Force $BuildDir | Out-Null
# v1.79 skipped RC for -Target test to dodge the mt.exe manifest embed racing
# Defender on the 33MB icmg_test.exe (LNK1104). Since 2026-10-15 that is done
# by /MANIFEST:NO on icmg_test in CMakeLists.txt, so RC stays on for the ship
# exe (icon + manifest, B:/ SxS popup fix) no matter which target ran last.
# (ICMG_SKIP_RC is no longer exported for -Target test: it only gates icmg.rc,
# and a regenerate under it dropped the icon from every later icmg build.)
Remove-Item Env:ICMG_SKIP_RC -ErrorAction SilentlyContinue
if ($Target -in 'icmg','both' -and -not (Test-NinjaHasRc)) {
    logline '[icon-guard] build.ninja lost icmg.rc -- forcing re-configure'
    $Reconfigure = $true
}
if ($Reconfigure -or -not (Test-Path "$BuildDir\CMakeCache.txt")) {
    logline '--- cmake configure (preset msvc-release) ---'
    # Override binaryDir to C:\icmg-build\build-msvc-full
    $rc = Invoke-Build "cmake -B `"$BuildDir`" --preset msvc-release"
    if ($rc -ne 0) { logline "!!! configure failed rc=$rc"; close-logs; exit $rc }
}

Protect-VulkanObjs

# build targets
$RC1 = 0; $RC2 = 0
if ($Target -in 'icmg','both') {
    logline '--- build icmg ---'
    $RC1 = Invoke-Build "cmake --build `"$BuildDir`" --target icmg --config Release --parallel $Jobs"
    logline "--- icmg rc=$RC1 ---"
    if ($RC1 -eq 0) {
        $built = if (Test-Path "$BuildDir\Release\icmg.exe") { "$BuildDir\Release\icmg.exe" } else { "$BuildDir\icmg.exe" }
        $icons = Get-IconGroupCount $built
        logline "[icon-guard] icmg.exe RT_GROUP_ICON=$icons"
        if ($icons -lt 1) { logline '!!! icmg.exe has no icon resource'; $RC1 = 3 }
    }
}
if ($Target -in 'test','both') {
    logline '--- build icmg_test ---'
    $RC2 = Invoke-Build "cmake --build `"$BuildDir`" --target icmg_test --config Release --parallel $Jobs"
    logline "--- icmg_test rc=$RC2 ---"
}

# ctest (optional)
$RCT = 0
if ($RunTests) {
    logline '--- ctest ---'
    $ctestArgs = "ctest --test-dir `"$BuildDir`" --output-on-failure --parallel $Jobs"
    if ($TestFilter) { $ctestArgs += " -R `"$TestFilter`"" }
    $RCT = Invoke-Build $ctestArgs
    logline "--- ctest rc=$RCT ---"
}

# copy ship binary to source tree + clean build dir
# Ninja generator: exe at $BuildDir\icmg.exe (no Release\ subdir)
# ONLY runs when the icmg target was actually built this invocation
# (NOT for -Target test, else the clean nukes icmg_test.exe).
$exeSrc  = if (Test-Path "$BuildDir\Release\icmg.exe") { "$BuildDir\Release\icmg.exe" } else { "$BuildDir\icmg.exe" }
$exeDest = "$PSScriptRoot\build-msvc-full\Release\icmg.exe"
if ($Target -in 'icmg','both' -and $RC1 -eq 0 -and (Test-Path $exeSrc)) {
    logline '--- copy ship binary to source tree ---'
    New-Item -ItemType Directory -Force "$PSScriptRoot\build-msvc-full\Release" | Out-Null
    Copy-Item $exeSrc $exeDest -Force
    logline "copied: $exeDest"
    # Auto-copy runtime DLLs next to the shipped exe so it runs standalone
    # (no more manual copy-the-13-DLLs step before running the fresh build).
    # Fresh build emits most DLLs under $BuildDir (vcpkg applocal). wasmtime.dll
    # + libzstd.dll normally land there too, but wasmtime needs libzstd resolved
    # at LoadLibrary time or the WASM skill runtime reports "unavailable". Some
    # DLLs (libcrypto / tree-sitter / vulkan-1 / ggml-vulkan) live only in the
    # install dir. Layer install-dir DLLs first (baseline), then overlay the
    # fresh build DLLs so a just-rebuilt DLL always wins. Guarded: skip a
    # source silently if it is absent.
    $relDir  = "$PSScriptRoot\build-msvc-full\Release"
    $instBin = "$env:USERPROFILE\bin"
    # WASM safety-net: ensure wasmtime.dll + its libzstd.dll dependency sit next
    # to the raw $BuildDir exe (Ninja: exe at $BuildDir root, no Release subdir).
    # vcpkg applocal usually drops them; if it ever misses, WASM skill filters go
    # dark. Idempotent: only copy from install dir when absent in $BuildDir.
    foreach ($wdll in 'wasmtime.dll','libzstd.dll') {
        $wdst = Join-Path $BuildDir $wdll
        if (-not (Test-Path $wdst)) {
            $wsrc = Join-Path $instBin $wdll
            if (Test-Path $wsrc) {
                Copy-Item $wsrc $wdst -Force
                logline "[wasm] safety-net copied $wdll -> `$BuildDir"
            }
        }
    }
    if (Test-Path $instBin) {
        # WHITELIST ONLY (2026-09-23): ~/bin is a mixed PATH dir
        # (other projects publish there too -- IDBE .NET DLLs live in it). The
        # old copy-everything layered 38 foreign DLLs into Release, which
        # pack-win.ps1 then shipped in the v2.23.0 zip. Same 22-DLL whitelist
        # as scripts/pack-win.ps1 -- keep the two lists in sync.
        $icmgDlls = @(
            'brotlicommon.dll', 'brotlidec.dll', 'brotlienc.dll',
            'fmt.dll', 'fmtd.dll',
            'ggml.dll', 'ggml-base.dll', 'ggml-cpu.dll', 'ggml-vulkan.dll', 'llama.dll',
            'libcrypto-3-x64.dll',
            'libcurl.dll', 'libcurl-d.dll',
            'libtree-sitter-0.26.dll',
            'libwinpthread-1.dll',
            'libzstd.dll', 'z.dll', 'zd.dll',
            'onnxruntime.dll', 'onnxruntime_providers_shared.dll',
            'vulkan-1.dll',
            'wasmtime.dll'
        )
        foreach ($idll in $icmgDlls) {
            $isrc = Join-Path $instBin $idll
            if (Test-Path $isrc) { Copy-Item $isrc -Destination $relDir -Force }
        }
    }
    Get-ChildItem $BuildDir -Recurse -Filter '*.dll' -ErrorAction SilentlyContinue |
        Copy-Item -Destination $relDir -Force
    $dllCount = (Get-ChildItem "$relDir\*.dll" -ErrorAction SilentlyContinue).Count
    logline "copied $dllCount runtime DLL(s) next to exe"
    # 2026-07-07: stopped auto-installing to the live ~/bin on every
    # build. Install-LiveBin kills any running icmg.exe first -- but other
    # sessions/tools may have their OWN icmg.exe running, and Stop-Process
    # against those fails with Access Denied (owned by a different session),
    # which aborted the whole build. Build now only produces the ship binary
    # under $exeDest (source tree); installing to ~/bin is a deliberate,
    # separate step for when a new version is actually ready to go live.
    logline "[install] skipped (live-bin install no longer automatic -- run Install-LiveBin manually when shipping a new version)"
    # NOTE: do NOT clean $BuildDir here. It lives on C:\ (no D: clutter) and
    # wiping it forces a full recompile next build + races icmg_test link
    # (LNK1104). Incremental artifacts stay; third_party Vulkan .obj preserved.
}

# summary
logline ''
logline '===== SUMMARY ====='
$errs = Select-String $LogFile -Pattern '\): error |\): fatal error |LNK[0-9]' -ErrorAction SilentlyContinue
if ($errs) { $errs | ForEach-Object { logline "  $($_.Line.Trim())" }; logline '  ^^^ ERRORS' }
else        { logline '  no errors' }
logline "rc: icmg=$RC1  icmg_test=$RC2  ctest=$RCT"
$verExe = if (Test-Path $exeDest) { $exeDest } elseif (Test-Path $exeSrc) { $exeSrc } else { $null }
if ($verExe) {
    $v = & $verExe --version 2>&1
    logline "version: $v"
    logline "zip name: icmg-$Version-win-x64.zip"
    logline "exe: $verExe"
} else { logline 'WARNING: icmg.exe not found' }
logline '==================='

close-logs
# Any non-zero code is a failure: ninja can return -1, which Max() hid as 0.
foreach ($code in $RC1, $RC2, $RCT) { if ($code -ne 0) { exit 1 } }
exit 0

