#!/usr/bin/env bash
# extract-w737-blobs.sh - On-device read-only proprietary firmware & sensor registry extractor
# for Samsung Galaxy Book2 (SM-W737PZ).
#
# SAFETY INVARIANTS:
#   - Runs ONLY on the tablet during installation (never in CI; zero blobs in Git).
#   - Mounts Windows 11 C: (HCTL 0:0:0:0 part 3, unencrypted NTFS) STRICTLY READ-ONLY (-o ro).
#   - Reads msadp (262,144 B) from HCTL 0:0:0:4 PARTLABEL=MSADP STRICTLY READ-ONLY.
#   - Verifies EVERY extracted firmware file against the pinned SHA-256 hashes
#     recorded in docs/PHASE05_LIVE_REPORT.md.
#
# Usage: sudo bash extract-w737-blobs.sh <ANDROID_STORE_DIR> [HARVEST_TARBALL]

set -euo pipefail
export LC_ALL=C

OUT_BASE="${1:-/mnt/w737-a16/android}"
HARVEST_TAR="${2:-}"
WIN_DEV="${W737_WIN_DEV:-}"
MSADP_DEV="${W737_MSADP_DEV:-}"
LEGACY_ROOT="${W737_LEGACY_ROOT:-/}"

die() {
	printf 'extract-w737-blobs: ERROR: %s\n' "$*" >&2
	exit 1
}

find_lun_disk() {
	local target_hctl="$1"
	local d
	for d in /sys/block/sd*; do
		[ -e "$d/device" ] || continue
		if [ "$(basename "$(readlink -f "$d/device")")" = "$target_hctl" ]; then
			printf '/dev/%s\n' "$(basename "$d")"
			return 0
		fi
	done
	return 1
}

parent_hctl_of_part() {
	local part_dev="$1"
	local base="${part_dev#/dev/}"
	local pkname
	[ -r "/sys/class/block/$base/partition" ] || return 1
	pkname="$(basename "$(readlink -f "/sys/class/block/$base/..")")"
	basename "$(readlink -f "/sys/block/$pkname/device")"
}

resolve_win_dev() {
	if [ -n "$WIN_DEV" ]; then
		WIN_DEV="$(readlink -f "$WIN_DEV")"
	else
		local lun0
		lun0="$(find_lun_disk "0:0:0:0" || true)"
		[ -n "$lun0" ] || die "cannot locate UFS LUN 0 (SCSI HCTL 0:0:0:0)"
		WIN_DEV="${lun0}3"
	fi
	[ -b "$WIN_DEV" ] || die "Windows partition not found: $WIN_DEV"
	local base hctl partn fstype
	base="${WIN_DEV#/dev/}"
	partn="$(cat "/sys/class/block/$base/partition" 2>/dev/null || true)"
	hctl="$(parent_hctl_of_part "$WIN_DEV" || true)"
	fstype="$(blkid -s TYPE -o value "$WIN_DEV" 2>/dev/null || true)"
	[ "$hctl" = "0:0:0:0" ] || die "SAFETY ABORT: Windows partition $WIN_DEV has HCTL '$hctl' (expected 0:0:0:0)"
	[ "$partn" = "3" ] || die "SAFETY ABORT: Windows partition $WIN_DEV is partition '$partn' (expected 3)"
	[ "$fstype" = "ntfs" ] || die "SAFETY ABORT: Windows partition $WIN_DEV filesystem is '$fstype' (expected ntfs)"
}

resolve_msadp_dev() {
	if [ -n "$MSADP_DEV" ]; then
		MSADP_DEV="$(readlink -f "$MSADP_DEV")"
	else
		local lun4 lun4_base uev pname pbase plbl
		lun4="$(find_lun_disk "0:0:0:4" || true)"
		[ -n "$lun4" ] || die "cannot locate UFS LUN 4 (SCSI HCTL 0:0:0:4)"
		lun4_base="${lun4#/dev/}"
		for uev in "/sys/block/$lun4_base/$lun4_base"*/uevent; do
			[ -r "$uev" ] || continue
			pname="$(sed -n 's/^PARTNAME=//p' "$uev" | head -n 1 | tr '[:upper:]' '[:lower:]')"
			pbase="$(basename "${uev%/uevent}")"
			if [ "$pname" = "msadp" ]; then
				MSADP_DEV="/dev/$pbase"
				break
			fi
			plbl="$(blkid -s PARTLABEL -o value "/dev/$pbase" 2>/dev/null | tr '[:upper:]' '[:lower:]' || true)"
			if [ "$plbl" = "msadp" ]; then
				MSADP_DEV="/dev/$pbase"
				break
			fi
		done
	fi
	[ -n "$MSADP_DEV" ] || die "cannot locate MSADP partition on UFS LUN 4 (HCTL 0:0:0:4)"
	[ -b "$MSADP_DEV" ] || die "MSADP partition is not a block device: $MSADP_DEV"
	local hctl
	hctl="$(parent_hctl_of_part "$MSADP_DEV" || true)"
	[ "$hctl" = "0:0:0:4" ] || die "SAFETY ABORT: MSADP partition $MSADP_DEV has HCTL '$hctl' (expected 0:0:0:4)"
}

