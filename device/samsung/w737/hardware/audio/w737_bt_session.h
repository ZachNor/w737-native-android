// SPDX-License-Identifier: Apache-2.0
// Bluetooth audio (A2DP) between the audio HAL and Android's Bluetooth stack, without AIDL so it can be tested on the
// build host.
//
// The stack encodes the sound itself. It opens a session with a PCM format and reads the samples from a queue; the
// HAL asks it to start and to suspend, and the answer comes later through on_started() and on_suspended().
#pragma once

#include "w737_playback.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace w737 {

struct BtPcmConfig {
    int rate = 0;
    int channels = 0;  // that the stack reads; the framework always gives us stereo
    int bits = 0;

    bool operator==(const BtPcmConfig& o) const { return rate == o.rate && channels == o.channels && bits == o.bits; }
    bool operator!=(const BtPcmConfig& o) const { return !(*this == o); }
    bool valid() const {
        const bool rate_ok = rate == 44100 || rate == 48000 || rate == 88200 || rate == 96000;
        const bool bits_ok = bits == 16 || bits == 24 || bits == 32;
        return rate_ok && bits_ok && (channels == 2 || (channels == 1 && bits == 16));
    }
    int queue_frame_bytes() const { return channels * bits / 8; }
    int stream_frame_bytes() const { return 2 * bits / 8; }
    // 20 ms, the interval of the encoders, in steps of 16 frames as the mixer wants them
    int period_frames() const { return (rate / 50 + 15) / 16 * 16; }
    int queue_frames() const { return 3 * period_frames(); }
    std::string text() const {
        return std::to_string(rate) + " Hz, " + std::to_string(bits) + " bit, " + (channels == 1 ? "mono" : "stereo");
    }
};

enum class BtStatus { kSuccess, kReconfiguration, kFailure };

// The stack's side of a session. start() and suspend() only pass the request on.
class BtStack {
public:
    virtual ~BtStack() = default;
    virtual bool start() = 0;
    virtual bool suspend() = 0;
    virtual bool remote_delay_ms(int* ms) = 0;  // reported by the headphones; 0 if they do not
};

class BtQueue {
public:
    virtual ~BtQueue() = default;
    virtual size_t readable() const = 0;
    virtual size_t writable() const = 0;
    virtual bool write(const int8_t* data, size_t bytes) = 0;
};

class BtSession {
public:
    static constexpr int kReplyTimeoutMs = 4500;  // as in the AOSP HAL
    static constexpr int kWriteTimeoutMs = 1000;
    static constexpr int kPollMs = 2;

    // ---- Called by the stack ----

    // Returns a number that end() needs, so that a late death notice does not end the next session.
    uint64_t begin(std::shared_ptr<BtStack> stack, std::shared_ptr<BtQueue> queue, const BtPcmConfig& config) {
        const std::lock_guard<std::mutex> lock(mu_);
        stack_ = std::move(stack);
        queue_ = std::move(queue);
        config_ = config;
        state_ = State::kStandby;
        ++generation_;
        changed_.notify_all();
        return generation_;
    }
    void end(uint64_t session) {
        const std::lock_guard<std::mutex> lock(mu_);
        if (stack_ == nullptr || session != generation_) return;
        stack_.reset();
        queue_.reset();
        state_ = State::kNone;
        ++generation_;
        changed_.notify_all();
    }
    void on_started(BtStatus status) {
        const std::lock_guard<std::mutex> lock(mu_);
        // Also from kStandby: the answer can come after we gave up waiting.
        if (state_ != State::kStarting && state_ != State::kStandby) return;
        state_ = status == BtStatus::kSuccess ? State::kStarted : State::kStandby;
        changed_.notify_all();
    }
    void on_suspended(BtStatus status) {
        const std::lock_guard<std::mutex> lock(mu_);
        const bool done = status != BtStatus::kFailure;
        if (state_ == State::kSuspending || (state_ == State::kStarted && done)) state_ = State::kStandby;
        changed_.notify_all();
    }

    // ---- Called by the audio HAL ----

    std::optional<BtPcmConfig> config() const {
        const std::lock_guard<std::mutex> lock(mu_);
        if (stack_ == nullptr) return std::nullopt;
        return config_;
    }
    // The framework can connect the device a little before the stack has opened the session.
    std::optional<BtPcmConfig> wait_config(int timeout_ms) {
        std::unique_lock<std::mutex> lock(mu_);
        changed_.wait_for(lock, std::chrono::milliseconds(timeout_ms), [this] { return stack_ != nullptr; });
        if (stack_ == nullptr) return std::nullopt;
        return config_;
    }

