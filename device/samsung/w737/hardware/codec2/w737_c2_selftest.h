// SPDX-License-Identifier: Apache-2.0
// Checks of the Codec2 parameters and of the component against models of the driver and of the client's buffer
// allocator. No Binder. Run by the service (--self-test) and by w737_codec2_test.cpp under the sanitizers.
#pragma once

#include <sys/eventfd.h>
#include <sys/mman.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "w737_c2_component.h"
#include "w737_c2_interface.h"
#include "w737_c2_params.h"
#include "w737_codec2_selftest.h"
#include "w737_venus_fake.h"
#include "w737_venus_vectors.h"

namespace w737::codec2::selftest {

// ---- Indices: what Android 16 QPR2 has compiled in ----

static_assert(C2ApiFeaturesSetting::PARAM_TYPE == 0xA0000801u);
static_assert(C2ComponentNameSetting::PARAM_TYPE == 0xA0010802u);
static_assert(C2ComponentAliasesSetting::PARAM_TYPE == 0xA0010803u);
static_assert(C2ComponentKindSetting::PARAM_TYPE == 0xA0000804u);
static_assert(C2ComponentDomainSetting::PARAM_TYPE == 0xA0000805u);
static_assert(C2ComponentAttributesSetting::PARAM_TYPE == 0xA0000806u);
static_assert(C2PortMediaTypeSetting::input::PARAM_TYPE == 0x8001080Cu);
static_assert(C2PortMediaTypeSetting::output::PARAM_TYPE == 0x9001080Cu);
static_assert(C2StreamBufferTypeSetting::input::PARAM_TYPE == 0x8200081Bu);
static_assert(C2StreamBufferTypeSetting::output::PARAM_TYPE == 0x9200081Bu);
static_assert(C2PortAllocatorsTuning::input::PARAM_TYPE == 0x40010819u);
static_assert(C2PortAllocatorsTuning::output::PARAM_TYPE == 0x50010819u);
static_assert(C2PortSurfaceAllocatorTuning::output::PARAM_TYPE == 0x50004012u);
static_assert(C2PortBlockPoolsTuning::output::PARAM_TYPE == 0x5001081Au);
static_assert(C2PortReorderBufferDepthTuning::output::PARAM_TYPE == 0x50000811u);
static_assert(C2PortReorderKeySetting::output::PARAM_TYPE == 0x90000812u);
static_assert(C2SubscribedParamIndicesTuning::PARAM_TYPE == 0x60010814u);
static_assert(C2StreamUsageTuning::input::PARAM_TYPE == 0x4200081Cu);
static_assert(C2StreamUsageTuning::output::PARAM_TYPE == 0x5200081Cu);
static_assert(C2StreamMaxBufferSizeInfo::input::PARAM_TYPE == 0xC200081Eu);
static_assert(C2SecureModeTuning::PARAM_TYPE == 0x60000825u);
static_assert(C2StreamProfileLevelInfo::input::PARAM_TYPE == 0xC2000808u);
static_assert(C2StreamPictureSizeInfo::output::PARAM_TYPE == 0xD2001800u);
static_assert(C2StreamMaxPictureSizeTuning::output::PARAM_TYPE == 0x52002003u);
static_assert(C2StreamCropRectInfo::output::PARAM_TYPE == 0xD2001801u);
static_assert(C2StreamPixelFormatInfo::output::PARAM_TYPE == 0xD2001802u);
static_assert(C2StreamFrameRateInfo::output::PARAM_TYPE == 0xD2002000u);
static_assert(C2OperatingRateTuning::PARAM_TYPE == 0x60000823u);
static_assert(C2RealTimePriorityTuning::PARAM_TYPE == 0x60000824u);
static_assert(C2StreamColorAspectsTuning::output::PARAM_TYPE == 0x5200180Bu);
static_assert(C2StreamColorAspectsInfo::input::PARAM_TYPE == 0xC2001809u);
static_assert(C2StreamColorAspectsInfo::output::PARAM_TYPE == 0xD2001809u);
static_assert(C2StreamPixelAspectRatioInfo::output::PARAM_TYPE == 0xD2001804u);
static_assert(C2GlobalLowLatencyModeTuning::PARAM_TYPE == 0x60004013u);
static_assert(C2PortSuggestedBufferCountTuning::output::PARAM_TYPE == 0x50010815u);
static_assert(C2StoreFlexiblePixelFormatDescriptorsInfo::PARAM_TYPE == 0xE0014005u);
static_assert(C2PortActualDelayTuning::input::PARAM_TYPE == 0x4000080Eu);
static_assert(C2PortActualDelayTuning::output::PARAM_TYPE == 0x5000080Eu);
static_assert(C2ActualPipelineDelayTuning::PARAM_TYPE == 0x6000080Eu);
static_assert(kRangeInfoIndex == 0xE0000000u && kRectInfoIndex == 0xE0000001u);

// ---- Status codes ----

inline void TestStatus() {
    // Against the numbers in the framework's C2.h, and against the numbers that Android 16 has compiled in.
    const struct {
        int32_t ours, c2, number;
    } codes[] = {
            {kC2Ok, C2_OK, 0},
            {kC2BadValue, C2_BAD_VALUE, 22},
            {kC2BadIndex, C2_BAD_INDEX, 6},
            {kC2CannotDo, C2_CANNOT_DO, 95},
            {kC2Duplicate, C2_DUPLICATE, 17},
            {kC2NotFound, C2_NOT_FOUND, 2},
            {kC2BadState, C2_BAD_STATE, 1},
            {kC2Blocking, C2_BLOCKING, 11},
            {kC2Canceled, C2_CANCELED, 4},
            {kC2NoMemory, C2_NO_MEMORY, 12},
            {kC2Refused, C2_REFUSED, 13},
            {kC2TimedOut, C2_TIMED_OUT, 110},
            {kC2Omitted, C2_OMITTED, 38},
            {kC2Corrupted, C2_CORRUPTED, 14},
            {kC2NoInit, C2_NO_INIT, 19},
    };
    for (const auto& c : codes) CHECK(c.ours == c.c2 && c.ours == c.number);
    CHECK(StatusText(C2_BAD_INDEX) == "BAD_INDEX (6)" && StatusText(C2_BLOCKING) == "BLOCKING (11)");
    CHECK(StatusText(-75) == "unknown (-75)");

    using Result = BufferAllocator::Result;
    CHECK(BufferAllocator::FromStatus(C2_BLOCKING) == Result::kBlocking);
    CHECK(BufferAllocator::FromStatus(C2_CANCELED) == Result::kBlocking);
    CHECK(BufferAllocator::FromStatus(C2_BAD_STATE) == Result::kDead);
    CHECK(BufferAllocator::FromStatus(C2_NO_MEMORY) == Result::kFailed);
    CHECK(BufferAllocator::FromStatus(C2_CORRUPTED) == Result::kFailed);
}

// ---- Parameters ----

inline Blob One(const C2Param& p) {
    Blob b;
    AppendParam(&b, p);
    return b;
}

inline void TestParams() {
    const C2StreamPictureSizeInfo::output size(0u, 1920u, 1080u);
    const C2PortActualDelayTuning::output delay(7u);  // 12 bytes, so padding follows
    Blob blob;
    AppendParam(&blob, delay);
    AppendParam(&blob, size);
    CHECK(blob.size() == 32);
    std::vector<ParamView> views;
    CHECK(ParseParams(blob, &views) && views.size() == 2);
    CHECK(views[0].index == 0x5000080Eu && views[0].size == 12 && views[1].index == 0xD2001800u && views[1].size == 16);
    CHECK(ParseParams({}, &views) && views.empty());
    Blob cut = blob;
    cut.resize(28);
    CHECK(!ParseParams(cut, &views));
    cut.resize(12);  // the padding belongs to the format
    CHECK(!ParseParams(cut, &views));
    Blob bad = blob;
    bad[0] = 4;
    CHECK(!ParseParams(bad, &views));
    bad[0] = 0xF0;
    CHECK(!ParseParams(bad, &views));

    const Blob range = EncodeRange({16, 1234});
    const Blob rect = EncodeRect({2, 4, 640, 360});
    CHECK(range.size() == 16 && rect.size() == 24);
    CHECK((range == Blob{16, 0, 0, 0, 0, 0, 0, 0xE0, 16, 0, 0, 0, 0xD2, 4, 0, 0}));
    RangeInfo range_out;
    RectInfo rect_out;
    CHECK(DecodeRange(range, &range_out) && range_out.offset == 16 && range_out.length == 1234);
    CHECK(DecodeRect(rect, &rect_out) && rect_out.left == 2 && rect_out.top == 4);
    CHECK(rect_out.width == 640 && rect_out.height == 360);
    CHECK(!DecodeRange(rect, &range_out) && !DecodeRect({1, 2, 3}, &rect_out));

    CHECK(GrallocUsageFromC2(0) == kGrallocUsageVideoDecoder);
    CHECK(GrallocUsageFromC2(1u | 4u | (1u << 8) | (1u << 11)) == (0x33u | (1u << 8) | (1u << 11) | (1u << 22)));
    CHECK(GrallocUsageFromC2(2u | 8u | (1u << 14)) == kGrallocUsageVideoDecoder);
}

template <typename T>
T QueryOne(const W737C2Interface& i, uint32_t index, size_t offset = 0) {
    Blob out;
    CHECK(i.Query({static_cast<int32_t>(index)}, &out) == kC2Ok);
    CHECK(out.size() >= kParamHeaderSize + offset + sizeof(T));
    T v;
    std::memcpy(&v, out.data() + kParamHeaderSize + offset, sizeof(v));
    return v;
}
inline int32_t ConfigOne(W737C2Interface& i, const C2Param& p, std::vector<ConfigFailure>* failures = nullptr) {
    std::vector<ConfigFailure> local;
    Blob out;
    const int32_t rc = i.Config(One(p), &out, failures != nullptr ? failures : &local);
    if (rc != kC2BadIndex) CHECK(out.size() == One(p).size());  // the client gets every value back
    return rc;
}

inline void TestInterface() {
    constexpr uint32_t kColor = C2StreamColorAspectsInfo::output::PARAM_TYPE;
    for (const CodecInfo& codec : kCodecs) {
        W737C2Interface i(codec);
        const std::vector<ParamInfo> params = i.SupportedParams(0, UINT32_MAX);
        CHECK(params.size() == 32);
        std::set<std::string> names;
        std::vector<int32_t> all;
        for (const ParamInfo& p : params) {
            CHECK(names.insert(p.name).second);
            all.push_back(static_cast<int32_t>(p.index));
            StructInfo s;
            CHECK(i.Describe(C2Param::CoreIndex(p.index).coreIndex(), &s) && !s.fields.empty());
            CHECK(s.core_index == C2Param::CoreIndex(p.index).coreIndex());
            for (const uint32_t d : p.dependencies) {
                CHECK(std::any_of(params.begin(), params.end(), [d](const ParamInfo& q) { return q.index == d; }));
            }
        }
        CHECK(i.SupportedParams(3, 4).size() == 4 && i.SupportedParams(3, 4)[0].index == params[3].index);
        CHECK(i.SupportedParams(1000, 4).empty());
        Blob everything;
        CHECK(i.Query(all, &everything) == kC2Ok);
        std::vector<ParamView> views;
        CHECK(ParseParams(everything, &views) && views.size() == params.size());
        for (size_t k = 0; k < views.size(); ++k) CHECK(views[k].index == params[k].index);

        // Unknown parameters do not hide the others.
        Blob some;
        CHECK(i.Query({static_cast<int32_t>(C2PortSurfaceAllocatorTuning::output::PARAM_TYPE),
                       static_cast<int32_t>(C2ComponentKindSetting::PARAM_TYPE)},
                      &some) == kC2BadIndex);
        CHECK(ParseParams(some, &views) && views.size() == 1 && views[0].index == C2ComponentKindSetting::PARAM_TYPE);
        CHECK(QueryOne<uint32_t>(i, C2ComponentKindSetting::PARAM_TYPE) == C2Component::KIND_DECODER);
        CHECK(QueryOne<uint32_t>(i, C2PortAllocatorsTuning::input::PARAM_TYPE) == 19);
        CHECK(QueryOne<uint32_t>(i, C2PortAllocatorsTuning::output::PARAM_TYPE) == 17);
        CHECK(QueryOne<uint32_t>(i, C2PortActualDelayTuning::output::PARAM_TYPE) == codec.initial_delay);
        some.clear();
        CHECK(i.Query({static_cast<int32_t>(C2PortMediaTypeSetting::input::PARAM_TYPE)}, &some) == kC2Ok);
        CHECK(std::string(reinterpret_cast<const char*>(some.data() + 8)) == codec.media_type);

        // What MediaCodecList does: all profiles, then the levels of each. Field ids as the framework makes them.
        C2StreamProfileLevelInfo::input pl(0u);
        const C2ParamField profile_field(&pl, &pl.profile);
        const C2ParamField level_field(&pl, &pl.level);
        CHECK(_C2ParamInspector::Offset(profile_field) == 8 && _C2ParamInspector::Offset(level_field) == 12);
        FieldValues profiles, levels;
        CHECK(i.SupportedValues(pl.index(), 8, 4, &profiles) == kC2Ok);
        CHECK(profiles.kind == FieldValues::Kind::kValues);
        const bool avc = codec.fourcc == kFmtH264;
        const bool hevc = codec.fourcc == kFmtHevc;
        CHECK(profiles.values.size() == (avc ? 6u : (hevc ? 2u : 1u)));
        for (const int64_t profile : profiles.values) {
            pl.profile = static_cast<C2Config::profile_t>(profile);
            pl.level = C2Config::LEVEL_UNUSED;
            std::vector<ConfigFailure> failures;
            CHECK(ConfigOne(i, pl, &failures) == kC2BadValue && failures.size() == 1 && failures[0].offset == 12);
            CHECK(QueryOne<uint32_t>(i, pl.index()) == static_cast<uint32_t>(profile));
            CHECK(i.SupportedValues(pl.index(), 12, 4, &levels) == kC2Ok && !levels.values.empty());
        }
        CHECK(levels.values.back() == (avc    ? C2Config::LEVEL_AVC_5_2
                                       : hevc ? C2Config::LEVEL_HEVC_HIGH_5_1
                                              : C2Config::LEVEL_VP9_5_1));
        pl.profile = hevc ? C2Config::PROFILE_HEVC_MAIN_10 : C2Config::PROFILE_VP9_2;
        pl.level = static_cast<C2Config::level_t>(levels.values.back());
        const uint32_t before = QueryOne<uint32_t>(i, pl.index());
        CHECK(ConfigOne(i, pl) == kC2BadValue && QueryOne<uint32_t>(i, pl.index()) == before);
        FieldValues format;
        CHECK(i.SupportedValues(C2StreamPixelFormatInfo::output::PARAM_TYPE, 8, 4, &format) == kC2Ok);
        CHECK((format.values == std::vector<int64_t>{0x23, 0x22}));
        CHECK(i.SupportedValues(0x12345678u, 8, 4, &format) == kC2BadIndex);
        CHECK(i.SupportedValues(pl.index(), 9, 4, &format) == kC2NotFound);
        constexpr uint32_t kFormat = C2StreamPixelFormatInfo::output::PARAM_TYPE;
        CHECK(QueryOne<uint32_t>(i, kFormat) == 0x23);
        CHECK(ConfigOne(i, C2StreamPixelFormatInfo::output(0u, 0x22u)) == kC2Ok);
        CHECK(QueryOne<uint32_t>(i, kFormat) == 0x22);
        CHECK(ConfigOne(i, C2StreamPixelFormatInfo::output(0u, 0x36u)) == kC2BadValue);
        CHECK(QueryOne<uint32_t>(i, kFormat) == 0x22);
        CHECK(ConfigOne(i, C2StreamPixelFormatInfo::output(0u, 0x23u)) == kC2Ok);
        CHECK(QueryOne<uint32_t>(i, kFormat) == 0x23);

        // Read-only parameters accept only their own value.
        std::vector<ConfigFailure> failures;
        CHECK(ConfigOne(i, C2PortActualDelayTuning::input(4u)) == kC2Ok);
        CHECK(ConfigOne(i, C2PortActualDelayTuning::input(5u), &failures) == kC2BadValue);
        CHECK(failures.size() == 1 && failures[0].reason == ConfigFailure::kReadOnly);
        CHECK(ConfigOne(i, C2SecureModeTuning(C2Config::SM_UNPROTECTED)) == kC2BadIndex);
        CHECK(ConfigOne(i, C2StreamFrameRateInfo::output(0u, 59.94f)) == kC2Ok);
        CHECK(QueryOne<float>(i, C2StreamFrameRateInfo::output::PARAM_TYPE) == 59.94f);

        // Size, and what follows from it.
        CHECK(QueryOne<uint32_t>(i, kColor, 4) == C2Color::PRIMARIES_BT601_525);
        CHECK(QueryOne<uint32_t>(i, C2StreamMaxBufferSizeInfo::input::PARAM_TYPE) == (2u << 20));
        CHECK(ConfigOne(i, C2StreamPictureSizeInfo::output(0u, 1920u, 1080u)) == kC2Ok);
        CHECK(QueryOne<uint32_t>(i, C2StreamMaxPictureSizeTuning::output::PARAM_TYPE, 4) == 1080);
        CHECK(QueryOne<uint32_t>(i, C2StreamMaxBufferSizeInfo::input::PARAM_TYPE) == 1920 * 1080 * 3 / 2);
        CHECK(QueryOne<uint32_t>(i, kColor, 0) == C2Color::RANGE_LIMITED);
        CHECK(QueryOne<uint32_t>(i, kColor, 4) == C2Color::PRIMARIES_BT709);
        CHECK(QueryOne<uint32_t>(i, kColor, 12) == C2Color::MATRIX_BT709);
        CHECK(ConfigOne(i, C2StreamMaxBufferSizeInfo::input(0u, 100u)) == kC2Ok);
        CHECK(QueryOne<uint32_t>(i, C2StreamMaxBufferSizeInfo::input::PARAM_TYPE) == 1920 * 1080 * 3 / 2);
        CHECK(ConfigOne(i, C2StreamMaxBufferSizeInfo::input(0u, 100u << 20)) == kC2Ok);
        CHECK(QueryOne<uint32_t>(i, C2StreamMaxBufferSizeInfo::input::PARAM_TYPE) == (8u << 20));
        failures.clear();
        CHECK(ConfigOne(i, C2StreamPictureSizeInfo::output(0u, 5000u, 720u), &failures) == kC2BadValue);
        CHECK(failures.size() == 1 && failures[0].offset == 8 && failures[0].supported.size() == 1);
        CHECK(i.PictureSize() == std::make_pair(1920u, 720u));
        CHECK(ConfigOne(i, C2StreamPictureSizeInfo::output(0u, 97u, 720u)) == kC2BadValue);

        // Colours: stream, then coded, then default.
        CHECK(ConfigOne(i, C2StreamColorAspectsTuning::output(0u, C2Color::RANGE_LIMITED, C2Color::PRIMARIES_BT2020,
                                                              C2Color::TRANSFER_170M, C2Color::MATRIX_BT2020)) == kC2Ok);
        CHECK(QueryOne<uint32_t>(i, kColor, 4) == C2Color::PRIMARIES_BT2020);
        CHECK(ConfigOne(i, C2StreamColorAspectsInfo::input(0u, C2Color::RANGE_UNSPECIFIED, C2Color::PRIMARIES_BT601_625,
                                                           C2Color::TRANSFER_UNSPECIFIED, C2Color::MATRIX_BT601)) ==
              kC2Ok);
        CHECK(QueryOne<uint32_t>(i, kColor, 4) == C2Color::PRIMARIES_BT601_625);
        CHECK(QueryOne<uint32_t>(i, kColor, 0) == C2Color::RANGE_LIMITED);
        CaptureFormat f;
        f.frame.crop_width = 640;
        f.frame.crop_height = 360;
        f.frame.colorspace = V4L2_COLORSPACE_REC709;
        f.frame.quantization = V4L2_QUANTIZATION_FULL_RANGE;
        f.min_buffers = 40;
        const Blob update = i.OnStreamFormat(f);
        CHECK(ParseParams(update, &views) && views.size() == 3);
        CHECK(views[0].index == C2StreamPictureSizeInfo::output::PARAM_TYPE && views[2].index == kColor);
        CHECK(QueryOne<uint32_t>(i, C2PortActualDelayTuning::output::PARAM_TYPE) == 24);
        CHECK(QueryOne<uint32_t>(i, kColor, 0) == C2Color::RANGE_FULL);
        CHECK(QueryOne<uint32_t>(i, kColor, 4) == C2Color::PRIMARIES_BT709);
        CHECK(i.PictureSize() == std::make_pair(640u, 360u));

        // Usage, pools and lists of any length.
        CHECK(ConfigOne(i, C2StreamUsageTuning::output(0u, static_cast<uint64_t>(1u << 8))) == kC2Ok);
        CHECK(QueryOne<uint64_t>(i, C2StreamUsageTuning::output::PARAM_TYPE) == ((1u << 8) | (1u << 22)));
        int calls = 0;
        i.SetPoolListener([&calls] { ++calls; });
        uint64_t pool = 0;
        CHECK(!i.OutputPool(&pool));
        const auto pools = C2PortBlockPoolsTuning::output::AllocUnique(1u);
        pools->m.values[0] = 21;
        CHECK(ConfigOne(i, *pools) == kC2Ok && calls == 1 && i.OutputPool(&pool) && pool == 21);
        const auto subscribed = C2SubscribedParamIndicesTuning::AllocUnique(3u);
        for (int k = 0; k < 3; ++k) subscribed->m.values[k] = params[static_cast<size_t>(k)].index;
        CHECK(ConfigOne(i, *subscribed) == kC2Ok);
        Blob out;
        CHECK(i.Config({1, 2, 3}, &out, &failures) == kC2BadValue);
        i.Reset();
        CHECK(!i.OutputPool(&pool) && i.PictureSize() == std::make_pair(320u, 240u));
    }
    CHECK(FindCodec("c2.v4l2.vp9.decoder") == &kCodecs[2] && FindCodec("c2.v4l2.av1.decoder") == nullptr);
}

// The first thing in CCodecBufferChannel::start(). It goes on only with OK, or with BAD_INDEX if the first three are
// there. We have no secure mode.
inline void TestStartQuery() {
    for (const CodecInfo& codec : kCodecs) {
        const W737C2Interface i(codec);
        const std::vector<uint32_t> asked = {
                C2StreamBufferTypeSetting::input::PARAM_TYPE,       C2StreamBufferTypeSetting::output::PARAM_TYPE,
                C2ComponentKindSetting::PARAM_TYPE,                 C2PortReorderBufferDepthTuning::output::PARAM_TYPE,
                C2PortReorderKeySetting::output::PARAM_TYPE,        C2PortActualDelayTuning::input::PARAM_TYPE,
                C2ActualPipelineDelayTuning::PARAM_TYPE,            C2PortActualDelayTuning::output::PARAM_TYPE,
                C2SecureModeTuning::PARAM_TYPE};
        Blob out;
        CHECK(i.Query(std::vector<int32_t>(asked.begin(), asked.end()), &out) == static_cast<int32_t>(C2_BAD_INDEX));
        std::vector<ParamView> views;
        CHECK(ParseParams(out, &views) && views.size() == asked.size() - 1);
        for (size_t k = 0; k < views.size(); ++k) CHECK(views[k].index == asked[k]);
    }
}

inline void TestCrop() {
    constexpr uint32_t kCrop = C2StreamCropRectInfo::output::PARAM_TYPE;
    W737C2Interface i(kCodecs[0]);
    const auto is = [&i](uint32_t width, uint32_t height, uint32_t left, uint32_t top) {
        return QueryOne<uint32_t>(i, kCrop, 0) == width && QueryOne<uint32_t>(i, kCrop, 4) == height &&
               QueryOne<uint32_t>(i, kCrop, 8) == left && QueryOne<uint32_t>(i, kCrop, 12) == top;
    };
    CHECK(is(320, 240, 0, 0));
    CHECK(ConfigOne(i, C2StreamPictureSizeInfo::output(0u, 1280u, 720u)) == kC2Ok && is(1280, 720, 0, 0));

    // The client's own rectangle, before the size in the same request.
    Blob request;
    AppendParam(&request, C2StreamCropRectInfo::output(0u, C2Rect(1920u, 1080u).at(0u, 4u)));
    AppendParam(&request, C2StreamPictureSizeInfo::output(0u, 1920u, 1088u));
    Blob out;
    std::vector<ConfigFailure> failures;
    CHECK(i.Config(request, &out, &failures) == kC2Ok && failures.empty() && is(1920, 1080, 0, 4));
    // Alone. One that is empty or does not fit gives the whole picture.
    CHECK(ConfigOne(i, C2StreamCropRectInfo::output(0u, C2Rect(640u, 360u).at(8u, 16u))) == kC2Ok);
    CHECK(is(640, 360, 8, 16));
    CHECK(ConfigOne(i, C2StreamFrameRateInfo::output(0u, 25.f)) == kC2Ok && is(640, 360, 8, 16));
    CHECK(ConfigOne(i, C2StreamCropRectInfo::output(0u, C2Rect(1920u, 1080u).at(2u, 0u))) == kC2Ok);
    CHECK(is(1920, 1088, 0, 0));
    CHECK(ConfigOne(i, C2StreamCropRectInfo::output(0u, C2Rect(16u, 16u).at(UINT32_MAX, 0u))) == kC2Ok);
    CHECK(is(1920, 1088, 0, 0));
    CHECK(ConfigOne(i, C2StreamCropRectInfo::output(0u, C2Rect(0u, 0u))) == kC2Ok && is(1920, 1088, 0, 0));
    // A new size without a rectangle.
    CHECK(ConfigOne(i, C2StreamCropRectInfo::output(0u, C2Rect(640u, 360u))) == kC2Ok && is(640, 360, 0, 0));
    CHECK(ConfigOne(i, C2StreamPictureSizeInfo::output(0u, 1280u, 720u)) == kC2Ok && is(1280, 720, 0, 0));
    // The stream decides in the end.
    CaptureFormat f;
    f.frame.crop_width = 1916;
    f.frame.crop_height = 1080;
    f.frame.crop_left = 4;
    f.frame.crop_top = 2;
    f.min_buffers = 6;
    i.OnStreamFormat(f);
    CHECK(is(1916, 1080, 4, 2) && i.PictureSize() == std::make_pair(1916u, 1080u));
}

// What MediaCodec.configure() sends for a 720p stream with a surface. One refused value makes it fail.
inline void TestSurfaceRequest() {
    for (const CodecInfo& codec : kCodecs) {
        W737C2Interface i(codec);
        Blob request;
        AppendParam(&request, C2StreamPictureSizeInfo::output(0u, 1280u, 720u));
        AppendParam(&request, C2StreamMaxPictureSizeTuning::output(0u, 1280u, 720u));
        AppendParam(&request, C2StreamMaxBufferSizeInfo::input(0u, 345600u));
        AppendParam(&request, C2StreamFrameRateInfo::output(0u, 23.932404f));
        AppendParam(&request, C2OperatingRateTuning(32767.f));
        AppendParam(&request, C2RealTimePriorityTuning(0));
        AppendParam(&request, C2StreamColorAspectsTuning::output(0u, C2Color::RANGE_LIMITED, C2Color::PRIMARIES_BT709,
                                                                 C2Color::TRANSFER_170M, C2Color::MATRIX_BT709));
        AppendParam(&request, C2StreamPixelFormatInfo::output(0u, kPixelFormatImplDefined));
        Blob out;
        std::vector<ConfigFailure> failures;
        CHECK(i.Config(request, &out, &failures) == kC2Ok && failures.empty() && out.size() == request.size());
        CHECK(i.PictureSize() == std::make_pair(1280u, 720u));
    }
}

// Hints with strange values must not make configure() fail. Real limits of the hardware still do.
inline void TestHints() {
    constexpr float kInf = std::numeric_limits<float>::infinity();
    constexpr float kNan = std::numeric_limits<float>::quiet_NaN();
    const auto accept = [](W737C2Interface& i, const C2Param& p) {
        std::vector<ConfigFailure> failures;
        CHECK(ConfigOne(i, p, &failures) == kC2Ok && failures.empty());
    };
    for (const CodecInfo& codec : kCodecs) {
        W737C2Interface i(codec);
        const std::pair<float, float> operating[] = {{32767.f, 1000.f}, {1000.f, 1000.f}, {120.f, 120.f}, {0.f, 0.f},
                                                     {-1.f, 0.f},       {kInf, 0.f},      {-kInf, 0.f},   {kNan, 0.f}};
        for (const auto& [asked, used] : operating) {
            accept(i, C2OperatingRateTuning(asked));
            CHECK(QueryOne<float>(i, C2OperatingRateTuning::PARAM_TYPE) == used);
        }
        const std::pair<float, float> frame[] = {
                {1000.f, 240.f}, {23.976f, 23.976f}, {-1.f, 0.f}, {kInf, 0.f}, {kNan, 0.f}};
        for (const auto& [asked, used] : frame) {
            accept(i, C2StreamFrameRateInfo::output(0u, asked));
            CHECK(QueryOne<float>(i, C2StreamFrameRateInfo::output::PARAM_TYPE) == used);
        }
        for (const int32_t priority : {INT32_MIN, -1, 0, 1, INT32_MAX}) {
            accept(i, C2RealTimePriorityTuning(priority));
            CHECK(QueryOne<int32_t>(i, C2RealTimePriorityTuning::PARAM_TYPE) == priority);
        }

        // A colour that does not exist counts as unspecified; the other fields are kept.
        constexpr uint32_t kColor = C2StreamColorAspectsInfo::output::PARAM_TYPE;
        accept(i, C2StreamPictureSizeInfo::output(0u, 1280u, 720u));
        accept(i, C2StreamColorAspectsTuning::output(0u, static_cast<C2Color::range_t>(1000),
                                                     C2Color::PRIMARIES_BT2020, static_cast<C2Color::transfer_t>(1000),
                                                     static_cast<C2Color::matrix_t>(UINT32_MAX)));
        CHECK(QueryOne<uint32_t>(i, C2StreamColorAspectsTuning::output::PARAM_TYPE, 0) == C2Color::RANGE_UNSPECIFIED);
        CHECK(QueryOne<uint32_t>(i, kColor, 0) == C2Color::RANGE_LIMITED);
        CHECK(QueryOne<uint32_t>(i, kColor, 4) == C2Color::PRIMARIES_BT2020);
        CHECK(QueryOne<uint32_t>(i, kColor, 8) == C2Color::TRANSFER_170M);
        CHECK(QueryOne<uint32_t>(i, kColor, 12) == C2Color::MATRIX_BT709);
        accept(i, C2StreamColorAspectsInfo::input(0u, C2Color::RANGE_FULL, static_cast<C2Color::primaries_t>(1000),
                                                  C2Color::TRANSFER_UNSPECIFIED, C2Color::MATRIX_UNSPECIFIED));
        CHECK(QueryOne<uint32_t>(i, kColor, 0) == C2Color::RANGE_FULL);
        CHECK(QueryOne<uint32_t>(i, kColor, 4) == C2Color::PRIMARIES_BT2020);

        CHECK(ConfigOne(i, C2StreamPictureSizeInfo::output(0u, 94u, 720u)) == kC2BadValue);
        CHECK(ConfigOne(i, C2StreamPictureSizeInfo::output(0u, 1280u, 4098u)) == kC2BadValue);
        CHECK(ConfigOne(i, C2StreamPixelFormatInfo::output(0u, 0x36u)) == kC2BadValue);
        C2StreamProfileLevelInfo::input pl(0u);
        const uint32_t level = QueryOne<uint32_t>(i, pl.index(), 4);
        for (const C2Config::profile_t profile : {C2Config::PROFILE_AVC_HIGH_10, C2Config::PROFILE_HEVC_MAIN_10,
                                                  C2Config::PROFILE_VP9_1, C2Config::PROFILE_VP9_2,
                                                  C2Config::PROFILE_VP9_3}) {
            pl.profile = profile;
            pl.level = static_cast<C2Config::level_t>(level);
            CHECK(ConfigOne(i, pl) == kC2BadValue);
        }
    }
}

inline void TestRefusalLog() {
    W737C2Interface i(kCodecs[0]);
    RefusalLog log;
    const auto config = [&](const Blob& request) {
        Blob out;
        std::vector<ConfigFailure> failures;
        const int32_t status = i.Config(request, &out, &failures);
        return log.Lines(&i, request, status, failures);
    };
    using Strings = std::vector<std::string>;
    CHECK(config(One(C2StreamPixelFormatInfo::output(0u, 0x22u))).empty());
    const Blob p010 = One(C2StreamPixelFormatInfo::output(0u, 0x36u));
    CHECK((config(p010) == Strings{std::string("config: refused 0xd2001802 (") + C2_PARAMKEY_PIXEL_FORMAT +
                                   "), bad value, offset 8 size 4, got 0x36"}));
    CHECK(config(p010).empty());  // only once
    CHECK(config(One(C2StreamPixelFormatInfo::output(0u, 0x1u))).size() == 1);
    CHECK((config(One(C2PortActualDelayTuning::input(5u))) ==
           Strings{std::string("config: refused 0x4000080e (") + C2_PARAMKEY_INPUT_DELAY +
                   "), read-only, offset 0 size 12, got 0x5"}));
    CHECK((config(One(C2SecureModeTuning(C2Config::SM_UNPROTECTED))) ==
           Strings{"config: refused 0x60000825 (unknown), not supported, offset 0 size 12, got 0x0"}));
    CHECK(config(One(C2SecureModeTuning(C2Config::SM_READ_PROTECTED))).empty());
    CHECK((config({1, 2, 3}) == Strings{"config: damaged request of 3 bytes"}));

    // A list is cut, and the number of lines is limited.
    const auto list = C2PortBlockPoolsTuning::output::AllocUnique(3u);
    for (int k = 0; k < 3; ++k) list->m.values[k] = 7;
    RefusalLog store;
    CHECK((store.Lines(nullptr, One(*list), kC2BadIndex, {}) ==
           Strings{"config: refused 0x5001081a (unknown), not supported, offset 0 size 32, got 0x7 0x0 0x7 0x0 ..."}));
    CHECK(store.Lines(nullptr, {}, kC2Ok, {}).empty());
    RefusalLog busy;
    size_t lines = 0;
    std::string last;
    for (uint32_t v = 0; v < 200; ++v) {
        const Blob request = One(C2StreamPixelFormatInfo::output(0u, 0x1000u + v));
        Blob out;
        std::vector<ConfigFailure> failures;
        const int32_t status = i.Config(request, &out, &failures);
        for (const std::string& line : busy.Lines(&i, request, status, failures)) {
            ++lines;
            last = line;
        }
    }
    CHECK(lines == RefusalLog::kMaxLines + 1 && last == "config: more refusals, not logged");
}

// ---- Models of the client ----

using Clock = std::chrono::steady_clock;

class FakeHwBuffer : public HwBuffer {
public:
    FakeHwBuffer(FakeVenus& ops, uint64_t id, std::shared_ptr<std::vector<uint8_t>> memory)
        : ops_(ops), id_(id), memory_(std::move(memory)), fd_(ops.AddDmaBuf(memory_)) {}
    ~FakeHwBuffer() override { ops_.Close(fd_); }
    uint64_t id() const override { return id_; }
    int dmabuf_fd() const override { return fd_; }
    uint64_t size() const override { return memory_->size(); }
    const std::vector<uint8_t>& memory() const { return *memory_; }

private:
    FakeVenus& ops_;
    const uint64_t id_;
    const std::shared_ptr<std::vector<uint8_t>> memory_;
    const int fd_;
};

// Stands for a picture that was checked and given back.
class SeenBuffer : public HwBuffer {
public:
    uint64_t id() const override { return 0; }
    int dmabuf_fd() const override { return -1; }
    uint64_t size() const override { return 0; }
};

// GraphicsTracker of the framework: a pipe holds one byte for every buffer that may be allocated.
class FakeIgba : public BufferAllocator {
public:
    FakeIgba(FakeVenus& ops, int max_buffers) : ops_(ops) {
        int fds[2];
        CHECK(::pipe2(fds, O_NONBLOCK | O_CLOEXEC) == 0);
        read_.reset(fds[0]);
        write_.reset(fds[1]);
        for (int i = 0; i < max_buffers; ++i) Token();
    }

