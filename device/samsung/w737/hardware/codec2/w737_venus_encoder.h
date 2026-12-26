// SPDX-License-Identifier: Apache-2.0
// Stateful V4L2 encoder for Qualcomm Venus (drivers/media/platform/qcom/venus/venc.c, Linux 6.12), H.264 and H.265.
// Independent of Binder and Android, like w737_venus_decoder.h. One VenusEncoder belongs to one thread.
//
// What the driver does that the V4L2 documentation does not say:
//  - It takes only linear NV12. S_FMT rounds the picture size up to 128x32; the real size is set with
//    S_SELECTION(CROP) after the last S_FMT and before REQBUFS, and S_FMT forgets it again.
//  - Only the first picture is an IDR picture, whatever the GOP size is. Every other one must be asked for with
//    FORCE_KEY_FRAME, so the GOP is set to its maximum here and the client says which pictures have to be key frames.
//  - ENC_CMD_STOP sends the address of the last input to the firmware (kernel patch 0005), so it needs one.
//  - Controls are sent to the firmware without waking it up. After 2 s without work the core is switched off, so a
//    control is only written while the encoder works: within kAwakeMs after a sign of life, else after the next
//    picture has been queued, and then it counts for the picture after that one.
//  - The same is true for ENC_CMD_STOP and STREAMOFF: without power they are lost and the firmware crashes. Only QBUF
//    switches the core on, so one capture buffer is kept back and queued before them (Wake()).
//  - Its own size of the capture buffers is width * height * 3 / 4 from 1280x720 on, too small for the firmware, which
//    then never returns a packet. For smaller pictures it is 8 times that. S_FMT takes a larger size.
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include "w737_venus_decoder.h"

namespace w737::codec2 {

// ---- H.264 and H.265 byte streams ----

// The parameter sets at the start of an access unit, apart from the rest.
struct AccessUnit {
    std::vector<uint8_t> headers;  // SPS and PPS (and VPS), each with a 4 byte start code
    size_t picture_offset = 0;     // of the first byte behind them
    bool has_picture = false;
    bool sync = false;             // IDR
};

// Position of the next 00 00 01 at or after pos, else size.
inline size_t FindStartCode(const uint8_t* data, size_t size, size_t pos) {
    for (; pos + 3 <= size; ++pos) {
        if (data[pos] == 0 && data[pos + 1] == 0 && data[pos + 2] == 1) return pos;
    }
    return size;
}

inline AccessUnit ParseAccessUnit(uint32_t codec, const uint8_t* data, size_t size) {
    AccessUnit out;
    size_t start = FindStartCode(data, size, 0);
    out.picture_offset = size;
    while (start < size) {
        const size_t payload = start + 3;
        if (payload >= size) break;
        const uint32_t type = codec == kFmtHevc ? (data[payload] >> 1) & 0x3fu : data[payload] & 0x1fu;
        const bool parameter_set = codec == kFmtHevc ? type >= 32 && type <= 34 : type == 7 || type == 8;
        const bool picture = codec == kFmtHevc ? type < 32 : type >= 1 && type <= 5;
        // A start code of 4 bytes begins one byte earlier.
        const size_t nal = start > 0 && data[start - 1] == 0 ? start - 1 : start;
        if (picture) {
            out.has_picture = true;
            out.sync = codec == kFmtHevc ? type == 19 || type == 20 : type == 5;
            out.picture_offset = std::min(out.picture_offset, nal);
            break;  // what follows are more slices
        }
        const size_t next = FindStartCode(data, size, payload);
        if (parameter_set) {
            size_t end = next;
            while (end > payload && data[end - 1] == 0) --end;  // trailing zeros and the 4th byte of the next code
            static constexpr uint8_t kCode[4] = {0, 0, 0, 1};
            out.headers.insert(out.headers.end(), kCode, kCode + 4);
            out.headers.insert(out.headers.end(), data + payload, data + end);
            out.picture_offset = size;  // SEI in front of the parameter sets is dropped with them
        } else if (out.picture_offset == size) {
            out.picture_offset = nal;   // access unit delimiter or SEI
        }
        start = next;
    }
    return out;
}

// ---- Pictures ----

// Where the pixels of an input picture are. One of the layouts of our gralloc.
struct ImageView {
    enum class Layout { kNone, kRgba, kBgra, kNv12, kNv21, kYv12 };
    Layout layout = Layout::kNone;
    uint32_t width = 0, height = 0;
    const uint8_t* data = nullptr;
    size_t size = 0;
    uint32_t strides[3] = {};
    uint32_t offsets[3] = {};

