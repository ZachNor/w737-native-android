// SPDX-License-Identifier: Apache-2.0
// The parameters of one Venus component, decoder or encoder: what IConfigurable answers. Thread-safe.
#pragma once

#include <linux/videodev2.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "w737_c2_params.h"
#include "w737_venus_decoder.h"

namespace w737::codec2 {

struct CodecInfo {
    const char* name;
    const char* media_type;
    uint32_t fourcc;
    // Output delay before the stream is known. The framework allows this many pictures, plus 7, outside its
    // queue, and Venus must get enough buffers to give the first picture.
    uint32_t initial_delay;
    bool encoder;
};

inline constexpr CodecInfo kCodecs[] = {
        {"c2.v4l2.avc.decoder", "video/avc", kFmtH264, 18, false},
        {"c2.v4l2.hevc.decoder", "video/hevc", kFmtHevc, 8, false},
        {"c2.v4l2.vp9.decoder", "video/x-vnd.on2.vp9", kFmtVp9, 12, false},
};
inline constexpr CodecInfo kEncoders[] = {
        {"c2.v4l2.avc.encoder", "video/avc", kFmtH264, 0, true},
        {"c2.v4l2.hevc.encoder", "video/hevc", kFmtHevc, 0, true},
};

inline const CodecInfo* FindCodec(const std::string& name) {
    for (const CodecInfo& c : kCodecs) {
        if (name == c.name) return &c;
    }
    return nullptr;
}

inline constexpr uint32_t kMinDimension = 96;
inline constexpr uint32_t kMaxDimension = 4096;
inline constexpr uint32_t kMinInputSize = 2u << 20;
inline constexpr uint32_t kMaxInputSize = 8u << 20;
inline constexpr uint32_t kMinOutputDelay = 4;
inline constexpr uint32_t kMaxOutputDelay = 24;
inline constexpr uint32_t kInputDelay = 4;
inline constexpr uint32_t kPixelFormatYuv420 = 0x23;            // HAL_PIXEL_FORMAT_YCBCR_420_888
inline constexpr uint32_t kPixelFormatImplDefined = 0x22;       // HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED
inline constexpr uint64_t kGrallocUsageVideoDecoder = 1u << 22;  // passes through C2MemoryUsage unchanged

// C2AndroidMemoryUsage::asGrallocUsage(), without PROTECTED, which we never support.
inline uint64_t GrallocUsageFromC2(uint64_t c2) {
    constexpr uint64_t kCpuRead = 1, kReadProtected = 2, kCpuWrite = 4, kWriteProtected = 8;
    constexpr uint64_t kSwReadOften = 3, kSwWriteOften = 3u << 4, kSwMask = 0xff, kGrallocProtected = 1u << 14;
    uint64_t usage = c2 & ~(kCpuRead | kReadProtected | kCpuWrite | kWriteProtected | kSwMask | kGrallocProtected);
    if ((c2 & kCpuRead) != 0) usage |= kSwReadOften;
    if ((c2 & kCpuWrite) != 0) usage |= kSwWriteOften;
    return usage | kGrallocUsageVideoDecoder;
}

struct ParamInfo {
    uint32_t index = 0;
    uint32_t attributes = 0;
    std::string name;
    std::vector<uint32_t> dependencies;
};

struct ConfigFailure {
    enum Reason : int32_t { kBadType, kBadPort, kBadIndex, kReadOnly, kMismatch, kBadValue };  // SettingResult.Failure
    Reason reason = kBadValue;
    uint32_t index = 0;
    uint32_t offset = 0;
    uint32_t size = 0;
    std::vector<FieldValues> supported;  // at most one
};

struct ColorAspects {
    uint32_t range = 0, primaries = 0, transfer = 0, matrix = 0;  // C2Color values; 0 is unspecified
};

// Fields that V4L2 leaves at "default" stay unspecified.
inline ColorAspects ColorFromV4l2(uint32_t colorspace, uint32_t ycbcr_enc, uint32_t quantization, uint32_t xfer_func) {
    ColorAspects c;
    switch (colorspace) {
        case V4L2_COLORSPACE_REC709:
            c.primaries = C2Color::PRIMARIES_BT709;
            c.matrix = C2Color::MATRIX_BT709;
            break;
        case V4L2_COLORSPACE_SMPTE170M:
            c.primaries = C2Color::PRIMARIES_BT601_525;
            c.matrix = C2Color::MATRIX_BT601;
            break;
        case V4L2_COLORSPACE_470_SYSTEM_BG:
            c.primaries = C2Color::PRIMARIES_BT601_625;
            c.matrix = C2Color::MATRIX_BT601;
            break;
        case V4L2_COLORSPACE_BT2020:
            c.primaries = C2Color::PRIMARIES_BT2020;
            c.matrix = C2Color::MATRIX_BT2020;
            break;
        default:
            break;
    }
    if (ycbcr_enc == V4L2_YCBCR_ENC_601) c.matrix = C2Color::MATRIX_BT601;
    if (ycbcr_enc == V4L2_YCBCR_ENC_709) c.matrix = C2Color::MATRIX_BT709;
    if (ycbcr_enc == V4L2_YCBCR_ENC_BT2020) c.matrix = C2Color::MATRIX_BT2020;
    if (quantization == V4L2_QUANTIZATION_FULL_RANGE) c.range = C2Color::RANGE_FULL;
    if (quantization == V4L2_QUANTIZATION_LIM_RANGE) c.range = C2Color::RANGE_LIMITED;
    if (xfer_func == V4L2_XFER_FUNC_709) c.transfer = C2Color::TRANSFER_170M;
    if (xfer_func == V4L2_XFER_FUNC_SRGB) c.transfer = C2Color::TRANSFER_SRGB;
    if (xfer_func == V4L2_XFER_FUNC_SMPTE2084) c.transfer = C2Color::TRANSFER_ST2084;
    return c;
}

// What an encoder has to know, all of it checked and complete.
struct EncoderSettings {
    uint32_t width = 0, height = 0;
    float frame_rate = 30.f;
    uint32_t bitrate = 0;
    bool constant_bitrate = false;
    uint32_t profile = 0, level = 0;  // C2Config values
    int64_t sync_interval_us = 0;     // 0: every picture, < 0: only the first one
    bool prepend_headers = false;     // in front of every sync frame
    uint32_t min_qp = 0, max_qp = 0;  // 0: not set
    ColorAspects color;
};

class W737C2Interface {
public:
    explicit W737C2Interface(const CodecInfo& codec) : codec_(codec) { Build(); }
    W737C2Interface(const W737C2Interface&) = delete;
    W737C2Interface& operator=(const W737C2Interface&) = delete;

    const CodecInfo& codec() const { return codec_; }

    // ---- IConfigurable ----

