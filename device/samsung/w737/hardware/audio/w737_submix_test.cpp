// SPDX-License-Identifier: Apache-2.0
// Host test for w737_submix.h, run by tools/phase2a/build-vendor-img.sh under ASan+UBSan and TSan.

#include "w737_submix.h"

#include <cstdio>
#include <future>

namespace {

using namespace std::chrono_literals;
using w737::StreamCommand;
using w737::SubmixBinding;
using w737::SubmixCapture;
using w737::SubmixPipe;
using w737::SubmixPipes;
using w737::SubmixPlayback;
using Clock = SubmixPipe::Clock;

int failures = 0;

void check(bool ok, const char* what) {
    if (!ok) {
        std::fprintf(stderr, "w737_submix_test: FAIL: %s\n", what);
        ++failures;
    }
}

void no_log(const std::string&) {}
const std::atomic<bool> kRun{false};

// Frames are numbered, 0 is silence.
struct Counter {
    uint32_t next = 1;
    std::vector<uint32_t> take(int frames) {
        std::vector<uint32_t> out(static_cast<size_t>(frames));
        for (uint32_t& f : out) f = next++;
        return out;
    }
};

int64_t ms_since(Clock::time_point start) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count();
}

int read_now(SubmixPipe& pipe, SubmixPipe::Token token, std::vector<uint32_t>* out, int frames) {
    out->assign(static_cast<size_t>(frames), 0);
    return pipe.read(token, out->data(), frames, Clock::now(), kRun);
}

void test_pipe() {
    for (const int rate : w737::kSubmixRates) {
        const int period = w737::submix_period_frames(rate);
        check(period % 16 == 0 && period >= rate / 50 && period < rate / 50 + 16, "period: 20 ms in steps of 16");
        SubmixPipe pipe(rate);
        Counter frames;
        std::vector<uint32_t> out;
        const auto writer = pipe.start_writer();
        pipe.write(writer, frames.take(period).data(), period);  // nobody listens: dropped
        const auto reader = pipe.start_reader();
        check(read_now(pipe, reader, &out, period) == 0, "an empty pipe gives nothing");
        uint32_t expected = frames.next;
        pipe.write(writer, frames.take(period).data(), period);
        check(read_now(pipe, reader, &out, period) == 0, "waits for a cushion of two periods");
        pipe.write(writer, frames.take(period).data(), period);
        // Many times around the ring, with odd sizes; every frame once and in order
        for (int i = 0; i < 60; ++i) {
            const int n = period - (i % 3);
            check(read_now(pipe, reader, &out, n) == n, "full read");
            for (const uint32_t f : out) {
                if (f != expected++) {
                    check(false, "frames in order, none lost or doubled");
                    return;
                }
            }
            pipe.write(writer, frames.take(n).data(), n);
        }
        check(pipe.take_lost_frames(reader) == 0, "nothing lost");

        // The reader is too slow: the newest frames stay.
        const int much = pipe.capacity() * 3;
        const uint32_t newest = frames.next + static_cast<uint32_t>(much) - 1;
        pipe.write(writer, frames.take(much).data(), much);
        check(pipe.take_lost_frames(reader) > pipe.capacity() && pipe.take_lost_frames(reader) == 0, "loss is counted once");
        check(read_now(pipe, reader, &out, pipe.capacity()) == pipe.capacity() && out.back() == newest &&
                      out.front() == newest - static_cast<uint32_t>(pipe.capacity()) + 1, "the newest frames survive");
        pipe.write(writer, frames.take(period).data(), period);
        pipe.write(writer, frames.take(period).data(), period);
        pipe.write(writer, frames.take(period).data(), period);
        pipe.trim(reader);
        check(read_now(pipe, reader, &out, 3 * period) == 2 * period, "trimmed to the cushion");
        pipe.write(writer, frames.take(period).data(), period);
        check(read_now(pipe, reader, &out, period) == 0, "a new cushion after a gap");

        // Another owner; the calls of the old one do nothing.
        const auto second = pipe.start_reader();
        pipe.stop_reader(reader);
        pipe.trim(reader);
        check(read_now(pipe, reader, &out, period) == 0 && pipe.take_lost_frames(reader) == 0, "the old reader is out");
        const auto other = pipe.start_writer();
        pipe.write(writer, frames.take(4 * period).data(), 4 * period);
        check(read_now(pipe, second, &out, period) == 0, "the old writer is out");
        expected = frames.next;
        pipe.write(other, frames.take(4 * period).data(), 4 * period);
        check(read_now(pipe, second, &out, period) == period && out.front() == expected, "the new pair works");
        pipe.stop_reader(second);
        pipe.stop_writer(other);
        pipe.write(other, frames.take(period).data(), period);
        check(read_now(pipe, second, &out, period) == 0, "both ends stopped");
        check(pipe.read(0, out.data(), period, Clock::now(), kRun) == 0, "token 0 is nobody");
    }
}

