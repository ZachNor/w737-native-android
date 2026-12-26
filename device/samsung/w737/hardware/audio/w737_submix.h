// SPDX-License-Identifier: Apache-2.0
// The sound path of the module "r_submix": what one stream plays, another one records (screen recording with the sound
// of the device, casting). Ports and formats follow the AOSP example HAL. Its pipe is part of libnbaio, which vendor
// code cannot link, and there a writer waits for the reader. Here neither end ever waits for the other one: both follow
// the same monotonic clock, so they run at the same speed. A full pipe drops its oldest frames, an empty one gives
// silence, and either end can come, stop or vanish at any time.
#pragma once

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "w737_capture.h"
#include "w737_playback.h"

namespace w737 {

// 16 bit stereo at one of these rates. The audio policy opens the streams with the rate that the recording app wants.
inline constexpr int kSubmixRates[] = {48000, 8000, 11025, 16000, 32000, 44100, 192000};
inline constexpr int kSubmixFrameBytes = 4;
// About 20 ms. The mixer of audioserver wants a multiple of 16 frames.
inline constexpr int submix_period_frames(int rate) { return (rate / 50 + 15) & ~15; }
inline constexpr int kSubmixLatencyMs = 40;  // two periods wait in the pipe, against jitter

class SubmixPipe {
public:
    using Clock = std::chrono::steady_clock;
    using Token = uint64_t;

    explicit SubmixPipe(int rate)
        : rate_(rate),
          cushion_(static_cast<size_t>(2 * submix_period_frames(rate))),
          ring_(static_cast<size_t>(10 * submix_period_frames(rate))) {}
    SubmixPipe(const SubmixPipe&) = delete;
    SubmixPipe& operator=(const SubmixPipe&) = delete;

    int rate() const { return rate_; }
    int capacity() const { return static_cast<int>(ring_.size()); }

    // Each end belongs to whoever started last. The calls of an earlier owner do nothing.
    Token start_writer() {
        const std::lock_guard<std::mutex> lock(mu_);
        return writer_ = ++last_token_;
    }
    void stop_writer(Token token) {
        const std::lock_guard<std::mutex> lock(mu_);
        if (token == writer_) writer_ = 0;
    }
    Token start_reader() {
        const std::lock_guard<std::mutex> lock(mu_);
        head_ = count_ = 0;
        primed_ = false;
        lost_ = 0;
        return reader_ = ++last_token_;
    }
    void stop_reader(Token token) {
        const std::lock_guard<std::mutex> lock(mu_);
        if (token != reader_) return;
        reader_ = 0;
        count_ = 0;
    }

    // Never waits. Without a reader the frames are dropped.
    void write(Token token, const void* data, int frames) {
        if (frames <= 0) return;
        {
            const std::lock_guard<std::mutex> lock(mu_);
            if (token == 0 || token != writer_ || reader_ == 0) return;
            const auto* in = static_cast<const uint8_t*>(data);
            size_t n = static_cast<size_t>(frames);
            if (n > ring_.size()) {
                lost_ += static_cast<int64_t>(n - ring_.size());
                in += (n - ring_.size()) * kSubmixFrameBytes;
                n = ring_.size();
            }
            if (count_ + n > ring_.size()) drop_locked(count_ + n - ring_.size());
            const size_t tail = (head_ + count_) % ring_.size();
            const size_t first = std::min(n, ring_.size() - tail);
            std::memcpy(&ring_[tail], in, first * kSubmixFrameBytes);
            if (n > first) std::memcpy(ring_.data(), in + first * kSubmixFrameBytes, (n - first) * kSubmixFrameBytes);
            count_ += n;
        }
        filled_.notify_all();
    }

    // Waits for the frames until the given time, or until stop. Returns how many there were.
    int read(Token token, void* out, int frames, Clock::time_point until, const std::atomic<bool>& stop) {
        if (frames <= 0 || token == 0) return 0;
        const size_t wanted = static_cast<size_t>(frames);
        const size_t start_level = std::max(cushion_, std::min(wanted + cushion_ / 2, ring_.size()));
        std::unique_lock<std::mutex> lock(mu_);
        for (;;) {
            if (token != reader_) return 0;
            if (count_ >= start_level) primed_ = true;
            if (primed_ && count_ >= wanted) break;
            const auto now = Clock::now();
            if (now >= until || stop.load(std::memory_order_acquire)) break;
            // In steps, because stop does not notify
            filled_.wait_for(lock, std::min<Clock::duration>(until - now, std::chrono::milliseconds(5)));
        }
        if (!primed_) return 0;
        const size_t n = std::min(wanted, count_);
        const size_t first = std::min(n, ring_.size() - head_);
        auto* bytes = static_cast<uint8_t*>(out);
        if (first > 0) std::memcpy(bytes, &ring_[head_], first * kSubmixFrameBytes);
        if (n > first) std::memcpy(bytes + first * kSubmixFrameBytes, ring_.data(), (n - first) * kSubmixFrameBytes);
        head_ = (head_ + n) % ring_.size();
        count_ -= n;
        // Collect a new cushion first: one gap instead of many clicks
        if (n < wanted) primed_ = false;
        return static_cast<int>(n);
    }

