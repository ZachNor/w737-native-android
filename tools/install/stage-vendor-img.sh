#!/usr/bin/env bash
# stage-vendor-img.sh - Replace android/vendor.img on W737_A16. Runs as root on the tablet's Debian v1.
#
# It never formats, never writes /boot/efi, never sets the GRUB one-shot and never reboots. Every disk is
# found by HCTL 0:0:0:0 and label, not by /dev/sdX. First copy vendor.img.zst to the tablet with scp.
#
# Usage: ssh w737 sudo bash -s -- <COMMIT> <SHA256_OF_ZST> <SHA256_OF_VENDOR_IMG> <VENDOR_IMG_ZST> \
#            <tools/install/stage-vendor-img.sh

set -euo pipefail
export LC_ALL=C

die() {
	printf 'stage-vendor-img: ABORT: %s\n' "$*" >&2
	exit 1
}
sha256_of() { sha256sum -- "$1" | cut -d' ' -f1; }

[ "$#" -eq 4 ] || die "expected 4 arguments, got $#"
COMMIT="$1"
ZST_SHA256="$2"
IMG_SHA256="$3"
ZST="$4"
[[ "$COMMIT" =~ ^[0-9a-f]{40}$ ]] || die "bad commit"
[[ "$ZST_SHA256" =~ ^[0-9a-f]{64}$ && "$IMG_SHA256" =~ ^[0-9a-f]{64}$ ]] || die "bad SHA-256"
[ "$(id -u)" -eq 0 ] || die "not root"
for tool in blkid blockdev dumpe2fs findmnt mount umount zstd; do
	command -v "$tool" >/dev/null 2>&1 || die "$tool is not installed"
done
[ -f "$ZST" ] || die "missing $ZST"
[ "$(sha256_of "$ZST")" = "$ZST_SHA256" ] || die "the uploaded file is damaged"

# LUN 0 only; Debian v1 (partition 6) must be the running system
LUN0=(/sys/bus/scsi/devices/0:0:0:0/block/*)
if [ "${#LUN0[@]}" -ne 1 ] || [ ! -d "${LUN0[0]}" ]; then die "UFS LUN 0 (HCTL 0:0:0:0) not found"; fi
DISK="$(basename "${LUN0[0]}")"
ROOT_DEV="$(readlink -f "$(findmnt -no SOURCE /)")"
[ "$(blkid -s LABEL -o value "$ROOT_DEV")" = W737_ANDROID ] || die "the running system is not Debian v1"

TARGET=""
for part in "${LUN0[0]}/$DISK"*; do
	[ -r "$part/partition" ] || continue
	dev="/dev/$(basename "$part")"
	[ "$(blkid -s LABEL -o value "$dev" 2>/dev/null || true)" = W737_A16 ] || continue
	[ -z "$TARGET" ] || die "two partitions are labelled W737_A16"
	[ "$(cat "$part/partition")" -eq 7 ] || die "$dev is labelled W737_A16 but is not partition 7"
	TARGET="$dev"
done
[ -n "$TARGET" ] || die "no partition labelled W737_A16 on LUN 0"
[ "$TARGET" != "$ROOT_DEV" ] || die "the target is the running system"
[ "$(blockdev --getss "$TARGET")" = 4096 ] || die "$TARGET is not 4Kn"
if findmnt -no TARGET "$TARGET" >/dev/null; then die "$TARGET is mounted; unmount it first"; fi
printf 'Target: %s on LUN 0 (%s), label W737_A16\n' "$TARGET" "$DISK"

BACKUP="/root/w737-backup-pre-${COMMIT:0:7}"
[ ! -e "$BACKUP" ] || die "$BACKUP already exists"
GRUBENV=/boot/efi/EFI/BOOT/grubenv
[ "$(stat -c %s "$GRUBENV")" = 1024 ] || die "$GRUBENV is not 1024 bytes"

MNT="$(mktemp -d /mnt/w737-a16.XXXXXX)"
NEW="" # set while this run has an unfinished image on the target
trap '[ -z "$NEW" ] || rm -f -- "$NEW"; if findmnt -no TARGET "$MNT" >/dev/null; then umount "$MNT"; fi; rmdir "$MNT"' EXIT
mount -t ext4 "$TARGET" "$MNT"
IMG="$MNT/android/vendor.img"
[ -f "$IMG" ] || die "no android/vendor.img on W737_A16"
[ ! -e "$IMG.new" ] || die "$IMG.new is left over from another run; look at it first"
SIZE="$(stat -c %s "$IMG")"
[ "$(($(stat -f -c '%a * %S' "$MNT")))" -gt "$((SIZE + 268435456))" ] || die "not enough space on W737_A16"
[ "$(($(stat -f -c '%a * %S' /root)))" -gt "$((SIZE + 268435456))" ] || die "not enough space for the backup"

printf 'Backup: %s\n' "$BACKUP"
OLD_SHA256="$(sha256_of "$IMG")"
mkdir -m 0700 "$BACKUP"
cp -- "$IMG" "$BACKUP/vendor.img"
cp -- "$GRUBENV" "$BACKUP/grubenv"
(cd "$BACKUP" && sha256sum vendor.img grubenv >SHA256SUMS)
sync
[ "$(sha256_of "$BACKUP/vendor.img")" = "$OLD_SHA256" ] || die "the backup differs from the installed image"
[ "$(sha256_of "$BACKUP/grubenv")" = "$(sha256_of "$GRUBENV")" ] || die "the backup of grubenv differs from $GRUBENV"

# The installed image stays in place until the new one is complete and verified.
# Until then every exit removes it.
NEW="$IMG.new"
zstd -d -q -o "$NEW" -- "$ZST" || die "cannot decompress $ZST; the installed vendor.img is unchanged"
[ "$(sha256_of "$NEW")" = "$IMG_SHA256" ] || die "the decompressed vendor.img has another SHA-256; the installed one is unchanged"
HEADER="$(dumpe2fs -h "$NEW" 2>/dev/null)" || die "the new vendor.img is not ext4; the installed one is unchanged"
BLOCK_SIZE_LINE=$'\n''Block size: +4096'$'\n'
[[ "$HEADER"$'\n' =~ $BLOCK_SIZE_LINE ]] || die "the new vendor.img has no 4096-byte blocks; the installed one is unchanged"
chown --reference="$IMG" "$NEW"
chmod --reference="$IMG" "$NEW"
sync
mv -f -- "$NEW" "$IMG"
NEW=""
sync
echo 3 >/proc/sys/vm/drop_caches
[ "$(sha256_of "$IMG")" = "$IMG_SHA256" ] || die "vendor.img reads back differently; restore it from $BACKUP before booting Android"
printf 'vendor.img: %s -> %s\n' "$OLD_SHA256" "$IMG_SHA256"
printf 'STAGE_VENDOR_IMG_OK\n'