    // False if a plane would reach past the buffer.
    bool Valid() const {
        if (data == nullptr || width == 0 || height == 0 || ((width | height) & 1) != 0) return false;
        const auto plane = [&](int i, uint64_t row_bytes, uint64_t rows) {
            return strides[i] >= row_bytes && offsets[i] + static_cast<uint64_t>(strides[i]) * (rows - 1) + row_bytes <= size;
        };
        switch (layout) {
            case Layout::kRgba:
            case Layout::kBgra:
                return plane(0, 4ull * width, height);
            case Layout::kNv12:
            case Layout::kNv21:
                return plane(0, width, height) && plane(1, width, height / 2);
            case Layout::kYv12:
                return plane(0, width, height) && plane(1, width / 2, height / 2) && plane(2, width / 2, height / 2);
            case Layout::kNone:
                break;
        }
        return false;
    }
};

struct RgbToYuv {
    int yr, yg, yb, y_offset;  // times 256
    int ur, ug, ub, vr, vg, vb;
};
inline constexpr RgbToYuv kBt601Limited{66, 129, 25, 16, -38, -74, 112, 112, -94, -18};
inline constexpr RgbToYuv kBt709Limited{47, 157, 16, 16, -26, -86, 112, 112, -102, -10};
inline constexpr RgbToYuv kBt601Full{77, 150, 29, 0, -43, -85, 128, 128, -107, -21};
inline constexpr RgbToYuv kBt709Full{54, 183, 19, 0, -29, -99, 128, 128, -116, -12};

// Plain loops over restrict pointers without branches: Clang makes NEON code of them.
template <int kR, int kB>
void RgbRowToY(const uint8_t* __restrict rgb, uint8_t* __restrict y, uint32_t width, const RgbToYuv& m) {
    const uint32_t r = static_cast<uint32_t>(m.yr), g = static_cast<uint32_t>(m.yg), b = static_cast<uint32_t>(m.yb);
    const uint32_t offset = static_cast<uint32_t>(m.y_offset) * 256 + 128;
    for (uint32_t x = 0; x < width; ++x) {
        y[x] = static_cast<uint8_t>((r * rgb[4 * x + kR] + g * rgb[4 * x + 1] + b * rgb[4 * x + kB] + offset) >> 8);
    }
}
template <int kR, int kB>
void RgbRowsToUv(const uint8_t* __restrict top, const uint8_t* __restrict bottom, uint8_t* __restrict uv, uint32_t width,
                 const RgbToYuv& m) {
    for (uint32_t x = 0; x < width / 2; ++x) {
        const auto sum = [&](int c) {
            return static_cast<int>(top[8 * x + static_cast<uint32_t>(c)]) + top[8 * x + 4 + static_cast<uint32_t>(c)] +
                   bottom[8 * x + static_cast<uint32_t>(c)] + bottom[8 * x + 4 + static_cast<uint32_t>(c)];
        };
        const int r = sum(kR), g = sum(1), b = sum(kB);
        // Four pixels: 1024 instead of 256. 255 at most, because 128 * 1020 + 512 is one above it with full range.
        const int u = (m.ur * r + m.ug * g + m.ub * b + 128 * 1024 + 512) >> 10;
        const int v = (m.vr * r + m.vg * g + m.vb * b + 128 * 1024 + 512) >> 10;
        uv[2 * x] = static_cast<uint8_t>(std::min(u, 255));
        uv[2 * x + 1] = static_cast<uint8_t>(std::min(v, 255));
    }
}
template <int kR, int kB>
void RgbToNv12(const ImageView& in, uint8_t* y, uint8_t* uv, uint32_t stride, uint32_t width, uint32_t height,
               const RgbToYuv& m) {
    const uint8_t* rgb = in.data + in.offsets[0];
    for (uint32_t row = 0; row < height; row += 2) {
        const uint8_t* top = rgb + static_cast<size_t>(row) * in.strides[0];
        const uint8_t* bottom = top + in.strides[0];
        RgbRowToY<kR, kB>(top, y + static_cast<size_t>(row) * stride, width, m);
        RgbRowToY<kR, kB>(bottom, y + static_cast<size_t>(row + 1) * stride, width, m);
        RgbRowsToUv<kR, kB>(top, bottom, uv + static_cast<size_t>(row / 2) * stride, width, m);
    }
}

// Copies the upper left width x height of a valid picture.
inline void CopyToNv12(const ImageView& in, uint8_t* y, uint8_t* uv, uint32_t stride, uint32_t width, uint32_t height,
                       const RgbToYuv& matrix) {
    using Layout = ImageView::Layout;
    if (in.layout == Layout::kRgba) return RgbToNv12<0, 2>(in, y, uv, stride, width, height, matrix);
    if (in.layout == Layout::kBgra) return RgbToNv12<2, 0>(in, y, uv, stride, width, height, matrix);
    for (uint32_t row = 0; row < height; ++row) {
        std::memcpy(y + static_cast<size_t>(row) * stride,
                    in.data + in.offsets[0] + static_cast<size_t>(row) * in.strides[0], width);
    }
    for (uint32_t row = 0; row < height / 2; ++row) {
        uint8_t* out = uv + static_cast<size_t>(row) * stride;
        const uint8_t* a = in.data + in.offsets[1] + static_cast<size_t>(row) * in.strides[1];
        if (in.layout == Layout::kNv12) {
            std::memcpy(out, a, width);
        } else if (in.layout == Layout::kNv21) {
            for (uint32_t x = 0; x < width; x += 2) {
                out[x] = a[x + 1];
                out[x + 1] = a[x];
            }
        } else {  // YV12: Cr first
            const uint8_t* b = in.data + in.offsets[2] + static_cast<size_t>(row) * in.strides[2];
            for (uint32_t x = 0; x < width / 2; ++x) {
                out[2 * x] = b[x];
                out[2 * x + 1] = a[x];
            }
        }
    }
}

// ---- Encoder ----

struct EncoderConfig {
    uint32_t codec = kFmtH264;
    uint32_t width = 0, height = 0;
    uint32_t fps = 30;
    uint32_t bitrate = 4'000'000;
    bool constant_bitrate = false;
    int32_t profile = V4L2_MPEG_VIDEO_H264_PROFILE_HIGH;  // V4L2 value for the codec
    int32_t level = V4L2_MPEG_VIDEO_H264_LEVEL_4_0;
    uint32_t min_qp = 0, max_qp = 0;  // 0: the driver's
    RgbToYuv matrix = kBt709Limited;
    uint32_t input_buffers = 6;
    uint32_t capture_buffers = 10;  // one of them is kept back
    uint32_t capture_size = 0;      // bytes; 0: a raw picture
    int drain_timeout_ms = 3000;
};

struct EncodedPacket {
    int64_t key = 0;
    const uint8_t* data = nullptr;  // only valid during the call; empty for a packet of headers only
    size_t size = 0;
    const std::vector<uint8_t>* headers = nullptr;  // parameter sets that came with it, may be empty
    bool sync = false;
};

class EncoderClient {
public:
    virtual ~EncoderClient() = default;
    virtual void OnPacket(const EncodedPacket& packet) = 0;
    // status is -ETIMEDOUT if the firmware never confirmed the end.
    virtual void OnEndOfStream(int status) = 0;
};

class VenusEncoder {
public:
    static constexpr int64_t kAwakeMs = 1000;