    // Configuration, before use.
    int refuse = 0;            // answer refuse_status this many times although the pipe is readable
    int32_t refuse_status = C2_BLOCKING;
    bool new_ids = false;      // never give the same buffer twice, like after a surface change
    int fences = 0;            // this many buffers come with a fence that signals after fence_ms
    int fence_ms = 0;          // < 0: never

    int waitable_fd() const override { return read_.get(); }

    Result Allocate(uint32_t width, uint32_t height, uint64_t usage, std::shared_ptr<HwBuffer>* buffer,
                    UniqueFd* fence) override {
        const std::lock_guard<std::mutex> lock(mu_);
        if ((usage & kGrallocUsageVideoDecoder) == 0) ++errors_;
        if (refuse > 0) {
            --refuse;
            return FromStatus(refuse_status);
        }
        char token = 0;
        const ssize_t n = ::read(read_.get(), &token, 1);
        if (n <= 0) return FromStatus(n == 0 ? C2_BAD_STATE : C2_BLOCKING);  // like GraphicsTracker
        const uint64_t size = ReferenceNv12Layout(width, height).alloc_size;
        uint64_t id = 0;
        for (const auto& [known, b] : buffers_) {
            if (!new_ids && b.owner == Owner::kFree && b.memory->size() == size) id = known;
        }
        if (id == 0) {
            id = next_id_++;
            buffers_[id].memory = std::make_shared<std::vector<uint8_t>>(size);
        }
        buffers_[id].owner = Owner::kHal;
        ++allocated_;
        *buffer = std::make_shared<FakeHwBuffer>(ops_, id, buffers_[id].memory);
        if (fences > 0) {
            --fences;
            const int event = ::eventfd(0, EFD_CLOEXEC);
            fence->reset(event);
            if (fence_ms >= 0) {
                signalers_.emplace_back([copy = ::dup(event), ms = fence_ms] {
                    std::this_thread::sleep_for(std::chrono::milliseconds(ms));
                    const uint64_t one = 1;
                    CHECK(::write(copy, &one, sizeof(one)) == static_cast<ssize_t>(sizeof(one)));
                    ::close(copy);
                });
            }
        }
        return Result::kOk;
    }
    void Deallocate(uint64_t id) override {
        const std::lock_guard<std::mutex> lock(mu_);
        Give(id, Owner::kHal);
        ++deallocated_;
    }

