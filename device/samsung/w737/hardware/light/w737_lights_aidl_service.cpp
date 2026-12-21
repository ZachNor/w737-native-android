// SPDX-License-Identifier: Apache-2.0
// Native Android 16 AIDL Lights V2 Service for Samsung Galaxy Book2 (SM-W737PZ).
// Exposes LightType::BACKLIGHT (id 0) and writes /sys/class/backlight/w737_bl/brightness
// scaled to /sys/class/backlight/w737_bl/max_brightness (never crashing if absent in QEMU).

#include <aidl/android/hardware/light/BnLights.h>
#include <aidl/android/hardware/light/HwLight.h>
#include <aidl/android/hardware/light/HwLightState.h>
#include <aidl/android/hardware/light/LightType.h>

#include <android/binder_manager.h>
#include <android/binder_process.h>
#include <android/binder_stability.h>

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace {

using ::aidl::android::hardware::light::BnLights;
using ::aidl::android::hardware::light::HwLight;
using ::aidl::android::hardware::light::HwLightState;
using ::aidl::android::hardware::light::LightType;

constexpr const char* kBrightnessPath = "/sys/class/backlight/w737_bl/brightness";
constexpr const char* kMaxBrightnessPath = "/sys/class/backlight/w737_bl/max_brightness";

uint32_t read_max_brightness() {
    std::ifstream f(kMaxBrightnessPath);
    if (!f.is_open()) {
        return 255;
    }
    uint32_t max_val = 255;
    if (!(f >> max_val) || max_val == 0) {
        return 255;
    }
    return max_val;
}

uint32_t argb_to_luma(int32_t color) {
    const uint32_t c = static_cast<uint32_t>(color);
    const uint32_t r = (c >> 16) & 0xFFu;
    const uint32_t g = (c >> 8) & 0xFFu;
    const uint32_t b = c & 0xFFu;
    return (77u * r + 150u * g + 29u * b) >> 8;
}

class W737Lights final : public BnLights {
public:
    W737Lights() : max_brightness_(read_max_brightness()) {}

    ndk::ScopedAStatus setLightState(int32_t in_id, const HwLightState& in_state) override {
        if (in_id != 0) {
            return ndk::ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
        }
        const uint32_t luma = std::min<uint32_t>(argb_to_luma(in_state.color), 255u);
        const uint32_t scaled = (luma * max_brightness_ + 127u) / 255u;
        std::ofstream f(kBrightnessPath);
        if (f.is_open()) {
            f << scaled << '\n';
        }
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus getLights(std::vector<HwLight>* _aidl_return) override {
        HwLight backlight{};
        backlight.id = 0;
        backlight.ordinal = 0;
        backlight.type = LightType::BACKLIGHT;
        *_aidl_return = {backlight};
        return ndk::ScopedAStatus::ok();
    }

private:
    uint32_t max_brightness_;
};

}  // namespace

int main() {
    ABinderProcess_setThreadPoolMaxThreadCount(2);
    ABinderProcess_startThreadPool();

    auto service = ndk::SharedRefBase::make<W737Lights>();
    auto binder = service->asBinder();
    AIBinder_markVintfStability(binder.get());
    const binder_status_t st =
            AServiceManager_addService(binder.get(), "android.hardware.light.ILights/default");
    if (st != STATUS_OK) {
        std::cerr << "w737_lights_aidl_service: FAILED to register ILights/default status="
                  << st << "\n";
        return 1;
    }
    std::cout << "w737_lights_aidl_service: registered android.hardware.light.ILights/default\n";
    ABinderProcess_joinThreadPool();
    return 0;
}
