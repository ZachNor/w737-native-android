// SPDX-License-Identifier: Apache-2.0
// Host test of w737_sleep_policy.h
#include "w737_sleep_policy.h"

#include <cstdio>
#include <filesystem>
#include <map>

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

}  // namespace

int main() {
    test_policy();
    test_power();
    std::puts("w737_sleep_test: OK");
    return 0;
}
