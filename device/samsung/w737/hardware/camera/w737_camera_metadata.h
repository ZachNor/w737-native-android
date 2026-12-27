// SPDX-License-Identifier: Apache-2.0
// What Android is told about the two cameras of the SM-W737PZ, as camera_metadata packets.
#pragma once

#include <system/camera_metadata.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <memory>
#include <vector>

namespace w737::camera {

struct CameraInfo {
    const char* sensor;  // start of the name of the V4L2 subdevice
    bool front;
    int full_w, full_h;    // sensor mode for still pictures, also the active array
    int small_w, small_h;  // sensor mode with half the lines, for everything else
    bool small_is_cut;     // that mode is only the middle of the sensor: stay in the full one and halve the picture
    float focal_mm, aperture;
    float physical_w_mm, physical_h_mm;
};

// 1.12 um pixels. Focal length and aperture are typical values for modules of this size, not measured.
inline constexpr CameraInfo kCameras[2] = {
        {"s5k4h5yc", false, 3264, 2448, 1632, 1224, true, 3.0f, 2.2f, 3.656f, 2.742f},
        {"s5k5e3yx", true, 2576, 1932, 1288, 966, false, 2.2f, 2.4f, 2.885f, 2.164f},
};

inline constexpr float kNearestDioptres = 10.0f;
inline constexpr int64_t kFrameNs = 33333333;
inline constexpr int64_t kSlowFrameNs = 200000000;
inline constexpr int64_t kStillStallNs = 1000000000;
inline constexpr int32_t kPixelBlob = 0x21;
inline constexpr int32_t kPixelYuv420 = 0x23;
inline constexpr int32_t kPixelImplementationDefined = 0x22;

struct PictureSize {
    int w, h;
};

// Largest first. Sizes up to 1920 wide come from the small sensor mode or from halved pictures.
inline std::vector<PictureSize> picture_sizes(const CameraInfo& info) {
    // The whole picture, and its full width in 16:9 for photos of an application that is set to that shape
    std::vector<PictureSize> out{{info.full_w, info.full_h}, {info.full_w, info.full_w * 9 / 16 & ~1}};
    for (const PictureSize s : {PictureSize{1920, 1080}, PictureSize{1600, 1200}, PictureSize{1280, 960},
                                PictureSize{1280, 720}, PictureSize{1024, 768}, PictureSize{800, 600},
                                PictureSize{640, 480}, PictureSize{640, 360}, PictureSize{352, 288},
                                PictureSize{320, 240}, PictureSize{176, 144}}) {
        out.push_back(s);
    }
    return out;
}

// Does this output need every pixel of the sensor?
inline bool needs_full_mode(const CameraInfo& info, int w, int h, bool still) {
    return still ? (w > info.small_w || h > info.small_h) : w > 1920;
}

inline int32_t jpeg_max_size(const CameraInfo& info) {
    return info.full_w * info.full_h;
}

// A camera_metadata packet that grows by itself.
class Metadata {
public:
    Metadata() : raw_(allocate_camera_metadata(kEntries, kBytes)) {}

    // Takes a packet from another process; an invalid one gives an empty packet.
    explicit Metadata(const std::vector<uint8_t>& bytes) : Metadata() {
        if (bytes.empty()) return;
        std::vector<uint64_t> aligned((bytes.size() + 7) / 8);
        std::memcpy(aligned.data(), bytes.data(), bytes.size());
        const auto* in = reinterpret_cast<const camera_metadata_t*>(aligned.data());
        const size_t size = bytes.size();
        if (validate_camera_metadata_structure(in, &size) != 0) return;
        Raw bigger(allocate_camera_metadata(get_camera_metadata_entry_count(in) + kEntries,
                                            get_camera_metadata_data_count(in) + kBytes));
        if (bigger && append_camera_metadata(bigger.get(), in) == 0) raw_ = std::move(bigger);
    }

