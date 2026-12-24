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
    check(w737::kPlaybackStartFrames <= w737::kPlaybackBufferFrames, "playback can start");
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

    Fixture poll;
    poll.device.writes = {-EAGAIN};
    poll.device.waits = {-EPIPE};
    check(poll.play() == w737::kPlaybackPeriodFrames && poll.device.prepares == 1,
          "underrun reported by poll recovers");

    Fixture forever;
    forever.device.default_write = -EPIPE;
    check(forever.play() == 0 && !forever.playback.is_open(), "endless underruns give up");
}

void test_errors() {
    Fixture missing;
    missing.device.open_ok = false;
    check(missing.play() == 0 && missing.play() == 0, "missing card drops audio");
    check(missing.device.opens == 1, "open is not retried immediately");
    missing.device.open_ok = true;
    missing.now += SpeakerPlayback::kRetryMs;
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
    test_errors();
    test_lifecycle();
    test_mixer_paths(argv[1]);
    if (failures != 0) return 1;
    std::printf("w737_playback_test: OK\n");
    return 0;
}
