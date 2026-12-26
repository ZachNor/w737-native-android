#!/system/bin/sh
# w737-net-guard.sh - Brings the tablet back to Debian if a test boot does not get onto the network.
#
# Only acts with one of these on the kernel command line (GRUB entry "Android 16 (Remote Test Watchdog)"):
#   w737.net_guard=<s>           reboot unless, before the kernel is <s> seconds old, wlan0 has an IPv4 address, the
#                                gateway answers and adbd runs, twice in a row. Then it ends and never comes back.
#   w737.net_guard_selftest=<s>  reboot after <s> seconds in any case, to test the way back.
# A reboot ends in Debian, because that is the default entry of GRUB. Logs: /mnt/vendor/bootlogs/net-guard/
# NET_GUARD_BIN and NET_GUARD_ROOT are for tests/test_net_guard.py.

set -u

BIN="${NET_GUARD_BIN:-/system/bin}"
ROOT="${NET_GUARD_ROOT:-}"
DIR="$ROOT/mnt/vendor/bootlogs/net-guard"
STEP=5

LIMIT=""
SELFTEST=""
CMDLINE="$(cat "$ROOT/proc/cmdline")"
for arg in $CMDLINE; do
	case "$arg" in
	w737.net_guard=*) LIMIT="${arg#*=}" ;;
	w737.net_guard_selftest=*) SELFTEST="${arg#*=}" ;;
	esac
done
[ -n "$LIMIT$SELFTEST" ] || exit 0
case "$LIMIT$SELFTEST" in
*[!0-9]*) LIMIT=240 SELFTEST="" ;; # a typing error must not switch the guard off
esac

uptime_s() { cut -d. -f1 "$ROOT/proc/uptime"; }
say() {
	line="w737-net-guard: [$(uptime_s) s] $*"
	echo "$line" >"$ROOT/dev/kmsg" 2>/dev/null
	echo "$line" >>"$DIR/result.txt"
}
# No command of Android may stop this loop.
run() { "$BIN/timeout" -k 1 "$@" 2>/dev/null; }

online() {
	run 3 "$BIN/ip" -4 addr show dev wlan0 | grep -q 'inet ' || return 1
	gateway="$(run 3 "$BIN/ip" route show table all | sed -n 's/^default via \([0-9.]*\) dev wlan0.*/\1/p' | head -n 1)"
	[ -n "$gateway" ] || return 1
	run 4 "$BIN/ping" -c 1 -W 2 "$gateway" >/dev/null || return 1
	[ -n "$(run 3 "$BIN/pidof" adbd)" ]
}

expire() {
	say "$1, going back to Debian"
	# If the orderly reboot hangs too
	(
		"$BIN/sleep" 30
		echo s >"$ROOT/proc/sysrq-trigger"
		"$BIN/sleep" 2
		echo b >"$ROOT/proc/sysrq-trigger"
	) &
	"$BIN/dmesg" >"$DIR/dmesg.txt" 2>&1
	run 12 "$BIN/logcat" -d -b all -v threadtime >"$DIR/logcat.txt"
	{
		run 3 "$BIN/ip" addr
		run 3 "$BIN/ip" route show table all
		run 5 "$BIN/cmd" wifi status
		run 5 "$BIN/iw" reg get
		run 5 "$BIN/dumpsys" power | grep -E 'mWakefulness=|mLast(Wake|Sleep)'
		run 5 "$BIN/ps" -A -o STAT,PID,ARGS
	} >"$DIR/state.txt"
	"$BIN/sync"
	run 5 "$BIN/setprop" sys.powerctl reboot,w737-net-guard
	wait
}

mkdir -p "$DIR"
rm -f "$DIR"/*.txt
START="$(uptime_s)"
if [ -n "$SELFTEST" ]; then
	say "self-test: rebooting in $SELFTEST s"
	while [ $(($(uptime_s) - START)) -lt "$SELFTEST" ]; do "$BIN/sleep" 1; done
	expire "self-test"
	exit 0
fi

say "armed, limit $LIMIT s"
good=0
round=0
while [ "$(uptime_s)" -lt "$LIMIT" ]; do
	if online; then
		good=$((good + 1))
		if [ "$good" -ge 2 ]; then
			# These two are for the boot only
			for f in softlockup_panic hung_task_panic; do
				[ -w "$ROOT/proc/sys/kernel/$f" ] && echo 0 >"$ROOT/proc/sys/kernel/$f"
			done
			: >"$ROOT/dev/w737-net-guard-ok"
			say "online, the guard is off"
			"$BIN/sync"
			exit 0
		fi
	else
		good=0
		round=$((round + 1))
		# Android looks for networks only while the screen is on, and it goes off 10 s after boot. One missed scan
		# (2026-12-26) must not look like a dead kernel.
		if [ $((round % 3)) -eq 0 ] && [ "$(run 3 "$BIN/getprop" sys.boot_completed)" = 1 ]; then
			run 5 "$BIN/input" keyevent WAKEUP
			run 5 "$BIN/cmd" wifi start-scan >/dev/null
		fi
	fi
	"$BIN/sleep" "$STEP"
done
expire "not online after $LIMIT s"
