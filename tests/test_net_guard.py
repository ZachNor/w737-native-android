"""w737-net-guard.sh against a fake /system/bin and a clock that runs with every sleep."""

import os
import subprocess
from pathlib import Path

import pytest

SCRIPT = Path(__file__).resolve().parents[1] / "device/samsung/w737/bin/w737-net-guard.sh"

FAKES = {
    # Time passes only here
    "sleep": 'echo $(( $(cut -d. -f1 "$NET_GUARD_ROOT/proc/uptime") + $1 )).00 9 > "$NET_GUARD_ROOT/proc/uptime"',
    "timeout": 'shift 3; exec "$@"',  # -k 1 <s>
    "ip": 'case "$*" in *addr*) [ -e "$NET_GUARD_ROOT/up" ] && echo "    inet 192.0.2.7/24 dev wlan0";;'
    ' *route*) [ -e "$NET_GUARD_ROOT/up" ] && echo "default via 192.0.2.1 dev wlan0 table 1021";; esac; true',
    "ping": '[ -e "$NET_GUARD_ROOT/gateway" ]',
    "pidof": '[ -e "$NET_GUARD_ROOT/adbd" ] && echo 77',
    "getprop": "echo 1",
    "cmd": '[ "$1 $2" = "wifi start-scan" ] && [ -e "$NET_GUARD_ROOT/needs-scan" ] && touch "$NET_GUARD_ROOT/up"; true',
}
SILENT = ("dmesg", "logcat", "iw", "dumpsys", "ps", "sync", "input", "setprop")


@pytest.fixture
def guard(tmp_path):
    root, bindir = tmp_path / "root", tmp_path / "bin"
    for d in ("proc/sys/kernel", "dev", "mnt/vendor/bootlogs"):
        (root / d).mkdir(parents=True)
    bindir.mkdir()
    for name, body in {**FAKES, **{n: "true" for n in SILENT}}.items():
        f = bindir / name
        f.write_text(f'#!/bin/sh\necho "{name} $*" >> "$NET_GUARD_ROOT/calls"\n{body}\n')
        f.chmod(0o755)
    (root / "proc/uptime").write_text("8.00 9\n")
    for f in ("softlockup_panic", "hung_task_panic"):
        (root / "proc/sys/kernel" / f).write_text("1\n")

    def run(cmdline, *flags):
        (root / "proc/cmdline").write_text(cmdline + "\n")
        for flag in flags:
            (root / flag).touch()
        env = {**os.environ, "NET_GUARD_BIN": str(bindir), "NET_GUARD_ROOT": str(root)}
        done = subprocess.run(["sh", str(SCRIPT)], env=env, timeout=60, capture_output=True, text=True, check=False)
        calls = (root / "calls").read_text() if (root / "calls").exists() else ""
        result = root / "mnt/vendor/bootlogs/net-guard/result.txt"
        return done, calls, result.read_text() if result.exists() else "", root

    return run


REBOOT = "setprop sys.powerctl reboot,w737-net-guard"
ONLINE = ("up", "gateway", "adbd")


def test_normal_boot_does_nothing(guard):
    done, calls, result, root = guard("panic=10 console=tty0 w737.net_guardian=5", *ONLINE)
    assert done.returncode == 0 and calls == "" and result == ""
    assert not (root / "mnt/vendor/bootlogs/net-guard").exists()


def test_online_switches_it_off(guard):
    done, calls, result, root = guard("panic=10 w737.net_guard=240 console=tty0", *ONLINE)
    assert done.returncode == 0 and REBOOT not in calls
    assert "the guard is off" in result and (root / "dev/w737-net-guard-ok").exists()
    assert (root / "proc/sys/kernel/hung_task_panic").read_text() == "0\n"


@pytest.mark.parametrize("missing", ONLINE)
def test_any_missing_part_reboots(guard, missing):
    _, calls, result, root = guard("w737.net_guard=60", *[f for f in ONLINE if f != missing])
    assert REBOOT in calls and "not online after 60 s" in result
    assert calls.index("dmesg") < calls.index(REBOOT) and calls.index("sync") < calls.index(REBOOT)
    assert not (root / "dev/w737-net-guard-ok").exists()


def test_a_missed_scan_is_repeated(guard):
    _, calls, result, _ = guard("w737.net_guard=240", "needs-scan", "gateway", "adbd")
    assert "input keyevent WAKEUP" in calls and REBOOT not in calls and "the guard is off" in result


def test_selftest_reboots_although_online(guard):
    _, calls, result, _ = guard("w737.net_guard=240 w737.net_guard_selftest=45", *ONLINE)
    assert REBOOT in calls and "ping" not in calls and "self-test: rebooting in 45 s" in result


def test_a_typing_error_keeps_the_guard(guard):
    _, calls, result, _ = guard("w737.net_guard=24O")
    assert REBOOT in calls and "limit 240 s" in result