    // After the reader was late: back to the usual delay
    void trim(Token token) {
        const std::lock_guard<std::mutex> lock(mu_);
        if (token != 0 && token == reader_ && count_ > cushion_) drop_locked(count_ - cushion_);
    }

    // Frames dropped because the reader was too slow, since the last call
    int take_lost_frames(Token token) {
        const std::lock_guard<std::mutex> lock(mu_);
        if (token == 0 || token != reader_) return 0;
        return static_cast<int>(std::min<int64_t>(std::exchange(lost_, 0), INT32_MAX));
    }

private:
    void drop_locked(size_t n) {
        head_ = (head_ + n) % ring_.size();
        count_ -= n;
        lost_ += static_cast<int64_t>(n);
    }

    const int rate_;
    const size_t cushion_;
    std::mutex mu_;
    std::condition_variable filled_;
    std::vector<uint32_t> ring_;  // one element is one frame
    size_t head_ = 0, count_ = 0;
    bool primed_ = false;
    int64_t lost_ = 0;
    Token writer_ = 0, reader_ = 0, last_token_ = 0;
};

// The pipes by device address. A pipe lives as long as a stream uses it.
class SubmixPipes {
public:
    // nullptr if the other end runs at another rate
    std::shared_ptr<SubmixPipe> get(const std::string& address, int rate) {
        const std::lock_guard<std::mutex> lock(mu_);
        for (auto it = pipes_.begin(); it != pipes_.end();) it = it->second.expired() ? pipes_.erase(it) : std::next(it);
        if (const auto it = pipes_.find(address); it != pipes_.end()) {
            if (auto pipe = it->second.lock()) return pipe->rate() == rate ? pipe : nullptr;
        }
        auto pipe = std::make_shared<SubmixPipe>(rate);
        pipes_[address] = pipe;
        return pipe;
    }
    // The rate of the pipe at this address, 0 if there is none
    int rate(const std::string& address) const {
        const std::lock_guard<std::mutex> lock(mu_);
        const auto it = pipes_.find(address);
        const auto pipe = it != pipes_.end() ? it->second.lock() : nullptr;
        return pipe ? pipe->rate() : 0;
    }

private:
    mutable std::mutex mu_;
    std::map<std::string, std::weak_ptr<SubmixPipe>> pipes_;
};

// Which pipe a stream uses. The module sets it from the patch, the thread of the stream follows.
class SubmixBinding {
public:
    explicit SubmixBinding(std::shared_ptr<SubmixPipe> pipe) : pipe_(std::move(pipe)) {}
    std::shared_ptr<SubmixPipe> get() const {
        const std::lock_guard<std::mutex> lock(mu_);
        return pipe_;
    }
    void set(std::shared_ptr<SubmixPipe> pipe) {
        const std::lock_guard<std::mutex> lock(mu_);
        if (!closed_) pipe_ = std::move(pipe);
    }
    void close() {
        const std::lock_guard<std::mutex> lock(mu_);
        closed_ = true;
        pipe_.reset();
    }

private:
    mutable std::mutex mu_;
    std::shared_ptr<SubmixPipe> pipe_;
    bool closed_ = false;
};

// Real time for a stream without hardware. Counts frames from one starting point, so rounding does not add up.
class SubmixPace {
public:
    using Clock = SubmixPipe::Clock;
    static constexpr std::chrono::milliseconds kMaxLag{100};

    explicit SubmixPace(int rate) : rate_(rate) {}

    void reset() { running_ = false; }
    // The time at which these frames are over. *restarted: the stream is new, or was too late to catch up.
    Clock::time_point next(int frames, bool* restarted) {
        const auto now = Clock::now();
        *restarted = !running_ || now > due(frames_ + frames) + kMaxLag;
        if (*restarted) {
            running_ = true;
            start_ = now;
            frames_ = 0;
        }
        frames_ += frames;
        return due(frames_);
    }
    static void sleep_until(Clock::time_point end, const std::atomic<bool>& stop) {
        for (auto now = Clock::now(); now < end && !stop.load(std::memory_order_acquire); now = Clock::now()) {
            std::this_thread::sleep_for(std::min<Clock::duration>(end - now, std::chrono::milliseconds(4)));
        }
    }

private:
    Clock::time_point due(int64_t frames) const {
        const std::chrono::nanoseconds length(frames * 1'000'000'000 / rate_);
        return start_ + std::chrono::duration_cast<Clock::duration>(length);
    }

    const int rate_;
    bool running_ = false;
    Clock::time_point start_{};
    int64_t frames_ = 0;
};

// The output stream, used by its stream thread only
class SubmixPlayback final : public OutputPlayback {
public:
    SubmixPlayback(std::shared_ptr<SubmixBinding> binding, int rate, std::function<void(const std::string&)> log)
        : binding_(std::move(binding)), pace_(rate), rate_(rate), log_(std::move(log)) {}
    ~SubmixPlayback() override { close(); }

