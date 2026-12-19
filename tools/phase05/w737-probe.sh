#!/usr/bin/env bash
# w737-probe.sh - Phase 0.5 READ-ONLY hardware probe for Samsung Galaxy Book2 SM-W737PZ.
#
# Run on the tablet under the existing Debian v1 install:
#     sudo bash w737-probe.sh [-o OUTDIR] [--no-redact]
#
# Guarantees (see AGENTS.md section 4):
#   - never loads modules, mounts filesystems, writes sysfs/procfs/debugfs or touches block devices;
#   - every byte it writes goes below OUTDIR (refused if OUTDIR is on vfat/ESP, /boot, /sys, /proc, /dev, /run);
#   - each probe is time-limited, failures are recorded and never abort the run.
# Output: OUTDIR/{SUMMARY.txt,report.txt,...} and OUTDIR.tar.gz (MAC addresses / serials redacted by default).

# SC2016: single-quoted strings below are shell snippets executed by 'bash -c' on purpose.
# shellcheck disable=SC2016

set -uo pipefail
export LC_ALL=C
export PATH="/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin"

PROBE_VERSION="1"
OUT=""
REDACT=1
T=20 # per-probe timeout, seconds

usage() {
	sed -n '2,13p' "$0" | sed 's/^# \{0,1\}//'
	exit "${1:-0}"
}

die() {
	printf 'w737-probe: %s\n' "$*" >&2
	exit 1
}

while [ $# -gt 0 ]; do
	case "$1" in
	-o)
		[ $# -ge 2 ] || usage 2
		OUT="$2"
		shift 2
		;;
	--no-redact)
		REDACT=0
		shift
		;;
	-h | --help) usage 0 ;;
	*) usage 2 ;;
	esac
done

[ "$(uname -s)" = "Linux" ] || die "must run on Linux (the tablet's Debian v1)"
[ "$(id -u)" -eq 0 ] || die "run with sudo: several probes need root to read"
command -v timeout >/dev/null 2>&1 || die "coreutils 'timeout' missing"

TS="$(date -u +%Y%m%dT%H%M%SZ)"
[ -n "$OUT" ] || OUT="${PWD}/w737-probe-${TS}"

