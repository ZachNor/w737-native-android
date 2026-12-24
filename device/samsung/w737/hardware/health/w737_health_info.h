// SPDX-License-Identifier: Apache-2.0
// Builds HealthInfo from /sys/class/power_supply for w737_health_service.cpp.
//
// Include the AIDL health types first: w737_health_test.cpp checks this code on the build host,
// where it declares plain stand-ins for them.

#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <dirent.h>
#include <fstream>
#include <optional>
#include <string>

namespace w737 {

using ::aidl::android::hardware::health::BatteryCapacityLevel;
using ::aidl::android::hardware::health::BatteryChargingPolicy;
using ::aidl::android::hardware::health::BatteryChargingState;
using ::aidl::android::hardware::health::BatteryHealth;
using ::aidl::android::hardware::health::BatteryStatus;
using ::aidl::android::hardware::health::HealthInfo;

constexpr const char* kPowerSupplyRoot = "/sys/class/power_supply";

inline std::string trim_copy(std::string s) {
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ' || s.back() == '\t')) {
        s.pop_back();
    }
    size_t start = 0;
    while (start < s.size() && (s[start] == ' ' || s[start] == '\t')) {
        ++start;
    }
    return s.substr(start);
}

inline std::optional<std::string> read_sysfs_str(const std::string& path) {
    std::ifstream f(path);
    if (!f.is_open()) {
        return std::nullopt;
    }
    std::string line;
    if (!std::getline(f, line)) {
        return std::nullopt;
    }
    return trim_copy(line);
}

inline int32_t read_sysfs_i32(const std::string& path, int32_t fallback) {
    auto s = read_sysfs_str(path);
    if (!s || s->empty()) {
        return fallback;
    }
    char* end = nullptr;
    long v = std::strtol(s->c_str(), &end, 10);
    if (end == s->c_str() || *end != '\0') {
        return fallback;
    }
    return static_cast<int32_t>(v);
}

inline BatteryStatus parse_battery_status(const std::string& s) {
    if (s == "Charging") {
        return BatteryStatus::CHARGING;
    }
    if (s == "Discharging") {
        return BatteryStatus::DISCHARGING;
    }
    if (s == "Not charging") {
        return BatteryStatus::NOT_CHARGING;
    }
    if (s == "Full") {
        return BatteryStatus::FULL;
    }
    return BatteryStatus::UNKNOWN;
}

inline BatteryHealth parse_battery_health(const std::string& s) {
    if (s == "Good") {
        return BatteryHealth::GOOD;
    }
    if (s == "Overheat") {
        return BatteryHealth::OVERHEAT;
    }
    if (s == "Dead") {
        return BatteryHealth::DEAD;
    }
    if (s == "Over voltage") {
        return BatteryHealth::OVER_VOLTAGE;
    }
    if (s == "Cold") {
        return BatteryHealth::COLD;
    }
    if (s == "Unspecified failure") {
        return BatteryHealth::UNSPECIFIED_FAILURE;
    }
    return BatteryHealth::GOOD;
}

inline BatteryCapacityLevel level_to_capacity_enum(int32_t level, BatteryStatus status) {
    if (status == BatteryStatus::FULL || level >= 100) {
        return BatteryCapacityLevel::FULL;
    }
    if (level <= 5) {
        return BatteryCapacityLevel::CRITICAL;
    }
    if (level <= 15) {
        return BatteryCapacityLevel::LOW;
    }
    if (level >= 85) {
        return BatteryCapacityLevel::HIGH;
    }
    return BatteryCapacityLevel::NORMAL;
}