    // Known parameters are returned in the order asked for, also if others are not (BAD_INDEX).
    int32_t Query(const std::vector<int32_t>& indices, Blob* out) const {
        const std::lock_guard<std::mutex> lock(mu_);
        int32_t status = kC2Ok;
        for (const int32_t i : indices) {
            const auto it = params_.find(static_cast<uint32_t>(i));
            if (it == params_.end()) {
                status = kC2BadIndex;
            } else {
                AppendParam(out, it->second.value.data(), it->second.value.size());
            }
        }
        return status;
    }

    // *out: the values now in effect for the parameters of the request that exist.
    int32_t Config(const Blob& in, Blob* out, std::vector<ConfigFailure>* failures) {
        std::vector<ParamView> request;
        if (!ParseParams(in, &request)) return kC2BadValue;
        bool pool_changed = false, size_set = false, crop_set = false;
        int32_t status = kC2Ok;
        std::function<void()> listener;
        {
            const std::lock_guard<std::mutex> lock(mu_);
            for (const ParamView& p : request) {
                const auto it = params_.find(p.index);
                if (it == params_.end()) {
                    AddFailure(failures, ConfigFailure::kBadIndex, p.index, 0, static_cast<uint32_t>(p.size));
                    if (status == kC2Ok) status = kC2BadIndex;
                    continue;
                }
                const size_t before = failures->size();
                Set(it->second, p, failures);
                if (failures->size() != before) status = kC2BadValue;
                pool_changed |= p.index == C2PortBlockPoolsTuning::output::PARAM_TYPE;
                size_set |= p.index == kSizeIndex;
                crop_set |= p.index == kCropIndex;
            }
            // Until the stream is known the whole picture is visible, unless the client says something else.
            if (size_set || crop_set) UpdateCrop(crop_set);
            // After all of them, because one parameter can change another.
            for (const ParamView& p : request) {
                const auto it = params_.find(p.index);
                if (it != params_.end()) AppendParam(out, it->second.value.data(), it->second.value.size());
            }
            if (pool_changed) listener = pool_listener_;
        }
        if (listener) listener();
        return status;
    }

    std::vector<ParamInfo> SupportedParams(uint32_t start, uint32_t count) const {
        std::vector<ParamInfo> out;
        const std::lock_guard<std::mutex> lock(mu_);
        for (size_t i = start; i < order_.size() && out.size() < count; ++i) out.push_back(params_.at(order_[i]).info);
        return out;
    }

    int32_t SupportedValues(uint32_t index, uint32_t offset, uint32_t size, FieldValues* out) const {
        const std::lock_guard<std::mutex> lock(mu_);
        *out = FieldValues{};
        const auto it = params_.find(index);
        if (it == params_.end()) return kC2BadIndex;
        for (const Field& f : it->second.fields) {
            if (f.offset == offset && f.size == size) {
                *out = f.values;
                return kC2Ok;
            }
        }
        return kC2NotFound;
    }

    // Empty if there is no such parameter.
    std::string NameOf(uint32_t index) const {
        const std::lock_guard<std::mutex> lock(mu_);
        const auto it = params_.find(index);
        return it != params_.end() ? it->second.info.name : std::string();
    }

    // For every core index that occurs in SupportedParams().
    bool Describe(uint32_t core_index, StructInfo* out) const {
        const std::lock_guard<std::mutex> lock(mu_);
        const auto it = descriptions_.find(C2Param::CoreIndex(core_index).coreIndex());
        if (it == descriptions_.end()) return false;
        *out = DescribeStruct(it->second());
        return true;
    }

    // ---- For the component ----

    void Reset() {
        const std::lock_guard<std::mutex> lock(mu_);
        Build();
    }
    // Called without the lock after the client has chosen another output pool.
    void SetPoolListener(std::function<void()> listener) {
        const std::lock_guard<std::mutex> lock(mu_);
        pool_listener_ = std::move(listener);
    }
    // False until the client has chosen a pool.
    bool OutputPool(uint64_t* id) const {
        const std::lock_guard<std::mutex> lock(mu_);
        if (!pool_chosen_) return false;
        const Entry& e = params_.at(C2PortBlockPoolsTuning::output::PARAM_TYPE);
        std::memcpy(id, e.value.data() + kParamHeaderSize, sizeof(*id));
        return true;
    }
    uint64_t OutputGrallocUsage() const {
        const std::lock_guard<std::mutex> lock(mu_);
        return GrallocUsageFromC2(Get<uint64_t>(C2StreamUsageTuning::output::PARAM_TYPE));
    }
    uint32_t MaxInputSize() const {
        const std::lock_guard<std::mutex> lock(mu_);
        return Get<uint32_t>(C2StreamMaxBufferSizeInfo::input::PARAM_TYPE);
    }
    std::pair<uint32_t, uint32_t> PictureSize() const {
        const std::lock_guard<std::mutex> lock(mu_);
        return {Get<uint32_t>(kSizeIndex), Get<uint32_t>(kSizeIndex, 4)};
    }

    // ---- For the encoder component ----

    EncoderSettings Encoder() const {
        const std::lock_guard<std::mutex> lock(mu_);
        EncoderSettings s;
        s.width = Get<uint32_t>(kRawSizeIndex);
        s.height = Get<uint32_t>(kRawSizeIndex, 4);
        const float rate = Get<float>(kFrameRateIndex);
        s.frame_rate = rate >= 1.f ? rate : 30.f;
        s.bitrate = Get<uint32_t>(kBitrateIndex);
        s.constant_bitrate = Get<uint32_t>(kBitrateModeIndex) == C2Config::BITRATE_CONST;
        s.profile = Get<uint32_t>(kCodedProfileIndex);
        s.level = Get<uint32_t>(kCodedProfileIndex, 4);
        const int64_t interval = Get<int64_t>(kSyncIntervalIndex);
        s.sync_interval_us = interval == INT64_MAX ? -1 : interval;
        s.prepend_headers = Get<uint32_t>(C2PrependHeaderModeSetting::PARAM_TYPE) == C2Config::PREPEND_HEADER_TO_ALL_SYNC;
        // One range for all picture types, because the driver has only one: the widest that was asked for.
        const Blob& qp = params_.at(C2StreamPictureQuantizationTuning::output::PARAM_TYPE).value;
        int32_t min = INT32_MAX, max = INT32_MIN;
        for (size_t at = kParamHeaderSize; at + 12 <= qp.size(); at += 12) {  // type, min, max
            min = std::min(min, ReadValue<int32_t>(qp.data(), at - kParamHeaderSize + 4));
            max = std::max(max, ReadValue<int32_t>(qp.data(), at - kParamHeaderSize + 8));
        }
        if (min > 0 && min <= 51) s.min_qp = static_cast<uint32_t>(min);
        if (max > 0 && max <= 51) s.max_qp = static_cast<uint32_t>(max);
        if (s.min_qp != 0 && s.max_qp != 0 && s.min_qp > s.max_qp) s.min_qp = s.max_qp = 0;
        s.color = Color(kColorIndex);
        return s;
    }
    uint32_t Bitrate() const {
        const std::lock_guard<std::mutex> lock(mu_);
        return Get<uint32_t>(kBitrateIndex);
    }
    // True once after the client has asked for a sync frame.
    bool TakeSyncRequest() {
        const std::lock_guard<std::mutex> lock(mu_);
        return std::exchange(sync_requested_, false);
    }

