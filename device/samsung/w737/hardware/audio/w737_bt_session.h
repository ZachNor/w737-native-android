// SPDX-License-Identifier: Apache-2.0
// Bluetooth audio (A2DP) between the audio HAL and Android's Bluetooth stack, without AIDL so it can be tested on the
// build host.
//
// The stack encodes the sound itself. It opens a session with a PCM format and reads the samples from a queue; the
// HAL asks it to start and to suspend, and the answer comes later through on_started() and on_suspended().
//
// No thread of audioserver may ever wait for the Bluetooth stack: audioserver holds locks that the whole system needs.
// So every call to the stack is made by one thread of our own, and the others only say what they want.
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
    struct Timing {
        int reply_ms = 4500;         // for an answer of the stack, as in the AOSP HAL
        int retry_ms = 500;          // after a refusal
        int start_wait_ms = 300;     // how long the first write may wait for the stream to start
        int full_queue_ms = 100;     // how long a write may wait for the stack to read; it reads every 20 ms
        int delay_refresh_ms = 1000; // between two questions for the delay of the headphones
    };

    BtSession() : BtSession(Timing{}) {}
    explicit BtSession(const Timing& timing) : timing_(timing), control_([this] { control_loop(); }) {}
    ~BtSession() {
        {
            const std::lock_guard<std::mutex> lock(mu_);
            quit_ = true;
        }
        changed_.notify_all();
        control_.join();
    }
    BtSession(const BtSession&) = delete;
    BtSession& operator=(const BtSession&) = delete;

    // ---- Called by the stack ----

    // Returns a number that end() needs, so that a late death notice does not end the next session.
    uint64_t begin(std::shared_ptr<BtStack> stack, std::shared_ptr<BtQueue> queue, const BtPcmConfig& config) {
        const std::lock_guard<std::mutex> lock(mu_);
        stack_ = std::move(stack);
        queue_ = std::move(queue);
        config_ = config;
        state_ = State::kStandby;
        wanted_ = false;
        delay_ms_ = 0;
        retry_at_ = {};
        changed_.notify_all();
        return ++generation_;
    }
    // From now on nobody uses the queue or the stack of this session.
    void end(uint64_t session) {
        const std::lock_guard<std::mutex> lock(mu_);
        if (stack_ == nullptr || session != generation_) return;
        stack_.reset();
        queue_.reset();
        state_ = State::kNone;
        wanted_ = false;
        ++generation_;
        changed_.notify_all();
    }
    void on_started(BtStatus status) {
        const std::lock_guard<std::mutex> lock(mu_);
        // Also from kStandby: the answer can come after we gave up waiting.
        if (state_ != State::kStarting && state_ != State::kStandby) return;
        set_started_locked(status == BtStatus::kSuccess);
    }
    void on_suspended(BtStatus status) {
        const std::lock_guard<std::mutex> lock(mu_);
        const bool done = status != BtStatus::kFailure;
        if (state_ == State::kSuspending || (state_ == State::kStarted && done)) state_ = State::kStandby;
        changed_.notify_all();
    }

    // ---- Called by the audio HAL. None of these waits for the stack longer than Timing says. ----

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
        const std::lock_guard<std::mutex> lock(mu_);
        enabled_ = enabled;
        changed_.notify_all();
    }
    bool enabled() const {
        const std::lock_guard<std::mutex> lock(mu_);
        return enabled_;
    }

    // Asks for the stream and says whether it runs. Only the first calls after a start wait a little, so that the
    // beginning of a sound is not lost.
    bool start(const BtPcmConfig& config, const std::atomic<bool>& stop) {
        std::unique_lock<std::mutex> lock(mu_);
        if (!usable_locked(config)) return false;
        if (state_ == State::kStarted) {
            wanted_ = true;
            return true;
        }
        if (!wanted_) {
            wanted_ = true;
            wait_until_ = Clock::now() + std::chrono::milliseconds(timing_.start_wait_ms);
            changed_.notify_all();
        }
        while (state_ != State::kStarted && usable_locked(config) && !stop.load(std::memory_order_acquire) &&
               Clock::now() < wait_until_ && Clock::now() >= retry_at_) {
            changed_.wait_for(lock, std::chrono::milliseconds(10));
        }
        return state_ == State::kStarted && usable_locked(config);
    }

    // The stream does not need the headphones any more. Returns at once.
    void suspend() {
        const std::lock_guard<std::mutex> lock(mu_);
        wanted_ = false;
        changed_.notify_all();
    }

    // Returns the bytes that went into the queue: whole frames, fewer if the stream stops or nobody reads.
    size_t write(const BtPcmConfig& config, const int8_t* data, size_t bytes, const std::atomic<bool>& stop) {
        const size_t frame = static_cast<size_t>(config.queue_frame_bytes());
        const auto give_up = Clock::now() + std::chrono::milliseconds(timing_.full_queue_ms);
        size_t done = 0;
        while (done < bytes && !stop.load(std::memory_order_acquire)) {
            {
                // With the lock, so that end() can never be in the middle of a write.
                const std::lock_guard<std::mutex> lock(mu_);
                if (state_ != State::kStarted || !usable_locked(config)) break;
                const size_t n = std::min(queue_->writable(), bytes - done) / frame * frame;
                if (n > 0) {
                    if (!queue_->write(data + done, n)) break;
                    done += n;
                    stalled_ = false;
                    continue;
                }
                // The stack does not signal when it has read something. Wait for it once, not in every write.
                if (stalled_) break;
                if (Clock::now() >= give_up) {
                    stalled_ = true;
                    break;
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        return done;
    }

    size_t queued_bytes() const {
        const std::lock_guard<std::mutex> lock(mu_);
        return state_ == State::kStarted ? queue_->readable() : 0;
    }

    // What the headphones reported last; 0 if they did not.
    int remote_delay_ms() const {
        const std::lock_guard<std::mutex> lock(mu_);
        return delay_ms_;
    }

    // For tests: whether the stack has done what was wanted.
    bool idle() const {
        const std::lock_guard<std::mutex> lock(mu_);
        return state_ == State::kNone || state_ == State::kStandby;
    }

private:
    using Clock = std::chrono::steady_clock;
    enum class State { kNone, kStandby, kStarting, kStarted, kSuspending };

    bool usable_locked(const BtPcmConfig& config) const { return stack_ != nullptr && enabled_ && config == config_; }

    void set_started_locked(bool started) {
        state_ = started ? State::kStarted : State::kStandby;
        stalled_ = false;
        if (!started) retry_at_ = Clock::now() + std::chrono::milliseconds(timing_.retry_ms);
        changed_.notify_all();
    }

    // The only thread that calls the stack.
    void control_loop() {
        std::unique_lock<std::mutex> lock(mu_);
        Clock::time_point delay_at{};
        while (!quit_) {
            const bool on = wanted_ && enabled_;
            const auto now = Clock::now();
            if (state_ == State::kStandby && on && now >= retry_at_) {
                request(lock, State::kStarting);
                delay_at = {};
            } else if (state_ == State::kStarted && !on) {
                request(lock, State::kSuspending);
            } else if (state_ == State::kStarted && now >= delay_at) {
                delay_at = now + std::chrono::milliseconds(timing_.delay_refresh_ms);
                const auto stack = stack_;
                const uint64_t session = generation_;
                int ms = 0;
                lock.unlock();
                const bool ok = stack->remote_delay_ms(&ms);
                lock.lock();
                if (session == generation_) delay_ms_ = ok ? ms : 0;
            } else {
                changed_.wait_for(lock, std::chrono::milliseconds(50));
            }
        }
    }

    // Sends one request and waits for the answer or for the end of the session.
    void request(std::unique_lock<std::mutex>& lock, State pending) {
        state_ = pending;
        const auto stack = stack_;
        const uint64_t session = generation_;
        // Without the lock: the stack may answer before its call returns, and the call itself can take long.
        lock.unlock();
        const bool sent = pending == State::kStarting ? stack->start() : stack->suspend();
        lock.lock();
        const auto give_up = Clock::now() + std::chrono::milliseconds(timing_.reply_ms);
        while (sent && !quit_ && session == generation_ && state_ == pending && Clock::now() < give_up) {
            changed_.wait_for(lock, std::chrono::milliseconds(50));
        }
        if (session != generation_ || state_ != pending) return;
        if (pending == State::kStarting) {
            set_started_locked(false);
        } else {
            state_ = State::kStandby;
        }
    }

    const Timing timing_;
    mutable std::mutex mu_;
    std::condition_variable changed_;
    State state_ = State::kNone;
    bool quit_ = false;
    bool enabled_ = true;
    bool wanted_ = false;
    bool stalled_ = false;  // the stack has stopped reading
    uint64_t generation_ = 0;
    int delay_ms_ = 0;
    Clock::time_point retry_at_{};
    Clock::time_point wait_until_{};
    std::shared_ptr<BtStack> stack_;
    std::shared_ptr<BtQueue> queue_;
    BtPcmConfig config_;
    std::thread control_;  // last: it uses all of the above
};

// Feeds one output stream into the session. What the stack does not take is dropped; the caller paces it.
class BtPlayback final : public OutputPlayback {
public:
    using Log = std::function<void(const std::string&)>;

    static constexpr int kAssumedDelayMs = 150;  // for headphones that do not report theirs

    BtPlayback(std::shared_ptr<BtSession> session, const BtPcmConfig& config, Log log)
        : session_(std::move(session)), config_(config), log_(std::move(log)) {}
    ~BtPlayback() override { close(); }

    int write(const int8_t* data, int frames, const std::atomic<bool>& stop) override {
        if (frames <= 0) return 0;
        wanted_ = true;
        if (!session_->start(config_, stop)) {
            if (playing_ || !waiting_) log_("Bluetooth is not ready (" + config_.text() + "), sound is dropped");
            playing_ = false;
            waiting_ = true;
            return 0;
        }
        if (!playing_) {
            playing_ = true;
            waiting_ = false;
            written_ = dropped_ = 0;
            log_("Bluetooth playing: " + config_.text());
        }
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
        return done;
    }

    int begin_drain() override { return queue_frames(); }

    // Not heard yet: in the queue, on the air or in the headphones
    int queued_frames() override {
        return playing_ ? queue_frames() + static_cast<int>(int64_t{delay_ms()} * config_.rate / 1000) : 0;
    }
    int latency_ms() override { return config_.queue_frames() * 1000 / config_.rate + delay_ms(); }

    void stop() override {}
    void on_command(StreamCommand command) override {
        if (command == StreamCommand::kPause || command == StreamCommand::kStandby) close();
    }
    void close() override {
        if (!wanted_) return;
        wanted_ = false;
        session_->suspend();
        if (playing_) {
            log_("Bluetooth stopped: " + std::to_string(written_) + " frames, " + std::to_string(dropped_) +
                 " dropped, latency " + std::to_string(latency_ms()) + " ms");
        }
        playing_ = waiting_ = false;
    }
    bool is_open() const override { return playing_; }

private:
    int queue_frames() const {
        return static_cast<int>(session_->queued_bytes() / static_cast<size_t>(config_.queue_frame_bytes()));
    }
    int delay_ms() const {
        const int ms = session_->remote_delay_ms();
        return ms > 0 ? std::min(ms, 1000) : kAssumedDelayMs;
    }

    const std::shared_ptr<BtSession> session_;
    const BtPcmConfig config_;
    const Log log_;
    std::vector<int8_t> mono_;
    bool wanted_ = false;
    bool playing_ = false;
    bool waiting_ = false;  // said so in the log
    int64_t written_ = 0, dropped_ = 0;
};

}  // namespace w737
