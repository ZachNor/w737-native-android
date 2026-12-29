#!/usr/bin/env bash
# build-android-initramfs.sh - Build blob-free Android 16 UEFI first-stage initramfs
# for Samsung Galaxy Book2 (SM-W737PZ).
#
# Usage: bash tools/phase2a/build-android-initramfs.sh <MODULES_TAR_ZST> <OUT_CPIO_GZ> [WIRELESS_REGDB_TAR_XZ]
#        W737_SPLASH=<static arm64 w737-splash> adds the boot picture (tools/phase2a/build-splash.sh)

set -euo pipefail
export LC_ALL=C

SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)"
REPO_ROOT="$(cd -- "$SCRIPT_DIR/../.." && pwd -P)"

MODS_ZST="${1:-}"
OUT_IMG="${2:-$REPO_ROOT/out/phase2a/initramfs-android16-w737.cpio.gz}"
REGDB_TAR="${3:-}"
RAMDISK_SRC="$REPO_ROOT/device/samsung/w737/ramdisk"

die() {
	printf 'build-android-initramfs: ERROR: %s\n' "$*" >&2
	exit 1
}

if [ -z "$MODS_ZST" ] || [ ! -f "$MODS_ZST" ]; then
	die "usage: $0 <MODULES_TAR_ZST> [OUT_CPIO_GZ]"
fi

BUSYBOX="$(command -v busybox 2>/dev/null || true)"
if [ -z "$BUSYBOX" ] || [ ! -x "$BUSYBOX" ]; then
	die "busybox-static not found"
fi

# Verify busybox is statically linked (allow static-pie)
LDD_OUT="$(ldd "$BUSYBOX" 2>&1 || true)"
case "$LDD_OUT" in
*"not a dynamic executable"* | *"statically linked"*) ;;
*) die "busybox at $BUSYBOX is dynamically linked ($LDD_OUT); install busybox-static" ;;
esac

WORK="$(mktemp -d "${RUNNER_TEMP:-/tmp}/w737-a16-initrd.XXXXXX")"
trap 'rm -rf -- "$WORK"' EXIT

ROOT="$WORK/root"
mkdir -p \
	"$ROOT/bin" \
	"$ROOT/sbin" \
	"$ROOT/etc" \
	"$ROOT/first_stage_ramdisk" \
	"$ROOT/lib/firmware" \
	"$ROOT/proc" \
	"$ROOT/sys" \
	"$ROOT/dev" \
	"$ROOT/mnt/store" \
	"$ROOT/sysroot" \
	"$ROOT/run" \
	"$ROOT/tmp"

install -m 0755 "$BUSYBOX" "$ROOT/bin/busybox"
for app in \
	sh ash awk basename blkid cat chmod chown cp cut dd dmesg echo find grep head \
	ln ls mkdir mknod modprobe insmod rmmod mount umount mv poweroff printf \
	readlink reboot rm rmdir sed seq sleep sort stat switch_root sync tail tar \
	test tr uname wc xargs; do
	ln -sf busybox "$ROOT/bin/$app"
done
for opt_app in hexdump od; do
	if "$BUSYBOX" --list 2>/dev/null | grep -qx "$opt_app"; then
		ln -sf busybox "$ROOT/bin/$opt_app"
	fi
done
ln -sf ../bin/busybox "$ROOT/sbin/modprobe"
ln -sf ../bin/busybox "$ROOT/sbin/switch_root"

install -m 0755 "$RAMDISK_SRC/init" "$ROOT/init"
if [ -n "${W737_SPLASH:-}" ]; then
	[ -f "$W737_SPLASH" ] || die "missing $W737_SPLASH"
	install -m 0755 "$W737_SPLASH" "$ROOT/bin/w737-splash"
fi
install -m 0644 "$RAMDISK_SRC/first_stage_ramdisk/fstab.w737" "$ROOT/first_stage_ramdisk/fstab.w737"
install -m 0644 "$RAMDISK_SRC/etc/w737-modules.load" "$ROOT/etc/w737-modules.load"

# Extract Phase 1 Linux 6.12.107 modules into /lib/modules/<krel>
tar --zstd -xf "$MODS_ZST" -C "$ROOT"

# cfg80211 asks for regulatory.db once, when it is loaded, and that happens in this initramfs. Open data (ISC),
# signed; the kernel checks the signature. Without it only 2.4 GHz and passive 5 GHz work.
if [ -n "$REGDB_TAR" ]; then
	[ -f "$REGDB_TAR" ] || die "missing $REGDB_TAR"
	# Not in lib/firmware: /init mounts the firmware folder of W737_A16 over that before the modules are loaded
	mkdir -p "$ROOT/lib/w737-firmware"
	tar -xJf "$REGDB_TAR" -C "$ROOT/lib/w737-firmware" --strip-components=1 --no-same-owner --wildcards \
		'*/regulatory.db' '*/regulatory.db.p7s'
	chmod 0644 "$ROOT/lib/w737-firmware/regulatory.db" "$ROOT/lib/w737-firmware/regulatory.db.p7s"
fi

# Ensure depmod metadata is present for busybox modprobe
KREL="$(find "$ROOT/lib/modules" -maxdepth 1 -mindepth 1 -type d -printf '%f\n' | sort -V | tail -n 1)"
[ -n "$KREL" ] || die "no modules directory found inside $MODS_ZST"
if command -v depmod >/dev/null 2>&1; then
	depmod -b "$ROOT" "$KREL"
fi

# init only logs a warning for a missing module, so catch a typo or an unpackaged driver here
if command -v modinfo >/dev/null 2>&1; then
	MISSING=""
	while IFS= read -r mod; do
		case "$mod" in '' | \#*) continue ;; esac
		modinfo -b "$ROOT" -k "$KREL" "$mod" >/dev/null 2>&1 || MISSING="$MISSING $mod"
	done <"$RAMDISK_SRC/etc/w737-modules.load"
	[ -z "$MISSING" ] || die "w737-modules.load lists modules not in $KREL:$MISSING"
	printf 'w737-modules.load: every listed module exists in %s\n' "$KREL"
fi

# Verify zero proprietary firmware blobs crept in
BAD="$(find "$ROOT" -type f \( -name '*.mbn' -o -name '*.mdt' -o -name 'ipa_fws.elf' -o -name 'msadp' \) 2>/dev/null || true)"
[ -z "$BAD" ] || die "proprietary blob found in initramfs: $BAD"

mkdir -p "$(dirname -- "$OUT_IMG")"
(
	cd "$ROOT"
	find . -print0 | LC_ALL=C sort -z | cpio --null -o -H newc --owner=0:0 2>/dev/null
) | gzip -9n >"$OUT_IMG"

ls -lh "$OUT_IMG"
# Recorded in the CI log so a downloaded copy can be checked before flashing
(cd "$(dirname -- "$OUT_IMG")" && sha256sum "$(basename -- "$OUT_IMG")" | tee SHA256SUMS.initramfs)
printf 'build-android-initramfs: OK (%s, krel=%s)\n' "$OUT_IMG" "$KREL"