    // ---- For the decoder component ----

    // The decoder knows the stream now. Returns the parameters that the client must hear about with the next
    // picture (FrameData.configUpdate).
    Blob OnStreamFormat(const CaptureFormat& f) {
        const std::lock_guard<std::mutex> lock(mu_);
        const uint32_t size[2] = {f.frame.crop_width, f.frame.crop_height};
        Put(kSizeIndex, size);
        const uint32_t old_max[2] = {Get<uint32_t>(kMaxSizeIndex), Get<uint32_t>(kMaxSizeIndex, 4)};
        const uint32_t max_size[2] = {std::max(old_max[0], size[0]), std::max(old_max[1], size[1])};
        Put(kMaxSizeIndex, max_size);
        const uint32_t crop[4] = {f.frame.crop_width, f.frame.crop_height, static_cast<uint32_t>(f.frame.crop_left),
                                  static_cast<uint32_t>(f.frame.crop_top)};
        Put(kCropIndex, crop);
        Put(kDelayIndex, std::clamp(f.min_buffers, kMinOutputDelay, kMaxOutputDelay));
        stream_color_ = ColorFromV4l2(f.frame.colorspace, f.frame.ycbcr_enc, f.frame.quantization, f.frame.xfer_func);
        UpdateColor();
        Blob update;
        for (const uint32_t index : {kSizeIndex, kDelayIndex, kColorIndex}) {
            const Blob& value = params_.at(index).value;
            AppendParam(&update, value.data(), value.size());
        }
        return update;
    }

private:
    static constexpr uint32_t kSizeIndex = C2StreamPictureSizeInfo::output::PARAM_TYPE;
    static constexpr uint32_t kMaxSizeIndex = C2StreamMaxPictureSizeTuning::output::PARAM_TYPE;
    static constexpr uint32_t kCropIndex = C2StreamCropRectInfo::output::PARAM_TYPE;
    static constexpr uint32_t kDelayIndex = C2PortActualDelayTuning::output::PARAM_TYPE;
    static constexpr uint32_t kInputSizeIndex = C2StreamMaxBufferSizeInfo::input::PARAM_TYPE;
    static constexpr uint32_t kColorIndex = C2StreamColorAspectsInfo::output::PARAM_TYPE;
    static constexpr uint32_t kCodedColorIndex = C2StreamColorAspectsInfo::input::PARAM_TYPE;
    static constexpr uint32_t kDefaultColorIndex = C2StreamColorAspectsTuning::output::PARAM_TYPE;
    // Encoder. kCodedColorIndex is there the colour of the pictures that come in, kColorIndex that of the stream.
    static constexpr uint32_t kRawSizeIndex = C2StreamPictureSizeInfo::input::PARAM_TYPE;
    static constexpr uint32_t kFrameRateIndex = C2StreamFrameRateInfo::output::PARAM_TYPE;
    static constexpr uint32_t kBitrateIndex = C2StreamBitrateInfo::output::PARAM_TYPE;
    static constexpr uint32_t kBitrateModeIndex = C2StreamBitrateModeTuning::output::PARAM_TYPE;
    static constexpr uint32_t kCodedProfileIndex = C2StreamProfileLevelInfo::output::PARAM_TYPE;
    static constexpr uint32_t kSyncIntervalIndex = C2StreamSyncFrameIntervalTuning::output::PARAM_TYPE;
    static constexpr uint32_t kSyncRequestIndex = C2StreamRequestSyncFrameTuning::output::PARAM_TYPE;
    static constexpr uint32_t kWritable = C2ParamDescriptor::IS_PERSISTENT;
    static constexpr uint32_t kReadOnly = kWritable | static_cast<uint32_t>(C2ParamDescriptor::IS_READ_ONLY);
    static constexpr uint32_t kConst = kWritable | static_cast<uint32_t>(C2ParamDescriptor::IS_CONST);

    struct Field {
        uint32_t offset;
        uint32_t size;
        FieldValues values;
        bool hint = false;  // Venus does not depend on it: a value out of range is replaced, not refused
        // The same for encoders, where a refusal makes MediaCodec.configure() fail: the nearest value, or if there is
        // no order the value from before.
        bool nearest = false;
    };
    struct Entry {
        ParamInfo info;
        Blob value;  // the whole parameter
        std::vector<Field> fields;
        bool any_size = false;  // array
    };

    // ---- Table ----

    template <typename T>
    void Add(const char* name, uint32_t attributes, const T& param, std::vector<Field> fields = {},
             std::vector<uint32_t> dependencies = {}) {
        const C2Param& base = param;
        Entry e;
        e.info.index = base.index();
        e.info.attributes = attributes;
        e.info.name = name;
        e.info.dependencies = std::move(dependencies);
        const auto* bytes = reinterpret_cast<const uint8_t*>(&base);
        e.value.assign(bytes, bytes + base.size());
        e.fields = std::move(fields);
        e.any_size = base.isFlexible();
        descriptions_[base.coreIndex().coreIndex()] = [] { return C2StructDescriptor(static_cast<T*>(nullptr)); };
        order_.push_back(e.info.index);
        params_[e.info.index] = std::move(e);
    }
    template <typename T>
    void AddString(const char* name, const char* value) {
        const size_t size = std::strlen(value) + 1;
        const std::unique_ptr<T> p = T::AllocUnique(size);
        std::memcpy(p->m.value, value, size);
        Add(name, kConst, *p);
    }
    template <typename T, typename V>
    void AddArray(const char* name, uint32_t attributes, V value) {
        const std::unique_ptr<T> p = T::AllocUnique(1u);
        p->m.values[0] = value;
        Add(name, attributes, *p);
    }
    static Field Value32(FieldValues v) { return {kParamHeaderSize, 4, std::move(v)}; }
    static Field Hint32(FieldValues v) { return {kParamHeaderSize, 4, std::move(v), true}; }
    static std::vector<Field> SizeFields() {
        const FieldValues v = RangeOf<uint32_t>(kMinDimension, kMaxDimension, 2);
        return {{8, 4, v}, {12, 4, v}};
    }
    static std::vector<Field> ColorFields() {
        return {{8, 4, RangeOf<uint32_t>(0, C2Color::RANGE_OTHER, 1), true},
                {12, 4, RangeOf<uint32_t>(0, C2Color::PRIMARIES_OTHER, 1), true},
                {16, 4, RangeOf<uint32_t>(0, C2Color::TRANSFER_OTHER, 1), true},
                {20, 4, RangeOf<uint32_t>(0, C2Color::MATRIX_OTHER, 1), true}};
    }

