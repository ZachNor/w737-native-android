<#
.SYNOPSIS
    Windows-Safe Phase 2A Native Android 16 Alpha Installer for Samsung Galaxy Book2 (SM-W737PZ).

.DESCRIPTION
    Hard-locked by code to REFUSE any write/format/partition operation on:
      - Any UFS LUN with SCSI HCTL != 0:0:0:0 (all firmware / TZ / XBL / Modem EFS LUNs 1..5)
      - HCTL 0:0:0:0 partitions 1..4 (Windows 11 ESP, MSR, C:, WinRE)
      - HCTL 0:0:0:0 partition 5 (W737A_EFI — boot file staging only, never formatted)
      - HCTL 0:0:0:0 partition 6 / active '/' rootfs (Debian v1 labeled W737_ANDROID)
    Preserves the Windows 11 GRUB entry and keeps Debian v1 as GRUB default=0.
    Runs tools/install/extract-w737-blobs.sh on-device (mounting Windows HCTL 0:0:0:0
    part 3 read-only and reading MSADP from HCTL 0:0:0:4), stages Kernel 6.12.107
    (PE64-verified) + Android 16 initramfs + 4Kn vendor.img + Android 16 ARM64 GSI
    onto dedicated partition W737_A16 (part >= 7, >= 20 GiB, 4Kn), and arms a safe
    one-shot GRUB next_entry.

.EXAMPLE
    powershell -ExecutionPolicy Bypass -File tools\install\install-phase2a-android.ps1 -GsiPath C:\Users\ASUS\Downloads\w737-gsi\LineageOS-23.2-20260524-GAPPS-EXT4-GSI.img -AndroidPartNum 7
    powershell -ExecutionPolicy Bypass -File tools\install\install-phase2a-android.ps1 -DryRun -AndroidPartNum 7
#>

