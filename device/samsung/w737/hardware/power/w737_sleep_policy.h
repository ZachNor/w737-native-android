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

}  // namespace w737