    static Field Nearest32(uint32_t offset, FieldValues v) { return {offset, 4, std::move(v), false, true}; }

    void Build() {
        params_.clear();
        order_.clear();
        descriptions_.clear();
        pool_chosen_ = default_color_set_ = sync_requested_ = false;
        requested_level_ = 0;
        if (codec_.encoder) return BuildEncoder();
        requested_input_size_ = 0;
        stream_color_ = ColorAspects{};

        Add(C2_PARAMKEY_API_FEATURES, kConst, C2ApiFeaturesSetting(static_cast<C2Config::api_feature_t>(0)));
        AddString<C2ComponentNameSetting>(C2_PARAMKEY_COMPONENT_NAME, codec_.name);
        Add(C2_PARAMKEY_COMPONENT_KIND, kConst, C2ComponentKindSetting(C2Component::KIND_DECODER));
        Add(C2_PARAMKEY_COMPONENT_DOMAIN, kConst, C2ComponentDomainSetting(C2Component::DOMAIN_VIDEO));
        Add(C2_PARAMKEY_COMPONENT_ATTRIBUTES, kConst, C2ComponentAttributesSetting(C2Component::ATTRIB_IS_TEMPORAL));
        AddString<C2PortMediaTypeSetting::input>(C2_PARAMKEY_INPUT_MEDIA_TYPE, codec_.media_type);
        AddString<C2PortMediaTypeSetting::output>(C2_PARAMKEY_OUTPUT_MEDIA_TYPE, "video/raw");
        Add(C2_PARAMKEY_INPUT_STREAM_BUFFER_TYPE, kConst, C2StreamBufferTypeSetting::input(0u, C2BufferData::LINEAR));
        Add(C2_PARAMKEY_OUTPUT_STREAM_BUFFER_TYPE, kConst,
            C2StreamBufferTypeSetting::output(0u, C2BufferData::GRAPHIC));
        // BLOB is not in debug.stagefright.c2-poolmask (build.prop), so the framework takes its basic linear pool
        // and sends plain descriptors instead of bufferpool2 transactions.
        AddArray<C2PortAllocatorsTuning::input>(C2_PARAMKEY_INPUT_ALLOCATORS, kConst, kAllocatorBlob);
        // With a surface the framework replaces GRALLOC by its own allocator, because we do not have
        // C2PortSurfaceAllocatorTuning.
        AddArray<C2PortAllocatorsTuning::output>(C2_PARAMKEY_OUTPUT_ALLOCATORS, kConst, kAllocatorGralloc);
        AddArray<C2PortBlockPoolsTuning::output>(C2_PARAMKEY_OUTPUT_BLOCK_POOLS, kWritable, kPoolBasicGraphic);
        Add(C2_PARAMKEY_OUTPUT_STREAM_USAGE, kWritable, C2StreamUsageTuning::output(0u, kGrallocUsageVideoDecoder));

        const FieldValues delay = RangeOf<uint32_t>(0, kMaxOutputDelay, 1);
        Add(C2_PARAMKEY_INPUT_DELAY, kConst, C2PortActualDelayTuning::input(kInputDelay), {Value32(delay)});
        Add(C2_PARAMKEY_OUTPUT_DELAY, kReadOnly, C2PortActualDelayTuning::output(codec_.initial_delay), {Value32(delay)});
        Add(C2_PARAMKEY_PIPELINE_DELAY, kConst, C2ActualPipelineDelayTuning(0u), {Value32(delay)});
        Add(C2_PARAMKEY_OUTPUT_REORDER_DEPTH, kConst, C2PortReorderBufferDepthTuning::output(0u));
        Add(C2_PARAMKEY_OUTPUT_REORDER_KEY, kConst, C2PortReorderKeySetting::output(C2Config::ORDINAL));

        Add(C2_PARAMKEY_PICTURE_SIZE, kWritable, C2StreamPictureSizeInfo::output(0u, 320u, 240u), SizeFields());
        Add(C2_PARAMKEY_MAX_PICTURE_SIZE, kWritable, C2StreamMaxPictureSizeTuning::output(0u, 320u, 240u), SizeFields(),
            {kSizeIndex});
        Add(C2_PARAMKEY_CROP_RECT, kWritable, C2StreamCropRectInfo::output(0u, C2Rect(320u, 240u)), {}, {kSizeIndex});
        // With a surface the framework asks for COLOR_FormatSurface, which arrives as IMPLEMENTATION_DEFINED. To
        // refuse it makes MediaCodec.configure() fail. The buffers are NV12 either way: we always allocate
        // YCBCR_420_888.
        Add(C2_PARAMKEY_PIXEL_FORMAT, kWritable, C2StreamPixelFormatInfo::output(0u, kPixelFormatYuv420),
            {Value32(ValuesOf({kPixelFormatYuv420, kPixelFormatImplDefined}))});
        Add(C2_PARAMKEY_INPUT_MAX_BUFFER_SIZE, kWritable, C2StreamMaxBufferSizeInfo::input(0u, kMinInputSize),
            {Value32(RangeOf<uint32_t>(kMinInputSize, kMaxInputSize, 1))}, {kMaxSizeIndex});
        AddProfiles();
        Add(C2_PARAMKEY_FRAME_RATE, kWritable, C2StreamFrameRateInfo::output(0u, 30.f),
            {Hint32(RangeOf<float>(0.f, 240.f, 0.f))});
        // Apps ask for 32767 (Short.MAX_VALUE) to mean "as fast as possible".
        Add(C2_PARAMKEY_OPERATING_RATE, kWritable, C2OperatingRateTuning(0.f),
            {Hint32(RangeOf<float>(0.f, 1000.f, 0.f))});
        Add(C2_PARAMKEY_PRIORITY, kWritable, C2RealTimePriorityTuning(0));
        Add(C2_PARAMKEY_PIXEL_ASPECT_RATIO, kWritable, C2StreamPixelAspectRatioInfo::output(0u, 1u, 1u));
        const std::unique_ptr<C2SubscribedParamIndicesTuning> none = C2SubscribedParamIndicesTuning::AllocUnique(0u);
        Add(C2_PARAMKEY_SUBSCRIBED_PARAM_INDICES, kWritable, *none);

        Add(C2_PARAMKEY_DEFAULT_COLOR_ASPECTS, kWritable, C2StreamColorAspectsTuning::output(0u), ColorFields());
        Add(C2_PARAMKEY_VUI_COLOR_ASPECTS, kWritable, C2StreamColorAspectsInfo::input(0u), ColorFields());
        Add(C2_PARAMKEY_COLOR_ASPECTS, kReadOnly, C2StreamColorAspectsInfo::output(0u), ColorFields(),
            {kDefaultColorIndex, kCodedColorIndex});
        UpdateColor();
    }

