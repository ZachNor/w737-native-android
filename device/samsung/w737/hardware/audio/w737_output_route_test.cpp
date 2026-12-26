// SPDX-License-Identifier: Apache-2.0
// Host self-test for w737_output_route.h with the shipped mixer paths, run by
// tools/phase2a/build-vendor-img.sh. Usage: w737_output_route_test <mixer_paths_w737.xml>

#include "w737_output_route.h"
#include "w737_playback.h"
#include "w737_volume_groups.h"

#include <cstdio>
#include <fstream>
#include <iterator>
#include <map>
#include <set>

namespace {

using w737::OutputRoute;

int failures = 0;

void check(bool ok, const char* what) {
    if (!ok) {
        std::fprintf(stderr, "w737_output_route_test: FAIL: %s\n", what);
        ++failures;
    }
}

const char* const kSpeakerSwitches[] = {
        "SpkrLeft DAC Switch",  "SpkrRight DAC Switch",  "SpkrLeft BOOST Switch",
        "SpkrRight BOOST Switch", "SpkrLeft COMP Switch", "SpkrRight COMP Switch"};

// Keeps values as text and checks after every write that the two outputs are never on together.
class FakeMixer final : public w737::MixerAccess {
public:
    std::map<std::string, std::string> state;
    std::set<std::string> missing, broken, stuck;  // stuck: accepts the write, keeps the old value
    bool pcm_open = false;
    int writes = 0;
    bool overlap = false, written_while_open = false;

    bool exists(const std::string& control) override { return missing.count(control) == 0; }
    bool resolve(const w737::MixerSetting& setting, int* value) override {
        if (!exists(setting.control)) return false;
        *value = id(setting.value);
        return true;
    }
    bool set(const std::string& control, int value) override {
        ++writes;
        written_while_open |= pcm_open;
        if (!exists(control) || broken.count(control)) return false;
        if (!stuck.count(control)) state[control] = names_[value];
        overlap |= speaker_on() && headphones_on();
        return true;
    }
    bool get(const std::string& control, int* value) override {
        const auto it = state.find(control);
        if (it == state.end()) return false;
        *value = id(it->second);
        return true;
    }

