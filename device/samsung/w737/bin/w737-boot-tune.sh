#!/system/bin/sh
# w737-boot-tune.sh - Minimal hardware sysfs & post-boot tablet/stylus configuration helper
# Invoked by /vendor/etc/init/init.w737.rc for globbed sysfs paths and Android 16 settings.

set -u

MODE="${1:-boot}"

case "$MODE" in
boot)
	# Audio WCD934x anti-pop: disable DAPM power-down timeout across all sound DAI links
	for f in /sys/devices/platform/sound/*/pmdown_time; do
		if [ -w "$f" ]; then
			printf '%s' "-1" >"$f" 2>/dev/null || true
		fi
	done

	# Keep GENI SE / I2C controllers and BT serial awake (zero touch/stylus/BT wakeup lag)
	for d in /sys/bus/platform/drivers/geni_se_qup/*/power/control \
		/sys/bus/platform/drivers/gi2c/*/power/control \
		/sys/bus/platform/devices/898000.serial/serial*/power/control \
		/sys/bus/usb/devices/*/power/control; do
		if [ -w "$d" ]; then
			printf 'on' >"$d" 2>/dev/null || true
		fi
	done

	# Start Qualcomm MSS remoteproc (4080000.remoteproc) for WCN3990 Wi-Fi if stopped
	for r in /sys/class/remoteproc/remoteproc*; do
		[ -r "$r/name" ] || continue
		if [ "$(cat "$r/name" 2>/dev/null)" = "4080000.remoteproc" ]; then
			if [ "$(cat "$r/state" 2>/dev/null)" != "running" ]; then
				printf 'start' >"$r/state" 2>/dev/null || true
			fi
		fi
	done
	;;

udc)
	# Bind first available UDC controller to ConfigFS USB Gadget g1 for Channel 3 early adbd
	if [ -d /config/usb_gadget/g1 ] && [ -d /sys/class/udc ]; then
		UDC_NAME=""
		for u in /sys/class/udc/*; do
			[ -e "$u" ] || continue
			UDC_NAME="$(basename "$u")"
			break
		done
		if [ -n "$UDC_NAME" ]; then
			printf '%s' "$UDC_NAME" >/config/usb_gadget/g1/UDC 2>/dev/null || true
		fi
	fi
	;;

slpi-daemon)
	# Prefer open-source /vendor/bin/hexagonrpcd (fallback to /mnt/vendor/persist/slpi-bin/hexagonrpcd)
	HBIN=""
	if [ -x /vendor/bin/hexagonrpcd ]; then
		HBIN="/vendor/bin/hexagonrpcd"
	elif [ -x /mnt/vendor/persist/slpi-bin/hexagonrpcd ]; then
		HBIN="/mnt/vendor/persist/slpi-bin/hexagonrpcd"
	fi
	if [ -n "$HBIN" ] && [ -c /dev/fastrpc-sdsp ]; then
		export LD_LIBRARY_PATH="/vendor/lib64:/mnt/vendor/persist/slpi-bin"
		exec "$HBIN" -f /dev/fastrpc-sdsp -d sdsp -s
	fi
	;;

post-boot)
	# Native Android 16 tablet orientation, multi-window, and S Pen pointer/handwriting settings
	wm set-ignore-orientation-request true >/dev/null 2>&1 || true
	settings put global force_resizable_activities 1 >/dev/null 2>&1 || true
	settings put global enable_non_resizable_multi_window 1 >/dev/null 2>&1 || true
	settings put secure show_ime_with_hard_keyboard 1 >/dev/null 2>&1 || true
	settings put secure stylus_pointer_icon_enabled 1 >/dev/null 2>&1 || true
	settings put secure stylus_handwriting_enabled 1 >/dev/null 2>&1 || true
	device_config put activity_manager max_phantom_processes 64 >/dev/null 2>&1 || true
	;;
esac