inline HealthInfo collect_health_info(const std::string& root = kPowerSupplyRoot) {
    HealthInfo info{};
    info.batteryHealth = BatteryHealth::GOOD;
    info.batteryStatus = BatteryStatus::UNKNOWN;
    info.batteryTechnology = "Li-ion";
    info.batteryChargeTimeToFullNowSeconds = HealthInfo::BATTERY_CHARGE_TIME_TO_FULL_NOW_SECONDS_UNSUPPORTED;
    info.chargingPolicy = BatteryChargingPolicy::DEFAULT;
    info.chargingState = BatteryChargingState::NORMAL;
    info.batteryCapacityLevel = BatteryCapacityLevel::UNKNOWN;

    bool found_battery = false;
    DIR* dir = ::opendir(root.c_str());
    if (dir != nullptr) {
        struct dirent* ent = nullptr;
        while ((ent = ::readdir(dir)) != nullptr) {
            if (ent->d_name[0] == '.') {
                continue;
            }
            const std::string base = root + "/" + ent->d_name;
            // Batteries and chargers of peripherals (gamepad, mouse, stylus) do not power this system.
            if (read_sysfs_str(base + "/scope").value_or("") == "Device") {
                continue;
            }
            auto type_opt = read_sysfs_str(base + "/type");
            if (!type_opt) {
                continue;
            }
            const std::string& ptype = *type_opt;
            if (ptype == "USB" || ptype == "USB_PD" || ptype == "USB_DCP" || ptype == "USB_CDP") {
                if (read_sysfs_i32(base + "/online", 0) != 0) {
                    info.chargerUsbOnline = true;
                    info.maxChargingCurrentMicroamps =
                            std::max(info.maxChargingCurrentMicroamps,
                                     read_sysfs_i32(base + "/current_max", 3000000));
                    info.maxChargingVoltageMicrovolts =
                            std::max(info.maxChargingVoltageMicrovolts,
                                     read_sysfs_i32(base + "/voltage_now", 5000000));
                }
            } else if (ptype == "Mains") {
                if (read_sysfs_i32(base + "/online", 0) != 0) {
                    info.chargerAcOnline = true;
                }
            } else if (ptype == "Wireless") {
                if (read_sysfs_i32(base + "/online", 0) != 0) {
                    info.chargerWirelessOnline = true;
                }
            } else if (ptype == "Battery" && !found_battery) {
                found_battery = true;
                info.batteryPresent = read_sysfs_i32(base + "/present", 1) != 0;
                info.batteryLevel = std::clamp(read_sysfs_i32(base + "/capacity", 50), 0, 100);
                if (auto st = read_sysfs_str(base + "/status")) {
                    info.batteryStatus = parse_battery_status(*st);
                } else {
                    info.batteryStatus = BatteryStatus::DISCHARGING;
                }
                if (auto hl = read_sysfs_str(base + "/health")) {
                    info.batteryHealth = parse_battery_health(*hl);
                }
                info.batteryVoltageMillivolts = read_sysfs_i32(base + "/voltage_now", 7500000) / 1000;
                info.batteryTemperatureTenthsCelsius = read_sysfs_i32(base + "/temp", 250);
                info.batteryCurrentMicroamps = read_sysfs_i32(base + "/current_now", 0);
                info.batteryCurrentAverageMicroamps =
                        read_sysfs_i32(base + "/current_avg", info.batteryCurrentMicroamps);
                info.batteryFullChargeUah = read_sysfs_i32(base + "/charge_full", 5871000);
                info.batteryFullChargeDesignCapacityUah =
                        read_sysfs_i32(base + "/charge_full_design", info.batteryFullChargeUah);
                info.batteryChargeCounterUah = read_sysfs_i32(base + "/charge_now", 0);
                info.batteryCycleCount = read_sysfs_i32(base + "/cycle_count", 0);
                if (auto tech = read_sysfs_str(base + "/technology"); tech && !tech->empty()) {
                    info.batteryTechnology = *tech;
                }
                info.batteryCapacityLevel =
                        level_to_capacity_enum(info.batteryLevel, info.batteryStatus);
            }
        }
        ::closedir(dir);
    }

    if (!found_battery) {
        // QEMU / batteryless environment fallback so BatteryService initializes cleanly.
        info.chargerAcOnline = true;
        info.batteryPresent = true;
        info.batteryLevel = 100;
        info.batteryStatus = BatteryStatus::FULL;
        info.batteryHealth = BatteryHealth::GOOD;
        info.batteryVoltageMillivolts = 4200;
        info.batteryTemperatureTenthsCelsius = 250;
        info.batteryFullChargeUah = 5871000;
        info.batteryFullChargeDesignCapacityUah = 5871000;
        info.batteryChargeCounterUah = 5871000;
        info.batteryCapacityLevel = BatteryCapacityLevel::FULL;
    }

    if (info.batteryStatus == BatteryStatus::UNKNOWN) {
        info.batteryStatus = (info.chargerUsbOnline || info.chargerAcOnline)
                                     ? BatteryStatus::CHARGING
                                     : BatteryStatus::DISCHARGING;
    }
    return info;
}

}  // namespace w737
