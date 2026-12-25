// SPDX-License-Identifier: Apache-2.0
// Host self-test for w737_playback.h and w737_mixer_paths.h, run by tools/phase2a/build-vendor-img.sh.
// Usage: w737_playback_test <mixer_paths_w737.xml>

#include "w737_mixer_paths.h"
#include "w737_playback.h"

#include <cstdio>
#include <deque>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <vector>

namespace {

using w737::SpeakerPlayback;

int failures = 0;

void check(bool ok, const char* what) {
    if (!ok) {
        std::fprintf(stderr, "w737_playback_test: FAIL: %s\n", what);
        ++failures;
    }
}

// Plays back a script of write()/wait() results; when the script is empty it accepts everything.
class FakeDevice final : public w737::PcmDevice {
public:
    std::deque<int> writes;
    std::deque<int> waits;
    int default_write = 0;  // 0 = accept all frames
    int default_wait = 1;
    bool open_ok = true;
    int prepare_result = 0;
    int queued = 0;
    int opens = 0, prepares = 0, starts = 0, stops = 0, closes = 0;
    std::vector<int8_t> played;

    bool open(std::string* error) override {
        ++opens;
        if (!open_ok) *error = "no card";
        return open_ok;
    }
    int write(const void* data, int frames) override {
        int n = default_write == 0 ? frames : default_write;
        if (!writes.empty()) {
            n = writes.front();
            writes.pop_front();
        }
        if (n > 0) {
            const auto* bytes = static_cast<const int8_t*>(data);
            played.insert(played.end(), bytes, bytes + n * w737::kPlaybackFrameBytes);
        }
        return n;
    }
    int wait(int) override {
        if (waits.empty()) return default_wait;
        const int result = waits.front();
        waits.pop_front();
        return result;
    }
    int prepare() override {
        ++prepares;
        return prepare_result;
    }
    void start() override { ++starts; }
    int queued_frames() override { return queued; }
    void stop() override { ++stops; }
    void close() override { ++closes; }
};

struct Fixture {
    FakeDevice device;
    int64_t now = 1000;
    std::atomic<bool> stop{false};
    std::vector<int8_t> data;
    SpeakerPlayback playback{&device, [this] { return now; }, [](const std::string&) {}};

