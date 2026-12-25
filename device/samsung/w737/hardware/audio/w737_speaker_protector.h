// SPDX-License-Identifier: Apache-2.0
// Keeps the built-in speakers out of overload: a high-pass filter, a fixed gain and a peak limiter for 48 kHz
// stereo S16.
//
// Nothing else on this route limits the level: the speaker companders of the WCD934x do nothing in Linux 6.12, and
// the WSA881x driver sets the amplifier to +12 dB on every power-up. The gain makes everything louder; the limiter
// behind it only turns loud peaks down, for a moment, without steps and with a soft knee.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>

namespace w737 {

struct SpeakerLimits {
    double ceiling_db = 0.0;     // highest level that comes out, in dBFS; 0 or more turns everything off
    double high_pass_hz = 65.0;  // 0 = no filter
    double gain_db = 0.0;        // in front of the limiter
};

class SpeakerProtector {
public:
    static constexpr int kChannels = 2;
    static constexpr int kBlockFrames = 48;                // 1 ms: gains change over one block
    static constexpr int kDelayFrames = 2 * kBlockFrames;  // look-ahead
    static constexpr double kRate = 48000.0;
    static constexpr double kKneeDb = 2.0;        // the limiter begins 1 dB below the ceiling
    static constexpr double kReleaseMs = 120.0;   // time to come back by a factor of e

    // Starts a new stream.
    void reset(const SpeakerLimits& limits) {
        *this = SpeakerProtector{};
        limits_ = limits;
        active_ = limits.ceiling_db < 0.0;
        pre_gain_ = std::pow(10.0, limits.gain_db / 20.0);
        release_ = static_cast<float>(std::exp(kBlockFrames * 1000.0 / kRate / kReleaseMs));
        if (limits.high_pass_hz <= 0.0) return;
        // Butterworth, second order
        filter_ = true;
        const double k = std::tan(kPi * limits.high_pass_hz / kRate);
        const double norm = 1.0 / (1.0 + std::sqrt(2.0) * k + k * k);
        b0_ = norm;
        a1_ = 2.0 * (k * k - 1.0) * norm;
        a2_ = (1.0 - std::sqrt(2.0) * k + k * k) * norm;
    }

    bool active() const { return active_; }
    const SpeakerLimits& limits() const { return limits_; }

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
                blocks_[2][i] = static_cast<float>(high_pass(c, sample) * pre_gain_);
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

    // The gain that a block with this peak needs
    float allowed_gain(float peak) const {
        const double in = 20.0 * std::log10(std::max(static_cast<double>(peak), 1.0) / 32767.0);
        const double over = in - limits_.ceiling_db;
        double out = in;
        if (over >= kKneeDb / 2) {
            out = limits_.ceiling_db;
        } else if (over > -kKneeDb / 2) {
            out = in - (over + kKneeDb / 2) * (over + kKneeDb / 2) / (2 * kKneeDb);
        }
        return static_cast<float>(std::pow(10.0, (out - in) / 20.0));
    }

    double high_pass(int c, double x) {
        if (!filter_) return x;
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
        allowed_ = allowed_gain(peak);
        gain_from_ = gain_to_;
        gain_to_ = std::min({1.0f, gain_to_ * release_, playing, allowed_});
        ++total_blocks_;
        if (gain_to_ < 1.0f) ++limited_blocks_;
        deepest_ = std::min(deepest_, gain_to_);
    }

    static constexpr int kBlockSamples = kBlockFrames * kChannels;

    bool active_ = false;
    bool filter_ = false;
    SpeakerLimits limits_;
    double pre_gain_ = 1.0;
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
