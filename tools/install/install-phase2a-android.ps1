<#
.SYNOPSIS
    Windows-Safe Phase 2A Native Android 16 Alpha Installer for Samsung Galaxy Book2 (SM-W737PZ).

.DESCRIPTION
    Hard-locked by code to REFUSE any write/format/partition operation on:
      - /dev/sda1 .. /dev/sda4 (Windows 11 ESP, MSR, C:, WinRE)
      - /dev/sdb .. /dev/sdf   (5 UFS Firmware / TZ / XBL / Modem EFS LUNs)
    Preserves the Windows 11 GRUB entry and keeps Debian v1 as GRUB default=0.
    Runs tools/install/extract-w737-blobs.sh on-device (mounting Windows sda3 read-only),
    stages Kernel 6.12.107 (PE64-verified) + Android 16 initramfs + 4Kn vendor.img +
    user-selected Android 16 ARM64 GSI (LineageOS 23.2 / Google AOSP 16 QPR2) onto
    W737_ANDROID (>= 20 GiB, 4Kn), and arms a safe one-shot GRUB next_entry.

.EXAMPLE
    powershell -ExecutionPolicy Bypass -File tools\install\install-phase2a-android.ps1 -GsiPath C:\path\to\lineage-23.2-arm64-ab.img
    powershell -ExecutionPolicy Bypass -File tools\install\install-phase2a-android.ps1 -DryRun
#>

