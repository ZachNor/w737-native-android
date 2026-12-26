// SPDX-License-Identifier: Apache-2.0
// Microphone capture logic, independent of AIDL and TinyALSA so it can be tested on the build host.
#pragma once

#include "w737_playback.h"  // StreamCommand

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace w737 {

// hw:Book2,1 (MultiMedia2 <- SLIMBUS_0_TX). The ADSP route needs exactly 2 channels, and the driver
// does not reject mono, so the HAL must never ask for anything else.
inline constexpr unsigned kMicPcmDevice = 1;
inline constexpr int kCaptureRate = 48000;
inline constexpr int kCaptureChannels = 2;
inline constexpr int kCaptureFrameBytes = kCaptureChannels * 2;
inline constexpr int kCapturePeriodFrames = 960;
inline constexpr int kCapturePeriodCount = 4;
inline constexpr int kCaptureBufferFrames = kCapturePeriodFrames * kCapturePeriodCount;
inline constexpr int kCaptureRingFrames = 2 * kCaptureBufferFrames;  // 160 ms

// "DEC0/1 Volume": 1 dB steps, 84 = 0 dB.
inline std::string describe_mic_gains(const std::function<bool(const char*, int*)>& read) {
    std::string out;
    for (const char* name : {"DEC0 Volume", "DEC1 Volume"}) {
        if (!out.empty()) out += ", ";
        int raw = 0;
        char text[32] = "=unreadable";
        if (read(name, &raw)) std::snprintf(text, sizeof(text), "=%d (%+d dB)", raw, raw - 84);
        out += std::string(name) + text;
    }
    return out;
}

// Level of everything read from the PCM in one session, per channel.
class CaptureLevels {
public:
    void add(const int16_t* samples, int frames) {
        for (int i = 0; i < frames; ++i) {
            for (int c = 0; c < kCaptureChannels; ++c) {
                const int magnitude = std::abs(static_cast<int>(samples[i * kCaptureChannels + c]));
                peak_[c] = std::max(peak_[c], magnitude);
                sum_[c] += static_cast<double>(magnitude) * magnitude;
                if (magnitude >= 32767) ++clipped_[c];
            }
        }
        frames_ += frames;
    }

    int64_t frames() const { return frames_; }
    int64_t clipped(int c) const { return clipped_[c]; }
    double peak_db(int c) const { return dbfs(peak_[c]); }
    double rms_db(int c) const {
        return frames_ == 0 ? dbfs(0) : dbfs(std::sqrt(sum_[c] / static_cast<double>(frames_)));
    }

    std::string describe() const {
        char text[200];
        std::snprintf(text, sizeof(text),
                      "%lld frames, L peak %.1f rms %.1f dBFS clip %lld, "
                      "R peak %.1f rms %.1f dBFS clip %lld",
                      static_cast<long long>(frames_), peak_db(0), rms_db(0),
                      static_cast<long long>(clipped_[0]), peak_db(1), rms_db(1),
                      static_cast<long long>(clipped_[1]));
        return text;
    }

private:
    // -96 for digital silence.
    static double dbfs(double level) {
        return level <= 0.0 ? -96.0 : std::max(-96.0, 20.0 * std::log10(level / 32768.0));
    }

    int64_t frames_ = 0;
    int peak_[kCaptureChannels] = {};
    double sum_[kCaptureChannels] = {};
    int64_t clipped_[kCaptureChannels] = {};
};

// Notices a PCM that delivers audio faster than it can be recorded, i.e. the same data over and over.
//
// Counts how far the data is ahead of the clock. A real PCM can only get ahead by one hardware buffer
// (80 ms), read at once after the reader was late; the rest of the limit is margin. Time counts 25%
// extra, so that a codec clock slightly faster than the CPU clock never adds up to a false alarm.
class CaptureRateGuard {
public:
    static constexpr int64_t kLimitUs = 250'000;

    // `frames` were read by `now_us`, counted from the start of the PCM. Returns false if too fast.
    bool add(int frames, int64_t now_us) {
        const int64_t elapsed = now_us - last_us_;
        last_us_ = now_us;
        ahead_us_ = std::max<int64_t>(0, ahead_us_ - elapsed - elapsed / 4);
        ahead_us_ += int64_t{frames} * 1'000'000 / kCaptureRate;
        return ahead_us_ <= kLimitUs;
    }

private:
    int64_t last_us_ = 0;
    int64_t ahead_us_ = 0;
};

// Hides the pulse of the microphones powering up: nearly full scale in the first 10 ms, then an offset
// that decays below -30 dBFS within 100 ms. Silences the start of a session, then fades in linearly.
class CaptureFadeIn {
public:
    CaptureFadeIn(int silent_frames, int fade_frames) : silent_(silent_frames), fade_(fade_frames) {}

    void apply(int16_t* samples, int frames) {
        for (int i = 0; i < frames && position_ < silent_ + fade_; ++i, ++position_) {
            const int step = std::max(0, position_ - silent_ + 1);  // 0 = silent, fade_ + 1 = full
            for (int c = 0; c < kCaptureChannels; ++c) {
                int16_t& sample = samples[i * kCaptureChannels + c];
                sample = static_cast<int16_t>(sample * step / (fade_ + 1));
            }
        }
    }

private:
    const int silent_;
    const int fade_;
    int position_ = 0;
};

// Errors are returned as negative errno values. Only the capture thread calls this.
class CapturePcm {
public:
    virtual ~CapturePcm() = default;
    virtual bool open(std::string* error) = 0;       // routes the mixer, opens and starts the PCM
    virtual int read(void* data, int frames) = 0;    // frames read; -EAGAIN if empty
    virtual int wait(int timeout_ms) = 0;            // >0 readable, 0 timeout
    virtual int restart() = 0;                       // recover from an overrun
    virtual std::string gains() = 0;
    virtual void close() = 0;
};

struct CaptureTiming {
    int poll_ms = 20;            // longest time before the reader notices a stop request
    int close_wait_ms = 300;     // how long stop() waits for the PCM to close
    int wedge_ms = 2'000;        // a DSP call this slow means the ADSP no longer answers
    int stall_ms = 500;          // no data for this long closes the PCM
    int xrun_window_ms = 10'000;
    int min_backoff_ms = 10'000;
    int max_backoff_ms = 160'000;
    int stable_ms = 60'000;      // capturing this long resets the backoff
    int silent_frames = 5 * kCapturePeriodFrames;  // 100 ms at the start of each session
    int fade_frames = kCapturePeriodFrames;        // then 20 ms
};

// Owns the capture PCM. One thread opens, reads and closes it, so there is never more than one
// handle: a start() during a slow close waits until that close has finished.
//
// The kernel waits up to 5 s for each ADSP command and cannot be interrupted, so stream threads never
// touch the PCM. They only read from the ring, and get silence at the normal pace if there is no data.
//
// An overrun restart sends the same CLOSE/OPEN commands to the ADSP as closing the PCM, so it is tried
// only once per xrun_window_ms. If the ADSP stops answering, capture stays off until this service
// restarts, because every further attempt would also block the speaker, which shares the card lock.
class MicCapture {
public:
    using Log = std::function<void(const std::string&)>;
    using Token = uint64_t;  // identifies one capture session; 0 = none

    MicCapture(std::unique_ptr<CapturePcm> pcm, Log log, CaptureTiming timing = {})
        : pcm_(std::move(pcm)),
          log_(std::move(log)),
          timing_(timing),
          ring_(static_cast<size_t>(kCaptureRingFrames) * kCaptureChannels),
          backoff_ms_(timing.min_backoff_ms),
          thread_([this] { run(); }) {}

    ~MicCapture() {
        {
            std::lock_guard<std::mutex> lock(mu_);
            quit_ = true;
            active_ = 0;
        }
        cv_.notify_all();
        thread_.join();
    }

    MicCapture(const MicCapture&) = delete;
    MicCapture& operator=(const MicCapture&) = delete;

    // Asks for the PCM to be opened and returns at once.
    Token start() {
        std::unique_lock<std::mutex> lock(mu_);
        const Token token = ++last_token_;
        active_ = token;
        clear_ring_locked();
        lost_frames_ = 0;
        const bool disabled = wedged_;
        cv_.notify_all();
        lock.unlock();
        if (disabled) log_("mic start: silent, capture is wedged until reboot");
        return token;
    }

    // Ends the session, drops everything still in the ring and waits a short time for the PCM to
    // close. Returns false if the close is still running. A stale token is ignored.
    bool stop(Token token) {
        bool closed;
        {
            std::unique_lock<std::mutex> lock(mu_);
            if (token == 0 || token != active_) return true;
            active_ = 0;
            clear_ring_locked();
            cv_.notify_all();
            closed = cv_.wait_for(lock, ms(timing_.close_wait_ms),
                                  [this] { return !pcm_busy_ || active_ != 0; });
        }
        if (!closed) {
            log_("mic PCM still closing after " + std::to_string(timing_.close_wait_ms) + " ms");
        }
        return closed;
    }

    // Reads up to `frames` frames. Returns silence for all of them if no data arrives in time.
    int read(Token token, void* out, int frames, const std::atomic<bool>& stop) {
        if (frames <= 0) return 0;
        frames = std::min(frames, kCaptureRingFrames);
        const auto begin = Clock::now();
        const auto duration = std::chrono::microseconds(int64_t{frames} * 1'000'000 / kCaptureRate);
        int copied = 0;
        {
            std::unique_lock<std::mutex> lock(mu_);
            while (!stop.load(std::memory_order_acquire)) {
                const bool mine = token != 0 && token == active_;
                if (mine && ring_count_ >= frames) break;
                // A running PCM may be a little late. Otherwise keep the pace of a real device.
                const auto limit = begin + duration + ms(mine && reading_ ? 2 * timing_.poll_ms : 0);
                const auto now = Clock::now();
                if (now >= limit) break;
                cv_.wait_until(lock, std::min(limit, now + ms(timing_.poll_ms)));
            }
            if (token != 0 && token == active_) copied = pop_locked(out, frames);
        }
        if (copied == 0) {
            copied = frames;
            std::memset(out, 0, bytes(frames));
        }
        // Checked last, so nothing recorded before the mute gets out of the ring either.
        if (mute_.load(std::memory_order_seq_cst)) std::memset(out, 0, bytes(copied));
        return copied;
    }

    void set_mute(bool mute) {
        std::lock_guard<std::mutex> lock(mu_);
        if (mute_.exchange(mute, std::memory_order_seq_cst) && !mute) {
            // Do not play back what was said while muted, including the period being recorded now.
            clear_ring_locked();
            skip_frames_ = kCapturePeriodFrames;
        }
    }

    // Frames lost since the last call.
    int take_lost_frames() {
        std::lock_guard<std::mutex> lock(mu_);
        return static_cast<int>(std::min<int64_t>(std::exchange(lost_frames_, 0), INT32_MAX));
    }

    bool wedged() const {
        std::lock_guard<std::mutex> lock(mu_);
        return wedged_;
    }

private:
    using Clock = std::chrono::steady_clock;

    static std::chrono::milliseconds ms(int64_t value) { return std::chrono::milliseconds(value); }
    static size_t bytes(int frames) { return static_cast<size_t>(frames) * kCaptureFrameBytes; }
    static int64_t elapsed_ms(Clock::time_point since) {
        return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - since).count();
    }

    void run() {
        std::unique_lock<std::mutex> lock(mu_);
        while (!quit_) {
            if (active_ == 0 || wedged_) {
                cv_.wait(lock);
                continue;
            }
            if (Clock::now() < retry_at_) {
                cv_.wait_until(lock, retry_at_);
                continue;
            }
            const Token token = active_;
            pcm_busy_ = true;
            lock.unlock();
            session(token);
            lock.lock();
            pcm_busy_ = false;
            cv_.notify_all();
        }
    }

    // One open/read/close cycle, without holding mu_ during any PCM call.
    void session(Token token) {
        auto begin = Clock::now();
        std::string error;
        if (!pcm_->open(&error)) {
            const int64_t open_ms = elapsed_ms(begin);
            log_("mic PCM open failed after " + std::to_string(open_ms) + " ms: " + error);
            note_duration("open", open_ms);
            back_off();
            return;
        }
        log_("mic PCM open: period " + std::to_string(kCapturePeriodFrames) + ", buffer " +
             std::to_string(kCaptureBufferFrames) + " frames, " + std::to_string(elapsed_ms(begin)) +
             " ms");
        begin = Clock::now();
        set_reading(true);
        CaptureLevels levels;
        int xruns = 0;
        const std::string failure = read_until_stopped(token, &levels, &xruns);
        set_reading(false);
        if (!failure.empty()) log_("mic capture: " + failure);
        const bool stable = elapsed_ms(begin) >= timing_.stable_ms;

        const std::string gains = pcm_->gains();
        begin = Clock::now();
        pcm_->close();
        const int64_t close_ms = elapsed_ms(begin);
        log_("mic PCM closed: " + levels.describe() + ", " + std::to_string(xruns) +
             " overruns, close_ms " + std::to_string(close_ms) + ", " + gains);
        note_duration("close", close_ms);
        if (stable) backoff_ms_ = timing_.min_backoff_ms;
        if (!failure.empty()) back_off();
    }

    // Returns the reason if the PCM failed, or an empty string if the session was stopped.
    std::string read_until_stopped(Token token, CaptureLevels* levels, int* xruns) {
        std::vector<int16_t> period(static_cast<size_t>(kCapturePeriodFrames) * kCaptureChannels);
        const auto begin = Clock::now();
        CaptureRateGuard rate_guard;
        CaptureFadeIn fade_in(timing_.silent_frames, timing_.fade_frames);
        auto last_data = begin;
        auto last_xrun = Clock::time_point::min();
        while (is_active(token)) {
            int n = pcm_->read(period.data(), kCapturePeriodFrames);
            if (n > 0) {
                n = std::min(n, kCapturePeriodFrames);
                fade_in.apply(period.data(), n);  // first, so the logged levels leave out the pulse
                levels->add(period.data(), n);
                last_data = Clock::now();
                const int64_t now_us =
                        std::chrono::duration_cast<std::chrono::microseconds>(last_data - begin).count();
                if (!rate_guard.add(n, now_us)) {
                    drop_ring(token);  // it holds the same bad data
                    return "data faster than real time, " +
                           std::to_string(levels->frames() * 1000 / kCaptureRate) + " ms of audio in " +
                           std::to_string(now_us / 1000) + " ms";
                }
                push(token, period.data(), n);
                continue;
            }
            if (n == 0 || n == -EAGAIN) {
                if (elapsed_ms(last_data) >= timing_.stall_ms) return "no data from the DSP";
                const auto asked = Clock::now();
                n = pcm_->wait(timing_.poll_ms);
                if (n >= 0) {
                    // poll() can report "ready" although there is nothing to read. Never spin on that.
                    if (n > 0 && Clock::now() - asked < ms(1)) pause_unless_stopped(token);
                    continue;
                }
            }
            if (n == -EINTR) continue;
            if (n != -EPIPE && n != -ESTRPIPE) return "read failed (" + std::to_string(n) + ")";
            ++*xruns;
            add_lost(kCaptureBufferFrames);  // at least this much was overwritten
            const auto now = Clock::now();
            if (last_xrun != Clock::time_point::min() &&
                now - last_xrun < ms(timing_.xrun_window_ms)) {
                return "repeated overruns";
            }
            last_xrun = now;
            log_("mic overrun, restarting once");
            const int restarted = pcm_->restart();
            const int64_t restart_ms = elapsed_ms(now);
            note_duration("restart", restart_ms);
            if (restarted < 0) return "restart failed (" + std::to_string(restarted) + ")";
            if (restart_ms >= timing_.wedge_ms) return "restart too slow";
            last_data = Clock::now();
        }
        return {};
    }

    void pause_unless_stopped(Token token) {
        std::unique_lock<std::mutex> lock(mu_);
        cv_.wait_for(lock, ms(2), [&] { return token != active_; });
    }

    void note_duration(const char* what, int64_t duration_ms) {
        if (duration_ms < timing_.wedge_ms) return;
        {
            std::lock_guard<std::mutex> lock(mu_);
            wedged_ = true;
        }
        log_(std::string("capture wedged: PCM ") + what + " took " + std::to_string(duration_ms) +
             " ms, microphone disabled until reboot");
    }

    void back_off() {
        const int delay = backoff_ms_;
        backoff_ms_ = std::min(backoff_ms_ * 2, timing_.max_backoff_ms);
        {
            std::lock_guard<std::mutex> lock(mu_);
            if (wedged_) return;
            retry_at_ = Clock::now() + ms(delay);
        }
        log_("mic silent for " + std::to_string(delay) + " ms");
    }

    bool is_active(Token token) {
        std::lock_guard<std::mutex> lock(mu_);
        return token == active_;
    }

    void set_reading(bool reading) {
        std::lock_guard<std::mutex> lock(mu_);
        reading_ = reading;
    }

    void add_lost(int frames) {
        std::lock_guard<std::mutex> lock(mu_);
        lost_frames_ += frames;
    }

    void drop_ring(Token token) {
        std::lock_guard<std::mutex> lock(mu_);
        if (token == active_) clear_ring_locked();
    }

    void push(Token token, const int16_t* samples, int frames) {
        std::lock_guard<std::mutex> lock(mu_);
        if (token != active_) return;  // stopped meanwhile: must not reach the next session
        const int skipped = std::min(skip_frames_, frames);
        skip_frames_ -= skipped;
        for (int i = skipped; i < frames; ++i) {
            const int at = (ring_head_ + ring_count_) % kCaptureRingFrames;
            std::memcpy(&ring_[static_cast<size_t>(at) * kCaptureChannels],
                        samples + static_cast<size_t>(i) * kCaptureChannels, kCaptureFrameBytes);
            if (ring_count_ < kCaptureRingFrames) {
                ++ring_count_;
            } else {  // drop the oldest frame
                ring_head_ = (ring_head_ + 1) % kCaptureRingFrames;
                ++lost_frames_;
            }
        }
        cv_.notify_all();
    }

    int pop_locked(void* out, int frames) {
        const int count = std::min(frames, ring_count_);
        const int first = std::min(count, kCaptureRingFrames - ring_head_);
        auto* to = static_cast<uint8_t*>(out);
        std::memcpy(to, &ring_[static_cast<size_t>(ring_head_) * kCaptureChannels], bytes(first));
        std::memcpy(to + bytes(first), ring_.data(), bytes(count - first));
        ring_head_ = (ring_head_ + count) % kCaptureRingFrames;
        ring_count_ -= count;
        return count;
    }

    void clear_ring_locked() {
        std::fill(ring_.begin(), ring_.end(), int16_t{0});
        ring_head_ = 0;
        ring_count_ = 0;
        skip_frames_ = 0;
    }

    const std::unique_ptr<CapturePcm> pcm_;
    const Log log_;
    const CaptureTiming timing_;

    mutable std::mutex mu_;
    std::condition_variable cv_;
    bool quit_ = false;
    bool pcm_busy_ = false;  // from before open() until close() has returned
    bool reading_ = false;
    bool wedged_ = false;
    Token active_ = 0;
    Token last_token_ = 0;
    std::vector<int16_t> ring_;
    int ring_head_ = 0;
    int ring_count_ = 0;
    int skip_frames_ = 0;
    int64_t lost_frames_ = 0;
    Clock::time_point retry_at_{};
    std::atomic<bool> mute_{false};

    int backoff_ms_;      // capture thread only
    std::thread thread_;  // last: starts after everything above is initialized
};

