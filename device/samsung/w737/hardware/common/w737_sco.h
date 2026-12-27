// SPDX-License-Identifier: Apache-2.0
// Sound of calls through a Bluetooth headset (SCO), without the help of the audio framework.
//
// Android asks the controller to send the sound of a call to its PCM pins, which lead nowhere on this tablet. The
// Bluetooth HAL sees every HCI command, so ScoTap changes that one: the sound then comes and goes as HCI packets of
// 16-bit PCM. The HAL keeps these packets to itself and passes the sound to the audio HAL over a local socket.
//
// OFF unless persist.vendor.w737.bt_call=1. Whether the firmware of the WCN3990 sends SCO over HCI is not proven yet.
// Everything in this file is pure and runs in w737_sco_test.cpp on the build host.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

namespace w737 {

// The socket between the two HALs: SOCK_SEQPACKET in the abstract namespace. Each message starts with one byte:
// 'R' and the sample rate as uint32 (0 = no call), or 'D' and mono samples (int16) at that rate.
inline constexpr char kScoSocket[] = "w737_sco";
inline constexpr uint8_t kScoRate = 'R', kScoData = 'D';

inline std::vector<uint8_t> sco_message(uint8_t kind, const void* data, size_t bytes) {
    std::vector<uint8_t> out(1 + bytes);
    out[0] = kind;
    if (bytes > 0) std::memcpy(out.data() + 1, data, bytes);
    return out;
}

class ScoTap {
public:
    using OnRate = std::function<void(int)>;                          // 0 when the call channel closes
    using OnSound = std::function<void(const int16_t*, size_t)>;      // from the headset
    using Log = std::function<void(const std::string&)>;

    void connect(OnRate on_rate, OnSound on_sound, Log log) {
        const std::lock_guard<std::mutex> lock(mu_);
        on_rate_ = std::move(on_rate);
        on_sound_ = std::move(on_sound);
        log_ = std::move(log);
    }

    // A command on its way to the controller. HCI_Enhanced_Setup/Accept_Synchronous_Connection get the data path HCI.
    void on_command(std::vector<uint8_t>* command) {
        std::vector<uint8_t>& c = *command;
        if (c.size() < 3) return;
        const int opcode = c[0] | c[1] << 8;
        size_t shift = 3;  // where the parameters begin
        if (opcode == kAccept) {
            shift += 4;  // an address (6 bytes) instead of a handle (2 bytes)
        } else if (opcode != kSetup) {
            return;
        }
        if (c.size() < shift + kParameters) return;
        const auto at = [&](size_t i) -> uint8_t& { return c[shift + i]; };
        const int rate = at(kAirCoding) == kMsbc ? 16000 : 8000;
        {
            const std::lock_guard<std::mutex> lock(mu_);
            next_rate_ = rate;
        }
        if (at(kPath) == kHci && at(kPath + 1) == kHci) return;
        for (size_t i = 0; i < 2; ++i) {  // input, then output
            const uint32_t bandwidth = static_cast<uint32_t>(rate) * 2;
            for (size_t b = 0; b < 4; ++b) at(kBandwidth + 4 * i + b) = static_cast<uint8_t>(bandwidth >> (8 * b));
            for (size_t b = 0; b < 5; ++b) at(kHostCoding + 5 * i + b) = b == 0 ? kLinear : 0;
            at(kSampleBits + 2 * i) = 16;
            at(kSampleBits + 2 * i + 1) = 0;
            at(kSampleFormat + i) = kTwosComplement;
            at(kMsbPosition + i) = 0;
            at(kPath + i) = kHci;
            at(kUnit + i) = 0;
        }
        say("call channel asked for, " + std::to_string(rate) + " Hz, sound over HCI");
    }

    void on_event(const std::vector<uint8_t>& e) {
        if (e.size() >= 19 && e[0] == 0x2C && e[2] == 0) {  // Synchronous Connection Complete
            OnRate tell;
            int rate;
            {
                const std::lock_guard<std::mutex> lock(mu_);
                handle_ = (e[3] | e[4] << 8) & 0x0FFF;
                rate_ = rate = next_rate_;
                heard_ = sent_ = 0;
                to_send_.clear();
                tell = on_rate_;
            }
            say("call channel open, handle " + std::to_string((e[3] | e[4] << 8) & 0x0FFF));
            if (tell) tell(rate);
        } else if (e.size() >= 5 && e[0] == 0x05 && e[2] == 0) {  // Disconnection Complete
            bool ours;
            {
                const std::lock_guard<std::mutex> lock(mu_);
                ours = handle_ >= 0 && handle_ == ((e[3] | e[4] << 8) & 0x0FFF);
            }
            if (ours) end();
        }
    }

