// SPDX-License-Identifier: Apache-2.0
// Encodes moving test pictures on the real Venus, decodes them again on the same hardware and compares every pixel.
// Part of --probe (setprop debug.w737.venus_probe 1).
#pragma once

#include <cstdint>
#include <cstdlib>
#include <functional>
#include <string>
#include <vector>

#include "w737_venus_decoder.h"
#include "w737_venus_encoder.h"
#include "w737_venus_probe.h"

namespace w737::codec2 {

// Colour bars with a white block that moves by 16 pixels from picture to picture.
class TestPicture {
public:
    TestPicture(uint32_t width, uint32_t height) : width_(width), height_(height), rgba_(static_cast<size_t>(width) * height * 4) {
        for (uint32_t y = 0; y < height; ++y) Row(y, 0, width, false);
    }
    ImageView Rgba(uint32_t index) {
        if (block_ != kNone) Block(block_, false);
        block_ = index;
        Block(block_, true);
        ImageView v;
        v.layout = ImageView::Layout::kRgba;
        v.width = width_;
        v.height = height_;
        v.data = rgba_.data();
        v.size = rgba_.size();
        v.strides[0] = width_ * 4;
        return v;
    }

private:
    static constexpr uint32_t kNone = 0xffffffffu;
    static constexpr uint32_t kBlock = 64;
    void Row(uint32_t y, uint32_t from, uint32_t to, bool white) {
        static constexpr uint8_t kBars[8][3] = {{180, 180, 180}, {180, 180, 16}, {16, 180, 180}, {16, 180, 16},
                                                {180, 16, 180},  {180, 16, 16},  {16, 16, 180},  {16, 16, 16}};
        for (uint32_t x = from; x < to; ++x) {
            const uint8_t* c = kBars[static_cast<uint64_t>(x) * 8 / width_];
            uint8_t* p = rgba_.data() + (static_cast<size_t>(y) * width_ + x) * 4;
            for (int i = 0; i < 3; ++i) p[i] = white ? 235 : c[i];
            p[3] = 255;
        }
    }
    void Block(uint32_t index, bool white) {
        const uint32_t left = index * 16 % (width_ - kBlock);
        for (uint32_t y = 0; y < kBlock; ++y) Row(height_ / 4 + y, left, left + kBlock, white);
    }

    const uint32_t width_, height_;
    std::vector<uint8_t> rgba_;
    uint32_t block_ = kNone;
};

class EncodedStream : public EncoderClient {
public:
    struct Packet {
        std::vector<uint8_t> data;
        int64_t key = 0;
        bool sync = false;
    };
    void OnPacket(const EncodedPacket& p) override {
        if (headers.empty()) headers = *p.headers;
        if (p.size != 0) packets.push_back({std::vector<uint8_t>(p.data, p.data + p.size), p.key, p.sync});
    }
    void OnEndOfStream(int s) override {
        ended = true;
        status = s;
    }
    std::vector<uint8_t> headers;
    std::vector<Packet> packets;
    bool ended = false;
    int status = 0;
};

class CompareStream : public DecoderClient {
public:
    CompareStream(uint32_t width, uint32_t height, const RgbToYuv& matrix)
        : width_(width), height_(height), matrix_(matrix), picture_(width, height), want_(static_cast<size_t>(width) * height * 3 / 2) {}
    bool OnFrame(const DecodedFrame& f) override {
        ++frames;
        if (f.crop_width != width_ || f.crop_height != height_) {
            wrong_size = Format("%ux%u", f.crop_width, f.crop_height);
            return false;
        }
        uint8_t* uv = want_.data() + static_cast<size_t>(width_) * height_;
        CopyToNv12(picture_.Rgba(static_cast<uint32_t>(f.timestamp_us / 33333 - 1)), want_.data(), uv, width_, width_, height_, matrix_);
        const uint8_t* got = f.buffer->address();
        uint64_t luma = 0, chroma = 0;
        for (uint32_t y = 0; y < height_; ++y) {
            for (uint32_t x = 0; x < width_; ++x) {
                luma += static_cast<uint64_t>(std::abs(got[static_cast<size_t>(f.stride) * y + x] - want_[static_cast<size_t>(width_) * y + x]));
            }
        }
        for (uint32_t y = 0; y < height_ / 2; ++y) {
            for (uint32_t x = 0; x < width_; ++x) {
                chroma += static_cast<uint64_t>(std::abs(got[f.uv_offset + static_cast<size_t>(f.stride) * y + x] - uv[static_cast<size_t>(width_) * y + x]));
            }
        }
        const double pixels = static_cast<double>(width_) * height_;
        worst_luma = std::max(worst_luma, static_cast<double>(luma) / pixels);
        worst_chroma = std::max(worst_chroma, static_cast<double>(chroma) / (pixels / 2));
        return false;
    }
    void OnEndOfStream(int) override { ended = true; }