    bool fed(const char* control) {
        const auto it = state.find(control);
        return it != state.end() && it->second != "ZERO";
    }
    bool is(const char* control, const char* value) {
        const auto it = state.find(control);
        return it != state.end() && it->second == value;
    }
    bool speaker_on() { return fed("RX INT7_1 MIX1 INP0") || fed("RX INT8_1 MIX1 INP0"); }
    bool headphones_on() { return fed("RX INT1_1 MIX1 INP0") || fed("RX INT2_1 MIX1 INP0"); }

private:
    int id(const std::string& text) {
        const auto [it, added] = ids_.emplace(text, static_cast<int>(names_.size()));
        if (added) names_.push_back(text);
        return it->second;
    }
    std::map<std::string, int> ids_;
    std::vector<std::string> names_;
};

void test_choice() {
    check(w737::choose_output(true, false) == OutputRoute::kSpeaker, "speaker patch");
    check(w737::choose_output(false, true) == OutputRoute::kHeadphones, "wired patch");
    check(w737::choose_output(true, true) == OutputRoute::kSpeaker, "both: speaker only");
    check(!w737::choose_output(false, false), "microphone patch leaves the output alone");
}

void test_switching(const std::string& xml) {
    FakeMixer mixer;
    w737::RouteSwitcher routes;
    std::string error;
    check(routes.select(OutputRoute::kSpeaker, mixer, xml, &error), "speaker");
    check(mixer.speaker_on() && !mixer.headphones_on(), "only the speaker is on");
    const int writes = mixer.writes;
    check(routes.select(OutputRoute::kSpeaker, mixer, xml, &error) && mixer.writes == writes,
          "same output writes nothing");

    check(routes.select(OutputRoute::kHeadphones, mixer, xml, &error), "to headphones");
    check(!mixer.speaker_on() && mixer.headphones_on(), "only the headphones are on");
    for (const char* name : kSpeakerSwitches) check(mixer.is(name, "0"), name);
    check(mixer.is("RX1 Digital Volume", "74") && mixer.is("RX2 Digital Volume", "74"), "-10 dB");

    check(routes.select(OutputRoute::kSpeaker, mixer, xml, &error), "back to the speaker");
    check(mixer.speaker_on() && !mixer.headphones_on(), "only the speaker is on again");
    for (const char* name : kSpeakerSwitches) check(mixer.is(name, "1"), name);
    check(mixer.is("Headphone Jack Switch", "0"), "headphone pin is off");
    check(!mixer.overlap, "never both on");
    check(!routes.select(OutputRoute::kNone, mixer, xml, &error), "no output is an error");
}

void test_fail_closed(const std::string& xml) {
    for (const bool stuck : {false, true}) {
        FakeMixer mixer;
        w737::RouteSwitcher routes;
        std::string error;
        routes.select(OutputRoute::kSpeaker, mixer, xml, &error);
        auto& faults = stuck ? mixer.stuck : mixer.broken;
        faults.insert("RX INT7_1 MIX1 INP0");
        check(!routes.select(OutputRoute::kHeadphones, mixer, xml, &error), "old output stays on: fail");
        check(!mixer.headphones_on(), "headphones stay off");
        check(routes.active() == OutputRoute::kNone, "no active output");
        check(error.find("RX INT7_1 MIX1 INP0") != std::string::npos, "error names the control");
        check(mixer.is("SpkrLeft DAC Switch", "0") && mixer.is("RX INT8_1 MIX1 INP0", "ZERO"),
              "the rest of the speaker is off");
        faults.clear();
        check(routes.select(OutputRoute::kHeadphones, mixer, xml, &error), "works once it recovers");
        check(!mixer.overlap, "never both on");
    }
    // A new output that fails half way is turned off again.
    FakeMixer mixer;
    w737::RouteSwitcher routes;
    std::string error;
    routes.select(OutputRoute::kSpeaker, mixer, xml, &error);
    mixer.broken = {"RX2 Digital Volume"};
    check(!routes.select(OutputRoute::kHeadphones, mixer, xml, &error), "write error fails");
    check(!mixer.headphones_on() && !mixer.speaker_on(), "silent after a write error");
    // Without the headphone controls the speaker still works.
    FakeMixer no_jack;
    no_jack.missing = {"Headphone Jack Switch", "COMP1 Switch"};
    w737::RouteSwitcher other;
    check(other.select(OutputRoute::kSpeaker, no_jack, xml, &error), "speaker without headphone controls");
    check(!other.select(OutputRoute::kHeadphones, no_jack, xml, &error), "headphones need all controls");
}

// The real playback logic with a device that routes like TinyAlsaSpeaker.
class FakeDevice final : public w737::PcmDevice {
public:
    FakeDevice(FakeMixer* mixer, const std::string& xml) : mixer_(mixer), xml_(xml) {}
    OutputRoute selected = OutputRoute::kSpeaker;
    int opens = 0, handles = 0, max_handles = 0, frames = 0;

