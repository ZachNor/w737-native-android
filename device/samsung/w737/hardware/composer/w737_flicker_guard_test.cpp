// SPDX-License-Identifier: Apache-2.0
// Host test of w737_flicker_guard.h
#include "w737_flicker_guard.h"

#include <cstdio>

using namespace w737;

static int failures = 0;
#define CHECK(cond) \
    do { \
        if (!(cond)) { \
            std::printf("FAIL line %d: %s\n", __LINE__, #cond); \
            ++failures; \
        } \
    } while (0)

int main() {
    constexpr int kMax = 400;  // w737_bl
    for (double s = 0; s <= 1; s += 0.01) CHECK(std::fabs(hlg(hlg_inverse(s)) - s) < 1e-4);
    CHECK(std::fabs(hlg(1) - 1) < 1e-4 && hlg(0) == 0);

    for (const bool linear : {false, true}) {
        // Switched off: exactly what the composer did before
        CHECK(split_backlight(0, kMax, 250, false, linear).raw == 1);
        CHECK(split_backlight(1, kMax, 250, false, linear).raw >= kMax - 1);
        for (const int floor : {1, 100, 250, 400, 1000}) {
            // One slider: the light only grows, in small steps, and the backlight never goes below the floor
            double before = -1;
            for (int i = 0; i <= 2000; ++i) {
                const auto s = split_backlight(static_cast<float>(i) / 2000, kMax, floor, true, linear);
                CHECK(s.raw >= std::min(floor, kMax) && s.raw <= kMax);
                CHECK(s.gain > 0 && s.gain <= 1);
                CHECK(s.raw == std::min(floor, kMax) || s.gain == 1);
                const double signal = static_cast<double>(s.raw - 1) / (kMax - 1);
                const double light = (linear ? signal : hlg_inverse(signal)) * std::pow(s.gain, kPanelGamma);
                CHECK(light >= before - 1e-9);
                if (i > 0 && !linear && floor == 250) CHECK(light - before < 0.02);  // no step, not at the floor either
                before = light;
            }
        }
    }
    CHECK(floor_steps(60, kMax) == 240 && floor_steps(40, kMax) == 160 && floor_steps(100, kMax) == 400);
    CHECK(floor_steps(0, kMax) == 160 && floor_steps(500, kMax) == 400);
    // Close to the floor from both sides
    const double at = hlg_inverse(249.0 / 399);
    const auto below = split_backlight(static_cast<float>(at * 0.99), kMax, 250, true, false);
    const auto above = split_backlight(static_cast<float>(at * 1.01), kMax, 250, true, false);
    CHECK(below.raw == 250 && below.gain > 0.99F && below.gain < 1 && above.raw >= 250 && above.gain == 1);
    const auto dark = split_backlight(0, kMax, 250, true, false);
    CHECK(dark.raw == 250 && dark.gain == 0.15F);
    // No matrix at all: grey stays grey, only darker
    const auto none = matrix_with_gain(nullptr, 0.5F);
    CHECK(none[0] == 0.5F && none[5] == 0.5F && none[10] == 0.5F && none[15] == 1);
    for (const int i : {1, 2, 3, 4, 6, 7, 8, 9, 11, 12, 13, 14}) CHECK(none[i] == 0);
    // With Night Light: the same factor for all three colours, their ratio stays
    const std::array<float, 16> warm{1, 0, 0, 0, 0, 0.8F, 0, 0, 0, 0, 0.5F, 0, 0, 0, 0, 1};
    const auto both = matrix_with_gain(&warm, 0.5F);
    CHECK(both[0] == 0.5F && both[5] == 0.4F && both[10] == 0.25F && both[15] == 1);
    CHECK(matrix_with_gain(&warm, 1) == warm);
    std::printf("w737_flicker_guard_test: %s (%d failures)\n", failures ? "FAIL" : "PASS", failures);
    return failures ? 1 : 0;
}
