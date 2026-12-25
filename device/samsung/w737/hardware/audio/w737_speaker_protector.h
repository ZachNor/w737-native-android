// SPDX-License-Identifier: Apache-2.0
// Keeps the built-in speakers out of overload: a high-pass filter and a peak limiter for 48 kHz stereo S16.
//
// Nothing else on this route limits the level: the speaker companders of the WCD934x do nothing in Linux 6.12, and
// the WSA881x driver sets the amplifier to +12 dB on every power-up. The limiter only turns loud peaks down, for a
// moment and without steps, so quiet and medium passages keep their level.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>

namespace w737 {

class SpeakerProtector {
public:
    static constexpr int kChannels = 2;
    static constexpr int kBlockFrames = 48;                // 1 ms: gains change over one block
    static constexpr int kDelayFrames = 2 * kBlockFrames;  // look-ahead
    static constexpr double kRate = 48000.0;
    static constexpr double kHighPassHz = 120.0;  // the speakers cannot play less, it only moves them
    static constexpr double kReleaseMs = 120.0;   // time to come back by a factor of e

    // Starts a new stream. ceiling_db is the highest level that comes out; 0 or more turns everything off.
    void reset(int ceiling_db) {
        *this = SpeakerProtector{};
        active_ = ceiling_db < 0;
        ceiling_db_ = ceiling_db;
        ceiling_ = static_cast<float>(32767.0 * std::pow(10.0, ceiling_db / 20.0));
        release_ = static_cast<float>(std::exp(kBlockFrames * 1000.0 / kRate / kReleaseMs));
        // Butterworth, second order
        const double k = std::tan(kPi * kHighPassHz / kRate);
        const double norm = 1.0 / (1.0 + std::sqrt(2.0) * k + k * k);
        b0_ = norm;
        a1_ = 2.0 * (k * k - 1.0) * norm;
        a2_ = (1.0 - std::sqrt(2.0) * k + k * k) * norm;
    }

    bool active() const { return active_; }
    int ceiling_db() const { return ceiling_db_; }

    // In place. What comes out is kDelayFrames late.
    void process(int16_t* samples, int frames) {
        if (!active_) return;
        for (int f = 0; f < frames; ++f) {
            const float t = static_cast<float>(pos_ + 1) / kBlockFrames;
            const float gain = gain_from_ + (gain_to_ - gain_from_) * t;
            for (int c = 0; c < kChannels; ++c) {
                int16_t& sample = samples[f * kChannels + c];
                if (sample >= 32767 || sample <= -32767) ++full_scale_;
                const int i = pos_ * kChannels + c;
                blocks_[2][i] = static_cast<float>(high_pass(c, sample));
                const long out = std::lround(blocks_[0][i] * gain);
                sample = static_cast<int16_t>(std::clamp(out, -32768L, 32767L));
            }
            if (++pos_ == kBlockFrames) next_block();
        }
    }

    // For the log
    int64_t full_scale_samples() const { return full_scale_; }  // that came in
    int64_t limited_ms() const { return limited_blocks_; }
    int64_t total_ms() const { return total_blocks_; }
    double deepest_db() const { return 20.0 * std::log10(static_cast<double>(deepest_)); }

private:
    static constexpr double kPi = 3.14159265358979323846;

    double high_pass(int c, double x) {
        const double y = b0_ * x + z1_[c];
        z1_[c] = -2.0 * b0_ * x - a1_ * y + z2_[c];
        z2_[c] = b0_ * x - a2_ * y;
        return y;
    }

    // blocks_[0] is played, blocks_[1] waits, blocks_[2] fills up. The gain at the border of two blocks fits both, so
    // the straight line between two borders never lets a peak through.
    void next_block() {
        pos_ = 0;
        std::copy(blocks_[1], blocks_[1] + kBlockSamples, blocks_[0]);
        std::copy(blocks_[2], blocks_[2] + kBlockSamples, blocks_[1]);
        float peak = 0.0f;
        for (const float v : blocks_[1]) peak = std::max(peak, std::abs(v));
        const float playing = allowed_;
        allowed_ = peak > ceiling_ ? ceiling_ / peak : 1.0f;
        gain_from_ = gain_to_;
        gain_to_ = std::min({1.0f, gain_to_ * release_, playing, allowed_});
        ++total_blocks_;
        if (gain_to_ < 1.0f) ++limited_blocks_;
        deepest_ = std::min(deepest_, gain_to_);
    }

    static constexpr int kBlockSamples = kBlockFrames * kChannels;

    bool active_ = false;
    int ceiling_db_ = 0;
    float ceiling_ = 32767.0f;
    float release_ = 1.0f;
    double b0_ = 1.0, a1_ = 0.0, a2_ = 0.0;  // b1 = -2 b0, b2 = b0
    double z1_[kChannels] = {}, z2_[kChannels] = {};
    float blocks_[3][kBlockSamples] = {};
    int pos_ = 0;
    float allowed_ = 1.0f;  // of blocks_[1]
    float gain_from_ = 1.0f, gain_to_ = 1.0f;
    float deepest_ = 1.0f;
    int64_t full_scale_ = 0, limited_blocks_ = 0, total_blocks_ = 0;
};

}  // namespace w737