    // The client's side.
    void Take(uint64_t id) {
        const std::lock_guard<std::mutex> lock(mu_);
        if (buffers_[id].owner != Owner::kHal) ++errors_;
        buffers_[id].owner = Owner::kClient;
    }
    void Release(uint64_t id) {
        const std::lock_guard<std::mutex> lock(mu_);
        Give(id, Owner::kClient);
    }
    void Stop() {
        const std::lock_guard<std::mutex> lock(mu_);
        write_.reset();
    }
    ~FakeIgba() override {
        for (std::thread& t : signalers_) t.join();
    }

    int errors() const { return Read(errors_); }
    int allocated() const { return Read(allocated_); }
    int deallocated() const { return Read(deallocated_); }
    int held_by_hal() const {
        const std::lock_guard<std::mutex> lock(mu_);
        int n = 0;
        for (const auto& [id, b] : buffers_) n += b.owner == Owner::kHal ? 1 : 0;
        return n;
    }

private:
    enum class Owner { kFree, kHal, kClient };
    struct Buffer {
        std::shared_ptr<std::vector<uint8_t>> memory;
        Owner owner = Owner::kFree;
    };
    int Read(const int& v) const {
        const std::lock_guard<std::mutex> lock(mu_);
        return v;
    }
    void Token() {
        const char token = 0;
        if (write_.get() >= 0) CHECK(::write(write_.get(), &token, 1) == 1);
    }
    void Give(uint64_t id, Owner from) {
        const auto it = buffers_.find(id);
        if (it == buffers_.end() || it->second.owner != from) {
            ++errors_;
            return;
        }
        it->second.owner = Owner::kFree;
        if (new_ids) buffers_.erase(it);
        Token();
    }

