#!/usr/bin/env bash
# qemu-smoke-test.sh - Boot W737 Linux 6.12.107 + Android 16 First-Stage Initramfs
# + 4Kn vendor.img + system.img inside native QEMU ARM64 (virt, 4096B logical/physical sectors).
#
# Two boots of the same disk:
#   1. w737.smoke=1: the initramfs checks the images and the tmpfs /dev, then powers off.
#   2. w737.smoke=handoff: the initramfs does its real switch_root, and a busybox script in
#      place of Android init checks /dev from the other side. Skipped with W737_GSI_IMG, whose
#      system.img has no such script. The real ueventd is not covered by either boot.
#      The script also runs w737-gralloc-test (from the directory of VENDOR_IMG_ZST): the gralloc
#      sources of vendor.img, linked statically, on the real DMA-BUF heap. The packaged allocator
#      and mapper themselves need the Android linker and are not run.
#
# EXPECTED_VENDOR_IMG_SHA256 must be the SHA-256 of the uncompressed vendor.img, as reported by the
# build. Nothing boots if it differs. A passed test writes OUT_DIR/qemu-result.json.
#
# Usage: EXPECTED_VENDOR_IMG_SHA256=<sha256> [VENDOR_ARTIFACT_ID=<id>] \
#        bash tools/phase2a/qemu-smoke-test.sh <IMAGE_EFI> <INITRAMFS_GZ> <VENDOR_IMG_ZST> [OUT_DIR]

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

EXPECTED_VENDOR_IMG_SHA256="${EXPECTED_VENDOR_IMG_SHA256:-}"
[[ "$EXPECTED_VENDOR_IMG_SHA256" =~ ^[0-9a-f]{64}$ ]] || die "EXPECTED_VENDOR_IMG_SHA256 is not set"
VENDOR_ARTIFACT_ID="${VENDOR_ARTIFACT_ID:-none}"

GRALLOC_TEST="$(dirname -- "$VENDOR_ZST")/w737-gralloc-test"
[ -f "$GRALLOC_TEST" ] || die "missing $GRALLOC_TEST"
GRALLOC_ITERATIONS=1000

mkdir -p "$OUT_DIR"
rm -f "$OUT_DIR/qemu-result.json"
WORK="$(mktemp -d "${RUNNER_TEMP:-/tmp}/w737-qemu-smoke.XXXXXX")"
trap 'rm -rf -- "$WORK"' EXIT

printf '=== [1/4] Verifying PE64 header on %s ===\n' "$IMAGE_EFI"
python3 "$REPO_ROOT/tools/pe/w737-pe-patch.py" check "$IMAGE_EFI"

printf '=== [2/4] Preparing 4Kn W737_A16 virtual disk (vendor.img + system.img + userdata.img) ===\n'
STORE_ROOT="$WORK/store"
mkdir -p "$STORE_ROOT/android"

zstd -d -f "$VENDOR_ZST" -o "$STORE_ROOT/android/vendor.img"
TESTED_SHA256="$(sha256sum "$STORE_ROOT/android/vendor.img" | cut -d' ' -f1)"
printf 'vendor.img SHA-256: %s\n' "$TESTED_SHA256"
[ "$TESTED_SHA256" = "$EXPECTED_VENDOR_IMG_SHA256" ] || die "vendor.img is not the built one (expected $EXPECTED_VENDOR_IMG_SHA256)"

if [ -n "$GSI_IMG" ] && [ -f "$GSI_IMG" ]; then
	cp -f "$GSI_IMG" "$STORE_ROOT/android/system.img"
else
	# Build a lightweight 4Kn system-as-root smoke image containing Android init layout
	SYS_STAGE="$WORK/sys-stage"
	mkdir -p "$SYS_STAGE/system/bin" "$SYS_STAGE/vendor" "$SYS_STAGE/data" "$SYS_STAGE/dev" "$SYS_STAGE/proc" "$SYS_STAGE/sys" "$SYS_STAGE/mnt" "$SYS_STAGE/metadata" "$SYS_STAGE/cache" "$SYS_STAGE/debug_ramdisk" "$SYS_STAGE/second_stage_resources"
	# Take busybox from the initramfs under test, not from the host: it is known to run in this guest
	mkdir -p "$WORK/initrd"
	gzip -dc "$INITRAMFS" >"$WORK/initrd.cpio"
	(cd "$WORK/initrd" && cpio -idm --quiet --no-absolute-filenames 'bin/busybox' './bin/busybox' <"$WORK/initrd.cpio")
	BUSYBOX="$WORK/initrd/bin/busybox"
	[ -s "$BUSYBOX" ] || die "no bin/busybox in $INITRAMFS"
	if command -v file >/dev/null 2>&1; then
		BB_TYPE="$(file -b "$BUSYBOX")"
		printf 'busybox from the initramfs: %s\n' "$BB_TYPE"
		case "$BB_TYPE" in
		*"ARM aarch64"*"statically linked"* | *"ARM aarch64"*"static-pie linked"*) ;;
		*) die "busybox in the initramfs is not a static ARM64 binary" ;;
		esac
	else
		printf 'busybox from the initramfs: type not checked (no file command)\n'
	fi
	install -m 0755 "$BUSYBOX" "$SYS_STAGE/system/bin/busybox"
	install -m 0755 "$GRALLOC_TEST" "$SYS_STAGE/system/bin/w737-gralloc-test"
	printf '%s\n' "$GRALLOC_ITERATIONS" >"$SYS_STAGE/system/gralloc-iterations"
	cat <<'STUBINIT' >"$SYS_STAGE/system/bin/init"
