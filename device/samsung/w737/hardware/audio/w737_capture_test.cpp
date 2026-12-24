// SPDX-License-Identifier: Apache-2.0
// Host self-test for w737_capture.h, run by tools/phase2a/build-vendor-img.sh.
// Usage: w737_capture_test <mixer_paths_w737.xml>

#include "w737_capture.h"
#include "w737_mixer_paths.h"

#include <cstdio>
#include <deque>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>

namespace {

using w737::CaptureTiming;
using w737::MicCapture;
using w737::StreamCommand;
using Clock = std::chrono::steady_clock;

constexpr int kPeriod = w737::kCapturePeriodFrames;

int failures = 0;

void check(bool ok, const char* what) {
    if (!ok) {
        std::fprintf(stderr, "w737_capture_test: FAIL: %s\n", what);
        ++failures;
    }
}

int64_t ms_since(Clock::time_point begin) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - begin).count();
}

void sleep_ms(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

template <typename F>
bool eventually(F condition) {
    const auto begin = Clock::now();
    while (!condition()) {
        if (ms_since(begin) > 5000) return false;
        sleep_ms(1);
    }
    return true;
}

// Shared with the test, because MicCapture owns the PCM itself.
struct Device {
    std::mutex mu;
    std::condition_variable cv;
    std::deque<int> script;  // >0 = one period with this sample value, <0 = read error
    bool open_ok = true;
    bool ready_but_empty = false;
    int open_ms = 0, close_ms = 0;
    int opens = 0, closes = 0, reads = 0, restarts = 0;
    int handles = 0, max_handles = 0;

    void feed(int value, int count = 1) {
        std::lock_guard<std::mutex> lock(mu);
        script.insert(script.end(), static_cast<size_t>(count), value);
        cv.notify_all();
    }
    int get(int Device::*field) {
        std::lock_guard<std::mutex> lock(mu);
        return this->*field;
    }
    bool drained() {
        std::lock_guard<std::mutex> lock(mu);
        return script.empty();
    }
};

class FakePcm final : public w737::CapturePcm {
public:
    explicit FakePcm(std::shared_ptr<Device> device) : d_(std::move(device)) {}

    bool open(std::string* error) override {
        int delay;
        {
            std::lock_guard<std::mutex> lock(d_->mu);
            ++d_->opens;
            d_->max_handles = std::max(d_->max_handles, ++d_->handles);
            delay = d_->open_ms;
        }
        sleep_ms(delay);
        std::lock_guard<std::mutex> lock(d_->mu);
        if (!d_->open_ok) {
            --d_->handles;
            *error = "no card";
        }
        return d_->open_ok;
    }
    int read(void* data, int frames) override {
        std::lock_guard<std::mutex> lock(d_->mu);
        ++d_->reads;
        if (d_->script.empty()) return -EAGAIN;
        const int value = d_->script.front();
        d_->script.pop_front();
        if (value < 0) return value;
        std::fill_n(static_cast<int16_t*>(data), frames * w737::kCaptureChannels,
                    static_cast<int16_t>(value));
        return frames;
    }
    int wait(int timeout_ms) override {
        std::unique_lock<std::mutex> lock(d_->mu);
        if (d_->ready_but_empty) return 1;
        return d_->cv.wait_for(lock, std::chrono::milliseconds(timeout_ms),
                               [this] { return !d_->script.empty(); });
    }
    int restart() override {
        std::lock_guard<std::mutex> lock(d_->mu);
        ++d_->restarts;
        return 0;
    }
    std::string gains() override { return "DEC0 Volume=100 (+16 dB)"; }
    void close() override {
        sleep_ms(d_->get(&Device::close_ms));
        std::lock_guard<std::mutex> lock(d_->mu);
        ++d_->closes;
        --d_->handles;
    }

private:
    std::shared_ptr<Device> d_;
};

struct Fixture {
    std::shared_ptr<Device> device = std::make_shared<Device>();
    std::mutex log_mu;
    std::string log;
    std::atomic<bool> stop{false};
    std::vector<int16_t> out;
    std::shared_ptr<MicCapture> mic;

    // Most tests look at the first samples of a session, so they run without the fade-in.
    explicit Fixture(CaptureTiming timing = {}, bool fade_in = false) {
        if (!fade_in) timing.silent_frames = timing.fade_frames = 0;
        mic = std::make_shared<MicCapture>(
                std::make_unique<FakePcm>(device),
                [this](const std::string& line) {
                    std::lock_guard<std::mutex> lock(log_mu);
                    log += line + "\n";
                },
                timing);
    }
    ~Fixture() { mic.reset(); }

    bool logged(const char* text) {
        std::lock_guard<std::mutex> lock(log_mu);
        return log.find(text) != std::string::npos;
    }
    // Returns the frame count and leaves the samples in out, prefilled so stale content shows.
    int read(MicCapture::Token token, int frames = kPeriod) {
        out.assign(static_cast<size_t>(frames) * w737::kCaptureChannels, 77);
        return mic->read(token, out.data(), frames, stop);
    }
    bool all(int value) const {
        return std::all_of(out.begin(), out.end(), [&](int16_t s) { return s == value; });
    }
    // Feeds periods and waits until the capture thread has moved them all into the ring.
    void fill_ring(int value, int periods) {
        device->feed(value, periods);
        check(eventually([&] { return device->drained(); }), "capture thread reads the PCM");
        const int reads = device->get(&Device::reads);
        check(eventually([&] { return device->get(&Device::reads) > reads; }), "capture thread runs");
    }
    // Reads until a period with this value arrives; anything but silence before it is an error.
    bool next_is(MicCapture::Token token, int value) {
        for (int i = 0; i < 200; ++i) {
            if (read(token) == kPeriod && all(value)) return true;
            if (!all(0)) return false;
        }
        return false;
    }
};

void test_config(const char* file_name) {
    check(w737::kMicPcmDevice == 1 && w737::kCaptureRate == 48000, "hw:0,1 at 48 kHz");
    check(w737::kCaptureChannels == 2 && w737::kCaptureFrameBytes == 4, "always 2 channels, S16");
    check(kPeriod % 480 == 0 && kPeriod * w737::kCaptureFrameBytes <= 4096, "period fits the driver");
    check(w737::kCapturePeriodCount >= 2 && w737::kCapturePeriodCount <= 8, "2-8 periods");
    check(w737::kCaptureRingFrames == 7680, "160 ms ring");

    std::ifstream file(file_name);
    const std::string xml((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    std::vector<w737::MixerSetting> settings;
    std::string error;
    check(w737::parse_mixer_path(xml, "builtin-mic", &settings, &error), "builtin-mic path");
    std::map<std::string, std::string> actual;
    for (const auto& s : settings) actual[s.control] = s.value;
    const std::map<std::string, std::string> expected = {
            {"MultiMedia2 Mixer SLIMBUS_0_TX", "1"}, {"AIF1_CAP Mixer SLIM TX0", "1"},
            {"AIF1_CAP Mixer SLIM TX1", "1"},        {"CDC_IF TX0 MUX", "DEC0"},
            {"CDC_IF TX1 MUX", "DEC1"},              {"ADC MUX0", "DMIC"},
            {"ADC MUX1", "DMIC"},                    {"DMIC MUX0", "DMIC0"},
            {"DMIC MUX1", "DMIC2"},                  {"DEC0 Volume", "96"},
            {"DEC1 Volume", "100"},
    };
    check(actual == expected, "builtin-mic path is the stereo DMIC route");
    check(w737::parse_mixer_path(xml, "speaker", &settings, &error), "speaker path");
    for (const auto& s : settings) check(actual.count(s.control) == 0, "speaker and mic share no control");
}

void test_levels() {
    w737::CaptureLevels empty;
    check(empty.rms_db(0) == -96.0 && empty.peak_db(1) == -96.0, "no data is -96 dBFS");
    const int16_t samples[] = {16384, 0, -16384, 0, 32767, 0, -32768, 0, -32767, 0, 32766, 0};
    w737::CaptureLevels levels;
    levels.add(samples, 2);
    check(std::abs(levels.rms_db(0) + 6.02) < 0.01 && std::abs(levels.peak_db(0) + 6.02) < 0.01,
          "half scale is -6 dBFS");
    check(levels.rms_db(1) == -96.0, "a dead right microphone stands out");
    levels.add(samples + 4, 4);
    check(levels.frames() == 6 && levels.clipped(0) == 3 && levels.clipped(1) == 0,
          "samples at the clip limit are counted per channel");
    check(levels.describe() == "6 frames, L peak 0.0 rms -1.2 dBFS clip 3, "
                               "R peak -96.0 rms -96.0 dBFS clip 0", "level text");
    const auto read = [](const char* name, int* raw) {
        *raw = 100;
        return std::strcmp(name, "DEC0 Volume") == 0;
    };
    check(w737::describe_mic_gains(read) == "DEC0 Volume=100 (+16 dB), DEC1 Volume=unreadable",
          "gain readback text");
}

void test_framework_standby() {
    Fixture f;
    w737::MicStream stream(f.mic);
    for (int session = 1; session <= 3; ++session) {
        stream.on_command(StreamCommand::kStart);
        f.device->feed(100 * session);
        bool heard = false;
        for (int i = 0; i < 200 && !heard; ++i) {
            f.out.assign(kPeriod * 2, 0);
            stream.read(f.out.data(), kPeriod, f.stop);
            heard = f.all(100 * session);
        }
        check(heard, "each session delivers its own samples");
        stream.on_command(StreamCommand::kBurst);
        stream.on_command(StreamCommand::kPause);
        check(f.device->get(&Device::closes) == session - 1, "pause alone keeps the PCM");
        stream.on_command(StreamCommand::kFlush);
        check(f.device->get(&Device::closes) == session && f.device->get(&Device::handles) == 0,
              "pause + flush closes the PCM once, without a standby command");
        stream.on_command(StreamCommand::kStandby);
        check(f.device->get(&Device::closes) == session, "a later standby does nothing");
    }
    check(f.logged("clip 0") && f.logged("0 overruns, close_ms ") && f.logged("DEC0 Volume=100"),
          "the close log has levels, overruns, close time and gains");
    for (const StreamCommand command : {StreamCommand::kStandby, StreamCommand::kDrain}) {
        const int opens = f.device->get(&Device::opens);
        stream.on_command(StreamCommand::kStart);
        check(eventually([&] { return f.device->get(&Device::opens) == opens + 1; }), "reopens");
        stream.on_command(command);
        check(f.device->get(&Device::handles) == 0, "standby and drain close the PCM too");
    }
    stream.on_command(StreamCommand::kStart);
    stream.close();
    check(f.device->get(&Device::handles) == 0, "closing the stream closes the PCM");
}

void test_flush_clears_ring() {
    Fixture f;
    const auto first = f.mic->start();
    f.fill_ring(1111, 4);
    check(f.read(first) == kPeriod && f.all(1111), "data arrives in order");
    f.mic->stop(first);
    f.read(first);
    check(f.all(0), "nothing left for the old session");
    const auto second = f.mic->start();
    check(f.read(second) == kPeriod && f.all(0), "old audio does not reach the next session");
    f.device->feed(2222);
    check(f.next_is(second, 2222), "the next session gets new audio");
    f.mic->stop(first);
    check(f.device->get(&Device::handles) == 1, "a stale stop does not end the new session");
}

void test_mute() {
    Fixture f;
    const auto token = f.mic->start();
    f.fill_ring(1111, 6);
    f.mic->set_mute(true);
    check(f.read(token) == kPeriod && f.all(0), "mute silences samples already in the ring");
    f.fill_ring(1111, 2);
    f.mic->set_mute(false);
    f.device->feed(1111);  // the period that was being recorded during the unmute
    f.device->feed(3333);
    check(f.next_is(token, 3333), "nothing said while muted is heard after the unmute");
}

void test_slow_close_reopen() {
    Fixture f;
    f.device->close_ms = 400;
    const auto first = f.mic->start();
    f.fill_ring(1111, 1);
    const auto begin = Clock::now();
    check(!f.mic->stop(first), "stop gives up waiting");
    check(ms_since(begin) >= 290, "stop waits 300 ms");
    const auto second = f.mic->start();
    check(f.device->get(&Device::closes) == 0 && f.device->get(&Device::opens) == 1,
          "no second open while the first handle is closing");
    f.device->feed(2222);
    check(f.next_is(second, 2222), "capture works again after a slow close");
    check(f.device->get(&Device::opens) == 2 && f.device->get(&Device::closes) == 1, "reopened once");
    check(f.device->get(&Device::max_handles) == 1, "never two handles");
    check(!f.mic->wedged(), "400 ms is slow, not wedged");
}

void test_wedge() {
    CaptureTiming timing;
    timing.close_wait_ms = 30;
    timing.wedge_ms = 150;
    Fixture f(timing);
    f.device->close_ms = 200;
    const auto first = f.mic->start();
    f.fill_ring(1111, 1);
    f.mic->stop(first);
    auto begin = Clock::now();
    const auto second = f.mic->start();
    check(ms_since(begin) < 100, "start does not wait for a wedged close");
    check(eventually([&] { return f.mic->wedged(); }), "a close beyond the limit trips the breaker");
    check(f.read(second) == kPeriod && f.all(0), "a wedged microphone is silent");
    f.mic->stop(second);
    f.mic->start();
    sleep_ms(50);
    check(f.device->get(&Device::opens) == 1, "a wedged PCM is never opened again");
    check(f.logged("capture wedged: PCM close took"), "the wedge is logged");
}

void test_stuck_open() {
    Fixture f;
    f.device->open_ms = 400;
    auto begin = Clock::now();
    const auto token = f.mic->start();
    check(ms_since(begin) < 200, "start does not wait for the PCM");
    begin = Clock::now();
    check(f.read(token) == kPeriod && f.all(0), "silence while the PCM opens");
    check(ms_since(begin) >= 19 && ms_since(begin) < 200, "silence is paced");
    f.stop = true;
    begin = Clock::now();
    f.read(token, w737::kCaptureRingFrames);
    check(ms_since(begin) < 100, "a closing stream does not wait");
}

void test_open_failure() {
    CaptureTiming timing;
    timing.min_backoff_ms = 100;
    Fixture f(timing);
    f.device->open_ok = false;
    const auto token = f.mic->start();
    check(eventually([&] { return f.logged("open failed"); }), "open failure is logged");
    f.read(token);
    check(f.all(0) && f.device->get(&Device::opens) == 1, "no immediate retry");
    {
        std::lock_guard<std::mutex> lock(f.device->mu);
        f.device->open_ok = true;
    }
    f.device->feed(5);
    check(f.next_is(token, 5), "retries after the backoff");
}

void test_overrun() {
    CaptureTiming timing;
    timing.min_backoff_ms = 500;
    Fixture f(timing);
    const auto token = f.mic->start();
    f.device->feed(-EPIPE);
    f.device->feed(1);
    check(f.next_is(token, 1), "one overrun recovers");
    check(f.device->get(&Device::restarts) == 1 && f.device->get(&Device::closes) == 0,
          "one overrun restarts in place");
    check(f.mic->take_lost_frames() == w737::kCaptureBufferFrames && f.mic->take_lost_frames() == 0,
          "lost frames are reported once");
    f.device->feed(-EPIPE);
    check(eventually([&] { return f.device->get(&Device::closes) == 1; }), "a second one closes");
    check(eventually([&] { return f.logged("2 overruns"); }), "overruns are in the close log");
    check(f.device->get(&Device::restarts) == 1, "no restart loop");
    f.mic->stop(token);
    f.mic->start();
    sleep_ms(30);
    check(f.device->get(&Device::opens) == 1, "a new session does not bypass the backoff");
    check(eventually([&] { return f.device->get(&Device::opens) == 2; }), "reopens after the backoff");
}

void test_ring_overflow() {
    Fixture f;
    const auto token = f.mic->start();
    f.fill_ring(1, 2);
    f.fill_ring(2, 8);
    check(f.mic->take_lost_frames() == 2 * kPeriod, "overflow is counted");
    int frames = 0;
    for (int i = 0; i < 8; ++i) {
        frames += f.read(token);
        check(f.all(2), "the oldest audio is dropped");
    }
    check(frames == w737::kCaptureRingFrames, "a full ring is 160 ms");
}

void test_stall() {
    CaptureTiming timing;
    timing.stall_ms = 60;
    Fixture f(timing);
    f.mic->start();
    check(eventually([&] { return f.device->get(&Device::closes) == 1; }), "a silent DSP closes the PCM");
    check(f.logged("no data from the DSP") && !f.mic->wedged(), "a stall is not a wedge");
}

void test_rate_guard() {
    constexpr int64_t kPeriodUs = 20'000;
    w737::CaptureRateGuard drift;
    bool ok = true;
    int64_t now = 0;
    for (int i = 0; i < 24 * 3600 * 50; ++i) ok &= drift.add(kPeriod, now += kPeriodUs - 20);
    check(ok, "a codec clock 0.1% fast is fine for 24 hours");

    // The reader stalls again and again, then empties the full hardware buffer at once.
    w737::CaptureRateGuard bursts;
    now = 0;
    for (int i = 0; i < 1000; ++i) {
        now += 4 * kPeriodUs;
        for (int p = 0; p < w737::kCapturePeriodCount; ++p) ok &= bursts.add(kPeriod, now);
    }
    now += 2'000'000;
    for (int p = 0; p < 2 * w737::kCapturePeriodCount; ++p) ok &= bursts.add(kPeriod, now);
    check(ok, "late reads of a full buffer are fine, even two in a row");

    w737::CaptureRateGuard loop;
    int periods = 0;
    while (periods < 100 && loop.add(kPeriod, periods * 200)) ++periods;
    check(periods >= 12 && periods <= 13, "a data loop trips after 250 ms of audio");
    w737::CaptureRateGuard twice;
    periods = 0;
    while (periods < 1000 && twice.add(kPeriod, periods * kPeriodUs / 2)) ++periods;
    check(periods < 60, "double speed trips within a second");
}

void test_late_reader() {
    Fixture f;
    const auto token = f.mic->start();
    for (int i = 0; i < 6; ++i) {
        sleep_ms(80);
        f.fill_ring(7, 4);  // a full hardware buffer at once
        for (int p = 0; p < 4; ++p) check(f.read(token) == kPeriod && f.all(7), "bursts are delivered");
    }
    check(f.device->get(&Device::closes) == 0 && !f.logged("faster than real time"),
          "reading in bursts does not close the PCM");
}

void test_data_loop() {
    Fixture f;
    const auto token = f.mic->start();
    f.device->feed(1234, 2000);
    check(eventually([&] { return f.device->get(&Device::closes) == 1; }), "a data loop closes the PCM");
    check(f.logged("mic capture: data faster than real time"), "the data loop is logged");
    for (int i = 0; i < 10; ++i) check(f.read(token) == kPeriod && f.all(0), "then the app gets silence");
    check(f.device->get(&Device::reads) <= 13, "it is cut within 250 ms of audio");
    f.mic->stop(token);
    f.mic->start();
    sleep_ms(30);
    check(f.device->get(&Device::opens) == 1 && !f.mic->wedged(), "no reopen before the backoff");
}

void test_fade_in() {
    // Blocks that do not line up with the periods, at both ends of the sample range.
    for (const int16_t level : {int16_t{32767}, int16_t{-32768}}) {
        w737::CaptureFadeIn fade(5 * kPeriod, kPeriod);
        std::vector<int16_t> all;
        while (all.size() < static_cast<size_t>(7 * kPeriod * 2)) {
            std::vector<int16_t> block(2 * 700, level);
            fade.apply(block.data(), 700);
            all.insert(all.end(), block.begin(), block.end());
        }
        const auto at = [&](int frame) { return std::abs(static_cast<int>(all[static_cast<size_t>(frame) * 2])); };
        bool silent = true, smooth = true, same = true;
        for (int i = 0; i < 7 * kPeriod; ++i) {
            if (i < 5 * kPeriod) silent &= at(i) == 0;
            // 32768 / 961 = 34.1 per frame; one step more would be a click.
            if (i > 0) smooth &= at(i) >= at(i - 1) && at(i) - at(i - 1) <= 35;
            same &= all[static_cast<size_t>(i) * 2] == all[static_cast<size_t>(i) * 2 + 1];
        }
        check(silent, "the first 100 ms are silent");
        check(smooth, "the fade-in rises evenly, with no step at either end");
        check(at(5 * kPeriod) > 0 && at(6 * kPeriod - 1) < std::abs(int{level}) &&
                      at(6 * kPeriod) == std::abs(int{level}), "the fade-in takes 20 ms");
        check(same, "both channels fade alike");
    }

    Fixture f({}, true);
    for (int session = 0; session < 2; ++session) {
        const auto token = f.mic->start();
        f.device->feed(30000, 5);
        f.device->feed(1000, 2);
        check(f.next_is(token, 1000) || !f.all(30000), "the pulse is not delivered");
        // next_is() stops at the fading period; the one after it is untouched.
        check(!f.all(0) && f.out[0] >= 0 && f.out[0] < 10, "each new session fades in from zero");
        check(f.read(token) == kPeriod && f.all(1000), "full level after the fade-in");
        f.mic->stop(token);
    }
    check(f.logged("L peak -30.3") && !f.logged("L peak -0."), "the logged level leaves out the pulse");
}

void test_no_spin() {
    for (const bool ready_but_empty : {false, true}) {
        Fixture f;
        f.device->ready_but_empty = ready_but_empty;
        const auto token = f.mic->start();
        check(eventually([&] { return f.device->get(&Device::reads) > 0; }), "reads");
        const int before = f.device->get(&Device::reads);
        const auto begin = Clock::now();
        sleep_ms(200);
        const int64_t elapsed = ms_since(begin);
        const int reads = f.device->get(&Device::reads) - before;
        check(reads <= (ready_but_empty ? elapsed / 2 : elapsed / 20) + 2, "an empty PCM is not polled in a loop");
        const auto stopping = Clock::now();
        check(f.mic->stop(token) && ms_since(stopping) < 200, "stop is noticed quickly");
        const int after = f.device->get(&Device::reads);
        sleep_ms(30);
        check(f.device->get(&Device::reads) == after, "no read after the close");
    }
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::fprintf(stderr, "usage: %s <mixer_paths_w737.xml>\n", argv[0]);
        return 2;
    }
    test_config(argv[1]);
    test_levels();
    test_framework_standby();
    test_flush_clears_ring();
    test_mute();
    test_slow_close_reopen();
    test_wedge();
    test_stuck_open();
    test_open_failure();
    test_overrun();
    test_ring_overflow();
    test_stall();
    test_rate_guard();
    test_late_reader();
    test_data_loop();
    test_fade_in();
    test_no_spin();
    if (failures != 0) return 1;
    std::printf("w737_capture_test: OK\n");
    return 0;
}