    FakeVenus& ops_;
    mutable std::mutex mu_;
    UniqueFd read_, write_;
    std::map<uint64_t, Buffer> buffers_;
    uint64_t next_id_ = 1;
    std::vector<std::thread> signalers_;
    int errors_ = 0, allocated_ = 0, deallocated_ = 0;
};

// Receives the works, checks the pixels and gives the buffers back.
class FakeClient : public ComponentListener {
public:
    FakeIgba* igba = nullptr;
    bool keep_pictures = false;  // do not give them back
    std::atomic<bool> refuse_works{false};

    void Expect(int64_t frame, const VectorChunk& picture) {
        const std::lock_guard<std::mutex> lock(mu_);
        expected_[frame] = &picture;
    }

    bool OnWorkDone(const std::vector<WorkResult>& works) override {
        if (refuse_works) return false;
        for (const WorkResult& w : works) {
            if (w.picture != nullptr) {
                if (igba != nullptr) igba->Take(w.picture->id());
                CheckPicture(w);
                if (igba != nullptr && !keep_pictures) igba->Release(w.picture->id());
            }
        }
        const std::lock_guard<std::mutex> lock(mu_);
        for (WorkResult w : works) {
            if (w.picture != nullptr && !keep_pictures) w.picture = std::make_shared<SeenBuffer>();
            works_.push_back(std::move(w));
        }
        changed_.notify_all();
        return true;
    }
    void OnInputReleased(int64_t frame_index) override {
        const std::lock_guard<std::mutex> lock(mu_);
        CHECK(released_.insert(frame_index).second);
    }
    void OnError(int32_t status) override {
        const std::lock_guard<std::mutex> lock(mu_);
        errors_.push_back(status);
        changed_.notify_all();
    }