    template <typename T>
    bool set(uint32_t tag, const T* data, size_t count) {
        if (!raw_ || get_camera_metadata_tag_type(tag) < 0) return false;
        if (camera_metadata_type_size[get_camera_metadata_tag_type(tag)] != sizeof(T)) return false;
        camera_metadata_entry_t entry{};
        const bool found = find_camera_metadata_entry(raw_.get(), tag, &entry) == 0;
        const auto write = [&](camera_metadata_t* to) {
            return found ? update_camera_metadata_entry(to, entry.index, data, count, nullptr) == 0
                         : add_camera_metadata_entry(to, tag, data, count) == 0;
        };
        if (write(raw_.get())) return true;
        Raw bigger(allocate_camera_metadata(get_camera_metadata_entry_capacity(raw_.get()) * 2,
                                            get_camera_metadata_data_capacity(raw_.get()) * 2 + count * sizeof(T) * 2));
        if (!bigger || append_camera_metadata(bigger.get(), raw_.get()) != 0) return false;
        raw_ = std::move(bigger);
        return write(raw_.get());
    }

    template <typename T>
    bool set(uint32_t tag, std::initializer_list<T> values) {
        return set(tag, values.begin(), values.size());
    }
    template <typename T>
    bool set(uint32_t tag, const std::vector<T>& values) {
        return set(tag, values.data(), values.size());
    }

    bool find(uint32_t tag, camera_metadata_ro_entry_t* entry) const {
        return raw_ && find_camera_metadata_ro_entry(raw_.get(), tag, entry) == 0 && entry->count > 0;
    }
    int32_t i32(uint32_t tag, int32_t fallback) const {
        camera_metadata_ro_entry_t entry{};
        return find(tag, &entry) && entry.type == TYPE_INT32 ? entry.data.i32[0] : fallback;
    }
    uint8_t u8(uint32_t tag, uint8_t fallback) const {
        camera_metadata_ro_entry_t entry{};
        return find(tag, &entry) && entry.type == TYPE_BYTE ? entry.data.u8[0] : fallback;
    }

    size_t entries() const { return raw_ ? get_camera_metadata_entry_count(raw_.get()) : 0; }

    std::vector<int32_t> tags() const {
        std::vector<int32_t> out;
        for (size_t i = 0; i < entries(); ++i) {
            camera_metadata_ro_entry_t entry{};
            if (get_camera_metadata_ro_entry(raw_.get(), i, &entry) == 0) out.push_back(static_cast<int32_t>(entry.tag));
        }
        return out;
    }