    void BuildEncoder() {
        Add(C2_PARAMKEY_API_FEATURES, kConst, C2ApiFeaturesSetting(static_cast<C2Config::api_feature_t>(0)));
        AddString<C2ComponentNameSetting>(C2_PARAMKEY_COMPONENT_NAME, codec_.name);
        Add(C2_PARAMKEY_COMPONENT_KIND, kConst, C2ComponentKindSetting(C2Component::KIND_ENCODER));
        Add(C2_PARAMKEY_COMPONENT_DOMAIN, kConst, C2ComponentDomainSetting(C2Component::DOMAIN_VIDEO));
        Add(C2_PARAMKEY_COMPONENT_ATTRIBUTES, kConst, C2ComponentAttributesSetting(C2Component::ATTRIB_IS_TEMPORAL));
        AddString<C2PortMediaTypeSetting::input>(C2_PARAMKEY_INPUT_MEDIA_TYPE, "video/raw");
        AddString<C2PortMediaTypeSetting::output>(C2_PARAMKEY_OUTPUT_MEDIA_TYPE, codec_.media_type);
        Add(C2_PARAMKEY_INPUT_STREAM_BUFFER_TYPE, kConst, C2StreamBufferTypeSetting::input(0u, C2BufferData::GRAPHIC));
        Add(C2_PARAMKEY_OUTPUT_STREAM_BUFFER_TYPE, kConst, C2StreamBufferTypeSetting::output(0u, C2BufferData::LINEAR));
        // Neither GRALLOC nor BLOB is in debug.stagefright.c2-poolmask, so the framework takes its basic pools: plain
        // handles come in, and it does not ask us for an output pool. We allocate the output ourselves.
        AddArray<C2PortAllocatorsTuning::input>(C2_PARAMKEY_INPUT_ALLOCATORS, kConst, kAllocatorGralloc);
        AddArray<C2PortAllocatorsTuning::output>(C2_PARAMKEY_OUTPUT_ALLOCATORS, kConst, kAllocatorBlob);
        AddArray<C2PortBlockPoolsTuning::output>(C2_PARAMKEY_OUTPUT_BLOCK_POOLS, kWritable, kPoolBasicLinear);
        // The CPU converts the pictures to the NV12 of the driver, so they have to be linear and readable.
        Add(C2_PARAMKEY_INPUT_STREAM_USAGE, kConst,
            C2StreamUsageTuning::input(0u, static_cast<uint64_t>(C2MemoryUsage::CPU_READ)));
        Add(C2_PARAMKEY_INPUT_DELAY, kConst, C2PortActualDelayTuning::input(0u));
        Add(C2_PARAMKEY_OUTPUT_DELAY, kConst, C2PortActualDelayTuning::output(0u));
        Add(C2_PARAMKEY_PIPELINE_DELAY, kConst, C2ActualPipelineDelayTuning(0u));
        Add(C2_PARAMKEY_OUTPUT_REORDER_DEPTH, kConst, C2PortReorderBufferDepthTuning::output(0u));
        Add(C2_PARAMKEY_OUTPUT_REORDER_KEY, kConst, C2PortReorderKeySetting::output(C2Config::ORDINAL));

        Add(C2_PARAMKEY_PICTURE_SIZE, kWritable, C2StreamPictureSizeInfo::input(0u, 320u, 240u), SizeFields());
        Add(C2_PARAMKEY_FRAME_RATE, kWritable, C2StreamFrameRateInfo::output(0u, 30.f),
            {Hint32(RangeOf<float>(0.f, 240.f, 0.f))});
        Add(C2_PARAMKEY_BITRATE_MODE, kWritable, C2StreamBitrateModeTuning::output(0u, C2Config::BITRATE_VARIABLE),
            {Nearest32(8, ValuesOf({C2Config::BITRATE_CONST, C2Config::BITRATE_VARIABLE}))});
        Add(C2_PARAMKEY_BITRATE, kWritable, C2StreamBitrateInfo::output(0u, 2000000u),
            {Nearest32(8, RangeOf<uint32_t>(32000u, 100000000u, 1u))});
        AddCodedProfiles();
        Add(C2_PARAMKEY_REQUEST_SYNC_FRAME, kWritable, C2StreamRequestSyncFrameTuning::output(0u, C2_FALSE));
        Add(C2_PARAMKEY_SYNC_FRAME_INTERVAL, kWritable, C2StreamSyncFrameIntervalTuning::output(0u, 1000000));
        Add(C2_PARAMKEY_PREPEND_HEADER_MODE, kWritable, C2PrependHeaderModeSetting(C2Config::PREPEND_HEADER_TO_NONE),
            {Nearest32(8, ValuesOf({C2Config::PREPEND_HEADER_TO_NONE, C2Config::PREPEND_HEADER_TO_ALL_SYNC}))});
        // The framework always sends these two. B pictures are not made, whatever the first one says.
        AddLayers<C2StreamGopTuning::output, C2GopLayerStruct>(C2_PARAMKEY_GOP);
        AddLayers<C2StreamPictureQuantizationTuning::output, C2PictureQuantizationStruct>(
                C2_PARAMKEY_PICTURE_QUANTIZATION);
        Add(C2_PARAMKEY_OPERATING_RATE, kWritable, C2OperatingRateTuning(0.f),
            {Hint32(RangeOf<float>(0.f, 1000.f, 0.f))});
        Add(C2_PARAMKEY_PRIORITY, kWritable, C2RealTimePriorityTuning(0));
        Add(C2_PARAMKEY_COLOR_ASPECTS, kWritable, C2StreamColorAspectsInfo::input(0u), ColorFields());
        // Follows from the one above. Not read-only, because the framework writes it too.
        Add(C2_PARAMKEY_VUI_COLOR_ASPECTS, kWritable, C2StreamColorAspectsInfo::output(0u), ColorFields(),
            {kCodedColorIndex, kRawSizeIndex});
        UpdateEncoder();
    }

    // An array of structs; the framework asks for the description of the element too.
    template <typename T, typename Element>
    void AddLayers(const char* name) {
        const std::unique_ptr<T> none = T::AllocUnique(0u, 0u);
        Add(name, kWritable, *none);
        descriptions_[C2Param::CoreIndex(Element::CORE_INDEX).coreIndex()] = [] {
            return C2StructDescriptor(static_cast<Element*>(nullptr));
        };
    }