void test_pipes() {
    SubmixPipes pipes;
    auto a = pipes.get("a", 44100);
    check(a != nullptr && pipes.get("a", 44100) == a && pipes.rate("a") == 44100, "one pipe for each address");
    check(pipes.get("a", 48000) == nullptr, "the other end runs at another rate");
    check(pipes.get("b", 48000) != a, "another pipe for another address");
    check(pipes.rate("b") == 0, "a pipe without streams is gone");
    a.reset();
    check(pipes.rate("a") == 0 && pipes.get("a", 48000) != nullptr, "another rate once both streams are closed");
}

struct Streams {
    explicit Streams(int rate) : rate(rate), pipe(std::make_shared<SubmixPipe>(rate)) {}
    std::unique_ptr<SubmixPlayback> output() {
        return std::make_unique<SubmixPlayback>(std::make_shared<SubmixBinding>(pipe), rate, no_log);
    }
    std::unique_ptr<SubmixCapture> input() {
        return std::make_unique<SubmixCapture>(std::make_shared<SubmixBinding>(pipe), rate, no_log);
    }
    const int rate;
    const std::shared_ptr<SubmixPipe> pipe;
};

void write(SubmixPlayback& output, Counter* frames, int n, const std::atomic<bool>& stop = kRun) {
    check(output.write(reinterpret_cast<const int8_t*>(frames->take(n).data()), n, stop) == n, "takes everything");
}

// Each end alone runs in real time and never waits for the other one.
void test_alone() {
    Streams s(48000);
    Counter frames;
    auto output = s.output();
    auto start = Clock::now();
    for (int i = 0; i < 10; ++i) write(*output, &frames, 960);
    check(ms_since(start) >= 195 && ms_since(start) < 2000, "an output without a listener takes 20 ms for 20 ms");
    output.reset();

    auto input = s.input();
    std::vector<uint32_t> out(960);
    start = Clock::now();
    for (int i = 0; i < 10; ++i) {
        out.assign(960, 7);
        check(input->read(out.data(), 960, kRun) == 960, "always all frames");
        check(std::count(out.begin(), out.end(), 0u) == 960, "silence");
    }
    check(ms_since(start) >= 195 && ms_since(start) < 2000, "an input without a player takes 20 ms for 20 ms");
}

