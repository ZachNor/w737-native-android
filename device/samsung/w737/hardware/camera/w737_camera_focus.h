// SPDX-License-Identifier: Apache-2.0
// Autofocus of the rear camera: ONE sweep after opening or after a touch, then the lens stays. No continuous search: the
// old camera hunted all the time. FocusSweep is pure and runs in the host test; Lens drives the dw9807.
//
// Rules for the lens, which shares its supply with the sensor: open it only after the first real picture, at most 96
// steps per 32 ms (otherwise it clicks), back to 0 before the sensor stops.
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace w737::camera {

class FocusSweep {
public:
    static constexpr int kFirst = 160, kLast = 800, kStep = 96;  // one move of the lens per position
    static constexpr double kMinContrast = 1.15;                 // best / worst; below it nothing was in focus

    void begin() {
        seen_.clear();
        target_ = kFirst;
        active_ = true;
        focused_ = false;
    }
    void cancel() { active_ = false; }
    bool active() const { return active_; }
    bool focused() const { return focused_; }
    int target() const { return target_; }

    // The sharpness of a picture taken with the lens at rest at target().
    void measured(double sharpness) {
        if (!active_) return;
        seen_.push_back({target_, sharpness});
        size_t best = 0;
        for (size_t i = 1; i < seen_.size(); ++i) {
            if (seen_[i].sharpness > seen_[best].sharpness) best = i;
        }
        // One position much worse than the best one, or two that are clearly worse: the peak is behind us
        const size_t n = seen_.size();
        const double top = seen_[best].sharpness;
        const bool past = contrast() >= 1.5 &&
                          ((n >= best + 2 && seen_[n - 1].sharpness < 0.75 * top) ||
                           (n >= best + 3 && seen_[n - 1].sharpness < 0.9 * top && seen_[n - 2].sharpness < 0.95 * top));
        if (!past && target_ + kStep <= kLast) {
            target_ += kStep;
            return;
        }
        active_ = false;
        focused_ = contrast() >= kMinContrast;
        target_ = focused_ ? peak(best) : kFirst + 2 * kStep;
    }

private:
    struct Point {
        int position;
        double sharpness;
    };
    double contrast() const {
        double low = seen_[0].sharpness, high = low;
        for (const Point& p : seen_) {
            low = std::min(low, p.sharpness);
            high = std::max(high, p.sharpness);
        }
        return high / std::max(low, 1e-9);
    }
    // Top of the parabola through the best position and its neighbours
    int peak(size_t best) const {
        const Point& b = seen_[best];
        if (best == 0 || best + 1 >= seen_.size()) return b.position;
        const double left = seen_[best - 1].sharpness, right = seen_[best + 1].sharpness;
        const double curve = left - 2 * b.sharpness + right;
        if (curve >= 0) return b.position;
        const double shift = std::clamp(0.5 * (left - right) / curve, -0.5, 0.5);
        return b.position + static_cast<int>(shift * kStep);
    }

    std::vector<Point> seen_;
    int target_{0};
    bool active_{false};
    bool focused_{false};
};

// Contrast of the green channel inside a rectangle of an XRGB8888 picture, independent of the brightness.
inline double sharpness(const uint8_t* argb, int stride, int x, int y, int w, int h) {
    uint64_t squares = 0, sum = 0, count = 0;
    const int rows = std::max(1, h / 120);
    // Neighbouring blocks of 4 x 2 pixels: big enough to average the noise of a dark room away. They overlap by half, or
    // edges on the grid of the blocks would not count.
    for (int row = y; row + 1 < y + h; row += std::max(2, rows)) {
        const uint8_t* const line = argb + static_cast<ptrdiff_t>(row) * stride + 1;  // green of B, G, R, X
        const auto block = [&](int from) {
            int total = 0;
            for (int k = from; k < from + 4; ++k) total += line[k * 4] + line[k * 4 + stride];
            return total;
        };
        for (int i = x; i + 8 <= x + w; i += 2) {
            const int a = block(i), b = block(i + 4);
            squares += static_cast<uint64_t>((a - b) * (a - b));
            sum += static_cast<uint64_t>(a + b);
            ++count;
        }
    }
    if (count == 0 || sum == 0) return 0;
    const double mean = static_cast<double>(sum) / static_cast<double>(count);
    return static_cast<double>(squares) / static_cast<double>(count) / (mean * mean) * 1e4;
}

}  // namespace w737::camera
