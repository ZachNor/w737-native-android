#!/system/bin/sh
# w737-boot-tune.sh - Minimal hardware sysfs & post-boot tablet/stylus configuration helper
# Invoked by /vendor/etc/init/init.w737.rc for globbed sysfs paths and Android 16 settings.

set -u

MODE="${1:-boot}"

# debug.w737.suspend_trace=1, for both suspend tests: the kernel names every device before and after its callback, and
# the console stays on during the suspend, so that ramoops keeps the last device before a hang. It slows a suspend down.
TRACE=0
[ "$(getprop debug.w737.suspend_trace)" != 1 ] || TRACE=1
trace_on() {
	echo 1 >/sys/power/pm_debug_messages
	[ "$TRACE" = 1 ] || return 0
	echo N >/sys/module/printk/parameters/console_suspend
	echo 1 >/sys/power/pm_print_times
	[ "$(cat /sys/module/printk/parameters/console_suspend)$(cat /sys/power/pm_print_times)" = N1 ]
}
trace_off() {
	echo 0 >/sys/power/pm_print_times
	echo Y >/sys/module/printk/parameters/console_suspend
	echo 0 >/sys/power/pm_debug_messages
}

# The kernel console in ramoops, straight from memory: /sys/fs/pstore only shows the boot before this one.
# Layout: fs/pstore/ram_core.c, signature, position of the next byte, length (4 bytes each), then the text as a ring.
ramoops_param() { cat "/sys/module/ramoops/parameters/$1"; }
# ramoops_words <offset in the console zone> <end offset> <4 or 8 bytes>. awk makes the addresses, because this shell
# counts with 32 bits. devmem answers in hex only to an address in hex.
ramoops_words() {
	echo "$(ramoops_param mem_address) $(ramoops_param mem_size) $(ramoops_param console_size) $(ramoops_param ftrace_size) $(ramoops_param pmsg_size) $1 $2 $3" |
		awk '{ for (i = $6; i < $7; i += $8) printf "0x%x %d\n", $1 + $2 - $3 - $4 - $5 + i, $8 }' | xargs -n 2 devmem
}
ramoops_position() { echo $(($(ramoops_words 4 8 4))); }
# ramoops_text <first position> <end position>
ramoops_text() {
	[ "$(($(ramoops_words 0 4 4)))" -eq $((0x43474244)) ] || return 1
	ramoops_words $(((12 + $1) / 8 * 8)) $((12 + $2)) 8 |
		sed 's/^0x//; s/^\(..\)\(..\)\(..\)\(..\)\(..\)\(..\)\(..\)\(..\)$/\8\7\6\5\4\3\2\1/' | xxd -r -p
}

case "$MODE" in
selinux)
	# For one test boot: enforcing from here on, only with w737.selinux=enforcing on the kernel command line
	case " $(cat /proc/cmdline) " in
	*" w737.selinux=enforcing "*)
		setenforce 1
		echo "w737-boot-tune: SELinux is $(getenforce)" >/dev/kmsg
		;;
	esac
	# w737.audit=all: the whole boot without the limit of 5 denials per second that the system sets
	case " $(cat /proc/cmdline) " in
	*" w737.audit=all "*)
		until [ "$(getprop sys.boot_completed)" = 1 ]; do
			auditctl -r 0
			sleep 1
		done
		sleep 5
		auditctl -r 0
		;;
	esac
	;;

selinux-test)
	# "setprop debug.w737.enforce_s 600": enforcing for that long (10 to 900 s), then permissive again by itself
	SECS="$(getprop debug.w737.enforce_s)"
	case "$SECS" in
	'' | *[!0-9]*) exit 0 ;;
	esac
	{ [ "${#SECS}" -le 3 ] && [ "$SECS" -ge 10 ] && [ "$SECS" -le 900 ]; } || exit 1
	trap 'setenforce 0' EXIT
	auditctl -r 0 # every denial counts, the system logs only 5 per second
	setenforce 1
	echo "w737-boot-tune: SELinux is $(getenforce) for $SECS s" >/dev/kmsg
	# debug.w737.enforce_restart="media.swcodec audioserver ...": some things a process checks only when it starts
	for service in $(getprop debug.w737.enforce_restart); do
		setprop ctl.restart "$service"
		sleep 1
	done
	sleep "$SECS"
	setenforce 0
	echo "w737-boot-tune: SELinux is $(getenforce) again" >/dev/kmsg
	;;

