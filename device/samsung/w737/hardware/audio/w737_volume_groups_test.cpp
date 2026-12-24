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
