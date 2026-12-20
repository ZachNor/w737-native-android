// SPDX-License-Identifier: Apache-2.0
// Minimal libui.so GraphicBufferMapper runtime shim for /vendor/lib64/libui.so
// Implements GraphicBufferMapper Gralloc 5 methods imported by drm_hwcomposer HWC3
// directly against W737GrallocHandle + libcutils native_handle_*.

#include <ui/GraphicBufferMapper.h>
#include <ui/GraphicTypes.h>
#include <utils/Errors.h>
#include <cutils/native_handle.h>
#include <aidl/android/hardware/graphics/common/ExtendableType.h>
#include <aidl/android/hardware/graphics/common/PlaneLayout.h>
#include <aidl/android/hardware/graphics/common/PlaneLayoutComponent.h>
#include <aidl/android/hardware/graphics/common/PlaneLayoutComponentType.h>

#include "../gralloc/w737_gralloc_handle.h"

#include <algorithm>
#include <cstdint>
#include <vector>

namespace android {

using ::aidl::android::hardware::graphics::common::ExtendableType;
using AidlPixelFormat = ::aidl::android::hardware::graphics::common::PixelFormat;
using ::aidl::android::hardware::graphics::common::PlaneLayout;
using ::aidl::android::hardware::graphics::common::PlaneLayoutComponent;
using ::aidl::android::hardware::graphics::common::PlaneLayoutComponentType;

class GrallocMapper {};

ANDROID_SINGLETON_STATIC_INSTANCE(GraphicBufferMapper)

namespace {

ExtendableType make_component_type(PlaneLayoutComponentType t) {
    ExtendableType et{};
    et.name = "android.hardware.graphics.common.PlaneLayoutComponentType";
    et.value = static_cast<int64_t>(t);
    return et;
}

PlaneLayoutComponent make_component(PlaneLayoutComponentType t, int64_t offset_bits, int64_t size_bits) {
    PlaneLayoutComponent comp{};
    comp.type = make_component_type(t);
    comp.offsetInBits = offset_bits;
    comp.sizeInBits = size_bits;
    return comp;
}

uint64_t usage_from_handle(const w737::gralloc::W737GrallocHandle* wg) {
    return static_cast<uint64_t>(wg->use_flags[0]) |
           (static_cast<uint64_t>(wg->use_flags[1]) << 32);
}

}  // namespace

GraphicBufferMapper::GraphicBufferMapper()
    : mMapperVersion(Version::GRALLOC_5) {}

status_t GraphicBufferMapper::importBufferNoValidate(const native_handle_t* rawHandle,
                                                     buffer_handle_t* outHandle) {
    if (!rawHandle || !outHandle) {
        return BAD_VALUE;
    }
    if (!w737::gralloc::from_native_handle(rawHandle)) {
        return BAD_VALUE;
    }
    native_handle_t* cloned = native_handle_clone(rawHandle);
    if (!cloned) {
        return NO_MEMORY;
    }
    *outHandle = cloned;
    return NO_ERROR;
}

status_t GraphicBufferMapper::freeBuffer(buffer_handle_t handle) {
    if (!handle) {
        return BAD_VALUE;
    }
    native_handle_close(handle);
    native_handle_delete(const_cast<native_handle_t*>(handle));
    return NO_ERROR;
}

status_t GraphicBufferMapper::getWidth(buffer_handle_t bufferHandle, uint64_t* outWidth) {
    const auto* wg = w737::gralloc::from_native_handle(bufferHandle);
    if (!wg || !outWidth) {
        return BAD_VALUE;
    }
    *outWidth = static_cast<uint64_t>(wg->width);
    return NO_ERROR;
}

status_t GraphicBufferMapper::getHeight(buffer_handle_t bufferHandle, uint64_t* outHeight) {
    const auto* wg = w737::gralloc::from_native_handle(bufferHandle);
    if (!wg || !outHeight) {
        return BAD_VALUE;
    }
    *outHeight = static_cast<uint64_t>(wg->height);
    return NO_ERROR;
}

status_t GraphicBufferMapper::getUsage(buffer_handle_t bufferHandle, uint64_t* outUsage) {
    const auto* wg = w737::gralloc::from_native_handle(bufferHandle);
    if (!wg || !outUsage) {
        return BAD_VALUE;
    }
    *outUsage = usage_from_handle(wg);
    return NO_ERROR;
}

status_t GraphicBufferMapper::getPixelFormatFourCC(buffer_handle_t bufferHandle,
                                                   uint32_t* outPixelFormatFourCC) {
    const auto* wg = w737::gralloc::from_native_handle(bufferHandle);
    if (!wg || !outPixelFormatFourCC) {
        return BAD_VALUE;
    }
    *outPixelFormatFourCC = wg->drm_format;
    return NO_ERROR;
}

status_t GraphicBufferMapper::getPixelFormatModifier(buffer_handle_t bufferHandle,
                                                     uint64_t* outPixelFormatModifier) {
    const auto* wg = w737::gralloc::from_native_handle(bufferHandle);
    if (!wg || !outPixelFormatModifier) {
        return BAD_VALUE;
    }
    *outPixelFormatModifier = 0;  // DRM_FORMAT_MOD_LINEAR
    return NO_ERROR;
}

status_t GraphicBufferMapper::getPlaneLayouts(buffer_handle_t bufferHandle,
                                              std::vector<ui::PlaneLayout>* outPlaneLayouts) {
    const auto* wg = w737::gralloc::from_native_handle(bufferHandle);
    if (!wg || !outPlaneLayouts) {
        return BAD_VALUE;
    }
    outPlaneLayouts->clear();

    const int64_t w = static_cast<int64_t>(wg->width);
    const int64_t h = static_cast<int64_t>(wg->height);
    const AidlPixelFormat eff = w737::gralloc::resolve_implementation_defined(
            static_cast<AidlPixelFormat>(wg->droid_format), usage_from_handle(wg));

    if (eff == AidlPixelFormat::YCBCR_420_888 || eff == AidlPixelFormat::YCRCB_420_SP) {
        PlaneLayout y{};
        y.components = {make_component(PlaneLayoutComponentType::Y, 0, 8)};
        y.offsetInBytes = wg->offsets[0];
        y.sampleIncrementInBits = 8;
        y.strideInBytes = wg->strides[0];
        y.widthInSamples = w;
        y.heightInSamples = h;
        y.totalSizeInBytes = wg->plane_sizes[0];
        y.horizontalSubsampling = 1;
        y.verticalSubsampling = 1;
        outPlaneLayouts->push_back(std::move(y));

        const bool is_nv21 = (eff == AidlPixelFormat::YCRCB_420_SP);
        PlaneLayout uv{};
        uv.components = {
                make_component(is_nv21 ? PlaneLayoutComponentType::CR : PlaneLayoutComponentType::CB, 0, 8),
                make_component(is_nv21 ? PlaneLayoutComponentType::CB : PlaneLayoutComponentType::CR, 8, 8),
        };
        uv.offsetInBytes = wg->offsets[1];
        uv.sampleIncrementInBits = 16;
        uv.strideInBytes = wg->strides[1];
        uv.widthInSamples = (w + 1) / 2;
        uv.heightInSamples = (h + 1) / 2;
        uv.totalSizeInBytes = wg->plane_sizes[1];
        uv.horizontalSubsampling = 2;
        uv.verticalSubsampling = 2;
        outPlaneLayouts->push_back(std::move(uv));
        return NO_ERROR;
    }

    if (eff == AidlPixelFormat::YV12) {
        PlaneLayout y{};
        y.components = {make_component(PlaneLayoutComponentType::Y, 0, 8)};
        y.offsetInBytes = wg->offsets[0];
        y.sampleIncrementInBits = 8;
        y.strideInBytes = wg->strides[0];
        y.widthInSamples = w;
        y.heightInSamples = h;
        y.totalSizeInBytes = wg->plane_sizes[0];
        y.horizontalSubsampling = 1;
        y.verticalSubsampling = 1;
        outPlaneLayouts->push_back(std::move(y));

        for (int i = 1; i <= 2; ++i) {
            PlaneLayout c{};
            c.components = {
                    make_component(i == 1 ? PlaneLayoutComponentType::CR : PlaneLayoutComponentType::CB, 0, 8),
            };
            c.offsetInBytes = wg->offsets[i];
            c.sampleIncrementInBits = 8;
            c.strideInBytes = wg->strides[i];
            c.widthInSamples = (w + 1) / 2;
            c.heightInSamples = (h + 1) / 2;
            c.totalSizeInBytes = wg->plane_sizes[i];
            c.horizontalSubsampling = 2;
            c.verticalSubsampling = 2;
            outPlaneLayouts->push_back(std::move(c));
        }
        return NO_ERROR;
    }

    PlaneLayout p{};
    p.offsetInBytes = wg->offsets[0];
    p.strideInBytes = wg->strides[0];
    p.widthInSamples = w;
    p.heightInSamples = h;
    p.totalSizeInBytes = wg->plane_sizes[0];
    p.horizontalSubsampling = 1;
    p.verticalSubsampling = 1;

    switch (eff) {
        case AidlPixelFormat::RGB_888:
            p.sampleIncrementInBits = 24;
            p.components = {
                    make_component(PlaneLayoutComponentType::R, 0, 8),
                    make_component(PlaneLayoutComponentType::G, 8, 8),
                    make_component(PlaneLayoutComponentType::B, 16, 8),
            };
            break;
        case AidlPixelFormat::RGB_565:
            p.sampleIncrementInBits = 16;
            p.components = {
                    make_component(PlaneLayoutComponentType::B, 0, 5),
                    make_component(PlaneLayoutComponentType::G, 5, 6),
                    make_component(PlaneLayoutComponentType::R, 11, 5),
            };
            break;
        case AidlPixelFormat::BGRA_8888:
            p.sampleIncrementInBits = 32;
            p.components = {
                    make_component(PlaneLayoutComponentType::B, 0, 8),
                    make_component(PlaneLayoutComponentType::G, 8, 8),
                    make_component(PlaneLayoutComponentType::R, 16, 8),
                    make_component(PlaneLayoutComponentType::A, 24, 8),
            };
            break;
        case AidlPixelFormat::RGBA_1010102:
            p.sampleIncrementInBits = 32;
            p.components = {
                    make_component(PlaneLayoutComponentType::R, 0, 10),
                    make_component(PlaneLayoutComponentType::G, 10, 10),
                    make_component(PlaneLayoutComponentType::B, 20, 10),
                    make_component(PlaneLayoutComponentType::A, 30, 2),
            };
            break;
        case AidlPixelFormat::RGBA_FP16:
            p.sampleIncrementInBits = 64;
            p.components = {
                    make_component(PlaneLayoutComponentType::R, 0, 16),
                    make_component(PlaneLayoutComponentType::G, 16, 16),
                    make_component(PlaneLayoutComponentType::B, 32, 16),
                    make_component(PlaneLayoutComponentType::A, 48, 16),
            };
            break;
        case AidlPixelFormat::RGBX_8888:
            p.sampleIncrementInBits = 32;
            p.components = {
                    make_component(PlaneLayoutComponentType::R, 0, 8),
                    make_component(PlaneLayoutComponentType::G, 8, 8),
                    make_component(PlaneLayoutComponentType::B, 16, 8),
            };
            break;
        case AidlPixelFormat::RGBA_8888:
        default:
            p.sampleIncrementInBits = 32;
            p.components = {
                    make_component(PlaneLayoutComponentType::R, 0, 8),
                    make_component(PlaneLayoutComponentType::G, 8, 8),
                    make_component(PlaneLayoutComponentType::B, 16, 8),
                    make_component(PlaneLayoutComponentType::A, 24, 8),
            };
            break;
    }
    outPlaneLayouts->push_back(std::move(p));
    return NO_ERROR;
}

}  // namespace android