# ---------------------------------------------------------------- output guard
guard_out() {
	local parent fstype
	parent="$(dirname -- "$OUT")"
	[ -d "$parent" ] || die "parent directory does not exist: $parent"
	parent="$(cd -- "$parent" && pwd -P)"
	case "$parent/" in
	/sys/* | /proc/* | /dev/* | /run/* | /boot/*) die "refusing to write below $parent" ;;
	esac
	fstype="$(findmnt -n -o FSTYPE -T "$parent" 2>/dev/null || true)"
	case "$fstype" in
	vfat | msdos | fat | exfat | ntfs | ntfs3 | fuseblk)
		die "refusing to write to a $fstype filesystem ($parent): ESP/Windows partitions stay untouched"
		;;
	esac
	[ ! -e "$OUT" ] || die "output already exists: $OUT"
	OUT="$parent/$(basename -- "$OUT")"
}
guard_out
umask 077
mkdir -p -- "$OUT" || die "cannot create $OUT"

REPORT="$OUT/report.txt"
SUMMARY="$OUT/SUMMARY.txt"
: >"$REPORT"
: >"$SUMMARY"

# ---------------------------------------------------------------- helpers
have() { command -v "$1" >/dev/null 2>&1; }

section() { printf '\n\n########## %s ##########\n' "$1" >>"$REPORT"; }

# run LABEL CMD [ARGS...]  -> append command, output and exit code to report.txt
run() {
	local label="$1" rc
	shift
	printf '\n--- %s\n$ %s\n' "$label" "$*" >>"$REPORT"
	timeout "$T" "$@" >>"$REPORT" 2>&1
	rc=$?
	printf '[rc=%d]\n' "$rc" >>"$REPORT"
	return 0
}

# runsh LABEL 'shell pipeline'
runsh() {
	local label="$1" cmd="$2" rc
	printf '\n--- %s\n$ %s\n' "$label" "$cmd" >>"$REPORT"
	timeout "$T" bash -c "$cmd" >>"$REPORT" 2>&1
	rc=$?
	printf '[rc=%d]\n' "$rc" >>"$REPORT"
	return 0
}

# save FILE CMD [ARGS...]  -> output into its own file (large dumps)
save() {
	local file="$OUT/$1" rc
	shift
	timeout "$T" "$@" >"$file" 2>&1
	rc=$?
	printf '\n--- saved %s (rc=%d)\n$ %s\n' "${file#"$OUT"/}" "$rc" "$*" >>"$REPORT"
	return 0
}

# readattrs FILE... -> "path: value" for readable regular files (sysfs attributes)
readattrs() {
	local f
	for f in "$@"; do
		if [ ! -f "$f" ] || [ ! -r "$f" ]; then continue; fi
		printf '%s: %s\n' "$f" "$(timeout 5 tr -d '\0' <"$f" 2>/dev/null | head -c 2048 | tr '\n' ' ')"
	done
}

# dtprops DIR -> list properties of a /proc/device-tree node, hex-dumping short values
dtprops() {
	local d="$1" p
	[ -d "$d" ] || {
		echo "absent: $d"
		return 0
	}
	echo "node: $d"
	for p in "$d"/*; do
		[ -f "$p" ] || continue
		printf '  %s = %s\n' "$(basename -- "$p")" "$(od -An -tx1 -v "$p" 2>/dev/null | tr -s ' \n' ' ' | head -c 300)"
	done
}

kv() { printf '%-34s %s\n' "$1" "$2" >>"$SUMMARY"; }

KCONFIG=""
if [ -r "/boot/config-$(uname -r)" ]; then
	KCONFIG="/boot/config-$(uname -r)"
elif [ -r /proc/config.gz ]; then
	KCONFIG="$OUT/kernel-config"
	zcat /proc/config.gz >"$KCONFIG" 2>/dev/null || KCONFIG=""
fi
kconf() { [ -n "$KCONFIG" ] && grep -E "^(# )?CONFIG_$1[= ]" "$KCONFIG" | head -n 1; }

KLOG="$OUT/dmesg.txt"
dmesg >"$KLOG" 2>&1 || true
have journalctl && journalctl -k -b --no-pager -o short-monotonic >"$OUT/kernel-journal.txt" 2>&1
have journalctl && journalctl -k -b -1 --no-pager -o short-monotonic 2>/dev/null | tail -n 400 >"$OUT/kernel-journal-prevboot-tail.txt"
klog_grep() { cat "$KLOG" "$OUT/kernel-journal.txt" 2>/dev/null | grep -aiE "$1" | sort -u | head -n "${2:-60}"; }

printf 'w737-probe v%s  started %s  kernel %s\n' "$PROBE_VERSION" "$TS" "$(uname -r)" >>"$REPORT"

# ================================================================ 0. Facts section 8 one-liner (verbatim)
section "FACTS-8 one-liner (verbatim from docs/W737_HARDWARE_FACTS.md section 8)"
ONE_LINER='uname -a; cat /proc/cmdline; tr -d "\0" </proc/device-tree/model; echo; lsblk -o NAME,SIZE,LOG-SEC,FSTYPE,PARTLABEL,MODEL; timedatectl; hwclock -r --verbose 2>&1 | tail -n 4; ls /sys/class/rtc; cat /sys/class/rtc/rtc*/name; dmesg | grep -iE "rtc|efi:|ufshcd|ath10k|venus|adreno|a6xx|remoteproc|q6v5" | tail -n 40; ls -l /lib/firmware/qcom/sdm850/samsung/w737 /lib/firmware/ath10k/WCN3990/hw1.0 /lib/firmware/qcom/sdm845; grep -H . /sys/class/remoteproc/*/name /sys/class/remoteproc/*/state; qrtr-lookup; grep "^N:" /proc/bus/input/devices; aplay -l'
T=60 runsh "facts-8" "$ONE_LINER"

# ================================================================ 1. identity
section "1. Identity / packages"
run "uname" uname -a
runsh "os-release" 'cat /etc/os-release'
run "cmdline" cat /proc/cmdline
runsh "dt model/compatible" 'tr -d "\0" </proc/device-tree/model; echo; tr "\0" " " </proc/device-tree/compatible; echo'
run "uptime" uptime
have dpkg-query && runsh "packages" "dpkg-query -W -f='\${Package} \${Version}\n' 'linux-image-*' 'gb2-*' 'firmware-*' 'mesa-*' 'libgl1-mesa*' 'qrtr*' 'rmtfs' 'tqftpserv' 'pd-mapper' 'grub-*' 2>/dev/null"
have dkms && run "dkms status" dkms status

# ================================================================ 2. UFS / storage
section "2. UFS / storage (4096-byte sector, clkgate)"
run "lsblk" lsblk -o NAME,SIZE,LOG-SEC,PHY-SEC,MIN-IO,TYPE,FSTYPE,PARTLABEL,PARTTYPENAME,PARTUUID,MODEL,MOUNTPOINTS
UFS_LUNS=""
for b in /sys/block/sd*; do
	[ -d "$b" ] || continue
	n="$(basename "$b")"
	hctl="$(basename "$(readlink -f "$b/device")")"
	lbs="$(cat "$b/queue/logical_block_size" 2>/dev/null)"
	pbs="$(cat "$b/queue/physical_block_size" 2>/dev/null)"
	sz="$(cat "$b/size" 2>/dev/null)"
	printf '%s hctl=%s logical=%s physical=%s size_512B_units=%s path=%s\n' "$n" "$hctl" "$lbs" "$pbs" "$sz" "$(readlink -f "$b")" >>"$OUT/ufs-luns.txt"
	UFS_LUNS="${UFS_LUNS}${n}(${hctl##*:}):${lbs} "
	have sgdisk && T=10 run "sgdisk -p $n (read-only print)" sgdisk -p "/dev/$n"
done
printf '\n--- saved ufs-luns.txt\n' >>"$REPORT"
cat "$OUT/ufs-luns.txt" >>"$REPORT" 2>/dev/null

UFSDEV=/sys/bus/platform/devices/1d84000.ufshc
runsh "ufshc attributes" "$(declare -f readattrs); readattrs $UFSDEV/clkgate_enable $UFSDEV/clkgate_delay_ms $UFSDEV/clkscale_enable $UFSDEV/rpm_lvl $UFSDEV/spm_lvl $UFSDEV/rpm_target_dev_state $UFSDEV/spm_target_dev_state $UFSDEV/auto_hibern8 $UFSDEV/wb_on $UFSDEV/power/control $UFSDEV/power/runtime_status $UFSDEV/device_descriptor/specification_version $UFSDEV/device_descriptor/manufacturer_id $UFSDEV/string_descriptors/manufacturer_name $UFSDEV/string_descriptors/product_name $UFSDEV/string_descriptors/product_revision $UFSDEV/health_descriptor/eol_info $UFSDEV/health_descriptor/life_time_estimation_a $UFSDEV/health_descriptor/life_time_estimation_b"
runsh "gb2 ufs clkgate policy files" 'ls -l /lib/udev/rules.d/*gb2* /usr/lib/udev/rules.d/*gb2* /etc/initramfs-tools/scripts/*/00-gb2-ufs-clkgate 2>/dev/null'
runsh "ufshcd kernel messages" "$(declare -f klog_grep); KLOG='$KLOG'; OUT='$OUT'; klog_grep 'ufshcd|ufs_qcom|ufs-qcom|scsi.*(error|fail)|I/O error|EXT4-fs (error|warning)' 80"

# ================================================================ 3. pstore / ramoops
section "3. pstore / ramoops (expect ramoops@bfe00000 from gb2 w737.dtb)"
runsh "pstore mounts" 'findmnt -t pstore; ls -la /sys/fs/pstore'
if [ -d /sys/fs/pstore ] && [ -n "$(ls -A /sys/fs/pstore 2>/dev/null)" ]; then
	mkdir -p "$OUT/pstore"
	cp -p /sys/fs/pstore/* "$OUT/pstore/" 2>>"$REPORT" # copy only; never delete pstore records
fi
for d in /proc/device-tree/reserved-memory/ramoops*; do
	runsh "dt $(basename "$d")" "$(declare -f dtprops); dtprops '$d'"
done
runsh "iomem ramoops/reserved near 0xbfe00000" "grep -inE 'ramoops|persistent|bfe|bff' /proc/iomem"
cp /proc/iomem "$OUT/iomem.txt" 2>/dev/null
runsh "ramoops module params" 'lsmod | grep -E "^ramoops|pstore" ; grep -H . /sys/module/ramoops/parameters/* /sys/module/pstore/parameters/* 2>/dev/null'
runsh "pstore kconfig" "grep -E '^(# )?CONFIG_(PSTORE[A-Z_]*|RAMOOPS)[= ]' '${KCONFIG:-/dev/null}'"
runsh "pstore kernel messages" "$(declare -f klog_grep); KLOG='$KLOG'; OUT='$OUT'; klog_grep 'pstore|ramoops' 40"

# ================================================================ 4. RTC / time / EFI runtime
section "4. RTC / time / EFI runtime"
for r in /sys/class/rtc/rtc*; do
	[ -d "$r" ] || continue
	runsh "$(basename "$r")" "$(declare -f readattrs); readattrs $r/name $r/date $r/time $r/since_epoch $r/hctosys $r/max_user_freq; readlink -f $r/device; readlink -f $r/device/driver"
done
mapfile -t RTC_DT_NODES < <(find /proc/device-tree -maxdepth 6 -type d -name 'rtc@*' 2>/dev/null)
for d in "${RTC_DT_NODES[@]}"; do
	runsh "dt $d" "$(declare -f dtprops); dtprops '$d'"
done
run "date -u" date -u
run "hwclock -r (read only)" hwclock -r --verbose
have timedatectl && run "timedatectl" timedatectl
runsh "adjtime" 'cat /etc/adjtime'
runsh "rtc kconfig" "grep -E '^(# )?CONFIG_RTC_(HCTOSYS[A-Z_]*|DRV_PM8XXX|DRV_EFI|SYSTOHC[A-Z_]*)[= ]' '${KCONFIG:-/dev/null}'"
runsh "efi sysfs" 'ls /sys/firmware/efi 2>&1; grep -H . /sys/firmware/efi/fw_platform_size /sys/firmware/efi/runtime 2>/dev/null'
runsh "rtc/efi kernel messages" "$(declare -f klog_grep); KLOG='$KLOG'; OUT='$OUT'; klog_grep 'rtc|efi:|efi |runtime services' 60"

# ================================================================ 5. CPU / 32-bit EL0
section "5. CPU / AArch32 EL0 (Kryo 385)"
have lscpu && run "lscpu" lscpu
runsh "midr_el1" 'grep -H . /sys/devices/system/cpu/cpu*/regs/identification/midr_el1'
runsh "cpuinfo (cpu0)" 'awk "/^processor/{n++} n<=1" /proc/cpuinfo'
runsh "aarch32_el0 mask" 'cat /sys/devices/system/cpu/aarch32_el0 2>&1'
runsh "CPU features log" "$(declare -f klog_grep); KLOG='$KLOG'; OUT='$OUT'; klog_grep 'CPU features|32-bit EL0|AArch32' 40"
runsh "compat kconfig" "grep -E '^(# )?CONFIG_(COMPAT|ARM64_VA_BITS|ARM64_PAGE_SHIFT|ARM64_4K_PAGES|ARM64_16K_PAGES)[= ]' '${KCONFIG:-/dev/null}'"

# ================================================================ 6. kernel config subset
section "6. Kernel config subset (Debian/v1 baseline)"
runsh "kconfig" "grep -E '^(# )?CONFIG_(LOCALVERSION|ANDROID_BINDER[A-Z_]*|PSI|EROFS_FS|F2FS_FS|FS_ENCRYPTION|DMABUF_HEAPS[A-Z_]*|SYNC_FILE|SW_SYNC|UHID|UINPUT|ZRAM|DRM_SIMPLEDRM|SYSFB_SIMPLEFB|FB_EFI|EFI_STUB|EFI_ZBOOT|QCOM_PD_MAPPER|SCSI_UFS_QCOM|SCSI_UFS_CRYPTO|CRYPTO_DEV_QCE|QCOM_IPA|DRM_MSM|DRM_TI_SN65DSI86|VIDEO_QCOM_VENUS|ATH10K_SNOC|BT_QCA|SND_SOC_SDM845|QCOM_Q6V5_PAS|QCOM_FASTRPC|QRTR[A-Z_]*|TYPEC[A-Z_]*|MODVERSIONS)[= ]' '${KCONFIG:-/dev/null}'"

# ================================================================ 7. modules (which ones come from DKMS)
section "7. Modules (in-tree vs DKMS)"
save "lsmod.txt" lsmod
for m in msm ti_sn65dsi86 panel_w737 venus_core venus_dec venus_enc ath10k_core ath10k_snoc ath q6afe q6asm_dai q6apm snd_soc_sdm845 gb2_usbc gb2_charger qcom_pd_mapper qcom_q6v5_pas qcom_q6v5_mss ramoops rtc_pm8xxx ufs_qcom hci_uart btqca fastrpc qrtr ipa qcrypto gb2_egisfp; do
	runsh "modinfo $m" "modinfo -F filename $m 2>&1; modinfo -F srcversion $m 2>/dev/null; modinfo -F version $m 2>/dev/null; [ -d /sys/module/$m ] && echo loaded=yes || echo loaded=no"
done
runsh "modprobe.d (gb2/w737)" 'for f in /etc/modprobe.d/*gb2* /etc/modprobe.d/*w737* /etc/modules-load.d/*; do [ -f "$f" ] && { echo "== $f"; cat "$f"; }; done'

# ================================================================ 8. remoteproc / QRTR / FastRPC / services
section "8. Remoteproc / QRTR / FastRPC"
for r in /sys/class/remoteproc/remoteproc*; do
	[ -d "$r" ] || continue
	runsh "$(basename "$r")" "$(declare -f readattrs); readattrs $r/name $r/state $r/firmware $r/recovery $r/coredump; readlink -f $r/device"
done
have qrtr-lookup && T=15 save "qrtr-lookup.txt" qrtr-lookup
runsh "fastrpc nodes" 'ls -l /dev/fastrpc* 2>&1'
have systemctl && runsh "related services" 'systemctl list-units --all --no-pager --plain "gb2-*" "w737-*" "hexagonrpcd*" "rmtfs*" "tqftpserv*" "pd-mapper*" "qrtr*" "waydroid*" "iio-sensor-proxy*"; echo; systemctl --failed --no-pager --plain'
runsh "gb2 sensor config tree (names only)" 'find /usr/share/qcom -maxdepth 4 2>/dev/null | head -n 200'

# ================================================================ 9. firmware inventory (hashes only, no copies)
section "9. Firmware inventory (sha256 only; blobs are never copied)"
{
	for d in /lib/firmware/qcom/sdm850/samsung/w737 /lib/firmware/ath10k/WCN3990/hw1.0 /lib/firmware/qcom/sdm845 /lib/firmware/qca /lib/firmware/qcom/venus-5.2; do
		[ -d "$d" ] || {
			echo "absent: $d"
			continue
		}
		find "$d" -maxdepth 1 \( -type f -o -type l \) -print0 2>/dev/null | sort -z | xargs -0 -r sha256sum 2>&1
	done
	[ -e /lib/firmware/msadp ] && sha256sum /lib/firmware/msadp
} >"$OUT/firmware-sha256.txt" 2>&1
printf '\n--- saved firmware-sha256.txt\n' >>"$REPORT"
cat "$OUT/firmware-sha256.txt" >>"$REPORT"

W737A_MNT=""
while read -r mp; do
	[ -e "$mp/w737-android-ufs.marker" ] && W737A_MNT="$mp"
done < <(findmnt -rn -t vfat -o TARGET 2>/dev/null)
if [ -n "$W737A_MNT" ]; then
	runsh "W737A_EFI tree ($W737A_MNT, names/sizes only)" "find '$W737A_MNT' -maxdepth 3 -printf '%10s %p\n' | head -n 200"
	mkdir -p "$OUT/w737a_efi"
	for f in EFI/BOOT/grub.cfg EFI/BOOT/grubenv; do
		[ -f "$W737A_MNT/$f" ] && cp -p "$W737A_MNT/$f" "$OUT/w737a_efi/$(basename "$f")"
	done
else
	printf '\n--- W737A_EFI not mounted (marker /w737-android-ufs.marker not found on any vfat mount); not mounting it\n' >>"$REPORT"
fi
runsh "/boot/dtb + gb2 dtbs (sha256)" 'sha256sum /boot/dtb/*.dtb /boot/dtbs/*/qcom/sdm850-samsung-w737.dtb /usr/lib/gb2-hw/dtbs/* 2>/dev/null'

# ================================================================ 10. running device tree (oracle for Phase 1 dt-compare)
section "10. Running device tree"
if [ -r /sys/firmware/fdt ]; then
	cp /sys/firmware/fdt "$OUT/running.dtb"
	run "running.dtb sha256" sha256sum "$OUT/running.dtb"
	if have dtc; then
		dtc -q -s -I dtb -O dts -o "$OUT/running.dts" "$OUT/running.dtb" 2>>"$REPORT"
		printf '\n--- saved running.dts (dtc -s, sorted)\n' >>"$REPORT"
	fi
fi

# ================================================================ 11. display / video / input / buses
section "11. Display / backlight / Venus"
runsh "drm connectors" 'for c in /sys/class/drm/card*-*; do [ -d "$c" ] && printf "%s status=%s enabled=%s modes=%s\n" "$(basename $c)" "$(cat $c/status 2>/dev/null)" "$(cat $c/enabled 2>/dev/null)" "$(tr "\n" " " <$c/modes 2>/dev/null)"; done'
runsh "backlight" 'for b in /sys/class/backlight/*; do [ -d "$b" ] && printf "%s brightness=%s max=%s type=%s\n" "$(basename $b)" "$(cat $b/brightness)" "$(cat $b/max_brightness)" "$(cat $b/type)"; done'
runsh "video4linux" 'for v in /sys/class/video4linux/*; do [ -d "$v" ] && printf "%s %s\n" "$(basename $v)" "$(cat $v/name)"; done'
have v4l2-ctl && run "v4l2-ctl --list-devices" v4l2-ctl --list-devices
runsh "display kernel messages" "$(declare -f klog_grep); KLOG='$KLOG'; OUT='$OUT'; klog_grep 'msm_dpu|msm_dsi|dsi_phy|sn65|ti_sn|panel|adreno|a6xx|gmu|venus' 80"

section "12. Input / GPIO / I2C / USB / Type-C / power"
save "input-devices.txt" cat /proc/bus/input/devices
runsh "input by-path" 'ls -l /dev/input/by-path /dev/input/by-id 2>&1'
have gpioinfo && save "gpioinfo.txt" gpioinfo
if findmnt -rn /sys/kernel/debug >/dev/null 2>&1 && [ -r /sys/kernel/debug/gpio ]; then
	save "debugfs-gpio.txt" cat /sys/kernel/debug/gpio
fi
runsh "i2c devices" 'for d in /sys/bus/i2c/devices/*; do printf "%s name=%s driver=%s\n" "$(basename $d)" "$(cat $d/name 2>/dev/null)" "$(basename "$(readlink -f $d/driver 2>/dev/null)" 2>/dev/null)"; done'
have lsusb && run "lsusb -t" lsusb -t
runsh "typec" 'for p in /sys/class/typec/*; do [ -d "$p" ] && { echo "== $p"; for a in data_role power_role port_type power_operation_mode orientation usb_typec_revision; do [ -r "$p/$a" ] && echo "$a=$(cat $p/$a)"; done; }; done'
runsh "power_supply" 'for p in /sys/class/power_supply/*; do echo "== $p"; cat $p/uevent 2>/dev/null; done'
runsh "usb hub / uart / soundwire power control" 'grep -H . /sys/bus/platform/devices/898000.serial/power/control /sys/bus/platform/devices/wcd934x-soundwire*/power/control /sys/bus/usb/devices/*/power/control 2>/dev/null'

section "13. Wi-Fi / Bluetooth"
have iw && run "iw dev" iw dev
have rfkill && run "rfkill" rfkill list
have ip && run "ip -br link" ip -br link
runsh "bluetooth class" 'ls -l /sys/class/bluetooth 2>&1'
runsh "wifi/bt kernel messages" "$(declare -f klog_grep); KLOG='$KLOG'; OUT='$OUT'; klog_grep 'ath10k|wcn3990|btqca|hci_uart|bluetooth|qca' 80"

section "14. Audio"
have aplay && run "aplay -l" aplay -l
have arecord && run "arecord -l" arecord -l
run "asound cards" cat /proc/asound/cards
CARD="$(awk '/\[/{print $1; exit}' /proc/asound/cards 2>/dev/null)"
have amixer && [ -n "$CARD" ] && save "alsa-controls.txt" amixer -c "$CARD" contents
if [ -d /usr/share/alsa/ucm2 ]; then
	mkdir -p "$OUT/ucm2"
	for u in /usr/share/alsa/ucm2/Book2 /usr/share/alsa/ucm2/conf.d/sdm845; do
		[ -e "$u" ] && cp -rL "$u" "$OUT/ucm2/" 2>>"$REPORT"
	done
fi
runsh "audio kernel messages" "$(declare -f klog_grep); KLOG='$KLOG'; OUT='$OUT'; klog_grep 'wcd934x|soundwire|swr|q6afe|q6asm|apr|sdm845|snd' 80"

# ================================================================ SUMMARY (machine-checkable verdicts)
first_line() { head -n 1 | tr -d '\n'; }
kv "PROBE_VERSION" "$PROBE_VERSION"
kv "TIMESTAMP_UTC" "$TS"
kv "KERNEL" "$(uname -r)"
kv "DT_MODEL" "$(tr -d '\0' </proc/device-tree/model 2>/dev/null)"
kv "CMDLINE_HAS_EFI_NORUNTIME" "$(grep -q 'efi=noruntime' /proc/cmdline && echo yes || echo no)"
kv "RUNNING_DTB_SHA256" "$( [ -f "$OUT/running.dtb" ] && sha256sum "$OUT/running.dtb" | cut -d' ' -f1)"
kv "UFS_LUNS name(lun):logical" "$UFS_LUNS"
MAIN="$(awk '$2 ~ /:0$/ {print $3}' "$OUT/ufs-luns.txt" 2>/dev/null | first_line)"
kv "UFS_MAIN_LUN0_LOGICAL_SECTOR" "${MAIN#logical=}"
kv "UFS_CLKGATE_ENABLE" "$(cat $UFSDEV/clkgate_enable 2>/dev/null || echo n/a)"
kv "UFS_POWER_CONTROL" "$(cat $UFSDEV/power/control 2>/dev/null || echo n/a)"
kv "UFS_ERRORS_IN_LOG" "$(klog_grep 'ufshcd.*(error|fail|timeout)|I/O error' 1000 | wc -l)"
RAMOOPS_DT=""
for d in /proc/device-tree/reserved-memory/ramoops*; do
	[ -d "$d" ] && RAMOOPS_DT="$(basename "$d")"
done
kv "RAMOOPS_DT_NODE" "${RAMOOPS_DT:-absent}"
kv "RAMOOPS_IN_IOMEM" "$(grep -iE 'ramoops|bfe00000' /proc/iomem | first_line | sed 's/^ *//')"
kv "RAMOOPS_MEM_ADDRESS_PARAM" "$(cat /sys/module/ramoops/parameters/mem_address 2>/dev/null || echo n/a)"
kv "PSTORE_MOUNTED" "$(findmnt -rn -t pstore >/dev/null 2>&1 && echo yes || echo no)"
kv "PSTORE_RECORDS" "$(find /sys/fs/pstore -mindepth 1 -maxdepth 1 2>/dev/null | wc -l)"
kv "RTC_DEVICES" "$(for r in /sys/class/rtc/rtc*; do [ -d "$r" ] && printf '%s=%s ' "$(basename "$r")" "$(cat "$r/name")"; done)"
RTC_AST="absent"
for d in "${RTC_DT_NODES[@]}"; do
	[ -e "$d/allow-set-time" ] && RTC_AST="present($d)"
done
kv "RTC_DT_ALLOW_SET_TIME" "$RTC_AST"
kv "RTC_SINCE_EPOCH" "$(cat /sys/class/rtc/rtc0/since_epoch 2>/dev/null || echo fail)"
kv "RTC_HCTOSYS" "$(grep -H . /sys/class/rtc/rtc*/hctosys 2>/dev/null | tr '\n' ' ')"
kv "EFI_SYSFS" "$( [ -d /sys/firmware/efi ] && echo present || echo absent)"
if klog_grep '32-bit EL0' 5 | grep -q .; then EL0="detected"; else EL0="not-found-in-log (ring buffer may have rotated; see E4)"; fi
kv "AARCH32_EL0" "$EL0"
kv "CONFIG_COMPAT" "$(kconf COMPAT)"
kv "REMOTEPROCS" "$(for r in /sys/class/remoteproc/remoteproc*; do [ -d "$r" ] && printf '%s:%s ' "$(cat "$r/name")" "$(cat "$r/state")"; done)"
kv "QRTR_SERVICE_400" "$(grep -qE '(^|[[:space:]])400([[:space:]]|$)' "$OUT/qrtr-lookup.txt" 2>/dev/null && echo present || echo absent-or-unknown)"
kv "FIRMWARE_W737_FILES" "$(find /lib/firmware/qcom/sdm850/samsung/w737 -maxdepth 1 -type f 2>/dev/null | wc -l) (expect >= 11)"
kv "SOUND_CARDS" "$(awk -F'[][]' '/\[/{printf "%s ", $2}' /proc/asound/cards 2>/dev/null)"
kv "DRM_PANEL_STATUS" "$(cat /sys/class/drm/card*-eDP-*/status /sys/class/drm/card*-DPI-*/status 2>/dev/null | first_line)"
TYPEC=""
for p in /sys/class/typec/port*; do
	case "$p" in *partner* | *cable* | *plug*) continue ;; esac
	[ -e "$p" ] && TYPEC="$TYPEC$(basename "$p") "
