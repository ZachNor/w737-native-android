// SPDX-License-Identifier: Apache-2.0
// Native Android 16 AIDL Health V3 Service for Samsung Galaxy Book2 (SM-W737PZ).
// Reads real SBS battery (/sys/class/power_supply/sbs-*) and USB-C Type-C PD supply
// (/sys/class/power_supply/gb2-typec*) nodes, with an AC/full fallback when no
// battery power_supply sysfs entry exists (e.g. QEMU smoke-test environment).

#include <aidl/android/hardware/health/BatteryCapacityLevel.h>
#include <aidl/android/hardware/health/BatteryChargingPolicy.h>
#include <aidl/android/hardware/health/BatteryChargingState.h>
#include <aidl/android/hardware/health/BatteryHealth.h>
#include <aidl/android/hardware/health/BatteryHealthData.h>
#include <aidl/android/hardware/health/BatteryPartStatus.h>
#include <aidl/android/hardware/health/BatteryStatus.h>
#include <aidl/android/hardware/health/BnHealth.h>
#include <aidl/android/hardware/health/DiskStats.h>
#include <aidl/android/hardware/health/HealthInfo.h>
#include <aidl/android/hardware/health/IHealthInfoCallback.h>
#include <aidl/android/hardware/health/StorageInfo.h>

#include <android/binder_manager.h>
#include <android/binder_process.h>
#include <android/binder_stability.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <dirent.h>
#include <fstream>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace {

using ::aidl::android::hardware::health::BatteryCapacityLevel;
using ::aidl::android::hardware::health::BatteryChargingPolicy;
using ::aidl::android::hardware::health::BatteryChargingState;
using ::aidl::android::hardware::health::BatteryHealth;
using ::aidl::android::hardware::health::BatteryHealthData;
using ::aidl::android::hardware::health::BatteryPartStatus;
using ::aidl::android::hardware::health::BatteryStatus;
using ::aidl::android::hardware::health::BnHealth;
using ::aidl::android::hardware::health::DiskStats;
using ::aidl::android::hardware::health::HealthInfo;
using ::aidl::android::hardware::health::IHealthInfoCallback;
using ::aidl::android::hardware::health::StorageInfo;

constexpr const char* kPowerSupplyRoot = "/sys/class/power_supply";

std::string trim_copy(std::string s) {
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ' || s.back() == '\t')) {
        s.pop_back();
    }
    size_t start = 0;
    while (start < s.size() && (s[start] == ' ' || s[start] == '\t')) {
        ++start;
    }
    return s.substr(start);
}