    bool open(std::string* error) override {
        route_ = selected;
        if (!routes_.select(route_, *mixer_, xml_, error)) return false;
        ++opens;
        max_handles = std::max(max_handles, ++handles);
        return mixer_->pcm_open = true;
    }
    int write(const void*, int count) override {
        check(routes_.active() == selected, "audio goes to the selected output");
        frames += count;
        return count;
    }
    int wait(int) override { return 1; }
    int prepare() override { return 0; }
    void start() override {}
    int queued_frames() override { return 0; }
    void stop() override {}
    void close() override {
        if (handles > 0) --handles;
        mixer_->pcm_open = false;
    }
    const char* name() override { return w737::route_name(route_); }
    bool take_route_change() override { return std::exchange(route_, selected) != route_; }

private:
    FakeMixer* mixer_;
    const std::string& xml_;
    w737::RouteSwitcher routes_;
    OutputRoute route_ = OutputRoute::kSpeaker;
};

void test_switch_while_playing(const std::string& xml) {
    FakeMixer mixer;
    FakeDevice device(&mixer, xml);
    int64_t now = 1000;
    std::atomic<bool> stop{false};
    std::string log;
    const std::vector<int8_t> data(w737::kPlaybackPeriodFrames * w737::kPlaybackFrameBytes, 1);
    w737::SpeakerPlayback playback(&device, [&] { return now; },
                                   [&](const std::string& line) { log += line + "\n"; });
    const auto play = [&] { return playback.write(data.data(), w737::kPlaybackPeriodFrames, stop); };
    for (int i = 0; i < 20; ++i) {
        device.selected = i % 2 ? OutputRoute::kHeadphones : OutputRoute::kSpeaker;
        check(play() == w737::kPlaybackPeriodFrames && play() == w737::kPlaybackPeriodFrames, "plays on");
    }
    check(device.opens == 20, "one open per change");
    check(device.max_handles == 1 && device.handles == 1, "one handle at a time");
    check(!mixer.written_while_open, "mixer changes only while the PCM is closed");
    check(!mixer.overlap, "never both on");
    check(log.find("headphones PCM open") != std::string::npos, "log names the output");

    // The headphones are on. If they do not turn off, nothing plays.
    const int frames = device.frames;
    mixer.stuck = {"RX INT1_1 MIX1 INP0"};
    device.selected = OutputRoute::kSpeaker;
    play();
    check(device.frames == frames && device.handles == 0 && !mixer.speaker_on(), "silent, PCM closed");
    // Choosing the headphones again works at once, without waiting for the retry time.
    mixer.stuck.clear();
    device.selected = OutputRoute::kHeadphones;
    play();
    check(device.frames > frames && device.handles == 1, "plays on the other output at once");
    playback.close();
    check(device.handles == 0, "no handle left");
}

void test_connected_ports() {
    w737::ConnectedPorts ports;
    ports.add_template(5);
    ports.add_template(6);
    check(!ports.can_connect(1) && !ports.connect(1, 9), "the speaker is not a template");
    check(!ports.disconnect(6) && !ports.disconnect(0), "nothing connected yet");
    check(ports.connect(6, 20) && ports.is_connected(20), "headset connected");
    check(!ports.connect(6, 21), "one device per jack template");
    check(!ports.is_connected(6) && !ports.is_connected(0), "a template is not a connected port");
    check(ports.disconnect(20) && !ports.is_connected(20) && !ports.disconnect(20), "disconnect once");
    check(ports.connect(6, 22), "connect again");
    ports.add_shared_template(7);
    check(ports.connect(7, 30) && ports.connect(7, 31) && ports.can_connect(7), "several devices of a shared template");
    check(ports.is_connected(30) && ports.is_connected(31) && !ports.is_connected(7), "both are connected");
    check(ports.disconnect(30) && !ports.disconnect(30) && ports.is_connected(31) && ports.is_connected(22),
          "one of them leaves, the others stay");
}

void test_volume_curves() {
    int groups = 0;
    for (size_t i = 0; i < w737::kVolumeGroupCount; ++i) {
        const auto& group = w737::kVolumeGroups[i];
        check(group.curves[w737::kHeadset].points != w737::kMusicSpeakerCurve,
              "headset never uses the raised speaker curve");
        if (std::string(group.name) != "AUDIO_STREAM_MUSIC") continue;
        ++groups;
        check(group.curves[w737::kHeadset].points == w737::kMediaCurve, "headset music: AOSP curve");
        check(group.curves[w737::kSpeaker].points == w737::kMusicSpeakerCurve, "speaker music: own curve");
    }
    check(groups == 1, "music group found");
}

void test_gain_log() {
    const auto read = [](const char* name, int* raw) {
        *raw = std::string(name).find("Digital") != std::string::npos ? 74 : 20;
        return true;
    };
    const std::string text = w737::describe_gains(w737::kHeadphoneGainControls, read);
    check(text.find("RX1 Digital Volume=74 (-10.0 dB)") == 0, "digital gain in dB");
    check(text.find("HPHL Volume=20,") != std::string::npos, "amplifier gain without a dB value");
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    std::ifstream file(argv[1]);
    const std::string xml((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    test_choice();
    test_switching(xml);
    test_fail_closed(xml);
    test_switch_while_playing(xml);
    test_connected_ports();
    test_volume_curves();
    test_gain_log();
    if (failures != 0) return 1;
    std::printf("w737_output_route_test: OK\n");
    return 0;
}