// Where the frames of an input stream come from. Used by its stream thread only.
class InputCapture {
public:
    virtual ~InputCapture() = default;
    virtual void on_command(StreamCommand command) = 0;
    virtual int read(void* out, int frames, const std::atomic<bool>& stop) = 0;  // frames, silence included
    virtual int take_lost_frames() = 0;
    virtual void close() = 0;
};

// One input stream of the microphones.
class MicStream final : public InputCapture {
public:
    explicit MicStream(std::shared_ptr<MicCapture> mic) : mic_(std::move(mic)) {}
    ~MicStream() override { close(); }

    MicStream(const MicStream&) = delete;
    MicStream& operator=(const MicStream&) = delete;

    void on_command(StreamCommand command) override {
        switch (command) {
            case StreamCommand::kStart:
                if (token_ == 0) token_ = mic_->start();
                break;
            // The framework puts an input into standby with pause + flush and never sends standby, so
            // the PCM must close on flush.
            case StreamCommand::kFlush:
            case StreamCommand::kDrain:
            case StreamCommand::kStandby:
                close();
                break;
            case StreamCommand::kBurst:
            case StreamCommand::kPause:
                break;
        }
    }

    int read(void* out, int frames, const std::atomic<bool>& stop) override {
        return mic_->read(token_, out, frames, stop);
    }

    int take_lost_frames() override { return token_ != 0 ? mic_->take_lost_frames() : 0; }

    void close() override {
        if (token_ != 0) mic_->stop(std::exchange(token_, 0));
    }

private:
    std::shared_ptr<MicCapture> mic_;
    MicCapture::Token token_ = 0;
};

}  // namespace w737