    bool WaitForWorks(size_t count) {
        std::unique_lock<std::mutex> lock(mu_);
        return changed_.wait_for(lock, std::chrono::seconds(20), [&] { return works_.size() >= count; });
    }
    bool WaitForError() {
        std::unique_lock<std::mutex> lock(mu_);
        return changed_.wait_for(lock, std::chrono::seconds(20), [&] { return !errors_.empty(); });
    }
    std::vector<WorkResult> works() const {
        const std::lock_guard<std::mutex> lock(mu_);
        return works_;
    }
    size_t pictures() const {
        size_t n = 0;
        for (const WorkResult& w : works()) n += w.picture != nullptr ? 1 : 0;
        return n;
    }
    std::vector<int32_t> errors() const {
        const std::lock_guard<std::mutex> lock(mu_);
        return errors_;
    }
    bool released(int64_t frame) const {
        const std::lock_guard<std::mutex> lock(mu_);
        return released_.count(frame) != 0;
    }
    void Forget() {
        const std::lock_guard<std::mutex> lock(mu_);
        works_.clear();
    }

private:
    void CheckPicture(const WorkResult& w) {
        const VectorChunk* want = nullptr;
        {
            const std::lock_guard<std::mutex> lock(mu_);
            const auto it = expected_.find(w.ordinal.frame_index);
            if (it != expected_.end()) want = it->second;
        }
        if (want == nullptr) return;
        CHECK(w.crop.left == 0 && w.crop.top == 0 && w.crop.width == want->width && w.crop.height == want->height);
        const Nv12Layout l = ReferenceNv12Layout((want->width + 15) & ~15u, want->height);
        const std::vector<uint8_t>& m = static_cast<const FakeHwBuffer&>(*w.picture).memory();
        CHECK(m[0] == want->y && m[static_cast<size_t>(l.stride) * (want->height - 1) + want->width - 1] == want->y);
        CHECK(m[l.uv_offset] == want->u && m[l.uv_offset + 1] == want->v);
    }

