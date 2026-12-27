// SPDX-License-Identifier: Apache-2.0
// When the tablet may sleep deeply (s2idle): only after the screen was off and the tablet ran from its battery for the
// whole delay. Everything that is not certain counts as a reason to stay awake. No clocks and no Android headers.
#pragma once

#include <dirent.h>

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <optional>
#include <string>

namespace w737 {

enum class Power { kBattery, kExternal, kUnknown };

inline const char* to_string(Power power) {
    switch (power) {
    case Power::kBattery: return "battery";
    case Power::kExternal: return "charger";
    case Power::kUnknown: break;
    }
    return "unknown";
}

inline std::optional<std::string> read_line(const std::string& path) {
    std::ifstream file(path);
    std::string line;
    if (!std::getline(file, line)) return std::nullopt;
    while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
    return line;
}

inline std::optional<long> read_number(const std::string& path) {
    const auto line = read_line(path);
    if (!line || line->empty()) return std::nullopt;
    char* end = nullptr;
    errno = 0;
    const long value = std::strtol(line->c_str(), &end, 10);
    if (errno != 0 || *end != '\0') return std::nullopt;
    return value;
}

// "Battery" only if both USB-C ports say that no charger is there and the battery itself is being drained.
inline Power read_power(const std::string& root) {
    constexpr int kPorts = 2;  // gb2-typec0 and gb2-typec1
    DIR* dir = ::opendir(root.c_str());
    if (dir == nullptr) return Power::kUnknown;
    int ports = 0;
    bool external = false;
    bool draining = false;
    bool uncertain = false;
    while (const dirent* entry = ::readdir(dir)) {
        if (entry->d_name[0] == '.') continue;
        const std::string base = root + "/" + entry->d_name;
        // Batteries and chargers of peripherals (gamepad, mouse, pen) do not power this system
        if (read_line(base + "/scope").value_or("") == "Device") continue;
        const auto type = read_line(base + "/type");
        if (!type) {
            uncertain = true;
        } else if (*type == "Battery") {
            const std::string status = read_line(base + "/status").value_or("");
            if (status == "Charging") external = true;
            // After unplugging, a full battery says "Full" for a while
            const bool stale = status == "Full" || status == "Not charging";
            if (status == "Discharging" || (stale && read_number(base + "/current_now").value_or(0) < 0)) draining = true;
        } else {
            const auto online = read_number(base + "/online");
            if (!online) {
                uncertain = true;
            } else if (*online != 0) {
                external = true;
            }
            if (std::string(entry->d_name).rfind("gb2-typec", 0) == 0) ++ports;
        }
    }
    ::closedir(dir);
    if (external) return Power::kExternal;
    return !uncertain && draining && ports == kPorts ? Power::kBattery : Power::kUnknown;
}

class SleepPolicy {
public:
    static constexpr int64_t kDelayMs = 600'000;
    // The USB-C driver does not wake the machine for a charger, and it needs up to 4 s to report one. So a sleeping
    // machine wakes up now and then to look.
    static constexpr int64_t kCheckEveryMs = 300'000;
    static constexpr int64_t kCheckForMs = 6'000;
    static constexpr int64_t kUnknownRetryMs = 60'000;

    explicit SleepPolicy(int64_t delay_ms = kDelayMs, int64_t check_every_ms = kCheckEveryMs)
        : delay_ms_(delay_ms), check_every_ms_(check_every_ms) {}

    // Call it with the state read just now, after every event and when the timer runs out. screen_touched: the screen
    // was switched since the last call, even if it is off again.
    void update(bool screen_on, Power power, bool screen_touched, int64_t now) {
        screen_on_ = screen_on;
        power_ = power;
        now_ = now;
        if (screen_on || power != Power::kBattery) {
            waiting_ = false;
            allowed_ = false;
            return;
        }
        if (!waiting_ || screen_touched) {
            waiting_ = true;
            allowed_ = false;
            since_ = now;
        }
        if (!allowed_) {
            if (now - since_ < delay_ms_) return;
            allowed_ = true;
            next_check_ = now + check_every_ms_;
            check_until_ = now;
        } else if (now >= next_check_) {
            check_until_ = now + kCheckForMs;
            next_check_ = check_until_ + check_every_ms_;
        }
    }

    // While it may sleep: stay awake until this time from now on, instead of the normal end of a look around
    void stay_until(int64_t until) {
        if (!allowed_) return;
        check_until_ = std::max(until, now_);
        next_check_ = check_until_ + check_every_ms_;
    }

    bool allowed() const { return allowed_; }
    bool may_sleep() const { return allowed_ && now_ >= check_until_; }
    bool checking() const { return allowed_ && now_ < check_until_; }

