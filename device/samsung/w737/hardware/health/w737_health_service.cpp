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

#include "w737_health_info.h"

#include <android/binder_manager.h>
#include <android/binder_process.h>
#include <android/binder_stability.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace {

using ::aidl::android::hardware::health::BatteryChargingPolicy;
using ::aidl::android::hardware::health::BatteryHealthData;
using ::aidl::android::hardware::health::BatteryPartStatus;
using ::aidl::android::hardware::health::BatteryStatus;
using ::aidl::android::hardware::health::BnHealth;
using ::aidl::android::hardware::health::DiskStats;
using ::aidl::android::hardware::health::HealthInfo;
using ::aidl::android::hardware::health::IHealthInfoCallback;
using ::aidl::android::hardware::health::StorageInfo;
using ::w737::collect_health_info;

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
