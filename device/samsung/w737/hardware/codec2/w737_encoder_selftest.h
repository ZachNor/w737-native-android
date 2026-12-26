// SPDX-License-Identifier: Apache-2.0
// Tests of the Venus encoder against a model of its driver (venc.c, Linux 6.12, with kernel patch 0005). Run on the
// build host and by the service on the tablet (--self-test).
#pragma once

#include <sys/mman.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "w737_c2_encoder.h"
#include "w737_c2_selftest.h"
#include "w737_codec2_selftest.h"
#include "w737_venus_encoder.h"

namespace w737::codec2::selftest {

// "Encodes" by writing the luma and chroma of the upper left corner behind the NAL header. Everything happens in the
// thread that calls. Descriptors other than that of the device are real ones, so that poll() and mmap() work on them.
class FakeEncoder : public V4l2Ops {
public:
    // ---- Configuration ----
    uint32_t delay = 0;            // so many pictures stay in the encoder until more come or the stream ends
    bool lose_last = false;        // never confirm the end of the stream
    bool separate_headers = false; // parameter sets in a buffer of their own
    int64_t clock_ms = 0;          // simulated; the driver switches itself off 2000 ms after the last work
    bool real_time = false;
    int drop_picture = -1;         // the firmware leaves this one out

    // ---- Observations ----
    std::atomic<int> violations{0};
    std::atomic<int> opens{0};
    int stops = 0, key_requests = 0;
    uint32_t bitrate = 0, bitrate_mode = 0, gop = 0, profile = 0, level = 0, entropy = 0;
    uint32_t width = 0, height = 0, fps = 0;
    std::atomic<int> open_buffers{0};  // descriptors and mappings

    void Break() { broken_ = true; }

    int Open(const char* path) override {
        if (std::strcmp(path, "/dev/video1") != 0) return -ENOENT;
        if (device_ >= 0) ++violations;
        const int fd = ::eventfd(0, EFD_CLOEXEC);
        device_ = fd;
        ++opens;
        ++open_buffers;
        state_ = State{};
        return fd;
    }
    void Close(int fd) override {
        if (fd == device_) {
            if (state_.mapped != 0) ++violations;
            device_ = -1;
        }
        --open_buffers;
        ::close(fd);
    }
    void* Map(int fd, size_t size, int64_t offset) override {
        ++open_buffers;
        if (fd == device_) {
            ++state_.mapped;
            auto& set = offset >= 1000 ? state_.capture : state_.output;
            return set.at(static_cast<size_t>(offset % 1000)).memory.data();
        }
        void* p = ::mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        return p == MAP_FAILED ? nullptr : p;
    }
    void Unmap(void* address, size_t size) override {
        --open_buffers;
        for (auto* set : {&state_.output, &state_.capture}) {
            for (Buffer& b : *set) {
                if (b.memory.data() != address) continue;
                --state_.mapped;
                return;
            }
        }
        ::munmap(address, size);
    }
    int AllocDmaBuf(uint64_t size) override {
        const int fd = ::memfd_create("w737-fake-dmabuf", MFD_CLOEXEC);
        CHECK(fd >= 0 && ::ftruncate(fd, static_cast<off_t>(size)) == 0);
        ++open_buffers;
        return fd;
    }
    void SyncDmaBuf(int, uint64_t) override {}
    int64_t NowMs() override {
        if (!real_time) return clock_ms;
        return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count();
    }

    int Poll(int, short events, int timeout_ms, short* revents) override {
        *revents = Ready(events);
        if (*revents == 0 && !real_time) clock_ms += std::max(timeout_ms, 1);
        return *revents != 0 ? 1 : 0;
    }
    int PollMany(struct pollfd* fds, size_t count, int timeout_ms) override {
        if (fds[0].fd >= 0) {
            fds[0].revents = Ready(fds[0].events);
            if (fds[0].revents != 0) timeout_ms = 0;
        }
        const int rc = ::poll(fds + 1, static_cast<nfds_t>(count - 1), timeout_ms);
        return rc < 0 ? (errno == EINTR ? 0 : -errno) : rc;
    }