    VenusEncoder(V4l2Ops& ops, EncoderClient& client) : ops_(ops), client_(client) {}
    VenusEncoder(const VenusEncoder&) = delete;
    VenusEncoder& operator=(const VenusEncoder&) = delete;
    ~VenusEncoder() { Close(); }

    const std::string& error_text() const { return error_text_; }
    bool is_open() const { return fd_ >= 0; }
    int fd() const { return fd_; }
    bool failed() const { return failed_; }
    bool draining() const { return draining_; }
    bool ended() const { return ended_; }

    int Open(const std::string& path, const EncoderConfig& config) {
        if (fd_ >= 0) return -EBUSY;
        config_ = config;
        failed_ = draining_ = ended_ = false;
        queued_any_ = false;
        key_frame_wanted_ = false;
        bitrate_wanted_ = 0;
        reserve_ = -1;
        const int fd = ops_.Open(path.c_str());
        if (fd < 0) return Fail(fd, "open");
        fd_ = fd;
        const int rc = SetUp();
        if (rc < 0) {
            const std::string text = error_text_;
            Close();
            error_text_ = text;
            return rc;
        }
        last_sign_ms_ = ops_.NowMs();
        return 0;
    }

    void Close() {
        if (fd_ < 0) return;
        if (streaming_) {
            if (!failed_) Wake();
            for (const uint32_t type : {kOutput, kCapture}) {
                int t = static_cast<int>(type);
                ops_.Ioctl(fd_, VIDIOC_STREAMOFF, &t);
            }
            streaming_ = false;
        }
        for (std::vector<Buffer>* set : {&inputs_, &captures_}) {
            for (Buffer& b : *set) {
                if (b.address != nullptr) ops_.Unmap(b.address, b.size);
            }
            set->clear();
        }
        ops_.Close(fd_);
        fd_ = -1;
    }