    mutable std::mutex mu_;
    std::condition_variable changed_;
    std::vector<WorkResult> works_;
    std::vector<int32_t> errors_;
    std::set<int64_t> released_;
    std::map<int64_t, const VectorChunk*> expected_;
};

inline InputWork MakeWork(int64_t frame, const uint8_t* data, size_t size, uint32_t flags = 0, int64_t timestamp = 0) {
    constexpr uint32_t kOffset = 32;
    InputWork w;
    w.ordinal.frame_index = frame;
    w.ordinal.timestamp_us = timestamp;
    w.ordinal.custom = timestamp + 5;
    w.flags = flags;
    if (size == 0) return w;
    w.fd.reset(::memfd_create("w737-input", MFD_CLOEXEC));
    CHECK(w.fd.get() >= 0 && ::ftruncate(w.fd.get(), 65536) == 0);
    CHECK(size + kOffset <= 65536);
    CHECK(::pwrite(w.fd.get(), data, size, kOffset) == static_cast<ssize_t>(size));
    w.capacity = 65536;
    w.offset = kOffset;
    w.length = static_cast<uint32_t>(size);
    return w;
}

// A component with its driver and its client.
struct Setup {
    explicit Setup(const CodecInfo& codec = kCodecs[0], int buffers = 25) : client(std::make_shared<FakeClient>()) {
        fake.real_time = true;
        if (buffers > 0) {
            igba = std::make_shared<FakeIgba>(fake, buffers);
            client->igba = igba.get();
        }
        ComponentConfig config;
        config.codec = &codec;
        config.node = "/dev/video2";
        config.local_allocate = [this](uint32_t width, uint32_t height, uint64_t) {
            ++local_buffers;
            return std::make_shared<FakeHwBuffer>(
                    fake, 1000 + static_cast<uint64_t>(local_buffers.load()),
                    std::make_shared<std::vector<uint8_t>>(ReferenceNv12Layout(width, height).alloc_size));
        };
        component = std::make_unique<C2VenusComponent>(fake, config, client);
    }
    ~Setup() {
        component.reset();
        client->Forget();
        if (igba != nullptr) CHECK(igba->errors() == 0 && igba->held_by_hal() == 0);
        CHECK(fake.violations == 0 && fake.ignored_stops == 0);
        CHECK(fake.OpenFds() == 0 && fake.mappings == 0);
    }

    void SelectPool(uint64_t id) {
        const auto pools = C2PortBlockPoolsTuning::output::AllocUnique(1u);
        pools->m.values[0] = id;
        CHECK(ConfigOne(*component->interface(), *pools) == kC2Ok);
    }
    // Like CCodec: start first, then the pool.
    void Start() {
        CHECK(component->Start() == kC2Ok);
        SelectPool(igba != nullptr ? component->CreatePool(igba) : kPoolBasicGraphic);
    }
    void Queue(InputWork w) {
        std::vector<InputWork> works;
        works.push_back(std::move(w));
        CHECK(component->Queue(std::move(works)) == kC2Ok);
    }
    void Queue(int64_t frame, const VectorChunk& c, uint32_t flags = 0, int64_t timestamp = 0) {
        if (c.shown != 0) client->Expect(frame, c);
        Queue(MakeWork(frame, c.data, c.size, flags, timestamp));
    }
    void QueueEnd(int64_t frame) { Queue(MakeWork(frame, nullptr, 0, kFlagEndOfStream)); }