    int Ioctl(int fd, unsigned int request, void* arg) override {
        CHECK(fd == device_);
        State& s = state_;
        switch (request) {
            case VIDIOC_S_FMT: {
                auto& f = *static_cast<struct v4l2_format*>(arg);
                auto& p = f.fmt.pix_mp;
                if (!s.output.empty() || !s.capture.empty()) return -EBUSY;
                s.aligned_width = (p.width + 127) & ~127u;
                s.aligned_height = (p.height + 31) & ~31u;
                width = s.aligned_width;  // S_SELECTION must come after this
                height = s.aligned_height;
                p.width = width;
                p.height = height;
                if (f.type == V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE) {
                    if (p.pixelformat != kFmtH264 && p.pixelformat != kFmtHevc) p.pixelformat = kFmtH264;
                    s.codec = p.pixelformat;
                    const uint32_t own = width * height * 3 / 4 * (width < 1280 || height < 720 ? 8 : 1);
                    p.plane_fmt[0].sizeimage = std::max(p.plane_fmt[0].sizeimage, own);
                    s.capture_size = p.plane_fmt[0].sizeimage;
                } else {
                    p.pixelformat = kFmtNv12;
                    p.plane_fmt[0].bytesperline = width;
                    p.plane_fmt[0].sizeimage = width * height + width * ((height / 2 + 15) & ~15u);
                    s.input_size = p.plane_fmt[0].sizeimage;
                }
                return 0;
            }
            case VIDIOC_S_SELECTION: {
                auto& r = *static_cast<struct v4l2_selection*>(arg);
                if (r.type != V4L2_BUF_TYPE_VIDEO_OUTPUT || r.target != V4L2_SEL_TGT_CROP) return -EINVAL;
                if (r.r.width > s.aligned_width || r.r.height > s.aligned_height) return -EINVAL;
                width = r.r.width;
                height = r.r.height;
                return 0;
            }
            case VIDIOC_S_PARM: {
                const auto& t = static_cast<struct v4l2_streamparm*>(arg)->parm.output.timeperframe;
                fps = t.denominator / t.numerator;
                return 0;
            }
            case VIDIOC_S_CTRL:
                return Control(*static_cast<struct v4l2_control*>(arg));
            case VIDIOC_REQBUFS: {
                auto& r = *static_cast<struct v4l2_requestbuffers*>(arg);
                const bool out = r.type == V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
                auto& set = out ? s.output : s.capture;
                r.count = std::max(r.count, 4u);
                set.resize(r.count);
                for (Buffer& b : set) b.memory.resize(out ? s.input_size : 65536);
                return 0;
            }
            case VIDIOC_QUERYBUF: {
                auto& b = *static_cast<struct v4l2_buffer*>(arg);
                const bool out = b.type == V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
                b.m.planes[0].length = static_cast<uint32_t>((out ? s.output : s.capture).at(b.index).memory.size());
                b.m.planes[0].m.mem_offset = b.index + (out ? 0 : 1000);
                return 0;
            }
            case VIDIOC_STREAMON:
            case VIDIOC_STREAMOFF: {
                const bool on = request == VIDIOC_STREAMON;
                if (!on && s.output_on && s.capture_on) NeedPower();
                (*static_cast<int*>(arg) == V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE ? s.output_on : s.capture_on) = on;
                Touch();
                return 0;
            }
            case VIDIOC_QBUF:
                return Queue(*static_cast<struct v4l2_buffer*>(arg));
            case VIDIOC_DQBUF:
                return Dequeue(*static_cast<struct v4l2_buffer*>(arg));
            case VIDIOC_ENCODER_CMD: {
                if (static_cast<struct v4l2_encoder_cmd*>(arg)->cmd != V4L2_ENC_CMD_STOP) return -EINVAL;
                if (s.pictures == 0 || s.draining) ++violations;  // the firmware refuses address 0
                NeedPower();
                ++stops;
                s.draining = true;
                Work();
                return 0;
            }
            default:
                ++violations;
                return -ENOTTY;
        }
    }

private:
    struct Buffer {
        std::vector<uint8_t> memory;
        bool queued = false;
    };
    struct Job {
        uint32_t input = 0;
        bool key = false;
        struct timeval timestamp {};
        uint8_t y = 0, u = 0, v = 0;
        int number = 0;
    };
    struct Done {
        uint32_t index = 0, used = 0, flags = 0;
        struct timeval timestamp {};
    };
    struct State {
        uint32_t codec = kFmtH264, aligned_width = 0, aligned_height = 0, input_size = 0, capture_size = 0;
        std::vector<Buffer> output, capture;
        bool output_on = false, capture_on = false, draining = false, stopped = false, key_wanted = false;
        int pictures = 0, mapped = 0;
        std::deque<Job> jobs;
        std::deque<uint32_t> free_captures, done_inputs;
        std::deque<Done> done;
    };

    void Touch() { last_work_ms_ = NowMs(); }
    // A command to a core that has switched itself off is lost.
    void NeedPower() {
        if (NowMs() - last_work_ms_ >= 2000) ++violations;
    }

    int Control(const struct v4l2_control& c) {
        const auto value = static_cast<uint32_t>(c.value);
        const bool live = state_.output_on && state_.capture_on;
        if (live) NeedPower();
        switch (c.id) {
            case V4L2_CID_MPEG_VIDEO_FORCE_KEY_FRAME:
                if (!live) return 0;  // the driver forgets it
                ++key_requests;
                state_.key_wanted = true;
                return 0;
            case V4L2_CID_MPEG_VIDEO_BITRATE:
                bitrate = value;
                return 0;
            case V4L2_CID_MPEG_VIDEO_BITRATE_MODE:
                bitrate_mode = value;
                return 0;
            case V4L2_CID_MPEG_VIDEO_GOP_SIZE:
                gop = value;
                return 0;
            case V4L2_CID_MPEG_VIDEO_H264_PROFILE:
            case V4L2_CID_MPEG_VIDEO_HEVC_PROFILE:
                profile = value;
                return 0;
            case V4L2_CID_MPEG_VIDEO_H264_LEVEL:
            case V4L2_CID_MPEG_VIDEO_HEVC_LEVEL:
                level = value;
                return 0;
            case V4L2_CID_MPEG_VIDEO_H264_ENTROPY_MODE:
                entropy = value;
                return 0;
            default:
                return 0;
        }
    }

    int Queue(const struct v4l2_buffer& b) {
        State& s = state_;
        if (broken_) return -EIO;
        const bool out = b.type == V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
        Buffer& buffer = (out ? s.output : s.capture).at(b.index);
        if (buffer.queued) ++violations;
        buffer.queued = true;
        Touch();
        if (!out) {
            s.free_captures.push_back(b.index);
        } else {
            if (s.draining || b.m.planes[0].bytesused != s.input_size) ++violations;
            Job j;
            j.input = b.index;
            j.key = s.pictures == 0 || std::exchange(s.key_wanted, false);
            j.timestamp = b.timestamp;
            j.y = buffer.memory[0];
            j.u = buffer.memory[static_cast<size_t>(s.aligned_width) * s.aligned_height];
            j.v = buffer.memory[static_cast<size_t>(s.aligned_width) * s.aligned_height + 1];
            j.number = s.pictures++;
            s.jobs.push_back(j);
        }
        Work();
        return 0;
    }

    void Emit(const std::vector<uint8_t>& data, uint32_t flags, const struct timeval& timestamp) {
        State& s = state_;
        Done d;
        d.index = s.free_captures.front();
        s.free_captures.pop_front();
        std::copy(data.begin(), data.end(), s.capture[d.index].memory.begin());
        d.used = static_cast<uint32_t>(data.size());
        d.flags = flags;
        d.timestamp = timestamp;
        s.done.push_back(d);
    }

