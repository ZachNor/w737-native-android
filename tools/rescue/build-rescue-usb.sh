#!/usr/bin/env bash
# build-rescue-usb.sh - Build a blob-free thin Debian ARM64 Rescue USB image (T0.7)
# powered by this repo's clean in-tree Linux 6.12.107 PE64-patched kernel.
#
# Runs natively on ubuntu-24.04-arm (GitHub Actions) with zero QEMU emulation.
# Usage: sudo bash tools/rescue/build-rescue-usb.sh <KERNEL_DIST_DIR> <OUT_DIR>

set -euo pipefail
export LC_ALL=C

SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)"
REPO_ROOT="$(cd -- "$SCRIPT_DIR/../.." && pwd -P)"

KDIST="${1:-}"
OUT_DIR="${2:-$REPO_ROOT/out/rescue-usb}"
IMG_SIZE_MIB="${RESCUE_IMG_SIZE_MIB:-1536}"
EFI_SIZE_MIB=256
DEBIAN_SUITE="${RESCUE_DEBIAN_SUITE:-bookworm}"
DEBIAN_MIRROR="${RESCUE_DEBIAN_MIRROR:-http://deb.debian.org/debian}"

die() {
	printf 'build-rescue-usb: ERROR: %s\n' "$*" >&2
	exit 1
}

[ "$(id -u)" -eq 0 ] || die "must run as root (for loop/debootstrap)"
if [ -z "$KDIST" ] || [ ! -d "$KDIST" ]; then
	die "usage: $0 <KERNEL_DIST_DIR> [OUT_DIR]"
fi

for f in \
	"$KDIST/Image.efi" \
	"$KDIST/dtbs/sdm850-samsung-w737-v2.dtb" \
	"$KDIST/dtbs/sdm850-samsung-w737-hotplug.dtb" \
	"$KDIST/dtbs/sdm850-samsung-w737-stock119.dtb" \
	"$KDIST/modules.tar.zst" \
	"$KDIST/initramfs-phase1-test.cpio.gz"; do
	[ -f "$f" ] || die "missing kernel artifact input: $f"
done

printf '=== [1/7] Verifying PE64 header gate on %s/Image.efi ===\n' "$KDIST"
python3 "$REPO_ROOT/tools/pe/w737-pe-patch.py" check "$KDIST/Image.efi"

mkdir -p "$OUT_DIR"
WORK="$(mktemp -d "${RUNNER_TEMP:-/tmp}/w737-rescue.XXXXXX")"
LOOP_DEV=""
MNT_ROOT="$WORK/mnt-root"
MNT_EFI="$WORK/mnt-efi"

cleanup() {
	set +e
	for mp in "$MNT_ROOT/dev/pts" "$MNT_ROOT/dev" "$MNT_ROOT/proc" "$MNT_ROOT/sys" "$MNT_EFI" "$MNT_ROOT"; do
		if mountpoint -q "$mp" 2>/dev/null; then
			umount -lf "$mp" 2>/dev/null || true
		fi
	done
	if [ -n "$LOOP_DEV" ]; then
		losetup -d "$LOOP_DEV" 2>/dev/null || true
	fi
	rm -rf "$WORK"
}
trap cleanup EXIT

RAW_IMG="$WORK/w737-rescue-usb-arm64.img"

printf '=== [2/7] Creating %d MiB GPT disk image (W737_RESCUE_EFI + W737_RESCUE_ROOT) ===\n' "$IMG_SIZE_MIB"
truncate -s "${IMG_SIZE_MIB}M" "$RAW_IMG"
parted -s "$RAW_IMG" \
	mklabel gpt \
	mkpart W737_RESCUE_EFI fat32 1MiB "$((EFI_SIZE_MIB + 1))MiB" \
	set 1 esp on \
	mkpart W737_RESCUE_ROOT ext4 "$((EFI_SIZE_MIB + 1))MiB" 100%

LOOP_DEV="$(losetup --find --show --partscan "$RAW_IMG")"
partprobe "$LOOP_DEV" || true
udevadm settle || true