    std::vector<uint8_t> bytes() const {
        if (!raw_) return {};
        sort_camera_metadata(raw_.get());
        std::vector<uint8_t> out(get_camera_metadata_compact_size(raw_.get()));
        if (copy_camera_metadata(out.data(), out.size(), raw_.get()) == nullptr) return {};
        return out;
    }

private:
    static constexpr size_t kEntries = 128;
    static constexpr size_t kBytes = 8192;
    struct Free {
        void operator()(camera_metadata_t* m) const { free_camera_metadata(m); }
    };
    using Raw = std::unique_ptr<camera_metadata_t, Free>;
    Raw raw_;
};

inline Metadata default_request(const CameraInfo& info, int32_t template_id) {
    // RequestTemplate: 1 preview, 2 still, 3 record, 4 snapshot while recording; the intents have the same numbers
    const bool video = template_id == 3 || template_id == 4;
    Metadata m;
    m.set<uint8_t>(ANDROID_CONTROL_CAPTURE_INTENT, {static_cast<uint8_t>(template_id)});
    m.set<uint8_t>(ANDROID_CONTROL_MODE, {ANDROID_CONTROL_MODE_AUTO});
    m.set<uint8_t>(ANDROID_CONTROL_AE_MODE, {ANDROID_CONTROL_AE_MODE_ON});
    m.set<uint8_t>(ANDROID_CONTROL_AE_LOCK, {ANDROID_CONTROL_AE_LOCK_OFF});
    m.set<uint8_t>(ANDROID_CONTROL_AE_ANTIBANDING_MODE, {ANDROID_CONTROL_AE_ANTIBANDING_MODE_AUTO});
    m.set<uint8_t>(ANDROID_CONTROL_AE_PRECAPTURE_TRIGGER, {ANDROID_CONTROL_AE_PRECAPTURE_TRIGGER_IDLE});
    m.set<int32_t>(ANDROID_CONTROL_AE_EXPOSURE_COMPENSATION, {0});
    m.set<int32_t>(ANDROID_CONTROL_AE_TARGET_FPS_RANGE, {video ? 30 : 15, 30});
    const uint8_t continuous = video ? ANDROID_CONTROL_AF_MODE_CONTINUOUS_VIDEO : ANDROID_CONTROL_AF_MODE_CONTINUOUS_PICTURE;
    m.set<uint8_t>(ANDROID_CONTROL_AF_MODE, {info.front ? static_cast<uint8_t>(ANDROID_CONTROL_AF_MODE_OFF) : continuous});
    if (!info.front) m.set<int32_t>(ANDROID_CONTROL_AF_REGIONS, {0, 0, 0, 0, 0});
    m.set<uint8_t>(ANDROID_CONTROL_AF_TRIGGER, {ANDROID_CONTROL_AF_TRIGGER_IDLE});
    m.set<uint8_t>(ANDROID_CONTROL_AWB_MODE, {ANDROID_CONTROL_AWB_MODE_AUTO});
    m.set<uint8_t>(ANDROID_CONTROL_AWB_LOCK, {ANDROID_CONTROL_AWB_LOCK_OFF});
    m.set<uint8_t>(ANDROID_CONTROL_EFFECT_MODE, {ANDROID_CONTROL_EFFECT_MODE_OFF});
    m.set<uint8_t>(ANDROID_CONTROL_SCENE_MODE, {ANDROID_CONTROL_SCENE_MODE_DISABLED});
    m.set<uint8_t>(ANDROID_CONTROL_VIDEO_STABILIZATION_MODE, {ANDROID_CONTROL_VIDEO_STABILIZATION_MODE_OFF});
    m.set<uint8_t>(ANDROID_COLOR_CORRECTION_ABERRATION_MODE, {ANDROID_COLOR_CORRECTION_ABERRATION_MODE_OFF});
    m.set<uint8_t>(ANDROID_FLASH_MODE, {ANDROID_FLASH_MODE_OFF});
    m.set<uint8_t>(ANDROID_NOISE_REDUCTION_MODE, {ANDROID_NOISE_REDUCTION_MODE_OFF});
    m.set<uint8_t>(ANDROID_LENS_OPTICAL_STABILIZATION_MODE, {ANDROID_LENS_OPTICAL_STABILIZATION_MODE_OFF});
    m.set<float>(ANDROID_LENS_APERTURE, {info.aperture});
    m.set<float>(ANDROID_LENS_FOCAL_LENGTH, {info.focal_mm});
    m.set<float>(ANDROID_LENS_FOCUS_DISTANCE, {0.0f});
    m.set<int32_t>(ANDROID_JPEG_ORIENTATION, {0});
    m.set<uint8_t>(ANDROID_JPEG_QUALITY, {95});
    m.set<uint8_t>(ANDROID_JPEG_THUMBNAIL_QUALITY, {85});
    m.set<int32_t>(ANDROID_JPEG_THUMBNAIL_SIZE, {0, 0});
    m.set<int32_t>(ANDROID_SCALER_CROP_REGION, {0, 0, info.full_w, info.full_h});
    m.set<int32_t>(ANDROID_SENSOR_TEST_PATTERN_MODE, {ANDROID_SENSOR_TEST_PATTERN_MODE_OFF});
    m.set<uint8_t>(ANDROID_STATISTICS_FACE_DETECT_MODE, {ANDROID_STATISTICS_FACE_DETECT_MODE_OFF});
    m.set<uint8_t>(ANDROID_STATISTICS_HOT_PIXEL_MAP_MODE, {ANDROID_STATISTICS_HOT_PIXEL_MAP_MODE_OFF});
    m.set<uint8_t>(ANDROID_STATISTICS_LENS_SHADING_MAP_MODE, {ANDROID_STATISTICS_LENS_SHADING_MAP_MODE_OFF});
    return m;
}

struct FrameFacts {
    int64_t timestamp_ns{0};
    int64_t exposure_ns{10000000};
    int32_t iso{100};
    uint8_t af_state{0};
    bool lens_moving{false};
    int lens_position{0};
};

// Dioptres from the position of the lens. Only an estimate: about 280 is far away, 800 the nearest.
inline float focus_distance(int position) {
    return std::clamp(static_cast<float>(position - 280) / 52.0f, 0.0f, kNearestDioptres);
}

// The result of a request: its own settings plus what the camera did.
inline Metadata capture_result(const CameraInfo& info, const std::vector<uint8_t>& settings, const FrameFacts& facts) {
    Metadata m(settings);
    m.set<uint8_t>(ANDROID_CONTROL_AE_STATE, {ANDROID_CONTROL_AE_STATE_CONVERGED});
    m.set<uint8_t>(ANDROID_CONTROL_AWB_STATE, {ANDROID_CONTROL_AWB_STATE_CONVERGED});
    m.set<uint8_t>(ANDROID_CONTROL_AF_STATE, {facts.af_state});
    m.set<float>(ANDROID_LENS_FOCUS_DISTANCE, {info.front ? 0.0f : focus_distance(facts.lens_position)});
    m.set<uint8_t>(ANDROID_FLASH_STATE, {ANDROID_FLASH_STATE_UNAVAILABLE});
    m.set<uint8_t>(ANDROID_LENS_STATE, {static_cast<uint8_t>(facts.lens_moving ? ANDROID_LENS_STATE_MOVING
                                                                              : ANDROID_LENS_STATE_STATIONARY)});
    m.set<float>(ANDROID_LENS_APERTURE, {info.aperture});
    m.set<float>(ANDROID_LENS_FOCAL_LENGTH, {info.focal_mm});
    m.set<uint8_t>(ANDROID_REQUEST_PIPELINE_DEPTH, {2});
    m.set<int64_t>(ANDROID_SENSOR_TIMESTAMP, {facts.timestamp_ns});
    m.set<int64_t>(ANDROID_SENSOR_EXPOSURE_TIME, {facts.exposure_ns});
    m.set<int64_t>(ANDROID_SENSOR_FRAME_DURATION, {std::max<int64_t>(kFrameNs, facts.exposure_ns)});
    m.set<int32_t>(ANDROID_SENSOR_SENSITIVITY, {facts.iso});
    m.set<int64_t>(ANDROID_SENSOR_ROLLING_SHUTTER_SKEW, {kFrameNs});
    m.set<uint8_t>(ANDROID_STATISTICS_SCENE_FLICKER, {ANDROID_STATISTICS_SCENE_FLICKER_NONE});
    return m;
}

inline Metadata characteristics(const CameraInfo& info) {
    Metadata m;
    m.set<uint8_t>(ANDROID_LENS_FACING, {static_cast<uint8_t>(info.front ? ANDROID_LENS_FACING_FRONT
                                                                          : ANDROID_LENS_FACING_BACK)});
    m.set<int32_t>(ANDROID_SENSOR_ORIENTATION, {0});
    m.set<uint8_t>(ANDROID_INFO_SUPPORTED_HARDWARE_LEVEL, {ANDROID_INFO_SUPPORTED_HARDWARE_LEVEL_LIMITED});
    m.set<uint8_t>(ANDROID_REQUEST_AVAILABLE_CAPABILITIES, {ANDROID_REQUEST_AVAILABLE_CAPABILITIES_BACKWARD_COMPATIBLE});
    m.set<int32_t>(ANDROID_REQUEST_MAX_NUM_OUTPUT_STREAMS, {0, 2, 1});  // raw, processed, stalling
    m.set<int32_t>(ANDROID_REQUEST_MAX_NUM_INPUT_STREAMS, {0});
    m.set<int32_t>(ANDROID_REQUEST_PARTIAL_RESULT_COUNT, {1});
    m.set<uint8_t>(ANDROID_REQUEST_PIPELINE_MAX_DEPTH, {4});
    m.set<int32_t>(ANDROID_SYNC_MAX_LATENCY, {ANDROID_SYNC_MAX_LATENCY_UNKNOWN});

    m.set<uint8_t>(ANDROID_CONTROL_AVAILABLE_MODES, {ANDROID_CONTROL_MODE_AUTO});
    m.set<uint8_t>(ANDROID_CONTROL_AE_AVAILABLE_MODES, {ANDROID_CONTROL_AE_MODE_ON});
    m.set<uint8_t>(ANDROID_CONTROL_AE_AVAILABLE_ANTIBANDING_MODES, {ANDROID_CONTROL_AE_ANTIBANDING_MODE_AUTO});
    m.set<int32_t>(ANDROID_CONTROL_AE_AVAILABLE_TARGET_FPS_RANGES, {15, 30, 30, 30});
    m.set<int32_t>(ANDROID_CONTROL_AE_COMPENSATION_RANGE, {0, 0});
    const camera_metadata_rational_t step{0, 1};
    m.set(ANDROID_CONTROL_AE_COMPENSATION_STEP, &step, 1);
    m.set<uint8_t>(ANDROID_CONTROL_AE_LOCK_AVAILABLE, {ANDROID_CONTROL_AE_LOCK_AVAILABLE_FALSE});
    if (info.front) {
        m.set<uint8_t>(ANDROID_CONTROL_AF_AVAILABLE_MODES, {ANDROID_CONTROL_AF_MODE_OFF});
    } else {
        m.set<uint8_t>(ANDROID_CONTROL_AF_AVAILABLE_MODES,
                       {ANDROID_CONTROL_AF_MODE_OFF, ANDROID_CONTROL_AF_MODE_AUTO, ANDROID_CONTROL_AF_MODE_CONTINUOUS_VIDEO,
                        ANDROID_CONTROL_AF_MODE_CONTINUOUS_PICTURE});
    }
    m.set<uint8_t>(ANDROID_CONTROL_AWB_AVAILABLE_MODES, {ANDROID_CONTROL_AWB_MODE_AUTO});
    m.set<uint8_t>(ANDROID_CONTROL_AWB_LOCK_AVAILABLE, {ANDROID_CONTROL_AWB_LOCK_AVAILABLE_FALSE});
    m.set<uint8_t>(ANDROID_CONTROL_AVAILABLE_EFFECTS, {ANDROID_CONTROL_EFFECT_MODE_OFF});
    m.set<uint8_t>(ANDROID_CONTROL_AVAILABLE_SCENE_MODES, {ANDROID_CONTROL_SCENE_MODE_DISABLED});
    m.set<uint8_t>(ANDROID_CONTROL_AVAILABLE_VIDEO_STABILIZATION_MODES, {ANDROID_CONTROL_VIDEO_STABILIZATION_MODE_OFF});
    m.set<int32_t>(ANDROID_CONTROL_MAX_REGIONS, {0, 0, info.front ? 0 : 1});

    m.set<uint8_t>(ANDROID_COLOR_CORRECTION_AVAILABLE_ABERRATION_MODES, {ANDROID_COLOR_CORRECTION_ABERRATION_MODE_OFF});
    m.set<uint8_t>(ANDROID_NOISE_REDUCTION_AVAILABLE_NOISE_REDUCTION_MODES, {ANDROID_NOISE_REDUCTION_MODE_OFF});
    m.set<uint8_t>(ANDROID_FLASH_INFO_AVAILABLE, {ANDROID_FLASH_INFO_AVAILABLE_FALSE});
    m.set<uint8_t>(ANDROID_STATISTICS_INFO_AVAILABLE_FACE_DETECT_MODES, {ANDROID_STATISTICS_FACE_DETECT_MODE_OFF});
    m.set<int32_t>(ANDROID_STATISTICS_INFO_MAX_FACE_COUNT, {0});
    m.set<uint8_t>(ANDROID_STATISTICS_INFO_AVAILABLE_HOT_PIXEL_MAP_MODES, {ANDROID_STATISTICS_HOT_PIXEL_MAP_MODE_OFF});

    m.set<float>(ANDROID_LENS_INFO_AVAILABLE_APERTURES, {info.aperture});
    m.set<float>(ANDROID_LENS_INFO_AVAILABLE_FOCAL_LENGTHS, {info.focal_mm});
    m.set<float>(ANDROID_LENS_INFO_HYPERFOCAL_DISTANCE, {info.front ? 0.0f : 0.4f});
    m.set<float>(ANDROID_LENS_INFO_MINIMUM_FOCUS_DISTANCE, {info.front ? 0.0f : kNearestDioptres});  // 0 = fixed focus
    m.set<uint8_t>(ANDROID_LENS_INFO_AVAILABLE_OPTICAL_STABILIZATION, {ANDROID_LENS_OPTICAL_STABILIZATION_MODE_OFF});
    m.set<uint8_t>(ANDROID_LENS_INFO_FOCUS_DISTANCE_CALIBRATION, {ANDROID_LENS_INFO_FOCUS_DISTANCE_CALIBRATION_UNCALIBRATED});

    m.set<int32_t>(ANDROID_SENSOR_INFO_ACTIVE_ARRAY_SIZE, {0, 0, info.full_w, info.full_h});
    m.set<int32_t>(ANDROID_SENSOR_INFO_PRE_CORRECTION_ACTIVE_ARRAY_SIZE, {0, 0, info.full_w, info.full_h});
    m.set<int32_t>(ANDROID_SENSOR_INFO_PIXEL_ARRAY_SIZE, {info.full_w, info.full_h});
    m.set<float>(ANDROID_SENSOR_INFO_PHYSICAL_SIZE, {info.physical_w_mm, info.physical_h_mm});
    m.set<int32_t>(ANDROID_SENSOR_INFO_SENSITIVITY_RANGE, {100, 1600});
    m.set<int64_t>(ANDROID_SENSOR_INFO_EXPOSURE_TIME_RANGE, {100000, kFrameNs});
    m.set<int64_t>(ANDROID_SENSOR_INFO_MAX_FRAME_DURATION, {kSlowFrameNs});
    m.set<uint8_t>(ANDROID_SENSOR_INFO_TIMESTAMP_SOURCE, {ANDROID_SENSOR_INFO_TIMESTAMP_SOURCE_UNKNOWN});
    m.set<int32_t>(ANDROID_SENSOR_AVAILABLE_TEST_PATTERN_MODES, {ANDROID_SENSOR_TEST_PATTERN_MODE_OFF});

    m.set<float>(ANDROID_SCALER_AVAILABLE_MAX_DIGITAL_ZOOM, {4.0f});
    m.set<uint8_t>(ANDROID_SCALER_CROPPING_TYPE, {ANDROID_SCALER_CROPPING_TYPE_CENTER_ONLY});
    std::vector<int32_t> configurations;
    std::vector<int64_t> durations, stalls;
    for (const int32_t format : {kPixelBlob, kPixelYuv420, kPixelImplementationDefined}) {
        const bool blob = format == kPixelBlob;
        for (const PictureSize& s : picture_sizes(info)) {
            const bool full = needs_full_mode(info, s.w, s.h, blob);
            configurations.insert(configurations.end(),
                                  {format, s.w, s.h, ANDROID_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_OUTPUT});
            durations.insert(durations.end(), {format, s.w, s.h, full ? kSlowFrameNs : kFrameNs});
            stalls.insert(stalls.end(), {format, s.w, s.h, blob ? (full ? kStillStallNs : kFrameNs) : 0});
        }
    }
    m.set(ANDROID_SCALER_AVAILABLE_STREAM_CONFIGURATIONS, configurations);
    m.set(ANDROID_SCALER_AVAILABLE_MIN_FRAME_DURATIONS, durations);
    m.set(ANDROID_SCALER_AVAILABLE_STALL_DURATIONS, stalls);
    m.set<int32_t>(ANDROID_JPEG_MAX_SIZE, {jpeg_max_size(info)});
    m.set<int32_t>(ANDROID_JPEG_AVAILABLE_THUMBNAIL_SIZES, {0, 0, 320, 240});

    const Metadata request = default_request(info, 1);
    m.set(ANDROID_REQUEST_AVAILABLE_REQUEST_KEYS, request.tags());
    m.set(ANDROID_REQUEST_AVAILABLE_RESULT_KEYS, capture_result(info, request.bytes(), {}).tags());
    std::vector<int32_t> own = m.tags();
    own.push_back(ANDROID_REQUEST_AVAILABLE_CHARACTERISTICS_KEYS);
    m.set(ANDROID_REQUEST_AVAILABLE_CHARACTERISTICS_KEYS, own);
    return m;
}

}  // namespace w737::camera