[CmdletBinding()]
param(
    [string]$HostAlias = 'w737',
    [string]$Repo = 'ZachNor/w737-native-android',
    [string]$AndroidPartition = '/dev/sda7',
    [string]$GsiPath = '',
    [string]$GsiSha256 = '',
    [switch]$DryRun,
    [switch]$SkipReboot,
    [switch]$Yes
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

# --- HARD-CODED WINDOWS 11 & UFS FIRMWARE SAFETY GUARDRAIL (CANNOT BE BYPASSED) ---
$ForbiddenPartitionPattern = '^/dev/(sda[1-4]|sd[b-f][0-9]*)$'
if ($AndroidPartition -match $ForbiddenPartitionPattern -or $AndroidPartition -notmatch '^/dev/sda([6-9]|[1-9][0-9])$') {
    throw "SAFETY REFUSAL: Target '$AndroidPartition' is forbidden! Windows 11 (sda1..sda4) and UFS firmware LUNs (sdb..sdf) are hard-locked protected. Target must be /dev/sda6 or higher (e.g. /dev/sda7 labeled W737_ANDROID)."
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

Write-Host "=== [1/6] Resolving latest GREEN CI artifacts (Kernel + Vendor + Initramfs) ===" -ForegroundColor Cyan
$KernelRun = Get-LatestGreenRunId -WorkflowFile 'kernel-6.12.yml' -Branch 'main'
$VendorRun = Get-LatestGreenRunId -WorkflowFile 'vendor-phase2a.yml' -Branch 'phase2a-alpha'
$SmokeRun  = Get-LatestGreenRunId -WorkflowFile 'qemu-phase2a-smoke.yml' -Branch 'phase2a-alpha'

if (Test-Path $OutDir) { Remove-Item -Recurse -Force $OutDir }
New-Item -ItemType Directory -Path (Join-Path $OutDir 'kernel'), (Join-Path $OutDir 'vendor'), (Join-Path $OutDir 'initramfs') -Force | Out-Null

Write-Host "=== [2/6] Downloading & verifying CI artifacts locally ===" -ForegroundColor Cyan
& $GhExe run download $KernelRun --repo $Repo --dir (Join-Path $OutDir 'kernel')
if ($LASTEXITCODE -ne 0) { throw "Failed downloading kernel artifact." }
& $GhExe run download $VendorRun --repo $Repo --dir (Join-Path $OutDir 'vendor')
if ($LASTEXITCODE -ne 0) { throw "Failed downloading vendor artifact." }
& $GhExe run download $SmokeRun  --repo $Repo --dir (Join-Path $OutDir 'initramfs')
if ($LASTEXITCODE -ne 0) { throw "Failed downloading initramfs artifact." }

$ImageEfi = (Get-ChildItem -Path (Join-Path $OutDir 'kernel') -Filter 'Image.efi' -Recurse | Select-Object -First 1).FullName
$V2Dtb = (Get-ChildItem -Path (Join-Path $OutDir 'kernel') -Filter 'sdm850-samsung-w737-v2.dtb' -Recurse | Select-Object -First 1).FullName
$VendorZst = (Get-ChildItem -Path (Join-Path $OutDir 'vendor') -Filter 'vendor.img.zst' -Recurse | Select-Object -First 1).FullName
$InitramfsGz = (Get-ChildItem -Path (Join-Path $OutDir 'initramfs') -Filter 'initramfs-android16-w737.cpio.gz' -Recurse | Select-Object -First 1).FullName

foreach ($req in @($ImageEfi, $V2Dtb, $VendorZst, $InitramfsGz, $BlobExtractor)) {
    if (-not $req -or -not (Test-Path $req)) { throw "Missing required Phase 2A staging file: $req" }
}

& $PythonExe $PePatcher check $ImageEfi
if ($LASTEXITCODE -ne 0) { throw "PE64 check FAILED on $ImageEfi! Refusing to stage." }
Write-Host "  [OK] PE64 check passed on Image.efi." -ForegroundColor Green

if ($GsiPath) {
    if (-not (Test-Path $GsiPath)) { throw "GSI file not found: $GsiPath" }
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

Write-Host ""
Write-Host "=== WINDOWS 11 & UFS FIRMWARE PROTECTION SUMMARY ===" -ForegroundColor Yellow
Write-Host "  HARD-LOCKED UNTOUCHED : /dev/sda1..sda4 (Windows 11) — mounted READ-ONLY only for blob copy"
Write-Host "  HARD-LOCKED UNTOUCHED : /dev/sdb..sdf (5 UFS firmware/EFS LUNs) — read-only dd of sde6 msadp only"
Write-Host "  GRUB Windows 11 Entry : PRESERVED intact; Debian v1 REMAINS default=0"
Write-Host "  Target Android Store  : $AndroidPartition (must be >= 20 GiB, 4096B sector/block)"
Write-Host "  Boot Mode             : One-shot GRUB next_entry with permanent efi=noruntime"

if ($DryRun) {
    Write-Host ""
    Write-Host "[DRY-RUN] All Phase 2A artifacts downloaded & PE64-verified cleanly. Not connecting to $HostAlias." -ForegroundColor Green
    exit 0
}

if (-not $Yes) {
    $ans = Read-Host "Proceed to extract blobs on-device and install Phase 2A Android 16 Alpha onto $AndroidPartition (type YES)"
    if ($ans -ne 'YES') {
        Write-Host "Aborted by user." -ForegroundColor Yellow
        exit 0
    }
}

Write-Host "=== [3/6] Verifying target partition safety & 4Kn FAT32 grubenv on $HostAlias ===" -ForegroundColor Cyan
$remoteCheck = @"
set -euo pipefail
TARGET="$AndroidPartition"
case "`$TARGET" in
  /dev/sda[1-4]|/dev/sd[b-f]*)
    echo "SAFETY ABORT: forbidden device `$TARGET" >&2; exit 1 ;;
  /dev/sda[6-9]|/dev/sda[1-9][0-9]) ;;
  *)
    echo "SAFETY ABORT: unexpected device `$TARGET" >&2; exit 1 ;;
