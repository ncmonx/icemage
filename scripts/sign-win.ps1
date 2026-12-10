#requires -Version 5
# sign-win.ps1 - Authenticode-sign the Windows release binaries with signtool.
#
# Why: unsigned icmg.exe / icemage-code.exe get flagged by heuristic AV (ESET
# "Win64/GenKryptik.HXQP", 2026-11-16) even though they match the release
# SHA256 byte for byte. A code-signing certificate from a public CA fixes the
# root cause; until one exists this script is a no-op that says so.
#
# Certificate source (set ONE; checked in this order):
#   ICMG_SIGN_THUMBPRINT     SHA1 thumbprint of a cert in CurrentUser\My or
#                            LocalMachine\My (Certum SimplySign, SSL.com,
#                            USB token - anything that shows up in the store)
#   ICMG_SIGN_PFX            path to a .pfx file
#   ICMG_SIGN_PFX_PASSWORD   its password (only read with ICMG_SIGN_PFX)
# Optional:
#   ICMG_SIGN_TIMESTAMP      RFC 3161 timestamp URL (default below)
#
# Usage:
#   pwsh -File scripts/sign-win.ps1 -Files a.exe,b.dll        # sign + verify
#   pwsh -File scripts/sign-win.ps1 -Files a.exe -Require     # fail if no cert
#   pwsh -File scripts/sign-win.ps1 -Check                    # report config only
# Exit: 0 signed (or skipped without -Require), 1 failure, 2 no cert + -Require.
param(
    [string[]]$Files = @(),
    [switch]$Require,
    [switch]$Check
)
$ErrorActionPreference = 'Stop'
# `pwsh -File ... -Files a,b` arrives as ONE string "a,b"; split it here.
$Files = @($Files | ForEach-Object { $_ -split ',' } | Where-Object { $_ })

# --- constants (single place) -------------------------------------------------
$DefaultTimestampUrl = 'http://timestamp.digicert.com'
$DigestAlg           = 'SHA256'
$SignToolGlob        = 'C:\Program Files (x86)\Windows Kits\10\bin\*\x64\signtool.exe'

function Find-SignTool {
    $onPath = Get-Command signtool.exe -ErrorAction SilentlyContinue
    if ($onPath) { return $onPath.Source }
    $hit = Get-ChildItem $SignToolGlob -ErrorAction SilentlyContinue |
        Sort-Object { [version]($_.Directory.Parent.Name -replace '[^\d.]', '') } -Descending |
        Select-Object -First 1
    if ($hit) { return $hit.FullName }
    return $null
}

# Returns the signtool argument list that selects the certificate, or $null.
function Get-CertArgs {
    if ($env:ICMG_SIGN_THUMBPRINT) {
        $tp = ($env:ICMG_SIGN_THUMBPRINT -replace '\s', '').ToUpper()
        $inUser = Test-Path "Cert:\CurrentUser\My\$tp"
        $inMachine = Test-Path "Cert:\LocalMachine\My\$tp"
        if (-not ($inUser -or $inMachine)) { throw "ICMG_SIGN_THUMBPRINT $tp not found in CurrentUser\My or LocalMachine\My" }
        $a = @('/sha1', $tp)
        if (-not $inUser) { $a += '/sm' }
        return , $a
    }
    if ($env:ICMG_SIGN_PFX) {
        if (-not (Test-Path $env:ICMG_SIGN_PFX)) { throw "ICMG_SIGN_PFX not found: $env:ICMG_SIGN_PFX" }
        $a = @('/f', $env:ICMG_SIGN_PFX)
        if ($env:ICMG_SIGN_PFX_PASSWORD) { $a += @('/p', $env:ICMG_SIGN_PFX_PASSWORD) }
        return , $a
    }
    return $null
}

$signtool = Find-SignTool
$certArgs = Get-CertArgs
$tsUrl = if ($env:ICMG_SIGN_TIMESTAMP) { $env:ICMG_SIGN_TIMESTAMP } else { $DefaultTimestampUrl }

if ($Check) {
    Write-Host "signtool : $(if ($signtool) { $signtool } else { 'NOT FOUND' })"
    Write-Host "cert     : $(if ($certArgs) { ($certArgs | Where-Object { $_ -ne $env:ICMG_SIGN_PFX_PASSWORD }) -join ' ' } else { 'none configured (ICMG_SIGN_THUMBPRINT / ICMG_SIGN_PFX)' })"
    Write-Host "timestamp: $tsUrl"
    exit 0
}

if (-not $certArgs) {
    if ($Require) { Write-Host 'sign: no certificate configured and -Require given' -ForegroundColor Red; exit 2 }
    Write-Host 'sign: SKIPPED - no certificate configured; shipping UNSIGNED (AV false positives likely).' -ForegroundColor Yellow
    exit 0
}
if (-not $signtool) { Write-Host 'sign: signtool.exe not found (install the Windows SDK)' -ForegroundColor Red; exit 1 }
if (-not $Files -or $Files.Count -eq 0) { Write-Host 'sign: no -Files given' -ForegroundColor Red; exit 1 }

$failed = 0
foreach ($f in $Files) {
    if (-not (Test-Path $f)) { Write-Host "sign: missing $f" -ForegroundColor Red; $failed++; continue }
    # Third-party DLLs that already carry a valid vendor signature stay as is.
    if ((Get-AuthenticodeSignature $f).Status -eq 'Valid') { Write-Host "sign: keep vendor signature $(Split-Path $f -Leaf)"; continue }
    $signArgs = @('sign') + $certArgs + @('/fd', $DigestAlg, '/tr', $tsUrl, '/td', $DigestAlg, '/q', $f)
    & $signtool @signArgs
    if ($LASTEXITCODE -ne 0) { Write-Host "sign: FAILED $f (signtool exit $LASTEXITCODE)" -ForegroundColor Red; $failed++; continue }
    $st = Get-AuthenticodeSignature $f
    if (-not $st.SignerCertificate) { Write-Host "sign: no signature after signing $f" -ForegroundColor Red; $failed++; continue }
    Write-Host ("sign: OK {0} [{1}] {2}" -f (Split-Path $f -Leaf), $st.Status, $st.SignerCertificate.Subject) -ForegroundColor Green
}
if ($failed -gt 0) { exit 1 }
exit 0
