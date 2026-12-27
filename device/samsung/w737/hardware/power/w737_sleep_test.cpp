// SPDX-License-Identifier: Apache-2.0
// Host test of w737_sleep_policy.h
#include "w737_sleep_policy.h"

#include <cstdio>
#include <filesystem>
#include <map>
#include <utility>

using w737::Power;
using w737::SleepPolicy;

namespace {

void check(bool ok, const char* what) {
    if (ok) return;
    std::fprintf(stderr, "w737_sleep_test: FAIL: %s\n", what);
    std::exit(1);
}

constexpr int64_t kMin = 60'000;

struct Tablet {
    SleepPolicy policy;
    bool screen = true;
    Power power = Power::kBattery;
    int64_t now = 5'000;

    void event(bool touched = false) { policy.update(screen, power, touched, now); }
    void set_screen(bool on) {
        screen = on;
        event(true);
    }
    void set_power(Power value) {
        power = value;
        event();
    }
    // Lets the time pass the way the service does: the timer runs out exactly when it was set to
    void pass(int64_t ms) {
        const int64_t end = now + ms;
        for (int64_t at = policy.next_update(); at >= 0 && at <= end; at = policy.next_update()) {
            check(at > now || policy.may_sleep() || at == now, "the timer never goes back");
            now = std::max(now, at);
            event();
            check(policy.next_update() != now, "no busy loop");
        }
        now = end;
    }
    bool sleeps() const { return policy.may_sleep(); }
};

void test_policy() {
    {
        Tablet t;
        t.event();
        t.pass(60 * kMin);
        check(!t.sleeps() && t.policy.next_update() == -1, "never with the screen on, and no timer either");
        t.set_screen(false);
        t.pass(10 * kMin - 1);
        check(!t.sleeps(), "awake for the whole delay");
        t.pass(1);
        check(t.sleeps(), "sleeps after 10 min");
        t.set_screen(true);
        check(!t.sleeps(), "screen on");
        t.set_screen(false);
        t.pass(10 * kMin - 1);
        check(!t.sleeps(), "the delay starts again");
        t.pass(1);
        check(t.sleeps(), "and ends again");
    }
    {
        Tablet t;
        t.power = Power::kExternal;
        t.set_screen(false);
        t.pass(600 * kMin);
        check(!t.sleeps() && t.policy.next_update() == -1, "never on a charger");
        t.set_power(Power::kBattery);
        t.pass(10 * kMin - 1);
        check(!t.sleeps(), "unplugged: the full delay");
        t.pass(1);
        check(t.sleeps(), "unplugged for 10 min");
        t.set_power(Power::kExternal);
        check(!t.sleeps(), "plugged in while it may sleep");
    }
    {
        Tablet t;
        t.set_screen(false);
        t.pass(9 * kMin);
        t.set_power(Power::kExternal);
        t.pass(kMin);
        check(!t.sleeps() && t.policy.next_update() == -1, "plugged in while waiting: the timer is gone");
        t.set_power(Power::kBattery);
        t.pass(9 * kMin);
        check(!t.sleeps(), "the time before the charger does not count");
        t.pass(kMin);
        check(t.sleeps(), "10 min after unplugging");
    }
    {
        Tablet t;
        t.power = Power::kUnknown;
        t.set_screen(false);
        t.pass(100 * kMin);
        check(!t.sleeps(), "power unknown: awake");
        check(t.policy.next_update() - t.now <= kMin, "but it looks again");
        t.set_power(Power::kBattery);
        t.pass(10 * kMin);
        check(t.sleeps(), "power known again");
        t.set_power(Power::kUnknown);
        check(!t.sleeps(), "unknown while it may sleep");
    }
    {
        Tablet t;
        t.set_screen(false);
        t.pass(9 * kMin);
        t.event();  // the battery reports its level: nothing changed
        t.pass(kMin);
        check(t.sleeps(), "battery events do not restart the delay");
        t.event(true);
        check(!t.sleeps(), "screen on and off between two looks restarts it");
        t.pass(10 * kMin);
        check(t.sleeps(), "after the second delay");
    }
    {
        // Asleep: awake for 6 s every 5 min to look for a charger
        Tablet t;
        t.set_screen(false);
        t.pass(10 * kMin);
        check(t.policy.next_update() == t.now + SleepPolicy::kCheckEveryMs, "next look");
        t.pass(SleepPolicy::kCheckEveryMs);
        check(!t.sleeps() && t.policy.checking(), "awake to look");
        t.pass(SleepPolicy::kCheckForMs);
        check(t.sleeps() && !t.policy.checking(), "nothing found: sleeps on, without another 10 min");
        t.pass(SleepPolicy::kCheckEveryMs);
        t.now += 3000;
        t.set_power(Power::kExternal);
        t.pass(60 * kMin);
        check(!t.sleeps(), "charger found");
        // Woken by something else long after the timer should have run
        Tablet late;
        late.set_screen(false);
        late.pass(10 * kMin);
        late.now += 100 * kMin;
        late.event();
        check(late.policy.checking() && late.policy.next_update() > late.now, "late timer");
    }
    {
        Tablet t{SleepPolicy(20'000, 30'000)};
        t.set_screen(false);
        t.pass(19'999);
        check(!t.sleeps(), "short delay for tests");
        t.pass(1);
        check(t.sleeps(), "short delay is over");
    }
}

using Result = w737::SleepGate::Result;

// The order of the calls is what counts: a machine that sleeps without an alarm may never wake up
struct FakeKernel : w737::SleepGate::Kernel {
    std::string calls;
    int64_t now = 1000;
    bool lock = true;
    int64_t alarm = -1;
    bool fail_alarm = false;
    bool lose_alarm = false;
    bool fail_lock = false;
    int64_t set_takes = 0;  // time that passes before the alarm is set

    int64_t now_ms() override { return now; }
    bool set_alarm(int64_t at) override {
        calls += at < 0 ? "clear " : "alarm ";
        now += set_takes;
        if (fail_alarm) return false;
        alarm = lose_alarm ? -1 : at;
        return true;
    }
    bool alarm_pending() override { return alarm > now; }
    bool stay_awake() override {
        calls += "lock ";
        if (fail_lock) return false;
        lock = true;
        return true;
    }
    bool allow_sleep() override {
        calls += "unlock ";
        check(alarm > now, "the lock is never given up without a pending alarm");
        lock = false;
        return true;
    }
    std::string take() { return std::exchange(calls, {}); }
};

void test_gate() {
    {
        FakeKernel k;
        w737::SleepGate gate(k);
        check(gate.apply(false, -1) == Result::kOk && k.take() == "clear " && k.lock, "awake without a timer");
        check(gate.apply(false, 5000) == Result::kOk && k.take() == "alarm " && k.lock, "waiting");
        check(gate.apply(true, 9000) == Result::kOk && k.take() == "alarm unlock " && !k.lock, "alarm, then the lock");
        check(gate.released(), "released");
        check(gate.apply(true, 9000) == Result::kOk && k.take() == "alarm " && !k.lock, "still allowed");
        check(gate.apply(false, 9500) == Result::kOk && k.take() == "lock alarm " && k.lock, "lock first on the way back");
        check(!gate.released(), "not released");
    }
    {
        FakeKernel k;
        w737::SleepGate gate(k);
        k.fail_alarm = true;
        check(gate.apply(true, 9000) == Result::kBroken && k.lock && !gate.released(), "no alarm, no sleep");
        check(gate.apply(false, 9000) == Result::kBroken && k.lock, "a broken timer is reported while awake, too");
        k.fail_alarm = false;
        k.lose_alarm = true;
        check(gate.apply(true, 9000) == Result::kBroken && k.lock, "the kernel does not know the alarm");
        k.lose_alarm = false;
        check(gate.apply(true, -1) == Result::kBroken && k.lock, "sleep without a next look is refused");
        check(k.calls.find("unlock") == std::string::npos, "never unlocked");
    }
    {
        FakeKernel k;
        w737::SleepGate gate(k);
        check(gate.apply(true, 9000) == Result::kOk && !k.lock, "released");
        k.fail_alarm = true;
        check(gate.apply(true, 19000) == Result::kBroken && k.lock, "the alarm breaks later: the lock comes back");
    }
    {
        // The alarm is due in the moment in which another event sets it again
        for (const int64_t late : {0, 1, 700}) {
            FakeKernel k;
            w737::SleepGate gate(k);
            k.now = 8999;
            k.set_takes = 1 + late;
            check(gate.apply(true, 9000) == Result::kRetry && k.lock && !gate.released(), "expired before the release");
            check(k.take() == "alarm ", "no release and no needless lock");
            FakeKernel r;
            w737::SleepGate sleeping(r);
            check(sleeping.apply(true, 9000) == Result::kOk && !r.lock, "released before");
            r.take();
            r.now = 9000 + late;
            check(sleeping.apply(true, 9000) == Result::kRetry && r.lock && !sleeping.released(), "expired while released");
            check(r.take() == "alarm lock ", "awake for the next round");
            check(sleeping.apply(true, 20000) == Result::kOk && !r.lock, "and the round after it may sleep again");
        }
    }
    {
        // The lock cannot be taken back: the machine keeps an alarm, and we try again
        FakeKernel k;
        w737::SleepGate gate(k);
        gate.apply(true, 9000);
        k.fail_lock = true;
        k.take();
        for (const int64_t next : {int64_t{-1}, int64_t{600000}}) {
            check(gate.apply(false, next) == Result::kRetry && gate.released(), "a lock that was not taken is not forgotten");
            check(k.take() == "lock alarm " && k.alarm == k.now + w737::SleepGate::kLockRetryMs, "the alarm stays, soon");
        }
        k.fail_lock = false;
        check(gate.apply(false, -1) == Result::kOk && k.take() == "lock clear " && k.lock, "taken at the next try");
    }
    {
        // Policy and gate together: a battery event in the very millisecond of every deadline, for two days
        FakeKernel k;
        SleepPolicy policy;
        w737::SleepGate gate(k);
        int rounds = 0;
        int retries = 0;
        int64_t asleep = 0;
        policy.update(false, Power::kBattery, true, k.now);
        while (k.now < 2 * 24 * 60 * kMin) {
            check(++rounds < 10000, "no busy loop");
            const int64_t at = policy.next_update();
            check(at >= 0, "always a next look");
            const int64_t start = k.now;
            // First an event just before the deadline whose handling takes until after it, then the alarm itself
            k.now = std::max(k.now, at - 1);
            if (!k.lock) asleep += k.now - start;
            policy.update(false, Power::kBattery, false, k.now);
            k.set_takes = 3;
            Result result = gate.apply(policy.may_sleep(), policy.next_update());
            check(result != Result::kBroken, "an alarm that is just due is not a broken alarm");
            retries += result == Result::kRetry;
            k.set_takes = 0;
            policy.update(false, Power::kBattery, false, k.now);
            result = gate.apply(policy.may_sleep(), policy.next_update());
            check(result != Result::kBroken, "the next round goes on");
            check(k.lock || k.alarm > k.now, "never asleep without an alarm");
        }
        check(retries > 100, "the case was met");
        check(asleep > 40 * 60 * kMin, "and it slept nearly all the time");
    }
}

using Files = std::map<std::string, std::map<std::string, std::string>>;

Power power_of(const std::filesystem::path& root, const Files& supplies) {
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root);
    for (const auto& [supply, files] : supplies) {
        std::filesystem::create_directory(root / supply);
        for (const auto& [name, value] : files) std::ofstream(root / supply / name) << value << "\n";
    }
    return w737::read_power(root.string());
}

void test_power() {
    const auto root = std::filesystem::temp_directory_path() / ("w737-sleep-test-" + std::to_string(::rand()));
    Files unplugged{{"gb2-typec0", {{"type", "USB"}, {"online", "0"}}},
                    {"gb2-typec1", {{"type", "USB"}, {"online", "0"}}},
                    {"sbs-7-000b", {{"type", "Battery"}, {"status", "Discharging"}, {"current_now", "-350000"}}}};
    check(power_of(root, unplugged) == Power::kBattery, "on battery");

    Files f = unplugged;
    f["gb2-typec1"]["online"] = "1";
    check(power_of(root, f) == Power::kExternal, "charger, even if the battery is still being drained");
    f = unplugged;
    f["sbs-7-000b"]["status"] = "Charging";
    check(power_of(root, f) == Power::kExternal, "charging before the port reports it");
    f = unplugged;
    f["sbs-7-000b"]["status"] = "Full";
    check(power_of(root, f) == Power::kBattery, "just unplugged with a full battery");
    f["sbs-7-000b"]["current_now"] = "0";
    check(power_of(root, f) == Power::kUnknown, "full and no current");
    f["sbs-7-000b"].erase("current_now");
    check(power_of(root, f) == Power::kUnknown, "full, current unreadable");
    f = unplugged;
    f["sbs-7-000b"]["status"] = "Unknown";
    check(power_of(root, f) == Power::kUnknown, "battery status unknown");
    f = unplugged;
    f.erase("sbs-7-000b");
    check(power_of(root, f) == Power::kUnknown, "no battery");
    f = unplugged;
    f.erase("gb2-typec0");
    check(power_of(root, f) == Power::kUnknown, "one port driver is missing");
    f = unplugged;
    f["gb2-typec0"].erase("online");
    check(power_of(root, f) == Power::kUnknown, "port unreadable");
    f["gb2-typec0"]["online"] = "x";
    check(power_of(root, f) == Power::kUnknown, "port with nonsense");
    f = unplugged;
    f["gamepad"] = {{"type", "USB"}, {"scope", "Device"}, {"online", "1"}};
    f["mouse"] = {{"type", "Battery"}, {"scope", "Device"}, {"status", "Charging"}};
    check(power_of(root, f) == Power::kBattery, "peripherals do not count");
    f["dock"] = {{"type", "Mains"}, {"online", "1"}};
    check(power_of(root, f) == Power::kExternal, "any other charger counts");
    std::filesystem::remove_all(root);
    check(w737::read_power(root.string()) == Power::kUnknown, "nothing there");
}

void test_window() {
    using w737::TestWindow;
    for (const char* text : {"", "0", "1", "59", "7201", "99999", "-60", "+60", " 60", "60 ", "6e1", "x"}) {
        const TestWindow w(text, 1'000);
        check(!w.active() && !w.over(INT64_MAX) && w.limit(-1) == -1 && w.limit(77) == 77, "no test without a valid time");
    }
    check(TestWindow("60", 0).active() && TestWindow("7200", 0).active(), "both ends of the range");
    const TestWindow w("180", 5'000);
    check(!w.over(184'999) && w.over(185'000), "over after 180 s");
    check(w.limit(-1) == 185'000, "always an alarm at the end");
    check(w.limit(20'000) == 20'000 && w.limit(600'000) == 185'000, "never later than the end");
}

struct Radio {
    w737::SleepPolicy policy;
    w737::WifiKeeper keeper;
    w737::Wifi wifi = w737::Wifi::kConnected;
    int64_t now = 0;
    int scans = 0;
    int connected = 0;

    void event() {
        policy.update(false, w737::Power::kBattery, false, now);
        const auto action = keeper.update(policy.allowed(), policy.checking(), wifi, now);
        if (action == w737::WifiKeeper::Action::kNone) return;
        ++(action == w737::WifiKeeper::Action::kScan ? scans : connected);
        policy.stay_until(keeper.busy_until());
    }
    void pass(int64_t ms) {
        const int64_t end = now + ms;
        while (policy.next_update() >= 0 && policy.next_update() <= end) {
            now = std::max(now, policy.next_update());
            event();
        }
        now = end;
    }
};

void test_wifi() {
    using w737::SleepPolicy;
    using w737::Wifi;
    using w737::WifiKeeper;
    constexpr int64_t kRound = SleepPolicy::kCheckEveryMs + SleepPolicy::kCheckForMs;
    {
        Radio r;
        r.event();
        r.pass(SleepPolicy::kDelayMs + 20 * kRound);
        check(r.scans == 0 && r.connected == 0, "connected: nothing to do");
        r.wifi = Wifi::kLost;
        r.event();
        check(r.scans == 1 && !r.policy.may_sleep(), "lost: a scan at once, awake");
        r.pass(4'000);
        r.wifi = Wifi::kConnected;
        r.event();
        check(r.connected == 1 && !r.policy.may_sleep(), "back: awake for the address");
        r.pass(WifiKeeper::kSettleMs);
        check(r.policy.may_sleep(), "and asleep again, not only after 25 s");
        r.pass(kRound);
        check(r.scans == 1, "no more scans");
        r.wifi = Wifi::kLost;
        r.event();
        check(r.scans == 2, "lost again later");
    }
    {
        Radio r;
        r.event();
        r.pass(SleepPolicy::kDelayMs + 1'000);
        r.wifi = Wifi::kLost;
        r.event();
        r.pass(WifiKeeper::kTryForMs - 1);
        check(!r.policy.may_sleep(), "awake for the whole try");
        r.pass(1);
        check(r.policy.may_sleep() && r.scans == 1, "then asleep");
        r.pass(SleepPolicy::kCheckEveryMs);
        check(r.scans == 2 && !r.policy.may_sleep(), "the next look tries again");
        r.pass(40 * (SleepPolicy::kCheckEveryMs + WifiKeeper::kTryForMs));
        check(r.scans >= 3 + 5 && r.scans <= 3 + 9, "away from home: seldom");
        const int before = r.scans;
        r.wifi = Wifi::kOff;
        r.event();
        r.pass(20 * kRound);
        check(r.scans == before && r.connected == 0, "Wi-Fi switched off: never");
    }
    {
        Radio r;  // the network goes at every sleep, for example without WoWLAN
        r.event();
        r.pass(SleepPolicy::kDelayMs);
        for (int i = 0; i < 60; ++i) {
            r.wifi = Wifi::kLost;
            r.event();
            r.pass(3'000);
            r.wifi = Wifi::kConnected;
            r.event();
            r.pass(WifiKeeper::kSettleMs + 1'000);
        }
        check(r.scans <= 13, "a network that never lasts does not keep the machine busy");
    }
    {
        Radio r;
        r.wifi = Wifi::kLost;
        r.event();
        r.pass(SleepPolicy::kDelayMs - 1);
        check(r.scans == 0, "not before it may sleep: the framework still looks");
        r.pass(1);
        check(r.scans == 1 && !r.policy.may_sleep(), "lost before the first sleep");
    }
    const std::string dir = "/tmp/w737-sleep-test-wlan";
    std::filesystem::create_directories(dir);
    const auto put = [&](const char* name, const char* text) { std::ofstream(dir + "/" + name) << text << "\n"; };
    check(w737::read_wifi(dir + "-none") == Wifi::kOff, "no wlan0");
    put("flags", "0x1002");
    put("operstate", "down");
    check(w737::read_wifi(dir) == Wifi::kOff, "wlan0 not up");
    put("flags", "0x1003");
    check(w737::read_wifi(dir) == Wifi::kLost, "up without a network");
    put("operstate", "dormant");
    check(w737::read_wifi(dir) == Wifi::kLost, "still in the handshake");
    put("operstate", "up");
    check(w737::read_wifi(dir) == Wifi::kConnected, "connected");
    std::filesystem::remove_all(dir);
}

}  // namespace

int main() {
    test_wifi();
    test_window();
    test_policy();
    test_gate();
    test_power();
    std::puts("w737_sleep_test: OK");
    return 0;
}