    // Off while a call uses the headphones.
    void set_enabled(bool enabled) {
        {
            const std::lock_guard<std::mutex> lock(mu_);
            enabled_ = enabled;
        }
        if (!enabled) suspend();
    }
    bool enabled() const {
        const std::lock_guard<std::mutex> lock(mu_);
        return enabled_;
    }

    bool started(const BtPcmConfig& config) const {
        const std::lock_guard<std::mutex> lock(mu_);
        return state_ == State::kStarted && enabled_ && config == config_;
    }

    // Waits for the answer. False if there is no session with this format, or if the stack refuses.
    bool start(const BtPcmConfig& config, const std::atomic<bool>& stop) {
        std::shared_ptr<BtStack> stack;
        uint64_t session = 0;
        {
            std::unique_lock<std::mutex> lock(mu_);
            if (!wait_while(lock, State::kSuspending, stop)) return false;
            if (stack_ == nullptr || !enabled_ || config != config_) return false;
            if (state_ == State::kStarted) return true;
            if (state_ != State::kStandby) return false;
            state_ = State::kStarting;
            stack = stack_;
            session = generation_;
        }
        // Without the lock: the stack may answer before its call returns.
        const bool sent = stack->start();
        std::unique_lock<std::mutex> lock(mu_);
        if (session != generation_) return false;
        if (sent) wait_while(lock, State::kStarting, stop);
        if (session != generation_) return false;
        if (state_ == State::kStarting) state_ = State::kStandby;
        if (state_ == State::kStarted && !enabled_) {  // turned off in the meantime
            lock.unlock();
            suspend();
            return false;
        }
        return state_ == State::kStarted;
    }

    // Returns when the stack has stopped reading, or after the time limit.
    void suspend() {
        std::shared_ptr<BtStack> stack;
        uint64_t session = 0;
        {
            const std::lock_guard<std::mutex> lock(mu_);
            if (state_ != State::kStarted) return;
            state_ = State::kSuspending;
            stack = stack_;
            session = generation_;
        }
        const bool sent = stack->suspend();
        const std::atomic<bool> never{false};
        std::unique_lock<std::mutex> lock(mu_);
        if (sent && session == generation_) wait_while(lock, State::kSuspending, never);
        if (session == generation_ && state_ == State::kSuspending) state_ = State::kStandby;
        changed_.notify_all();
    }

    // Returns the bytes that went into the queue: whole frames, fewer if the stream stops or nobody reads.
    size_t write(const BtPcmConfig& config, const int8_t* data, size_t bytes, const std::atomic<bool>& stop) {
        const size_t frame = static_cast<size_t>(config.queue_frame_bytes());
        size_t done = 0;
        int waited_ms = 0;
        while (done < bytes && !stop.load(std::memory_order_acquire)) {
            std::shared_ptr<BtQueue> queue;
            {
                const std::lock_guard<std::mutex> lock(mu_);
                if (state_ != State::kStarted || !enabled_ || config != config_) break;
                queue = queue_;
            }
            const size_t n = std::min(queue->writable(), bytes - done) / frame * frame;
            if (n > 0) {
                if (!queue->write(data + done, n)) break;
                done += n;
                waited_ms = 0;
                continue;
            }
            // The stack does not signal when it has read something.
            if (waited_ms >= kWriteTimeoutMs) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(kPollMs));
            waited_ms += kPollMs;
        }
        return done;
    }

    size_t queued_bytes() const {
        const std::lock_guard<std::mutex> lock(mu_);
        return state_ == State::kStarted ? queue_->readable() : 0;
    }

    bool remote_delay_ms(int* ms) const {
        std::shared_ptr<BtStack> stack;
        {
            const std::lock_guard<std::mutex> lock(mu_);
            stack = stack_;
        }
        return stack != nullptr && stack->remote_delay_ms(ms);
    }

private:
    enum class State { kNone, kStandby, kStarting, kStarted, kSuspending };

    // False if the state is still the same after the time limit, or if the stream is being closed.
    bool wait_while(std::unique_lock<std::mutex>& lock, State state, const std::atomic<bool>& stop) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(kReplyTimeoutMs);
        while (state_ == state) {
            if (stop.load(std::memory_order_acquire) || std::chrono::steady_clock::now() >= deadline) return false;
            changed_.wait_for(lock, std::chrono::milliseconds(50));
        }
        return true;
    }

    mutable std::mutex mu_;
    std::condition_variable changed_;
    State state_ = State::kNone;
    bool enabled_ = true;
    uint64_t generation_ = 0;
    std::shared_ptr<BtStack> stack_;
    std::shared_ptr<BtQueue> queue_;
    BtPcmConfig config_;
};