kmsg-log)
	# Event-driven blocking stream of /proc/kmsg onto persistent W737_A16 bootlogs dir
	# The logs of the last boots stay: bootlogs/boots/<n>-kmsg.log and <n>-logcat.log, list.txt says when. This service is
	# the first of the two, so it moves the files of both.
	umask 022 # adb reads them without root
	BOOTS=/mnt/vendor/bootlogs/boots
	mkdir -p "$BOOTS"
	chmod 0755 "$BOOTS"
	N="$(sed -n '$s/ .*//p' "$BOOTS/list.txt" 2>/dev/null)"
	case "$N" in '' | *[!0-9]*) N=100 ;; esac
	[ ! -s /mnt/vendor/bootlogs/kmsg.log ] || mv /mnt/vendor/bootlogs/kmsg.log "$BOOTS/$N-kmsg.log"
	[ ! -s /mnt/vendor/bootlogs/logcat.log.1 ] || mv /mnt/vendor/bootlogs/logcat.log.1 "$BOOTS/$N-logcat.log.1"
	[ ! -s /mnt/vendor/bootlogs/logcat.log ] || mv /mnt/vendor/bootlogs/logcat.log "$BOOTS/$N-logcat.log"
	rm -f "$BOOTS/$((N - 8))"-*
	# The clock is wrong until there is a network, the RTC runs through: its seconds put the boots in order
	echo "$((N + 1)) rtc $(cat /sys/class/rtc/rtc0/since_epoch), clock $(date '+%F %T'), $(uname -r)" >>"$BOOTS/list.txt"
	: >/mnt/vendor/bootlogs/kmsg.log
	/system/bin/dmesg >/mnt/vendor/bootlogs/dmesg-early.log 2>&1 || true
	/system/bin/sync 2>/dev/null || true
	exec /system/bin/cat /proc/kmsg >>/mnt/vendor/bootlogs/kmsg.log 2>&1
	;;