    size_t FreeInputs() const {
        if (fd_ < 0 || failed_ || draining_ || ended_) return 0;
        return static_cast<size_t>(std::count_if(inputs_.begin(), inputs_.end(), [](const Buffer& b) { return !b.queued; }));
    }

    // Applied to the next picture, or to the one after it if the encoder has been idle.
    void RequestKeyFrame() { key_frame_wanted_ = true; }
    void SetBitrate(uint32_t bitrate) {
        if (bitrate != config_.bitrate) bitrate_wanted_ = bitrate;
    }

    // Copies the picture. key must grow from call to call and comes back with the packet. -EAGAIN without a free buffer.
    int QueuePicture(const ImageView& image, int64_t key) {
        if (fd_ < 0 || failed_ || draining_ || ended_) return -EINVAL;
        if (!image.Valid() || image.width < config_.width || image.height < config_.height) return -EINVAL;
        const auto free = std::find_if(inputs_.begin(), inputs_.end(), [](const Buffer& b) { return !b.queued; });
        if (free == inputs_.end()) return -EAGAIN;
        CopyToNv12(image, free->address, free->address + uv_offset_, stride_, config_.width, config_.height, config_.matrix);

        const bool awake = queued_any_ && ops_.NowMs() - last_sign_ms_ < kAwakeMs;
        if (awake) SendControls();
        struct v4l2_buffer b {};
        struct v4l2_plane plane {};
        b.type = kOutput;
        b.memory = V4L2_MEMORY_MMAP;
        b.index = static_cast<uint32_t>(free - inputs_.begin());
        b.length = 1;
        b.m.planes = &plane;
        b.field = V4L2_FIELD_NONE;
        plane.length = static_cast<uint32_t>(free->size);
        plane.bytesused = input_size_;
        b.timestamp.tv_sec = static_cast<decltype(b.timestamp.tv_sec)>(key / 1000000);
        b.timestamp.tv_usec = static_cast<decltype(b.timestamp.tv_usec)>(key % 1000000);
        const int rc = ops_.Ioctl(fd_, VIDIOC_QBUF, &b);
        if (rc < 0) return Fail(rc, "QBUF(OUTPUT)");
        free->queued = true;
        if (!queued_any_) {
            queued_any_ = true;
            key_frame_wanted_ = false;  // the first picture is one
        } else if (!awake) {
            SendControls();
        }
        last_sign_ms_ = ops_.NowMs();
        return 0;
    }