    Fixture() {
        for (int i = 0; i < w737::kPlaybackPeriodFrames * w737::kPlaybackFrameBytes; ++i) {
            data.push_back(static_cast<int8_t>(i * 7));
        }
    }
    int play() { return playback.write(data.data(), w737::kPlaybackPeriodFrames, stop); }
};

void test_pcm_config() {
    // Limits of q6asm-dai.c with patch layer-a/0007.
    check(w737::kPlaybackRate == 48000, "rate is 48 kHz");
    check(w737::kPlaybackChannels == 2 && w737::kPlaybackFrameBytes == 4, "stereo S16 frames");
    check(w737::kPlaybackPeriodFrames % 480 == 0, "period is a multiple of 480 frames");
    check(w737::kPlaybackPeriodCount >= 2 && w737::kPlaybackPeriodCount <= 8, "2-8 periods");
    const int period_bytes = w737::kPlaybackPeriodFrames * w737::kPlaybackFrameBytes;
    check(period_bytes >= 128 && period_bytes <= 65536, "period size within driver limits");
    check(w737::kPlaybackStartFrames == 4 * w737::kPlaybackPeriodFrames &&
                  w737::kPlaybackStartFrames == w737::kPlaybackBufferFrames,
          "playback starts with all 4 periods queued");
}

void test_volume() {
    constexpr int kUnity = 84;
    check(w737::master_volume_to_raw(1.0f, false, kUnity) == kUnity, "full volume is unity");
    check(w737::master_volume_to_raw(4.0f, false, kUnity) == kUnity, "never above unity");
    check(w737::master_volume_to_raw(1.0f, true, kUnity) == 0, "mute");
    check(w737::master_volume_to_raw(0.0f, false, kUnity) == 0, "zero volume");
    check(w737::master_volume_to_raw(-1.0f, false, kUnity) == 0, "negative volume");
    check(w737::master_volume_to_raw(std::nanf(""), false, kUnity) == 0, "NaN volume");
    check(w737::master_volume_to_raw(0.5f, false, kUnity) == kUnity - 6, "half is -6 dB");
    check(w737::master_volume_to_raw(1e-9f, false, kUnity) == 0, "clamped at the bottom");
    int previous = 0;
    for (int i = 0; i <= 100; ++i) {
        const int raw = w737::master_volume_to_raw(static_cast<float>(i) / 100.0f, false, kUnity);
        check(raw >= previous && raw <= kUnity, "volume is monotonic and in range");
        previous = raw;
    }
}

void test_buffers() {
    Fixture whole;
    check(whole.play() == w737::kPlaybackPeriodFrames, "whole period accepted");
    check(whole.device.played == whole.data, "data unchanged");

    Fixture partial;
    partial.device.writes = {100, -EAGAIN, 0, 300};
    check(partial.play() == w737::kPlaybackPeriodFrames, "partial writes continue");
    check(partial.device.played == partial.data, "partial writes keep order, no loss or repeat");

    Fixture stopping;
    stopping.stop = true;
    check(stopping.play() == 0 && stopping.device.played.empty(), "stop request ends the write");
}

void test_underrun() {
    Fixture once;
    once.device.writes = {-EPIPE};
    check(once.play() == w737::kPlaybackPeriodFrames, "underrun recovers");
    check(once.device.prepares == 1 && once.playback.xruns() == 1, "underrun prepares once");
    check(once.device.played == once.data, "nothing lost after an underrun");
    check(once.device.starts == 0, "an underrun only refills, it does not force a start");
    once.now += SpeakerPlayback::kXrunWindowMs;
    once.device.writes = {-EPIPE};
    check(once.play() == w737::kPlaybackPeriodFrames && once.playback.is_open(),
          "a later isolated underrun recovers too");

    Fixture poll;
    poll.device.writes = {-EAGAIN};
    poll.device.waits = {-EPIPE};
    check(poll.play() == w737::kPlaybackPeriodFrames && poll.device.prepares == 1,
          "underrun reported by poll recovers");

    Fixture forever;
    forever.device.default_write = -EPIPE;
    check(forever.play() == 0 && !forever.playback.is_open(), "endless underruns give up");
    check(forever.device.prepares == 1, "endless underruns restart the PCM once");
}

// The failure seen on 20b4fad: every write succeeds until the PCM starts, then it underruns again.
void test_underrun_loop() {
    Fixture f;
    const int minutes = 10;
    for (int i = 0; i < minutes * 60 * 50; ++i) {
        if (i % 4 == 3) f.device.writes = {-EPIPE};
        f.play();
        f.now += 20;
    }
    // Mutes of 10, 20, 40, 80, 160, 160... s: each round may open once and restart once.
    check(f.device.opens <= 8, "an underrun loop is cut off with a growing mute time");
    check(f.device.prepares <= f.device.opens, "at most one restart per open");

    Fixture mute;
    mute.device.writes = {-EPIPE, 100, -EPIPE};
    check(mute.play() == 100 && !mute.playback.is_open(), "a successful write does not reset the guard");
    mute.now += SpeakerPlayback::kMinMuteMs - 1;
    check(mute.play() == 0 && mute.device.opens == 1, "silent during the mute time");
    mute.playback.on_command(w737::StreamCommand::kStandby);
    check(mute.play() == 0 && mute.device.opens == 1, "standby does not cancel the mute time");
    mute.now += 1;
    check(mute.play() == w737::kPlaybackPeriodFrames && mute.device.opens == 2, "plays again afterwards");
}

// Model of the PCM: starts by itself at a threshold, and the DSP then takes two periods at once.
class DspModel final : public w737::PcmDevice {
public:
    explicit DspModel(int start_frames) : start_frames_(start_frames) {}
    int starts = 0;
    int xruns = 0;

