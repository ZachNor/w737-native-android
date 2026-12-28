// SPDX-License-Identifier: Apache-2.0
// The panel of the W737 flickers at a low backlight, not at a high one with a dark picture (the user, 2026-12-27). So the
// backlight never goes below a floor; below it the picture itself gets darker, by the same factor for R, G and B in the
// colour matrix of the display controller. Black stays black, and because the panel follows a power law, a factor on the
// pixel values leaves gamma and colours as they are.
//
// Used by drm_hwcomposer (patches/drm-hwcomposer-w737-flicker-guard.patch), tested on the build host.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>

namespace w737 {

struct BacklightSplit {
    int raw;     // for the backlight, 1 to max
    float gain;  // for the pixel values, 1 = untouched
};

// The curve that drm_hwcomposer uses between the brightness of Android (linear light) and the backlight steps
inline double hlg(double light) {
    const double l = 12 * std::clamp(light, 0.0, 1.0);
    return l <= 1 ? 0.5 * std::sqrt(l) : 0.17883277 * std::log(l - 0.28466892) + 0.55991073;
}
inline double hlg_inverse(double signal) {
    const double s = std::clamp(signal, 0.0, 1.0);
    return (s <= 0.5 ? 4 * s * s : std::exp((s - 0.55991073) / 0.17883277) + 0.28466892) / 12;
}

inline constexpr double kPanelGamma = 2.2;
inline constexpr double kLeastGain = 0.15;  // at brightness 0: 1.5 % of the light at the floor, still readable in the dark

// The floor is a percentage of the backlight steps, not of the slider: 60 % of 400 is step 240
inline int floor_steps(int percent, int max) { return std::clamp(percent, 40, 100) * max / 100; }

// linear: the backlight takes the brightness as it is, without the curve
inline BacklightSplit split_backlight(float brightness, int max, int floor, bool on, bool linear) {
    const double b = std::clamp(static_cast<double>(brightness), 0.0, 1.0);
    const int raw = 1 + static_cast<int>((max - 1) * static_cast<float>(linear ? b : hlg(b)));
    floor = std::min(floor, max);
    if (!on || floor <= 1 || raw >= floor) return {raw, 1.0F};
    const double at_floor = static_cast<double>(floor - 1) / (max - 1);
    const double b_floor = linear ? at_floor : hlg_inverse(at_floor);
    const double k = std::pow(std::min(b / b_floor, 1.0), 1 / kPanelGamma);
    return {floor, static_cast<float>(kLeastGain + (1 - kLeastGain) * k)};
}

// The colour matrix of the frame (column-major 4x4, nullptr: none) with everything that ends up in R, G and B times gain
inline std::array<float, 16> matrix_with_gain(const std::array<float, 16>* base, float gain) {
    std::array<float, 16> m{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    if (base != nullptr) m = *base;
    for (size_t column = 0; column < 4; ++column) {
        for (size_t row = 0; row < 3; ++row) m[(column * 4) + row] *= gain;
    }
    return m;
}

}  // namespace w737
