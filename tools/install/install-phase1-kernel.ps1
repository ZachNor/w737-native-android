<#
.SYNOPSIS
    One-click Phase 1 Kernel 6.12.107 side-by-side one-shot installer & hardware self-tester
    for Samsung Galaxy Book2 (SM-W737PZ).

.DESCRIPTION
    Downloads the kernel build pinned in kernel-dist.lock (or, with -RunId, the artifact of that
    'kernel-6.12.yml' run),
    verifies SHA256SUMS and PE64 header patching locally via tools/pe/w737-pe-patch.py check,
    verifies grub-editenv round-trip safety on 4096B/sector FAT32 W737A_EFI (HCTL 0:0:0:0 part 5),
    stages the Phase 1 kernel + v2 DTB + modules side-by-side WITHOUT modifying Windows 11
    (HCTL 0:0:0:0 part 1..4) or UFS firmware LUNs (HCTL != 0:0:0:0) and keeping Debian v1 as GRUB default=0,
    sets a one-shot GRUB next_entry, and optionally runs post-boot hardware verification.

.EXAMPLE
    powershell -ExecutionPolicy Bypass -File tools\install\install-phase1-kernel.ps1
    powershell -ExecutionPolicy Bypass -File tools\install\install-phase1-kernel.ps1 -VerifyOnly
    powershell -ExecutionPolicy Bypass -File tools\install\install-phase1-kernel.ps1 -DryRun
#>