    bool open(std::string*) override { return true; }
    int write(const void*, int frames) override {
        if (xrun_) return -EPIPE;
        const int n = std::min(frames, w737::kPlaybackBufferFrames - queued_);
        if (n == 0) return -EAGAIN;
        queued_ += n;
        if (!running_ && queued_ >= start_frames_) {
            running_ = true;
            ++starts;
            take(2 * w737::kPlaybackPeriodFrames);
        }
        return n;
    }
    int wait(int) override {
        tick();
        return xrun_ ? -EPIPE : 1;
    }
    int prepare() override {
        queued_ = 0;
        running_ = xrun_ = false;
        return 0;
    }
    void start() override { running_ = true; }
    int queued_frames() override { return queued_; }
    void stop() override { prepare(); }
    void close() override { prepare(); }
    void tick() {
        if (running_) take(w737::kPlaybackPeriodFrames);
    }

private:
    void take(int frames) {
        queued_ -= frames;
        if (queued_ <= 0) {
            queued_ = 0;
            running_ = false;
            xrun_ = true;
            ++xruns;
        }
    }
    int start_frames_;
    int queued_ = 0;
    bool running_ = false;
    bool xrun_ = false;
};

void test_start_threshold() {
    const std::vector<int8_t> period(w737::kPlaybackPeriodFrames * w737::kPlaybackFrameBytes);
    const std::atomic<bool> stop{false};
    const auto run = [&](DspModel* dsp) {
        int64_t now = 0;
        SpeakerPlayback playback(dsp, [&] { return now; }, [](const std::string&) {});
        for (int i = 0; i < 500; ++i, now += 20) {
            playback.write(period.data(), w737::kPlaybackPeriodFrames, stop);
            dsp->tick();
        }
    };
    DspModel fixed(w737::kPlaybackStartFrames);
    run(&fixed);
    check(fixed.xruns == 0 && fixed.starts == 1, "a full buffer survives the DSP prefetch");
    DspModel old(2 * w737::kPlaybackPeriodFrames);
    run(&old);
    check(old.xruns == 2, "the old threshold underruns and is then muted");
}

// What StreamHalAidl::standby() sends to an active output.
void test_standby_sequence() {
    using w737::StreamCommand;
    using w737::StreamState;
    Fixture f;
    StreamState state = StreamState::kStandby;
    const auto send = [&](StreamCommand command) {
        f.playback.on_command(command);
        state = w737::next_stream_state(false, state, command);
        return state;
    };
    check(send(StreamCommand::kStart) == StreamState::kIdle, "start");
    f.play();
    check(send(StreamCommand::kBurst) == StreamState::kActive, "burst");
    check(send(StreamCommand::kPause) == StreamState::kPaused, "pause");
    check(send(StreamCommand::kFlush) == StreamState::kIdle, "flush of an output ends in IDLE");
    check(f.playback.is_open() && f.device.closes == 0, "flush keeps the PCM open");
    check(send(StreamCommand::kStandby) == StreamState::kStandby, "standby");
    check(!f.playback.is_open() && f.device.closes == 1, "standby closes the PCM");
    check(w737::next_stream_state(true, StreamState::kPaused, StreamCommand::kFlush) ==
                  StreamState::kStandby, "flush of an input ends in STANDBY");
    check(w737::next_stream_state(false, StreamState::kActive, StreamCommand::kDrain) ==
                  StreamState::kIdle, "drain of an output ends in IDLE");
}

void test_peak() {
    check(w737::peak_dbfs(0) == -96 && w737::peak_dbfs(32768) == 0, "peak range");
    check(w737::peak_dbfs(58) == -55, "peak level");
    Fixture f;
    std::fill(f.data.begin(), f.data.end(), static_cast<int8_t>(0));
    f.data[2] = 0x18;
    f.data[3] = static_cast<int8_t>(0xfc);  // -1000
    f.play();
    check(f.playback.peak() == 1000, "peak uses the absolute sample value");
}

void test_errors() {
    Fixture missing;
    missing.device.open_ok = false;
    check(missing.play() == 0 && missing.play() == 0, "missing card drops audio");
    check(missing.device.opens == 1, "open is not retried immediately");
    missing.device.open_ok = true;
    missing.now += SpeakerPlayback::kMinMuteMs;
    check(missing.play() == w737::kPlaybackPeriodFrames, "open is retried later");

    Fixture io_error;
    io_error.device.writes = {200, -EIO};
    check(io_error.play() == 200, "frames before an error are counted");
    check(!io_error.playback.is_open() && io_error.device.closes == 1, "error closes the device");

    Fixture stalled;
    stalled.device.default_write = -EAGAIN;
    stalled.device.default_wait = 0;
    check(stalled.play() == 0 && !stalled.playback.is_open(), "stalled DSP is given up");

    Fixture spinning;
    spinning.device.default_write = -EAGAIN;
    check(spinning.play() == 0 && !spinning.playback.is_open(), "ready without progress is given up");

    Fixture bad_prepare;
    bad_prepare.device.writes = {-EPIPE};
    bad_prepare.device.prepare_result = -EIO;
    check(bad_prepare.play() == 0 && !bad_prepare.playback.is_open(), "failed prepare is given up");
}

void test_lifecycle() {
    Fixture f;
    check(f.playback.begin_drain() == 0 && f.playback.queued_frames() == 0, "closed stream is empty");
    f.playback.stop();
    f.playback.close();
    check(f.device.stops == 0 && f.device.closes == 0, "closed stream ignores stop and close");
    f.play();
    f.device.queued = 960;
    check(f.playback.begin_drain() == 960 && f.device.starts == 1, "drain starts a short clip");
    f.device.queued = 1 << 20;
    check(f.playback.queued_frames() == w737::kPlaybackBufferFrames, "queue is clamped");
    f.device.queued = -5;
    check(f.playback.queued_frames() == 0, "negative queue is clamped");
    f.playback.close();
    check(f.device.closes == 1, "close");
    check(f.play() == w737::kPlaybackPeriodFrames && f.device.opens == 2, "reopen after standby");
}

void test_gain_readback() {
    std::map<std::string, int> raw = {
            {"RX7 Digital Volume", 84},     {"RX8 Digital Volume", 74},
            {"RX7 Mix Digital Volume", 84}, {"RX8 Mix Digital Volume", 0},
            {"SpkrLeft PA Volume", 8},      {"SpkrRight PA Volume", 12},
    };
    const auto read = [&](const char* name, int* value) {
        const auto it = raw.find(name);
        if (it == raw.end()) return false;
        *value = it->second;
        return true;
    };
    check(w737::describe_gains(w737::kSpeakerGainControls, read) ==
                  "RX7 Digital Volume=84 (+0.0 dB), RX8 Digital Volume=74 (-10.0 dB), "
                  "RX7 Mix Digital Volume=84 (+0.0 dB), RX8 Mix Digital Volume=0 (-84.0 dB), "
                  "SpkrLeft PA Volume=8 (+12.0 dB), SpkrRight PA Volume=12 (+18.0 dB)",
          "gain readback text");
    raw.erase("SpkrLeft PA Volume");
    check(w737::describe_gains(w737::kSpeakerGainControls, read).find("SpkrLeft PA Volume=unreadable, SpkrRight") !=
                  std::string::npos, "a missing control is reported, not hidden");
}

// Loud, quiet and deep tones through the protection of the speakers
void test_protector() {
    using w737::SpeakerProtector;
    constexpr int kFrames = 48000;
    const auto tone = [](double hz, double level, int frames) {
        std::vector<int16_t> v;
        for (int i = 0; i < frames; ++i) {
            const double phase = 2.0 * 3.14159265358979 * hz * i / 48000.0;
            const auto x = static_cast<int16_t>(std::lround(level * 32767.0 * std::sin(phase)));
            v.push_back(x);
            v.push_back(static_cast<int16_t>(-x));
        }
        return v;
    };
    const auto peak = [](const std::vector<int16_t>& v, size_t from) {
        int p = 0;
        for (size_t i = from; i < v.size(); ++i) p = std::max(p, std::abs(static_cast<int>(v[i])));
        return p;
    };
    const auto level = [](double db) { return static_cast<int>(std::ceil(32767.0 * std::pow(10.0, db / 20.0))); };
    const w737::SpeakerLimits limits = w737::kSpeakerLimits;
    const int ceiling = level(limits.ceiling_db);
    check(limits.ceiling_db < 0.0 && limits.ceiling_db >= -1.5 && limits.high_pass_hz <= 70.0, "loud and full");
    check(limits.gain_db > 0.0 && limits.gain_db <= 3.0, "louder, but +6 dB was too much");
    w737::SpeakerLimits flat = limits;
    flat.gain_db = 0.0;

    SpeakerProtector p;
    for (const double gain : {0.0, limits.gain_db, 6.0}) {
        auto loud = tone(1000, 1.0, kFrames);
        p.reset({limits.ceiling_db, limits.high_pass_hz, gain});
        p.process(loud.data(), kFrames);
        check(peak(loud, 0) <= ceiling, "never above the ceiling, not even at the start");
        check(peak(loud, kFrames) >= ceiling * 97 / 100, "but close to it");
        check(p.full_scale_samples() > 0 && p.limited_ms() > 900, "counted");
        // A little deeper than the ceiling: the high-pass filter overshoots when a tone starts.
        check(p.deepest_db() < -gain - 0.9 && p.deepest_db() > -gain - 3.0, "gain reduction");
    }

    // A quiet tone gets louder by exactly the gain, and the limiter leaves it alone.
    auto soft = tone(1000, 0.25, kFrames);
    const double soft_before = peak(soft, kFrames);
    p.reset(limits);
    p.process(soft.data(), kFrames);
    check(std::abs(20.0 * std::log10(peak(soft, kFrames) / soft_before) - limits.gain_db) < 0.1, "quiet sound is louder");
    check(p.limited_ms() == 0, "without the limiter");

    // The knee: a little below the ceiling there is a little reduction already, 1 dB below it none.
    auto near = tone(1000, std::pow(10.0, (limits.ceiling_db - limits.gain_db - 0.2) / 20.0), kFrames);
    p.reset(limits);
    p.process(near.data(), kFrames);
    check(peak(near, kFrames) < level(limits.ceiling_db - 0.3), "soft knee");

    // Without gain
    auto quiet = tone(1000, 0.5, kFrames);
    const int before = peak(quiet, kFrames);
    p.reset(flat);
    p.process(quiet.data(), kFrames);
    check(std::abs(peak(quiet, kFrames) - before) <= before / 100, "quiet sound keeps its level");
    check(p.limited_ms() == 0, "and is not limited");

    auto bass = tone(150, 0.5, kFrames);
    p.reset(flat);
    p.process(bass.data(), kFrames);
    check(peak(bass, kFrames) > before * 97 / 100, "150 Hz stays");
    auto unfiltered = tone(20, 0.5, kFrames);
    p.reset({-1.0, 0.0});
    p.process(unfiltered.data(), kFrames);
    check(peak(unfiltered, kFrames) > before * 99 / 100, "the filter can be turned off");

    auto deep = tone(20, 0.5, kFrames);
    p.reset(flat);
    p.process(deep.data(), kFrames);
    check(peak(deep, kFrames) < before / 8, "20 Hz is at least 18 dB down");

    // Bursts after silence, in parts of any size, give the same as one piece.
    std::vector<int16_t> bursts;
    for (int i = 0; i < 20; ++i) {
        const auto part = tone(300 + 170 * i, i % 2 == 0 ? 1.0 : 0.02, 700 + 13 * i);
        bursts.insert(bursts.end(), part.begin(), part.end());
    }
    auto pieces = bursts;
    const int frames = static_cast<int>(bursts.size() / 2);
    p.reset({-6.0, 65.0, 6.0});
    p.process(bursts.data(), frames);
    check(peak(bursts, 0) <= level(-6.0), "bursts stay below");
    p.reset({-6.0, 65.0, 6.0});
    for (int at = 0, n = 1; at < frames; at += n, n = n % 97 + 5) {
        n = std::min(n, frames - at);
        p.process(pieces.data() + at * 2, n);
    }
    check(pieces == bursts, "independent of the size of the writes");

    // In the playback: only for the speakers, and only if somebody asks for a ceiling
    for (const double db : {0.0, -1.0}) {
        FakeDevice device;
        std::vector<std::string> log;
        const std::atomic<bool> stop{false};
        SpeakerPlayback playback(&device, [] { return int64_t{0}; }, [&](const std::string& s) { log.push_back(s); },
                                 [db] { return w737::SpeakerLimits{db, 65.0, 3.0}; });
        const auto in = tone(1000, 1.0, 9600);
        check(playback.write(reinterpret_cast<const int8_t*>(in.data()), 9600, stop) == 9600, "all frames taken");
        std::vector<int16_t> out(device.played.size() / 2);
        std::memcpy(out.data(), device.played.data(), device.played.size());
        check(db == 0.0 ? out == in : peak(out, 0) <= ceiling && peak(out, 0) > 20000, "limited on the way");
        playback.close();
        check((log.back().find("protection: gain +3.0 dB, ceiling -1.0 dBFS") != std::string::npos) == (db != 0.0), "in the log");
    }
}

void test_mixer_paths(const char* file_name) {
    std::ifstream file(file_name);
    const std::string xml((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    check(!xml.empty(), "mixer_paths_w737.xml is readable");
    std::vector<w737::MixerSetting> settings;
    std::string error;
    for (const char* path : {"speaker", "headphones", "builtin-mic", "headset-mic"}) {
        check(w737::parse_mixer_path(xml, path, &settings, &error), path);
        std::set<std::string> names;
        for (const auto& s : settings) check(names.insert(s.control).second, "duplicate control");
    }

    // The speaker route of UCM2 Book2/HiFi.conf, with the PA gain the driver really uses.
    const std::map<std::string, std::string> expected = {
            {"SLIMBUS_0_RX Audio Mixer MultiMedia1", "1"},
            {"SLIM RX0 MUX", "AIF1_PB"},
            {"SLIM RX1 MUX", "AIF1_PB"},
            {"RX INT7_1 MIX1 INP0", "RX0"},
            {"RX INT8_1 MIX1 INP0", "RX1"},
            {"RX INT7_1 INTERP", "RX INT7_1 MIX1"},
            {"RX INT8_1 INTERP", "RX INT8_1 MIX1"},
            {"RX7 Digital Volume", "84"},
            {"RX8 Digital Volume", "84"},
            {"SpkrLeft DAC Switch", "1"},
            {"SpkrRight DAC Switch", "1"},
            {"SpkrLeft COMP Switch", "1"},
            {"SpkrRight COMP Switch", "1"},
            {"SpkrLeft BOOST Switch", "1"},
            {"SpkrRight BOOST Switch", "1"},
            {"SpkrLeft PA Volume", "8"},
            {"SpkrRight PA Volume", "8"},
    };
    check(w737::parse_mixer_path(xml, "speaker", &settings, &error), "speaker path");
    std::map<std::string, std::string> actual;
    for (const auto& s : settings) actual[s.control] = s.value;
    check(actual == expected, "speaker path matches the verified route");

    const auto rejects = [&](const char* text) {
        return !w737::parse_mixer_path(text, "p", &settings, &error) && settings.empty();
    };
    check(rejects(""), "empty file");
    check(rejects("<path name=\"q\"><ctl name=\"a\" value=\"1\"/></path>"), "unknown path");
    check(rejects("<path name=\"p\"></path>"), "empty path");
    check(rejects("<path name=\"p\"><ctl name=\"a\" value=\"1\"/>"), "unclosed path");
    check(rejects("<path name=\"p\"><ctl name=\"a\"/></path>"), "missing value");
    check(rejects("<path name=\"p\"><path name=\"q\"/></path>"), "nested path");
    check(rejects("<!-- <path name=\"p\"><ctl name=\"a\" value=\"1\"/></path> -->"), "commented path");
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::fprintf(stderr, "usage: %s <mixer_paths_w737.xml>\n", argv[0]);
        return 2;
    }
    test_pcm_config();
    test_volume();
    test_buffers();
    test_underrun();
    test_underrun_loop();
    test_start_threshold();
    test_standby_sequence();
    test_peak();
    test_errors();
    test_lifecycle();
    test_gain_readback();
    test_protector();
    test_mixer_paths(argv[1]);
    if (failures != 0) return 1;
    std::printf("w737_playback_test: OK\n");
    return 0;
}