esac
[ -b "`$TARGET" ] || { echo "ERROR: `$TARGET does not exist. Create >=20GiB W737_ANDROID partition on free space after sda6 first." >&2; exit 1; }
SZ_BYTES="`$(blockdev --getsize64 "`$TARGET")"
SZ_GIB="`$((SZ_BYTES / 1024 / 1024 / 1024))"
echo "Target `$TARGET size: `${SZ_GIB} GiB"
[ "`$SZ_GIB" -ge 20 ] || { echo "ERROR: `$TARGET is `${SZ_GIB} GiB (need >= 20 GiB)" >&2; exit 1; }
[ "`$(blockdev --getss /dev/sda5)" = "4096" ] || { echo "ERROR: sda5 is not 4Kn" >&2; exit 1; }
ENV_FILE="/boot/efi/EFI/BOOT/grubenv"
[ -f "`$ENV_FILE" ] || grub-editenv "`$ENV_FILE" create
grub-editenv "`$ENV_FILE" set w737_p2_chk=ok
grub-editenv "`$ENV_FILE" list | grep -qx 'w737_p2_chk=ok'
grub-editenv "`$ENV_FILE" unset w737_p2_chk
mkdir -p /tmp/w737-phase2a-stage /mnt/w737-android
echo "REMOTE_SAFETY_OK"
"@
Invoke-RemoteBash -ScriptText $remoteCheck -UseSudo

Write-Host "=== [4/6] Uploading Phase 2A binaries, blob extractor & Android 16 GSI ===" -ForegroundColor Cyan
& $ScpExe -o BatchMode=yes $ImageEfi $V2Dtb $VendorZst $InitramfsGz $BlobExtractor "${HostAlias}:/tmp/w737-phase2a-stage/"
if ($LASTEXITCODE -ne 0) { throw "scp staging upload failed." }
& $ScpExe -o BatchMode=yes $GsiPath "${HostAlias}:/tmp/w737-phase2a-stage/system.img"
if ($LASTEXITCODE -ne 0) { throw "scp GSI upload failed." }

Write-Host "=== [5/6] Running on-device read-only firmware extraction & staging 4Kn Android 16 ===" -ForegroundColor Cyan
$remoteInstall = @"
set -euo pipefail
TARGET="$AndroidPartition"
STAGE="/tmp/w737-phase2a-stage"
MNT="/mnt/w737-android"
EFI_A16="/boot/efi/w737-android"
GRUB_CFG="/boot/efi/EFI/BOOT/grub.cfg"
ENV_FILE="/boot/efi/EFI/BOOT/grubenv"
ENTRY_TITLE="W737 Native Android 16 Alpha (Phase 2A One-Shot)"

# Format target ONLY if it is not already W737_ANDROID ext4 4Kn
CUR_LBL="`$(blkid -s LABEL -o value "`$TARGET" 2>/dev/null || true)"
if [ "`$CUR_LBL" != "W737_ANDROID" ]; then
  mkfs.ext4 -F -b 4096 -L W737_ANDROID "`$TARGET"
fi
mountpoint -q "`$MNT" || mount "`$TARGET" "`$MNT"
mkdir -p "`$MNT/android"

# Extract 11 Windows DriverStore blobs (sda3 RO) + sde6 msadp + SLPI registry on-device
bash "`$STAGE/extract-w737-blobs.sh" "`$MNT/android"

# Decompress 4Kn vendor.img, stage system.img, and create 8 GiB 4Kn userdata.img if absent
zstd -d -f "`$STAGE/vendor.img.zst" -o "`$MNT/android/vendor.img"
mv -f "`$STAGE/system.img" "`$MNT/android/system.img"
if [ ! -f "`$MNT/android/userdata.img" ]; then
  truncate -s 8192M "`$MNT/android/userdata.img"
  mkfs.f2fs -f -w 4096 -l userdata "`$MNT/android/userdata.img" 2>/dev/null || \
    mke2fs -t ext4 -F -b 4096 -L userdata "`$MNT/android/userdata.img"
fi

# Stage boot files onto W737A_EFI (/dev/sda5) keeping Debian v1 & Windows 11 intact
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
    '    linux /w737-android/Image.efi androidboot.hardware=w737 androidboot.selinux=permissive w737.store=LABEL=W737_ANDROID nokaslr efi=noruntime clk_ignore_unused pd_ignore_unused regulator_ignore_unused module_blacklist=ipa,qcrypto usbcore.autosuspend=-1 mem_sleep_default=s2idle panic=10 console=tty0\n'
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
    try { & $SshExe -o BatchMode=yes $HostAlias 'sudo reboot' 2>$null | Out-Null } catch { }
}
