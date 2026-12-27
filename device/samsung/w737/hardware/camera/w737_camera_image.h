// SPDX-License-Identifier: Apache-2.0
// Pure helpers of the camera service: which part of the sensor picture a stream shows, and the EXIF block of a JPEG.
// No Android, no libcamera, so that w737_camera_test.cpp runs them on the build host.
#pragma once

#include <algorithm>
#include <cstdint>
#include <vector>

namespace w737::camera {

struct Rect {
    int x{0};
    int y{0};
    int w{0};
    int h{0};
};

// The part of a src_w x src_h picture for an output of dst_w x dst_h: the zoom region of the application (in pixels of
// the active array, empty = everything), cut in the middle to the aspect ratio of the output. Even numbers only.
inline Rect output_crop(int src_w, int src_h, int array_w, int array_h, const Rect& zoom, int dst_w, int dst_h) {
    Rect r{0, 0, src_w, src_h};
    if (src_w < 2 || src_h < 2 || dst_w <= 0 || dst_h <= 0) return r;
    if (zoom.w > 0 && zoom.h > 0 && array_w > 0 && array_h > 0) {
        const auto sx = [&](int v) { return static_cast<int>(static_cast<int64_t>(v) * src_w / array_w); };
        const auto sy = [&](int v) { return static_cast<int>(static_cast<int64_t>(v) * src_h / array_h); };
        r.w = std::clamp(sx(zoom.w), 2, src_w);
        r.h = std::clamp(sy(zoom.h), 2, src_h);
        r.x = std::clamp(sx(zoom.x), 0, src_w - r.w);
        r.y = std::clamp(sy(zoom.y), 0, src_h - r.h);
    }
    if (static_cast<int64_t>(r.w) * dst_h > static_cast<int64_t>(r.h) * dst_w) {
        const int w = std::max(2, static_cast<int>(static_cast<int64_t>(r.h) * dst_w / dst_h));
        r.x += (r.w - w) / 2;
        r.w = w;
    } else {
        const int h = std::max(2, static_cast<int>(static_cast<int64_t>(r.w) * dst_h / dst_w));
        r.y += (r.h - h) / 2;
        r.h = h;
    }
    r.x &= ~1;
    r.y &= ~1;
    r.w &= ~1;
    r.h &= ~1;
    return r;
}

// APP1 payload with the one tag that matters to a viewer: the orientation. degrees = JPEG_ORIENTATION, clockwise.
inline std::vector<uint8_t> exif_orientation(int degrees) {
    const int turn = ((degrees % 360) + 360) % 360;
    const uint8_t value = turn == 90 ? 6 : turn == 180 ? 3 : turn == 270 ? 8 : 1;
    return {'E', 'x', 'i', 'f', 0, 0,             // identifier
            'I', 'I', 42, 0, 8, 0, 0, 0,          // TIFF header, first directory at 8
            1, 0,                                  // one entry
            0x12, 0x01, 3, 0, 1, 0, 0, 0, value, 0, 0, 0,  // 0x0112 Orientation, SHORT, 1 value
            0, 0, 0, 0};                           // no further directory
}

}  // namespace w737::camera
