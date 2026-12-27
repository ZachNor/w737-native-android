// SPDX-License-Identifier: Apache-2.0
// Holds the kernel wake lock w737_no_deep_suspend and lets go of it when w737_sleep_policy.h allows deep sleep. Android
// then suspends by itself as soon as nobody else holds a wake lock (music, downloads, alarms do). init takes the same
// lock at boot, so without this service the tablet never sleeps deeply. It does nothing unless
// persist.vendor.w737.autosleep is 1. For tests, debug.w737.autosleep_s = 60 to 7200 allows it for so many seconds; that
// property does not survive a reboot.
//
// The light HAL writes bl_power, which inotify reports; chargers come as uevents of the kernel. The timer also runs, and
// wakes the machine, during deep sleep. Log: logcat -s w737_sleep
//
// "w737-sleep-service net <seconds>", as root, is the safety net of the test: an RTC alarm of its own, so many seconds
// ahead, set again after every wake. The kernel tells about a wake as a jump of the real time clock.
#include <android/log.h>
#include <fcntl.h>
#include <linux/netlink.h>
#include <linux/rtnetlink.h>
#include <signal.h>
#include <sys/epoll.h>
#include <sys/inotify.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/system_properties.h>
#include <sys/timerfd.h>
#include <time.h>
#include <unistd.h>

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <string>

#include "../health/w737_health_monitor.h"
#include "w737_sleep_policy.h"

#define LOG(level, ...) __android_log_print(ANDROID_LOG_##level, "w737_sleep", __VA_ARGS__)

namespace {

constexpr const char* kBacklightPower = "/sys/class/backlight/w737_bl/bl_power";  // 0 = on, 4 = off
constexpr const char* kPowerSupplies = "/sys/class/power_supply";
constexpr const char* kWlan = "/sys/class/net/wlan0";
constexpr const char* kWifiLost = "vendor.w737.sleep_wifi_lost";  // see w737-sleep.rc
constexpr const char* kWifiBack = "vendor.w737.sleep_wifi_back";
constexpr char kLockName[] = "w737_no_deep_suspend";

int64_t now_ms() {
    timespec ts{};
    clock_gettime(CLOCK_BOOTTIME, &ts);
    return static_cast<int64_t>(ts.tv_sec) * 1000 + ts.tv_nsec / 1'000'000;
}

bool write_lock(const char* file) {
    const int fd = open(file, O_WRONLY | O_CLOEXEC);
    const bool ok = fd >= 0 && write(fd, kLockName, strlen(kLockName)) == static_cast<ssize_t>(strlen(kLockName));
    if (!ok) LOG(ERROR, "%s: %s", file, strerror(errno));
    if (fd >= 0) close(fd);
    return ok;
}
bool stay_awake() { return write_lock("/sys/power/wake_lock"); }

class LinuxKernel : public w737::SleepGate::Kernel {
public:
    explicit LinuxKernel(int timer) : timer_(timer) {}