// A player and a recorder, where the player vanishes and another one comes, and the recorder restarts in between.
void test_together() {
    Streams s(44100);
    const int n = w737::submix_period_frames(44100);
    std::atomic<bool> stop{false};
    std::thread player([&] {
        Counter frames;
        for (int round = 0; round < 3; ++round) {
            auto output = s.output();
            for (int i = 0; i < 15; ++i) write(*output, &frames, n, stop);
        }  // destroyed without a word, as after the death of audioserver
        stop = true;
    });
    int64_t heard = 0;
    uint32_t last = 0;
    bool ordered = true;
    auto input = s.input();
    input->on_command(StreamCommand::kStart);
    for (int i = 0; !stop; ++i) {
        std::vector<uint32_t> out(static_cast<size_t>(n));
        check(input->read(out.data(), n, kRun) == n, "all frames");
        for (const uint32_t f : out) {
            if (f == 0) continue;
            ordered &= f > last;
            last = f;
            ++heard;
        }
        if (i == 20) {
            input->on_command(StreamCommand::kPause);
            input->on_command(StreamCommand::kFlush);
            input->on_command(StreamCommand::kStart);
        }
    }
    player.join();
    check(ordered, "never backwards, nothing twice");
    std::printf("w737_submix_test: heard %lld of %d frames\n", static_cast<long long>(heard), 45 * n);
    check(heard > 10 * n, "the sound arrives");
}

// stop ends every wait at once, also in the middle of a very long buffer.
void test_stop() {
    Streams s(8000);
    for (const bool is_input : {false, true}) {
        std::atomic<bool> stop{false};
        auto done = std::async(std::launch::async, [&] {
            std::vector<uint32_t> big(80000);  // 10 s
            if (is_input) {
                s.input()->read(big.data(), 80000, stop);
            } else {
                s.output()->write(reinterpret_cast<const int8_t*>(big.data()), 80000, stop);
            }
        });
        std::this_thread::sleep_for(50ms);
        const auto start = Clock::now();
        stop = true;
        check(done.wait_for(5s) == std::future_status::ready && ms_since(start) < 1000, "stop ends the wait");
    }
}

void test_rebind() {
    const auto a = std::make_shared<SubmixPipe>(48000), b = std::make_shared<SubmixPipe>(48000);
    const auto binding = std::make_shared<SubmixBinding>(a);
    SubmixPlayback output(binding, 48000, no_log);
    const auto on_a = a->start_reader(), on_b = b->start_reader();
    Counter frames;
    std::vector<uint32_t> out;
    for (int i = 0; i < 2; ++i) write(output, &frames, 960);
    check(read_now(*a, on_a, &out, 960) == 960 && read_now(*b, on_b, &out, 960) == 0, "first device");
    binding->set(b);
    for (int i = 0; i < 2; ++i) write(output, &frames, 960);
    check(read_now(*b, on_b, &out, 960) == 960, "second device");
    binding->set(nullptr);
    write(output, &frames, 960);
    check(!output.is_open(), "no device");
    binding->set(a);
    output.close();
    binding->set(b);
    check(binding->get() == nullptr && a.use_count() == 1, "a closed stream holds no pipe");
}

// Streams that come and go in several threads, for the sanitizers
void test_stress() {
    SubmixPipes pipes;
    std::atomic<bool> stop{false};
    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t) {
        threads.emplace_back([&, t] {
            std::vector<uint32_t> data(320, 1);
            for (int i = 0; !stop; ++i) {
                const auto pipe = pipes.get("x", 16000);
                const auto binding = std::make_shared<SubmixBinding>(pipe);
                if (t % 2 == 0) {
                    SubmixPlayback output(binding, 16000, no_log);
                    for (int k = 0; k < i % 4; ++k) output.write(reinterpret_cast<const int8_t*>(data.data()), 320, stop);
                } else {
                    SubmixCapture input(binding, 16000, no_log);
                    input.read(data.data(), 320, stop);
                    if (i % 3 == 0) input.on_command(StreamCommand::kFlush);
                    input.read(data.data(), 320, stop);
                    input.take_lost_frames();
                    std::fill(data.begin(), data.end(), 1u);
                }
            }
        });
    }
    std::this_thread::sleep_for(700ms);
    stop = true;
    for (std::thread& t : threads) t.join();
    check(pipes.rate("x") == 0, "no pipe is left");
}

}  // namespace

int main() {
    test_pipe();
    test_pipes();
    test_alone();
    test_together();
    test_stop();
    test_rebind();
    test_stress();
    if (failures != 0) return 1;
    std::printf("w737_submix_test: OK\n");
    return 0;
}