    void AddCodedProfiles() {
        std::vector<uint32_t> profiles, levels;
        const bool avc = codec_.fourcc == kFmtH264;
        if (avc) {
            profiles = {C2Config::PROFILE_AVC_HIGH, C2Config::PROFILE_AVC_CONSTRAINED_BASELINE,
                        C2Config::PROFILE_AVC_BASELINE, C2Config::PROFILE_AVC_MAIN};
        } else {
            profiles = {C2Config::PROFILE_HEVC_MAIN};
        }
        const uint32_t first = avc ? C2Config::LEVEL_AVC_1 : C2Config::LEVEL_HEVC_MAIN_1;
        const uint32_t last = avc ? C2Config::LEVEL_AVC_5_1 : C2Config::LEVEL_HEVC_MAIN_5_1;
        for (uint32_t l = first; l <= last; ++l) levels.push_back(l);
        Add(C2_PARAMKEY_PROFILE_LEVEL, kWritable,
            C2StreamProfileLevelInfo::output(0u, static_cast<C2Config::profile_t>(profiles[0]),
                                             static_cast<C2Config::level_t>(first)),
            {Nearest32(8, ValuesOf(profiles)), Nearest32(12, ValuesOf(levels))}, {kRawSizeIndex, kBitrateIndex});
    }

    // The lowest level that allows this picture size, rate and bitrate (H.264 table A-1, H.265 tables A.8 and A.9).
    static uint32_t NeededLevel(bool avc, uint32_t width, uint32_t height, float rate, uint32_t bitrate) {
        struct Limit {
            uint32_t level;
            uint64_t size, per_second;
            uint32_t bitrate;
        };
        static constexpr Limit kAvc[] = {
                {C2Config::LEVEL_AVC_1, 99, 1485, 64000},          {C2Config::LEVEL_AVC_1_1, 396, 3000, 192000},
                {C2Config::LEVEL_AVC_1_2, 396, 6000, 384000},      {C2Config::LEVEL_AVC_1_3, 396, 11880, 768000},
                {C2Config::LEVEL_AVC_2, 396, 11880, 2000000},      {C2Config::LEVEL_AVC_2_1, 792, 19800, 4000000},
                {C2Config::LEVEL_AVC_2_2, 1620, 20250, 4000000},   {C2Config::LEVEL_AVC_3, 1620, 40500, 10000000},
                {C2Config::LEVEL_AVC_3_1, 3600, 108000, 14000000}, {C2Config::LEVEL_AVC_3_2, 5120, 216000, 20000000},
                {C2Config::LEVEL_AVC_4, 8192, 245760, 20000000},   {C2Config::LEVEL_AVC_4_1, 8192, 245760, 50000000},
                {C2Config::LEVEL_AVC_4_2, 8704, 522240, 50000000}, {C2Config::LEVEL_AVC_5, 22080, 589824, 135000000},
                {C2Config::LEVEL_AVC_5_1, 36864, 983040, 240000000},
        };
        static constexpr Limit kHevc[] = {
                {C2Config::LEVEL_HEVC_MAIN_1, 36864, 552960, 128000},
                {C2Config::LEVEL_HEVC_MAIN_2, 122880, 3686400, 1500000},
                {C2Config::LEVEL_HEVC_MAIN_2_1, 245760, 7372800, 3000000},
                {C2Config::LEVEL_HEVC_MAIN_3, 552960, 16588800, 6000000},
                {C2Config::LEVEL_HEVC_MAIN_3_1, 983040, 33177600, 10000000},
                {C2Config::LEVEL_HEVC_MAIN_4, 2228224, 66846720, 12000000},
                {C2Config::LEVEL_HEVC_MAIN_4_1, 2228224, 133693440, 20000000},
                {C2Config::LEVEL_HEVC_MAIN_5, 8912896, 267386880, 25000000},
                {C2Config::LEVEL_HEVC_MAIN_5_1, 8912896, 534773760, 40000000},
        };
        const uint64_t size = avc ? static_cast<uint64_t>((width + 15) / 16) * ((height + 15) / 16)
                                  : static_cast<uint64_t>(width) * height;
        const double per_second = static_cast<double>(size) * (rate >= 1.f ? rate : 30.f);
        const Limit* const begin = avc ? std::begin(kAvc) : std::begin(kHevc);
        const Limit* const end = avc ? std::end(kAvc) : std::end(kHevc);
        for (const Limit* l = begin; l != end; ++l) {
            if (size <= l->size && per_second <= static_cast<double>(l->per_second) && bitrate <= l->bitrate) return l->level;
        }
        return (end - 1)->level;
    }

    // What depends on other parameters. The framework and the muxer read it back from here.
    void UpdateEncoder() {
        const uint32_t width = Get<uint32_t>(kRawSizeIndex), height = Get<uint32_t>(kRawSizeIndex, 4);
        const uint32_t needed = NeededLevel(codec_.fourcc == kFmtH264, width, height, Get<float>(kFrameRateIndex),
                                            Get<uint32_t>(kBitrateIndex));
        const uint32_t profile[2] = {Get<uint32_t>(kCodedProfileIndex), std::max(requested_level_, needed)};
        Put(kCodedProfileIndex, profile);

        const bool hd = width >= 1280 || height >= 720;
        ColorAspects c = Color(kCodedColorIndex);
        if (c.range != C2Color::RANGE_FULL) c.range = C2Color::RANGE_LIMITED;
        if (c.primaries == 0) c.primaries = hd ? C2Color::PRIMARIES_BT709 : C2Color::PRIMARIES_BT601_525;
        if (c.transfer == 0) c.transfer = C2Color::TRANSFER_170M;
        // These two are what CopyToNv12() can do.
        if (c.matrix != C2Color::MATRIX_BT601 && c.matrix != C2Color::MATRIX_BT709) {
            c.matrix = hd ? C2Color::MATRIX_BT709 : C2Color::MATRIX_BT601;
        }
        Put(kColorIndex, c);
    }

    void AddProfiles() {
        std::vector<uint32_t> profiles, levels;
        const auto range = [&levels](uint32_t first, uint32_t last) {
            for (uint32_t l = first; l <= last; ++l) levels.push_back(l);
        };
        if (codec_.fourcc == kFmtH264) {
            profiles = {C2Config::PROFILE_AVC_CONSTRAINED_BASELINE, C2Config::PROFILE_AVC_BASELINE,
                        C2Config::PROFILE_AVC_MAIN,                 C2Config::PROFILE_AVC_CONSTRAINED_HIGH,
                        C2Config::PROFILE_AVC_PROGRESSIVE_HIGH,     C2Config::PROFILE_AVC_HIGH};
            range(C2Config::LEVEL_AVC_1, C2Config::LEVEL_AVC_5_2);
        } else if (codec_.fourcc == kFmtHevc) {
            profiles = {C2Config::PROFILE_HEVC_MAIN, C2Config::PROFILE_HEVC_MAIN_STILL};
            range(C2Config::LEVEL_HEVC_MAIN_1, C2Config::LEVEL_HEVC_MAIN_5_1);
            range(C2Config::LEVEL_HEVC_HIGH_4, C2Config::LEVEL_HEVC_HIGH_5_1);
        } else {
            profiles = {C2Config::PROFILE_VP9_0};
            range(C2Config::LEVEL_VP9_1, C2Config::LEVEL_VP9_5_1);
        }
        Add(C2_PARAMKEY_PROFILE_LEVEL, kWritable,
            C2StreamProfileLevelInfo::input(0u, static_cast<C2Config::profile_t>(profiles[0]),
                                            static_cast<C2Config::level_t>(levels.back())),
            {{8, 4, ValuesOf(profiles)}, {12, 4, ValuesOf(levels)}});
    }

