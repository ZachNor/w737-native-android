#!/usr/bin/env bash
# qemu-smoke-test.sh - Boot W737 Linux 6.12.107 + Android 16 First-Stage Initramfs
# + 4Kn vendor.img + system.img inside native QEMU ARM64 (virt, 4096B logical/physical sectors).
#
# Usage: bash tools/phase2a/qemu-smoke-test.sh <IMAGE_EFI> <INITRAMFS_GZ> <VENDOR_IMG_ZST> [OUT_DIR]

set -euo pipefail
export LC_ALL=C

SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)"
REPO_ROOT="$(cd -- "$SCRIPT_DIR/../.." && pwd -P)"

IMAGE_EFI="${1:-}"
INITRAMFS="${2:-}"
VENDOR_ZST="${3:-}"
OUT_DIR="${4:-$REPO_ROOT/out/qemu-smoke}"
GSI_IMG="${W737_GSI_IMG:-}"

die() {
	printf 'qemu-smoke-test: ERROR: %s\n' "$*" >&2
	exit 1
}

if [ -z "$IMAGE_EFI" ] || [ ! -f "$IMAGE_EFI" ] || [ -z "$INITRAMFS" ] || [ ! -f "$INITRAMFS" ] || [ -z "$VENDOR_ZST" ] || [ ! -f "$VENDOR_ZST" ]; then
	die "usage: $0 <IMAGE_EFI> <INITRAMFS_GZ> <VENDOR_IMG_ZST> [OUT_DIR]"
fi

mkdir -p "$OUT_DIR"
WORK="$(mktemp -d "${RUNNER_TEMP:-/tmp}/w737-qemu-smoke.XXXXXX")"
trap 'rm -rf -- "$WORK"' EXIT

printf '=== [1/4] Verifying PE64 header on %s ===\n' "$IMAGE_EFI"
python3 "$REPO_ROOT/tools/pe/w737-pe-patch.py" check "$IMAGE_EFI"

printf '=== [2/4] Preparing 4Kn W737_A16 virtual disk (vendor.img + system.img + userdata.img) ===\n'
STORE_ROOT="$WORK/store"
mkdir -p "$STORE_ROOT/android"

zstd -d -f "$VENDOR_ZST" -o "$STORE_ROOT/android/vendor.img"

if [ -n "$GSI_IMG" ] && [ -f "$GSI_IMG" ]; then
	cp -f "$GSI_IMG" "$STORE_ROOT/android/system.img"
else
	# Build a lightweight 4Kn system-as-root smoke image containing Android init layout
	SYS_STAGE="$WORK/sys-stage"
	mkdir -p "$SYS_STAGE/system/bin" "$SYS_STAGE/vendor" "$SYS_STAGE/data" "$SYS_STAGE/dev" "$SYS_STAGE/proc" "$SYS_STAGE/sys" "$SYS_STAGE/mnt" "$SYS_STAGE/metadata" "$SYS_STAGE/cache" "$SYS_STAGE/debug_ramdisk" "$SYS_STAGE/second_stage_resources"
	cat <<'STUBINIT' >"$SYS_STAGE/system/bin/init"
#!/system/bin/sh
exit 0
STUBINIT
	chmod 0755 "$SYS_STAGE/system/bin/init"
	ln -sf /system/bin/init "$SYS_STAGE/init"
	mke2fs -t ext4 -b 4096 -L system -O ^has_journal -d "$SYS_STAGE" "$STORE_ROOT/android/system.img" 16M
fi

# Empty 4Kn userdata.img
mke2fs -t ext4 -b 4096 -L userdata -O ^has_journal "$STORE_ROOT/android/userdata.img" 16M

# Build 4Kn W737_A16 ext4 store image (sized dynamically from vendor.img, 4096B blocks)
VENDOR_MB="$(( ( $(stat -c '%s' "$STORE_ROOT/android/vendor.img") + 1048575 ) / 1048576 ))"
SYS_MB="$(( ( $(stat -c '%s' "$STORE_ROOT/android/system.img") + 1048575 ) / 1048576 ))"
DISK_IMG_MB="$(( VENDOR_MB + SYS_MB + 96 ))"
if [ "$DISK_IMG_MB" -lt 256 ]; then
	DISK_IMG_MB=256
fi
DISK_IMG="$WORK/w737-4kn-disk.img"
mke2fs -t ext4 -b 4096 -L W737_A16 -O ^has_journal -d "$STORE_ROOT" "$DISK_IMG" "${DISK_IMG_MB}M"

printf '=== [3/4] Booting QEMU ARM64 (virt, 4Kn virtio-blk, 2 GiB RAM) ===\n'
SERIAL_LOG="$OUT_DIR/qemu-serial.log"
rm -f "$SERIAL_LOG"

set +e
timeout --foreground 120 qemu-system-aarch64 \
	-machine virt \
	-cpu max \
	-smp 2 \
	-m 2048 \
	-nic none \
	-nographic \
	-no-reboot \
	-kernel "$IMAGE_EFI" \
	-initrd "$INITRAMFS" \
	-append "console=ttyAMA0 earlycon=pl011,0x09000000 rw rootwait efi=noruntime lsm=landlock,lockdown,yama,loadpin,safesetid,ipe,bpf,selinux w737.smoke=1 w737.store=LABEL=W737_A16 panic=1" \
	-drive "file=$DISK_IMG,format=raw,if=none,id=d0" \
	-device "virtio-blk-pci,drive=d0,logical_block_size=4096,physical_block_size=4096" \
	>"$SERIAL_LOG" 2>&1
QEMU_RC=$?
set -e

printf '=== [4/4] Inspecting QEMU serial console output (exit=%d) ===\n' "$QEMU_RC"
tail -n 80 "$SERIAL_LOG"

if grep -q "Kernel panic" "$SERIAL_LOG"; then
	die "Kernel panic detected in QEMU ARM64 smoke-test!"
fi
if ! grep -q "W737_QEMU_SMOKE_RESULT=PASS" "$SERIAL_LOG"; then
	die "W737_QEMU_SMOKE_RESULT=PASS not found in QEMU serial log!"
fi

printf 'qemu-smoke-test: PASS (4Kn disk, Binder/PSI/ZRAM/dma_heap, vendor.img & ELFs verified inside QEMU ARM64)\n'