    // A SCO packet from the controller. True: it belongs to the call and Android must not see it. *reply goes back to
    // the controller: the same amount of sound, which also sets the pace.
    bool on_packet(const std::vector<uint8_t>& p, std::vector<uint8_t>* reply) {
        reply->clear();
        if (p.size() < 3) return false;
        std::vector<int16_t> sound((p.size() - 3) / 2);
        OnSound tell;
        {
            const std::lock_guard<std::mutex> lock(mu_);
            if (handle_ < 0 || ((p[0] | p[1] << 8) & 0x0FFF) != handle_) return false;
            const bool lost = (p[1] >> 4 & 3) == 2;
            if (!lost && !sound.empty()) std::memcpy(sound.data(), p.data() + 3, sound.size() * 2);
            heard_ += 1;
            *reply = p;
            (*reply)[1] &= 0x0F;
            std::vector<int16_t> out(sound.size());
            const size_t n = std::min(out.size(), to_send_.size());
            std::copy_n(to_send_.begin(), n, out.begin());
            to_send_.erase(to_send_.begin(), to_send_.begin() + static_cast<std::ptrdiff_t>(n));
            if (n > 0) sent_ += 1;
            std::fill(reply->begin() + 3, reply->end(), static_cast<uint8_t>(0));
            if (!out.empty()) std::memcpy(reply->data() + 3, out.data(), out.size() * 2);
            tell = on_sound_;
        }
        if (tell && !sound.empty()) tell(sound.data(), sound.size());
        return true;
    }

    // Sound for the headset. What is older than 120 ms is dropped, so that the delay cannot grow.
    void speak(const int16_t* samples, size_t count) {
        const std::lock_guard<std::mutex> lock(mu_);
        if (handle_ < 0) return;
        to_send_.insert(to_send_.end(), samples, samples + count);
        const size_t limit = static_cast<size_t>(rate_) * 120 / 1000;
        if (to_send_.size() > limit) {
            to_send_.erase(to_send_.begin(), to_send_.end() - static_cast<std::ptrdiff_t>(limit));
        }
    }

    // The call channel or the whole controller is gone.
    void end() {
        OnRate tell;
        std::string text;
        {
            const std::lock_guard<std::mutex> lock(mu_);
            if (handle_ < 0) return;
            handle_ = -1;
            rate_ = 0;
            to_send_.clear();
            text = "call channel closed: " + std::to_string(heard_) + " packets heard, " + std::to_string(sent_) +
                   " with sound for the headset";
            tell = on_rate_;
        }
        say(text);
        if (tell) tell(0);
    }

    int rate() const {
        const std::lock_guard<std::mutex> lock(mu_);
        return rate_;
    }

private:
    static constexpr int kSetup = 0x043D, kAccept = 0x043E;
    // Offsets in the parameters of the first command, whose handle has 2 bytes
    static constexpr size_t kAirCoding = 10, kBandwidth = 24, kHostCoding = 32, kSampleBits = 42, kSampleFormat = 46,
                            kMsbPosition = 48, kPath = 50, kUnit = 52, kParameters = 59;
    static constexpr uint8_t kLinear = 0x04, kMsbc = 0x05, kTwosComplement = 0x02, kHci = 0x00;

    void say(const std::string& text) {
        Log log;
        {
            const std::lock_guard<std::mutex> lock(mu_);
            log = log_;
        }
        if (log) log(text);
    }

    mutable std::mutex mu_;
    OnRate on_rate_;
    OnSound on_sound_;
    Log log_;
    int handle_{-1};
    int rate_{0};
    int next_rate_{8000};
    std::deque<int16_t> to_send_;
    int64_t heard_{0}, sent_{0};
};

// Between the 48 kHz of the audio HAL and the rate of a call, a whole number of times lower. Low-pass: windowed sinc.
class RateStep {
public:
    explicit RateStep(int factor) : factor_(factor), taps_(static_cast<size_t>(16 * factor + 1)), past_(taps_.size()) {
        const double middle = static_cast<double>(taps_.size() - 1) / 2, cut = 0.45 / factor;
        double sum = 0;
        for (size_t i = 0; i < taps_.size(); ++i) {
            const double x = static_cast<double>(i) - middle, turn = 2 * kPi * static_cast<double>(i) / (2 * middle);
            const double sinc = x == 0 ? 2 * cut : std::sin(2 * kPi * cut * x) / (kPi * x);
            taps_[i] = sinc * (0.5 - 0.5 * std::cos(turn));
            sum += taps_[i];
        }
        for (double& t : taps_) t /= sum;
    }

    // 48 kHz stereo in, mono at the low rate out
    void down(const int16_t* stereo, size_t frames, std::vector<int16_t>* out) {
        for (size_t i = 0; i < frames; ++i) {
            push((stereo[2 * i] + stereo[2 * i + 1]) / 2.0);
            if (++phase_ < factor_) continue;
            phase_ = 0;
            out->push_back(sample(1.0));
        }
    }
    // Mono at the low rate in, 48 kHz stereo out
    void up(const int16_t* mono, size_t count, std::vector<int16_t>* out) {
        for (size_t i = 0; i < count; ++i) {
            for (int k = 0; k < factor_; ++k) {
                push(k == 0 ? mono[i] : 0.0);
                const int16_t s = sample(factor_);
                out->push_back(s);
                out->push_back(s);
            }
        }
    }

private:
    static constexpr double kPi = 3.14159265358979323846;
    void push(double x) {
        newest_ = (newest_ + 1) % past_.size();
        past_[newest_] = x;
    }
    int16_t sample(double gain) const {
        double y = 0;
        size_t at = newest_;
        for (const double t : taps_) {
            y += t * past_[at];
            at = at == 0 ? past_.size() - 1 : at - 1;
        }
        return static_cast<int16_t>(std::clamp(std::lround(y * gain), -32768L, 32767L));
    }

    const int factor_;
    std::vector<double> taps_, past_;
    size_t newest_{0};
    int phase_{0};
};

}  // namespace w737