    int write(const int8_t* data, int frames, const std::atomic<bool>& stop) override {
        if (frames <= 0) return 0;
        attach();
        bool restarted = false;
        const auto end = pace_.next(frames, &restarted);
        if (pipe_) pipe_->write(token_, data, frames);
        SubmixPace::sleep_until(end, stop);
        frames_ += frames;
        return frames;
    }
    int begin_drain() override { return 0; }
    int queued_frames() override { return 0; }
    int latency_ms() override { return kSubmixLatencyMs; }
    void stop() override {}
    void on_command(StreamCommand command) override {
        if (command == StreamCommand::kStandby || command == StreamCommand::kFlush) pace_.reset();
    }
    void close() override {
        detach();
        binding_->close();
        if (frames_ > 0) log_("submix output closed: " + std::to_string(frames_) + " frames at " + std::to_string(rate_));
        frames_ = 0;
    }
    bool is_open() const override { return pipe_ != nullptr; }

private:
    void attach() {
        auto pipe = binding_->get();
        if (pipe == pipe_) return;
        detach();
        pipe_ = std::move(pipe);
        if (pipe_) token_ = pipe_->start_writer();
    }
    void detach() {
        if (pipe_) pipe_->stop_writer(token_);
        pipe_.reset();
        token_ = 0;
    }

    const std::shared_ptr<SubmixBinding> binding_;
    SubmixPace pace_;
    const int rate_;
    const std::function<void(const std::string&)> log_;
    std::shared_ptr<SubmixPipe> pipe_;
    SubmixPipe::Token token_ = 0;
    int64_t frames_ = 0;
};

// The input stream, used by its stream thread only
class SubmixCapture final : public InputCapture {
public:
    SubmixCapture(std::shared_ptr<SubmixBinding> binding, int rate, std::function<void(const std::string&)> log)
        : binding_(std::move(binding)), pace_(rate), rate_(rate), log_(std::move(log)) {}
    ~SubmixCapture() override { close(); }

    void on_command(StreamCommand command) override {
        // Like MicStream: an input goes into standby with pause + flush.
        if (command == StreamCommand::kFlush || command == StreamCommand::kDrain || command == StreamCommand::kStandby) {
            detach();
            pace_.reset();
        }
    }
    // Always delivers all frames, in real time. What nobody has played is silence.
    int read(void* out, int frames, const std::atomic<bool>& stop) override {
        if (frames <= 0) return 0;
        attach();
        bool restarted = false;
        const auto end = pace_.next(frames, &restarted);
        if (restarted && pipe_) pipe_->trim(token_);
        const int got = pipe_ ? pipe_->read(token_, out, frames, end, stop) : 0;
        std::memset(static_cast<uint8_t*>(out) + static_cast<size_t>(got) * kSubmixFrameBytes, 0,
                    static_cast<size_t>(frames - got) * kSubmixFrameBytes);
        SubmixPace::sleep_until(end, stop);
        frames_ += frames;
        silent_ += frames - got;
        return frames;
    }
    int take_lost_frames() override { return pipe_ ? pipe_->take_lost_frames(token_) : 0; }
    void close() override {
        detach();
        binding_->close();
        if (frames_ > 0) {
            log_("submix input closed: " + std::to_string(frames_) + " frames at " + std::to_string(rate_) + ", " +
                 std::to_string(silent_) + " of them silence");
        }
        frames_ = silent_ = 0;
    }

private:
    void attach() {
        auto pipe = binding_->get();
        if (pipe == pipe_) return;
        detach();
        pipe_ = std::move(pipe);
        if (pipe_) token_ = pipe_->start_reader();
    }
    void detach() {
        if (pipe_) pipe_->stop_reader(token_);
        pipe_.reset();
        token_ = 0;
    }

    const std::shared_ptr<SubmixBinding> binding_;
    SubmixPace pace_;
    const int rate_;
    const std::function<void(const std::string&)> log_;
    std::shared_ptr<SubmixPipe> pipe_;
    SubmixPipe::Token token_ = 0;
    int64_t frames_ = 0, silent_ = 0;
};

}  // namespace w737