    int64_t now_ms() override { return ::now_ms(); }
    bool set_alarm(int64_t at_ms) override {
        itimerspec when{};
        if (at_ms >= 0) {
            when.it_value.tv_sec = static_cast<time_t>(at_ms / 1000);
            when.it_value.tv_nsec = static_cast<long>(at_ms % 1000) * 1'000'000;
        }
        if (timerfd_settime(timer_, TFD_TIMER_ABSTIME, &when, nullptr) == 0) return true;
        LOG(ERROR, "cannot set the alarm: %s", strerror(errno));
        return false;
    }
    bool alarm_pending() override {
        itimerspec left{};
        return timerfd_gettime(timer_, &left) == 0 && (left.it_value.tv_sec > 0 || left.it_value.tv_nsec > 0);
    }
    bool stay_awake() override { return ::stay_awake(); }
    bool allow_sleep() override { return write_lock("/sys/power/wake_unlock"); }

private:
    const int timer_;
};

[[noreturn]] void disabled(const char* why) {
    stay_awake();
    LOG(WARN, "%s: deep sleep stays off", why);
    for (;;) pause();  // init would start us again and again
}

std::string property(const char* name) {
    char value[PROP_VALUE_MAX] = {};
    __system_property_get(name, value);
    return value;
}

// Tests can shorten the times; anything out of range means the normal one
int64_t seconds_property(const char* name, int64_t min_s, int64_t normal_ms) {
    const long value = strtol(property(name).c_str(), nullptr, 10);
    return value >= min_s && value * 1000 <= normal_ms ? value * 1000 : normal_ms;
}

bool screen_is_on(int fd) {
    char text[16]{};
    return pread(fd, text, sizeof(text) - 1, 0) <= 0 || atoi(text) == 0;
}

bool watch(int epoll, int fd) {
    epoll_event event{};
    // EPOLLWAKEUP: no sleep between the event and our answer to it
    event.events = EPOLLIN | EPOLLWAKEUP;
    event.data.fd = fd;
    return epoll_ctl(epoll, EPOLL_CTL_ADD, fd, &event) == 0;
}

bool drain(int fd) {
    char buffer[4096];
    bool any = false;
    while (read(fd, buffer, sizeof(buffer)) > 0) any = true;
    return any;
}

// Tells when a network interface changes, so also when wlan0 loses its network
int open_link_socket() {
    const int fd = socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC | SOCK_NONBLOCK, NETLINK_ROUTE);
    sockaddr_nl address{};
    address.nl_family = AF_NETLINK;
    address.nl_groups = RTMGRP_LINK;
    if (fd >= 0 && bind(fd, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0) return fd;
    LOG(ERROR, "no link events: %s", strerror(errno));
    if (fd >= 0) close(fd);
    return -1;
}

bool set_rtc_alarm(const std::string& seconds) {
    // The driver takes a new alarm only when there is none. The machine cannot sleep in between, see run_net()
    for (const std::string& text : {std::string("0"), "+" + seconds}) {
        const int fd = open("/sys/class/rtc/rtc0/wakealarm", O_WRONLY | O_CLOEXEC);
        const bool ok = fd >= 0 && write(fd, text.c_str(), text.size()) == static_cast<ssize_t>(text.size());
        if (!ok) LOG(ERROR, "net: wakealarm %s: %s", text.c_str(), strerror(errno));
        if (fd >= 0) close(fd);
        if (!ok) return false;
    }
    return true;
}

int run_net(const char* text) {
    const long seconds = strtol(text, nullptr, 10);
    if (seconds < 60 || seconds > 600) return 2;
    prctl(PR_SET_PDEATHSIG, SIGKILL);
    const int clock = timerfd_create(CLOCK_REALTIME, TFD_CLOEXEC | TFD_NONBLOCK);
    const int epoll = epoll_create1(EPOLL_CLOEXEC);
    itimerspec never{};
    never.it_value.tv_sec = 0x7fffffff;
    if (clock < 0 || epoll < 0 ||
        timerfd_settime(clock, TFD_TIMER_ABSTIME | TFD_TIMER_CANCEL_ON_SET, &never, nullptr) != 0 || !watch(epoll, clock)) {
        LOG(ERROR, "net: %s", strerror(errno));
        return 1;
    }
    for (;;) {
        if (!set_rtc_alarm(std::to_string(seconds))) return 1;
        // EPOLLWAKEUP (watch) keeps the machine awake from the jump of the clock until we wait here again
        epoll_event event{};
        if (epoll_wait(epoll, &event, 1, -1) < 0 && errno != EINTR) return 1;
        uint64_t ticks = 0;
        if (read(clock, &ticks, sizeof(ticks)) < 0 && errno != ECANCELED && errno != EAGAIN) return 1;
    }
}

}  // namespace

