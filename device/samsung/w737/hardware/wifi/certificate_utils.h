// SPDX-License-Identifier: BSD-3-Clause
// W737 replacement for wpa_supplicant/aidl/vendor/certificate_utils.h: same interface, but
// without the Keystore2 client and BoringSSL-only APIs (this build links OpenSSL).
#pragma once

#include <aidl/android/hardware/wifi/supplicant/INonStandardCertCallback.h>
#include <android/binder_manager.h>

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

extern "C" {
#include "utils/common.h"
}

namespace aidl::android::hardware::wifi::supplicant::certificate_utils {

std::optional<std::vector<uint8_t>> getCertificate(
        const std::string& alias,
        const std::shared_ptr<INonStandardCertCallback>& non_standard_callback);

std::optional<std::vector<std::string>> listAliases(
        const std::string& prefix,
        const std::shared_ptr<INonStandardCertCallback>& non_standard_callback);

}  // namespace aidl::android::hardware::wifi::supplicant::certificate_utils