std::optional<std::string> read_sysfs_str(const std::string& path) {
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

int32_t read_sysfs_i32(const std::string& path, int32_t fallback) {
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

BatteryStatus parse_battery_status(const std::string& s) {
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

BatteryHealth parse_battery_health(const std::string& s) {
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

BatteryCapacityLevel level_to_capacity_enum(int32_t level, BatteryStatus status) {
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

HealthInfo collect_health_info() {
    HealthInfo info{};
    info.batteryHealth = BatteryHealth::GOOD;
    info.batteryStatus = BatteryStatus::UNKNOWN;
    info.batteryTechnology = "Li-ion";
    info.batteryChargeTimeToFullNowSeconds = HealthInfo::BATTERY_CHARGE_TIME_TO_FULL_NOW_SECONDS_UNSUPPORTED;
    info.chargingPolicy = BatteryChargingPolicy::DEFAULT;
    info.chargingState = BatteryChargingState::NORMAL;
    info.batteryCapacityLevel = BatteryCapacityLevel::UNKNOWN;

    bool found_battery = false;
    DIR* dir = ::opendir(kPowerSupplyRoot);
    if (dir != nullptr) {
        struct dirent* ent = nullptr;
        while ((ent = ::readdir(dir)) != nullptr) {
            if (ent->d_name[0] == '.') {
                continue;
            }
            const std::string base = std::string(kPowerSupplyRoot) + "/" + ent->d_name;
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

class W737Health final : public BnHealth {
public:
    ndk::ScopedAStatus registerCallback(const std::shared_ptr<IHealthInfoCallback>& in_callback) override {
        if (!in_callback) {
            return ndk::ScopedAStatus::fromExceptionCode(EX_NULL_POINTER);
        }
        const HealthInfo snapshot = collect_health_info();
        {
            std::lock_guard<std::mutex> lk(mu_);
            last_info_ = snapshot;
            callbacks_.push_back(in_callback);
        }
        in_callback->healthInfoChanged(snapshot);
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus unregisterCallback(const std::shared_ptr<IHealthInfoCallback>& in_callback) override {
        std::lock_guard<std::mutex> lk(mu_);
        callbacks_.erase(
                std::remove_if(callbacks_.begin(), callbacks_.end(),
                               [&](const std::shared_ptr<IHealthInfoCallback>& cb) {
                                   return cb == in_callback ||
                                          (cb && in_callback && cb->asBinder() == in_callback->asBinder());
                               }),
                callbacks_.end());
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus update() override {
        const HealthInfo snapshot = collect_health_info();
        std::vector<std::shared_ptr<IHealthInfoCallback>> targets;
        {
            std::lock_guard<std::mutex> lk(mu_);
            last_info_ = snapshot;
            targets = callbacks_;
        }
        std::vector<std::shared_ptr<IHealthInfoCallback>> dead;
        for (const auto& cb : targets) {
            if (!cb) {
                continue;
            }
            if (!cb->healthInfoChanged(snapshot).isOk()) {
                dead.push_back(cb);
            }
        }
        if (!dead.empty()) {
            std::lock_guard<std::mutex> lk(mu_);
            for (const auto& d : dead) {
                callbacks_.erase(std::remove(callbacks_.begin(), callbacks_.end(), d),
                                 callbacks_.end());
            }
        }
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus getChargeCounterUah(int32_t* _aidl_return) override {
        *_aidl_return = collect_health_info().batteryChargeCounterUah;
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus getCurrentNowMicroamps(int32_t* _aidl_return) override {
        *_aidl_return = collect_health_info().batteryCurrentMicroamps;
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus getCurrentAverageMicroamps(int32_t* _aidl_return) override {
        *_aidl_return = collect_health_info().batteryCurrentAverageMicroamps;
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus getCapacity(int32_t* _aidl_return) override {
        *_aidl_return = collect_health_info().batteryLevel;
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus getEnergyCounterNwh(int64_t* _aidl_return) override {
        *_aidl_return = 0;
        return ndk::ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
    }

    ndk::ScopedAStatus getChargeStatus(BatteryStatus* _aidl_return) override {
        *_aidl_return = collect_health_info().batteryStatus;
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus getStorageInfo(std::vector<StorageInfo>* _aidl_return) override {
        _aidl_return->clear();
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus getDiskStats(std::vector<DiskStats>* _aidl_return) override {
        _aidl_return->clear();
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus getHealthInfo(HealthInfo* _aidl_return) override {
        *_aidl_return = collect_health_info();
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus setChargingPolicy(BatteryChargingPolicy in_value) override {
        (void)in_value;
        return ndk::ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
    }

    ndk::ScopedAStatus getChargingPolicy(BatteryChargingPolicy* _aidl_return) override {
        *_aidl_return = BatteryChargingPolicy::DEFAULT;
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus getBatteryHealthData(BatteryHealthData* _aidl_return) override {
        BatteryHealthData data{};
        data.batteryManufacturingDateSeconds = 0;
        data.batteryFirstUsageSeconds = 0;
        data.batteryStateOfHealth = -1;
        data.batteryPartStatus = BatteryPartStatus::UNSUPPORTED;
        *_aidl_return = data;
        return ndk::ScopedAStatus::ok();
    }

private:
    std::mutex mu_;
    HealthInfo last_info_{};
    std::vector<std::shared_ptr<IHealthInfoCallback>> callbacks_;
};

}  // namespace

int main() {
    ABinderProcess_setThreadPoolMaxThreadCount(2);
    ABinderProcess_startThreadPool();

    auto service = ndk::SharedRefBase::make<W737Health>();
    auto binder = service->asBinder();
    AIBinder_markVintfStability(binder.get());
    const binder_status_t st =
            AServiceManager_addService(binder.get(), "android.hardware.health.IHealth/default");
    if (st != STATUS_OK) {
        std::cerr << "w737_health_service: FAILED to register IHealth/default status="
                  << st << "\n";
        return 1;
    }
    std::cout << "w737_health_service: registered android.hardware.health.IHealth/default\n";

    std::thread([service]() {
        for (;;) {
            std::this_thread::sleep_for(std::chrono::seconds(30));
            service->update();
        }
    }).detach();

    ABinderProcess_joinThreadPool();
    return 0;
}