[ "$(id -u)" -eq 0 ] || die "must run as root on the Galaxy Book2 tablet"
resolve_win_dev
resolve_msadp_dev

FW_ROOT="$OUT_BASE/firmware"
W737_FW="$FW_ROOT/qcom/sdm850/samsung/w737"
PERSIST_ROOT="$OUT_BASE/persist"
SENSORS_CFG_OUT="$PERSIST_ROOT/sensors/config"
SENSORS_REG_OUT="$PERSIST_ROOT/sensors/registry"
SOCINFO_OUT="$PERSIST_ROOT/socinfo"
SLPI_BIN_OUT="$PERSIST_ROOT/slpi-bin"

mkdir -p "$W737_FW" "$SENSORS_CFG_OUT" "$SENSORS_REG_OUT" "$SOCINFO_OUT" "$SLPI_BIN_OUT"

WIN_MNT="$(mktemp -d /tmp/w737-win-ro.XXXXXX)"
cleanup() {
	set +e
	if mountpoint -q "$WIN_MNT" 2>/dev/null; then
		umount "$WIN_MNT" 2>/dev/null || true
	fi
	rmdir "$WIN_MNT" 2>/dev/null || true
}
trap cleanup EXIT

printf '=== [1/4] Mounting Windows 11 (%s) STRICTLY READ-ONLY ===\n' "$WIN_DEV"
if ! mount -t ntfs3 -o ro "$WIN_DEV" "$WIN_MNT" 2>/dev/null; then
	mount -t ntfs-3g -o ro "$WIN_DEV" "$WIN_MNT" || die "failed to mount $WIN_DEV read-only"
fi

# Double-check mount is strictly read-only
MOUNT_OPTS="$(findmnt -no OPTIONS "$WIN_MNT" 2>/dev/null || true)"
case ",$MOUNT_OPTS," in
*,ro,*) ;;
*) die "SAFETY ABORT: $WIN_MNT is not mounted read-only ($MOUNT_OPTS)" ;;
esac

DRIVER_REPO="$WIN_MNT/Windows/System32/DriverStore/FileRepository"
[ -d "$DRIVER_REPO" ] || die "Windows DriverStore not found at $DRIVER_REPO"

printf '=== [2/4] Extracting 11 DriverStore blobs + LUN 4 MSADP (%s) & verifying SHA-256 ===\n' "$MSADP_DEV"
declare -A EXPECTED_SHA=(
	["ipa_fws.elf"]="c3ebf4d6191a09d661ad3ea7c0dde823f13765c93d9d22f5d6d56f1ef670a39a"
	["qcadsp850.mbn"]="852a27951da525bb5988551bdcb35558750f3ef3d251d217b3a8d336d58a8254"
	["qccdsp850.mbn"]="11d49daaa8cc0fe5d699185ce38a656766d0e912cbc68faa8ebb605bb7d53dee"
	["qcdsp1v2850.mbn"]="99ba0b0f316f34f73150aaebbb69ce0290b5793a08fac70bad6efbfcee8f3868"
	["qcdsp2850.mbn"]="1a65922a767e5a926ab32d46b4de3fbe2ff6d1d35aa9b7f93fbc2706ca96f17c"
	["qcdsp2850_nm.mbn"]="2df9dc434793911d18fd1f57363951af08822ed151305cdbfb527ceec69cecf6"
	["qcdxkmsuc850.mbn"]="5d582357d74522ea64c73ff6e2c42287661f344a679bb62ae0217f3dd9ca8dd5"
	["qcslpi850.mbn"]="95c9358b158b9aba7226842c83e52274ca1eea75c685ae16cb601f2f7a27ddcf"
	["qcvss850.mbn"]="1e36a269697c9ce5115f1d78935b9433d2883ef05cd47181067f01fa9fe7964a"
	["qcwdsp850.mbn"]="558967beaa18ef247508fb883aaa4baefc54fbdb40b05c64161f42f589c770c5"
	["wlanmdsp.mbn"]="abfd2007ba77823ea2c923b70114f43f3ba7cf6715fe9aed045fb95b1784241d"
)
MSADP_SHA="8a39d2abd3999ab73c34db2476849cddf303ce389b35826850f9a700589b4a90"

for fname in "${!EXPECTED_SHA[@]}"; do
	src="$(find "$DRIVER_REPO" -type f -iname "$fname" 2>/dev/null | sort | tail -n 1 || true)"
	[ -n "$src" ] || die "missing Windows DriverStore blob: $fname"
	install -m 0644 "$src" "$W737_FW/$fname"
	got="$(sha256sum "$W737_FW/$fname" | awk '{print $1}')"
	want="${EXPECTED_SHA[$fname]}"
	if [ "$got" != "$want" ]; then
		die "SHA-256 mismatch for $fname (expected $want, got $got)"
	fi
	printf '  [OK] %-18s %s\n' "$fname" "$got"