logcat-log)
	mkdir -p /mnt/vendor/bootlogs
	rm -f /mnt/vendor/bootlogs/logcat.log.*
	: >/mnt/vendor/bootlogs/logcat.log
	# Those of the boots before, about 10 times smaller
	(for f in /mnt/vendor/bootlogs/boots/*.log /mnt/vendor/bootlogs/boots/*.log.1; do
		[ ! -f "$f" ] || { nice -n 19 gzip -f "$f" && chmod 0644 "$f.gz"; }
	done) &
	# Rotate at 4 MiB and keep 3 old files: at most ~16 MiB per boot
	exec /system/bin/logcat -b all -v threadtime -r 4096 -n 3 -f /mnt/vendor/bootlogs/logcat.log
	;;

wifi-log)
	# Everything about joining networks, over many boots: bootlogs/wifi/wifi.log and 4 older files of about 4 MiB. Names
	# of networks are in there, passwords are not (wpa_supplicant leaves keys out).
	umask 022
	DIR=/mnt/vendor/bootlogs/wifi
	mkdir -p "$DIR"
	chmod 0755 "$DIR"
	TAGS='wpa_supplicant|hostapd|wificond|WifiClientModeImpl[^ ]*|WifiConnectivityManager|WifiConfigManager|WifiBlocklistMonitor|WifiLastResortWatchdog|WifiNetworkSelector|SupplicantSta[A-Za-z]*|SupplicantStateTracker|WifiNative|WifiMonitor|WifiCountryCode|IpClient[^ ]*|DhcpClient|NetworkMonitor[^ ]*'
	echo "=== boot, rtc $(cat /sys/class/rtc/rtc0/since_epoch), clock $(date '+%F %T')" >>"$DIR/wifi.log"
	chmod 0644 "$DIR"/wifi.log*
	FROM=""
	while true; do
		if [ "$(stat -c %s "$DIR/wifi.log")" -gt 4194304 ]; then
			for i in 3 2 1; do [ ! -f "$DIR/wifi.log.$i" ] || mv "$DIR/wifi.log.$i" "$DIR/wifi.log.$((i + 1))"; done
			mv "$DIR/wifi.log" "$DIR/wifi.log.1"
		fi
		# shellcheck disable=SC2086
		logcat -b main,system -v threadtime $FROM | grep -aE --line-buffered -m 20000 " ($TAGS) *: " >>"$DIR/wifi.log"
		chmod 0644 "$DIR"/wifi.log*
		FROM="-T 1"
		sleep 1
	done
	;;

wifi-heal)
	# The radio can go deaf for sending: scans still show every network, but no authentication gets an answer, on any
	# network, until wlan0 goes down and up (proven 2026-12-29: 14 minutes, then 1.3 s after switching Wi-Fi off and on).
	# It starts when the tablet leaves a network while a scan runs. Three authentications in a row without an answer:
	# Wi-Fi off and on, at most three times in ten minutes. Needs wifi_scan_always_enabled 0, see post-boot.
	# Not while connected, and never if the user has switched Wi-Fi off. A wrong password does not count: the network has
	# answered then.
	DIR=/mnt/vendor/bootlogs/wifi
	MARK=$DIR/.healing
	TIMES=$DIR/.heal-times
	mkdir -p "$DIR"
	up_s() { cut -d. -f1 /proc/uptime; }
	online() { [ "$(cat /sys/class/net/wlan0/operstate 2>/dev/null)" = up ]; }
	wanted() { case "$(settings get global wifi_on </dev/null)" in 1 | 2) ;; *) return 1 ;; esac }
	# From wpa_supplicant, not from the kernel: /proc/kmsg gives each line to one reader only, and kmsg-log reads it too,
	# so logcat -b kernel has only some of the lines (2026-12-29: 6 of 14)
	WORDS='SME: Authentication timed out|: Trying to associate with |: Associated with |CTRL-EVENT-AUTH-REJECT'
	auth_word() {
		case "$1" in
		*'SME: Authentication timed out'*) echo stuck ;;
		*': Trying to associate with '* | *': Associated with '* | *CTRL-EVENT-AUTH-REJECT*) echo answer ;;
		esac
	}
	wifi_back_on() {
		for i in 1 2 3 4 5; do
			svc wifi enable </dev/null
			sleep 2
			! wanted || break
		done
		rm -f "$MARK"
		echo w737_wifi_heal >/sys/power/wake_unlock
	}
	# This service ended between off and on
	[ ! -e "$MARK" ] || wifi_back_on
	while true; do
		COUNT=0
		logcat -b main -v brief -T 1 -e "$WORDS" wpa_supplicant:V '*:S' | while read -r LINE; do
			case "$(auth_word "$LINE")" in
			answer) COUNT=0 ;;
			stuck)
				COUNT=$((COUNT + 1))
				if [ "$COUNT" -lt 3 ]; then
					# Android can wait for minutes before the next try; fresh scan results make it try now
					sleep 2
					if ! online && wanted; then cmd wifi start-scan </dev/null >/dev/null 2>&1; fi
					continue
				fi
				COUNT=0
				if online || ! wanted; then continue; fi
				NOW="$(up_s)"
				RECENT=""
				N=0
				OLD="$(cat "$TIMES" 2>/dev/null)"
				for t in $OLD; do
					if [ "$t" -le "$NOW" ] && [ $((NOW - t)) -lt 600 ]; then
						RECENT="$RECENT $t"
						N=$((N + 1))
					fi
				done
				[ "$N" -lt 3 ] || continue
				echo "$RECENT $NOW" >"$TIMES"
				echo "$(date '+%F %T') up $NOW s: Wi-Fi off and on, number $((N + 1)) in ten minutes" >>"$DIR/heal.txt"
				chmod 0644 "$DIR/heal.txt"
				echo w737_wifi_heal >/sys/power/wake_lock
				: >"$MARK"
				svc wifi disable </dev/null
				sleep 4
				wifi_back_on
				;;
			esac
		done
		sleep 5
	done
	;;

wifi-back)
	# With the screen off Android wants a scheduled scan (PNO) to find a lost network, which ath10k does not have, and
	# stays away for good. On battery the sleep service asks for scans; this is for a tablet that is awake, for example
	# on the charger. "sleep" does not wake a sleeping machine.
	while sleep 240; do
		[ "$(cat /sys/class/net/wlan0/operstate 2>/dev/null)" = down ] || [ "$(cat /sys/class/net/wlan0/operstate 2>/dev/null)" = dormant ] || continue
		[ "$(($(cat /sys/class/net/wlan0/flags) & 1))" = 1 ] || continue
		start vendor.w737-wifi-scan
	done
	;;

wifi-fail)
	# A network refuses us: what is around, with frequency and security, and what the kernel says. For one kind of fault
	# there is one report a minute; 40 reports stay.
	DIR=/mnt/vendor/bootlogs/wifi
	mkdir -p "$DIR"
	while true; do
		WHY="$(logcat -b main,system -v brief -T 1 | grep -aE -m 1 'CTRL-EVENT-(AUTH-REJECT|ASSOC-REJECT|SSID-TEMP-DISABLED|NETWORK-NOT-FOUND)|SME: Authentication request to the driver failed|WRONG_KEY|4-Way Handshake failed|SAE: .*(fail|reject|mismatch)|AUTHENTICATION_FAILURE')"
		[ -n "$WHY" ] || { sleep 5; continue; }
		sleep 2
		OUT="$DIR/fail-$(cat /sys/class/rtc/rtc0/since_epoch).txt"
		{
			echo "clock $(date '+%F %T'), up $(cut -d. -f1 /proc/uptime) s"
			echo "Bluetooth scans or links: $(dumpsys bluetooth_manager 2>/dev/null | grep -cE 'STATE_CONNECTED|isScanning: true')"
			echo "$WHY"
			echo "=== kernel"
			dmesg | grep -E 'wlan0|ath10k|cfg80211' | grep -v 'avc:' | tail -n 40
			echo "=== channels"
			/system/bin/iw reg get
			echo "=== around, Android"
			cmd wifi list-scan-results
			echo "=== around, kernel: frequency, age, name"
			/system/bin/iw dev wlan0 scan dump | awk '/freq:/ { f = $2 } /last seen: [0-9]+ ms/ { a = $3 } /SSID:/ { print f, a " ms", $0 }'
			echo "=== state"
			cmd wifi status
		} >"$OUT" 2>&1
		chmod 0644 "$OUT"
		# shellcheck disable=SC2012
		ls -r "$DIR"/fail-*.txt | tail -n +41 | while read -r f; do rm -f "$f"; done
		sync
		sleep 60
	done
	;;

dmesg-snap)
	STAGE="${2:-snap}"
	mkdir -p /mnt/vendor/bootlogs
	/system/bin/dmesg >"/mnt/vendor/bootlogs/dmesg-${STAGE}.log" 2>&1 || true
	/system/bin/sync 2>/dev/null || true
	;;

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

	# The modem needs rmtfs (QMI 14) and tqftpserv (4096) while it boots: wait up to 15 s for both
	i=0
	modem_deps=0
	while [ "$i" -lt 15 ]; do
		svcs="$(LD_LIBRARY_PATH="/vendor/lib64" timeout 2 /vendor/bin/qrtr-lookup 2>/dev/null | awk '{print $1}')"
		if printf '%s\n' "$svcs" | grep -qx 14 && printf '%s\n' "$svcs" | grep -qx 4096; then
			modem_deps=1
			break
		fi
		i=$((i + 1))
		sleep 1
	done
	if [ "$modem_deps" -ne 1 ]; then
		echo "w737-boot-tune: rmtfs/tqftpserv not on QRTR after 15s, MSS not started" >/dev/kmsg
		exit 1
	fi
	echo "w737-boot-tune: rmtfs+tqftpserv on QRTR after ${i}s, starting MSS" >/dev/kmsg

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

usb-ffs)
	# FunctionFS for adbd over a cable, only if a port can be a USB device. Both are host-only today.
	for u in /sys/class/udc/*; do
		[ -e "$u" ] || continue
		mkdir -p /dev/usb-ffs/adb
		chown shell:shell /dev/usb-ffs /dev/usb-ffs/adb
		chmod 0775 /dev/usb-ffs
		chmod 0770 /dev/usb-ffs/adb
		mount -t functionfs -o uid=2000,gid=2000 adb /dev/usb-ffs/adb
		exit
	done
	echo "w737-boot-tune: no USB device controller, adbd uses the network only" >/dev/kmsg
	;;

suspend-test)
	SECS="$(getprop debug.w737.suspend_test)"
	case "$SECS" in
	'' | 0 | *[!0-9]*) exit 0 ;;
	esac
	LOG=/mnt/vendor/bootlogs/suspend-test.log
	RTC=/sys/class/rtc/rtc0/wakealarm
	say() {
		echo "w737-suspend-test: $1" >/dev/kmsg
		echo "$(date '+%m-%d %H:%M:%S') $1" >>"$LOG"
	}
	state() {
		say "$1: uptime $(cut -d' ' -f1 /proc/uptime) s, battery $(cat /sys/class/power_supply/sbs-7-000b/charge_now 2>/dev/null) uAh, suspends ok $(cat /sys/power/suspend_stats/success) failed $(cat /sys/power/suspend_stats/fail)"
	}
	if [ "${#SECS}" -gt 3 ] || [ "$SECS" -lt 10 ] || [ "$SECS" -gt 900 ]; then
		say "refused: $SECS is not between 10 and 900"
		exit 1
	fi
	# With debug.w737.suspend_level the kernel stops at that stage, waits 5 s and comes back (CONFIG_PM_DEBUG). It must
	# not be "processors" or "core": s2idle, the only sleep of this machine, never gets there and would really sleep.
	LEVEL="$(getprop debug.w737.suspend_level)"
	case "${LEVEL:=none}" in
	none | freezer | devices | platform) ;;
	*)
		say "refused: $LEVEL is not a stage of s2idle"
		exit 1
		;;
	esac
	if [ -n "$(cat "$RTC")" ]; then
		say "refused: the RTC alarm is already in use"
		exit 1
	fi
	state "before"
	if ! echo "+$SECS" >"$RTC" || [ -z "$(cat "$RTC")" ]; then
		say "refused: cannot set the RTC alarm"
		exit 1
	fi
	echo "$LEVEL" >/sys/power/pm_test
	case "$(cat /sys/power/pm_test)" in
	*"[$LEVEL]"*) ;;
	*)
		echo 0 >"$RTC"
		say "refused: cannot set the test level $LEVEL"
		exit 1
		;;
	esac
	if ! trace_on; then
		trace_off
		echo none >/sys/power/pm_test
		echo 0 >"$RTC"
		say "refused: cannot switch the trace on"
		exit 1
	fi
	say "suspending for up to $SECS s, test level $LEVEL, trace $TRACE"
	[ "$TRACE" = 0 ] || FROM="$(ramoops_position)"
	# The disk must hold the log if the machine does not come back
	sync
	# w737_no_deep_suspend stays held: it only stops the automatic suspend, not this request
	if echo mem >/sys/power/state; then RESULT=ok; else RESULT=failed; fi
	[ "$TRACE" = 0 ] || TO="$(ramoops_position)"
	echo 0 >"$RTC"
	echo none >/sys/power/pm_test
	trace_off
	state "after ($RESULT, test level $LEVEL)"
	say "last failure: $(cat /sys/power/suspend_stats/last_failed_dev) $(cat /sys/power/suspend_stats/last_failed_step)"
	dmesg | grep -v 'avc:' | tail -n 3000 >/mnt/vendor/bootlogs/suspend-last.log
	chmod 0644 /mnt/vendor/bootlogs/suspend-last.log
	tail -n 60 /mnt/vendor/bootlogs/suspend-last.log >>"$LOG"
	if [ "$TRACE" = 1 ]; then
		# Did the names of the devices reach ramoops? The first and the last 4 KB of this suspend
		say "ramoops console: from $FROM to $TO of $(ramoops_param console_size)"
		LIVE=/mnt/vendor/bootlogs/ramoops-live.txt
		ramoops_text $((TO > 4096 ? TO - 4096 : 0)) "$TO" >"$LIVE.end" &
		ramoops_text "$FROM" $((FROM + 4096)) >"$LIVE"
		wait
		{
			printf '\n===== end of the suspend =====\n'
			cat "$LIVE.end"
		} >>"$LIVE"
		rm -f "$LIVE.end"
		chmod 0644 "$LIVE"
		say "ramoops holds $(grep -ac 'calling .* parent: ' "$LIVE") 'calling' and $(grep -ac ' returned .* usecs' "$LIVE") 'returned' lines in these samples"
	fi
	chmod 0644 "$LOG"
	sync
	;;

autosleep-test)
	# Automatic deep sleep for a limited time, see w737-sleep.rc
	SECS="$(getprop debug.w737.autosleep_s)"
	case "$SECS" in
	'' | *[!0-9]* | ?????*) exit 0 ;;
	esac
	if [ "$SECS" -lt 60 ] || [ "$SECS" -gt 7200 ]; then exit 0; fi
	LOG=/mnt/vendor/bootlogs/autosleep-test.log
	RTC=/sys/class/rtc/rtc0/wakealarm
	say() {
		echo "w737-autosleep-test: $1" >/dev/kmsg
		echo "$(date '+%m-%d %H:%M:%S') $1" >>"$LOG"
	}
	uptime_s() { cut -d. -f1 /proc/uptime; }
	stats() { echo "suspends ok $(cat /sys/power/suspend_stats/success) failed $(cat /sys/power/suspend_stats/fail) last '$(cat /sys/power/suspend_stats/last_failed_dev) $(cat /sys/power/suspend_stats/last_failed_step)'"; }
	END=$(($(uptime_s) + SECS))
	# As in the suspend test: with a stage of pm_test the kernel comes back after 5 s instead of sleeping. The service
	# waits at least 10 s before its first sleep, so this is in place by then.
	LEVEL="$(getprop debug.w737.suspend_level)"
	case "${LEVEL:=none}" in
	none | freezer | devices | platform) echo "$LEVEL" >/sys/power/pm_test ;;
	esac
	case "$(cat /sys/power/pm_test)" in
	*"[$LEVEL]"*) ;;
	*)
		say "refused: cannot set the test level $LEVEL"
		setprop debug.w737.autosleep_s 0
		exit 1
		;;
	esac
	if ! trace_on; then
		trace_off
		say "refused: cannot switch the trace on"
		setprop debug.w737.autosleep_s 0
		exit 1
	fi
	# The net: an RTC alarm that does not depend on the alarm of the service. The service wakes the machine every
	# debug.w737.sleep_check_s (20 to 300 s), so the net is a little longer and only fires if that alarm fails. A traced
	# suspend takes much longer: the net must not end it half way.
	CHECK="$(getprop debug.w737.sleep_check_s)"
	case "$CHECK" in
	'' | *[!0-9]* | ????*) CHECK=300 ;;
	esac
	if [ "$CHECK" -lt 20 ] || [ "$CHECK" -gt 300 ]; then CHECK=300; fi
	NET=$((CHECK + 30))
	[ "$NET" -ge 60 ] || NET=60
	if [ "$TRACE" = 1 ] && [ "$NET" -lt 120 ]; then NET=120; fi
	/vendor/bin/hw/w737-sleep-service net "$NET" &
	NET_PID=$!
	sleep 1
	if ! kill -0 "$NET_PID" || [ -z "$(cat "$RTC")" ]; then
		trace_off
		say "refused: the RTC net is not there"
		setprop debug.w737.autosleep_s 0
		echo none >/sys/power/pm_test
		exit 1
	fi
	say "start, $SECS s, test level $LEVEL, trace $TRACE, net $NET s, $(stats)"
	LAST=""
	while [ "$(uptime_s)" -lt "$END" ] && [ "$(getprop debug.w737.autosleep_s)" = "$SECS" ]; do
		NOW="$(stats)"
		if [ "$NOW" != "$LAST" ]; then
			LAST="$NOW"
			say "$NOW, net in $(($(cat "$RTC") - $(cat /sys/class/rtc/rtc0/since_epoch))) s"
			sync
		fi
		if ! kill -0 "$NET_PID"; then
			say "the RTC net has gone"
			break
		fi
		sleep 5
	done
	echo w737_no_deep_suspend >/sys/power/wake_lock
	setprop debug.w737.autosleep_s 0
	kill "$NET_PID"
	wait "$NET_PID"
	echo none >/sys/power/pm_test
	echo 0 >"$RTC"
	trace_off
	say "end, $(stats)"
	dmesg | grep -v 'avc:' >/mnt/vendor/bootlogs/autosleep-last.log
	chmod 0644 "$LOG" /mnt/vendor/bootlogs/autosleep-last.log
	sync
	;;

power-snapshot)
	# What is powered right now: sleep counters of the SoC, power domains, bus votes, CPU idle, runtime PM. Reads no
	# clocks: that touches registers of parts that may be off.
	TAG="$(getprop debug.w737.power_snapshot)"
	case "$TAG" in
	'' | *[!a-z0-9-]*) exit 0 ;;
	esac
	OUT=/mnt/vendor/bootlogs/power
	DBG=/sys/kernel/debug
	KO=/mnt/vendor/bootlogs/qcom_stats.ko
	mkdir -p "$OUT"
	MOUNTED=0
	if [ ! -d "$DBG/pm_genpd" ] && mount -t debugfs debugfs "$DBG"; then MOUNTED=1; fi
	# The counters aosd and cxsd need a module that is not in the initramfs. It is put there by hand, from Debian, and
	# must belong to the running kernel.
	if [ ! -d "$DBG/qcom_stats" ] && [ -f "$KO" ]; then insmod "$KO"; fi
	{
		echo "== $TAG uptime $(cat /proc/uptime) bl_power $(cat /sys/class/backlight/w737_bl/bl_power)"
		for f in "$DBG"/qcom_stats/* "$DBG"/pm_genpd/pm_genpd_summary "$DBG"/pm_genpd/*cluster*/idle_states \
			"$DBG"/interconnect/interconnect_summary "$DBG"/regulator/regulator_summary; do
			[ -f "$f" ] || continue
			echo "== ${f#"$DBG"/}"
			cat "$f"
		done
		echo "== cpuidle"
		grep -H . /sys/devices/system/cpu/cpu[0-7]/cpuidle/state*/usage /sys/devices/system/cpu/cpu[0-7]/cpuidle/state*/time
		echo "== runtime"
		find /sys/devices -name runtime_status -exec grep -H . {} +
	} >"$OUT/$TAG.txt" 2>&1
	[ "$MOUNTED" = 0 ] || umount "$DBG"
	chmod 0755 "$OUT"
	chmod 0644 "$OUT/$TAG.txt"
	sync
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
	# Serves the sensor registry to the SLPI. hexagonrpcd 0.5.0 maps, relative to -R:
	#   sensors/config   -> /vendor/etc/sensors/config
	#   sensors/registry -> /persist/sensors/registry/registry (also below /mnt/vendor)
	#   socinfo          -> /sys/devices/soc0
	# extract-w737-blobs.sh stages exactly this layout in /mnt/vendor/persist.
	SLPI_ROOT="/mnt/vendor/persist"
	SLPI_NODE="/dev/fastrpc-sdsp"

	slpi_log() {
		# One open and one write per line: the kernel rate-limits each open of /dev/kmsg separately
		echo "<6>w737-hexagonrpcd: $1" >/dev/kmsg
		/system/bin/log -t w737_hexagonrpcd "$1"
	}

	# Prefer open-source /vendor/bin/hexagonrpcd (fallback to the one staged from Debian)
	HBIN="/vendor/bin/hexagonrpcd"
	[ -x "$HBIN" ] || HBIN="$SLPI_ROOT/slpi-bin/hexagonrpcd"
	export LD_LIBRARY_PATH="/vendor/lib64:$SLPI_ROOT/slpi-bin"

	i=0
	while [ ! -c "$SLPI_NODE" ] && [ "$i" -lt 30 ]; do
		i=$((i + 1))
		sleep 1
	done
	for f in "$HBIN" "$SLPI_NODE" "$SLPI_ROOT/sensors/config" "$SLPI_ROOT/sensors/registry/sns_reg_config" "$SLPI_ROOT/socinfo/soc_id"; do
		[ -r "$f" ] || slpi_log "missing or unreadable: $f"
	done
	if [ ! -x "$HBIN" ] || [ ! -c "$SLPI_NODE" ]; then
		slpi_log "not started"
		exit 0
	fi

	# The daemon normally never returns. Retry a few times, then stay stopped.
	attempt=1
	while [ "$attempt" -le 5 ]; do
		slpi_log "start $attempt/5: $HBIN -f $SLPI_NODE -d sdsp -s -R $SLPI_ROOT"
		{
			"$HBIN" -f "$SLPI_NODE" -d sdsp -s -R "$SLPI_ROOT" 2>&1
			echo "exited with status $?"
		} | {
			lines=0
			while IFS= read -r line; do
				case "$line" in
				# Per-call trace of successful file operations
				"read("* | "lseek("* | "stat("* | "close("* | "readdir("* | "closedir("* | "ignore fflush("*) continue ;;
				"exited with status "*) ;;
				*)
					lines=$((lines + 1))
					[ "$lines" -le 200 ] || continue
					;;
				esac
				slpi_log "$line"
			done
		}
		attempt=$((attempt + 1))
		sleep 5
	done
	slpi_log "giving up"
	;;

