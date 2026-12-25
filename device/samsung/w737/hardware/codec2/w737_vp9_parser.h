// SPDX-License-Identifier: Apache-2.0
// VP9 uncompressed header and superframe index parser (VP9 bitstream specification, 6.2 and Annex B).
// Pure C++, no allocation, safe on arbitrary input.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace w737::codec2 {

enum class Vp9Status {
    kOk,
    kInvalid,      // not VP9, or truncated
    kUnsupported,  // valid, but Venus cannot decode it to NV12 (profile 1 is not 4:2:0, 2 and 3 are 10/12 bit)
};

struct Vp9FrameHeader {
    uint32_t profile = 0;
    bool show_existing_frame = false;
    uint32_t existing_frame_index = 0;
    bool keyframe = false;
    bool show_frame = false;
    uint32_t width = 0;  // key frames only
    uint32_t height = 0;
};

class Vp9BitReader {
public:
    Vp9BitReader(const uint8_t* data, size_t size) : data_(data), bits_(size * 8) {}

    uint32_t Read(uint32_t count) {
        uint32_t value = 0;
        for (uint32_t i = 0; i < count; ++i) {
            if (pos_ >= bits_) {
                overrun_ = true;
                return 0;
            }
            value = (value << 1) | ((data_[pos_ / 8] >> (7 - pos_ % 8)) & 1u);
            ++pos_;
        }
        return value;
    }

    bool overrun() const { return overrun_; }

private:
    const uint8_t* data_;
    size_t bits_;
    size_t pos_ = 0;
    bool overrun_ = false;
};

// Parses the start of one frame (not of a superframe; see SplitVp9Superframe).
inline Vp9Status ParseVp9FrameHeader(const uint8_t* data, size_t size, Vp9FrameHeader* out) {
    *out = Vp9FrameHeader{};
    if (data == nullptr || size == 0) return Vp9Status::kInvalid;
    Vp9BitReader r(data, size);
    if (r.Read(2) != 2) return Vp9Status::kInvalid;  // frame_marker
    const uint32_t profile_low = r.Read(1);
    out->profile = profile_low | (r.Read(1) << 1);
    if (out->profile == 3 && r.Read(1) != 0) return Vp9Status::kInvalid;  // reserved_zero
    if (out->profile != 0) return Vp9Status::kUnsupported;
    out->show_existing_frame = r.Read(1) != 0;
    if (out->show_existing_frame) {
        out->existing_frame_index = r.Read(3);
        out->show_frame = true;
        return r.overrun() ? Vp9Status::kInvalid : Vp9Status::kOk;
    }
    out->keyframe = r.Read(1) == 0;
    out->show_frame = r.Read(1) != 0;
    r.Read(1);  // error_resilient_mode
    if (out->keyframe) {
        if (r.Read(24) != 0x498342u) return Vp9Status::kInvalid;  // frame_sync_code
        if (r.Read(3) == 7) return Vp9Status::kInvalid;           // CS_RGB needs profile 1 or 3
        r.Read(1);                                                // color_range
        out->width = r.Read(16) + 1;
        out->height = r.Read(16) + 1;
    }
    return r.overrun() ? Vp9Status::kInvalid : Vp9Status::kOk;
}

struct Vp9Slice {
    size_t offset = 0;
    size_t size = 0;
};

struct Vp9Superframe {
    std::array<Vp9Slice, 8> frames{};
    size_t count = 0;
};

// Splits a chunk into its frames. A chunk without a superframe index is one frame. Frames of size 0 are
// rejected: Venus takes an empty input buffer for the end of the stream.
inline Vp9Status SplitVp9Superframe(const uint8_t* data, size_t size, Vp9Superframe* out) {
    *out = Vp9Superframe{};
    if (data == nullptr || size == 0) return Vp9Status::kInvalid;
    const uint8_t marker = data[size - 1];
    if ((marker & 0xE0) == 0xC0) {
        const size_t frames = (marker & 7u) + 1u;
        const size_t bytes_per_size = ((marker >> 3) & 3u) + 1u;
        const size_t index_size = 2 + frames * bytes_per_size;
        // Without the same byte at the start of the index this is ordinary frame data.
        if (size >= index_size && data[size - index_size] == marker) {
            const uint8_t* p = data + size - index_size + 1;
            size_t remaining = size - index_size;
            size_t offset = 0;
            for (size_t i = 0; i < frames; ++i) {
                size_t frame_size = 0;
                for (size_t b = 0; b < bytes_per_size; ++b) frame_size |= static_cast<size_t>(*p++) << (8 * b);
                if (frame_size == 0 || frame_size > remaining) {
                    *out = Vp9Superframe{};
                    return Vp9Status::kInvalid;
                }
                out->frames[i].offset = offset;
                out->frames[i].size = frame_size;
                offset += frame_size;
                remaining -= frame_size;
            }
            out->count = frames;
            return Vp9Status::kOk;
        }
    }
    out->frames[0].size = size;
    out->count = 1;
    return Vp9Status::kOk;
}

}  // namespace w737::codec2