done

# Extract msadp (262,144 bytes) read-only from HCTL 0:0:0:4 PARTLABEL=MSADP
dd if="$MSADP_DEV" of="$W737_FW/msadp" bs=4096 count=64 status=none
got_msadp="$(sha256sum "$W737_FW/msadp" | awk '{print $1}')"
if [ "$got_msadp" != "$MSADP_SHA" ]; then
	die "SHA-256 mismatch for msadp from $MSADP_DEV (expected $MSADP_SHA, got $got_msadp)"
fi
chmod 0644 "$W737_FW/msadp"
ln -sf msadp "$W737_FW/msadp.mdt"
ln -sf qcdxkmsuc850.mbn "$W737_FW/a630_zap.mbn"
mkdir -p "$FW_ROOT/qcom/sdm845"
ln -sf ../sdm850/samsung/w737/qcdxkmsuc850.mbn "$FW_ROOT/qcom/sdm845/a630_zap.mbn"
printf '  [OK] %-18s %s (from %s)\n' "msadp" "$got_msadp" "$MSADP_DEV"

# Also copy linux-firmware open/redistributable Wi-Fi/BT/GPU files from host Debian if present
printf '=== [3/4] Copying companion linux-firmware (qca/ath10k/qcom) & SLPI sensor registry ===\n'
for rel in qca ath10k/WCN3990 qcom/a630_sqe.fw qcom/a630_gmu.bin; do
	if [ -e "${LEGACY_ROOT%/}/lib/firmware/$rel" ]; then
		mkdir -p "$FW_ROOT/$(dirname -- "$rel")"
		cp -a "${LEGACY_ROOT%/}/lib/firmware/$rel" "$FW_ROOT/$(dirname -- "$rel")/"
		printf '  [OK] Copied /lib/firmware/%s\n' "$rel"
	fi
done

if [ -n "$HARVEST_TAR" ] && [ -f "$HARVEST_TAR" ]; then
	TMP_H="$(mktemp -d /tmp/w737-harvest-ex.XXXXXX)"
	tar -xzf "$HARVEST_TAR" -C "$TMP_H" usr/share/qcom usr/lib/gb2-hw/sensors 2>/dev/null || true
	[ -d "$TMP_H/usr/share/qcom/sensors/config" ] && cp -a "$TMP_H/usr/share/qcom/sensors/config/." "$SENSORS_CFG_OUT/"
	[ -d "$TMP_H/usr/share/qcom/sensors/persist/registry" ] && cp -a "$TMP_H/usr/share/qcom/sensors/persist/registry/." "$SENSORS_REG_OUT/"
	[ -d "$TMP_H/usr/share/qcom/socinfo" ] && cp -a "$TMP_H/usr/share/qcom/socinfo/." "$SOCINFO_OUT/"
	[ -d "$TMP_H/usr/lib/gb2-hw/sensors" ] && cp -a "$TMP_H/usr/lib/gb2-hw/sensors/." "$SLPI_BIN_OUT/"
	rm -rf "$TMP_H"
	printf '  [OK] Staged SLPI sensor registry + hexagonrpcd from harvest tarball\n'
elif [ -d "${LEGACY_ROOT%/}/usr/share/qcom/sensors" ]; then
	[ -d "${LEGACY_ROOT%/}/usr/share/qcom/sensors/config" ] && cp -a "${LEGACY_ROOT%/}/usr/share/qcom/sensors/config/." "$SENSORS_CFG_OUT/"
	[ -d "${LEGACY_ROOT%/}/usr/share/qcom/sensors/persist/registry" ] && cp -a "${LEGACY_ROOT%/}/usr/share/qcom/sensors/persist/registry/." "$SENSORS_REG_OUT/"
	[ -d "${LEGACY_ROOT%/}/usr/share/qcom/socinfo" ] && cp -a "${LEGACY_ROOT%/}/usr/share/qcom/socinfo/." "$SOCINFO_OUT/"
	[ -d "${LEGACY_ROOT%/}/usr/lib/gb2-hw/sensors" ] && cp -a "${LEGACY_ROOT%/}/usr/lib/gb2-hw/sensors/." "$SLPI_BIN_OUT/"
	printf '  [OK] Staged SLPI sensor registry + hexagonrpcd from %s/usr/share/qcom\n' "${LEGACY_ROOT%/}"
else
	printf '  [WARN] SLPI sensor registry not found; pass harvest tarball as arg 2 if running from USB\n' >&2
fi

printf '=== [4/4] Writing verified manifest & unmounting Windows read-only ===\n'
(
	cd "$W737_FW"
	sha256sum ./*.mbn ipa_fws.elf msadp >"$OUT_BASE/firmware.sha256"
)
sync
printf 'extract-w737-blobs: OK (%s)\n' "$OUT_BASE"
