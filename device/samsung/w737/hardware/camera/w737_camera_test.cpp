// SPDX-License-Identifier: Apache-2.0
// Host test of the pure parts of the camera service: crop, EXIF, metadata packets.
#include "w737_camera_focus.h"
#include "w737_camera_image.h"
#include "w737_camera_metadata.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <set>
#include <utility>
#include <vector>

using namespace w737::camera;
using Pairs = std::vector<std::pair<int, int>>;

static int failures = 0;
#define CHECK(cond)                                                \
    do {                                                           \
        if (!(cond)) {                                             \
            std::printf("FAIL line %d: %s\n", __LINE__, #cond);    \
            ++failures;                                            \
        }                                                          \
    } while (0)

static void test_crop() {
    Rect r = output_crop(1624, 1224, 3264, 2448, {}, 1280, 720);  // 4:3 picture, 16:9 output: full width
    CHECK(r.x == 0 && r.w == 1624 && r.h == 912 && r.y == 154);  // 913 rows and a 155 px margin, made even
    r = output_crop(3256, 2448, 3264, 2448, {0, 0, 3264, 2448}, 3264, 2448);
    CHECK(r.x == 0 && r.y >= 0 && r.w == 3256 && r.h >= 2440 && r.y + r.h <= 2448);
    r = output_crop(1624, 1224, 3264, 2448, {816, 612, 1632, 1224}, 640, 480);  // zoom 2x in the middle
    CHECK(r.x >= 404 && r.x <= 408 && r.w >= 808 && r.w <= 812 && r.x + r.w <= 1624 && r.y + r.h <= 1224);
    for (const Rect zoom : {Rect{}, Rect{-5, -5, 9999, 9999}, Rect{3000, 2400, 2000, 2000}, Rect{0, 0, 1, 1}}) {
        for (const auto& [w, h] : Pairs{{176, 144}, {1920, 1080}, {144, 176}, {1, 4000}, {4000, 1}}) {
            r = output_crop(1280, 966, 2576, 1932, zoom, w, h);
            CHECK(r.x >= 0 && r.y >= 0 && r.w >= 2 && r.h >= 2 && r.x + r.w <= 1280 && r.y + r.h <= 966);
            CHECK(((r.x | r.y | r.w | r.h) & 1) == 0);
        }
    }
}

static void test_exif() {
    for (const auto& [degrees, value] : Pairs{{0, 1}, {90, 6}, {180, 3}, {270, 8}, {-90, 8}, {450, 6}}) {
        const auto e = exif_orientation(degrees);
        CHECK(e.size() == 32 && e[24] == value && e[16] == 0x12 && e[17] == 0x01);
    }
}

static void test_metadata() {
    for (const CameraInfo& info : kCameras) {
        const Metadata c = characteristics(info);
        const auto bytes = c.bytes();
        const Metadata again(bytes);
        CHECK(!bytes.empty() && again.entries() == c.entries() && c.entries() > 50);
        camera_metadata_ro_entry_t e{};
        CHECK(again.find(ANDROID_SCALER_AVAILABLE_STREAM_CONFIGURATIONS, &e));
        CHECK(e.count == picture_sizes(info).size() * 3 * 4);
        CHECK(again.find(ANDROID_REQUEST_AVAILABLE_CHARACTERISTICS_KEYS, &e) && e.count == c.entries());
        CHECK(again.u8(ANDROID_LENS_FACING, 9) == (info.front ? ANDROID_LENS_FACING_FRONT : ANDROID_LENS_FACING_BACK));
        for (int32_t t = 1; t <= 5; ++t) {
            const Metadata d = default_request(info, t);
            CHECK(d.u8(ANDROID_CONTROL_CAPTURE_INTENT, 0) == t && d.entries() > 25);
            const Metadata res = capture_result(info, d.bytes(), {123, 456, 789});
            CHECK(res.find(ANDROID_SENSOR_TIMESTAMP, &e) && e.data.i64[0] == 123);
            CHECK(res.i32(ANDROID_SENSOR_SENSITIVITY, 0) == 789);
            const auto tags = res.tags();
            CHECK(std::set<int32_t>(tags.begin(), tags.end()).size() == tags.size());  // no tag twice
        }
        CHECK(needs_full_mode(info, info.full_w, info.full_h, true) && !needs_full_mode(info, 1280, 720, true));
        CHECK(!needs_full_mode(info, 1920, 1080, false));
    }
    CHECK(picture_sizes(kCameras[0])[1].w == 3264 && picture_sizes(kCameras[0])[1].h == 1836);
    CHECK(picture_sizes(kCameras[1])[1].h == 1448);
    CHECK(kCameras[0].small_is_cut && !kCameras[1].small_is_cut);
    CHECK(Metadata(std::vector<uint8_t>(100, 0xff)).entries() == 0);  // garbage from another process

    // Android 16 sends android.control.autoframing (0x10037), which the table of libcamera lacks. The packet must stay
    // valid, or all settings of the application are lost (seen on the tablet, 2026-12-27).
    const Metadata request = default_request(kCameras[0], 1);
    std::vector<uint8_t> packet = request.bytes();
    const uint8_t known[4] = {0x11, 0x00, 0x01, 0x00};  // ANDROID_CONTROL_VIDEO_STABILIZATION_MODE, the last of its section
    const auto at = std::search(packet.begin(), packet.end(), std::begin(known), std::end(known));
    CHECK(at != packet.end());
    if (at != packet.end()) *at = 0x37;
    const Metadata newer(packet);
    CHECK(newer.entries() == request.entries());
    CHECK(newer.u8(ANDROID_CONTROL_AF_MODE, 0) == ANDROID_CONTROL_AF_MODE_CONTINUOUS_PICTURE);
    CHECK(capture_result(kCameras[0], packet, {}).entries() > newer.entries());
    CHECK(Metadata(std::vector<uint8_t>{}).entries() == 0);
    Metadata grow;
    for (int i = 0; i < 40; ++i) CHECK(grow.set(ANDROID_REQUEST_AVAILABLE_REQUEST_KEYS, std::vector<int32_t>(1000 + i, i)));
    CHECK(!grow.set<int32_t>(ANDROID_LENS_FACING, {1}));  // wrong type
}

// A lens with its sharpest position at `peak`: how many pictures does the sweep need, and where does it end?
static void test_focus() {
    for (const double noise : {0.0, 0.03}) {
        for (int peak = 200; peak <= 760; peak += 40) {
            FocusSweep s;
            s.begin();
            int pictures = 0, last = 0;
            while (s.active() && pictures < 50) {
                CHECK((last == 0 || std::abs(s.target() - last) <= 96) && s.target() >= 0 && s.target() <= 1023);
                last = s.target();
                const double d = (s.target() - peak) / 90.0;
                s.measured((1.0 + 3.0 / (1.0 + d * d)) * (1.0 + noise * ((pictures * 7) % 5 - 2) / 2.0));
                ++pictures;
            }
            CHECK(!s.active() && s.focused() && pictures <= 7);
            CHECK(std::abs(s.target() - peak) <= FocusSweep::kStep / 2);  // at the ends there is nothing to interpolate
        }
    }
    FocusSweep flat;  // a white wall
    flat.begin();
    for (int i = 0; i < 50 && flat.active(); ++i) flat.measured(1.0 + 0.01 * (i % 3));
    CHECK(!flat.active() && !flat.focused() && flat.target() == FocusSweep::kFirst + 2 * FocusSweep::kStep);

    std::vector<uint8_t> image(64 * 48 * 4);
    const auto paint = [&](int period, int low, int high) {
        for (int i = 0; i < 64 * 48; ++i) image[static_cast<size_t>(i) * 4 + 1] = static_cast<uint8_t>(i % 64 / period % 2 ? high : low);
    };
    paint(4, 40, 200);
    const double strong = sharpness(image.data(), 256, 0, 0, 64, 48);
    paint(4, 20, 100);  // the same scene with half the light
    CHECK(std::abs(sharpness(image.data(), 256, 0, 0, 64, 48) / strong - 1) < 0.01);
    paint(4, 110, 130);
    CHECK(sharpness(image.data(), 256, 0, 0, 64, 48) < strong / 10);
    CHECK(sharpness(image.data(), 256, 60, 40, 4, 8) == 0);  // too small: nothing, and nothing read outside
}

int main() {
    test_focus();
    test_crop();
    test_exif();
    test_metadata();
    std::printf("w737_camera_test: %s (%d failures)\n", failures ? "FAIL" : "PASS", failures);
    return failures ? 1 : 0;
}
