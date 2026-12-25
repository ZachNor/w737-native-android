// SPDX-License-Identifier: Apache-2.0
// Host test for w737_bt_session.h with a simulated Bluetooth stack, run by tools/phase2a/build-vendor-img.sh.

#include "w737_bt_session.h"

#include <cstdio>
#include <deque>

namespace {

using w737::BtPcmConfig;
using w737::BtPlayback;
using w737::BtSession;
using w737::BtStatus;
using w737::StreamCommand;

int failures = 0;

void check(bool ok, const char* what) {
    if (!ok) {
        std::fprintf(stderr, "w737_bt_session_test: FAIL: %s\n", what);
        ++failures;
    }
}

class FakeQueue final : public w737::BtQueue {
public:
    explicit FakeQueue(size_t capacity) : capacity_(capacity) {}
    size_t readable() const override {
        const std::lock_guard<std::mutex> lock(mu_);
        return data_.size();
    }
    size_t writable() const override {
        const std::lock_guard<std::mutex> lock(mu_);
        return capacity_ - data_.size();
    }
    bool write(const int8_t* data, size_t bytes) override {
        const std::lock_guard<std::mutex> lock(mu_);
        if (bytes > capacity_ - data_.size()) return false;
        data_.insert(data_.end(), data, data + bytes);
        return true;
    }
    std::vector<int8_t> read(size_t bytes) {
        const std::lock_guard<std::mutex> lock(mu_);
        const auto n = static_cast<std::ptrdiff_t>(std::min(bytes, data_.size()));
        std::vector<int8_t> out(data_.begin(), data_.begin() + n);
        data_.erase(data_.begin(), data_.begin() + n);
        return out;
    }

private:
    const size_t capacity_;
    mutable std::mutex mu_;
    std::deque<int8_t> data_;
};

// Answers inside the call, from another thread, or not at all.
class FakeStack final : public w737::BtStack {
public:
    enum Answer { kAtOnce, kLater, kNever };
    explicit FakeStack(BtSession& session) : session_(session) {}
    ~FakeStack() override { join(); }

    bool start() override {
        ++starts;
        const BtStatus status = start_status;
        reply([this, status] { session_.on_started(status); });
        return accepts;
    }
    bool suspend() override {
        ++suspends;
        reply([this] { session_.on_suspended(BtStatus::kSuccess); });
        return accepts;
    }
    bool remote_delay_ms(int* ms) override {
        *ms = delay_ms;
        return true;
    }
    void join() {
        if (thread_.joinable()) thread_.join();
    }

    std::atomic<int> starts{0}, suspends{0};
    Answer answer = kAtOnce;
    BtStatus start_status = BtStatus::kSuccess;
    bool accepts = true;
    int delay_ms = 0;

private:
    void reply(std::function<void()> f) {
        if (answer == kAtOnce) f();
        if (answer == kLater) {
            join();
            thread_ = std::thread([f = std::move(f)] {
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
                f();
            });
        }
    }
    BtSession& session_;
    std::thread thread_;
};

const BtPcmConfig kSbc{44100, 2, 16};

struct Fixture {
    std::shared_ptr<BtSession> session = std::make_shared<BtSession>();
    std::shared_ptr<FakeStack> stack = std::make_shared<FakeStack>(*session);
    std::shared_ptr<FakeQueue> queue;
    std::atomic<bool> stop{false};
    int64_t now = 10'000;
    std::vector<std::string> log;
    uint64_t id = 0;

