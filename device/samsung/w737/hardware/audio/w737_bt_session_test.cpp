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

// Answers inside the call, later from another thread, or not at all; or the call itself does not return.
class FakeStack final : public w737::BtStack {
public:
    enum Answer { kAtOnce, kLater, kNever, kHang };
    explicit FakeStack(BtSession& session) : session_(session) {}
    ~FakeStack() override { join(); }

    bool start() override {
        ++starts;
        return reply([this] { session_.on_started(start_status); });
    }
    bool suspend() override {
        ++suspends;
        return reply([this] { session_.on_suspended(BtStatus::kSuccess); });
    }
    bool remote_delay_ms(int* ms) override {
        *ms = delay_ms;
        return true;
    }
    void join() {
        if (thread_.joinable()) thread_.join();
    }

    std::atomic<int> starts{0}, suspends{0}, delay_ms{0};
    std::atomic<Answer> answer{kAtOnce};
    std::atomic<BtStatus> start_status{BtStatus::kSuccess};
    std::atomic<bool> accepts{true};
    std::atomic<bool> release{false};  // ends kHang

private:
    bool reply(std::function<void()> f) {
        if (answer == kAtOnce) f();
        if (answer == kLater) {
            join();
            thread_ = std::thread([f = std::move(f)] {
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
                f();
            });
        }
        while (answer == kHang && !release) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        return accepts;
    }
    BtSession& session_;
    std::thread thread_;
};

const BtPcmConfig kSbc{44100, 2, 16};
const BtPcmConfig kLdac{96000, 2, 32};

using TestClock = std::chrono::steady_clock;

int64_t ms_since(TestClock::time_point begin) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(TestClock::now() - begin).count();
}