#!/system/bin/busybox sh
# Stands in for Android init as PID 1 after the real switch_root. Must not exit (kernel panic).
BB=/system/bin/busybox
FAIL=0

# Both the console and /dev/kmsg: kernel messages can split a console line
say() {
	echo "[W737-HANDOFF] $*"
	echo "[W737-HANDOFF] $*" >/dev/kmsg
}

# check <description> <command...>
check() {
	desc="$1"
	shift
	if "$@"; then
		say "[PASS] $desc"
	else
		say "[FAIL] $desc"
		FAIL=$((FAIL + 1))
	fi
}

# Before the first say: a missing node would become a regular file when written to
NODES_BAD=""
while read -r name want; do
	got="$($BB stat -c '%F %a %u:%g %t:%T' "/dev/$name")"
	[ "$got" = "$want" ] || NODES_BAD="$NODES_BAD [$name: want '$want', got '$got']"
done <<'NODES'
null character special file 666 0:0 1:3
zero character special file 666 0:0 1:5
random character special file 666 0:0 1:8
urandom character special file 666 0:0 1:9
ptmx character special file 666 0:0 5:2
kmsg character special file 600 0:0 1:b
socket directory 755 0:0 0:0
dm-user directory 755 0:0 0:0
NODES
ENTRIES="$(cd /dev && echo *)"

say "PID $$, args: $*"
check "started as PID 1 with selinux_setup and INIT_STARTED_AT" [ "$$ $1 ${INIT_STARTED_AT:+set}" = "1 selinux_setup set" ]
check "node types, modes and device numbers in /dev:${NODES_BAD:- all as expected}" [ -z "$NODES_BAD" ]
check "/dev holds only the first-stage entries ($ENTRIES)" [ "$ENTRIES" = "dm-user kmsg null ptmx pts random socket urandom zero" ]

DEV_FS="$($BB awk '$2 == "/dev" { print $3 }' /proc/mounts)"
DEV_OPTS="$($BB awk '$2 == "/dev" { print $4 }' /proc/mounts)"
PTS_FS="$($BB awk '$2 == "/dev/pts" { print $3 }' /proc/mounts)"
check "/dev is one mount of type tmpfs ($DEV_FS)" [ "$DEV_FS" = tmpfs ]
check "/dev/pts is one mount of type devpts ($PTS_FS)" [ "$PTS_FS" = devpts ]
case ",$DEV_OPTS," in
*,nodev,* | *,noexec,*) OPTS_OK=0 ;;
*,nosuid,*) OPTS_OK=1 ;;
*) OPTS_OK=0 ;;
esac
check "/dev is nosuid without nodev/noexec ($DEV_OPTS)" [ "$OPTS_OK" = 1 ]
check "no devtmpfs in /proc/mounts" [ "$($BB grep -c devtmpfs /proc/mounts)" = 0 ]

check "/dev/urandom readable" [ "$($BB head -c 4096 /dev/urandom | $BB wc -c)" = 4096 ]
check "/dev/zero readable" [ "$($BB head -c 4096 /dev/zero | $BB wc -c)" = 4096 ]
PTMX_OK=0
if (: <>/dev/ptmx); then PTMX_OK=1; fi
check "/dev/ptmx opens through /dev/pts" [ "$PTMX_OK" = 1 ]

ZID="$($BB cat /sys/class/zram-control/hot_add)"
check "hot-added zram$ZID exists in /sys" [ -n "$ZID" -a -d "/sys/block/zram$ZID" ]
check "the kernel created no /dev/zram$ZID" [ ! -e "/dev/zram$ZID" ]

# ueventd makes this node on a real system
IFS=: read -r HEAP_MAJOR HEAP_MINOR </sys/class/dma_heap/system/dev
$BB mkdir /dev/dma_heap
$BB mknod /dev/dma_heap/system c "$HEAP_MAJOR" "$HEAP_MINOR"
read -r ITERATIONS </system/gralloc-iterations
check "gralloc buffers on the DMA-BUF heap, $ITERATIONS round trips" /system/bin/w737-gralloc-test --dma-heap "$ITERATIONS"

# vendor.img and userdata.img are loop mounts made through the detached devtmpfs
check "/vendor still readable" $BB grep -q uhid /vendor/etc/ueventd.rc
echo handoff >/data/handoff-test
$BB sync
check "/data still writable" $BB grep -q handoff /data/handoff-test

