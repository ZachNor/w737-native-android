#!/usr/bin/env bash
# build-smoke-initramfs.sh - Build thin, blob-free Phase 1 smoke-test initramfs.
#
# Usage: bash tools/kernel/build-smoke-initramfs.sh <MOD_STAGING_DIR> <KREL> <OUT_CPIO_GZ>

set -euo pipefail
export LC_ALL=C

SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)"
REPO_ROOT="$(cd -- "$SCRIPT_DIR/../.." && pwd -P)"

MOD_STAGE="${1:-}"
KREL="${2:-}"
OUT_IMG="${3:-}"

die() {
	printf 'build-smoke-initramfs: ERROR: %s\n' "$*" >&2
	exit 1
}

if [ -z "$MOD_STAGE" ] || [ ! -d "$MOD_STAGE/lib/modules/$KREL" ]; then
	die "usage: $0 <MOD_STAGING_DIR> <KREL> <OUT_CPIO_GZ>"
fi
[ -n "$OUT_IMG" ] || die "missing OUT_CPIO_GZ"

BUSYBOX="$(command -v busybox || true)"
if [ -z "$BUSYBOX" ] || [ ! -x "$BUSYBOX" ]; then
	die "busybox-static not installed"
fi
if readelf -l "$BUSYBOX" 2>/dev/null | grep -q 'INTERP' ||
	readelf -d "$BUSYBOX" 2>/dev/null | grep -q '(NEEDED)'; then
	die "busybox at $BUSYBOX is dynamically linked; install busybox-static"
fi

STAGE="$(mktemp -d)"
trap 'rm -rf -- "$STAGE"' EXIT

mkdir -p "$STAGE"/{bin,sbin,dev,proc,sys,mnt/efi,tmp,run/binderfs,etc,lib/modules}
install -m 0755 "$BUSYBOX" "$STAGE/bin/busybox"
for cmd in sh mount umount mkdir cp mv rm ls cat grep sed awk tr sync sleep date dmesg uname tee test echo printf reboot poweroff modprobe insmod lsmod head tail wc find; do
	ln -s busybox "$STAGE/bin/$cmd"
done
ln -s ../bin/busybox "$STAGE/sbin/modprobe"
ln -s ../bin/busybox "$STAGE/sbin/insmod"
ln -s ../bin/busybox "$STAGE/sbin/reboot"

install -m 0755 "$REPO_ROOT/initramfs/init" "$STAGE/init"
install -m 0755 "$REPO_ROOT/initramfs/w737-smoke" "$STAGE/bin/w737-smoke"

# Include only small open-source board utility modules (zero firmware blobs).
mkdir -p "$STAGE/lib/modules/$KREL"
for meta in modules.order modules.builtin modules.builtin.modinfo modules.dep modules.dep.bin modules.alias modules.alias.bin modules.symbols modules.symbols.bin; do
	if [ -f "$MOD_STAGE/lib/modules/$KREL/$meta" ]; then
		cp -a "$MOD_STAGE/lib/modules/$KREL/$meta" "$STAGE/lib/modules/$KREL/"
	fi
done

for mod in gb2_usbc.ko gb2-charger.ko sbs-battery.ko phy-qcom-qmp-combo.ko; do
	found="$(find "$MOD_STAGE/lib/modules/$KREL" -name "$mod" | head -n 1 || true)"
	if [ -n "$found" ]; then
		rel="${found#"$MOD_STAGE/"}"
		mkdir -p "$STAGE/$(dirname -- "$rel")"
		cp -a "$found" "$STAGE/$rel"
	fi
done

mkdir -p "$(dirname -- "$OUT_IMG")"
(
	cd "$STAGE"
	find . -print0 | LC_ALL=C sort -z | cpio --null -o -H newc --owner=0:0 2>/dev/null | gzip -9 >"$OUT_IMG"
)

printf 'build-smoke-initramfs: OK -> %s (%s bytes)\n' "$OUT_IMG" "$(wc -c <"$OUT_IMG")"