    // OnEndOfStream() follows once every packet is out. The encoder must be opened again for more pictures.
    int Drain() {
        if (fd_ < 0 || failed_ || draining_ || ended_) return -EINVAL;
        if (!queued_any_) {
            ended_ = true;
            client_.OnEndOfStream(0);
            return 0;
        }
        if (const int e = Wake(); e < 0) return e;
        struct v4l2_encoder_cmd c {};
        c.cmd = V4L2_ENC_CMD_STOP;
        const int rc = ops_.Ioctl(fd_, VIDIOC_ENCODER_CMD, &c);
        if (rc < 0) return Fail(rc, "ENCODER_CMD(STOP)");
        draining_ = true;
        drain_deadline_ms_ = ops_.NowMs() + config_.drain_timeout_ms;
        return 0;
    }

    short PollEvents() const { return static_cast<short>(POLLIN | (FreeInputs() < inputs_.size() ? POLLOUT : 0)); }

    // Takes finished buffers from the driver. Negative on failure; the encoder is of no use then.
    int Process(int timeout_ms) {
        if (fd_ < 0 || failed_) return -EINVAL;
        if (ended_) return 0;
        short revents = 0;
        const int rc = ops_.Poll(fd_, PollEvents(), timeout_ms, &revents);
        if (rc < 0) return Fail(rc, "poll");
        if (int e = TakeInputs(); e < 0) return e;
        if (int e = TakePackets(); e < 0) return e;
        // vb2 reports POLLERR when the firmware has given up; both DQBUF calls have failed with EIO by then.
        if (draining_ && ops_.NowMs() > drain_deadline_ms_) Finish(-ETIMEDOUT);
        return 0;
    }

private:
    static constexpr uint32_t kOutput = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
    static constexpr uint32_t kCapture = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;

    struct Buffer {
        uint8_t* address = nullptr;
        size_t size = 0;
        bool queued = false;
    };

    int Fail(int rc, const char* what) {
        error_text_ = Format("%s: %s", what, std::strerror(-rc));
        failed_ = true;
        return rc;
    }

    int SetControl(uint32_t id, int32_t value, const char* name) {
        struct v4l2_control c {};
        c.id = id;
        c.value = value;
        const int rc = ops_.Ioctl(fd_, VIDIOC_S_CTRL, &c);
        return rc < 0 ? Fail(rc, name) : 0;
    }

    // Before a command to an encoder that has been idle.
    int Wake() {
        if (reserve_ < 0 || ops_.NowMs() - last_sign_ms_ < kAwakeMs) return 0;
        last_sign_ms_ = ops_.NowMs();
        return QueueCapture(static_cast<uint32_t>(std::exchange(reserve_, -1)));
    }

