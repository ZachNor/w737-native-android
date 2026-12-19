#!/usr/bin/env bash
# w737-backup.sh - Phase 0.5 READ-ONLY insurance backup for Samsung Galaxy Book2 SM-W737PZ.
#
# Usage (run on tablet under Debian v1 or Rescue Linux):
#     sudo bash w737-backup.sh [-o OUTDIR] [--allow-no-esp]
#
# Guarantees:
#   - 100% read-only on all block devices, UFS LUNs, ESP, sysfs, and firmware partitions;
#   - never calls mount/umount/modprobe; refuses output paths on vfat/NTFS or /boot,/sys,/proc,/dev,/run;
#   - backs up:
#       1) GPT binary + text tables for all 6 UFS LUNs (sda..sdf, 1d84000.ufshc);
#       2) Raw images of the 5 sensitive firmware/EFS LUNs (LUNs 1..5: sdb..sdf, ~348 MiB total;
#          LUN 0 main storage and any block device > 512 MiB are strictly excluded);
#       3) W737A_EFI configs/bootloader/DTBs (marker, EFI/, w737-boot/*.dtb, full SHA-256 manifest;
#          skips proprietary W737_FIRMWARE/*.mbn/*.elf and large vmlinuz/initrd);
#   - generates and self-verifies SHA256SUMS, then packages OUTDIR.tar.gz.

set -euo pipefail
export LC_ALL=C
export PATH="/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin"

OUT=""
ALLOW_NO_ESP=0
MAX_LUN_BYTES=536870912 # 512 MiB safety ceiling (refuses 118.8 GiB LUN 0 sda)

usage() {
	sed -n '2,16p' "$0" | sed 's/^# \{0,1\}//'
	exit "${1:-0}"
}

die() {
	printf 'w737-backup: ERROR: %s\n' "$*" >&2
	exit 1
}

while [ $# -gt 0 ]; do
	case "$1" in
	-o)
		[ $# -ge 2 ] || usage 2
		OUT="$2"
		shift 2
		;;
	--allow-no-esp)
		ALLOW_NO_ESP=1
		shift
		;;
	-h | --help) usage 0 ;;
	*) usage 2 ;;
	esac
done

[ "$(uname -s)" = "Linux" ] || die "must run on Linux (tablet Debian v1 or Rescue Linux)"
[ "$(id -u)" -eq 0 ] || die "must run as root (sudo)"
for cmd in sgdisk dd blockdev sha256sum findmnt tar readlink; do
	command -v "$cmd" >/dev/null 2>&1 || die "required command missing: $cmd"
done

TS="$(date -u +%Y%m%dT%H%M%SZ)"
[ -n "$OUT" ] || OUT="/tmp/w737-backup-${TS}"