    void Work() {
        State& s = state_;
        if (!s.output_on || !s.capture_on) return;
        if (s.capture_size < s.aligned_width * s.aligned_height * 3 / 2) return;  // never returns a packet
        const bool hevc = s.codec == kFmtHevc;
        while (s.jobs.size() > (s.draining ? 0 : delay) && s.free_captures.size() >= 2) {
            const Job j = s.jobs.front();
            s.jobs.pop_front();
            s.done_inputs.push_back(j.input);
            if (j.number == drop_picture) continue;
            std::vector<uint8_t> headers, data;
            if (j.key) {
                headers = hevc ? std::vector<uint8_t>{0, 0, 0, 1, 0x40, 1, 9, 0, 0, 0, 1, 0x42, 1, 8, 0, 0, 0, 1, 0x44, 1, 7}
                               : std::vector<uint8_t>{0, 0, 0, 1, 0x67, 100, 9, 0, 0, 0, 1, 0x68, 8};
            }
            if (separate_headers && !headers.empty()) {
                Emit(headers, 0, {});
                headers.clear();
            }
            data = headers;
            const uint8_t nal = hevc ? (j.key ? 0x26 : 0x02) : (j.key ? 0x65 : 0x41);
            for (const uint8_t b : {uint8_t{0}, uint8_t{0}, uint8_t{0}, uint8_t{1}, nal, uint8_t{0xAA}, j.y, j.u, j.v}) data.push_back(b);
            Emit(data, j.key ? static_cast<uint32_t>(V4L2_BUF_FLAG_KEYFRAME) : 0u, j.timestamp);
        }
        if (s.draining && s.jobs.empty() && !s.stopped && !lose_last && !s.free_captures.empty()) {
            s.stopped = true;
            Emit({}, V4L2_BUF_FLAG_LAST, {});
        }
    }

    int Dequeue(struct v4l2_buffer& b) {
        State& s = state_;
        if (broken_) return -EIO;
        if (b.type == V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE) {
            if (s.done_inputs.empty()) return -EAGAIN;
            b.index = s.done_inputs.front();
            s.done_inputs.pop_front();
            s.output[b.index].queued = false;
            Touch();
            return 0;
        }
        if (s.done.empty()) return -EAGAIN;
        const Done d = s.done.front();
        s.done.pop_front();
        s.capture[d.index].queued = false;
        b.index = d.index;
        b.flags = d.flags;
        b.timestamp = d.timestamp;
        b.m.planes[0].bytesused = d.used;
        Touch();
        return 0;
    }

    short Ready(short events) const {
        if (broken_) return POLLERR;
        short r = 0;
        if (!state_.done.empty()) r |= POLLIN;
        if (!state_.done_inputs.empty()) r |= POLLOUT;
        return static_cast<short>(r & events);
    }