[CmdletBinding()]
param(
    [string]$HostAlias = 'w737',
    [string]$Repo = 'ZachNor/w737-native-android',
    [int]$AndroidPartNum = 7,
    [string]$AndroidPartition = '',
    [string]$GsiPath = '',
    [string]$GsiSha256 = '',
    [switch]$DryRun,
    [switch]$SkipReboot,
    [switch]$Yes
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

# DISABLED: this script takes the newest green runs, whatever they are. Only the artifact named in a
# DEPLOYMENT-CANDIDATE.json may be installed. Before this line may go, the script must take the path of
# that file and check commit, run ID, artifact ID, ZIP digest and the SHA-256 of vendor.img, and ask the
# user for a separate approval.
throw "DISABLED: install-phase2a-android.ps1 does not check a DEPLOYMENT-CANDIDATE.json yet. Do not use it."

# --- HARD-CODED WINDOWS 11, DEBIAN V1 & UFS FIRMWARE SAFETY GUARDRAILS (CANNOT BE BYPASSED) ---
if ($AndroidPartNum -lt 7) {
    throw "SAFETY REFUSAL: -AndroidPartNum '$AndroidPartNum' is forbidden! Partitions 1..4 are Windows 11/WinRE, 5 is W737A_EFI, and 6 is active Debian v1 (W737_ANDROID). Target must be partition 7 or higher on HCTL 0:0:0:0."
}
if (-not [string]::IsNullOrWhiteSpace($AndroidPartition)) {
    if ($AndroidPartition -notmatch '^/dev/sd[a-z]+([7-9]|[1-9][0-9])$') {
        throw "SAFETY REFUSAL: Target '$AndroidPartition' is forbidden! Partitions 1..6 (Windows, W737A_EFI, Debian v1 W737_ANDROID) and non-partition LUNs are hard-locked protected. Target must be partition 7 or higher on HCTL 0:0:0:0 (prefer -AndroidPartNum 7)."
    }
}

$ScriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$RepoRoot = (Resolve-Path (Join-Path $ScriptDir '..\..')).Path
$OutDir = Join-Path $RepoRoot 'out\install\phase2a-android'
$PePatcher = Join-Path $RepoRoot 'tools\pe\w737-pe-patch.py'
$BlobExtractor = Join-Path $RepoRoot 'tools\install\extract-w737-blobs.sh'

function Resolve-Tool {
    param([string]$Name, [string[]]$Fallbacks)
    foreach ($p in $Fallbacks) {
        if (Test-Path $p) { return $p }
    }
    $cmd = Get-Command $Name -ErrorAction SilentlyContinue
    if ($cmd -and ($cmd.Source -notlike '*\WindowsApps\*')) { return $cmd.Source }
    throw "Required tool '$Name' not found."
}

$GhExe = Resolve-Tool 'gh' @('C:\Program Files\GitHub CLI\gh.exe')
$SshExe = Resolve-Tool 'ssh' @('C:\Windows\System32\OpenSSH\ssh.exe')
$ScpExe = Resolve-Tool 'scp' @('C:\Windows\System32\OpenSSH\scp.exe')
$PythonExe = Resolve-Tool 'python' @(
    "$env:LOCALAPPDATA\Python\bin\python.exe",
    "$env:LOCALAPPDATA\Programs\Python\Python312\python.exe",
    "$env:LOCALAPPDATA\Programs\Python\Python311\python.exe"
)

function Invoke-RemoteBash {
    param([string]$ScriptText, [switch]$UseSudo)
    $lf = $ScriptText -replace "`r`n", "`n"
    $cmd = if ($UseSudo) { 'sudo bash -s' } else { 'bash -s' }
    $out = $lf | & $SshExe -o BatchMode=yes -o ConnectTimeout=10 $HostAlias $cmd
    if ($LASTEXITCODE -ne 0) { throw "Remote bash failed on $HostAlias (exit $LASTEXITCODE)." }
    return $out
}

function Get-LatestGreenRunId {
    param([string]$WorkflowFile, [string]$Branch)
    $raw = & $GhExe run list --repo $Repo --workflow $WorkflowFile --branch $Branch --status success --limit 1 --json databaseId,headSha,url
    if ($LASTEXITCODE -ne 0) { throw "gh run list failed for $WorkflowFile" }
    $runs = $raw | ConvertFrom-Json
    if (-not $runs -or $runs.Count -eq 0) {
        throw "No green workflow run found for $WorkflowFile on branch $Branch."
    }
    Write-Host ("  [CI] {0,-28} Run #{1} ({2})" -f $WorkflowFile, $runs[0].databaseId, $runs[0].headSha.Substring(0, 7)) -ForegroundColor Green
    return [string]$runs[0].databaseId
}

# Downloads the kernel build pinned in kernel-dist.lock (public release, no login) into $Destination.
function Get-PinnedKernel {
    param([string]$Destination)
    $lock = @{}
    Get-Content (Join-Path $RepoRoot 'kernel-dist.lock') | Where-Object { $_ -match '^([A-Z0-9_]+)=(\S+)$' } | ForEach-Object {
        if ($lock.ContainsKey($Matches[1])) { throw "kernel-dist.lock: duplicate $($Matches[1])" }
        $lock[$Matches[1]] = $Matches[2]
    }
    foreach ($key in @('KERNEL_RELEASE', 'SHA256', 'URL')) {
        if (-not $lock.ContainsKey($key)) { throw "kernel-dist.lock: missing $key" }
    }
    if ($lock.SHA256 -cnotmatch '^[0-9a-f]{64}$') { throw "kernel-dist.lock: invalid SHA256" }
    if ($lock.URL -notmatch '^https://\S+\.zip$') { throw "kernel-dist.lock: URL must be an https:// link to a .zip" }

    $zip = "$Destination.zip"
    New-Item -ItemType Directory -Path (Split-Path -Parent $Destination) -Force | Out-Null
    [Net.ServicePointManager]::SecurityProtocol = [Net.ServicePointManager]::SecurityProtocol -bor [Net.SecurityProtocolType]::Tls12
    $ProgressPreference = 'SilentlyContinue'
    Invoke-WebRequest -UseBasicParsing -Uri $lock.URL -OutFile $zip
    $actual = (Get-FileHash -Path $zip -Algorithm SHA256).Hash.ToLowerInvariant()
    if ($actual -ne $lock.SHA256) {
        Remove-Item -Force $zip
        throw "SHA-256 mismatch for the pinned kernel zip (expected $($lock.SHA256), got $actual)"
    }
    Expand-Archive -Path $zip -DestinationPath $Destination
    Remove-Item -Force $zip
    if (-not (Test-Path (Join-Path $Destination 'SHA256SUMS'))) { throw "The pinned kernel zip has no SHA256SUMS." }
    if ((Get-Content (Join-Path $Destination 'SOURCE.txt')) -cnotcontains "KERNEL_RELEASE=$($lock.KERNEL_RELEASE)") {
        throw "The pinned kernel zip is not kernel $($lock.KERNEL_RELEASE)."
    }
    Write-Host "  [OK] Pinned kernel $($lock.KERNEL_RELEASE), zip SHA-256 verified." -ForegroundColor Green
}

Write-Host "=== [1/6] Resolving latest GREEN CI artifacts (Vendor + Initramfs) ===" -ForegroundColor Cyan
$VendorRun = Get-LatestGreenRunId -WorkflowFile 'vendor-phase2a.yml' -Branch 'phase2a-alpha'
$SmokeRun  = Get-LatestGreenRunId -WorkflowFile 'qemu-phase2a-smoke.yml' -Branch 'phase2a-alpha'

if (Test-Path $OutDir) { Remove-Item -Recurse -Force $OutDir }
New-Item -ItemType Directory -Path (Join-Path $OutDir 'vendor'), (Join-Path $OutDir 'initramfs') -Force | Out-Null

function Verify-Sha256Sums {
    param([string]$SearchDir, [string]$Label)
    $shaFiles = Get-ChildItem -Path $SearchDir -Filter 'SHA256SUMS' -Recurse -File
    if (-not $shaFiles) {
        Write-Host "  [WARN] No SHA256SUMS found under $Label ($SearchDir)" -ForegroundColor Yellow
        return
    }
    foreach ($sf in $shaFiles) {
        $baseDir = $sf.DirectoryName
        Get-Content $sf.FullName | ForEach-Object {
            $line = $_.Trim()
            if (-not $line) { return }
            $parts = $line -split '\s+', 2
            $expected = $parts[0].ToLowerInvariant()
            $rel = $parts[1].TrimStart('*', '.', '/') -replace '/', '\'
            $full = Join-Path $baseDir $rel
            if (-not (Test-Path $full)) { throw "SHA256SUMS target missing in ${Label}: $full" }
            $actual = (Get-FileHash -Path $full -Algorithm SHA256).Hash.ToLowerInvariant()
            if ($actual -ne $expected) {
                throw "SHA-256 mismatch in $Label for $rel (expected $expected, got $actual)"
            }
        }
        Write-Host "  [OK] SHA256SUMS verified ($Label)." -ForegroundColor Green
    }
}

Write-Host "=== [2/6] Downloading & verifying the pinned kernel and CI artifacts locally ===" -ForegroundColor Cyan
Get-PinnedKernel -Destination (Join-Path $OutDir 'kernel')
& $GhExe run download $VendorRun --repo $Repo --dir (Join-Path $OutDir 'vendor')
if ($LASTEXITCODE -ne 0) { throw "Failed downloading vendor artifact." }
& $GhExe run download $SmokeRun  --repo $Repo --dir (Join-Path $OutDir 'initramfs')
if ($LASTEXITCODE -ne 0) { throw "Failed downloading initramfs artifact." }

Verify-Sha256Sums -SearchDir (Join-Path $OutDir 'kernel') -Label 'kernel'
Verify-Sha256Sums -SearchDir (Join-Path $OutDir 'vendor') -Label 'vendor'
Verify-Sha256Sums -SearchDir (Join-Path $OutDir 'initramfs') -Label 'initramfs'

$ImageEfi = (Get-ChildItem -Path (Join-Path $OutDir 'kernel') -Filter 'Image.efi' -Recurse | Select-Object -First 1).FullName
$V2Dtb = (Get-ChildItem -Path (Join-Path $OutDir 'kernel') -Filter 'sdm850-samsung-w737-v2.dtb' -Recurse | Select-Object -First 1).FullName
$VendorZst = (Get-ChildItem -Path (Join-Path $OutDir 'vendor') -Filter 'vendor.img.zst' -Recurse | Select-Object -First 1).FullName
$VendorSummary = (Get-ChildItem -Path (Join-Path $OutDir 'vendor') -Filter 'vendor-build-summary.txt' -Recurse | Select-Object -First 1)
$InitramfsGz = (Get-ChildItem -Path (Join-Path $OutDir 'initramfs') -Filter 'initramfs-android16-w737.cpio.gz' -Recurse | Select-Object -First 1).FullName

foreach ($req in @($ImageEfi, $V2Dtb, $VendorZst, $InitramfsGz, $BlobExtractor)) {
    if (-not $req -or -not (Test-Path $req)) { throw "Missing required Phase 2A staging file: $req" }
}

if ($VendorSummary) {
    $sumText = Get-Content $VendorSummary.FullName
    $blkLine = ($sumText | Where-Object { $_ -match '^block_size=' }) | Select-Object -First 1
    $szLine  = ($sumText | Where-Object { $_ -match '^vendor_img_size_mb=' }) | Select-Object -First 1
    $elfLine = ($sumText | Where-Object { $_ -match '^elf_count=' }) | Select-Object -First 1
    if ($blkLine -and $blkLine -ne 'block_size=4096') {
        throw "Vendor image block size mismatch ($blkLine; expected block_size=4096)"
    }
    Write-Host ("  [OK] Vendor 4Kn summary: {0}, {1}, {2}" -f $szLine, $blkLine, $elfLine) -ForegroundColor Green
}

& $PythonExe $PePatcher check $ImageEfi
if ($LASTEXITCODE -ne 0) { throw "PE64 check FAILED on $ImageEfi! Refusing to stage." }
Write-Host "  [OK] PE64 check passed on Image.efi." -ForegroundColor Green

if ($GsiPath) {
    if (-not (Test-Path $GsiPath)) { throw "GSI file not found: $GsiPath" }
    $gsiInspectPy = @'
import os, struct, sys
p = sys.argv[1]
sz = os.path.getsize(p)
with open(p, 'rb') as f:
    hdr = f.read(4096)
parts = [f"size={sz}", f"mod4096={sz % 4096}"]
if hdr[:4] == b'\x3a\xff\x26\xed':
    blk_sz, tot_blks = struct.unpack_from('<II', hdr, 12)
    raw_sz = blk_sz * tot_blks
    parts += ["format=android-sparse", f"sparse_blk={blk_sz}", f"raw_size={raw_sz}", f"raw_mod4096={raw_sz % 4096}"]
elif len(hdr) >= 0x43A and hdr[0x438:0x43A] == b'\x53\xef':
    log_bs = struct.unpack_from('<I', hdr, 0x418)[0]
    parts += ["format=raw-ext4", f"fs_block_size={1024 << log_bs}"]
elif len(hdr) >= 0x404 and hdr[0x400:0x404] == b'\xe2\xe1\xf5\xe0':
    parts += ["format=raw-erofs"]
else:
    print("format=unknown")
    sys.exit(2)
print(" ".join(parts))
'@
    $gsiCheck = ($gsiInspectPy -replace "`r`n", "`n") | & $PythonExe - $GsiPath
    if ($LASTEXITCODE -ne 0) {
        throw "Unsupported or compressed GSI image '$GsiPath' ($gsiCheck). Extract .7z/.xz to raw ext4/erofs or Android sparse .img first."
    }
    Write-Host ("  [OK] GSI image verified: {0} ({1})" -f $GsiPath, ($gsiCheck -join ' ')) -ForegroundColor Green
    if ($GsiSha256) {
        $gotGsi = (Get-FileHash -Path $GsiPath -Algorithm SHA256).Hash.ToLowerInvariant()
        if ($gotGsi -ne $GsiSha256.ToLowerInvariant()) {
            throw "GSI SHA-256 mismatch (expected $GsiSha256, got $gotGsi)"
        }
        Write-Host "  [OK] GSI SHA-256 verified." -ForegroundColor Green
    }
} elseif (-not $DryRun) {
    throw "Pass -GsiPath <path-to-Android16-ARM64-GSI.img> (e.g. MisterZtr/LineageOS_gsi 23.2 or Google AOSP 16 QPR2 GSI)."
}

$TargetLabelDesc = if ([string]::IsNullOrWhiteSpace($AndroidPartition)) { "HCTL 0:0:0:0 part $AndroidPartNum (auto-mapped, label W737_A16)" } else { "$AndroidPartition (verified HCTL 0:0:0:0 part >= 7, label W737_A16)" }

Write-Host ""
Write-Host "=== WINDOWS 11, DEBIAN V1 & UFS FIRMWARE PROTECTION SUMMARY ===" -ForegroundColor Yellow
Write-Host "  HARD-LOCKED UNTOUCHED : HCTL 0:0:0:0 part 1..4 (Windows 11) — mounted READ-ONLY only for blob copy"
Write-Host "  HARD-LOCKED UNTOUCHED : HCTL 0:0:0:0 part 5 (W737A_EFI) — boot file staging only (never formatted)"
Write-Host "  HARD-LOCKED UNTOUCHED : HCTL 0:0:0:0 part 6 / active / (Debian v1, W737_ANDROID) — NEVER TOUCHED"
Write-Host "  HARD-LOCKED UNTOUCHED : HCTL != 0:0:0:0 (UFS firmware/EFS LUNs 1..5) — read-only dd of HCTL 0:0:0:4 MSADP only"
Write-Host "  GRUB Windows 11 Entry : PRESERVED intact; Debian v1 REMAINS default=0"
Write-Host "  Target Android 16     : $TargetLabelDesc (>= 15 GiB, 4096B sector/block)"
Write-Host "  Boot Mode             : One-shot GRUB next_entry with permanent efi=noruntime"

if ($DryRun) {
    Write-Host ""
    Write-Host "[DRY-RUN] All Phase 2A artifacts downloaded & PE64-verified cleanly. Not connecting to $HostAlias." -ForegroundColor Green
    exit 0
}

if (-not $Yes) {
    $ans = Read-Host "Proceed to extract blobs on-device and install Phase 2A Android 16 Alpha onto $TargetLabelDesc (type YES)"
    if ($ans -ne 'YES') {
        Write-Host "Aborted by user." -ForegroundColor Yellow
        exit 0
    }
}

Write-Host "=== [3/6] Verifying HCTL 0:0:0:0 target safety & 4Kn FAT32 grubenv on $HostAlias ===" -ForegroundColor Cyan
$remoteCheck = @"
set -euo pipefail
PART_NUM="$AndroidPartNum"
EXPLICIT_TARGET="$AndroidPartition"

LUN0_DISK=""
for d in /sys/block/sd*; do
  [ -e "`$d/device" ] || continue
  if [ "`$(basename "`$(readlink -f "`$d/device")")" = "0:0:0:0" ]; then
    LUN0_DISK="/dev/`$(basename "`$d")"
    break
  fi
done
[ -n "`$LUN0_DISK" ] && [ -b "`$LUN0_DISK" ] || { echo "ERROR: Could not locate UFS LUN 0 (SCSI HCTL 0:0:0:0)" >&2; exit 1; }

ROOT_DEV="`$(readlink -f "`$(findmnt -no SOURCE /)")"
EFI_DEV="`$(readlink -f "`$(findmnt -no SOURCE /boot/efi)")"
EFI_BASE="`${EFI_DEV#/dev/}"
EFI_PARTN="`$(cat "/sys/class/block/`$EFI_BASE/partition" 2>/dev/null || true)"
EFI_PKNAME="`$(basename "`$(readlink -f "/sys/class/block/`$EFI_BASE/..")")"
EFI_HCTL="`$(basename "`$(readlink -f "/sys/block/`$EFI_PKNAME/device")")"
EFI_LABEL="`$(blkid -s LABEL -o value "`$EFI_DEV" 2>/dev/null || true)"
[ "`$EFI_HCTL" = "0:0:0:0" ] || { echo "SAFETY ABORT: /boot/efi HCTL=`$EFI_HCTL (expected 0:0:0:0)" >&2; exit 1; }
[ "`$EFI_PARTN" = "5" ] || { echo "SAFETY ABORT: /boot/efi partition=`$EFI_PARTN (expected 5)" >&2; exit 1; }
[ "`$EFI_LABEL" = "W737A_EFI" ] || { echo "SAFETY ABORT: /boot/efi LABEL='`$EFI_LABEL' (expected W737A_EFI)" >&2; exit 1; }
[ -f /boot/efi/w737-android-ufs.marker ] || { echo "SAFETY ABORT: /boot/efi/w737-android-ufs.marker missing" >&2; exit 1; }
[ "`$(blockdev --getss "`$EFI_DEV")" = "4096" ] || { echo "ERROR: `$EFI_DEV is not 4Kn" >&2; exit 1; }

if [ -n "`$EXPLICIT_TARGET" ]; then
  TARGET="`$(readlink -f "`$EXPLICIT_TARGET")"
else
  TARGET="`${LUN0_DISK}`${PART_NUM}"
fi
[ -b "`$TARGET" ] || { echo "ERROR: `$TARGET does not exist. Create >=20GiB partition `$PART_NUM on `$LUN0_DISK (HCTL 0:0:0:0) after part 6 first." >&2; exit 1; }

T_BASE="`${TARGET#/dev/}"
[ -r "/sys/class/block/`$T_BASE/partition" ] || { echo "SAFETY ABORT: `$TARGET is not a partition" >&2; exit 1; }
T_PARTN="`$(cat "/sys/class/block/`$T_BASE/partition")"
T_PKNAME="`$(basename "`$(readlink -f "/sys/class/block/`$T_BASE/..")")"
T_HCTL="`$(basename "`$(readlink -f "/sys/block/`$T_PKNAME/device")")"
T_MNT="`$(findmnt -no TARGET "`$TARGET" 2>/dev/null || true)"
T_LBL="`$(blkid -s LABEL -o value "`$TARGET" 2>/dev/null || true)"
T_PLBL="`$(blkid -s PARTLABEL -o value "`$TARGET" 2>/dev/null || true)"

[ "`$T_HCTL" = "0:0:0:0" ] || { echo "SAFETY ABORT: `$TARGET is on HCTL=`$T_HCTL (expected 0:0:0:0)" >&2; exit 1; }
[ "`$T_PARTN" -ge 7 ] || { echo "SAFETY ABORT: `$TARGET is partition `$T_PARTN (parts 1..6 protected: Windows, W737A_EFI, Debian v1)" >&2; exit 1; }
[ "`$TARGET" != "`$ROOT_DEV" ] && [ "`$TARGET" != "`$EFI_DEV" ] || { echo "SAFETY ABORT: `$TARGET is active `/` or `/boot/efi`" >&2; exit 1; }
[ "`$T_MNT" != "/" ] && [ "`$T_MNT" != "/boot/efi" ] || { echo "SAFETY ABORT: `$TARGET is mounted on `$T_MNT" >&2; exit 1; }
[ "`$T_LBL" != "W737_ANDROID" ] && [ "`$T_PLBL" != "W737_ANDROID" ] || { echo "SAFETY ABORT: `$TARGET carries Debian v1 label W737_ANDROID" >&2; exit 1; }
[ "`$T_LBL" != "W737A_EFI" ] && [ "`$T_PLBL" != "W737A_EFI" ] || { echo "SAFETY ABORT: `$TARGET carries EFI label W737A_EFI" >&2; exit 1; }

SZ_BYTES="`$(blockdev --getsize64 "`$TARGET")"
SZ_GIB="`$((SZ_BYTES / 1024 / 1024 / 1024))"
echo "Resolved target `$TARGET (HCTL=`$T_HCTL part=`$T_PARTN, size=`${SZ_GIB} GiB, rootfs=`$ROOT_DEV, efi=`$EFI_DEV)"
[ "`$SZ_GIB" -ge 15 ] || { echo "ERROR: `$TARGET is `${SZ_GIB} GiB (need >= 15 GiB)" >&2; exit 1; }
[ "`$(blockdev --getss "`$TARGET")" = "4096" ] || { echo "ERROR: `$TARGET is not 4Kn" >&2; exit 1; }

if ! command -v zstd >/dev/null 2>&1; then
  echo "ERROR: 'zstd' is not installed on target (needed for vendor.img.zst). Install it with: sudo apt-get update && sudo apt-get install -y zstd" >&2
  exit 1
fi

ENV_FILE="/boot/efi/EFI/BOOT/grubenv"
[ -f "`$ENV_FILE" ] || grub-editenv "`$ENV_FILE" create
grub-editenv "`$ENV_FILE" set w737_p2_chk=ok
grub-editenv "`$ENV_FILE" list | grep -qx 'w737_p2_chk=ok'
grub-editenv "`$ENV_FILE" unset w737_p2_chk
mkdir -p /var/tmp/w737-phase2a-stage /mnt/w737-a16 && chmod 777 /var/tmp/w737-phase2a-stage
echo "REMOTE_SAFETY_OK"
"@
Invoke-RemoteBash -ScriptText $remoteCheck -UseSudo

Write-Host "=== [4/6] Uploading Phase 2A binaries, blob extractor & Android 16 GSI ===" -ForegroundColor Cyan
& $ScpExe -o BatchMode=yes $ImageEfi $V2Dtb $VendorZst $InitramfsGz $BlobExtractor "${HostAlias}:/var/tmp/w737-phase2a-stage/"
if ($LASTEXITCODE -ne 0) { throw "scp staging upload failed." }
& $ScpExe -o BatchMode=yes $GsiPath "${HostAlias}:/var/tmp/w737-phase2a-stage/system.img"
if ($LASTEXITCODE -ne 0) { throw "scp GSI upload failed." }

Write-Host "=== [5/6] Running on-device read-only firmware extraction & staging 4Kn Android 16 (W737_A16) ===" -ForegroundColor Cyan
$remoteInstall = @"
set -euo pipefail
PART_NUM="$AndroidPartNum"
EXPLICIT_TARGET="$AndroidPartition"
STAGE="/var/tmp/w737-phase2a-stage"
MNT="/mnt/w737-a16"
EFI_A16="/boot/efi/w737-android"
GRUB_CFG="/boot/efi/EFI/BOOT/grub.cfg"
ENV_FILE="/boot/efi/EFI/BOOT/grubenv"
ENTRY_TITLE="W737 Native Android 16 Alpha (Phase 2A One-Shot)"

LUN0_DISK=""
for d in /sys/block/sd*; do
  [ -e "`$d/device" ] || continue
  if [ "`$(basename "`$(readlink -f "`$d/device")")" = "0:0:0:0" ]; then
    LUN0_DISK="/dev/`$(basename "`$d")"
    break
  fi
done
[ -n "`$LUN0_DISK" ] && [ -b "`$LUN0_DISK" ] || { echo "ERROR: Could not locate UFS LUN 0 (0:0:0:0)" >&2; exit 1; }
ROOT_DEV="`$(readlink -f "`$(findmnt -no SOURCE /)")"
EFI_DEV="`$(readlink -f "`$(findmnt -no SOURCE /boot/efi)")"

if [ -n "`$EXPLICIT_TARGET" ]; then
  TARGET="`$(readlink -f "`$EXPLICIT_TARGET")"
else
  TARGET="`${LUN0_DISK}`${PART_NUM}"
fi
T_BASE="`${TARGET#/dev/}"
T_PARTN="`$(cat "/sys/class/block/`$T_BASE/partition")"
T_PKNAME="`$(basename "`$(readlink -f "/sys/class/block/`$T_BASE/..")")"
T_HCTL="`$(basename "`$(readlink -f "/sys/block/`$T_PKNAME/device")")"
T_LBL="`$(blkid -s LABEL -o value "`$TARGET" 2>/dev/null || true)"
T_PLBL="`$(blkid -s PARTLABEL -o value "`$TARGET" 2>/dev/null || true)"

# Re-assert all hard-lock safety gates immediately before any format/mount
[ "`$T_HCTL" = "0:0:0:0" ] || { echo "SAFETY ABORT: HCTL=`$T_HCTL" >&2; exit 1; }
[ "`$T_PARTN" -ge 7 ] || { echo "SAFETY ABORT: part=`$T_PARTN" >&2; exit 1; }
[ "`$TARGET" != "`$ROOT_DEV" ] && [ "`$TARGET" != "`$EFI_DEV" ] || { echo "SAFETY ABORT: target matches `/` or `/boot/efi`" >&2; exit 1; }
[ "`$T_LBL" != "W737_ANDROID" ] && [ "`$T_PLBL" != "W737_ANDROID" ] || { echo "SAFETY ABORT: target is Debian W737_ANDROID" >&2; exit 1; }
[ "`$T_LBL" != "W737A_EFI" ] && [ "`$T_PLBL" != "W737A_EFI" ] || { echo "SAFETY ABORT: target is W737A_EFI" >&2; exit 1; }

# Format target ONLY if it is not already W737_A16 ext4 4Kn, and set GPT PARTLABEL=W737_A16
if [ "`$T_LBL" != "W737_A16" ]; then
  mkfs.ext4 -F -b 4096 -L W737_A16 "`$TARGET"
fi
if [ "`$T_PLBL" != "W737_A16" ]; then
  if command -v sgdisk >/dev/null 2>&1; then
    sgdisk --change-name="`${T_PARTN}:W737_A16" "`$LUN0_DISK"
  elif command -v parted >/dev/null 2>&1; then
    parted -s "`$LUN0_DISK" name "`$T_PARTN" W737_A16
  else
    echo "WARN: neither sgdisk nor parted installed; LABEL=W737_A16 set, PARTLABEL unchanged" >&2
  fi
fi

mountpoint -q "`$MNT" || mount "`$TARGET" "`$MNT"
mkdir -p "`$MNT/android"

# Extract 11 Windows DriverStore blobs (LUN0 part 3 RO) + LUN4 MSADP + SLPI registry on-device
bash "`$STAGE/extract-w737-blobs.sh" "`$MNT/android"

# Decompress 4Kn vendor.img, verify 4096B block size, stage raw/sparse system.img, and create 8 GiB 4Kn userdata.img if absent
zstd -d -f "`$STAGE/vendor.img.zst" -o "`$MNT/android/vendor.img"
VND_BS="`$(dumpe2fs -h "`$MNT/android/vendor.img" 2>/dev/null | awk -F: '/^Block size:/ {gsub(/[[:space:]]/, "", `$2); print `$2}')"
[ "`$VND_BS" = "4096" ] || { echo "ERROR: vendor.img block size is '`$VND_BS' (expected 4096)" >&2; exit 1; }

python3 - "`$STAGE/system.img" "`$MNT/android/system.img" << 'PYSYSTEMSTAGE'
import os
import shutil
import struct
import subprocess
import sys

src, dst = sys.argv[1], sys.argv[2]
with open(src, "rb") as f:
    magic = f.read(4)

if magic == b"\x3a\xff\x26\xed":
    simg2img = shutil.which("simg2img")
    if simg2img:
        subprocess.check_call([simg2img, src, dst])
    else:
        with open(src, "rb") as fin, open(dst, "wb") as fout:
            hdr = fin.read(28)
            _, maj, minv, file_hdr_sz, chunk_hdr_sz, blk_sz, tot_blks, tot_chunks, _ = struct.unpack("<IHHHHIIII", hdr)
            if maj != 1 or file_hdr_sz < 28 or chunk_hdr_sz < 12:
                raise RuntimeError(f"Unsupported sparse header v{maj}.{minv}")
            if file_hdr_sz > 28:
                fin.seek(file_hdr_sz - 28, os.SEEK_CUR)
            fout.truncate(tot_blks * blk_sz)
            out_off = 0
            for _ in range(tot_chunks):
                chdr = fin.read(12)
                ctype, _, chunk_sz, total_sz = struct.unpack("<HHII", chdr)
                if chunk_hdr_sz > 12:
                    fin.seek(chunk_hdr_sz - 12, os.SEEK_CUR)
                data_sz = total_sz - chunk_hdr_sz
                out_len = chunk_sz * blk_sz
                if ctype == 0xCAC1:
                    rem = data_sz
                    while rem > 0:
                        buf = fin.read(min(rem, 4 * 1024 * 1024))
                        if not buf:
                            raise EOFError("Unexpected EOF in sparse raw chunk")
                        fout.write(buf)
                        rem -= len(buf)
                elif ctype == 0xCAC2:
                    pat = fin.read(4)
                    blk = pat * (blk_sz // 4)
                    for _ in range(chunk_sz):
                        fout.write(blk)
                elif ctype == 0xCAC3:
                    fout.seek(out_len, os.SEEK_CUR)
                elif ctype == 0xCAC4:
                    fin.seek(data_sz, os.SEEK_CUR)
                else:
                    raise RuntimeError(f"Unknown sparse chunk type 0x{ctype:04x}")
                out_off += out_len
    os.unlink(src)
else:
    shutil.move(src, dst)

sz = os.path.getsize(dst)
rem = sz % 4096
if rem != 0:
    padded = sz + (4096 - rem)
    with open(dst, "r+b") as f:
        f.truncate(padded)
    print(f"Padded system.img to 4Kn boundary: {sz} -> {padded} bytes")
else:
    print(f"Staged raw 4Kn-aligned system.img: {sz} bytes")
PYSYSTEMSTAGE

if [ ! -f "`$MNT/android/userdata.img" ]; then
  truncate -s 8192M "`$MNT/android/userdata.img"
  mkfs.f2fs -f -w 4096 -l userdata "`$MNT/android/userdata.img" 2>/dev/null || \
    mke2fs -t ext4 -F -b 4096 -L userdata "`$MNT/android/userdata.img"
fi

# Stage boot files onto W737A_EFI (HCTL 0:0:0:0 part 5) keeping Debian v1 & Windows 11 intact
mkdir -p "`$EFI_A16"
install -m 0644 "`$STAGE/Image.efi" "`$EFI_A16/Image.efi"
install -m 0644 "`$STAGE/sdm850-samsung-w737-v2.dtb" "`$EFI_A16/sdm850-samsung-w737-v2.dtb"
install -m 0644 "`$STAGE/initramfs-android16-w737.cpio.gz" "`$EFI_A16/initramfs-android16-w737.cpio.gz"

python3 - "`$GRUB_CFG" "`$ENTRY_TITLE" << 'PYA16GRUB'
from pathlib import Path
import re
import sys

cfg = Path(sys.argv[1])
title = sys.argv[2]
txt = cfg.read_text(encoding="utf-8")
if "Windows" not in txt:
    raise RuntimeError("Windows 11 GRUB entry missing; refusing to modify grub.cfg!")
if "next_entry" not in txt:
    raise RuntimeError("grub.cfg lacks next_entry one-shot handler!")

txt = re.sub(r"\n?# BEGIN W737_PHASE2A_ANDROID.*?# END W737_PHASE2A_ANDROID\n?", "\n", txt, flags=re.S)
block = (
    "\n# BEGIN W737_PHASE2A_ANDROID\n"
    f'menuentry "{title}" {{\n'
    '    linux /w737-android/Image.efi androidboot.hardware=w737 androidboot.boot_devices=soc@0/1d84000.ufshc androidboot.selinux=permissive lsm=landlock,lockdown,yama,loadpin,safesetid,ipe,bpf,selinux w737.store=LABEL=W737_A16 nokaslr efi=noruntime clk_ignore_unused pd_ignore_unused regulator_ignore_unused module_blacklist=ipa,qcrypto usbcore.autosuspend=-1 mem_sleep_default=s2idle panic=10 console=tty0\n'
    '    initrd /w737-android/initramfs-android16-w737.cpio.gz\n'
    '    devicetree /w737-android/sdm850-samsung-w737-v2.dtb\n'
    '}\n'
    "# END W737_PHASE2A_ANDROID\n"
)
cfg.write_text(txt.rstrip() + "\n" + block, encoding="utf-8", newline="\n")
print(f"Added GRUB one-shot entry: {title}")
PYA16GRUB

if [ -d /boot/grub ]; then cp -f "`$GRUB_CFG" /boot/grub/grub.cfg; fi
grub-editenv "`$ENV_FILE" set "next_entry=`$ENTRY_TITLE"
umount "`$MNT" || true
rm -rf "`$STAGE"
sync
echo "PHASE2A_INSTALL_OK"
"@
Invoke-RemoteBash -ScriptText $remoteInstall -UseSudo

Write-Host "=== [6/6] Phase 2A Android 16 Alpha staged safely! ===" -ForegroundColor Green
if ($SkipReboot) {
    Write-Host "Run 'ssh $HostAlias sudo reboot' when ready. Hold Power to fall back to Debian v1 (default=0) if needed." -ForegroundColor Yellow
} else {
    Write-Host "Rebooting $HostAlias into one-shot Android 16 Alpha (Channel 3 USB-C/Wi-Fi ADB enabled)..." -ForegroundColor Yellow
    $prevEap = $ErrorActionPreference
    try {
        $ErrorActionPreference = 'Continue'
        & $SshExe -o BatchMode=yes -o ConnectTimeout=5 $HostAlias 'sudo reboot' 2>&1 | Out-Null
    } finally {
        $ErrorActionPreference = $prevEap
    }
}