    // ---- Values ----

    template <typename T>
    static T ReadValue(const uint8_t* param, size_t offset = 0) {
        T v;
        std::memcpy(&v, param + kParamHeaderSize + offset, sizeof(v));
        return v;
    }
    template <typename T>
    T Get(uint32_t index, size_t offset = 0) const {
        return ReadValue<T>(params_.at(index).value.data(), offset);
    }
    template <typename T>
    void Put(uint32_t index, const T& value) {
        Blob& b = params_.at(index).value;
        if (b.size() == kParamHeaderSize + sizeof(T)) std::memcpy(b.data() + kParamHeaderSize, &value, sizeof(T));
    }
    ColorAspects Color(uint32_t index) const {
        return {Get<uint32_t>(index, 0), Get<uint32_t>(index, 4), Get<uint32_t>(index, 8), Get<uint32_t>(index, 12)};
    }

    static void AddFailure(std::vector<ConfigFailure>* failures, ConfigFailure::Reason reason, uint32_t index,
                           uint32_t offset, uint32_t size) {
        ConfigFailure f;
        f.reason = reason;
        f.index = index;
        f.offset = offset;
        f.size = size;
        failures->push_back(std::move(f));
    }

    static bool Allowed(const Field& f, const uint8_t* param) {
        uint32_t v = 0;
        std::memcpy(&v, param + f.offset, sizeof(v));
        switch (f.values.kind) {
            case FieldValues::Kind::kEmpty:
                return true;
            case FieldValues::Kind::kValues:
                return std::find(f.values.values.begin(), f.values.values.end(), static_cast<int64_t>(v)) !=
                       f.values.values.end();
            case FieldValues::Kind::kRange:
                break;
        }
        if (f.values.step == 0) {  // only the float ranges have no step
            float x = 0, min = 0, max = 0;
            std::memcpy(&x, &v, sizeof(x));
            std::memcpy(&min, &f.values.min, sizeof(min));
            std::memcpy(&max, &f.values.max, sizeof(max));
            return x >= min && x <= max;
        }
        const int64_t i = v;
        return i >= f.values.min && i <= f.values.max && (i - f.values.min) % f.values.step == 0;
    }

    // Instead of a hint that is not allowed: the maximum for a rate that is too high, else 0 (no rate, or an
    // unspecified colour, for which UpdateColor() finds a value).
    static uint32_t ReplaceHint(const Field& f, const uint8_t* param) {
        if (f.values.step != 0) return 0;
        float x = 0, max = 0;
        std::memcpy(&x, param + f.offset, sizeof(x));
        std::memcpy(&max, &f.values.max, sizeof(max));
        const float v = std::isfinite(x) && x > max ? max : 0.f;
        uint32_t bits = 0;
        std::memcpy(&bits, &v, sizeof(bits));
        return bits;
    }

    static uint32_t NearestValue(const Field& f, const uint8_t* param, const uint8_t* old) {
        uint32_t v = 0;
        std::memcpy(&v, param + f.offset, sizeof(v));
        if (f.values.kind == FieldValues::Kind::kRange) {
            return static_cast<uint32_t>(std::clamp<int64_t>(v, f.values.min, f.values.max));
        }
        std::memcpy(&v, old + f.offset, sizeof(v));
        return v;
    }

    void Set(Entry& e, const ParamView& p, std::vector<ConfigFailure>* failures) {
        const uint32_t index = e.info.index;
        if (!e.any_size && p.size != e.value.size()) {
            return AddFailure(failures, ConfigFailure::kBadType, index, 0, static_cast<uint32_t>(p.size));
        }
        if ((e.info.attributes & static_cast<uint32_t>(C2ParamDescriptor::IS_READ_ONLY)) != 0) {
            const bool same = p.size == e.value.size() && std::memcmp(p.data, e.value.data(), p.size) == 0;
            if (!same) AddFailure(failures, ConfigFailure::kReadOnly, index, 0, static_cast<uint32_t>(p.size));
            return;
        }
        if (index == kInputSizeIndex) {  // any request is brought into range
            requested_input_size_ = ReadValue<uint32_t>(p.data);
            return UpdateInputSize();
        }
        if (index == C2PortBlockPoolsTuning::output::PARAM_TYPE && p.size < kParamHeaderSize + sizeof(uint64_t)) {
            return AddFailure(failures, ConfigFailure::kBadValue, index, 0, static_cast<uint32_t>(p.size));
        }

        Blob value(p.data, p.data + p.size);
        for (const Field& f : e.fields) {  // a bad field keeps its old value, the others are taken
            if (Allowed(f, p.data)) continue;
            if (f.hint) {
                const uint32_t replacement = ReplaceHint(f, p.data);
                std::memcpy(value.data() + f.offset, &replacement, sizeof(replacement));
                continue;
            }
            if (f.nearest) {
                const uint32_t replacement = NearestValue(f, p.data, e.value.data());
                std::memcpy(value.data() + f.offset, &replacement, sizeof(replacement));
                continue;
            }
            std::memcpy(value.data() + f.offset, e.value.data() + f.offset, f.size);
            AddFailure(failures, ConfigFailure::kBadValue, index, f.offset, f.size);
            failures->back().supported.push_back(f.values);
        }
        e.value = std::move(value);
        if (codec_.encoder) {
            if (index == kCodedProfileIndex) requested_level_ = Get<uint32_t>(kCodedProfileIndex, 4);
            if (index == kSyncRequestIndex && Get<uint32_t>(kSyncRequestIndex) != 0) {
                sync_requested_ = true;
                Put(kSyncRequestIndex, static_cast<uint32_t>(C2_FALSE));
            }
            return UpdateEncoder();
        }

        if (index == kSizeIndex) {
            const uint32_t max_size[2] = {std::max(Get<uint32_t>(kSizeIndex), Get<uint32_t>(kMaxSizeIndex)),
                                          std::max(Get<uint32_t>(kSizeIndex, 4), Get<uint32_t>(kMaxSizeIndex, 4))};
            Put(kMaxSizeIndex, max_size);
            UpdateColor();
        }
        if (index == kSizeIndex || index == kMaxSizeIndex) UpdateInputSize();
        if (index == kDefaultColorIndex) default_color_set_ = true;
        if (index == kDefaultColorIndex || index == kCodedColorIndex) UpdateColor();
        if (index == C2StreamUsageTuning::output::PARAM_TYPE) {
            Put(index, Get<uint64_t>(index) | kGrallocUsageVideoDecoder);
        }
        if (index == C2PortBlockPoolsTuning::output::PARAM_TYPE) pool_chosen_ = true;
    }

