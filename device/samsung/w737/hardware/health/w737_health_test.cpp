// SPDX-License-Identifier: Apache-2.0
// Host self-test for w737_health_info.h with a fake /sys/class/power_supply, run by
// tools/phase2a/build-vendor-img.sh.

#include <cstdint>
#include <string>

// Stand-ins for the generated AIDL types, limited to what w737_health_info.h uses.
namespace aidl::android::hardware::health {
enum class BatteryCapacityLevel { UNSUPPORTED = -1, UNKNOWN, CRITICAL, LOW, NORMAL, HIGH, FULL };
enum class BatteryChargingPolicy { DEFAULT = 1 };
enum class BatteryChargingState { NORMAL = 1 };
enum class BatteryHealth {
    UNKNOWN = 1, GOOD, OVERHEAT, DEAD, OVER_VOLTAGE, UNSPECIFIED_FAILURE, COLD
};
enum class BatteryStatus { UNKNOWN = 1, CHARGING, DISCHARGING, NOT_CHARGING, FULL };
struct HealthInfo {
    static constexpr int64_t BATTERY_CHARGE_TIME_TO_FULL_NOW_SECONDS_UNSUPPORTED = -1;
    bool chargerAcOnline, chargerUsbOnline, chargerWirelessOnline;
    int32_t maxChargingCurrentMicroamps, maxChargingVoltageMicrovolts;
    BatteryStatus batteryStatus;
    BatteryHealth batteryHealth;
    bool batteryPresent;
    int32_t batteryLevel, batteryVoltageMillivolts, batteryTemperatureTenthsCelsius;
    int32_t batteryCurrentMicroamps, batteryCycleCount, batteryFullChargeUah;
    int32_t batteryChargeCounterUah, batteryCurrentAverageMicroamps;
    int32_t batteryFullChargeDesignCapacityUah;
    std::string batteryTechnology;
    BatteryCapacityLevel batteryCapacityLevel;
    int64_t batteryChargeTimeToFullNowSeconds;
    BatteryChargingState chargingState;
    BatteryChargingPolicy chargingPolicy;
};
}  // namespace aidl::android::hardware::health

#include "w737_health_info.h"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <map>

namespace {

namespace fs = std::filesystem;
using w737::BatteryCapacityLevel;
using w737::BatteryStatus;
using w737::HealthInfo;
using Attributes = std::map<std::string, std::string>;

int failures = 0;

void check(bool ok, const char* what) {
    if (!ok) {
        std::fprintf(stderr, "w737_health_test: FAIL: %s\n", what);
        ++failures;
    }
}

// Writes every attribute with the trailing newline that sysfs adds.
class FakeSysfs {
public:
    FakeSysfs()
        : root_(fs::temp_directory_path() /
                ("w737-health-test-" +
                 std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()))) {
        fs::create_directories(root_);
    }
    ~FakeSysfs() {
        std::error_code ignored;
        fs::remove_all(root_, ignored);
    }
    void add(const std::string& name, const Attributes& attributes) {
        fs::create_directories(root_ / name);
        for (const auto& [key, value] : attributes) {
            std::ofstream(root_ / name / key, std::ios::binary) << value << "\n";
        }
    }
    HealthInfo read() const { return w737::collect_health_info(root_.string()); }

private:
    const fs::path root_;
};

Attributes system_battery(int level, const char* status = "Discharging") {
    return {{"type", "Battery"},        {"present", "1"}, {"capacity", std::to_string(level)},
            {"voltage_now", "8215000"}, {"temp", "298"},  {"status", status}};
}

// What hid-playstation reports for a DualShock 4 below 10 %.
const Attributes kGamepad = {{"type", "Battery"}, {"scope", "Device"}, {"present", "1"},
                             {"capacity", "5"},   {"status", "Discharging"}};

void test_peripherals_are_ignored() {
    // Names on both sides of the system battery, because the directory order is not defined.
    FakeSysfs sysfs;
    sysfs.add("ps-controller-battery-test", kGamepad);
    sysfs.add("a-controller-battery-test", kGamepad);
    sysfs.add("sbs-7-000b", system_battery(90));
    sysfs.add("z-controller-battery-test", kGamepad);
    sysfs.add("peripheral-usb", {{"type", "USB"}, {"scope", "Device"}, {"online", "1"}});
    sysfs.add("peripheral-mains", {{"type", "Mains"}, {"scope", "Device"}, {"online", "1"}});
    sysfs.add("peripheral-wireless", {{"type", "Wireless"}, {"scope", "Device"}, {"online", "1"}});
    const HealthInfo info = sysfs.read();
    check(info.batteryLevel == 90, "the level is the system battery's");
    check(info.batteryVoltageMillivolts == 8215, "the voltage is the system battery's");
    check(info.batteryTemperatureTenthsCelsius == 298, "the temperature is the system battery's");
    check(info.batteryStatus == BatteryStatus::DISCHARGING, "the status is the system battery's");
    check(!info.chargerUsbOnline && !info.chargerAcOnline && !info.chargerWirelessOnline,
          "a peripheral's charger does not charge the system");

    FakeSysfs only_gamepad;
    only_gamepad.add("ps-controller-battery-test", kGamepad);
    check(only_gamepad.read().batteryLevel == 100,
          "a gamepad alone leaves the fallback for systems without a battery");
}

void test_system_supplies_are_kept() {
    for (const char* scope : {"", "System", "Unknown"}) {  // "": no scope file
        Attributes battery = system_battery(42, "Charging");
        Attributes usb = {{"type", "USB"}, {"online", "1"}, {"current_max", "2000000"}};
        if (*scope) battery["scope"] = usb["scope"] = scope;
        FakeSysfs sysfs;
        sysfs.add("sbs-7-000b", battery);
        sysfs.add("gb2-typec0", usb);
        const HealthInfo info = sysfs.read();
        check(info.batteryLevel == 42 && info.batteryStatus == BatteryStatus::CHARGING,
              "a battery with system scope or none is used");
        check(info.chargerUsbOnline && info.maxChargingCurrentMicroamps == 2000000,
              "a charger with system scope or none is used");
    }
}

void test_sysfs_values_are_trimmed() {
    FakeSysfs sysfs;
    Attributes gamepad = kGamepad;
    gamepad["scope"] = "Device \t\r";
    sysfs.add("ps-controller-battery-test", gamepad);
    sysfs.add("sbs-7-000b", system_battery(90));
    check(sysfs.read().batteryLevel == 90, "trailing whitespace does not hide the scope");
}

void test_shutdown_is_left_to_android() {
    for (int level = 0; level <= 100; ++level) {
        for (const char* status : {"Discharging", "Charging", "Not charging", "Full"}) {
            FakeSysfs sysfs;
            sysfs.add("sbs-7-000b", system_battery(level, status));
            const HealthInfo info = sysfs.read();
            check(info.batteryLevel == level, "the level is passed on unchanged");
            check(info.batteryCapacityLevel == BatteryCapacityLevel::UNSUPPORTED,
                  "no capacity level is derived from the percentage");
        }
    }
    check(FakeSysfs().read().batteryCapacityLevel == BatteryCapacityLevel::UNSUPPORTED,
          "the fallback without a battery has no capacity level either");
}

}  // namespace

int main() {
    test_peripherals_are_ignored();
    test_system_supplies_are_kept();
    test_sysfs_values_are_trimmed();
    test_shutdown_is_left_to_android();
    if (failures) {
        std::fprintf(stderr, "w737_health_test: %d check(s) FAILED\n", failures);
        return 1;
    }
    std::printf("w737_health_test: OK\n");
    return 0;
}
