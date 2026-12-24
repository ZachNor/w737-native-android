// SPDX-License-Identifier: Apache-2.0
// Volume groups returned by IConfig.getEngineConfig() on SM-W737PZ.
//
// The AIDL audio policy path never reads audio_policy_volumes.xml, so a group missing here ends up
// with a 0..0 index range, which crashes Settings > Sound & vibration. Curves are the AOSP defaults
// (services/audiopolicy/config, lineage-23.2); index ranges match AudioService's defaults, with
// music at ro.config.media_vol_steps. Only music on the speaker has its own curve. Group names must match the stream names used by the policy
// engine's default product strategies.
//
// Plain C++17 without AIDL types, so w737_volume_groups_test.cpp can check it on the build host.
#pragma once

#include <cstddef>
#include <string_view>

namespace w737 {

struct VolumePoint {
    int index;  // 0..100
    int attenuation_mb;
};

struct VolumeCurveRef {
    const VolumePoint* points;
    size_t count;
};

// Same order as AudioHalVolumeCurve::DeviceCategory.
enum DeviceCategoryIndex { kHeadset, kSpeaker, kEarpiece, kExtMedia, kHearingAid, kDeviceCategoryCount };

struct VolumeGroupDef {
    std::string_view name;
    int min_index;
    int max_index;
    VolumeCurveRef curves[kDeviceCategoryCount];
};

template <size_t N>
constexpr VolumeCurveRef curve(const VolumePoint (&points)[N]) {
    return {points, N};
}

inline constexpr VolumePoint kVoiceCallHeadsetCurve[] = {{0, -4200}, {33, -2800}, {66, -1400}, {100, 0}};
inline constexpr VolumePoint kVoiceCallSpeakerCurve[] = {{0, -2400}, {33, -1600}, {66, -800}, {100, 0}};
inline constexpr VolumePoint kMediaCurve[] = {{1, -5800}, {20, -4000}, {60, -1700}, {100, 0}};
// The AOSP media curve is inaudible on these speakers below about 40 %, so this one is raised by
// up to 15 dB at the bottom. Full volume stays at 0 dB.
inline constexpr VolumePoint kMusicSpeakerCurve[] = {{1, -4200}, {25, -2400}, {50, -1450}, {75, -650}, {100, 0}};
inline constexpr VolumePoint kNonMutableHearingAidCurve[] = {{0, -12700}, {20, -8000}, {60, -4000}, {100, 0}};
inline constexpr VolumePoint kSystemHeadsetCurve[] = {{1, -3000}, {33, -2600}, {66, -2200}, {100, -1800}};
inline constexpr VolumePoint kSystemCurve[] = {{1, -2400}, {33, -1800}, {66, -1200}, {100, -600}};
inline constexpr VolumePoint kExtMediaCurve[] = {{1, -5800}, {20, -4000}, {60, -2100}, {100, -1000}};
inline constexpr VolumePoint kHearingAidCurve[] = {{1, -12700}, {20, -8000}, {60, -4000}, {100, 0}};
inline constexpr VolumePoint kHeadsetCurve[] = {{1, -4950}, {33, -3350}, {66, -1700}, {100, 0}};
inline constexpr VolumePoint kRingSpeakerCurve[] = {{1, -2970}, {33, -2010}, {66, -1020}, {100, 0}};
inline constexpr VolumePoint kNonMutableHeadsetCurve[] = {{0, -4950}, {33, -3350}, {66, -1700}, {100, 0}};
inline constexpr VolumePoint kAlarmSpeakerCurve[] = {{0, -2970}, {33, -2010}, {66, -1020}, {100, 0}};
inline constexpr VolumePoint kNonMutableExtCurve[] = {{0, -5800}, {20, -4000}, {60, -2100}, {100, -1000}};
inline constexpr VolumePoint kSilentCurve[] = {{0, -9600}, {100, -9600}};
inline constexpr VolumePoint kFullScaleCurve[] = {{0, 0}, {100, 0}};
inline constexpr VolumePoint kNonMutableCurve[] = {{0, -5800}, {20, -4000}, {60, -1700}, {100, 0}};

// Curves per group: headset, speaker, earpiece, external media, hearing aid.
inline constexpr VolumeGroupDef kVolumeGroups[] = {
        {"AUDIO_STREAM_VOICE_CALL", 1, 5,
         {curve(kVoiceCallHeadsetCurve), curve(kVoiceCallSpeakerCurve), curve(kVoiceCallSpeakerCurve), curve(kMediaCurve), curve(kNonMutableHearingAidCurve)}},
        {"AUDIO_STREAM_SYSTEM", 0, 7,
         {curve(kSystemHeadsetCurve), curve(kSystemCurve), curve(kSystemCurve), curve(kExtMediaCurve), curve(kHearingAidCurve)}},
        {"AUDIO_STREAM_RING", 0, 7,
         {curve(kHeadsetCurve), curve(kRingSpeakerCurve), curve(kHeadsetCurve), curve(kExtMediaCurve), curve(kHearingAidCurve)}},
        {"AUDIO_STREAM_MUSIC", 0, 25,
         {curve(kMediaCurve), curve(kMusicSpeakerCurve), curve(kMediaCurve), curve(kMediaCurve), curve(kHearingAidCurve)}},
        {"AUDIO_STREAM_ALARM", 1, 7,
         {curve(kNonMutableHeadsetCurve), curve(kAlarmSpeakerCurve), curve(kNonMutableHeadsetCurve), curve(kNonMutableExtCurve), curve(kNonMutableHearingAidCurve)}},
        {"AUDIO_STREAM_NOTIFICATION", 0, 7,
         {curve(kHeadsetCurve), curve(kRingSpeakerCurve), curve(kHeadsetCurve), curve(kExtMediaCurve), curve(kHeadsetCurve)}},
        {"AUDIO_STREAM_BLUETOOTH_SCO", 0, 15,
         {curve(kVoiceCallHeadsetCurve), curve(kVoiceCallSpeakerCurve), curve(kVoiceCallHeadsetCurve), curve(kMediaCurve), curve(kHearingAidCurve)}},
        {"AUDIO_STREAM_ENFORCED_AUDIBLE", 0, 7,
         {curve(kSystemHeadsetCurve), curve(kSystemCurve), curve(kSystemCurve), curve(kExtMediaCurve), curve(kHearingAidCurve)}},
        {"AUDIO_STREAM_DTMF", 0, 15,
         {curve(kSystemHeadsetCurve), curve(kSystemCurve), curve(kSystemCurve), curve(kExtMediaCurve), curve(kHearingAidCurve)}},
        {"AUDIO_STREAM_TTS", 0, 15,
         {curve(kSilentCurve), curve(kFullScaleCurve), curve(kSilentCurve), curve(kSilentCurve), curve(kSilentCurve)}},
        {"AUDIO_STREAM_ACCESSIBILITY", 1, 15,
         {curve(kNonMutableCurve), curve(kNonMutableCurve), curve(kNonMutableCurve), curve(kNonMutableCurve), curve(kNonMutableHearingAidCurve)}},
        {"AUDIO_STREAM_ASSISTANT", 0, 15,
         {curve(kMediaCurve), curve(kMediaCurve), curve(kMediaCurve), curve(kMediaCurve), curve(kHearingAidCurve)}},
        {"AUDIO_STREAM_CALL_ASSISTANT", 0, 1,
         {curve(kFullScaleCurve), curve(kFullScaleCurve), curve(kFullScaleCurve), curve(kFullScaleCurve), curve(kFullScaleCurve)}},
        {"AUDIO_STREAM_REROUTING", 0, 1,
         {curve(kFullScaleCurve), curve(kFullScaleCurve), curve(kFullScaleCurve), curve(kFullScaleCurve), curve(kFullScaleCurve)}},
        {"AUDIO_STREAM_PATCH", 0, 1,
         {curve(kFullScaleCurve), curve(kFullScaleCurve), curve(kFullScaleCurve), curve(kFullScaleCurve), curve(kFullScaleCurve)}},
};
inline constexpr size_t kVolumeGroupCount = sizeof(kVolumeGroups) / sizeof(kVolumeGroups[0]);

// Returns nullptr if the table is valid, otherwise a description of the first problem.
constexpr const char* find_volume_group_error(const VolumeGroupDef* groups, size_t count) {
    if (count == 0) return "no volume groups";
    for (size_t g = 0; g < count; ++g) {
        const VolumeGroupDef& group = groups[g];
        if (group.name.empty()) return "group without a name";
        // The policy engine aborts audioserver on duplicate names.
        for (size_t o = 0; o < g; ++o) {
            if (groups[o].name == group.name) return "duplicate group name";
        }
        if (group.min_index < 0) return "negative min index";
        if (group.max_index <= group.min_index) return "max index is not above min index";
        for (const VolumeCurveRef& c : group.curves) {
            if (c.points == nullptr || c.count < 2) return "curve with fewer than two points";
            if (c.points[0].index < 0 || c.points[c.count - 1].index != 100) {
                return "curve does not span up to index 100";
            }
            for (size_t p = 0; p < c.count; ++p) {
                if (c.points[p].attenuation_mb > 0) return "curve amplifies";
                if (p == 0) continue;
                if (c.points[p].index <= c.points[p - 1].index) return "curve indexes not increasing";
                if (c.points[p].attenuation_mb < c.points[p - 1].attenuation_mb) {
                    return "curve gets quieter as the index rises";
                }
            }
        }
    }
    return nullptr;
}

static_assert(find_volume_group_error(kVolumeGroups, kVolumeGroupCount) == nullptr,
              "invalid W737 volume group table");

}  // namespace w737