    // Time of the next update() without an event, or -1
    int64_t next_update() const {
        if (waiting_ && !allowed_) return since_ + delay_ms_;
        if (allowed_) return now_ < check_until_ ? check_until_ : next_check_;
        return !screen_on_ && power_ == Power::kUnknown ? now_ + kUnknownRetryMs : -1;
    }

private:
    const int64_t delay_ms_;
    const int64_t check_every_ms_;
    bool screen_on_ = true;
    Power power_ = Power::kUnknown;
    int64_t now_ = 0;
    bool waiting_ = false;  // the screen is off and the tablet runs from its battery, since since_
    bool allowed_ = false;
    int64_t since_ = 0;
    int64_t next_check_ = 0;
    int64_t check_until_ = 0;
};

enum class Wifi { kOff, kLost, kConnected };

// wlan0: off if it is not there or not up, lost if it is up without a network
inline Wifi read_wifi(const std::string& wlan) {
    const auto flags = read_line(wlan + "/flags");
    if (!flags || (std::strtol(flags->c_str(), nullptr, 16) & 1) == 0) return Wifi::kOff;
    return read_line(wlan + "/operstate").value_or("") == "up" ? Wifi::kConnected : Wifi::kLost;
}

// Android only looks for a lost network while the screen is on: with the screen off it wants a scheduled scan (PNO),
// which ath10k does not have. So the sleep service asks for a normal scan when the network is lost and whenever the
// machine wakes up to look around, and stays awake for a moment. Away from home this must not cost much: after
// kFastTries only every kSlowEvery-th time.
class WifiKeeper {
public:
    static constexpr int64_t kTryForMs = 25'000;
    static constexpr int64_t kSettleMs = 3'000;
    static constexpr int kFastTries = 3;
    static constexpr int kSlowEvery = 6;

    enum class Action { kNone, kScan, kConnected };

    // Call it after SleepPolicy::update(). looking: the machine may sleep and is awake to look around. If the result is
    // not kNone, stay awake until busy_until().
    Action update(bool may_sleep_at_all, bool looking, Wifi wifi, int64_t now) {
        if (!may_sleep_at_all) {
            *this = WifiKeeper();
            return Action::kNone;
        }
        const bool new_look = looking && !looking_;
        looking_ = looking;
        if (wifi != Wifi::kLost) {
            // Only a network that lasted until the next look counts: one that is lost at every sleep must not keep the
            // machine busy
            if (new_look && !lost_) tries_ = 0;
            const bool back = lost_ && wifi == Wifi::kConnected;
            lost_ = false;
            if (!back) return Action::kNone;
            busy_until_ = now + kSettleMs;
            return Action::kConnected;
        }
        const bool just_lost = !lost_;
        lost_ = true;
        if (!just_lost && !new_look) return Action::kNone;
        ++tries_;
        if (tries_ > kFastTries && tries_ % kSlowEvery != 0) return Action::kNone;
        looking_ = true;
        busy_until_ = now + kTryForMs;
        return Action::kScan;
    }

    int64_t busy_until() const { return busy_until_; }

private:
    bool looking_ = false;
    bool lost_ = false;
    int tries_ = 0;
    int64_t busy_until_ = 0;
};

// Automatic deep sleep for a limited time, for tests. The text is the property debug.w737.autosleep_s: 60 to 7200 s.
class TestWindow {
public:
    static constexpr long kMaxSeconds = 7200;

    TestWindow(const std::string& seconds, int64_t now_ms) {
        const bool digits = !seconds.empty() && seconds.size() <= 4 &&
                            seconds.find_first_not_of("0123456789") == std::string::npos;
        const long value = digits ? std::strtol(seconds.c_str(), nullptr, 10) : 0;
        if (value >= 60 && value <= kMaxSeconds) end_ms_ = now_ms + value * 1000;
    }
    bool active() const { return end_ms_ >= 0; }
    bool over(int64_t now_ms) const { return active() && now_ms >= end_ms_; }
    // The next alarm (-1: none) must not be later than the end of the test.
    int64_t limit(int64_t at_ms) const { return !active() ? at_ms : at_ms < 0 ? end_ms_ : std::min(at_ms, end_ms_); }

private:
    int64_t end_ms_ = -1;
};

// Keeps the alarm and the wake lock in the only safe order. Android suspends within a millisecond after the lock is
// gone and may freeze this process before its next line, so the alarm that wakes the machine must be running by then.
class SleepGate {
public:
    static constexpr int64_t kLockRetryMs = 5'000;

    class Kernel {
    public:
        virtual ~Kernel() = default;
        virtual int64_t now_ms() = 0;
        virtual bool set_alarm(int64_t at_ms) = 0;  // -1: no alarm. A time that has passed fires at once
        virtual bool alarm_pending() = 0;           // asks the kernel; false as well after the alarm fired
        virtual bool stay_awake() = 0;              // takes the lock; again is no harm
        virtual bool allow_sleep() = 0;
    };

    enum class Result {
        kOk,
        kRetry,   // awake for now; an alarm runs or has just fired, so the next round comes by itself
        kBroken,  // the alarm does not work: deep sleep must stay off
    };

    // The lock must be held when this starts
    explicit SleepGate(Kernel& kernel) : kernel_(kernel) {}

    Result apply(bool allow, int64_t next_update_ms) {
        if (!allow) {
            if (!take_lock()) {
                // The machine can still sleep, so it must not lose its alarm
                kernel_.set_alarm(kernel_.now_ms() + kLockRetryMs);
                return Result::kRetry;
            }
            return kernel_.set_alarm(next_update_ms) ? Result::kOk : Result::kBroken;
        }
        const bool alarm_set = next_update_ms >= 0 && kernel_.set_alarm(next_update_ms);
        if (alarm_set && kernel_.alarm_pending()) {
            if (!released_) released_ = kernel_.allow_sleep();
            return Result::kOk;
        }
        take_lock();
        // Another event came just before the alarm was due, and it fired while we set it again: nothing is wrong
        return alarm_set && kernel_.now_ms() >= next_update_ms ? Result::kRetry : Result::kBroken;
    }

    bool released() const { return released_; }

private:
    bool take_lock() {
        if (released_ && kernel_.stay_awake()) released_ = false;
        return !released_;
    }

    Kernel& kernel_;
    bool released_ = false;
};

}  // namespace w737