    uint64_t open(const BtPcmConfig& c) {
        queue = std::make_shared<FakeQueue>(static_cast<size_t>(c.queue_frames() * c.queue_frame_bytes()));
        return id = session->begin(stack, queue, c);
    }
    std::unique_ptr<BtPlayback> play(const BtPcmConfig& c) {
        return std::make_unique<BtPlayback>(
                session, c, [this] { return now; }, [this](const std::string& s) { log.push_back(s); });
    }
};

std::vector<int8_t> ramp(size_t bytes) {
    std::vector<int8_t> v(bytes);
    for (size_t i = 0; i < bytes; ++i) v[i] = static_cast<int8_t>(i * 31 + i / 256);
    return v;
}

void test_config() {
    check(kSbc.valid() && kSbc.queue_frame_bytes() == 4 && kSbc.period_frames() == 896, "44.1 kHz");
    const BtPcmConfig ldac{96000, 2, 32};
    check(ldac.valid() && ldac.queue_frame_bytes() == 8 && ldac.period_frames() == 1920, "96 kHz, 32 bit");
    check(BtPcmConfig{48000, 2, 24}.queue_frame_bytes() == 6, "24 bit is packed");
    check(BtPcmConfig{48000, 2, 16}.period_frames() == 960, "48 kHz");
    check(BtPcmConfig{48000, 1, 16}.valid() && !BtPcmConfig{48000, 1, 24}.valid(), "mono only with 16 bit");
    for (const BtPcmConfig& c : {BtPcmConfig{}, BtPcmConfig{16000, 2, 16}, BtPcmConfig{48000, 2, 20}}) {
        check(!c.valid(), "refused");
    }
}

void test_playback(FakeStack::Answer answer) {
    Fixture f;
    f.stack->answer = answer;
    f.stack->delay_ms = 220;
    check(!f.session->config().has_value(), "no session yet");
    auto playback = f.play(kSbc);
    const auto data = ramp(static_cast<size_t>(896 * 4));
    check(playback->write(data.data(), 896, f.stop) == 0 && !playback->is_open(), "no session: nothing taken");

    f.open(kSbc);
    check(playback->write(data.data(), 896, f.stop) == 0, "no new attempt before the retry time");
    f.now += BtPlayback::kRetryMs;
    check(playback->write(data.data(), 896, f.stop) == 896 && f.stack->starts == 1, "first write starts the stream");
    check(playback->is_open() && playback->begin_drain() == 896, "queued");
    check(playback->latency_ms() == 60 + 220, "latency has the delay of the headphones");
    check(playback->queued_frames() == 896 + 220 * 44100 / 1000, "position has the delay too");
    check(f.queue->read(1 << 20) == data, "the samples arrive unchanged");

    playback->on_command(StreamCommand::kFlush);
    check(f.stack->suspends == 0, "flush does not suspend");
    playback->on_command(StreamCommand::kPause);
    check(f.stack->suspends == 1 && !playback->is_open(), "pause suspends");
    playback->on_command(StreamCommand::kStandby);
    check(f.stack->suspends == 1, "only once");
    check(playback->write(data.data(), 896, f.stop) == 896 && f.stack->starts == 2, "and starts again");
}

void test_backpressure() {
    Fixture f;
    f.open(kSbc);
    auto playback = f.play(kSbc);
    const int frames = kSbc.queue_frames() * 4;
    const auto data = ramp(static_cast<size_t>(frames * 4));
    std::vector<int8_t> got;
    std::thread reader([&] {
        while (got.size() < data.size()) {
            const auto part = f.queue->read(1000);  // no whole number of frames
            got.insert(got.end(), part.begin(), part.end());
            std::this_thread::sleep_for(std::chrono::microseconds(300));
        }
    });
    check(playback->write(data.data(), frames, f.stop) == frames, "a slow reader slows the writer");
    reader.join();
    check(got == data, "in order");

    // Nobody reads: the writer must come back.
    const int taken = playback->write(data.data(), frames, f.stop);
    check(taken == kSbc.queue_frames(), "a full queue ends the write after the time limit");
    f.stop = true;
    check(playback->write(data.data(), 896, f.stop) == 0, "closing the stream ends it at once");
}

void test_refused() {
    Fixture f;
    f.open(kSbc);
    f.stack->start_status = BtStatus::kFailure;
    auto playback = f.play(kSbc);
    const auto data = ramp(static_cast<size_t>(896 * 4));
    for (int i = 0; i < 5; ++i) check(playback->write(data.data(), 896, f.stop) == 0, "refused");
    check(f.stack->starts == 1 && f.log.size() == 1, "one attempt per retry time, one line in the log");
    f.now += BtPlayback::kRetryMs;
    f.stack->start_status = BtStatus::kSuccess;
    check(playback->write(data.data(), 896, f.stop) == 896, "works later");

    Fixture g;
    g.open(kSbc);
    g.stack->accepts = false;
    g.stack->answer = FakeStack::kNever;
    auto dead = g.play(kSbc);
    check(dead->write(data.data(), 896, g.stop) == 0, "the call itself fails: no waiting");

    // The answer never comes and the stream is closed meanwhile.
    Fixture h;
    h.open(kSbc);
    h.stack->answer = FakeStack::kNever;
    auto waiting = h.play(kSbc);
    std::thread closer([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        h.stop = true;
    });
    const auto begin = std::chrono::steady_clock::now();
    check(waiting->write(data.data(), 896, h.stop) == 0, "no answer");
    check(std::chrono::steady_clock::now() - begin < std::chrono::seconds(2), "closing does not wait for the stack");
    closer.join();
}

void test_stack_side() {
    Fixture f;
    const uint64_t first = f.open(kSbc);
    auto playback = f.play(kSbc);
    const auto data = ramp(static_cast<size_t>(960 * 6));
    check(playback->write(data.data(), 896, f.stop) == 896, "playing");

    f.session->on_suspended(BtStatus::kSuccess);  // the headphones paused the stream
    check(playback->write(data.data(), 896, f.stop) == 896 && f.stack->starts == 2, "the next write resumes");
    f.session->on_suspended(BtStatus::kFailure);
    check(playback->write(data.data(), 896, f.stop) == 896 && f.stack->starts == 2, "a failed suspend changes nothing");

    // Another codec: the old stream must not write into the new session.
    const BtPcmConfig other{48000, 2, 24};
    f.session->end(first);
    check(playback->write(data.data(), 896, f.stop) == 0, "session gone");
    f.open(other);
    f.now += BtPlayback::kRetryMs;
    check(playback->write(data.data(), 896, f.stop) == 0 && f.queue->readable() == 0, "wrong format: nothing written");
    playback.reset();
    auto next = f.play(other);
    check(next->write(data.data(), 960, f.stop) == 960 && f.queue->readable() == 960 * 6, "new stream, 24 bit");

    f.session->end(first);  // late death notice of the first session
    check(f.session->config().has_value(), "does not end the new session");
    f.session->end(f.id);
    check(!f.session->config().has_value(), "ends its own");
}

void test_disable() {
    Fixture f;
    f.open(kSbc);
    auto playback = f.play(kSbc);
    const auto data = ramp(static_cast<size_t>(896 * 4));
    check(playback->write(data.data(), 896, f.stop) == 896, "playing");
    f.session->set_enabled(false);
    check(!f.session->enabled() && f.stack->suspends == 1, "a call suspends A2DP");
    check(playback->write(data.data(), 896, f.stop) == 0 && f.stack->starts == 1, "and keeps it off");
    f.session->set_enabled(true);
    f.now += BtPlayback::kRetryMs;
    check(playback->write(data.data(), 896, f.stop) == 896 && f.stack->starts == 2, "until it is over");
}

void test_mono() {
    Fixture f;
    const BtPcmConfig mono{48000, 1, 16};
    f.open(mono);
    auto playback = f.play(mono);
    const int16_t in[] = {100, 300, -32768, -32768, 32767, 32767};
    int8_t bytes[sizeof(in)];
    std::memcpy(bytes, in, sizeof(in));
    check(playback->write(bytes, 3, f.stop) == 3, "mono");
    const auto out = f.queue->read(100);
    int16_t mixed[3] = {};
    check(out.size() == sizeof(mixed), "half the size");
    if (out.size() == sizeof(mixed)) std::memcpy(mixed, out.data(), sizeof(mixed));
    check(mixed[0] == 200 && mixed[1] == -32768 && mixed[2] == 32767, "average of left and right");
}

void test_wait_config() {
    Fixture f;
    check(!f.session->wait_config(10).has_value(), "nobody comes");
    std::thread later([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        f.open(kSbc);
    });
    const auto config = f.session->wait_config(5000);
    check(config.has_value() && *config == kSbc, "the session comes a little later");
    later.join();
}

// For the thread sanitizer: the stack, a call and the stream at the same time.
void test_threads() {
    Fixture f;
    f.stack->answer = FakeStack::kAtOnce;
    f.open(kSbc);
    std::atomic<bool> done{false};
    const auto queue = f.queue;
    std::thread reader([&] {
        while (!done) queue->read(512);
    });
    std::thread events([&] {
        for (int i = 0; i < 200; ++i) {
            f.session->on_suspended(BtStatus::kSuccess);
            f.session->set_enabled(i % 3 != 0);
            std::this_thread::sleep_for(std::chrono::microseconds(200));
        }
        f.session->set_enabled(true);
    });
    std::atomic<int64_t> now{0};
    BtPlayback playback(f.session, kSbc, [&] { return now += BtPlayback::kRetryMs; }, [](const std::string&) {});
    const auto data = ramp(static_cast<size_t>(896 * 4));
    for (int i = 0; i < 300; ++i) playback.write(data.data(), 896, f.stop);
    events.join();
    check(playback.write(data.data(), 896, f.stop) == 896, "still works");
    done = true;
    reader.join();
}

}  // namespace

int main() {
    test_config();
    test_playback(FakeStack::kAtOnce);
    test_playback(FakeStack::kLater);
    test_backpressure();
    test_refused();
    test_stack_side();
    test_disable();
    test_mono();
    test_wait_config();
    test_threads();
    if (failures != 0) return 1;
    std::printf("w737_bt_session_test: OK\n");
    return 0;
}
