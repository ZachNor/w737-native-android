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

#include <sys/stat.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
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

// What the packets of a call look like, to find out where a sound breaks. Costs next to nothing, always on.
struct ScoNumbers {
    int64_t flag[4]{};              // Packet_Status_Flag: good, maybe wrong, nothing received, partly lost
    int64_t late{0}, very_late{0};  // more than 12 or 25 ms after the one before; one packet is 7.5 ms
    int64_t odd{0};                 // another size than the first packet
    int64_t top{0}, jumps{0};       // samples at full scale; neighbours more than 1.5 full scales apart (wrapped around)
    // To the headset, only while something plays: packets full of sound, partly full, empty; pauses that were too long to
    // be holes; samples thrown away
    int64_t out_full{0}, out_part{0}, out_hole{0}, out_stops{0}, dropped_out{0};
    int64_t sends{0}, slow_sends{0}, longest_send_us{0};  // giving the answer to the kernel, on the reading thread
    int64_t longest_gap_us{0};
    size_t bytes{0};
    int peak{0};

    void sound(const int16_t* s, size_t n, int16_t* last) {
        for (size_t i = 0; i < n; ++i) {
            const int v = s[i];
            peak = std::max(peak, std::abs(v));
            top += v >= 32767 || v <= -32768;
            jumps += std::abs(v - *last) > 49152;
            *last = s[i];
        }
    }
    std::string text() const {
        const auto n = [](int64_t v) { return std::to_string(v); };
        return "flags " + n(flag[0]) + "/" + n(flag[1]) + "/" + n(flag[2]) + "/" + n(flag[3]) + ", " +
               std::to_string(bytes) + " bytes, odd " + n(odd) + ", late " + n(late) + "/" + n(very_late) +
               ", longest gap " + n(longest_gap_us) + " us, peak " + std::to_string(peak) + ", full scale " + n(top) +
               ", wrapped " + n(jumps) + ", out full " + n(out_full) + " part " +
               n(out_part) + " holes " + n(out_hole) + " stops " + n(out_stops) + " dropped " + n(dropped_out) + ", sends slow " +
               n(slow_sends) + " of " + n(sends) + " longest " + n(longest_send_us) + " us";
    }
};

// The sound on its way to the headset. The stream of Android and the headset have different clocks and Android writes
// 20 ms at once, so: collect 40 ms before the first sound, and when it runs dry let it die away and collect again. A
// packet that is cut off to zero is a click, and many of them are the rattle of 2026-12-27.
class ScoOutput {
public:
    void reset(int rate) {
        queue_.clear();
        rate_ = rate;
        running_ = false;
        last_ = 0;
        ramp_ = 0;
        empty_ = 0;
        heard_ = false;
    }
    void add(const int16_t* samples, size_t count, ScoNumbers* numbers) {
        queue_.insert(queue_.end(), samples, samples + count);
        const size_t limit = static_cast<size_t>(rate_) * 160 / 1000;
        if (queue_.size() > limit) {
            numbers->dropped_out += static_cast<int64_t>(queue_.size() - limit);
            queue_.erase(queue_.begin(), queue_.end() - static_cast<std::ptrdiff_t>(limit));
        }
    }
    void take(std::vector<int16_t>* out, ScoNumbers* numbers) {
        if (!running_ && queue_.size() >= static_cast<size_t>(rate_) * kCollectMs / 1000) {
            running_ = true;
            ramp_ = 0;
        }
        const size_t n = running_ ? std::min(out->size(), queue_.size()) : 0;
        const int fade = rate_ / 200;  // 5 ms
        for (size_t i = 0; i < n; ++i) {
            const int gain = std::min(ramp_, fade);
            (*out)[i] = static_cast<int16_t>(queue_[i] * gain / std::max(fade, 1));
            if (ramp_ < fade) ++ramp_;
        }
        if (n > 0) last_ = (*out)[n - 1];
        queue_.erase(queue_.begin(), queue_.begin() + static_cast<std::ptrdiff_t>(n));
        for (size_t i = n; i < out->size(); ++i) {
            last_ = last_ * 15 / 16;  // gone after about 5 ms at 16 kHz
            (*out)[i] = static_cast<int16_t>(last_);
        }
        if (n < out->size()) running_ = false;
        count(n, out->size(), numbers);
    }
    size_t size() const { return queue_.size(); }

private:
    static constexpr int kCollectMs = 40;
    void count(size_t n, size_t wanted, ScoNumbers* numbers) {
        if (n == 0) {
            empty_ += 1;
            return;
        }
        if (heard_ && empty_ > 0) (empty_ <= 40 ? numbers->out_hole : numbers->out_stops) += empty_ <= 40 ? empty_ : 1;
        empty_ = 0;
        heard_ = true;
        (n == wanted ? numbers->out_full : numbers->out_part) += 1;
    }

    std::deque<int16_t> queue_;
    int rate_{8000};
    int ramp_{0};
    int last_{0};
    bool running_{false};
    bool heard_{false};
    int64_t empty_{0};  // packets in a row; up to 300 ms count as a hole, more as a stop
};