    FakeVenus fake;
    std::shared_ptr<FakeIgba> igba;
    std::shared_ptr<FakeClient> client;
    std::atomic<int> local_buffers{0};
    std::unique_ptr<C2VenusComponent> component;
};

// Works 0..count-1 all came back exactly once, the last one with the end of the stream.
inline void CheckComplete(const Setup& s, size_t count, size_t pictures) {
    const std::vector<WorkResult> works = s.client->works();
    CHECK(works.size() == count && s.client->pictures() == pictures && s.client->errors().empty());
    std::set<int64_t> frames;
    for (const WorkResult& w : works) CHECK(w.status == kC2Ok && frames.insert(w.ordinal.frame_index).second);
    CHECK(*frames.begin() == 0 && *frames.rbegin() == static_cast<int64_t>(count) - 1);
    for (const WorkResult& w : works) CHECK(((w.output_flags & kFlagEndOfStream) != 0) == (&w == &works.back()));
    CHECK(works.back().ordinal.frame_index == static_cast<int64_t>(count) - 1);
}

// ---- Component ----

inline void TestSurface() {
    for (const bool keep : {false, true}) {
        Setup s;
        s.client->keep_pictures = keep;
        s.fake.colorspace = V4L2_COLORSPACE_REC709;
        const C2StreamPixelFormatInfo::output any(0u, kPixelFormatImplDefined);
        CHECK(ConfigOne(*s.component->interface(), any) == kC2Ok);
        s.Start();
        for (int64_t i = 0; i < 6; ++i) s.Queue(i, kAvcVectors[i], 0, 1000 * i);
        s.QueueEnd(6);
        CHECK(s.client->WaitForWorks(7));
        CheckComplete(s, 7, 6);
        const std::vector<WorkResult> works = s.client->works();
        for (size_t i = 0; i < 6; ++i) {
            CHECK(works[i].ordinal.frame_index == static_cast<int64_t>(i) && s.client->released(static_cast<int64_t>(i)));
            CHECK(works[i].ordinal.timestamp_us == static_cast<int64_t>(1000 * i));
            CHECK(works[i].ordinal.custom == static_cast<int64_t>(1000 * i + 5));
            // The first picture of each size says what changed.
            CHECK(works[i].config_update.empty() == (i != 0 && i != 4));
        }
        std::vector<ParamView> views;
        CHECK(ParseParams(works[4].config_update, &views) && views.size() == 3);
        uint32_t values[4];
        std::memcpy(values, views[0].data + 8, 8);
        CHECK(values[0] == 640 && values[1] == 360);
        std::memcpy(values, views[1].data + 8, 4);
        CHECK(values[0] == 6);
        std::memcpy(values, views[2].data + 8, 16);
        CHECK(values[0] == C2Color::RANGE_FULL && values[1] == C2Color::PRIMARIES_BT709);
        CHECK(values[3] == C2Color::MATRIX_BT709);
        CHECK(s.component->Stop() == kC2Ok && s.component->Stop() == kC2BadState);
        CHECK(s.igba->held_by_hal() == 0 && s.igba->deallocated() == s.igba->allocated() - 6);
        CHECK(s.component->Queue({}) == kC2BadState);
        std::vector<WorkResult> flushed;
        CHECK(s.component->Flush(&flushed) == kC2BadState);
    }
}

inline void TestBufferReuse() {
    // The same few buffers go round; then a new one every time, so that old ids must leave their slots.
    for (const bool new_ids : {false, true}) {
        Setup s(kCodecs[0], 5);
        s.igba->new_ids = new_ids;
        s.igba->refuse = 3;
        if (new_ids) s.igba->refuse_status = C2_CANCELED;
        s.Start();
        for (int64_t i = 0; i < 40; ++i) s.Queue(i, kAvcVectors[i == 0 ? 0 : 1]);
        s.QueueEnd(40);
        CHECK(s.client->WaitForWorks(41));
        CheckComplete(s, 41, 40);
        CHECK(s.igba->allocated() >= 40);
    }
}

inline void TestFences() {
    {
        Setup s;
        s.igba->fences = 100;
        s.igba->fence_ms = 20;
        s.Start();
        for (int64_t i = 0; i < 6; ++i) s.Queue(i, kAvcVectors[i]);
        s.QueueEnd(6);
        CHECK(s.client->WaitForWorks(7));
        CheckComplete(s, 7, 6);
    }
    {  // A fence that never signals costs one buffer, not the stream.
        Setup s(kCodecs[0], 2);
        s.igba->fences = 1;
        s.igba->fence_ms = -1;
        s.Start();
        const auto start = Clock::now();
        s.Queue(0, kAvcVectors[0]);
        s.Queue(1, kAvcVectors[1]);
        CHECK(s.client->WaitForWorks(1));
        while (s.igba->deallocated() == 0 && Clock::now() - start < std::chrono::seconds(10)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        CHECK(s.igba->deallocated() == 1 && Clock::now() - start >= std::chrono::milliseconds(900));
        s.QueueEnd(2);
        CHECK(s.client->WaitForWorks(3));
        CheckComplete(s, 3, 2);
    }
    {  // The client closes the allocator; stop still works.
        Setup s;
        s.Start();
        s.Queue(0, kAvcVectors[0]);
        s.igba->Stop();
        CHECK(s.component->Stop() == kC2Ok);
    }
}

inline void TestByteBuffers() {
    Setup s(kCodecs[0], 0);
    s.Start();
    for (int64_t i = 0; i < 6; ++i) s.Queue(i, kAvcVectors[i]);
    s.QueueEnd(6);
    CHECK(s.client->WaitForWorks(7));
    CheckComplete(s, 7, 6);
    CHECK(s.local_buffers > 6);
}

inline void TestCodecConfig() {
    const VectorChunk& first = kAvcVectors[0];
    size_t idr = 0;
    for (size_t i = 4; i + 4 < first.size; ++i) {
        if (first.data[i] == 0 && first.data[i + 1] == 0 && first.data[i + 2] == 0 && first.data[i + 3] == 1) idr = i;
    }
    CHECK(idr > 0 && (first.data[idr + 4] & 0x1f) == 5);
    Setup s;
    s.Start();
    // The model knows only the whole access unit, so a picture proves that the parts were joined.
    s.Queue(MakeWork(0, first.data, idr / 2, kFlagCodecConfig));
    s.Queue(MakeWork(1, first.data + idr / 2, idr - idr / 2, kFlagCodecConfig));
    s.client->Expect(2, first);
    s.Queue(MakeWork(2, first.data + idr, first.size - idr));
    s.Queue(3, kAvcVectors[1]);
    CHECK(s.client->WaitForWorks(3));  // both configs and the first picture
    CHECK(s.client->released(0) && s.client->pictures() == 1);
    // After every flush the parameter sets go in front again, also if the client repeats them.
    for (int64_t i = 0; i < 3; ++i) {
        std::vector<WorkResult> flushed;
        CHECK(s.component->Flush(&flushed) == kC2Ok);
        s.client->Forget();
        const int64_t base = 10 * (i + 1);
        if (i == 1) s.Queue(MakeWork(base, first.data, idr, kFlagCodecConfig));
        s.client->Expect(base + 1, first);
        s.Queue(MakeWork(base + 1, first.data + idr, first.size - idr));
        s.QueueEnd(base + 2);
        CHECK(s.client->WaitForWorks(i == 1 ? 3 : 2) && s.client->pictures() == 1);
    }
    s.Queue(MakeWork(50, first.data, idr, kFlagCodecConfig));
    std::vector<uint8_t> large(65000);
    s.Queue(MakeWork(51, large.data(), large.size(), kFlagCodecConfig));
    s.Queue(MakeWork(52, large.data(), 1000, kFlagCodecConfig));
    CHECK(s.client->WaitForError() && s.client->errors()[0] == kC2BadValue);
}

inline void TestTimestamps() {
    Setup s;
    s.Start();
    const int64_t timestamps[] = {5000, 5000, 1000, 1000, 9000, 0};
    for (int64_t i = 0; i < 6; ++i) s.Queue(i, kAvcVectors[i], 0, timestamps[i]);
    s.QueueEnd(6);
    CHECK(s.client->WaitForWorks(7));
    CheckComplete(s, 7, 6);
    const std::vector<WorkResult> works = s.client->works();
    for (size_t i = 0; i < 6; ++i) CHECK(works[i].ordinal.timestamp_us == timestamps[i]);
}

inline void TestVp9Component() {
    const CodecInfo& vp9 = kCodecs[2];
    {  // Superframe: one work, one picture. Then the hidden frame alone: a work without a picture.
        Setup s(vp9);
        s.Start();
        const uint8_t csd[] = {1, 1, 0, 2, 1, 10};  // CodecPrivate, no bitstream
        s.Queue(MakeWork(0, csd, sizeof(csd), kFlagCodecConfig));
        const VectorChunk& super = kVp9SuperframeVectors[0];
        s.Queue(1, super);
        Vp9Superframe parts;
        CHECK(SplitVp9Superframe(super.data, super.size, &parts) == Vp9Status::kOk);
        s.Queue(MakeWork(2, super.data, parts.frames[0].size));
        s.client->Expect(3, super);
        s.Queue(MakeWork(3, super.data + parts.frames[1].offset, parts.frames[1].size));
        s.Queue(4, kVp9Vectors[2]);
        s.QueueEnd(5);
        CHECK(s.client->WaitForWorks(6));
        CheckComplete(s, 6, 3);
        for (const WorkResult& w : s.client->works()) {
            const int64_t f = w.ordinal.frame_index;
            CHECK((w.picture != nullptr) == (f == 1 || f == 3 || f == 4));
        }
    }
    for (const uint8_t header : {0b10100010, 0b10010010, 0b10110001}) {  // profiles 1, 2 and 3
        Setup s(vp9);
        s.Start();
        const uint8_t data[] = {header, 0x49, 0x83, 0x42, 0, 0, 0, 0, 0, 0};
        s.Queue(MakeWork(0, data, sizeof(data)));
        CHECK(s.client->WaitForError() && s.client->errors().size() == 1 && s.client->errors()[0] == kC2BadValue);
        std::vector<WorkResult> flushed;
        CHECK(s.component->Flush(&flushed) == kC2Ok && flushed.size() == 1 && flushed[0].status == kC2NotFound);
        CHECK(s.component->Stop() == kC2Ok && s.client->works().empty());
    }
}

inline void TestEndOfStream() {
    {  // On its own, before any input.
        Setup s;
        s.Start();
        s.QueueEnd(0);
        CHECK(s.client->WaitForWorks(1));
        CheckComplete(s, 1, 0);
        CHECK(s.fake.stops == 0);
    }
    {  // Together with data; then more input without a flush; then a drain that has no work.
        Setup s;
        s.Start();
        s.Queue(0, kAvcVectors[0]);
        s.Queue(1, kAvcVectors[1], kFlagEndOfStream);
        CHECK(s.client->WaitForWorks(2));
        CheckComplete(s, 2, 2);
        s.client->Forget();
        s.Queue(2, kAvcVectors[2]);
        s.Queue(3, kAvcVectors[3]);
        CHECK(s.component->Drain() == kC2Ok);
        CHECK(s.client->WaitForWorks(2) && s.client->pictures() == 2);
        CHECK((s.client->works()[1].output_flags & kFlagEndOfStream) == 0);
    }
    {  // Data without a picture ends as an empty work, also when it carries the end.
        Setup s;
        s.Start();
        const uint8_t garbage[] = {9, 9, 9, 9};
        s.Queue(0, kAvcVectors[0]);
        s.Queue(MakeWork(1, garbage, sizeof(garbage)));
        s.Queue(2, kAvcVectors[1]);
        s.Queue(MakeWork(3, garbage, sizeof(garbage), kFlagEndOfStream));
        CHECK(s.client->WaitForWorks(4));
        CheckComplete(s, 4, 2);
    }
    {  // A picture that must only be decoded.
        Setup s;
        s.Start();
        s.Queue(0, kAvcVectors[0], kFlagDropFrame);
        s.Queue(1, kAvcVectors[1]);
        s.QueueEnd(2);
        CHECK(s.client->WaitForWorks(3));
        CheckComplete(s, 3, 1);
    }
    {  // Lost pictures do not wait for the end of the stream.
        Setup s;
        s.Start();
        const uint8_t garbage[] = {9, 9, 9, 9};
        s.Queue(0, kAvcVectors[0]);
        s.Queue(MakeWork(1, garbage, sizeof(garbage)));
        for (int64_t i = 2; i < 30; ++i) s.Queue(i, kAvcVectors[1]);
        CHECK(s.client->WaitForWorks(29));
        bool seen = false;
        for (const WorkResult& w : s.client->works()) seen |= w.ordinal.frame_index == 1 && w.picture == nullptr;
        CHECK(seen);
    }
}

inline void TestFlush() {
    for (int round = 0; round < 12; ++round) {
        Setup s;
        s.client->keep_pictures = round % 3 == 0;
        s.Start();
        for (int64_t i = 0; i < 6; ++i) s.Queue(i, kAvcVectors[i]);
        if (round % 2 == 1) s.QueueEnd(6);
        std::this_thread::sleep_for(std::chrono::milliseconds(round));
        std::vector<WorkResult> flushed;
        CHECK(s.component->Flush(&flushed) == kC2Ok);
        std::set<int64_t> frames;
        for (const WorkResult& w : s.client->works()) CHECK(frames.insert(w.ordinal.frame_index).second);
        for (const WorkResult& w : flushed) {
            CHECK(w.status == kC2NotFound && w.picture == nullptr && frames.insert(w.ordinal.frame_index).second);
        }
        CHECK(frames.size() == (round % 2 == 1 ? 7u : 6u));
        s.client->Forget();
        s.Queue(20, kAvcVectors[2]);
        s.Queue(21, kAvcVectors[3]);
        s.QueueEnd(22);
        CHECK(s.client->WaitForWorks(3) && s.client->pictures() == 2 && s.client->errors().empty());
        CHECK(s.component->Reset() == kC2Ok);
        CHECK(s.igba->held_by_hal() == 0);
        CHECK(s.component->Start() == kC2Ok);  // the same component again
        CHECK(s.component->Release() == kC2Ok && s.component->Start() == kC2BadState);
    }
}

inline void TestFailures() {
    {  // No node.
        Setup s;
        s.fake.nodes.erase("/dev/video2");
        CHECK(s.component->Start() == kC2Corrupted);
    }
    {  // The session dies.
        Setup s;
        s.Start();
        s.Queue(0, kAvcVectors[0]);
        s.Queue(1, kAvcVectors[1]);
        CHECK(s.client->WaitForWorks(1));
        s.fake.BreakSession();
        s.Queue(2, kAvcVectors[1]);
        CHECK(s.client->WaitForError() && s.client->errors()[0] == kC2Corrupted);
        std::vector<WorkResult> flushed;
        CHECK(s.component->Flush(&flushed) == kC2Ok && !flushed.empty());
        CHECK(s.component->Stop() == kC2Ok && s.client->errors().size() == 1);
    }
    {  // The client does not take the works: the pictures are still ours and must be given back.
        Setup s;
        s.client->refuse_works = true;
        s.Start();
        for (int64_t i = 0; i < 4; ++i) s.Queue(i, kAvcVectors[i]);
        for (int i = 0; i < 1000 && s.igba->deallocated() < 3; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        CHECK(s.igba->deallocated() >= 3);
    }
    {  // An input range outside its buffer.
        Setup s;
        s.Start();
        InputWork w = MakeWork(0, kAvcVectors[0].data, kAvcVectors[0].size);
        w.length = 1u << 20;
        s.Queue(std::move(w));
        CHECK(s.client->WaitForError() && s.client->errors()[0] == kC2BadValue);
    }
    {  // Pools.
        Setup s;
        const uint64_t id = s.component->CreatePool(nullptr);
        CHECK(id >= kPoolPlatformStart && s.component->DestroyPool(id) == kC2Ok);
        CHECK(s.component->DestroyPool(id) == kC2NotFound);
    }
    SessionLimiter limiter(4);
    std::vector<std::shared_ptr<void>> sessions;
    for (int i = 0; i < 4; ++i) sessions.push_back(limiter.TryAcquire());
    CHECK(sessions[3] != nullptr && limiter.TryAcquire() == nullptr);
    sessions.erase(sessions.begin());
    for (int i = 0; i < 2; ++i) CHECK(limiter.TryAcquire() != nullptr);  // each one is free again at once
}

// Four sessions at once, each driven from several threads.
inline void TestStress(std::chrono::milliseconds duration) {
    std::vector<std::thread> sessions;
    for (int session = 0; session < 4; ++session) {
        sessions.emplace_back([session, duration] {
            Setup s(kCodecs[0], session == 3 ? 0 : 12);
            s.Start();
            std::atomic<bool> stop{false};
            std::thread feeder([&] {
                for (int64_t i = 0; !stop; ++i) {
                    const VectorChunk& c = kAvcVectors[i % 9 == 0 ? (i / 9) % 2 * 4 : 1];
                    std::vector<InputWork> works;
                    works.push_back(MakeWork(i, c.data, c.size, 0, i));
                    s.component->Queue(std::move(works));
                    if (i % 16 == 0) std::this_thread::sleep_for(std::chrono::milliseconds(3));
                    std::this_thread::sleep_for(std::chrono::microseconds(300));
                }
            });
            std::thread flusher([&] {
                while (!stop) {
                    std::vector<WorkResult> flushed;
                    s.component->Flush(&flushed);
                    std::this_thread::sleep_for(std::chrono::milliseconds(7));
                }
            });
            std::thread configurer([&] {
                for (uint64_t i = 0; !stop; ++i) {
                    ConfigOne(*s.component->interface(), C2StreamUsageTuning::output(0u, i % 2 == 0 ? 1ull << 8 : 0ull));
                    Blob out;
                    s.component->interface()->Query({static_cast<int32_t>(0xD2001800u)}, &out);
                    std::this_thread::sleep_for(std::chrono::microseconds(500));
                }
            });
            std::this_thread::sleep_for(duration / 2);
            CHECK(s.component->Stop() == kC2Ok);  // while the others go on
            CHECK(s.component->Start() == kC2Ok);
            std::this_thread::sleep_for(duration / 2);
            stop = true;
            feeder.join();
            flusher.join();
            configurer.join();
            CHECK(s.client->errors().empty() && s.client->pictures() > 0);
        });
    }
    for (std::thread& t : sessions) t.join();
}

inline void RunCodec2(const LogFn& log) {
    TestStatus();
    TestParams();
    TestInterface();
    TestStartQuery();
    TestCrop();
    TestSurfaceRequest();
    TestHints();
    TestRefusalLog();
    log("Codec2 parameters: ok");
    TestSurface();
    TestBufferReuse();
    TestFences();
    TestByteBuffers();
    log("Codec2 output buffers: ok");
    TestCodecConfig();
    TestTimestamps();
    TestVp9Component();
    TestEndOfStream();
    TestFlush();
    TestFailures();
    log("Codec2 works: ok");
    TestStress(std::chrono::milliseconds(1500));
    log("Codec2 threads: ok");
}

}  // namespace w737::codec2::selftest
