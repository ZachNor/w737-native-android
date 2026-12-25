// SPDX-License-Identifier: Apache-2.0
// Which YUV matrix and range the GPU driver has to use for a buffer: the dataspace that the producer
// wrote into the metadata memfd, in the form that Mesa understands (u_gralloc_cros_api.c).

#pragma once

#include "w737_gralloc_handle.h"
#include "w737_shared_meta.h"

#include <aidl/android/hardware/graphics/common/Dataspace.h>

#include <cstdint>

namespace w737::gralloc {

inline bool is_yuv_fourcc(uint32_t drm_format) {
    return drm_format == kDrmFormatNv12 || drm_format == kDrmFormatNv21 || drm_format == kDrmFormatYvu420 ||
           drm_format == kDrmFormatYuyv || drm_format == kDrmFormatP010;
}

// False if the matrix is not known. Mesa then uses BT.601 limited, as for a buffer without metadata.
inline bool normalize_yuv_dataspace(int32_t dataspace, int32_t* out) {
    using ::aidl::android::hardware::graphics::common::Dataspace;
    constexpr uint32_t kStandardMask = static_cast<uint32_t>(Dataspace::STANDARD_MASK);
    constexpr uint32_t kRangeMask = static_cast<uint32_t>(Dataspace::RANGE_MASK);
    constexpr uint32_t kFull = static_cast<uint32_t>(Dataspace::RANGE_FULL);
    constexpr uint32_t kLimited = static_cast<uint32_t>(Dataspace::RANGE_LIMITED);

    uint32_t v = static_cast<uint32_t>(dataspace);
    switch (v) {  // values from before the bit fields (HAL_DATASPACE_JFIF, BT601_625, BT601_525, BT709)
        case 0x101: v = static_cast<uint32_t>(Dataspace::JFIF); break;
        case 0x102: v = static_cast<uint32_t>(Dataspace::BT601_625); break;
        case 0x103: v = static_cast<uint32_t>(Dataspace::BT601_525); break;
        case 0x104: v = static_cast<uint32_t>(Dataspace::BT709); break;
        default: break;
    }
    const uint32_t standard = v & kStandardMask;
    uint32_t range = v & kRangeMask;
    if (standard == 0 && range == 0) return false;
    if (standard > static_cast<uint32_t>(Dataspace::STANDARD_BT2020_CONSTANT_LUMINANCE)) return false;
    // Unspecified means limited for YCbCr (Dataspace.aidl); extended does not exist for it.
    if (range != kFull) range = kLimited;
    *out = static_cast<int32_t>((v & ~kRangeMask) | range);
    return true;
}

// The current value, not a cached one: the producer may have changed it since the last import.
inline bool read_yuv_dataspace(const W737GrallocHandle* wg, int32_t* out) {
    if (!is_yuv_fourcc(wg->drm_format)) return false;
    const uint64_t reserved = static_cast<uint64_t>(wg->reserved_size_hi) << 32 | wg->reserved_size_lo;
    SharedMetaMapping map{};
    if (map_shared_meta(wg->meta_fd, reserved, &map, /*write=*/false) != MetaStatus::kOk) return false;
    const int32_t dataspace = load_dataspace(map.meta());
    unmap_shared_meta(&map);
    return normalize_yuv_dataspace(dataspace, out);
}

}  // namespace w737::gralloc