done
kv "TYPEC_PORTS" "${TYPEC:-none}"
kv "W737A_EFI_MOUNT" "${W737A_MNT:-not-mounted}"
kv "DKMS_MSM_ACTIVE" "$(modinfo -F filename msm 2>/dev/null | grep -q dkms && echo yes || echo no)"

printf '\n========== SUMMARY ==========\n' >>"$REPORT"
cat "$SUMMARY" >>"$REPORT"

# ================================================================ redaction + packaging
if [ "$REDACT" -eq 1 ]; then
	find "$OUT" -type f ! -name '*.dtb' -print0 | while IFS= read -r -d '' f; do
		grep -Iq . "$f" 2>/dev/null || continue # text files only
		sed -i -E \
			-e 's/([0-9A-Fa-f]{2}[:-]){5}[0-9A-Fa-f]{2}/XX:XX:XX:XX:XX:XX/g' \
			-e 's/((POWER_SUPPLY_SERIAL_NUMBER|ID_SERIAL[A-Z_]*|serial_number|Serial Number|SerialNumber)[[:space:]]*[=:][[:space:]]*)[^[:space:]]+/\1<redacted>/g' \
			"$f"
	done
fi

tar -C "$(dirname "$OUT")" -czf "$OUT.tar.gz" "$(basename "$OUT")"
if [ -n "${SUDO_USER:-}" ]; then
	chown -R "$SUDO_USER": "$OUT" "$OUT.tar.gz" 2>/dev/null || true
fi

echo
cat "$SUMMARY"
echo
echo "w737-probe: done -> $OUT.tar.gz"
[ "$REDACT" -eq 1 ] && echo "w737-probe: MAC addresses and serial numbers were redacted (use --no-redact to keep them)."