[CmdletBinding()]
param(
    [string]$HostAlias = 'w737',
    [string]$Repo = 'ZachNor/w737-native-android',
    [string]$RunId = '',
    [switch]$DryRun,
    [switch]$SkipReboot,
    [switch]$VerifyOnly,
    [switch]$Yes
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$ScriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$RepoRoot = (Resolve-Path (Join-Path $ScriptDir '..\..')).Path
$OutDir = Join-Path $RepoRoot 'out\install\phase1-kernel'
$PePatcher = Join-Path $RepoRoot 'tools\pe\w737-pe-patch.py'

function Resolve-Tool {
    param([string]$Name, [string[]]$Fallbacks)
    foreach ($p in $Fallbacks) {
        if (Test-Path $p) { return $p }
    }
    $cmd = Get-Command $Name -ErrorAction SilentlyContinue
    if ($cmd -and ($cmd.Source -notlike '*\WindowsApps\*')) { return $cmd.Source }
    throw "Required tool '$Name' not found in PATH or fallback locations."
}

$SshExe = Resolve-Tool 'ssh' @('C:\Windows\System32\OpenSSH\ssh.exe')
$ScpExe = Resolve-Tool 'scp' @('C:\Windows\System32\OpenSSH\scp.exe')

function Invoke-RemoteBash {
    param(
        [string]$ScriptText,
        [switch]$UseSudo
    )
    $lfScript = $ScriptText -replace "`r`n", "`n"
    $remoteCmd = if ($UseSudo) { 'sudo bash -s' } else { 'bash -s' }
    $output = $lfScript | & $SshExe -o BatchMode=yes -o ConnectTimeout=10 $HostAlias $remoteCmd
    if ($LASTEXITCODE -ne 0) {
        throw "Remote command failed on $HostAlias (exit $LASTEXITCODE)."
    }
    return $output
}

function Run-HardwareSelfTest {
    Write-Host "=== [VERIFY] Running Phase 1 Kernel 6.12.107 hardware self-test on $HostAlias ===" -ForegroundColor Cyan
    $verifyScript = @'
set -euo pipefail
PASS=0
WARN=0
FAIL=0
ok()   { PASS=$((PASS+1)); echo "[PASS] $*"; }
warn() { WARN=$((WARN+1)); echo "[WARN] $*"; }
fail() { FAIL=$((FAIL+1)); echo "[FAIL] $*"; }

KREL="$(uname -r)"
echo "Kernel: $KREL"
if [[ "$KREL" == 6.12.107* ]]; then
  ok "Running Phase 1 clean in-tree kernel ($KREL)"
else
  fail "Unexpected kernel release ($KREL; expected 6.12.107*)"
fi

# 1. ramoops@bfe00000
if grep -qiE 'bfe00000.*ramoops|bfe00000.*reserved' /proc/iomem 2>/dev/null && [[ -d /sys/fs/pstore ]]; then
  ok "ramoops@bfe00000 active and /sys/fs/pstore mounted"
else
  fail "ramoops@bfe00000 or /sys/fs/pstore missing"
fi

# 2. KMS 2160x1440 + backlight + 24bpp
MODES="$(cat /sys/class/drm/card*-eDP-1/modes 2>/dev/null | tr '\n' ' ' || true)"
if [[ "$MODES" == *"2160x1440"* ]]; then
  ok "DRM KMS native mode 2160x1440 active ($MODES)"
else
  fail "DRM KMS 2160x1440 mode missing (got: ${MODES:-none})"
fi
if [[ -r /sys/class/backlight/w737_bl/max_brightness ]]; then
  ok "Backlight w737_bl ready ($(cat /sys/class/backlight/w737_bl/brightness)/$(cat /sys/class/backlight/w737_bl/max_brightness))"
else
  fail "/sys/class/backlight/w737_bl missing"
fi

# 3. UFS 4Kn + clkgate_enable=0 (discover LUN 0 dynamically via SCSI HCTL 0:0:0:0)
LUN0_DISK=""
for d in /sys/block/sd*; do
  [ -e "$d/device" ] || continue
  if [[ "$(basename "$(readlink -f "$d/device")")" == "0:0:0:0" ]]; then
    LUN0_DISK="/dev/$(basename "$d")"
    break
  fi
done
SS="$( [ -n "$LUN0_DISK" ] && blockdev --getss "$LUN0_DISK" 2>/dev/null || echo '?' )"
CLK="$(cat /sys/devices/platform/soc@0/1d84000.ufshc/clkgate_enable 2>/dev/null || echo '?')"
if [[ "$SS" == "4096" && "$CLK" == "0" ]]; then
  ok "UFS 4Kn ($LUN0_DISK HCTL=0:0:0:0) sector=4096 and 1d84000.ufshc clkgate_enable=0 (in-kernel quirk)"
else
  fail "UFS check failed (disk=${LUN0_DISK:-none}, sector=$SS, clkgate_enable=$CLK)"
fi

# 4. rtc0 allow-set-time
if [[ -e /sys/firmware/devicetree/base/soc@0/spmi@c440000/pmic@0/rtc@6000/allow-set-time ]]; then
  ok "DT allow-set-time present on rtc@6000 (rtc0=$(cat /sys/class/rtc/rtc0/date 2>/dev/null || echo '?') $(cat /sys/class/rtc/rtc0/time 2>/dev/null || echo '?'))"
else
  fail "DT allow-set-time missing on rtc@6000"
fi

# 5. GPIO6 Vol+ (gpio-keys) & GPIO19 Touch 06CB:5810 & Wacom 2D1F:005D
INPUTS="$(grep -E '^N: Name=' /proc/bus/input/devices 2>/dev/null || true)"
if echo "$INPUTS" | grep -qiE 'gpio-keys|Volume'; then
  ok "Native DT gpio-keys Volume Up (PM8998 GPIO 6) registered"
else
  fail "DT gpio-keys Volume Up missing from /proc/bus/input/devices"
fi
if echo "$INPUTS" | grep -qi '06CB:5810'; then
  ok "Synaptics Touchscreen 06CB:5810 (PM8998 GPIO 19 rail) registered"
else
  fail "Synaptics Touchscreen 06CB:5810 missing"
fi
if echo "$INPUTS" | grep -qiE 'w9013|2D1F:005D'; then
  ok "Wacom S Pen 2D1F:005D registered"
else
  warn "Wacom S Pen 2D1F:005D not visible in input list"
fi

# 6. DMA-BUF heap (system + optional CMA reserved)
if [[ -c /dev/dma_heap/system ]]; then
  ok "/dev/dma_heap/system active ($(ls -1 /dev/dma_heap 2>/dev/null | tr '\n' ' '))"
else
  warn "dma_heap state unexpected: $(ls -la /dev/dma_heap 2>/dev/null || echo none)"
fi

# 7. Verify GRUB next_entry was consumed cleanly (no boot-loop risk)
NEXT_E="$(grub-editenv /boot/efi/EFI/BOOT/grubenv list 2>/dev/null | grep '^next_entry=' || true)"
if [[ -z "$NEXT_E" || "$NEXT_E" == "next_entry=" ]]; then
  ok "GRUB one-shot next_entry cleared cleanly on boot"
else
  warn "GRUB grubenv still has $NEXT_E"
fi

echo "=== SUMMARY: PASS=$PASS WARN=$WARN FAIL=$FAIL ==="
[[ "$FAIL" -eq 0 ]]
'@
    Invoke-RemoteBash -ScriptText $verifyScript -UseSudo
}

if ($VerifyOnly) {
    Run-HardwareSelfTest
    exit 0
}

$PythonExe = Resolve-Tool 'python' @(
    "$env:LOCALAPPDATA\Python\bin\python.exe",
    "$env:LOCALAPPDATA\Programs\Python\Python312\python.exe",
    "$env:LOCALAPPDATA\Programs\Python\Python311\python.exe"
)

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

if (Test-Path $OutDir) { Remove-Item -Recurse -Force $OutDir }
New-Item -ItemType Directory -Path $OutDir -Force | Out-Null

if ([string]::IsNullOrWhiteSpace($RunId)) {
    Write-Host "=== [1-2/5] Downloading the pinned kernel -> $OutDir ===" -ForegroundColor Cyan
    $WorkDir = Join-Path $OutDir 'kernel'
    Get-PinnedKernel -Destination $WorkDir
}
else {
    Write-Host "=== [1-2/5] Downloading artifact from Run #$RunId (not the pinned kernel) -> $OutDir ===" -ForegroundColor Cyan
    $GhExe = Resolve-Tool 'gh' @('C:\Program Files\GitHub CLI\gh.exe')
    & $GhExe run download $RunId --repo $Repo --dir $OutDir
    if ($LASTEXITCODE -ne 0) { throw "gh run download failed for Run #$RunId." }
    $ArtifactDir = Get-ChildItem -Path $OutDir -Directory -Filter 'w737-kernel-*' | Select-Object -First 1
    if (-not $ArtifactDir) { throw "Run #$RunId has no kernel artifact." }
    $WorkDir = $ArtifactDir.FullName
}

$ImageEfi = Join-Path $WorkDir 'Image.efi'
$V2Dtb = Join-Path $WorkDir 'dtbs\sdm850-samsung-w737-v2.dtb'
$HotplugDtb = Join-Path $WorkDir 'dtbs\sdm850-samsung-w737-hotplug.dtb'
$Initramfs = Join-Path $WorkDir 'initramfs-phase1-test.cpio.gz'
$ModulesZst = Join-Path $WorkDir 'modules.tar.zst'
$KernelConfig = Join-Path $WorkDir 'kernel.config'
$ShaFile = Join-Path $WorkDir 'SHA256SUMS'

foreach ($req in @($ImageEfi, $V2Dtb, $HotplugDtb, $Initramfs, $ModulesZst, $KernelConfig, $ShaFile)) {
    if (-not (Test-Path $req)) {
        throw "Missing expected kernel artifact file: $req"
    }
}

Write-Host "=== [3/5] Verifying SHA256SUMS & PE64 header gate (w737-pe-patch.py check) ===" -ForegroundColor Cyan
Get-Content $ShaFile | ForEach-Object {
    $line = $_.Trim()
    if (-not $line) { return }
    $parts = $line -split '\s+', 2
    $expected = $parts[0].ToLowerInvariant()
    $rel = $parts[1].TrimStart('*', '.', '/') -replace '/', '\'
    $full = Join-Path $WorkDir $rel
    if (-not (Test-Path $full)) { throw "SHA256SUMS target missing: $full" }
    $actual = (Get-FileHash -Path $full -Algorithm SHA256).Hash.ToLowerInvariant()
    if ($actual -ne $expected) {
        throw "SHA-256 mismatch for $rel (expected $expected, got $actual)"
    }
}
Write-Host "  [OK] All artifact SHA-256 checksums verified." -ForegroundColor Green

& $PythonExe $PePatcher check $ImageEfi
if ($LASTEXITCODE -ne 0) {
    throw "PE64 header gate FAILED on $ImageEfi! Refusing to install unpatched kernel."
}
Write-Host "  [OK] PE64 header check passed (CertDir=0, DllCharacteristics=0, CheckSum=0)." -ForegroundColor Green

Write-Host ""
Write-Host "=== SAFETY SUMMARY (Windows 11 & Debian v1 Protected) ===" -ForegroundColor Yellow
Write-Host "  Target host       : $HostAlias"
Write-Host "  Protected disks   : HCTL 0:0:0:0 part 1..4 (Windows 11) and HCTL != 0:0:0:0 (UFS LUNs 1..5) — NEVER TOUCHED"
Write-Host "  Staged path       : /boot/efi/w737-v2/ (strictly on W737A_EFI: HCTL 0:0:0:0 part 5)"
Write-Host "  GRUB default=0    : Debian v1 REMAINS default=0"
Write-Host "  Boot mechanism    : One-shot GRUB next_entry (hard power-off automatically returns to Debian v1)"
Write-Host "  Permanent flags   : efi=noruntime + usbcore.autosuspend=-1 + module_blacklist=ipa,qcrypto"

if ($DryRun) {
    Write-Host ""
    Write-Host "[DRY-RUN] Local verification complete. Not connecting to $HostAlias." -ForegroundColor Green
    exit 0
}

if (-not $Yes) {
    $ans = Read-Host "Proceed to stage Phase 1 Kernel 6.12.107 onto $HostAlias (type YES to continue)"
    if ($ans -ne 'YES') {
        Write-Host "Aborted by user." -ForegroundColor Yellow
        exit 0
    }
}

Write-Host "=== [4/5] Verifying W737A_EFI (HCTL 0:0:0:0 part 5) 4Kn FAT32 & grub-editenv round-trip on $HostAlias ===" -ForegroundColor Cyan
$preflightRemote = @'
set -euo pipefail
mountpoint -q /boot/efi || { echo "ERROR: /boot/efi is not mounted"; exit 1; }

LUN0_DISK=""
for d in /sys/block/sd*; do
  [ -e "$d/device" ] || continue
  if [[ "$(basename "$(readlink -f "$d/device")")" == "0:0:0:0" ]]; then
    LUN0_DISK="/dev/$(basename "$d")"
    break
  fi
done
[[ -n "$LUN0_DISK" && -b "$LUN0_DISK" ]] || { echo "ERROR: Could not locate UFS LUN 0 (SCSI HCTL 0:0:0:0)" >&2; exit 1; }

EFI_SRC="$(readlink -f "$(findmnt -no SOURCE /boot/efi)")"
echo "EFI mount source: $EFI_SRC (LUN0 disk: $LUN0_DISK)"
EFI_BASE="${EFI_SRC#/dev/}"
[[ -r "/sys/class/block/$EFI_BASE/partition" ]] || { echo "ERROR: $EFI_SRC is not a block partition" >&2; exit 1; }
EFI_PARTN="$(cat "/sys/class/block/$EFI_BASE/partition")"
EFI_PKNAME="$(basename "$(readlink -f "/sys/class/block/$EFI_BASE/..")")"
EFI_HCTL="$(basename "$(readlink -f "/sys/block/$EFI_PKNAME/device")")"
EFI_LABEL="$(blkid -s LABEL -o value "$EFI_SRC" 2>/dev/null || true)"

# Hard-lock guardrails: refuse HCTL != 0:0:0:0 and refuse part 1..4 (or anything != part 5)
[[ "$EFI_HCTL" == "0:0:0:0" ]] || { echo "SAFETY ABORT: /boot/efi is on HCTL=$EFI_HCTL (expected 0:0:0:0)" >&2; exit 1; }
[[ "$EFI_PARTN" == "5" ]] || { echo "SAFETY ABORT: /boot/efi is partition $EFI_PARTN (expected 5; parts 1..4 are Windows-protected)" >&2; exit 1; }
[[ "$EFI_LABEL" == "W737A_EFI" ]] || { echo "SAFETY ABORT: /boot/efi LABEL='$EFI_LABEL' (expected W737A_EFI)" >&2; exit 1; }
[[ -f /boot/efi/w737-android-ufs.marker ]] || { echo "SAFETY ABORT: /boot/efi/w737-android-ufs.marker missing" >&2; exit 1; }

SS="$(blockdev --getss "$EFI_SRC")"
echo "$EFI_SRC (HCTL=$EFI_HCTL part=$EFI_PARTN label=$EFI_LABEL) sector size: $SS"
[[ "$SS" == "4096" ]] || { echo "ERROR: Unexpected sector size $SS on $EFI_SRC"; exit 1; }
AVAIL_MB="$(df -Pm /boot/efi | awk 'NR==2 {print $4}')"
echo "W737A_EFI free: ${AVAIL_MB} MiB"
[[ "$AVAIL_MB" -ge 128 ]] || { echo "ERROR: Need >= 128 MiB free on /boot/efi"; exit 1; }

if ! command -v zstd >/dev/null 2>&1; then
  echo "ERROR: 'zstd' is not installed on target (needed for tar --zstd). Install it with: sudo apt-get update && sudo apt-get install -y zstd" >&2
  exit 1
fi

ENV_FILE="/boot/efi/EFI/BOOT/grubenv"
if [[ ! -f "$ENV_FILE" ]]; then
  grub-editenv "$ENV_FILE" create
fi
SZ="$(stat -c '%s' "$ENV_FILE")"
[[ "$SZ" == "1024" ]] || { echo "ERROR: $ENV_FILE size is $SZ (expected 1024)"; exit 1; }

# Mandatory round-trip test on 4096B FAT32 before trusting one-shot next_entry
grub-editenv "$ENV_FILE" set w737_env_test=ok
grub-editenv "$ENV_FILE" list | grep -qx 'w737_env_test=ok'
grub-editenv "$ENV_FILE" unset w737_env_test
[[ "$(stat -c '%s' "$ENV_FILE")" == "1024" ]] || { echo "ERROR: grubenv corrupted after round-trip"; exit 1; }
echo "PREFLIGHT_OK: $EFI_SRC (HCTL 0:0:0:0 part 5 W737A_EFI) 4Kn FAT32 & 1024B grubenv verified"
mkdir -p /tmp/w737-phase1-stage
'@
Invoke-RemoteBash -ScriptText $preflightRemote -UseSudo

Write-Host "=== [5/5] Uploading artifact, staging /boot/efi/w737-v2/ & setting GRUB one-shot ===" -ForegroundColor Cyan
& $ScpExe -o BatchMode=yes $ImageEfi $V2Dtb $HotplugDtb $Initramfs $ModulesZst $KernelConfig "${HostAlias}:/tmp/w737-phase1-stage/"
if ($LASTEXITCODE -ne 0) { throw "scp upload to $HostAlias failed." }

$stageRemote = @'
set -euo pipefail
STAGE="/tmp/w737-phase1-stage"
EFI_V2="/boot/efi/w737-v2"
GRUB_CFG="/boot/efi/EFI/BOOT/grub.cfg"
ENV_FILE="/boot/efi/EFI/BOOT/grubenv"
ENTRY_TITLE="W737 Phase 1 Kernel 6.12.107 (One-Shot Test)"

mkdir -p "$EFI_V2"
install -m 0644 "$STAGE/Image.efi" "$EFI_V2/Image.efi"
install -m 0644 "$STAGE/sdm850-samsung-w737-v2.dtb" "$EFI_V2/sdm850-samsung-w737-v2.dtb"
install -m 0644 "$STAGE/sdm850-samsung-w737-hotplug.dtb" "$EFI_V2/sdm850-samsung-w737-hotplug.dtb"
install -m 0644 "$STAGE/initramfs-phase1-test.cpio.gz" "$EFI_V2/initramfs-phase1-test.cpio.gz"

# Extract Phase 1 modules cleanly alongside existing Debian modules (never overwrites stock kernel)
tar --zstd -xf "$STAGE/modules.tar.zst" -C /
KREL="$(find /lib/modules -maxdepth 1 -type d -name '6.12.107*' -printf '%f\n' | sort -V | tail -n 1)"
test -n "$KREL"
if [[ -f "$STAGE/kernel.config" ]]; then
  install -m 0644 "$STAGE/kernel.config" "/boot/config-$KREL"
fi
depmod -a "$KREL"

# Build a Debian-bootable initrd for 6.12.107 so SSH/Wi-Fi stay up during Phase 1 kernel verification
if command -v update-initramfs >/dev/null 2>&1; then
  TMPDIR=/tmp update-initramfs -c -k "$KREL" -b "$STAGE" >/dev/null 2>&1 || TMPDIR=/tmp update-initramfs -u -k "$KREL" -b "$STAGE"
  install -m 0644 "$STAGE/initrd.img-$KREL" "$EFI_V2/initrd.img"
else
  cp -f "$EFI_V2/initramfs-phase1-test.cpio.gz" "$EFI_V2/initrd.img"
fi

if [[ -f "$GRUB_CFG" && ! -f "${GRUB_CFG}.pre-v2.bak" ]]; then
  cp -a "$GRUB_CFG" "${GRUB_CFG}.pre-v2.bak"
fi

ROOT_UUID="$(findmnt -no UUID /)"
python3 - "$GRUB_CFG" "$ROOT_UUID" "$ENTRY_TITLE" << 'PYGRUB'
from pathlib import Path
import re
import sys

cfg_path = Path(sys.argv[1])
root_uuid = sys.argv[2]
title = sys.argv[3]
txt = cfg_path.read_text(encoding="utf-8")

# Ensure load_env/next_entry one-shot block exists in grub.cfg
if "next_entry" not in txt:
    raise RuntimeError(f"{cfg_path} lacks next_entry load_env/save_env handler; refusing to arm one-shot boot!")

# Strip any previous Phase 1 test block cleanly
txt = re.sub(r"\n?# BEGIN W737_PHASE1_ONESHOT.*?# END W737_PHASE1_ONESHOT\n?", "\n", txt, flags=re.S)

block = (
    "\n# BEGIN W737_PHASE1_ONESHOT\n"
    f'menuentry "{title}" {{\n'
    f'    linux /w737-v2/Image.efi root=UUID={root_uuid} rw rootwait nokaslr efi=noruntime clk_ignore_unused pd_ignore_unused regulator_ignore_unused module_blacklist=ipa,qcrypto usbcore.autosuspend=-1 mem_sleep_default=s2idle panic=10 console=tty0\n'
    '    initrd /w737-v2/initrd.img\n'
    '    devicetree /w737-v2/sdm850-samsung-w737-v2.dtb\n'
    '}\n'
    "# END W737_PHASE1_ONESHOT\n"
)
cfg_path.write_text(txt.rstrip() + "\n" + block, encoding="utf-8", newline="\n")
print(f"Updated {cfg_path} with side-by-side entry: {title}")
PYGRUB

if [[ -d /boot/grub ]]; then
  cp -f "$GRUB_CFG" /boot/grub/grub.cfg
fi

grub-editenv "$ENV_FILE" set "next_entry=$ENTRY_TITLE"
grub-editenv "$ENV_FILE" list
rm -rf "$STAGE"
sync
echo "STAGE_OK: One-shot next_entry armed for $ENTRY_TITLE (default=0 untouched)"
'@
Invoke-RemoteBash -ScriptText $stageRemote -UseSudo

if ($SkipReboot) {
    Write-Host ""
    Write-Host "Staged cleanly (-SkipReboot specified). Run 'ssh $HostAlias sudo reboot' when ready, then re-run with -VerifyOnly." -ForegroundColor Green
    exit 0
}

Write-Host "Rebooting $HostAlias into one-shot Phase 1 Kernel 6.12.107..." -ForegroundColor Yellow
$prevEap = $ErrorActionPreference
try {
    $ErrorActionPreference = 'Continue'
    & $SshExe -o BatchMode=yes -o ConnectTimeout=5 $HostAlias 'sudo reboot' 2>&1 | Out-Null
} finally {
    $ErrorActionPreference = $prevEap
}
Start-Sleep -Seconds 15

$connected = $false
$deadline = (Get-Date).AddSeconds(180)
$attempt = 0
while ((Get-Date) -lt $deadline) {
    $attempt++
    $rc = 1
    $prevEap = $ErrorActionPreference
    try {
        $ErrorActionPreference = 'Continue'
        & $SshExe -o BatchMode=yes -o ConnectTimeout=5 $HostAlias 'true' 2>&1 | Out-Null
        $rc = $LASTEXITCODE
    } finally {
        $ErrorActionPreference = $prevEap
    }
    if ($rc -eq 0) {
        $connected = $true
        break
    }
    Write-Host ("  Waiting for SSH on $HostAlias (attempt $attempt)...") -ForegroundColor DarkGray
    Start-Sleep -Seconds 5
}

if (-not $connected) {
    Write-Warning "Could not reconnect to $HostAlias within 3 minutes. If the screen hung, hold Power to reboot back to Debian v1 (default=0) and run tools\diag\pull-logs-w737.ps1 to inspect /sys/fs/pstore."
    exit 1
}

Run-HardwareSelfTest