    int SetUp() {
        const bool hevc = config_.codec == kFmtHevc;
        // The capture format first: S_FMT(OUTPUT) keeps it.
        struct v4l2_format cap {};
        cap.type = kCapture;
        cap.fmt.pix_mp.pixelformat = config_.codec;
        cap.fmt.pix_mp.width = config_.width;
        cap.fmt.pix_mp.height = config_.height;
        cap.fmt.pix_mp.num_planes = 1;
        const uint64_t raw = ((config_.width + 127ull) & ~127ull) * ((config_.height + 31ull) & ~31ull) * 3 / 2;
        cap.fmt.pix_mp.plane_fmt[0].sizeimage = config_.capture_size != 0 ? config_.capture_size : static_cast<uint32_t>(raw);
        int rc = ops_.Ioctl(fd_, VIDIOC_S_FMT, &cap);
        if (rc < 0) return Fail(rc, "S_FMT(CAPTURE)");
        if (cap.fmt.pix_mp.pixelformat != config_.codec) return Fail(-EOPNOTSUPP, "S_FMT(CAPTURE): codec replaced");
        struct v4l2_format out {};
        out.type = kOutput;
        out.fmt.pix_mp.pixelformat = kFmtNv12;
        out.fmt.pix_mp.width = config_.width;
        out.fmt.pix_mp.height = config_.height;
        out.fmt.pix_mp.num_planes = 1;
        rc = ops_.Ioctl(fd_, VIDIOC_S_FMT, &out);
        if (rc < 0) return Fail(rc, "S_FMT(OUTPUT)");
        const auto& f = out.fmt.pix_mp;
        stride_ = f.plane_fmt[0].bytesperline;
        uv_offset_ = stride_ * f.height;
        input_size_ = f.plane_fmt[0].sizeimage;
        const uint64_t needed = static_cast<uint64_t>(uv_offset_) + static_cast<uint64_t>(stride_) * (config_.height / 2);
        if (f.pixelformat != kFmtNv12 || stride_ < config_.width || f.height < config_.height || needed > input_size_) {
            return Fail(-EOPNOTSUPP, "S_FMT(OUTPUT): unexpected NV12 layout");
        }
        struct v4l2_selection s {};
        s.type = V4L2_BUF_TYPE_VIDEO_OUTPUT;
        s.target = V4L2_SEL_TGT_CROP;
        s.r.width = config_.width;
        s.r.height = config_.height;
        rc = ops_.Ioctl(fd_, VIDIOC_S_SELECTION, &s);
        if (rc < 0) return Fail(rc, "S_SELECTION");
        if (s.r.width != config_.width || s.r.height != config_.height) return Fail(-EINVAL, "S_SELECTION: size replaced");

        struct v4l2_streamparm p {};
        p.type = kOutput;
        p.parm.output.timeperframe.numerator = 1;
        p.parm.output.timeperframe.denominator = std::max(config_.fps, 1u);
        rc = ops_.Ioctl(fd_, VIDIOC_S_PARM, &p);
        if (rc < 0) return Fail(rc, "S_PARM");

        const struct {
            uint32_t id;
            int32_t value;
            const char* name;
        } controls[] = {
                {V4L2_CID_MPEG_VIDEO_BITRATE_MODE,
                 static_cast<int32_t>(config_.constant_bitrate ? V4L2_MPEG_VIDEO_BITRATE_MODE_CBR
                                                               : V4L2_MPEG_VIDEO_BITRATE_MODE_VBR),
                 "BITRATE_MODE"},
                {V4L2_CID_MPEG_VIDEO_BITRATE, static_cast<int32_t>(config_.bitrate), "BITRATE"},
                {V4L2_CID_MPEG_VIDEO_BITRATE_PEAK, static_cast<int32_t>(std::min(config_.bitrate * 2, 160'000'000u)),
                 "BITRATE_PEAK"},
                {V4L2_CID_MPEG_VIDEO_GOP_SIZE, 65535, "GOP_SIZE"},
                {V4L2_CID_MPEG_VIDEO_B_FRAMES, 0, "B_FRAMES"},
                {V4L2_CID_MPEG_VIDEO_HEADER_MODE, V4L2_MPEG_VIDEO_HEADER_MODE_JOINED_WITH_1ST_FRAME, "HEADER_MODE"},
                {static_cast<uint32_t>(hevc ? V4L2_CID_MPEG_VIDEO_HEVC_PROFILE : V4L2_CID_MPEG_VIDEO_H264_PROFILE),
                 config_.profile, "PROFILE"},
                {static_cast<uint32_t>(hevc ? V4L2_CID_MPEG_VIDEO_HEVC_LEVEL : V4L2_CID_MPEG_VIDEO_H264_LEVEL),
                 config_.level, "LEVEL"},
        };
        for (const auto& c : controls) {
            if (rc = SetControl(c.id, c.value, c.name); rc < 0) return rc;
        }
        if (!hevc) {
            // CABAC is not part of the baseline profiles.
            const bool baseline = config_.profile == V4L2_MPEG_VIDEO_H264_PROFILE_BASELINE ||
                                  config_.profile == V4L2_MPEG_VIDEO_H264_PROFILE_CONSTRAINED_BASELINE;
            rc = SetControl(V4L2_CID_MPEG_VIDEO_H264_ENTROPY_MODE,
                            baseline ? V4L2_MPEG_VIDEO_H264_ENTROPY_MODE_CAVLC : V4L2_MPEG_VIDEO_H264_ENTROPY_MODE_CABAC,
                            "ENTROPY_MODE");
            if (rc < 0) return rc;
            rc = SetControl(V4L2_CID_MPEG_VIDEO_H264_LOOP_FILTER_MODE, V4L2_MPEG_VIDEO_H264_LOOP_FILTER_MODE_ENABLED,
                            "LOOP_FILTER_MODE");
            if (rc < 0) return rc;
        }
        if (config_.min_qp != 0) {
            rc = SetControl(hevc ? V4L2_CID_MPEG_VIDEO_HEVC_MIN_QP : V4L2_CID_MPEG_VIDEO_H264_MIN_QP,
                            static_cast<int32_t>(config_.min_qp), "MIN_QP");
            if (rc < 0) return rc;
        }
        if (config_.max_qp != 0) {
            rc = SetControl(hevc ? V4L2_CID_MPEG_VIDEO_HEVC_MAX_QP : V4L2_CID_MPEG_VIDEO_H264_MAX_QP,
                            static_cast<int32_t>(config_.max_qp), "MAX_QP");
            if (rc < 0) return rc;
        }

        if (rc = SetUpQueue(kOutput, config_.input_buffers, &inputs_, "OUTPUT"); rc < 0) return rc;
        if (rc = SetUpQueue(kCapture, config_.capture_buffers, &captures_, "CAPTURE"); rc < 0) return rc;
        for (uint32_t i = 0; i + 1 < captures_.size(); ++i) {
            if (rc = QueueCapture(i); rc < 0) return rc;
        }
        reserve_ = static_cast<int>(captures_.size()) - 1;
        for (const uint32_t type : {kOutput, kCapture}) {
            int t = static_cast<int>(type);
            rc = ops_.Ioctl(fd_, VIDIOC_STREAMON, &t);
            if (rc < 0) return Fail(rc, type == kOutput ? "STREAMON(OUTPUT)" : "STREAMON(CAPTURE)");
            streaming_ = true;
        }
        return 0;
    }