    State state_;
    int device_ = -1;
    int64_t last_work_ms_ = 0;
    std::atomic<bool> broken_{false};
};

// ---- Byte streams ----

inline void TestAccessUnits() {
    const auto parse = [](uint32_t codec, const std::vector<uint8_t>& d) { return ParseAccessUnit(codec, d.data(), d.size()); };
    // Delimiter, SPS, PPS, SEI, IDR of two slices; start codes of 3 and 4 bytes.
    const std::vector<uint8_t> idr{0, 0, 0, 1, 9, 16, 0, 0, 0, 1, 0x67, 1, 2, 0, 0, 1, 0x68, 3, 0, 0, 0, 1, 6, 4, 0, 0, 1, 0x65, 5,
                                   0, 0, 1, 0x65, 6};
    AccessUnit u = parse(kFmtH264, idr);
    CHECK((u.headers == std::vector<uint8_t>{0, 0, 0, 1, 0x67, 1, 2, 0, 0, 0, 1, 0x68, 3}));
    CHECK(u.has_picture && u.sync && u.picture_offset == 18);  // from the SEI on

    const std::vector<uint8_t> p{0, 0, 0, 1, 9, 48, 0, 0, 0, 1, 0x41, 7};
    u = parse(kFmtH264, p);
    CHECK(u.headers.empty() && u.has_picture && !u.sync && u.picture_offset == 0);

    const std::vector<uint8_t> only{0, 0, 0, 1, 0x67, 1, 0, 0, 0, 1, 0x68, 2};
    u = parse(kFmtH264, only);
    CHECK(u.headers == only && !u.has_picture && u.picture_offset == only.size());

    const std::vector<uint8_t> hevc{0, 0, 0, 1, 0x40, 1, 1, 0, 0, 0, 1, 0x42, 1, 2, 0, 0, 0, 1, 0x44, 1, 3, 0, 0, 0, 1, 0x26, 1, 4};
    u = parse(kFmtHevc, hevc);
    CHECK(u.headers.size() == 21 && u.has_picture && u.sync && u.picture_offset == 21);
    u = parse(kFmtHevc, {0, 0, 0, 1, 0x02, 1, 4});
    CHECK(u.headers.empty() && u.has_picture && !u.sync && u.picture_offset == 0);

    for (size_t n = 0; n < idr.size(); ++n) {  // cut off anywhere
        u = ParseAccessUnit(kFmtH264, idr.data(), n);
        CHECK(u.picture_offset <= n);
    }
    CHECK(!parse(kFmtH264, {}).has_picture && !parse(kFmtH264, {1, 2, 3, 4}).has_picture);
}

// ---- Colours ----

inline void TestConversion() {
    struct Matrix {
        const RgbToYuv& m;
        double kr, kb;
        bool full;
    };
    const Matrix matrices[] = {{kBt601Limited, 0.299, 0.114, false},
                               {kBt709Limited, 0.2126, 0.0722, false},
                               {kBt601Full, 0.299, 0.114, true},
                               {kBt709Full, 0.2126, 0.0722, true}};
    constexpr uint32_t kWidth = 34, kHeight = 6, kStride = 160;  // a stride with a gap, a width that is no vector size
    uint32_t seed = 1;
    const auto random = [&seed] {
        seed = seed * 1103515245u + 12345u;
        return static_cast<uint8_t>(seed >> 16);
    };
    for (const Matrix& c : matrices) {
        for (int round = 0; round < 60; ++round) {
            std::vector<uint8_t> rgba(kStride * kHeight, 0x11), bgra(kStride * kHeight, 0x11);
            for (uint32_t y = 0; y < kHeight; y += 2) {
                for (uint32_t x = 0; x < kWidth; x += 2) {
                    // Blocks of 2x2, so that the chroma has an exact value. The corners of the cube first.
                    uint8_t rgb[3];
                    for (int i = 0; i < 3; ++i) rgb[i] = round < 8 ? ((round >> i) & 1) * 255 : random();
                    for (uint32_t k = 0; k < 4; ++k) {
                        const size_t at = (y + k / 2) * kStride + (x + k % 2) * 4;
                        for (size_t i = 0; i < 3; ++i) {
                            rgba[at + i] = rgb[i];
                            bgra[at + 2 - i] = rgb[i];
                        }
                    }
                }
            }
            ImageView v;
            v.layout = ImageView::Layout::kRgba;
            v.width = kWidth;
            v.height = kHeight;
            v.data = rgba.data();
            v.size = rgba.size();
            v.strides[0] = kStride;
            CHECK(v.Valid());
            std::vector<uint8_t> a(64 * kHeight * 3 / 2, 0x77), b = a;
            CopyToNv12(v, a.data(), a.data() + 64 * kHeight, 64, kWidth, kHeight, c.m);
            v.layout = ImageView::Layout::kBgra;
            v.data = bgra.data();
            CopyToNv12(v, b.data(), b.data() + 64 * kHeight, 64, kWidth, kHeight, c.m);
            CHECK(a == b);
            CHECK(a[kWidth] == 0x77 && a[64 * kHeight + kWidth] == 0x77);  // nothing behind the picture
            for (uint32_t y = 0; y < kHeight; ++y) {
                for (uint32_t x = 0; x < kWidth; ++x) {
                    const uint8_t* p = &rgba[y * kStride + x * 4];
                    const double luma = c.kr * p[0] + (1 - c.kr - c.kb) * p[1] + c.kb * p[2];
                    const double cb = (p[2] - luma) / (2 * (1 - c.kb)), cr = (p[0] - luma) / (2 * (1 - c.kr));
                    const double want[3] = {c.full ? luma : 16 + luma * 219 / 255, 128 + cb * (c.full ? 1 : 224.0 / 255),
                                            128 + cr * (c.full ? 1 : 224.0 / 255)};
                    const size_t uv = 64 * kHeight + 64 * (y / 2) + (x & ~1u);
                    CHECK(std::abs(a[64 * y + x] - want[0]) < 2.0);
                    CHECK(std::abs(a[uv] - want[1]) < 2.0 && std::abs(a[uv + 1] - want[2]) < 2.0);
                }
            }
        }
    }

    // The same YUV picture in three layouts.
    std::vector<uint8_t> nv12(64 * 8 * 3 / 2);
    for (uint8_t& p : nv12) p = random();
    std::vector<uint8_t> nv21 = nv12, yv12 = nv12;
    for (size_t i = 64 * 8; i < nv12.size(); i += 2) std::swap(nv21[i], nv21[i + 1]);
    for (size_t i = 0; i < 64 * 4 / 2; ++i) {
        yv12[64 * 8 + i] = nv12[64 * 8 + 2 * i + 1];
        yv12[64 * 8 + 64 * 2 + i] = nv12[64 * 8 + 2 * i];
    }
    for (const auto layout : {ImageView::Layout::kNv12, ImageView::Layout::kNv21, ImageView::Layout::kYv12}) {
        const std::vector<uint8_t>& in = layout == ImageView::Layout::kNv12 ? nv12 : layout == ImageView::Layout::kNv21 ? nv21 : yv12;
        ImageView v;
        v.layout = layout;
        v.width = 64;
        v.height = 8;
        v.data = in.data();
        v.size = in.size();
        const bool planar = layout == ImageView::Layout::kYv12;
        v.strides[0] = 64;
        v.strides[1] = v.strides[2] = planar ? 32 : 64;
        v.offsets[1] = 64 * 8;
        v.offsets[2] = 64 * 8 + 32 * 4;
        CHECK(v.Valid());
        std::vector<uint8_t> out(nv12.size());
        CopyToNv12(v, out.data(), out.data() + 64 * 8, 64, 64, 8, kBt709Limited);
        CHECK(out == nv12);
        --v.size;
        CHECK(!v.Valid());
        ++v.size;
        v.strides[1] = 16;
        CHECK(!v.Valid());
    }
    CHECK(!ImageView().Valid());
}

// ---- Parameters ----

template <typename T>
T QueryOne(const W737C2Interface& i, T param) {
    Blob out;
    const C2Param& base = param;
    CHECK(i.Query({static_cast<int32_t>(base.index())}, &out) == kC2Ok && out.size() >= base.size());
    std::memcpy(static_cast<void*>(&param), out.data(), base.size());
    return param;
}

inline void TestEncoderParams() {
    static_assert(C2StreamPictureSizeInfo::input::PARAM_TYPE == 0xC2001800u);
    W737C2Interface i(kEncoders[0]);
    // Everything that is offered can be described, also the elements of the arrays.
    for (const ParamInfo& p : i.SupportedParams(0, UINT32_MAX)) {
        StructInfo s;
        CHECK(i.Describe(p.index, &s) && !s.fields.empty() && !p.name.empty());
    }
    StructInfo element;
    CHECK(i.Describe(C2GopLayerStruct::CORE_INDEX, &element) && element.fields.size() == 2);
    CHECK(i.Describe(C2PictureQuantizationStruct::CORE_INDEX, &element) && element.fields.size() == 3);
    CHECK(QueryOne(i, C2ComponentKindSetting()).value == C2Component::KIND_ENCODER);
    CHECK(QueryOne(i, C2StreamUsageTuning::input(0u, 0u)).value == C2MemoryUsage::CPU_READ);

    // What CCodec sends for a screen recording.
    CHECK(ConfigOne(i, C2StreamPictureSizeInfo::input(0u, 2160u, 1440u)) == kC2Ok);
    CHECK(ConfigOne(i, C2StreamFrameRateInfo::output(0u, 60.f)) == kC2Ok);
    CHECK(ConfigOne(i, C2StreamBitrateInfo::output(0u, 20000000u)) == kC2Ok);
    CHECK(ConfigOne(i, C2StreamSyncFrameIntervalTuning::output(0u, 10000000)) == kC2Ok);
    CHECK(ConfigOne(i, *C2StreamGopTuning::output::AllocUnique(0u, 0u)) == kC2Ok);
    CHECK(ConfigOne(i, *C2StreamPictureQuantizationTuning::output::AllocUnique(0u, 0u)) == kC2Ok);
    CHECK(ConfigOne(i, C2StreamColorAspectsInfo::output(0u)) == kC2Ok);
    EncoderSettings s = i.Encoder();
    CHECK(s.width == 2160 && s.height == 1440 && s.frame_rate == 60.f && s.bitrate == 20000000);
    CHECK(s.sync_interval_us == 10000000 && !s.constant_bitrate && !s.prepend_headers && s.min_qp == 0 && s.max_qp == 0);
    CHECK(s.profile == C2Config::PROFILE_AVC_HIGH && s.level == C2Config::LEVEL_AVC_5_1);
    CHECK(s.color.matrix == C2Color::MATRIX_BT709 && s.color.range == C2Color::RANGE_LIMITED);

    // The level follows the picture; a higher one that was asked for stays, a lower one does not.
    CHECK(ConfigOne(i, C2StreamPictureSizeInfo::input(0u, 1920u, 1080u)) == kC2Ok);
    CHECK(ConfigOne(i, C2StreamFrameRateInfo::output(0u, 30.f)) == kC2Ok);
    CHECK(i.Encoder().level == C2Config::LEVEL_AVC_4);
    CHECK(ConfigOne(i, C2StreamProfileLevelInfo::output(0u, C2Config::PROFILE_AVC_MAIN, C2Config::LEVEL_AVC_5)) == kC2Ok);
    CHECK(i.Encoder().level == C2Config::LEVEL_AVC_5 && i.Encoder().profile == C2Config::PROFILE_AVC_MAIN);
    CHECK(ConfigOne(i, C2StreamProfileLevelInfo::output(0u, C2Config::PROFILE_AVC_MAIN, C2Config::LEVEL_AVC_1)) == kC2Ok);
    CHECK(i.Encoder().level == C2Config::LEVEL_AVC_4);
    // Not offered: the profile from before stays, configure() does not fail.
    CHECK(ConfigOne(i, C2StreamProfileLevelInfo::output(0u, C2Config::PROFILE_AVC_HIGH_10, C2Config::LEVEL_AVC_4)) == kC2Ok);
    CHECK(i.Encoder().profile == C2Config::PROFILE_AVC_MAIN);
    CHECK(ConfigOne(i, C2StreamBitrateInfo::output(0u, 1000u)) == kC2Ok && i.Encoder().bitrate == 32000);
    CHECK(ConfigOne(i, C2StreamBitrateInfo::output(0u, 2000000000u)) == kC2Ok && i.Bitrate() == 100000000);
    CHECK(ConfigOne(i, C2StreamBitrateModeTuning::output(0u, C2Config::BITRATE_IGNORE)) == kC2Ok);
    CHECK(!i.Encoder().constant_bitrate);
    CHECK(ConfigOne(i, C2StreamBitrateModeTuning::output(0u, C2Config::BITRATE_CONST)) == kC2Ok);
    CHECK(i.Encoder().constant_bitrate);
    CHECK(ConfigOne(i, C2StreamPictureSizeInfo::input(0u, 64u, 1080u)) == kC2BadValue);
    CHECK(ConfigOne(i, C2StreamPictureSizeInfo::input(0u, 1921u, 1080u)) == kC2BadValue);

    CHECK(!i.TakeSyncRequest());
    CHECK(ConfigOne(i, C2StreamRequestSyncFrameTuning::output(0u, C2_TRUE)) == kC2Ok);
    CHECK(i.TakeSyncRequest() && !i.TakeSyncRequest());

    const auto qp = C2StreamPictureQuantizationTuning::output::AllocUnique(2u, 0u);
    qp->m.values[0] = {C2Config::I_FRAME, 10, 30};
    qp->m.values[1] = {C2Config::P_FRAME, 12, 40};
    CHECK(ConfigOne(i, *qp) == kC2Ok && i.Encoder().min_qp == 10 && i.Encoder().max_qp == 40);
    qp->m.values[1] = {C2Config::P_FRAME, INT32_MIN, INT32_MAX};
    CHECK(ConfigOne(i, *qp) == kC2Ok && i.Encoder().min_qp == 0 && i.Encoder().max_qp == 0);

    CHECK(ConfigOne(i, C2StreamColorAspectsInfo::input(0u, C2Color::RANGE_FULL, C2Color::PRIMARIES_BT601_625,
                                                       C2Color::TRANSFER_170M, C2Color::MATRIX_BT601)) == kC2Ok);
    s = i.Encoder();
    CHECK(s.color.range == C2Color::RANGE_FULL && s.color.matrix == C2Color::MATRIX_BT601);
    CHECK(QueryOne(i, C2StreamColorAspectsInfo::output(0u)).primaries == C2Color::PRIMARIES_BT601_625);

    const EncoderConfig c = ToEncoderConfig(kFmtH264, s);
    CHECK(c.profile == V4L2_MPEG_VIDEO_H264_PROFILE_MAIN && c.fps == 30 && c.matrix.y_offset == 0);
    W737C2Interface h(kEncoders[1]);
    CHECK(ConfigOne(h, C2StreamPictureSizeInfo::input(0u, 1920u, 1080u)) == kC2Ok);
    CHECK(h.Encoder().level == C2Config::LEVEL_HEVC_MAIN_4);
    CHECK(ToEncoderConfig(kFmtHevc, h.Encoder()).level == V4L2_MPEG_VIDEO_HEVC_LEVEL_4);
    i.Reset();
    CHECK(i.Encoder().width == 320 && i.Encoder().profile == C2Config::PROFILE_AVC_HIGH);
}

// ---- Driver ----

class PacketLog : public EncoderClient {
public:
    void OnPacket(const EncodedPacket& p) override {
        if (!p.headers->empty()) ++headers;
        if (p.size == 0) return;
        keys.push_back(p.key);
        syncs.push_back(p.sync);
        CHECK(p.size >= 9 && p.data[5] == 0xAA);
        luma.push_back(p.data[6]);
    }
    void OnEndOfStream(int s) override {
        ++ends;
        status = s;
    }
    int headers = 0, ends = 0, status = 0;
    std::vector<int64_t> keys;
    std::vector<bool> syncs;
    std::vector<uint8_t> luma;
};

// A grey RGBA picture.
struct GreyPicture {
    GreyPicture(uint32_t width, uint32_t height, uint8_t grey) : pixels(static_cast<size_t>(width) * height * 4, grey) {
        view.layout = ImageView::Layout::kRgba;
        view.width = width;
        view.height = height;
        view.data = pixels.data();
        view.size = pixels.size();
        view.strides[0] = width * 4;
    }
    std::vector<uint8_t> pixels;
    ImageView view;
};

inline EncoderConfig SmallConfig() {
    EncoderConfig c;
    c.width = 322;
    c.height = 182;
    return c;
}

inline void TestEncoderDriver() {
    {
        FakeEncoder fake;
        PacketLog log;
        {
            VenusEncoder e(fake, log);
            CHECK(e.Open("/dev/video9", SmallConfig()) == -ENOENT && !e.is_open());
            CHECK(e.Open("/dev/video1", SmallConfig()) == 0);
            // The picture has its real size, not the rounded one.
            CHECK(fake.width == 322 && fake.height == 182 && fake.fps == 30 && fake.gop == 65535);
            CHECK(fake.entropy == V4L2_MPEG_VIDEO_H264_ENTROPY_MODE_CABAC);
            GreyPicture a(322, 182, 255), small(320, 182, 0);
            CHECK(e.QueuePicture(small.view, 1) == -EINVAL && !e.failed());
            size_t queued = 0;
            while (e.FreeInputs() != 0) CHECK(e.QueuePicture(a.view, static_cast<int64_t>(++queued) * 33333) == 0);
            CHECK(queued == 6 && e.QueuePicture(a.view, 999999) == -EAGAIN);
            CHECK(e.Process(0) == 0 && e.FreeInputs() == 6 && log.keys.size() == 6 && log.headers == 1);
            e.RequestKeyFrame();
            e.SetBitrate(1234500);
            CHECK(e.QueuePicture(a.view, 7 * 33333) == 0 && e.Process(0) == 0);
            CHECK(log.syncs.back() && fake.bitrate == 1234500 && log.luma.back() == 235);

            // After a pause the driver has switched the core off: the request must wait for the next picture.
            fake.clock_ms += 5000;
            e.RequestKeyFrame();
            CHECK(e.QueuePicture(a.view, 8 * 33333) == 0 && e.Process(0) == 0 && !log.syncs.back());
            CHECK(e.QueuePicture(a.view, 9 * 33333) == 0 && e.Process(0) == 0 && log.syncs.back());

            CHECK(e.Drain() == 0 && e.FreeInputs() == 0 && e.Process(0) == 0);
            CHECK(log.ends == 1 && log.status == 0 && e.ended() && e.QueuePicture(a.view, 10 * 33333) == -EINVAL);
        }
        CHECK(fake.violations == 0 && fake.open_buffers == 0 && fake.stops == 1);
    }
    for (const bool drain : {false, true}) {  // Stopped after a pause, and closed after another one
        FakeEncoder fake;
        PacketLog log;
        VenusEncoder e(fake, log);
        GreyPicture a(322, 182, 0);
        CHECK(e.Open("/dev/video1", SmallConfig()) == 0);
        for (int64_t i = 1; i <= 30; ++i) CHECK(e.QueuePicture(a.view, i * 33333) == 0 && e.Process(0) == 0);
        fake.clock_ms += 5000;
        if (drain) {
            CHECK(e.Drain() == 0 && e.Process(0) == 0 && log.ends == 1 && log.status == 0);
            fake.clock_ms += 5000;
        }
        e.Close();
        CHECK(log.keys.size() == 30 && fake.violations == 0 && fake.open_buffers == 0);
    }
    {  // From 1280x720 on the driver's own capture buffers are too small.
        FakeEncoder fake;
        PacketLog log;
        VenusEncoder e(fake, log);
        GreyPicture a(1280, 720, 0);
        EncoderConfig c = SmallConfig();
        c.width = 1280;
        c.height = 720;
        CHECK(e.Open("/dev/video1", c) == 0 && e.QueuePicture(a.view, 1) == 0 && e.Process(0) == 0 && log.keys.size() == 1);
    }
    {  // Nothing was queued: the firmware must not be asked.
        FakeEncoder fake;
        PacketLog log;
        VenusEncoder e(fake, log);
        CHECK(e.Open("/dev/video1", SmallConfig()) == 0 && e.Drain() == 0);
        CHECK(log.ends == 1 && log.status == 0 && fake.stops == 0);
        e.Close();
        CHECK(fake.violations == 0 && fake.open_buffers == 0);
    }
    {  // The end is never confirmed.
        FakeEncoder fake;
        fake.lose_last = true;
        PacketLog log;
        VenusEncoder e(fake, log);
        GreyPicture a(322, 182, 0);
        CHECK(e.Open("/dev/video1", SmallConfig()) == 0 && e.QueuePicture(a.view, 1) == 0 && e.Drain() == 0);
        for (int i = 0; i < 100 && log.ends == 0; ++i) CHECK(e.Process(50) == 0);
        CHECK(log.ends == 1 && log.status == -ETIMEDOUT && log.keys.size() == 1 && log.luma[0] == 16);
    }
    {  // The firmware gives up.
        FakeEncoder fake;
        PacketLog log;
        VenusEncoder e(fake, log);
        CHECK(e.Open("/dev/video1", SmallConfig()) == 0);
        fake.Break();
        CHECK(e.Process(0) == -EIO && e.failed() && !e.error_text().empty());
    }
}

// ---- Component ----

class PacketClient : public ComponentListener {
public:
    struct Seen {
        WorkResult work;
        std::vector<uint8_t> data;  // of the packet
        std::vector<uint8_t> csd;
    };
    bool OnWorkDone(const std::vector<WorkResult>& works) override {
        const std::lock_guard<std::mutex> lock(mu_);
        for (const WorkResult& w : works) {
            Seen s;
            s.work = w;
            if (w.packet != nullptr) {
                s.data.resize(w.packet->length);
                CHECK(w.packet->capacity >= w.packet->length);
                CHECK(::pread(w.packet->fd, s.data.data(), s.data.size(), 0) == static_cast<ssize_t>(s.data.size()));
                s.work.packet = std::make_shared<LinearPacket>();
                sync_.push_back(w.packet->sync);
            }
            std::vector<ParamView> params;
            CHECK(ParseParams(w.config_update, &params) && params.size() <= 1);
            for (const ParamView& p : params) {
                CHECK(p.index == C2StreamInitDataInfo::output::PARAM_TYPE);
                s.csd.assign(p.data + kParamHeaderSize, p.data + p.size);
            }
            seen_.push_back(std::move(s));
        }
        changed_.notify_all();
        return true;
    }
    void OnInputReleased(int64_t frame) override {
        const std::lock_guard<std::mutex> lock(mu_);
        CHECK(released_.insert(frame).second);
    }
    void OnError(int32_t) override {
        const std::lock_guard<std::mutex> lock(mu_);
        ++errors_;
        changed_.notify_all();
    }
    std::vector<Seen> Wait(size_t count) {
        std::unique_lock<std::mutex> lock(mu_);
        CHECK(changed_.wait_for(lock, std::chrono::seconds(20), [&] { return seen_.size() >= count; }));
        CHECK(seen_.size() == count);
        return seen_;
    }
    void WaitForError() {
        std::unique_lock<std::mutex> lock(mu_);
        CHECK(changed_.wait_for(lock, std::chrono::seconds(20), [&] { return errors_ != 0; }));
    }
    std::vector<bool> sync() const {
        const std::lock_guard<std::mutex> lock(mu_);
        return sync_;
    }
    size_t released() const {
        const std::lock_guard<std::mutex> lock(mu_);
        return released_.size();
    }

private:
    mutable std::mutex mu_;
    std::condition_variable changed_;
    std::vector<Seen> seen_;
    std::vector<bool> sync_;
    std::set<int64_t> released_;
    int errors_ = 0;
};

struct EncoderSetup {
    explicit EncoderSetup(const CodecInfo& codec = kEncoders[0]) : client(std::make_shared<PacketClient>()) {
        fake.real_time = true;
        ComponentConfig config;
        config.codec = &codec;
        config.node = "/dev/video1";
        component = MakeCore(fake, config, client);
        CHECK(ConfigOne(*component->interface(), C2StreamPictureSizeInfo::input(0u, 320u, 180u)) == kC2Ok);
    }
    ~EncoderSetup() {
        component.reset();
        CHECK(fake.violations == 0 && fake.open_buffers == 0);
    }
    InputWork Picture(int64_t frame, uint8_t grey, uint32_t flags = 0, uint32_t width = 320, int64_t timestamp = -1) {
        auto image = std::make_shared<InputImage>();
        const GreyPicture p(width, 180, grey);
        image->fd.reset(::memfd_create("w737-picture", MFD_CLOEXEC));
        CHECK(::write(image->fd.get(), p.pixels.data(), p.pixels.size()) == static_cast<ssize_t>(p.pixels.size()));
        image->view = p.view;
        image->view.data = nullptr;
        InputWork w;
        w.ordinal.frame_index = frame;
        w.ordinal.timestamp_us = timestamp >= 0 ? timestamp : frame * 100000;
        w.ordinal.custom = frame + 7;
        w.flags = flags;
        w.image = std::move(image);
        return w;
    }
    void Queue(InputWork w) {
        std::vector<InputWork> works;
        works.push_back(std::move(w));
        CHECK(component->Queue(std::move(works)) == kC2Ok);
    }
    void QueueEnd(int64_t frame) {
        InputWork w;
        w.ordinal.frame_index = frame;
        w.flags = kFlagEndOfStream;
        Queue(std::move(w));
    }