rmtfs-daemon)
	# Resolve UFS modem EFS by-name directory (modemst1/2, fsg, fsc on UFS LUN 5 / HCTL 0:0:0:5)
	RMTFS_DIR=""
	i=0
	while [ "$i" -lt 10 ]; do
		for d in \
			/dev/block/by-name \
			/dev/block/platform/soc@0/1d84000.ufshc/by-name \
			/dev/block/platform/*/by-name \
			/dev/block/platform/*/*/by-name; do
			if [ -e "$d/modemst1" ] && [ -e "$d/modemst2" ]; then
				RMTFS_DIR="$d"
				break
			fi
		done
		[ -n "$RMTFS_DIR" ] && break
		i=$((i + 1))
		sleep 1
	done

	if [ -z "$RMTFS_DIR" ]; then
		RMTFS_DIR="/dev/w737-rmtfs-by-name"
		mkdir -p "$RMTFS_DIR"
		for uev in /sys/class/block/sd*/uevent; do
			[ -r "$uev" ] || continue
			pname="$(sed -n 's/^PARTNAME=//p' "$uev" | head -n 1)"
			case "$pname" in
			modemst1 | modemst2 | fsg | fsc)
				bdev="${uev%/uevent}"
				bname="${bdev##*/}"
				if [ -b "/dev/block/$bname" ]; then
					ln -sf "/dev/block/$bname" "$RMTFS_DIR/$pname"
				elif [ -b "/dev/$bname" ]; then
					ln -sf "/dev/$bname" "$RMTFS_DIR/$pname"
				fi
				;;
			esac
		done
	fi

	export LD_LIBRARY_PATH="/vendor/lib64"
	exec /vendor/bin/rmtfs -P -o "$RMTFS_DIR" -r -s
	;;