    uint32_t frames = 0;
    double worst_luma = 0, worst_chroma = 0;  // mean difference of the worst picture
    std::string wrong_size;
    bool ended = false;

private:
    const uint32_t width_, height_;
    const RgbToYuv matrix_;
    TestPicture picture_;
    std::vector<uint8_t> want_;
};

// Number of failures.
inline int RunEncoderProbe(V4l2Ops& ops, Nv12Layout (*layout)(uint32_t, uint32_t), const LogFn& log, uint32_t capture_size = 0) {
    int error = 0;
    const std::string decoder_path = FindVenusNode(ops, VenusNode::kDecoder, &error);
    const std::string path = FindVenusNode(ops, VenusNode::kEncoder, &error);
    if (path.empty() || decoder_path.empty()) {
        log(Format("ENCODER PROBE FAIL no encoder node (%s)", std::strerror(-error)));
        return 1;
    }
    log("encoder node " + path);
    int failures = 0;
    const struct {
        uint32_t codec, width, height, bitrate;
        bool constant;
        int32_t profile, level;
    } cases[] = {
            {kFmtH264, 640, 480, 2'000'000, false, V4L2_MPEG_VIDEO_H264_PROFILE_CONSTRAINED_BASELINE,
             V4L2_MPEG_VIDEO_H264_LEVEL_3_0},
            {kFmtH264, 1280, 720, 6'000'000, false, V4L2_MPEG_VIDEO_H264_PROFILE_HIGH, V4L2_MPEG_VIDEO_H264_LEVEL_3_1},
            {kFmtH264, 1920, 1080, 12'000'000, false, V4L2_MPEG_VIDEO_H264_PROFILE_HIGH, V4L2_MPEG_VIDEO_H264_LEVEL_4_0},
            {kFmtH264, 2160, 1440, 20'000'000, true, V4L2_MPEG_VIDEO_H264_PROFILE_HIGH, V4L2_MPEG_VIDEO_H264_LEVEL_5_0},
            {kFmtHevc, 1920, 1080, 8'000'000, false, V4L2_MPEG_VIDEO_HEVC_PROFILE_MAIN, V4L2_MPEG_VIDEO_HEVC_LEVEL_4},
            {kFmtHevc, 2160, 1440, 12'000'000, false, V4L2_MPEG_VIDEO_HEVC_PROFILE_MAIN, V4L2_MPEG_VIDEO_HEVC_LEVEL_5},
    };
    for (const auto& c : cases) {
        constexpr uint32_t kPictures = 45, kKeyPicture = 20;
        const std::string name = Format("%s %ux%u", FourccName(c.codec).c_str(), c.width, c.height);
        std::string why;
        EncodedStream stream;
        int64_t start = 0, spent = 0, end = 0;
        {
            VenusEncoder encoder(ops, stream);
            EncoderConfig config;
            config.codec = c.codec;
            config.width = c.width;
            config.height = c.height;
            config.bitrate = c.bitrate;
            config.constant_bitrate = c.constant;
            config.profile = c.profile;
            config.level = c.level;
            config.capture_size = capture_size;
            TestPicture picture(c.width, c.height);
            if (encoder.Open(path, config) < 0) why = encoder.error_text();
            start = ops.NowMs();
            const int64_t deadline = start + 15000;
            for (uint32_t i = 0; i < kPictures && why.empty();) {
                if (encoder.FreeInputs() != 0) {
                    const ImageView view = picture.Rgba(i);
                    if (i == kKeyPicture) encoder.RequestKeyFrame();
                    const int64_t before = ops.NowMs();
                    if (encoder.QueuePicture(view, static_cast<int64_t>(i + 1) * 33333) < 0) why = "QueuePicture: " + encoder.error_text();
                    spent += ops.NowMs() - before;
                    ++i;
                }
                if (why.empty() && encoder.Process(encoder.FreeInputs() != 0 ? 0 : 20) < 0) why = encoder.error_text();
                if (ops.NowMs() > deadline) why = "timeout";
            }
            if (why.empty() && encoder.Drain() < 0) why = encoder.error_text();
            while (why.empty() && !stream.ended) {
                if (encoder.Process(20) < 0) why = encoder.error_text();
            }
            end = ops.NowMs();
        }
        if (why.empty() && stream.status != 0) why = "the end of the stream was not confirmed";
        if (why.empty() && stream.packets.size() != kPictures) why = Format("%zu packets", stream.packets.size());
        if (why.empty() && stream.headers.empty()) why = "no parameter sets";
        size_t bytes = 0;
        std::string syncs;
        for (size_t i = 0; i < stream.packets.size(); ++i) {
            bytes += stream.packets[i].data.size();
            if (stream.packets[i].sync) syncs += " " + std::to_string(i);
        }
        if (why.empty() && (!stream.packets[0].sync || syncs == " 0")) why = "key frames:" + syncs;

        CompareStream compare(c.width, c.height, EncoderConfig().matrix);
        if (why.empty()) {
            DecoderConfig config;
            config.codec = c.codec;
            config.layout = layout;
            config.map_capture = true;
            config.input_buffer_size = 4u << 20;
            VenusDecoder decoder(ops, compare, config);
            if (decoder.Open(decoder_path) < 0) why = "decoder: " + decoder.error_text();
            const int64_t deadline = ops.NowMs() + 15000;
            for (size_t i = 0; i < stream.packets.size() && why.empty();) {
                std::vector<uint8_t> data = i == 0 ? stream.headers : std::vector<uint8_t>();
                data.insert(data.end(), stream.packets[i].data.begin(), stream.packets[i].data.end());
                const int rc = decoder.QueueInput(data.data(), data.size(), stream.packets[i].key);
                if (rc >= 0) ++i;
                if (rc < 0 && rc != -EAGAIN) why = "decoder: " + decoder.error_text();
                if (why.empty() && decoder.Process(rc < 0 ? 20 : 0) < 0) why = "decoder: " + decoder.error_text();
                if (ops.NowMs() > deadline) why = "decoder: timeout";
            }
            if (why.empty() && decoder.Drain() < 0) why = "decoder: " + decoder.error_text();
            while (why.empty() && !compare.ended) {
                if (decoder.Process(20) < 0) why = "decoder: " + decoder.error_text();
            }
        }
        if (why.empty() && !compare.wrong_size.empty()) why = "the stream says " + compare.wrong_size;
        if (why.empty() && compare.frames != kPictures) why = Format("%u pictures decoded", compare.frames);
        if (why.empty() && (compare.worst_luma > 4.0 || compare.worst_chroma > 4.0)) why = "the pictures differ";
        if (!why.empty()) ++failures;
        log(Format("%s encode %s%s%s [%zu packets, %zu bytes, key frames%s, %lld ms in all, %.1f ms per copy, difference luma "
                   "%.2f chroma %.2f]",
                   why.empty() ? "PASS" : "FAIL", name.c_str(), why.empty() ? "" : ": ", why.c_str(), stream.packets.size(),
                   bytes, syncs.c_str(), static_cast<long long>(end - start), static_cast<double>(spent) / kPictures,
                   compare.worst_luma, compare.worst_chroma));
    }
    log(Format("%s: %d failure(s)", failures == 0 ? "ENCODER PROBE PASS" : "ENCODER PROBE FAIL", failures));
    return failures;
}

}  // namespace w737::codec2