if [ "$FAIL" -eq 0 ]; then
	say "W737_QEMU_HANDOFF_RESULT=PASS"
else
	say "W737_QEMU_HANDOFF_RESULT=FAIL (failures=$FAIL)"
fi
$BB sync
$BB poweroff -f
STUBINIT
	chmod 0755 "$SYS_STAGE/system/bin/init"
	ln -sf /system/bin/init "$SYS_STAGE/init"
	mke2fs -t ext4 -b 4096 -L system -O ^has_journal -d "$SYS_STAGE" "$STORE_ROOT/android/system.img" 24M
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

# run_qemu <w737.smoke value> <serial log>
run_qemu() {
	local rc=0
	rm -f "$2"
	# snapshot=on: each boot starts from the same unmodified disk
	timeout --foreground 240 qemu-system-aarch64 \
		-machine virt \
		-cpu max \
		-smp 2 \
		-m 2048 \
		-nic none \
		-nographic \
		-no-reboot \
		-kernel "$IMAGE_EFI" \
		-initrd "$INITRAMFS" \
		-append "console=ttyAMA0 earlycon=pl011,0x09000000 rw rootwait efi=noruntime lsm=landlock,lockdown,yama,loadpin,safesetid,ipe,bpf,selinux w737.smoke=$1 w737.store=LABEL=W737_A16 panic=1" \
		-drive "file=$DISK_IMG,format=raw,if=none,id=d0,snapshot=on" \
		-device "virtio-blk-pci,drive=d0,logical_block_size=4096,physical_block_size=4096" \
		>"$2" 2>&1 || rc=$?
	printf 'QEMU exit=%d, last lines of %s:\n' "$rc" "$2"
	tail -n 80 "$2"
	if grep -q "Kernel panic" "$2"; then
		die "Kernel panic detected in QEMU ARM64 (w737.smoke=$1)!"
	fi
}

printf '=== [3/4] Booting QEMU ARM64 (virt, 4Kn virtio-blk, 2 GiB RAM): image checks ===\n'
SERIAL_LOG="$OUT_DIR/qemu-serial.log"
run_qemu 1 "$SERIAL_LOG"
if ! grep -q "W737_QEMU_SMOKE_RESULT=PASS" "$SERIAL_LOG"; then
	die "W737_QEMU_SMOKE_RESULT=PASS not found in QEMU serial log!"
fi

if [ -n "$GSI_IMG" ] && [ -f "$GSI_IMG" ]; then
	printf '=== [4/4] SKIPPED: the handoff boot needs the stub system.img, not W737_GSI_IMG ===\n'
	HANDOFF="handoff NOT tested"
else
	printf '=== [4/4] Booting QEMU ARM64 again: real switch_root into the stub init ===\n'
	HANDOFF_LOG="$OUT_DIR/qemu-handoff-serial.log"
	run_qemu handoff "$HANDOFF_LOG"
	if grep -q "could not detach the initramfs devtmpfs" "$HANDOFF_LOG"; then
		die "The initramfs devtmpfs stayed mounted below the Android root!"
	fi
	if ! grep -q "W737_QEMU_HANDOFF_RESULT=PASS" "$HANDOFF_LOG"; then
		die "W737_QEMU_HANDOFF_RESULT=PASS not found in QEMU serial log!"
	fi
	if ! grep -q "W737_GRALLOC_TEST_RESULT=PASS heap=dma-buf iterations=$GRALLOC_ITERATIONS failures=0" "$HANDOFF_LOG"; then
		die "the gralloc test did not report its $GRALLOC_ITERATIONS round trips!"
	fi
	HANDOFF="tmpfs /dev after switch_root, $GRALLOC_ITERATIONS gralloc round trips"
fi

printf 'qemu-smoke-test: PASS (4Kn disk, Binder/PSI/ZRAM/dma_heap, vendor.img & ELFs verified inside QEMU ARM64; %s)\n' "$HANDOFF"

KERNEL_RELEASE="$(grep -a -o -m1 'Linux version [^ ]*' "$SERIAL_LOG" | cut -d' ' -f3)"
[[ "$KERNEL_RELEASE" =~ ^[A-Za-z0-9._+-]+$ ]] || die "no kernel release in $SERIAL_LOG"
printf '{"result": "PASS", "artifact_id": "%s", "tested_vendor_img_sha256": "%s", "kernel_release": "%s", "kernel_image_sha256": "%s", "initramfs_sha256": "%s", "handoff": "%s", "attempt": %d}\n' \
	"$VENDOR_ARTIFACT_ID" "$TESTED_SHA256" "$KERNEL_RELEASE" \
	"$(sha256sum "$IMAGE_EFI" | cut -d' ' -f1)" "$(sha256sum "$INITRAMFS" | cut -d' ' -f1)" \
	"$HANDOFF" "${GITHUB_RUN_ATTEMPT:-0}" >"$OUT_DIR/qemu-result.json"
cat "$OUT_DIR/qemu-result.json"