int main(int argc, char** argv) {
    if (argc == 3 && strcmp(argv[1], "net") == 0) return run_net(argv[2]);
    if (!stay_awake()) return 1;
    const w737::TestWindow test(property("debug.w737.autosleep_s"), now_ms());
    if (!test.active() && property("persist.vendor.w737.autosleep") != "1") {
        disabled("persist.vendor.w737.autosleep is not 1");
    }

    const int backlight = open(kBacklightPower, O_RDONLY | O_CLOEXEC);
    if (backlight < 0) disabled("no backlight");
    const int screen_events = inotify_init1(IN_CLOEXEC | IN_NONBLOCK);
    if (screen_events < 0 || inotify_add_watch(screen_events, kBacklightPower, IN_MODIFY) < 0) disabled("no inotify");
    const int power_events = w737::open_uevent_socket();
    if (power_events < 0) disabled("no uevents");
    const int timer = timerfd_create(CLOCK_BOOTTIME_ALARM, TFD_CLOEXEC | TFD_NONBLOCK);
    if (timer < 0) disabled("no alarm timer");
    const int link_events = open_link_socket();
    const int epoll = epoll_create1(EPOLL_CLOEXEC);
    if (epoll < 0 || !watch(epoll, screen_events) || !watch(epoll, power_events) || !watch(epoll, timer) ||
        (link_events >= 0 && !watch(epoll, link_events))) {
        disabled("no epoll");
    }

    const int64_t delay = seconds_property("debug.w737.sleep_delay_s", 10, w737::SleepPolicy::kDelayMs);
    const int64_t check = seconds_property("debug.w737.sleep_check_s", 20, w737::SleepPolicy::kCheckEveryMs);
    w737::SleepPolicy policy(delay, check);
    LOG(INFO, "ready: deep sleep %d s after screen off on battery, charger check every %d s",
        static_cast<int>(delay / 1000), static_cast<int>(check / 1000));
    if (test.active()) LOG(WARN, "TEST: over in %d s", static_cast<int>((test.limit(-1) - now_ms()) / 1000));

    // Only for the timed test: sleep although a charger is plugged in, when nobody is there to unplug it
    const bool any_power = test.active() && property("debug.w737.sleep_with_charger") == "1";
    if (any_power) LOG(WARN, "TEST: a charger does not count");

    LinuxKernel kernel(timer);
    w737::SleepGate gate(kernel);
    w737::WifiKeeper keeper;
    int wifi_requests = 0;
    bool wowlan_off = true;  // or not known: switch it on once there is a network
    bool touched = false;
    std::string last_state;
    for (;;) {
        if (test.over(now_ms())) disabled("the test is over");
        const bool screen_on = screen_is_on(backlight);
        const w737::Power power = any_power ? w737::Power::kBattery : w737::read_power(kPowerSupplies);
        policy.update(screen_on, power, touched, now_ms());
        touched = false;

        const std::string state = std::string("screen ") + (screen_on ? "on" : "off") + ", " + w737::to_string(power);
        if (state != last_state) LOG(INFO, "%s", state.c_str());
        last_state = state;
        const w737::Wifi wifi = w737::read_wifi(kWlan);
        const auto action = keeper.update(policy.allowed(), policy.checking(), wifi, now_ms());
        if (action != w737::WifiKeeper::Action::kNone) policy.stay_until(keeper.busy_until());
        const bool lost = action == w737::WifiKeeper::Action::kScan;
        if (lost || (wowlan_off && wifi == w737::Wifi::kConnected)) {
            wowlan_off = lost;
            LOG(INFO, "%s", lost ? "Wi-Fi lost: asking for a scan" : "Wi-Fi connected: WoWLAN on");
            // The number makes every request a change of the property
            const char* name = lost ? kWifiLost : kWifiBack;
            if (__system_property_set(name, std::to_string(++wifi_requests).c_str()) != 0) LOG(ERROR, "cannot set %s", name);
        }
        const bool allow = policy.may_sleep();
        const int64_t at = test.limit(policy.next_update());
        if (allow != gate.released()) {
            const char* what = allow ? "deep sleep allowed" : policy.checking() ? "awake to look for a charger" : "awake";
            LOG(INFO, "%s, alarm in %d s", what, at < 0 ? -1 : static_cast<int>((at - now_ms()) / 1000));
        }
        const auto result = gate.apply(allow, at);
        if (result == w737::SleepGate::Result::kBroken) disabled("the alarm does not work");
        if (result == w737::SleepGate::Result::kRetry) LOG(INFO, "awake, looking again");

        epoll_event events[4];
        const int n = epoll_wait(epoll, events, 4, -1);
        if (n < 0 && errno != EINTR) disabled("epoll");
        for (int i = 0; i < n; ++i) {
            const int fd = events[i].data.fd;
            if (fd == power_events) {
                w737::read_power_supply_events(fd);
            } else if (drain(fd) && fd == screen_events) {
                touched = true;
            }
        }
    }
}