post-boot)
	# Native Android 16 tablet orientation, multi-window, and S Pen pointer/handwriting settings
	wm set-ignore-orientation-request true >/dev/null 2>&1 || true
	settings put global force_resizable_activities 1 >/dev/null 2>&1 || true
	settings put global enable_non_resizable_multi_window 1 >/dev/null 2>&1 || true
	settings put secure show_ime_with_hard_keyboard 1 >/dev/null 2>&1 || true
	settings put secure stylus_pointer_icon_enabled 1 >/dev/null 2>&1 || true
	# Android gives a hovering pen an empty icon unless the app names one. With "show taps" it is the icon of a hovering
	# touch, a small dot; W737FrameworkOverlay makes the icon of a real touch invisible, so fingers show nothing.
	if [ "$(getprop persist.vendor.w737.pen_dot)" != 0 ]; then
		settings put system show_touches 1 >/dev/null 2>&1 || true
	fi
	settings put secure stylus_handwriting_enabled 1 >/dev/null 2>&1 || true
	device_config put activity_manager max_phantom_processes 64 >/dev/null 2>&1 || true
	# With scans while Wi-Fi is off, "off" leaves wlan0 up and the firmware running, so a radio that hangs was not cured
	# by switching Wi-Fi off and on, only by a restart of the tablet
	settings put global wifi_scan_always_enabled 0 >/dev/null 2>&1 || true
	CUR_TIMEOUT="$(settings get system screen_off_timeout 2>/dev/null || true)"
	case "$CUR_TIMEOUT" in
	'' | null | *[!0-9]*)
		settings put system screen_off_timeout 300000 >/dev/null 2>&1 || true
		;;
	*)
		if [ "$CUR_TIMEOUT" -le 30000 ]; then
			settings put system screen_off_timeout 300000 >/dev/null 2>&1 || true
		fi
		;;
	esac
	{
		echo "=== wake_lock ==="
		cat /sys/power/wake_lock 2>&1 || true
		echo "=== input devices ==="
		grep -E '^(N:|H:)' /proc/bus/input/devices 2>&1 || true
		echo "=== ip link ==="
		ip link 2>&1 || true
		echo "=== remoteproc ==="
		for r in /sys/class/remoteproc/remoteproc*; do
			[ -d "$r" ] || continue
			printf '%s: name=%s state=%s\n' "$r" "$(cat "$r/name" 2>/dev/null || true)" "$(cat "$r/state" 2>/dev/null || true)"
		done
		echo "=== qrtr-lookup ==="
		LD_LIBRARY_PATH="/vendor/lib64" /vendor/bin/qrtr-lookup 2>&1 || true
		echo "=== wifi/modem daemons ==="
		# shellcheck disable=SC2009
		ps -A 2>/dev/null | grep -E 'qrtr|rmtfs|tqftpserv|wificond|hexagonrpcd|wpa_supplicant|pd-mapper' || true
		echo "=== wlan0 ==="
		ip link show wlan0 2>&1 || true
		echo "=== tqftpserv readwrite dir ==="
		ls -la /data/vendor/tmp/tqftpserv 2>&1 || true
		echo "=== dmesg wifi/modem ==="
		dmesg 2>/dev/null | grep -iE 'ath10k|wlfw|tqftp|rmtfs|pd_mapper|4080000|w737-boot-tune:' | grep -v 'avc:' | tail -n 80 || true
		echo "=== rmtfs by-name ==="
		ls -la /dev/w737-rmtfs-by-name /dev/block/by-name 2>&1 || true
		echo "=== asound cards ==="
		cat /proc/asound/cards 2>&1 || true
		echo "=== asound pcm ==="
		cat /proc/asound/pcm 2>&1 || true
		echo "=== dmesg audio ==="
		dmesg 2>/dev/null | grep -iE 'wsa881|wcd934|soundwire|sdm845|asoc|q6afe|q6asm|w737_audio:' | grep -v 'avc:' | tail -n 60 || true
		echo "=== iw reg get ==="
		/system/bin/iw reg get 2>&1 || true
	} >/mnt/vendor/bootlogs/hw-diag.log 2>&1 || true
	# Let adb (shell uid) read the report without root
	chmod 0644 /mnt/vendor/bootlogs/hw-diag.log 2>/dev/null || true
	;;
esac
