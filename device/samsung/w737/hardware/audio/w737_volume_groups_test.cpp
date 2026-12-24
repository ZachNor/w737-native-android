// SPDX-License-Identifier: Apache-2.0
// Host self-test for w737_volume_groups.h (run by tools/phase2a/build-vendor-img.sh).

#include "w737_volume_groups.h"

#include <cstdio>

namespace {

int failures = 0;

void check(bool ok, const char* what) {
    if (!ok) {
        std::fprintf(stderr, "w737_volume_groups_test: FAIL: %s\n", what);
        ++failures;
    }
}

const w737::VolumeGroupDef* find_group(std::string_view name) {
    for (const auto& group : w737::kVolumeGroups) {
        if (group.name == name) return &group;
    }
    return nullptr;
}

// Same interpolation as VolumeCurve::volIndexToDb() in the audio policy engine, for min index 0.
double attenuation_db(const w737::VolumeCurveRef& c, int index, int max_index) {
    const int steps = 1 + c.points[c.count - 1].index - c.points[0].index;
    const int position = steps * index / max_index;
    for (size_t i = 1; i < c.count; ++i) {
        const auto& a = c.points[i - 1];
        const auto& b = c.points[i];
        if (position <= b.index) {
            return (a.attenuation_mb + static_cast<double>(b.attenuation_mb - a.attenuation_mb) *
                                               (position - a.index) / (b.index - a.index)) / 100.0;
        }
    }
    return c.points[c.count - 1].attenuation_mb / 100.0;
}

void test_music_speaker_curve() {
    const auto* music = find_group("AUDIO_STREAM_MUSIC");
    if (music == nullptr) return;  // already reported
    check(music->min_index == 0 && music->max_index == 25, "music has 25 steps");
    const auto& speaker = music->curves[w737::kSpeaker];
    const auto db = [&](int index) { return attenuation_db(speaker, index, music->max_index); };
    check(db(25) == 0.0, "music reaches 0 dB at full volume");
    check(db(1) >= -42.0 && db(1) <= -38.0, "lowest step is quiet but audible");
    check(db(6) >= -25.5 && db(6) <= -23.0, "about 25 %");
    check(db(12) >= -16.0 && db(12) <= -14.0, "about 50 %");
    check(db(19) >= -7.0 && db(19) <= -5.5, "about 75 %");
    const w737::VolumeCurveRef aosp = w737::curve(w737::kMediaCurve);
    for (int i = 1; i <= music->max_index; ++i) {
        if (i > 1) check(db(i) > db(i - 1) && db(i) - db(i - 1) <= 3.5, "music steps rise smoothly");
        check(db(i) >= attenuation_db(aosp, i, music->max_index), "never quieter than AOSP");
    }
    check(music->curves[w737::kHeadset].points == w737::kMediaCurve, "headset keeps the AOSP curve");
}

bool rejects(const w737::VolumeGroupDef* groups, size_t count) {
    return w737::find_volume_group_error(groups, count) != nullptr;
}

}  // namespace

int main() {
    // Every group referenced by the policy engine's default strategies (EngineDefaultConfig.h).
    constexpr const char* kRequired[] = {
            "AUDIO_STREAM_VOICE_CALL",    "AUDIO_STREAM_SYSTEM",
            "AUDIO_STREAM_RING",          "AUDIO_STREAM_MUSIC",
            "AUDIO_STREAM_ALARM",         "AUDIO_STREAM_NOTIFICATION",
            "AUDIO_STREAM_BLUETOOTH_SCO", "AUDIO_STREAM_ENFORCED_AUDIBLE",
            "AUDIO_STREAM_DTMF",          "AUDIO_STREAM_TTS",
            "AUDIO_STREAM_ACCESSIBILITY", "AUDIO_STREAM_ASSISTANT",
            "AUDIO_STREAM_CALL_ASSISTANT", "AUDIO_STREAM_REROUTING",
            "AUDIO_STREAM_PATCH",
    };
    for (const char* name : kRequired) {
        const auto* group = find_group(name);
        check(group != nullptr, name);
        check(group != nullptr && group->max_index > group->min_index, "max > min");
    }
    check(w737::kVolumeGroupCount == sizeof(kRequired) / sizeof(kRequired[0]), "group count");
    check(w737::find_volume_group_error(w737::kVolumeGroups, w737::kVolumeGroupCount) == nullptr,
          "shipped table is valid");

    test_music_speaker_curve();

    // The validator must reject the state that crashed Settings, and malformed tables.
    const w737::VolumeGroupDef good = w737::kVolumeGroups[0];
    check(!rejects(&good, 1), "single good group accepted");
    check(rejects(&good, 0), "empty table rejected");
    w737::VolumeGroupDef bad = good;
    bad.min_index = bad.max_index = 0;
    check(rejects(&bad, 1), "0..0 range rejected");
    bad = good;
    bad.curves[w737::kSpeaker] = {nullptr, 0};
    check(rejects(&bad, 1), "missing speaker curve rejected");
    const w737::VolumeGroupDef twice[] = {good, good};
    check(rejects(twice, 2), "duplicate name rejected");

    if (failures != 0) return 1;
    std::printf("w737_volume_groups_test: OK (%zu groups)\n", w737::kVolumeGroupCount);
    return 0;
}