// The other side works on threads of its own.
template <typename F>
bool eventually(F condition) {
    const auto begin = TestClock::now();
    while (!condition()) {
        if (ms_since(begin) > 5000) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
}

std::vector<int8_t> ramp(size_t bytes) {
    std::vector<int8_t> v(bytes);
    for (size_t i = 0; i < bytes; ++i) v[i] = static_cast<int8_t>(i * 31 + i / 256);
    return v;
}

struct Fixture {
    std::shared_ptr<BtSession> session;
    std::shared_ptr<FakeStack> stack;
    std::shared_ptr<FakeQueue> queue;
    std::atomic<bool> stop{false};
    std::vector<std::string> log;
    uint64_t id = 0;

    explicit Fixture(int reply_ms = 4500) {
        BtSession::Timing timing;
        timing.reply_ms = reply_ms;
        timing.retry_ms = 60;
        timing.delay_refresh_ms = 5;
        session = std::make_shared<BtSession>(timing);
        stack = std::make_shared<FakeStack>(*session);
    }
    uint64_t open(const BtPcmConfig& c) {
        queue = std::make_shared<FakeQueue>(static_cast<size_t>(c.queue_frames() * c.queue_frame_bytes()));
        return id = session->begin(stack, queue, c);
    }
    std::unique_ptr<BtPlayback> play(const BtPcmConfig& c) {
        return std::make_unique<BtPlayback>(session, c, [this](const std::string& s) { log.push_back(s); });
    }
    // One period; the stream may need a moment to start.
    bool plays(BtPlayback& playback, const BtPcmConfig& c) {
        const auto data = ramp(static_cast<size_t>(c.period_frames() * c.stream_frame_bytes()));
        return eventually([&] { return playback.write(data.data(), c.period_frames(), stop) == c.period_frames(); });
    }
};

void test_config() {
    check(kSbc.valid() && kSbc.queue_frame_bytes() == 4 && kSbc.period_frames() == 896, "44.1 kHz");
    check(kLdac.valid() && kLdac.queue_frame_bytes() == 8 && kLdac.period_frames() == 1920, "LDAC: 96 kHz, 32 bit");
    check(BtPcmConfig{48000, 2, 24}.queue_frame_bytes() == 6, "24 bit is packed");
    check(BtPcmConfig{48000, 2, 16}.period_frames() == 960, "48 kHz");
    check(BtPcmConfig{48000, 1, 16}.valid() && !BtPcmConfig{48000, 1, 24}.valid(), "mono only with 16 bit");
    for (const BtPcmConfig& c : {BtPcmConfig{}, BtPcmConfig{16000, 2, 16}, BtPcmConfig{48000, 2, 20}}) {
        check(!c.valid(), "refused");
    }
}

void test_playback(const BtPcmConfig& c, FakeStack::Answer answer) {
    Fixture f;
    f.stack->answer = answer;
    f.stack->delay_ms = 220;
    const int period = c.period_frames();
    const auto data = ramp(static_cast<size_t>(period * c.stream_frame_bytes()));
    auto playback = f.play(c);
    check(playback->write(data.data(), period, f.stop) == 0 && !playback->is_open(), "no session: nothing taken");
    check(f.log.size() == 1, "one line in the log");

    f.open(c);
    check(playback->write(data.data(), period, f.stop) == period, "the first sound is not lost");
    check(f.stack->starts == 1 && playback->is_open() && playback->begin_drain() == period, "started and queued");
    check(eventually([&] { return playback->latency_ms() == c.queue_frames() * 1000 / c.rate + 220; }),
          "latency has the delay of the headphones");
    check(playback->queued_frames() == period + 220 * c.rate / 1000, "position has the delay too");
    check(f.queue->read(1 << 20) == data, "the samples arrive unchanged");

    playback->on_command(StreamCommand::kFlush);
    check(playback->is_open(), "flush does not suspend");
    playback->on_command(StreamCommand::kPause);
    check(!playback->is_open() && eventually([&] { return f.session->idle(); }), "pause suspends");
    playback->on_command(StreamCommand::kStandby);
    check(f.stack->suspends == 1, "once");
    check(f.plays(*playback, c) && f.stack->starts == 2, "and it starts again");
}

void test_backpressure() {
    Fixture f;
    f.open(kLdac);
    auto playback = f.play(kLdac);
    const int frames = kLdac.queue_frames() * 4;
    const auto data = ramp(static_cast<size_t>(frames * 8));
    std::vector<int8_t> got;
    std::thread reader([&] {
        while (got.size() < data.size()) {
            const auto part = f.queue->read(5000);  // no whole number of periods
            got.insert(got.end(), part.begin(), part.end());
            std::this_thread::sleep_for(std::chrono::microseconds(300));
        }
    });
    int done = 0;
    while (done < frames) {
        done += playback->write(data.data() + static_cast<size_t>(done) * 8, std::min(1920, frames - done), f.stop);
    }
    reader.join();
    check(got == data, "a slow reader slows the writer, everything arrives in order");

    // Nobody reads any more: the first write waits a little, the next ones not at all.
    while (playback->write(data.data(), 1920, f.stop) == 1920) {
    }
    const auto begin = TestClock::now();
    for (int i = 0; i < 20; ++i) check(playback->write(data.data(), 1920, f.stop) == 0, "full");
    check(ms_since(begin) < 100, "a stack that has stopped reading does not hold up the stream");
    f.queue->read(1 << 20);
    check(playback->write(data.data(), 1920, f.stop) == 1920, "and it goes on when the stack reads again");
}

void test_refused() {
    Fixture f;
    f.open(kSbc);
    f.stack->start_status = BtStatus::kFailure;
    auto playback = f.play(kSbc);
    const auto data = ramp(static_cast<size_t>(896 * 4));
    const auto begin = TestClock::now();
    check(playback->write(data.data(), 896, f.stop) == 0, "refused");
    for (int i = 0; i < 5; ++i) playback->write(data.data(), 896, f.stop);
    check(ms_since(begin) < 1000 && f.log.size() == 1, "no waiting, one line in the log");
    f.stack->start_status = BtStatus::kSuccess;
    check(f.plays(*playback, kSbc) && f.stack->starts >= 2, "works later");

    Fixture g;
    g.open(kSbc);
    g.stack->accepts = false;
    g.stack->answer = FakeStack::kNever;
    auto dead = g.play(kSbc);
    check(dead->write(data.data(), 896, g.stop) == 0, "the call to the stack fails");
}

// The stack does not answer, or its call never returns. audioserver must not notice more than one short wait.
void test_hanging_stack(FakeStack::Answer answer) {
    Fixture f;
    f.open(kLdac);
    f.stack->answer = answer;
    auto playback = f.play(kLdac);
    const auto data = ramp(static_cast<size_t>(1920 * 8));
    auto begin = TestClock::now();
    check(playback->write(data.data(), 1920, f.stop) == 0, "not started");
    check(ms_since(begin) < 600, "the first write waits a little");
    begin = TestClock::now();
    for (int i = 0; i < 50; ++i) check(playback->write(data.data(), 1920, f.stop) == 0, "still not");
    playback->on_command(StreamCommand::kStandby);
    f.session->set_enabled(false);
    f.session->set_enabled(true);
    f.session->end(f.id);
    check(!f.session->wait_config(1).has_value(), "disconnected");
    playback.reset();
    check(ms_since(begin) < 200, "nothing else waits: writes, standby, a call, the disconnect, closing");

    // The next connection works as soon as the stack is back.
    f.stack->release = true;
    f.stack->answer = FakeStack::kAtOnce;
    f.open(kSbc);
    auto next = f.play(kSbc);
    check(f.plays(*next, kSbc), "the next connection plays");
}

// The user forgets the headphones while LDAC plays: the session is gone from one moment to the next, many times.
void test_sudden_disconnect() {
    Fixture f;
    const auto data = ramp(static_cast<size_t>(1920 * 8));
    for (int round = 0; round < 30; ++round) {
        const uint64_t id = f.open(kLdac);
        const auto queue = f.queue;
        std::atomic<bool> done{false};
        std::thread reader([&] {
            while (!done) queue->read(15360);
        });
        std::thread stack([&] {
            std::this_thread::sleep_for(std::chrono::microseconds(300 * round));
            f.session->end(id);
        });
        auto playback = f.play(kLdac);
        const auto begin = TestClock::now();
        while (f.session->config().has_value()) playback->write(data.data(), 1920, f.stop);
        check(playback->write(data.data(), 1920, f.stop) == 0, "nothing goes to a session that is gone");
        playback->on_command(StreamCommand::kStandby);
        playback.reset();
        check(ms_since(begin) < 1000, "the stream is free at once, for the speakers");
        stack.join();
        done = true;
        reader.join();
    }
    f.open(kLdac);
    auto playback = f.play(kLdac);
    check(f.plays(*playback, kLdac), "and it can be connected again");
}

void test_stack_side() {
    Fixture f;
    const uint64_t first = f.open(kLdac);
    auto playback = f.play(kLdac);
    check(f.plays(*playback, kLdac), "playing");
    f.session->on_suspended(BtStatus::kFailure);
    check(f.plays(*playback, kLdac) && f.stack->starts == 1, "a failed suspend changes nothing");
    f.session->on_suspended(BtStatus::kSuccess);  // the headphones paused the stream
    check(f.plays(*playback, kLdac) && f.stack->starts == 2, "it resumes by itself");

    // Another codec: the old stream must not write into the new session.
    const BtPcmConfig aac{48000, 2, 16};
    f.session->end(first);
    f.open(aac);
    const auto data = ramp(static_cast<size_t>(1920 * 8));
    check(playback->write(data.data(), 1920, f.stop) == 0 && f.queue->readable() == 0, "wrong format: nothing written");
    playback.reset();
    auto next = f.play(aac);
    check(f.plays(*next, aac) && f.queue->readable() == 960 * 4, "new stream with the new format");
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
    check(f.plays(*playback, kSbc), "playing");
    f.session->set_enabled(false);
    check(playback->write(data.data(), 896, f.stop) == 0, "a call keeps A2DP off");
    check(eventually([&] { return f.session->idle(); }) && f.stack->suspends == 1 && f.stack->starts == 1, "suspended");
    f.session->set_enabled(true);
    check(f.plays(*playback, kSbc) && f.stack->starts == 2, "until it is over");
}

void test_late_answer() {
    Fixture f(50);
    f.open(kSbc);
    f.stack->answer = FakeStack::kNever;
    auto playback = f.play(kSbc);
    const auto data = ramp(static_cast<size_t>(896 * 4));
    check(playback->write(data.data(), 896, f.stop) == 0, "no answer in time");
    playback->close();
    check(eventually([&] { return f.session->idle(); }), "given up");
    f.stack->answer = FakeStack::kAtOnce;
    f.session->on_started(BtStatus::kSuccess);
    check(eventually([&] { return f.stack->suspends >= 1 && f.session->idle(); }), "a late start is stopped again");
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

}  // namespace

int main() {
    test_config();
    for (const BtPcmConfig& c : {kSbc, BtPcmConfig{48000, 2, 24}, kLdac}) {
        test_playback(c, FakeStack::kAtOnce);
        test_playback(c, FakeStack::kLater);
    }
    test_backpressure();
    test_refused();
    test_hanging_stack(FakeStack::kNever);
    test_hanging_stack(FakeStack::kHang);
    test_sudden_disconnect();
    test_stack_side();
    test_disable();
    test_late_answer();
    test_mono();
    test_wait_config();
    if (failures != 0) return 1;
    std::printf("w737_bt_session_test: OK\n");
    return 0;
}