PART_EFI="${LOOP_DEV}p1"
PART_ROOT="${LOOP_DEV}p2"
if [ ! -b "$PART_EFI" ] || [ ! -b "$PART_ROOT" ]; then
	die "loop partitions missing ($PART_EFI, $PART_ROOT)"
fi

mkfs.vfat -F 32 -n W737_RESCUE "$PART_EFI"
mkfs.ext4 -F -b 4096 -L W737_RESCUE_ROOT "$PART_ROOT"

mkdir -p "$MNT_ROOT" "$MNT_EFI"
mount "$PART_ROOT" "$MNT_ROOT"
mount "$PART_EFI" "$MNT_EFI"

printf '=== [3/7] Bootstrapping minimal Debian %s ARM64 rescue rootfs ===\n' "$DEBIAN_SUITE"
debootstrap \
	--arch=arm64 \
	--variant=minbase \
	--include=systemd,systemd-sysv,udev,kmod,openssh-server,wpasupplicant,iw,iproute2,iputils-ping,isc-dhcp-client,ca-certificates,curl,parted,gdisk,dosfstools,e2fsprogs,f2fs-tools,ntfs-3g,zstd,xz-utils,tar,usbutils,i2c-tools,device-tree-compiler,grub-efi-arm64-bin,initramfs-tools,busybox,nano,less,sudo \
	"$DEBIAN_SUITE" "$MNT_ROOT" "$DEBIAN_MIRROR"

printf '=== [4/7] Installing W737 Linux 6.12.107 modules, pstore tools & rescue config ===\n'
tar --zstd -xf "$KDIST/modules.tar.zst" -C "$MNT_ROOT"
KREL="$(find "$MNT_ROOT/lib/modules" -maxdepth 1 -mindepth 1 -type d -printf '%f\n' | sort -V | tail -n 1)"
[ -n "$KREL" ] || die "no kernel modules directory extracted"
printf 'Rescue kernel release: %s\n' "$KREL"
mkdir -p "$MNT_ROOT/boot"
if [ -f "$KDIST/kernel.config" ]; then
	install -m 0644 "$KDIST/kernel.config" "$MNT_ROOT/boot/config-$KREL"
fi

# Configure hostname, fstab, rescue account (passwordless local console + SSH key slot)
printf 'w737-rescue\n' >"$MNT_ROOT/etc/hostname"
cat <<'HOSTS' >"$MNT_ROOT/etc/hosts"
127.0.0.1 localhost w737-rescue
::1       localhost ip6-localhost ip6-loopback
HOSTS

cat <<'FSTAB' >"$MNT_ROOT/etc/fstab"
LABEL=W737_RESCUE_ROOT /         ext4  defaults,noatime,errors=remount-ro 0 1
LABEL=W737_RESCUE      /boot/efi vfat  defaults,umask=0077                0 2
pstore                 /sys/fs/pstore pstore defaults,nofail              0 0
FSTAB

# Guarantee UFS 4Kn + USB + display modules are in rescue initramfs
mkdir -p "$MNT_ROOT/etc/initramfs-tools"
cat <<'MODS' >>"$MNT_ROOT/etc/initramfs-tools/modules"
ufs_qcom
phy_qcom_qmp_ufs
ti_sn65dsi86
panel_w737
msm
usb_storage
uas
MODS

# Pstore + diagnostic collector helper
mkdir -p "$MNT_ROOT/usr/local/sbin"
cat <<'PSTORE_HELPER' >"$MNT_ROOT/usr/local/sbin/w737-dump-pstore"
#!/usr/bin/env bash
set -euo pipefail
OUT="${1:-/boot/efi/pstore-dump-$(date -u +%Y%m%d-%H%M%S)}"
mkdir -p "$OUT"
if [ -d /sys/fs/pstore ]; then
	cp -a /sys/fs/pstore/. "$OUT/" 2>/dev/null || true