    FakeEncoder fake;
    std::shared_ptr<PacketClient> client;
    std::unique_ptr<CodecCore> component;
};

inline void TestEncoderComponent() {
    for (const CodecInfo& codec : kEncoders) {
        for (const uint32_t delay : {0u, 3u}) {
            for (const bool end_with_picture : {false, true}) {
                EncoderSetup s(codec);
                s.fake.delay = delay;
                s.fake.separate_headers = delay == 3;
                // 10 pictures per second, a key frame every second.
                CHECK(ConfigOne(*s.component->interface(), C2StreamFrameRateInfo::output(0u, 10.f)) == kC2Ok);
                CHECK(s.component->Start() == kC2Ok && s.component->Start() == kC2BadState);
                constexpr int64_t kCount = 25;
                for (int64_t i = 0; i < kCount; ++i) {
                    const bool end = end_with_picture && i == kCount - 1;
                    s.Queue(s.Picture(i, static_cast<uint8_t>(i * 10), end ? kFlagEndOfStream : 0));
                }
                if (!end_with_picture) s.QueueEnd(kCount);
                const size_t works = static_cast<size_t>(kCount) + (end_with_picture ? 0 : 1);
                const auto seen = s.client->Wait(works);
                for (size_t i = 0; i < works; ++i) {
                    const WorkResult& w = seen[i].work;
                    CHECK(w.status == kC2Ok && w.ordinal.frame_index == static_cast<int64_t>(i));
                    CHECK(((w.output_flags & kFlagEndOfStream) != 0) == (i == works - 1));
                    CHECK(seen[i].csd.empty() == (i != 0));  // the parameter sets once, with the first packet
                    if (i >= static_cast<size_t>(kCount)) {
                        CHECK(w.packet == nullptr);
                        continue;
                    }
                    CHECK(w.ordinal.custom == static_cast<int64_t>(i) + 7);
                    // A start code, the NAL and no parameter sets.
                    CHECK(seen[i].data.size() == 9 && seen[i].data[5] == 0xAA);
                    const int want = 16 + (static_cast<int>(i) * 10 * 219 + 127) / 255;
                    CHECK(std::abs(seen[i].data[6] - want) <= 1);
                    CHECK(s.client->sync()[i] == (i % 10 == 0));
                }
                CHECK(seen[0].csd.size() == (codec.fourcc == kFmtHevc ? 21u : 13u));
                CHECK(s.client->released() == static_cast<size_t>(kCount));

                // More input after the end needs a new session of the driver.
                s.Queue(s.Picture(100, 50));
                s.QueueEnd(101);
                const auto more = s.client->Wait(works + 2);
                CHECK(more[works].work.packet != nullptr && s.client->sync().back() && more[works].csd.empty());
                CHECK(s.fake.opens == 2 && s.component->Stop() == kC2Ok && s.component->Stop() == kC2BadState);
            }
        }
    }
}

inline void TestEncoderCommands() {
    {  // Flush
        EncoderSetup s;
        s.fake.delay = 2;
        CHECK(s.component->Start() == kC2Ok);
        for (int64_t i = 0; i < 5; ++i) s.Queue(s.Picture(i, 100));
        s.client->Wait(3);
        std::vector<WorkResult> flushed;
        CHECK(s.component->Flush(&flushed) == kC2Ok && flushed.size() == 2);
        for (const WorkResult& w : flushed) CHECK(w.status == kC2NotFound && w.packet == nullptr);
        // The clock may go back after a flush.
        for (int64_t i = 10; i < 13; ++i) s.Queue(s.Picture(i, 100, 0, 320, (i - 10) * 1000));
        s.QueueEnd(13);
        const auto seen = s.client->Wait(3 + 4);
        CHECK(seen[3].work.ordinal.frame_index == 10 && (seen[6].work.output_flags & kFlagEndOfStream) != 0);
        CHECK(s.client->sync()[3]);
    }
    {  // Requests while running, headers in front of key frames, constant bitrate
        EncoderSetup s;
        W737C2Interface& i = *s.component->interface();
        CHECK(ConfigOne(i, C2PrependHeaderModeSetting(C2Config::PREPEND_HEADER_TO_ALL_SYNC)) == kC2Ok);
        CHECK(ConfigOne(i, C2StreamSyncFrameIntervalTuning::output(0u, INT64_MAX)) == kC2Ok);
        CHECK(ConfigOne(i, C2StreamBitrateModeTuning::output(0u, C2Config::BITRATE_CONST)) == kC2Ok);
        CHECK(s.component->Start() == kC2Ok && s.fake.bitrate_mode == V4L2_MPEG_VIDEO_BITRATE_MODE_CBR);
        for (int64_t n = 0; n < 30; ++n) s.Queue(s.Picture(n, 100));
        s.client->Wait(30);
        CHECK(ConfigOne(i, C2StreamRequestSyncFrameTuning::output(0u, C2_TRUE)) == kC2Ok);
        CHECK(ConfigOne(i, C2StreamBitrateInfo::output(0u, 500000u)) == kC2Ok);
        s.Queue(s.Picture(30, 100));
        const auto seen = s.client->Wait(31);
        const std::vector<bool> sync = s.client->sync();
        CHECK(std::count(sync.begin(), sync.end(), true) == 2 && sync[0] && sync[30]);
        CHECK(seen[0].data.size() == 13 + 9 && seen[1].data.size() == 9 && seen[30].data.size() == 13 + 9);
        CHECK(s.component->Stop() == kC2Ok && s.fake.bitrate == 500000);
    }
    {  // Every picture a key frame; one picture is lost, one cannot be used
        EncoderSetup s;
        CHECK(ConfigOne(*s.component->interface(), C2StreamSyncFrameIntervalTuning::output(0u, 0)) == kC2Ok);
        s.fake.drop_picture = 1;
        CHECK(s.component->Start() == kC2Ok);
        for (int64_t n = 0; n < 6; ++n) s.Queue(s.Picture(n, 100, 0, n == 3 ? 318 : 320));
        s.QueueEnd(6);
        const auto seen = s.client->Wait(7);
        size_t packets = 0;
        std::set<int64_t> frames;
        for (const auto& w : seen) {
            packets += w.work.packet != nullptr ? 1 : 0;
            CHECK(frames.insert(w.work.ordinal.frame_index).second);
            const int64_t f = w.work.ordinal.frame_index;
            CHECK((w.work.packet == nullptr) == (f == 1 || f == 3 || f == 6));
        }
        const std::vector<bool> sync = s.client->sync();
        CHECK(packets == 4 && std::count(sync.begin(), sync.end(), true) == 4);
        CHECK((seen.back().work.output_flags & kFlagEndOfStream) != 0 && s.client->released() == 6);
    }
    {  // The end of an empty stream, and a drain without a work of its own
        EncoderSetup s;
        CHECK(s.component->Start() == kC2Ok);
        s.QueueEnd(0);
        CHECK((s.client->Wait(1)[0].work.output_flags & kFlagEndOfStream) != 0);
        s.Queue(s.Picture(1, 1));
        CHECK(s.component->Drain() == kC2Ok);
        s.Queue(s.Picture(2, 1));
        s.client->Wait(3);
    }
    {  // The firmware gives up; everything can still be closed
        EncoderSetup s;
        CHECK(s.component->Start() == kC2Ok);
        s.fake.Break();
        s.Queue(s.Picture(0, 1));
        s.client->WaitForError();
        CHECK(s.component->Reset() == kC2Ok && s.component->Release() == kC2Ok && s.component->Start() == kC2BadState);
    }
}

// Calls from several threads at any time.
inline void TestEncoderStress(std::chrono::milliseconds duration) {
    EncoderSetup s;
    s.fake.delay = 1;
    const auto end = Clock::now() + duration;
    std::atomic<int64_t> frame{0};
    CHECK(s.component->Start() == kC2Ok);
    std::thread feeder([&] {
        while (Clock::now() < end) {
            std::vector<InputWork> works;
            works.push_back(s.Picture(frame++, 1));
            s.component->Queue(std::move(works));  // refused while stopped
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    });
    std::thread asker([&] {
        while (Clock::now() < end) {
            ConfigOne(*s.component->interface(), C2StreamRequestSyncFrameTuning::output(0u, C2_TRUE));
            ConfigOne(*s.component->interface(), C2StreamBitrateInfo::output(0u, 100000u + static_cast<uint32_t>(frame % 7) * 1000u));
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    });
    for (int i = 0; Clock::now() < end; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(7));
        std::vector<WorkResult> flushed;
        if (i % 3 == 0) CHECK(s.component->Flush(&flushed) == kC2Ok);
        if (i % 5 == 4) CHECK(s.component->Stop() == kC2Ok && s.component->Start() == kC2Ok);
    }
    feeder.join();
    asker.join();
}

inline void RunEncoder(const LogFn& log) {
    TestAccessUnits();
    TestConversion();
    log("encoder byte streams and colours: ok");
    TestEncoderParams();
    TestEncoderDriver();
    log("encoder parameters and driver: ok");
    TestEncoderComponent();
    TestEncoderCommands();
    TestEncoderStress(std::chrono::milliseconds(1000));
    log("encoder component: ok");
}

}  // namespace w737::codec2::selftest