// Feeds one output stream into the session. What the stack does not take is dropped; the caller paces it.
class BtPlayback final : public OutputPlayback {
public:
    using Clock = std::function<int64_t()>;  // monotonic milliseconds
    using Log = std::function<void(const std::string&)>;

    static constexpr int64_t kRetryMs = 500;
    static constexpr int64_t kDelayRefreshMs = 1000;
    static constexpr int kAssumedDelayMs = 150;  // for headphones that do not report theirs

    BtPlayback(std::shared_ptr<BtSession> session, const BtPcmConfig& config, Clock clock, Log log)
        : session_(std::move(session)), config_(config), clock_(std::move(clock)), log_(std::move(log)) {}
    ~BtPlayback() override { close(); }

    int write(const int8_t* data, int frames, const std::atomic<bool>& stop) override {
        if (frames <= 0 || !ensure_started(stop)) return 0;
        const int8_t* bytes = data;
        if (config_.channels == 1) {
            mono_.resize(static_cast<size_t>(frames) * 2);
            for (int i = 0; i < frames; ++i) {
                int16_t in[2];
                std::memcpy(in, data + static_cast<size_t>(i) * sizeof(in), sizeof(in));
                const int16_t mixed = static_cast<int16_t>((in[0] + in[1]) / 2);
                std::memcpy(mono_.data() + static_cast<size_t>(i) * sizeof(mixed), &mixed, sizeof(mixed));
            }
            bytes = mono_.data();
        }
        const size_t frame = static_cast<size_t>(config_.queue_frame_bytes());
        const int done = static_cast<int>(session_->write(config_, bytes, static_cast<size_t>(frames) * frame, stop) /
                                          frame);
        written_ += done;
        dropped_ += frames - done;
        refresh_delay();
        return done;
    }

    int begin_drain() override { return queue_frames(); }

    // Not heard yet: in the queue, on the air or in the headphones
    int queued_frames() override {
        return playing_ ? queue_frames() + static_cast<int>(int64_t{delay_ms_} * config_.rate / 1000) : 0;
    }
    int latency_ms() override { return config_.queue_frames() * 1000 / config_.rate + delay_ms_; }

    void stop() override {}
    void on_command(StreamCommand command) override {
        if (command == StreamCommand::kPause || command == StreamCommand::kStandby) close();
    }
    void close() override {
        if (!playing_) return;
        playing_ = false;
        session_->suspend();
        log_("Bluetooth stopped: " + std::to_string(written_) + " frames, " + std::to_string(dropped_) + " dropped");
    }
    bool is_open() const override { return playing_; }

private:
    int queue_frames() const {
        return static_cast<int>(session_->queued_bytes() / static_cast<size_t>(config_.queue_frame_bytes()));
    }

    bool ensure_started(const std::atomic<bool>& stop) {
        if (session_->started(config_)) {
            if (!playing_) begin_playing();
            return true;
        }
        const int64_t now = clock_();
        if (now < retry_at_ms_) return false;
        if (!session_->start(config_, stop)) {
            retry_at_ms_ = clock_() + kRetryMs;
            if (!failed_) log_("Bluetooth did not start (" + config_.text() + ")");
            failed_ = true;
            return false;
        }
        begin_playing();
        return true;
    }

    void begin_playing() {
        playing_ = true;
        failed_ = false;
        written_ = dropped_ = 0;
        delay_at_ms_ = -kDelayRefreshMs;
        refresh_delay();
        log_("Bluetooth playing: " + config_.text() + ", latency " + std::to_string(latency_ms()) + " ms");
    }

    void refresh_delay() {
        const int64_t now = clock_();
        if (now - delay_at_ms_ < kDelayRefreshMs) return;
        delay_at_ms_ = now;
        int ms = 0;
        delay_ms_ = session_->remote_delay_ms(&ms) && ms > 0 ? std::min(ms, 1000) : kAssumedDelayMs;
    }

    const std::shared_ptr<BtSession> session_;
    const BtPcmConfig config_;
    const Clock clock_;
    const Log log_;
    std::vector<int8_t> mono_;
    bool playing_ = false;
    bool failed_ = false;  // said so in the log
    int delay_ms_ = kAssumedDelayMs;
    int64_t delay_at_ms_ = 0;
    int64_t retry_at_ms_ = 0;
    int64_t written_ = 0, dropped_ = 0;
};

}  // namespace w737