    int SetUpQueue(uint32_t type, uint32_t count, std::vector<Buffer>* set, const char* name) {
        struct v4l2_requestbuffers r {};
        r.type = type;
        r.memory = V4L2_MEMORY_MMAP;
        r.count = count;
        int rc = ops_.Ioctl(fd_, VIDIOC_REQBUFS, &r);
        if (rc < 0 || r.count == 0) return Fail(rc < 0 ? rc : -ENOMEM, Format("REQBUFS(%s)", name).c_str());
        for (uint32_t i = 0; i < r.count; ++i) {
            struct v4l2_buffer b {};
            struct v4l2_plane plane {};
            b.type = type;
            b.memory = V4L2_MEMORY_MMAP;
            b.index = i;
            b.length = 1;
            b.m.planes = &plane;
            rc = ops_.Ioctl(fd_, VIDIOC_QUERYBUF, &b);
            if (rc < 0) return Fail(rc, Format("QUERYBUF(%s)", name).c_str());
            Buffer buffer;
            buffer.size = plane.length;
            buffer.address = static_cast<uint8_t*>(ops_.Map(fd_, plane.length, plane.m.mem_offset));
            if (buffer.address == nullptr) return Fail(-ENOMEM, Format("mmap(%s)", name).c_str());
            set->push_back(buffer);
            if (type == kOutput && plane.length < input_size_) return Fail(-EINVAL, "QUERYBUF(OUTPUT): too small");
        }
        return 0;
    }

    int QueueCapture(uint32_t index) {
        struct v4l2_buffer b {};
        struct v4l2_plane plane {};
        b.type = kCapture;
        b.memory = V4L2_MEMORY_MMAP;
        b.index = index;
        b.length = 1;
        b.m.planes = &plane;
        plane.length = static_cast<uint32_t>(captures_[index].size);
        const int rc = ops_.Ioctl(fd_, VIDIOC_QBUF, &b);
        if (rc < 0) return Fail(rc, "QBUF(CAPTURE)");
        captures_[index].queued = true;
        return 0;
    }

