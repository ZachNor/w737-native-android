// SPDX-License-Identifier: Apache-2.0
// Venus (Qualcomm SDM850 video codec) for Codec2. Stage 0: no Binder service yet.
//
//   --self-test   checks against a driver model; opens no device
//   --probe       decodes the built-in vectors on the real hardware
//
// Results go to stdout and to logcat, tag w737_codec2.

#include <android/log.h>

#include <cstdint>
#include <cstdio>
#include <string>

#include "../gralloc/w737_gralloc_handle.h"
#include "w737_codec2_selftest.h"
#include "w737_venus_decoder.h"
#include "w737_venus_probe.h"

namespace {

using w737::codec2::Nv12Layout;

void Log(const std::string& line) {
    std::printf("%s\n", line.c_str());
    std::fflush(stdout);
    __android_log_print(ANDROID_LOG_INFO, "w737_codec2", "%s", line.c_str());
}

// What the graphics allocator gives a Codec2 component for a YCBCR_420_888 video buffer.
Nv12Layout GrallocNv12Layout(uint32_t width, uint32_t height) {
    using ::aidl::android::hardware::graphics::common::BufferUsage;
    using ::aidl::android::hardware::graphics::common::PixelFormat;
    const auto layout = w737::gralloc::compute_layout(
            static_cast<int32_t>(width), static_cast<int32_t>(height), 1, PixelFormat::YCBCR_420_888,
            static_cast<uint64_t>(BufferUsage::VIDEO_DECODER) | static_cast<uint64_t>(BufferUsage::GPU_TEXTURE), 0);
    Nv12Layout out;
    if (!layout.supported || layout.num_planes != 2 || layout.strides[0] != layout.strides[1]) return out;
    out.stride = layout.strides[0];
    out.uv_offset = layout.offsets[1];
    out.pixel_bytes = layout.total_pixel_bytes;
    out.alloc_size = layout.total_alloc_size;
    return out;
}

bool CheckGrallocLayout() {
    for (uint32_t width = 2; width <= 4096; width += 62) {
        for (uint32_t height = 2; height <= 2304; height += 14) {
            const Nv12Layout g = GrallocNv12Layout(width, height);
            const Nv12Layout r = w737::codec2::ReferenceNv12Layout(width, height);
            if (g.stride != r.stride || g.uv_offset != r.uv_offset || g.pixel_bytes != r.pixel_bytes ||
                g.alloc_size < r.alloc_size) {
                Log(w737::codec2::Format("FAIL gralloc NV12 layout differs from Venus at %ux%u", width, height));
                return false;
            }
        }
    }
    Log("gralloc NV12 layout: ok");
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    const std::string mode = argc == 2 ? argv[1] : "";
    if (mode == "--self-test") {
        if (!CheckGrallocLayout()) return 1;
        w737::codec2::selftest::RunAll(Log);  // exits with 1 at the first failure
        Log("w737_codec2 self-test: PASS");
        return 0;
    }
    if (mode == "--probe") {
        w737::codec2::PosixV4l2Ops ops;
        return w737::codec2::RunProbe(ops, GrallocNv12Layout, Log).failures == 0 ? 0 : 1;
    }
    std::fprintf(stderr, "usage: %s --self-test | --probe\n", argc > 0 ? argv[0] : "w737_codec2");
    return 2;
}