    // Keeps the client's rectangle if keep is set and it lies in the picture; else takes the whole picture.
    void UpdateCrop(bool keep) {
        const uint64_t width = Get<uint32_t>(kSizeIndex), height = Get<uint32_t>(kSizeIndex, 4);
        const uint64_t w = Get<uint32_t>(kCropIndex), h = Get<uint32_t>(kCropIndex, 4);
        const uint64_t left = Get<uint32_t>(kCropIndex, 8), top = Get<uint32_t>(kCropIndex, 12);
        if (keep && w != 0 && h != 0 && left + w <= width && top + h <= height) return;
        const uint32_t whole[4] = {static_cast<uint32_t>(width), static_cast<uint32_t>(height), 0, 0};
        Put(kCropIndex, whole);
    }

    void UpdateInputSize() {
        const uint64_t picture = static_cast<uint64_t>(Get<uint32_t>(kMaxSizeIndex)) * Get<uint32_t>(kMaxSizeIndex, 4);
        const uint64_t wanted = std::max<uint64_t>(picture * 3 / 2, requested_input_size_);
        Put(kInputSizeIndex, static_cast<uint32_t>(std::clamp<uint64_t>(wanted, kMinInputSize, kMaxInputSize)));
    }

    // Per field: the stream (driver), then what the client says about the stream, then the default.
    void UpdateColor() {
        const bool hd = Get<uint32_t>(kSizeIndex) >= 1280 || Get<uint32_t>(kSizeIndex, 4) >= 720;
        ColorAspects by_size;
        by_size.range = C2Color::RANGE_LIMITED;
        by_size.primaries = hd ? C2Color::PRIMARIES_BT709 : C2Color::PRIMARIES_BT601_525;
        by_size.transfer = C2Color::TRANSFER_170M;
        by_size.matrix = hd ? C2Color::MATRIX_BT709 : C2Color::MATRIX_BT601;
        if (!default_color_set_) Put(kDefaultColorIndex, by_size);
        const ColorAspects coded = Color(kCodedColorIndex);
        const ColorAspects fallback = Color(kDefaultColorIndex);
        const auto pick = [&](uint32_t ColorAspects::*field) {
            const ColorAspects* const sources[] = {&stream_color_, &coded, &fallback};
            for (const ColorAspects* c : sources) {
                if (c->*field != 0) return c->*field;
            }
            return by_size.*field;
        };
        ColorAspects out;
        out.range = pick(&ColorAspects::range);
        out.primaries = pick(&ColorAspects::primaries);
        out.transfer = pick(&ColorAspects::transfer);
        out.matrix = pick(&ColorAspects::matrix);
        Put(kColorIndex, out);
    }

    const CodecInfo codec_;
    mutable std::mutex mu_;
    std::map<uint32_t, Entry> params_;
    std::vector<uint32_t> order_;
    std::map<uint32_t, std::function<C2StructDescriptor()>> descriptions_;
    std::function<void()> pool_listener_;
    bool pool_chosen_ = false;
    bool default_color_set_ = false;
    uint32_t requested_input_size_ = 0;
    uint32_t requested_level_ = 0;  // encoder
    bool sync_requested_ = false;   // encoder
    ColorAspects stream_color_;
};

// Log lines for what Config() refuses. Each refusal is reported once (an unknown parameter once whatever its value),
// and one object gives at most kMaxLines lines and a last one that says so. Thread-safe.
class RefusalLog {
public:
    static constexpr size_t kMaxLines = 32;

    // interface is nullptr for objects without parameters, which refuse everything.
    std::vector<std::string> Lines(const W737C2Interface* interface, const Blob& request, int32_t status,
                                   const std::vector<ConfigFailure>& failures) {
        std::vector<std::string> out;
        if (status == kC2Ok) return out;
        std::vector<ParamView> params;
        if (!ParseParams(request, &params)) {
            Report(&out, "damaged", Format("config: damaged request of %zu bytes", request.size()));
            return out;
        }
        std::vector<ConfigFailure> all = failures;
        if (interface == nullptr) {
            for (const ParamView& p : params) {
                ConfigFailure f;
                f.reason = ConfigFailure::kBadIndex;
                f.index = p.index;
                f.size = static_cast<uint32_t>(p.size);
                all.push_back(std::move(f));
            }
        }
        for (const ConfigFailure& f : all) {
            const std::string name = interface != nullptr ? interface->NameOf(f.index) : std::string();
            const std::string what =
                    Format("config: refused 0x%08x (%s), %s, offset %u size %u", f.index,
                           name.empty() ? "unknown" : name.c_str(), Reason(f.reason), f.offset, f.size);
            const std::string line = what + ", got " + Value(params, f);
            Report(&out, f.reason == ConfigFailure::kBadIndex ? what : line, line);
        }
        return out;
    }

private:
    static const char* Reason(ConfigFailure::Reason reason) {
        switch (reason) {
            case ConfigFailure::kBadType:
                return "wrong size";
            case ConfigFailure::kBadPort:
                return "wrong port";
            case ConfigFailure::kBadIndex:
                return "not supported";
            case ConfigFailure::kReadOnly:
                return "read-only";
            case ConfigFailure::kMismatch:
                return "mismatch";
            case ConfigFailure::kBadValue:
                return "bad value";
        }
        return "?";
    }

    // The refused field, or the start of the whole parameter.
    static std::string Value(const std::vector<ParamView>& params, const ConfigFailure& f) {
        for (const ParamView& p : params) {
            if (p.index != f.index) continue;
            size_t begin = kParamHeaderSize;
            size_t end = p.size;
            if (f.offset >= kParamHeaderSize && static_cast<size_t>(f.offset) + f.size <= p.size) {
                begin = f.offset;
                end = begin + f.size;
            }
            constexpr size_t kMaxBytes = 16;
            std::string text;
            for (size_t i = begin; i + 4 <= end && i < begin + kMaxBytes; i += 4) {
                uint32_t word = 0;
                std::memcpy(&word, p.data + i, sizeof(word));
                if (!text.empty()) text += ' ';
                text += Format("0x%x", word);
            }
            if (end - begin > kMaxBytes) text += " ...";
            return text.empty() ? "nothing" : text;
        }
        return "nothing";
    }

    void Report(std::vector<std::string>* out, const std::string& key, const std::string& line) {
        const std::lock_guard<std::mutex> lock(mu_);
        if (seen_.size() > kMaxLines || !seen_.insert(key).second) return;
        out->push_back(seen_.size() <= kMaxLines ? line : "config: more refusals, not logged");
    }

    std::mutex mu_;
    std::set<std::string> seen_;
};

}  // namespace w737::codec2
