<#
.SYNOPSIS
    Checks one deployment candidate for the Samsung Galaxy Book2 (SM-W737PZ). Preflight only by default.

.DESCRIPTION
    Thin wrapper around install_candidate.py, which does all the work. You name the candidate file;
    nothing is ever chosen by date or by "latest". Without -Apply the tablet is not contacted.

    -Apply replaces android/vendor.img on W737_A16 through Debian v1, after a backup. It also needs
    -ConfirmVendorSha256, -ConfirmTarget and a typed answer. It never formats, never writes /boot/efi,
    never sets the GRUB one-shot and never reboots.

    The first installation (partition, GSI, kernel, initramfs, GRUB entry) is no longer in this script:
    a candidate vouches only for vendor.img. The old code is in the Git history (commit 4411d1a).
    See docs/DEPLOYMENT_CANDIDATE.md.

.EXAMPLE
    pwsh -File tools\install\install-phase2a-android.ps1 -Candidate out\diag\7359b00\DEPLOYMENT-CANDIDATE.json
#>

[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)][string]$Candidate,
    [switch]$Apply,
    [string]$ConfirmVendorSha256,
    [string]$ConfirmTarget,
    [string]$HostAlias = 'w737'
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$PythonExe = @(
    "$env:LOCALAPPDATA\Python\bin\python.exe"
    (Get-Command python3, python -CommandType Application -ErrorAction SilentlyContinue | ForEach-Object Source)
) | Where-Object { $_ -and (Test-Path $_) -and $_ -notlike '*\WindowsApps\*' } | Select-Object -First 1
if (-not $PythonExe) { throw 'Python 3 not found.' }

$Arguments = @((Join-Path $PSScriptRoot 'install_candidate.py'), '--candidate', $Candidate, '--host', $HostAlias)
if ($Apply) { $Arguments += '--apply' }
if ($PSBoundParameters.ContainsKey('ConfirmVendorSha256')) { $Arguments += @('--confirm-vendor-sha256', $ConfirmVendorSha256) }
if ($PSBoundParameters.ContainsKey('ConfirmTarget')) { $Arguments += @('--confirm-target', $ConfirmTarget) }

& $PythonExe @Arguments
exit $LASTEXITCODE