guard_out() {
	local parent fstype
	parent="$(dirname -- "$OUT")"
	[ -d "$parent" ] || die "parent directory does not exist: $parent"
	parent="$(cd -- "$parent" && pwd -P)"
	case "$parent/" in
	/sys/* | /proc/* | /dev/* | /run/* | /boot/*)
		die "refusing to write below $parent"
		;;
	esac
	fstype="$(findmnt -n -o FSTYPE -T "$parent" 2>/dev/null || true)"
	case "$fstype" in
	vfat | msdos | fat | exfat | ntfs | ntfs3 | fuseblk)
		die "refusing to write to a $fstype filesystem ($parent): ESP/Windows stay untouched"
		;;
	esac
	[ ! -e "$OUT" ] || die "output already exists: $OUT"
	OUT="$parent/$(basename -- "$OUT")"
}
guard_out

umask 077
mkdir -p -- "$OUT/gpt" "$OUT/luns" "$OUT/w737a_efi"

# ---------------------------------------------------------------- 1. GPT & LUNs 1..5
gpt_count=0
lun_img_count=0
lun_total_bytes=0

for b in /sys/block/sd*; do
	[ -d "$b" ] || continue
	canon="$(readlink -f "$b")"
	case "$canon" in
	*/1d84000.ufshc/*) ;;
	*) continue ;;
	esac

	dev="$(basename -- "$b")"
	hctl="$(basename -- "$(readlink -f "$b/device")")"
	lun="${hctl##*:}"
	size_bytes="$(blockdev --getsize64 "/dev/$dev")"
	lbs="$(cat "$b/queue/logical_block_size")"

	printf 'w737-backup: GPT read-only backup /dev/%s (hctl=%s lun=%s lbs=%s size=%s)\n' \
		"$dev" "$hctl" "$lun" "$lbs" "$size_bytes"
	sgdisk --backup="$OUT/gpt/gpt-${dev}-lun${lun}.bin" "/dev/$dev" >/dev/null
	sgdisk -p "/dev/$dev" >"$OUT/gpt/gpt-${dev}-lun${lun}.txt"
	gpt_count=$((gpt_count + 1))

	case "$lun" in
	0)
		printf 'w737-backup: skipping raw dump of LUN 0 main storage (/dev/%s)\n' "$dev"
		;;
	1 | 2 | 3 | 4 | 5)
		if [ "$size_bytes" -gt "$MAX_LUN_BYTES" ]; then
			die "refusing raw dump of /dev/$dev (lun=$lun): size $size_bytes exceeds 512 MiB guard"
		fi
		printf 'w737-backup: dumping raw LUN %s (/dev/%s, %s bytes)...\n' "$lun" "$dev" "$size_bytes"
		dd if="/dev/$dev" of="$OUT/luns/${dev}-lun${lun}.img" bs=1M status=none
		actual_bytes="$(stat -c %s "$OUT/luns/${dev}-lun${lun}.img")"
		[ "$actual_bytes" -eq "$size_bytes" ] || die "short read on /dev/$dev: got $actual_bytes expected $size_bytes"
		lun_img_count=$((lun_img_count + 1))
		lun_total_bytes=$((lun_total_bytes + actual_bytes))
		;;
	*)
		die "unexpected UFS LUN index '$lun' on /dev/$dev"
		;;
	esac
done

[ "$gpt_count" -eq 6 ] || die "expected 6 UFS GPT backups (lun0..lun5), got $gpt_count"
[ "$lun_img_count" -eq 5 ] || die "expected 5 sensitive UFS LUN images (lun1..lun5), got $lun_img_count"

# ---------------------------------------------------------------- 2. W737A_EFI configs & DTBs
W737A_MNT=""
while IFS= read -r mp; do
	[ -e "$mp/w737-android-ufs.marker" ] && W737A_MNT="$mp"
done < <(findmnt -rn -t vfat -o TARGET 2>/dev/null)

if [ -n "$W737A_MNT" ]; then
	printf 'w737-backup: copying W737A_EFI configs & DTBs from %s (read-only)...\n' "$W737A_MNT"
	(
		cd -- "$W737A_MNT"
		find . -type f -print0 | LC_ALL=C sort -z | xargs -0 -r sha256sum
	) >"$OUT/w737a_efi/ALL_ESP_FILES.sha256"

	cp -p -- "$W737A_MNT/w737-android-ufs.marker" "$OUT/w737a_efi/"
	if [ -d "$W737A_MNT/EFI" ]; then
		cp -rp -- "$W737A_MNT/EFI" "$OUT/w737a_efi/"
	fi
	if [ -d "$W737A_MNT/w737-boot" ]; then
		mkdir -p -- "$OUT/w737a_efi/w737-boot"
		for dtb in "$W737A_MNT"/w737-boot/*.dtb; do
			[ -f "$dtb" ] && cp -p -- "$dtb" "$OUT/w737a_efi/w737-boot/"
		done
	fi
	if [ -f "$W737A_MNT/W737_FIRMWARE/README.txt" ]; then
		mkdir -p -- "$OUT/w737a_efi/W737_FIRMWARE"
		cp -p -- "$W737A_MNT/W737_FIRMWARE/README.txt" "$OUT/w737a_efi/W737_FIRMWARE/"
	fi
elif [ "$ALLOW_NO_ESP" -eq 1 ]; then
	printf 'w737-backup: W737A_EFI not mounted (--allow-no-esp set; skipped)\n'
else
	die "W737A_EFI not mounted (marker /w737-android-ufs.marker not found on any vfat mount)"
fi

# ---------------------------------------------------------------- 3. SHA256SUMS + archive
(
	cd -- "$OUT"
	find gpt luns w737a_efi -type f -print0 | LC_ALL=C sort -z | xargs -0 sha256sum >SHA256SUMS
	sha256sum -c --quiet SHA256SUMS
)

tar -C "$(dirname -- "$OUT")" -czf "${OUT}.tar.gz" "$(basename -- "$OUT")"
if [ -n "${SUDO_USER:-}" ]; then
	chown -R "$SUDO_USER": "$OUT" "${OUT}.tar.gz" 2>/dev/null || true
fi

printf 'w737-backup: OK gpt=%d luns=%d lun_bytes=%d archive=%s.tar.gz\n' \
	"$gpt_count" "$lun_img_count" "$lun_total_bytes" "$OUT"