// When the audio HAL may write the next piece. Every packet that the headset sends takes one of the same size away at the
// other end, so its own sound is the clock. A timer runs a little slow, and the other end ran dry again and again.
class ScoPace {
public:
    void reset(int rate) {
        rate_ = rate;
        waiting_ = 0;
    }
    bool may_write() const { return waiting_ <= static_cast<int64_t>(rate_) * kAheadMs / 1000; }
    void written(size_t samples) { waiting_ += static_cast<int64_t>(samples); }
    void heard(size_t samples) { waiting_ = std::max<int64_t>(0, waiting_ - static_cast<int64_t>(samples)); }

    static constexpr int kAheadMs = 40;

private:
    int rate_{0};
    int64_t waiting_{0};  // samples sent and not played yet, as far as the packets of the headset tell
};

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
                heard_ = 0;
                numbers_ = {};
                last_ = 0;
                kept_.clear();
                output_.reset(rate);
                kept_out_.clear();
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
        std::string report;
        {
            const std::lock_guard<std::mutex> lock(mu_);
            if (handle_ < 0 || ((p[0] | p[1] << 8) & 0x0FFF) != handle_) return false;
            const bool lost = (p[1] >> 4 & 3) == 2;
            if (!lost && !sound.empty()) std::memcpy(sound.data(), p.data() + 3, sound.size() * 2);
            heard_ += 1;
            const auto now = std::chrono::steady_clock::now();
            numbers_.flag[p[1] >> 4 & 3] += 1;
            if (heard_ == 1) {
                numbers_.bytes = p.size() - 3;
            } else {
                const int64_t gap = std::chrono::duration_cast<std::chrono::microseconds>(now - before_).count();
                numbers_.late += gap > 12000;
                numbers_.very_late += gap > 25000;
                numbers_.longest_gap_us = std::max(numbers_.longest_gap_us, gap);
                numbers_.odd += p.size() - 3 != numbers_.bytes;
            }
            before_ = now;
            // As it comes from the controller, whatever the flag says
            std::vector<int16_t> raw(sound.size());
            if (!raw.empty()) std::memcpy(raw.data(), p.data() + 3, raw.size() * 2);
            numbers_.sound(raw.data(), raw.size(), &last_);
            if (keep_ && kept_.size() < kKeep) kept_.insert(kept_.end(), raw.begin(), raw.end());
            *reply = p;
            (*reply)[1] &= 0x0F;
            std::vector<int16_t> out(sound.size());
            output_.take(&out, &numbers_);
            if (keep_ && kept_out_.size() < kKeep) kept_out_.insert(kept_out_.end(), out.begin(), out.end());
            std::fill(reply->begin() + 3, reply->end(), static_cast<uint8_t>(0));
            if (!out.empty()) std::memcpy(reply->data() + 3, out.data(), out.size() * 2);
            tell = on_sound_;
            if (heard_ % 667 == 0) report = numbers_.text();  // every 5 s
        }
        if (!report.empty()) say(report);
        if (tell && !sound.empty()) tell(sound.data(), sound.size());
        return true;
    }

    // Sound for the headset. What is older than 160 ms is dropped, so that the delay cannot grow.
    void speak(const int16_t* samples, size_t count) {
        const std::lock_guard<std::mutex> lock(mu_);
        if (handle_ < 0) return;
        output_.add(samples, count, &numbers_);
    }

    // The call channel or the whole controller is gone.
    void end() {
        OnRate tell;
        Save save;
        std::vector<int16_t> kept, kept_out;
        std::string text;
        {
            const std::lock_guard<std::mutex> lock(mu_);
            if (handle_ < 0) return;
            handle_ = -1;
            text = "call channel closed: " + std::to_string(heard_) + " packets heard; " + numbers_.text();
            output_.reset(rate_);
            rate_ = 0;
            tell = on_rate_;
            kept.swap(kept_);
            kept_out.swap(kept_out_);
            save = save_;
        }
        say(text);
        if (save && !kept.empty()) save(kept, kept_out);
        if (tell) tell(0);
    }

    // How long the reading thread was busy with an answer
    void on_sent(int64_t us) {
        const std::lock_guard<std::mutex> lock(mu_);
        numbers_.sends += 1;
        numbers_.slow_sends += us > 3000;
        numbers_.longest_send_us = std::max(numbers_.longest_send_us, us);
    }

    // For a test: keeps the first 90 s of a call as they came from the controller and as they went to it.
    using Save = std::function<void(const std::vector<int16_t>&, const std::vector<int16_t>&)>;
    void keep(Save save) {
        const std::lock_guard<std::mutex> lock(mu_);
        keep_ = save != nullptr;
        save_ = std::move(save);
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
    ScoOutput output_;
    int64_t heard_{0};
    ScoNumbers numbers_;
    int16_t last_{0};
    std::chrono::steady_clock::time_point before_{};
    static constexpr size_t kKeep = 16000 * 90;
    bool keep_{false};
    Save save_;
    std::vector<int16_t> kept_, kept_out_;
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

// Raw little-endian samples into a file that adb can read. Tests only.
inline bool sco_save(const char* path, const std::vector<int16_t>& samples) {
    std::FILE* const f = std::fopen(path, "wbe");
    if (!f) return false;
    const bool ok = std::fwrite(samples.data(), 2, samples.size(), f) == samples.size();
    static_cast<void>(::fchmod(::fileno(f), 0644));
    return std::fclose(f) == 0 && ok;
}

}  // namespace w737