    // Failures are not fatal: the stream only lacks a key frame or keeps its bitrate.
    void SendControls() {
        if (std::exchange(key_frame_wanted_, false)) {
            struct v4l2_control c {};
            c.id = V4L2_CID_MPEG_VIDEO_FORCE_KEY_FRAME;
            ops_.Ioctl(fd_, VIDIOC_S_CTRL, &c);
        }
        if (const uint32_t bitrate = std::exchange(bitrate_wanted_, 0u); bitrate != 0) {
            struct v4l2_control c {};
            c.id = V4L2_CID_MPEG_VIDEO_BITRATE;
            c.value = static_cast<int32_t>(bitrate);
            if (ops_.Ioctl(fd_, VIDIOC_S_CTRL, &c) >= 0) config_.bitrate = bitrate;
        }
    }

    // 1: *b is valid, 0: nothing there.
    int Dequeue(uint32_t type, struct v4l2_buffer* b, struct v4l2_plane* plane, const char* name) {
        *b = {};
        *plane = {};
        b->type = type;
        b->memory = V4L2_MEMORY_MMAP;
        b->length = 1;
        b->m.planes = plane;
        const int rc = ops_.Ioctl(fd_, VIDIOC_DQBUF, b);
        if (rc == -EAGAIN || rc == -EPIPE) return 0;
        if (rc < 0) return Fail(rc, name);
        last_sign_ms_ = ops_.NowMs();
        return 1;
    }

    int TakeInputs() {
        for (;;) {
            struct v4l2_buffer b;
            struct v4l2_plane plane;
            const int rc = Dequeue(kOutput, &b, &plane, "DQBUF(OUTPUT)");
            if (rc <= 0) return rc;
            if (b.index >= inputs_.size()) return Fail(-EINVAL, "DQBUF(OUTPUT): index");
            inputs_[b.index].queued = false;
        }
    }

    int TakePackets() {
        while (!ended_) {
            struct v4l2_buffer b;
            struct v4l2_plane plane;
            const int rc = Dequeue(kCapture, &b, &plane, "DQBUF(CAPTURE)");
            if (rc <= 0) return rc;
            if (b.index >= captures_.size()) return Fail(-EINVAL, "DQBUF(CAPTURE): index");
            Buffer& buffer = captures_[b.index];
            buffer.queued = false;
            const size_t end = std::min<size_t>(plane.bytesused, buffer.size);
            const size_t begin = std::min<size_t>(plane.data_offset, end);
            if (end > begin) {
                // The mapping is uncached: copy once, then read.
                scratch_.assign(buffer.address + begin, buffer.address + end);
                const AccessUnit unit = ParseAccessUnit(config_.codec, scratch_.data(), scratch_.size());
                EncodedPacket packet;
                packet.key = static_cast<int64_t>(b.timestamp.tv_sec) * 1000000 + b.timestamp.tv_usec;
                packet.headers = &unit.headers;
                if (unit.has_picture) {
                    packet.data = scratch_.data() + unit.picture_offset;
                    packet.size = scratch_.size() - unit.picture_offset;
                    packet.sync = unit.sync;
                }
                client_.OnPacket(packet);
            }
            if ((b.flags & V4L2_BUF_FLAG_LAST) != 0) {
                if (reserve_ < 0) reserve_ = static_cast<int>(b.index);
                Finish(0);
                return 0;
            }
            if (reserve_ < 0) {
                reserve_ = static_cast<int>(b.index);
            } else if (const int e = QueueCapture(b.index); e < 0) {
                return e;
            }
        }
        return 0;
    }

    void Finish(int status) {
        draining_ = false;
        ended_ = true;
        client_.OnEndOfStream(status);
    }

    V4l2Ops& ops_;
    EncoderClient& client_;
    EncoderConfig config_;
    int fd_ = -1;
    bool streaming_ = false, failed_ = false, draining_ = false, ended_ = false;
    bool queued_any_ = false, key_frame_wanted_ = false;
    uint32_t bitrate_wanted_ = 0;
    uint32_t stride_ = 0, uv_offset_ = 0, input_size_ = 0;
    int64_t last_sign_ms_ = 0, drain_deadline_ms_ = 0;
    std::vector<Buffer> inputs_, captures_;
    int reserve_ = -1;  // index of the capture buffer that is kept back
    std::vector<uint8_t> scratch_;
    std::string error_text_;
};

}  // namespace w737::codec2