fi
dmesg >"$OUT/dmesg.txt" 2>/dev/null || true
lsblk -o NAME,SIZE,LOG-SEC,PHY-SEC,FSTYPE,LABEL,PARTLABEL >"$OUT/lsblk.txt" 2>/dev/null || true
printf 'Saved rescue diagnostics to %s\n' "$OUT"
PSTORE_HELPER
chmod 0755 "$MNT_ROOT/usr/local/sbin/w737-dump-pstore"

# Mount chroot pseudo-filesystems to run depmod, configure rescue user, and build initrd
mount --bind /dev "$MNT_ROOT/dev"
mount --bind /dev/pts "$MNT_ROOT/dev/pts"
mount -t proc proc "$MNT_ROOT/proc"
mount -t sysfs sysfs "$MNT_ROOT/sys"

chroot "$MNT_ROOT" /bin/bash -euxo pipefail -c "
  depmod -a '$KREL'
  useradd -m -s /bin/bash -G sudo rescue || true
  echo 'rescue:w737rescue' | chpasswd
  echo 'rescue ALL=(ALL) NOPASSWD:ALL' > /etc/sudoers.d/90-rescue
  chmod 0440 /etc/sudoers.d/90-rescue
  mkdir -p /etc/ssh/sshd_config.d /home/rescue/.ssh
  chmod 0700 /home/rescue/.ssh
  chown rescue:rescue /home/rescue/.ssh
  printf 'PermitRootLogin no\nPasswordAuthentication yes\n' > /etc/ssh/sshd_config.d/99-rescue.conf
  systemctl enable ssh.service || true
  update-initramfs -c -k '$KREL'
  apt-get clean
  rm -rf /var/lib/apt/lists/*
"

umount -lf "$MNT_ROOT/dev/pts" "$MNT_ROOT/dev" "$MNT_ROOT/proc" "$MNT_ROOT/sys"

printf '=== [5/7] Building standalone grub-arm64-efi (NO shim) & permanent efi=noruntime grub.cfg ===\n'
mkdir -p "$MNT_EFI/EFI/BOOT" "$MNT_EFI/w737-boot" "$MNT_EFI/W737_FIRMWARE"

install -m 0644 "$KDIST/Image.efi" "$MNT_EFI/w737-boot/Image.efi"
install -m 0644 "$KDIST/dtbs/sdm850-samsung-w737-v2.dtb" "$MNT_EFI/w737-boot/sdm850-samsung-w737-v2.dtb"
install -m 0644 "$KDIST/dtbs/sdm850-samsung-w737-hotplug.dtb" "$MNT_EFI/w737-boot/sdm850-samsung-w737-hotplug.dtb"
install -m 0644 "$KDIST/dtbs/sdm850-samsung-w737-stock119.dtb" "$MNT_EFI/w737-boot/sdm850-samsung-w737-stock119.dtb"
install -m 0644 "$MNT_ROOT/boot/initrd.img-$KREL" "$MNT_EFI/w737-boot/initrd.img"
install -m 0644 "$KDIST/initramfs-phase1-test.cpio.gz" "$MNT_EFI/w737-boot/initramfs-smoke.cpio.gz"
touch "$MNT_EFI/w737-rescue-usb.marker"

cat <<'FWREADME' >"$MNT_EFI/W737_FIRMWARE/README.txt"
This public Rescue USB image intentionally contains ZERO proprietary firmware blobs.
To enable Wi-Fi on rescue USB if needed, run on-device:
  mount -o ro /dev/sda3 /mnt  # Windows 11 C: read-only
and extract the 11 DriverStore firmware files via tools/install/extract-w737-blobs.sh.
FWREADME

# Build standalone GRUB EFI binary without Secure Boot shim
cat <<'EARLYCFG' >"$WORK/grub-early.cfg"
search --no-floppy --file --set=root /w737-rescue-usb.marker
set prefix=($root)/EFI/BOOT
configfile ($root)/EFI/BOOT/grub.cfg
EARLYCFG

grub-mkstandalone \
	--format=arm64-efi \
	--output="$MNT_EFI/EFI/BOOT/BOOTAA64.EFI" \
	--locales="" \
	--fonts="" \
	"boot/grub/grub.cfg=$WORK/grub-early.cfg"

cat <<'GRUBCFG' >"$MNT_EFI/EFI/BOOT/grub.cfg"
set timeout=5
set default=0

menuentry "W737 Rescue Linux 6.12.107 (v2 DTB - Safe Default)" {
    linux /w737-boot/Image.efi root=LABEL=W737_RESCUE_ROOT rw rootwait nokaslr efi=noruntime clk_ignore_unused pd_ignore_unused regulator_ignore_unused module_blacklist=ipa,qcrypto usbcore.autosuspend=-1 mem_sleep_default=s2idle console=tty0
    initrd /w737-boot/initrd.img
    devicetree /w737-boot/sdm850-samsung-w737-v2.dtb
}

menuentry "W737 Rescue Linux 6.12.107 (Hotplug DTB Fallback)" {
    linux /w737-boot/Image.efi root=LABEL=W737_RESCUE_ROOT rw rootwait nokaslr efi=noruntime clk_ignore_unused pd_ignore_unused regulator_ignore_unused module_blacklist=ipa,qcrypto usbcore.autosuspend=-1 mem_sleep_default=s2idle console=tty0
    initrd /w737-boot/initrd.img
    devicetree /w737-boot/sdm850-samsung-w737-hotplug.dtb
}

menuentry "W737 Phase 1 Thin Smoke Initramfs (RAM-Only Shell)" {
    linux /w737-boot/Image.efi nokaslr efi=noruntime clk_ignore_unused pd_ignore_unused regulator_ignore_unused module_blacklist=ipa,qcrypto usbcore.autosuspend=-1 mem_sleep_default=s2idle console=tty0
    initrd /w737-boot/initramfs-smoke.cpio.gz
    devicetree /w737-boot/sdm850-samsung-w737-v2.dtb
}
GRUBCFG

printf '=== [6/7] Running final PE64, efi=noruntime & zero-proprietary-blob gates ===\n'
python3 "$REPO_ROOT/tools/pe/w737-pe-patch.py" check "$MNT_EFI/w737-boot/Image.efi"

# Assert every linux command in grub.cfg contains permanent efi=noruntime
while IFS= read -r line; do
	case "$line" in
	*"efi=noruntime"*) ;;
	*) die "GRUB linux entry missing permanent efi=noruntime: $line" ;;
	esac
done < <(grep -E '^[[:space:]]*linux[[:space:]]' "$MNT_EFI/EFI/BOOT/grub.cfg")

# Assert zero proprietary Qualcomm/Windows firmware blobs exist anywhere on the rescue image
BAD_BLOBS="$(find "$MNT_EFI" "$MNT_ROOT/lib/firmware" -type f \( -name '*.mbn' -o -name '*.mdt' -o -name 'ipa_fws.elf' -o -name 'msadp' -o -name 'a630_*' -o -name 'hexagonrpcd' \) 2>/dev/null || true)"
if [ -n "$BAD_BLOBS" ]; then
	printf '%s\n' "$BAD_BLOBS" >&2
	die "proprietary blob detected inside rescue USB image!"
fi

sync
umount "$MNT_EFI"
umount "$MNT_ROOT"
losetup -d "$LOOP_DEV"
LOOP_DEV=""

printf '=== [7/7] Compressing rescue USB image (zstd) & generating SHA256SUMS ===\n'
OUT_ZST="$OUT_DIR/w737-rescue-usb-arm64.img.zst"
zstd -T0 -9 --rm -f "$RAW_IMG" -o "$OUT_ZST"
(
	cd "$OUT_DIR"
	sha256sum "w737-rescue-usb-arm64.img.zst" >SHA256SUMS
)
ls -lh "$OUT_DIR"
cat "$OUT_DIR/SHA256SUMS"
printf 'build-rescue-usb: OK\n'
