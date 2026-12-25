// SPDX-License-Identifier: Apache-2.0
// Stateful V4L2 decoder for Qualcomm Venus (drivers/media/platform/qcom/venus/vdec.c, Linux 6.12).
// Independent of Binder and Android; every system call goes through V4l2Ops, so the state machine runs
// against a model of the driver on the build host. The Codec2 component will drive this same class.
//
// One VenusDecoder belongs to one thread. V4l2Ops must outlive the decoder and every frame taken from it.
//
// What the driver does that the V4L2 documentation does not say:
//  - An input buffer of 0 bytes means end of stream.
//  - DEC_CMD_STOP is ignored, with success, until both queues stream.
//  - The end-of-stream buffer reuses the address of the last input buffer (kernel patch 0005). Without
//    one the firmware fails the session, so STOP must never be sent before the first input.
//  - After a resolution change the buffer flagged LAST is made only when a capture buffer is queued.
//  - New capture buffers are checked against the previous picture size until S_FMT(CAPTURE) is called, so a
//    change to a smaller size fails with EINVAL without it. S_FMT also resets the visible rectangle, which
//    therefore has to be read first, and it returns EBUSY while the old buffers are allocated.
//  - Restarting the capture queue after a flush in the middle of a resolution change can configure the
//    firmware for the new size with the old buffers. Flush() therefore replaces the buffers first.
//  - V4L2_EVENT_EOS is also sent at a resolution change, so it does not mark the end of the stream.
#pragma once

#include <errno.h>
#include <fcntl.h>
#include <linux/dma-buf.h>
#include <linux/dma-heap.h>
#include <linux/videodev2.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace w737::codec2 {

inline std::string Format(const char* format, ...) __attribute__((format(printf, 1, 2)));
inline std::string Format(const char* format, ...) {
    char text[512];
    va_list args;
    va_start(args, format);
    std::vsnprintf(text, sizeof(text), format, args);
    va_end(args);
    return text;
}

// Not every videodev2.h in use has all of these names.
inline constexpr uint32_t Fourcc(char a, char b, char c, char d) {
    return static_cast<uint32_t>(static_cast<uint8_t>(a)) | (static_cast<uint32_t>(static_cast<uint8_t>(b)) << 8) |
           (static_cast<uint32_t>(static_cast<uint8_t>(c)) << 16) |
           (static_cast<uint32_t>(static_cast<uint8_t>(d)) << 24);
}
inline constexpr uint32_t kFmtH264 = Fourcc('H', '2', '6', '4');
inline constexpr uint32_t kFmtHevc = Fourcc('H', 'E', 'V', 'C');
inline constexpr uint32_t kFmtVp8 = Fourcc('V', 'P', '8', '0');
inline constexpr uint32_t kFmtVp9 = Fourcc('V', 'P', '9', '0');
inline constexpr uint32_t kFmtNv12 = Fourcc('N', 'V', '1', '2');

inline std::string FourccName(uint32_t f) {
    std::string s;
    for (int i = 0; i < 4; ++i) {
        const char c = static_cast<char>((f >> (8 * i)) & 0xff);
        s += (c >= ' ' && c <= '~') ? c : '?';
    }
    return s;
}

// ---- System calls ----

// Calls return a negative errno on failure.
class V4l2Ops {
public:
    virtual ~V4l2Ops() = default;
    virtual int Open(const char* path) = 0;
    virtual void Close(int fd) = 0;
    virtual int Ioctl(int fd, unsigned int request, void* arg) = 0;
    virtual int Poll(int fd, short events, int timeout_ms, short* revents) = 0;
    // poll() on several descriptors. fds[0] is the V4L2 device or has fd -1; the others are always real.
    virtual int PollMany(struct pollfd* fds, size_t count, int timeout_ms) = 0;
    virtual void* Map(int fd, size_t size, int64_t offset) = 0;  // nullptr on failure
    virtual void Unmap(void* address, size_t size) = 0;
    virtual int AllocDmaBuf(uint64_t size) = 0;
    virtual void SyncDmaBuf(int fd, uint64_t flags) = 0;
    virtual int64_t NowMs() = 0;
};

class PosixV4l2Ops : public V4l2Ops {
public:
    int Open(const char* path) override {
        const int fd = ::open(path, O_RDWR | O_NONBLOCK | O_CLOEXEC);
        return fd < 0 ? -errno : fd;
    }
    void Close(int fd) override { ::close(fd); }
    int Ioctl(int fd, unsigned int request, void* arg) override {
        int rc = 0;
        do {
            rc = ::ioctl(fd, request, arg);
        } while (rc < 0 && errno == EINTR);
        return rc < 0 ? -errno : rc;
    }
    int Poll(int fd, short events, int timeout_ms, short* revents) override {
        struct pollfd p {};
        p.fd = fd;
        p.events = events;
        const int rc = ::poll(&p, 1, timeout_ms);
        *revents = p.revents;
        if (rc < 0) return errno == EINTR ? 0 : -errno;
        return rc;
    }
    int PollMany(struct pollfd* fds, size_t count, int timeout_ms) override {
        const int rc = ::poll(fds, static_cast<nfds_t>(count), timeout_ms);
        if (rc < 0) return errno == EINTR ? 0 : -errno;
        return rc;
    }
    void* Map(int fd, size_t size, int64_t offset) override {
        void* p = ::mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, static_cast<off_t>(offset));
        return p == MAP_FAILED ? nullptr : p;
    }
    void Unmap(void* address, size_t size) override { ::munmap(address, size); }
    int AllocDmaBuf(uint64_t size) override {
        const int heap = ::open("/dev/dma_heap/system", O_RDONLY | O_CLOEXEC);
        if (heap < 0) return -errno;
        struct dma_heap_allocation_data request {};
        request.len = size;
        request.fd_flags = O_RDWR | O_CLOEXEC;
        const int rc = ::ioctl(heap, static_cast<unsigned int>(DMA_HEAP_IOCTL_ALLOC), &request);
        const int error = errno;
        ::close(heap);
        return rc < 0 ? -error : static_cast<int>(request.fd);
    }
    void SyncDmaBuf(int fd, uint64_t flags) override {
        struct dma_buf_sync sync {};
        sync.flags = flags;
        ::ioctl(fd, static_cast<unsigned int>(DMA_BUF_IOCTL_SYNC), &sync);
    }
    int64_t NowMs() override {
        struct timespec now {};
        ::clock_gettime(CLOCK_MONOTONIC, &now);
        return static_cast<int64_t>(now.tv_sec) * 1000 + now.tv_nsec / 1000000;
    }
};

// ---- Device discovery ----

enum class VenusNode { kNone, kDecoder, kEncoder };

inline bool HasFormat(V4l2Ops& ops, int fd, uint32_t type, uint32_t fourcc) {
    for (uint32_t i = 0; i < 64; ++i) {
        struct v4l2_fmtdesc d {};
        d.index = i;
        d.type = type;
        if (ops.Ioctl(fd, VIDIOC_ENUM_FMT, &d) < 0) return false;
        if (d.pixelformat == fourcc) return true;
    }
    return false;
}

inline VenusNode ClassifyVenusNode(V4l2Ops& ops, int fd) {
    struct v4l2_capability cap {};
    if (ops.Ioctl(fd, VIDIOC_QUERYCAP, &cap) < 0) return VenusNode::kNone;
    if (std::strncmp(reinterpret_cast<const char*>(cap.driver), "qcom-venus", sizeof(cap.driver)) != 0) {
        return VenusNode::kNone;
    }
    const uint32_t caps = (cap.capabilities & V4L2_CAP_DEVICE_CAPS) != 0 ? cap.device_caps : cap.capabilities;
    if ((caps & V4L2_CAP_VIDEO_M2M_MPLANE) == 0) return VenusNode::kNone;
    if (HasFormat(ops, fd, V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE, kFmtH264)) return VenusNode::kDecoder;
    if (HasFormat(ops, fd, V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE, kFmtH264)) return VenusNode::kEncoder;
    return VenusNode::kNone;
}

// Node numbers depend on the probe order of Venus and the camera driver. The scan stops at the first match
// because opening a camera node powers the camera up. Empty if there is none; *error keeps the last failure to
// open a node (-EACCES means that the caller lacks the "camera" group).
inline std::string FindVenusNode(V4l2Ops& ops, VenusNode wanted, int* error = nullptr) {
    int last = -ENODEV;
    for (int i = 0; i < 32; ++i) {
        const std::string path = "/dev/video" + std::to_string(i);
        const int fd = ops.Open(path.c_str());
        if (fd < 0) {
            if (fd != -ENOENT) last = fd;
            continue;
        }
        const VenusNode node = ClassifyVenusNode(ops, fd);
        ops.Close(fd);
        if (node == wanted) return path;
    }
    if (error != nullptr) *error = last;
    return {};
}

struct VenusCaps {
    struct Codec {
        uint32_t fourcc = 0;
        bool sizes_known = false;
        uint32_t min_width = 0, max_width = 0, step_width = 0;
        uint32_t min_height = 0, max_height = 0, step_height = 0;
        bool accepted = false;    // S_FMT keeps the format
        uint32_t sizeimage = 0;  // default input buffer size
    };
    std::string driver, card;
    std::vector<uint32_t> output_formats, capture_formats;
    std::vector<Codec> codecs;
};

inline int ProbeVenusCaps(V4l2Ops& ops, const std::string& path, VenusCaps* out) {
    *out = VenusCaps{};
    const int fd = ops.Open(path.c_str());
    if (fd < 0) return fd;
    struct v4l2_capability cap {};
    int rc = ops.Ioctl(fd, VIDIOC_QUERYCAP, &cap);
    if (rc < 0) {
        ops.Close(fd);
        return rc;
    }
    out->driver = reinterpret_cast<const char*>(cap.driver);
    out->card = reinterpret_cast<const char*>(cap.card);
    const auto list = [&](uint32_t type, std::vector<uint32_t>* formats) {
        for (uint32_t i = 0; i < 64; ++i) {
            struct v4l2_fmtdesc d {};
            d.index = i;
            d.type = type;
            if (ops.Ioctl(fd, VIDIOC_ENUM_FMT, &d) < 0) break;
            formats->push_back(d.pixelformat);
        }
    };
    list(V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE, &out->output_formats);
    list(V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE, &out->capture_formats);
    for (const uint32_t fourcc : {kFmtH264, kFmtHevc, kFmtVp8, kFmtVp9}) {
        VenusCaps::Codec c;
        c.fourcc = fourcc;
        // The limits belong to the codec that is set, so select it first.
        struct v4l2_format f {};
        f.type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
        f.fmt.pix_mp.pixelformat = fourcc;
        f.fmt.pix_mp.width = 1920;
        f.fmt.pix_mp.height = 1080;
        f.fmt.pix_mp.num_planes = 1;
        if (ops.Ioctl(fd, VIDIOC_S_FMT, &f) >= 0) {
            c.accepted = f.fmt.pix_mp.pixelformat == fourcc;
            c.sizeimage = f.fmt.pix_mp.plane_fmt[0].sizeimage;
        }
        struct v4l2_frmsizeenum s {};
        s.pixel_format = fourcc;
        if (ops.Ioctl(fd, VIDIOC_ENUM_FRAMESIZES, &s) >= 0 && s.type != V4L2_FRMSIZE_TYPE_DISCRETE) {
            c.sizes_known = true;
            c.min_width = s.stepwise.min_width;
            c.max_width = s.stepwise.max_width;
            c.step_width = s.stepwise.step_width;
            c.min_height = s.stepwise.min_height;
            c.max_height = s.stepwise.max_height;
            c.step_height = s.stepwise.step_height;
        }
        out->codecs.push_back(c);
    }
    ops.Close(fd);
    return 0;
}

// ---- Capture buffers ----

struct Nv12Layout {
    uint32_t stride = 0;
    uint32_t uv_offset = 0;
    uint64_t pixel_bytes = 0;  // both planes
    uint64_t alloc_size = 0;   // may be larger, e.g. for gralloc metadata
};

// Same numbers as w737::gralloc::compute_layout() for YCBCR_420_888 (checked by --self-test of the service),
// without the metadata page.
inline Nv12Layout ReferenceNv12Layout(uint32_t width, uint32_t height) {
    const auto align = [](uint32_t v, uint32_t a) { return (v + a - 1) & ~(a - 1); };
    Nv12Layout l;
    l.stride = align(width, 128);
    l.uv_offset = l.stride * align(height, 32);
    l.pixel_bytes = static_cast<uint64_t>(l.uv_offset) + static_cast<uint64_t>(l.stride) * align((height + 1) / 2, 16);
    l.pixel_bytes = (l.pixel_bytes + 4095) & ~static_cast<uint64_t>(4095);
    l.alloc_size = l.pixel_bytes;
    return l;
}

// A DMA-BUF. The holder of a frame keeps the memory alive after the decoder has dropped it from the queue,
// which is why a resolution change never has to wait for frames that are still on screen.
class CaptureBuffer {
public:
    CaptureBuffer(V4l2Ops& ops, int fd, uint64_t size, uint8_t* address)
        : ops_(ops), fd_(fd), size_(size), address_(address) {}
    CaptureBuffer(const CaptureBuffer&) = delete;
    CaptureBuffer& operator=(const CaptureBuffer&) = delete;
    ~CaptureBuffer() {
        if (address_ != nullptr) ops_.Unmap(address_, size_);
        ops_.Close(fd_);
    }

    int fd() const { return fd_; }
    uint64_t size() const { return size_; }
    uint8_t* address() const { return address_; }  // nullptr unless DecoderConfig::map_capture

private:
    V4l2Ops& ops_;
    const int fd_;
    const uint64_t size_;
    uint8_t* const address_;
};

struct DecodedFrame {
    std::shared_ptr<CaptureBuffer> buffer;  // nullptr with DecoderConfig::external_capture
    uint32_t generation = 0;                // with index: argument of ReleaseFrame()
    uint32_t index = 0;
    int64_t timestamp_us = 0;
    uint32_t coded_width = 0, coded_height = 0;
    uint32_t stride = 0, uv_offset = 0;
    int32_t crop_left = 0, crop_top = 0;
    uint32_t crop_width = 0, crop_height = 0;
    // V4L2_COLORSPACE_*, V4L2_YCBCR_ENC_*, V4L2_QUANTIZATION_*, V4L2_XFER_FUNC_*; 0 is "default", i.e. unknown.
    uint32_t colorspace = 0, ycbcr_enc = 0, quantization = 0, xfer_func = 0;
};

// The capture queue after a resolution change.
struct CaptureFormat {
    DecodedFrame frame;  // geometry and colours that every picture will have
    uint64_t pixel_bytes = 0;
    uint32_t min_buffers = 0;  // what the driver asks for
    uint32_t slots = 0;
};

class DecoderClient {
public:
    virtual ~DecoderClient() = default;
    // Return true to keep the frame until ReleaseFrame(), false to give it back at once.
    virtual bool OnFrame(const DecodedFrame& frame) = 0;
    // Every frame of the stream has been delivered. status is -ETIMEDOUT if the firmware never confirmed it.
    virtual void OnEndOfStream(int status) = 0;
    // The old capture buffers are out of the driver; with external_capture every slot is empty again.
    virtual void OnFormatChanged(const CaptureFormat& /*format*/) {}
    // The picture of this input is damaged and will not come.
    virtual void OnFrameLost(int64_t /*timestamp_us*/) {}
};

struct DecoderConfig {
    uint32_t codec = kFmtH264;
    uint32_t width_hint = 320;  // only sizes the first internal buffers; the stream decides
    uint32_t height_hint = 240;
    uint32_t input_buffers = 4;
    uint32_t input_buffer_size = 2u << 20;
    uint32_t extra_capture_buffers = 4;  // above the driver's minimum, for frames held by the client
    Nv12Layout (*layout)(uint32_t width, uint32_t height) = ReferenceNv12Layout;
    // The client supplies the capture buffers with QueueCaptureSlot(), one by one and at any time after
    // OnFormatChanged(). The queue streams from the start, also with fewer buffers than it has slots.
    bool external_capture = false;
    bool map_capture = false;
    int capture_fill = -1;  // 0..255: fill new capture buffers with this byte (needs map_capture)
    int last_timeout_ms = 500;
    int drain_timeout_ms = 3000;
};

struct DecoderStats {
    uint32_t inputs = 0;
    uint32_t frames = 0;
    uint32_t bad_frames = 0;       // flagged ERROR with data, i.e. corrupt
    uint32_t empty_buffers = 0;    // returned without a picture
    uint32_t format_changes = 0;   // including the first one
    uint32_t last_timeouts = 0;    // no LAST buffer at a resolution change
    uint32_t eos_events = 0;
    uint32_t stop_commands = 0;
    uint32_t capture_buffers = 0;  // in the current set
    uint32_t min_capture_buffers = 0;
    uint32_t bytesperline = 0;
    uint32_t sizeimage = 0;
};

// ---- Decoder ----

class VenusDecoder {
public:
    VenusDecoder(V4l2Ops& ops, DecoderClient& client, const DecoderConfig& config)
        : ops_(ops), client_(client), config_(config) {}
    VenusDecoder(const VenusDecoder&) = delete;
    VenusDecoder& operator=(const VenusDecoder&) = delete;
    ~VenusDecoder() { Close(); }

    int Open(const std::string& path) {
        if (fd_ >= 0) return -EBUSY;
        fd_ = ops_.Open(path.c_str());
        if (fd_ < 0) {
            const int rc = fd_;
            fd_ = -1;
            return Fail(rc, "open");
        }
        for (const uint32_t type : {V4L2_EVENT_SOURCE_CHANGE, V4L2_EVENT_EOS}) {
            struct v4l2_event_subscription sub {};
            sub.type = type;
            const int rc = ops_.Ioctl(fd_, VIDIOC_SUBSCRIBE_EVENT, &sub);
            if (rc < 0) return Fail(rc, "SUBSCRIBE_EVENT");
        }
        struct v4l2_format f {};
        f.type = kOutput;
        f.fmt.pix_mp.pixelformat = config_.codec;
        f.fmt.pix_mp.width = config_.width_hint;
        f.fmt.pix_mp.height = config_.height_hint;
        f.fmt.pix_mp.num_planes = 1;
        f.fmt.pix_mp.plane_fmt[0].sizeimage = config_.input_buffer_size;
        int rc = ops_.Ioctl(fd_, VIDIOC_S_FMT, &f);
        if (rc < 0) return Fail(rc, "S_FMT(OUTPUT)");
        if (f.fmt.pix_mp.pixelformat != config_.codec) return Fail(-EOPNOTSUPP, "S_FMT(OUTPUT): codec replaced");
        rc = SetUpInput();
        if (rc < 0) return rc;
        return StreamOn(kOutput);
    }

    void Close() {
        if (fd_ >= 0) {
            if (capture_streaming_) StreamOff(kCapture);
            if (output_streaming_) StreamOff(kOutput);
        }
        for (Input& in : inputs_) {
            if (in.address != nullptr) ops_.Unmap(in.address, in.length);
        }
        inputs_.clear();
        captures_.clear();
        if (fd_ >= 0) ops_.Close(fd_);
        fd_ = -1;
    }

    // One access unit. -EAGAIN: no free input buffer, call Process() first.
    int QueueInput(const uint8_t* data, size_t size, int64_t timestamp_us) {
        return QueueInput(nullptr, 0, data, size, timestamp_us);
    }

    // The same with other data, such as parameter sets, in front of it.
    int QueueInput(const uint8_t* prefix, size_t prefix_size, const uint8_t* data, size_t size, int64_t timestamp_us) {
        if (error_ != 0) return error_;
        if (fd_ < 0) return -EBADF;
        if (draining_) return -EBUSY;
        // An empty buffer would end the stream inside the firmware.
        if (data == nullptr || size == 0) return -EINVAL;
        const auto in = std::find_if(inputs_.begin(), inputs_.end(), [](const Input& i) { return !i.queued; });
        if (in == inputs_.end()) return -EAGAIN;
        if (size > in->length || prefix_size > in->length - size) return -EMSGSIZE;
        if (stopped_) {
            const int rc = Resume();
            if (rc < 0) return rc;
        }
        if (prefix_size > 0) std::memcpy(in->address, prefix, prefix_size);
        std::memcpy(in->address + prefix_size, data, size);
        Buffer b(kOutput, V4L2_MEMORY_MMAP, static_cast<uint32_t>(in - inputs_.begin()));
        b.plane.bytesused = static_cast<uint32_t>(prefix_size + size);
        b.plane.length = static_cast<uint32_t>(in->length);
        b.v4l2.timestamp.tv_sec = static_cast<decltype(b.v4l2.timestamp.tv_sec)>(timestamp_us / 1000000);
        b.v4l2.timestamp.tv_usec = static_cast<decltype(b.v4l2.timestamp.tv_usec)>(timestamp_us % 1000000);
        const int rc = ops_.Ioctl(fd_, VIDIOC_QBUF, b.get());
        if (rc < 0) return Fail(rc, "QBUF(OUTPUT)");
        in->queued = true;
        has_queued_input_ = true;
        ++stats_.inputs;
        return 0;
    }

    // Ends the stream; OnEndOfStream() follows from Process() after the last frame.
    int Drain() {
        if (error_ != 0) return error_;
        if (fd_ < 0) return -EBADF;
        if (draining_) return 0;
        draining_ = true;
        stop_sent_ = false;
        drain_deadline_ms_ = ops_.NowMs() + config_.drain_timeout_ms;
        return MaybeSendStop();
    }

    // Drops everything in flight. The next input should be a key frame.
    int Flush() {
        if (error_ != 0) return error_;
        if (fd_ < 0) return -EBADF;
        draining_ = stop_sent_ = false;
        int rc = ReadEvents();
        if (rc < 0) return rc;
        if (change_pending_ && capture_streaming_ && (rc = SetUpCapture()) < 0) return rc;
        if ((rc = StreamOff(kOutput)) < 0) return rc;
        const bool had_capture = capture_streaming_;
        if (had_capture) {
            rc = StreamOff(kCapture);
            if (rc < 0) return rc;
        }
        for (Input& in : inputs_) in.queued = false;
        for (Capture& c : captures_) {
            if (c.owner == Owner::kDriver) c.owner = Owner::kIdle;
        }
        has_queued_input_ = stopped_ = false;
        last_seen_ = trigger_sent_ = false;
        // A change announced since the check above is still unanswered: no buffer was queued after it. The driver
        // then restarts in its "resolution changed" state without starting the firmware, and Process() goes on.
        if ((rc = ReadEvents()) < 0) return rc;
        change_deadline_ms_ = ops_.NowMs() + config_.last_timeout_ms;
        rc = StreamOn(kOutput);
        if (rc < 0 || !had_capture) return rc;
        rc = QueueIdleCaptures();
        return rc < 0 ? rc : StreamOn(kCapture);
    }

    // Waits up to timeout_ms for the driver and handles everything that is ready.
    int Process(int timeout_ms) {
        if (error_ != 0) return error_;
        if (fd_ < 0) return -EBADF;
        if (draining_ && !has_queued_input_) {  // nothing was decoded, so there is nothing to wait for
            FinishDrain(0);
            return 0;
        }
        const short events = PollEvents();
        short revents = 0;
        int rc = ops_.Poll(fd_, events, timeout_ms, &revents);
        if (rc < 0) return Fail(rc, "poll");
        rc = ReadEvents();
        if (rc < 0) return rc;
        if ((rc = ReclaimInputs()) < 0) return rc;
        if ((rc = ReadCaptures()) < 0) return rc;
        // After a session error the driver fails both queues, and DQBUF above has returned -EIO unless one of
        // them had stopped before.
        if ((revents & (POLLERR | POLLHUP)) != 0 && (events & (POLLIN | POLLOUT)) != 0) {
            return Fail(-EIO, "POLLERR");
        }
        if ((rc = AdvanceFormatChange()) < 0) return rc;
        if (last_seen_ && !change_pending_ && draining_) FinishDrain(0);
        // Without a buffer to write to the firmware cannot finish, however long the client keeps them all.
        if (draining_ && capture_streaming_ && CapturesQueued() == 0) ExtendDrain();
        if (draining_ && ops_.NowMs() >= drain_deadline_ms_) FinishDrain(-ETIMEDOUT);
        return error_;
    }

    void ReleaseFrame(uint32_t generation, uint32_t index) {
        if (generation != generation_ || index >= captures_.size()) return;  // from before a resolution change
        if (captures_[index].owner != Owner::kClient) return;
        captures_[index].owner = Owner::kIdle;
        if (error_ == 0 && fd_ >= 0 && capture_streaming_ && !change_pending_ && !last_seen_) QueueCapture(index);
    }

    // For a client that waits on several descriptors: poll fd() for PollEvents(), then call Process(0). Call it
    // also from time to time while HasDeadline().
    int fd() const { return fd_; }
    short PollEvents() const {
        short events = POLLPRI;
        // Asking for a queue that has no buffers makes the driver report POLLERR.
        if (InputsQueued() > 0) events = static_cast<short>(events | POLLOUT);
        if (capture_streaming_ && !last_seen_ && CapturesQueued() > 0) events = static_cast<short>(events | POLLIN);
        return events;
    }
    bool HasDeadline() const { return draining_ || (change_pending_ && capture_streaming_); }

    // external_capture only. A slot is free unless the driver has its buffer.
    bool CanQueueCapture() const {
        return error_ == 0 && fd_ >= 0 && capture_streaming_ && !change_pending_ && !last_seen_;
    }
    // Gives the driver a DMA-BUF in this slot, a new one or the one it had before. The descriptor must stay
    // open until the picture comes or OnFormatChanged() is called: a flush queues it again. A picture that
    // OnFrame() refuses (false) goes back to the driver by itself. -EAGAIN: not now, see CanQueueCapture().
    int QueueCaptureSlot(uint32_t slot, int dmabuf_fd, uint64_t size) {
        if (error_ != 0) return error_;
        if (!config_.external_capture || slot >= captures_.size() || dmabuf_fd < 0 || size > UINT32_MAX) return -EINVAL;
        if (captures_[slot].owner == Owner::kDriver) return -EBUSY;
        if (!CanQueueCapture()) return -EAGAIN;
        captures_[slot].fd = dmabuf_fd;
        captures_[slot].size = size;
        return QueueCapture(slot);
    }

    size_t FreeInputs() const { return inputs_.size() - InputsQueued(); }
    int error() const { return error_; }
    const std::string& error_text() const { return error_text_; }
    const DecoderStats& stats() const { return stats_; }

private:
    static constexpr uint32_t kOutput = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
    static constexpr uint32_t kCapture = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;

    enum class Owner { kEmpty, kIdle, kDriver, kClient };  // kEmpty: external_capture, no buffer yet
    struct Input {
        uint8_t* address = nullptr;
        size_t length = 0;
        bool queued = false;
    };
    struct Capture {
        std::shared_ptr<CaptureBuffer> buffer;
        int fd = -1;
        uint64_t size = 0;
        Owner owner = Owner::kIdle;
    };
    // v4l2_buffer with its single plane. Not copyable: v4l2 points to plane.
    struct Buffer {
        Buffer(uint32_t type, uint32_t memory, uint32_t index) {
            v4l2.type = type;
            v4l2.memory = memory;
            v4l2.index = index;
            v4l2.field = V4L2_FIELD_NONE;
            v4l2.length = 1;
            v4l2.m.planes = &plane;
        }
        Buffer(const Buffer&) = delete;
        Buffer& operator=(const Buffer&) = delete;
        struct v4l2_buffer* get() { return &v4l2; }
        struct v4l2_plane plane {};
        struct v4l2_buffer v4l2 {};
    };

    int Fail(int rc, const char* what) {
        if (error_ == 0) {
            error_ = rc;
            error_text_ = std::string(what) + ": " + std::strerror(-rc);
        }
        return rc;
    }

    size_t InputsQueued() const {
        return static_cast<size_t>(
                std::count_if(inputs_.begin(), inputs_.end(), [](const Input& i) { return i.queued; }));
    }
    size_t CapturesQueued() const {
        return static_cast<size_t>(std::count_if(captures_.begin(), captures_.end(),
                                                 [](const Capture& c) { return c.owner == Owner::kDriver; }));
    }

    int StreamOn(uint32_t type) {
        int arg = static_cast<int>(type);
        const int rc = ops_.Ioctl(fd_, VIDIOC_STREAMON, &arg);
        if (rc < 0) return Fail(rc, type == kOutput ? "STREAMON(OUTPUT)" : "STREAMON(CAPTURE)");
        (type == kOutput ? output_streaming_ : capture_streaming_) = true;
        return 0;
    }
    int StreamOff(uint32_t type) {
        int arg = static_cast<int>(type);
        const int rc = ops_.Ioctl(fd_, VIDIOC_STREAMOFF, &arg);
        (type == kOutput ? output_streaming_ : capture_streaming_) = false;
        return rc < 0 ? Fail(rc, type == kOutput ? "STREAMOFF(OUTPUT)" : "STREAMOFF(CAPTURE)") : 0;
    }

    int RequestBuffers(uint32_t type, uint32_t memory, uint32_t* count) {
        struct v4l2_requestbuffers r {};
        r.type = type;
        r.memory = memory;
        r.count = *count;
        const int rc = ops_.Ioctl(fd_, VIDIOC_REQBUFS, &r);
        *count = r.count;
        return rc;
    }

    int SetUpInput() {
        uint32_t count = config_.input_buffers;
        const int rc = RequestBuffers(kOutput, V4L2_MEMORY_MMAP, &count);
        if (rc < 0) return Fail(rc, "REQBUFS(OUTPUT)");
        for (uint32_t i = 0; i < count; ++i) {
            Buffer b(kOutput, V4L2_MEMORY_MMAP, i);
            const int query = ops_.Ioctl(fd_, VIDIOC_QUERYBUF, b.get());
            if (query < 0) return Fail(query, "QUERYBUF(OUTPUT)");
            Input in;
            in.length = b.plane.length;
            in.address = static_cast<uint8_t*>(ops_.Map(fd_, in.length, b.plane.m.mem_offset));
            if (in.address == nullptr) return Fail(-ENOMEM, "mmap(OUTPUT)");
            inputs_.push_back(in);
        }
        return inputs_.empty() ? Fail(-ENOMEM, "REQBUFS(OUTPUT): no buffers") : 0;
    }

    int ReadEvents() {
        for (int i = 0; i < 64; ++i) {
            struct v4l2_event ev {};
            const int rc = ops_.Ioctl(fd_, VIDIOC_DQEVENT, &ev);
            if (rc == -ENOENT || rc == -EAGAIN) return 0;
            if (rc < 0) return Fail(rc, "DQEVENT");
            if (ev.type == V4L2_EVENT_EOS) ++stats_.eos_events;
            if (ev.type == V4L2_EVENT_SOURCE_CHANGE &&
                (ev.u.src_change.changes & V4L2_EVENT_SRC_CH_RESOLUTION) != 0 && !change_pending_) {
                change_pending_ = true;
                trigger_sent_ = false;
                change_deadline_ms_ = ops_.NowMs() + config_.last_timeout_ms;
            }
        }
        return 0;
    }

    int ReclaimInputs() {
        while (InputsQueued() > 0) {
            Buffer b(kOutput, V4L2_MEMORY_MMAP, 0);
            const int rc = ops_.Ioctl(fd_, VIDIOC_DQBUF, b.get());
            if (rc == -EAGAIN) return 0;
            if (rc < 0) return Fail(rc, "DQBUF(OUTPUT)");
            if (b.v4l2.index >= inputs_.size()) return Fail(-EPROTO, "DQBUF(OUTPUT): bad index");
            inputs_[b.v4l2.index].queued = false;
        }
        return 0;
    }

    int ReadCaptures() {
        while (capture_streaming_ && !last_seen_ && CapturesQueued() > 0) {
            Buffer b(kCapture, V4L2_MEMORY_DMABUF, 0);
            const int rc = ops_.Ioctl(fd_, VIDIOC_DQBUF, b.get());
            if (rc == -EAGAIN) return 0;
            if (rc == -EPIPE) {  // the LAST buffer has already been taken
                last_seen_ = true;
                break;
            }
            if (rc < 0) return Fail(rc, "DQBUF(CAPTURE)");
            const uint32_t index = b.v4l2.index;
            if (index >= captures_.size()) return Fail(-EPROTO, "DQBUF(CAPTURE): bad index");
            captures_[index].owner = Owner::kIdle;
            const bool failed = (b.v4l2.flags & V4L2_BUF_FLAG_ERROR) != 0;
            if ((b.v4l2.flags & V4L2_BUF_FLAG_LAST) != 0) last_seen_ = true;
            if (b.plane.bytesused == 0) {
                ++stats_.empty_buffers;
            } else if (failed) {
                ++stats_.bad_frames;
                client_.OnFrameLost(Timestamp(b));
            } else {
                Deliver(index, b);
            }
            // The event of a resolution change is queued before its LAST buffer; read it now, so that the
            // buffer is neither taken for the end of the stream nor given back to the old set.
            const int events = ReadEvents();
            if (events < 0) return events;
            if (captures_[index].owner == Owner::kIdle && !last_seen_ && !change_pending_) {
                const int queued = QueueCapture(index);
                if (queued < 0) return queued;
            }
        }
        return 0;
    }

    void Deliver(uint32_t index, const Buffer& b) {
        DecodedFrame f = format_;
        f.buffer = captures_[index].buffer;
        f.generation = generation_;
        f.index = index;
        f.timestamp_us = Timestamp(b);
        ++stats_.frames;
        ExtendDrain();  // still making progress
        captures_[index].owner = Owner::kClient;  // before the callback, which may already release it
        const bool keep = client_.OnFrame(f);
        if (!keep && captures_[index].owner == Owner::kClient) captures_[index].owner = Owner::kIdle;
    }

    static int64_t Timestamp(const Buffer& b) {
        return static_cast<int64_t>(b.v4l2.timestamp.tv_sec) * 1000000 + b.v4l2.timestamp.tv_usec;
    }
    void ExtendDrain() { drain_deadline_ms_ = ops_.NowMs() + config_.drain_timeout_ms; }

    int QueueCapture(uint32_t index) {
        Buffer b(kCapture, V4L2_MEMORY_DMABUF, index);
        b.plane.m.fd = captures_[index].fd;
        b.plane.length = static_cast<uint32_t>(captures_[index].size);
        const int rc = ops_.Ioctl(fd_, VIDIOC_QBUF, b.get());
        if (rc < 0) return Fail(rc, "QBUF(CAPTURE)");
        captures_[index].owner = Owner::kDriver;
        return 0;
    }
    int QueueIdleCaptures() {
        for (uint32_t i = 0; i < captures_.size(); ++i) {
            if (captures_[i].owner != Owner::kIdle) continue;
            const int rc = QueueCapture(i);
            if (rc < 0) return rc;
        }
        return 0;
    }

    // Resolution change: take the frames of the old size up to LAST, then replace the capture queue.
    int AdvanceFormatChange() {
        if (!change_pending_) return 0;
        if (capture_streaming_ && !last_seen_) {
            // The driver marks LAST on the next capture buffer it is given, so hand it a single one; it comes
            // back at once and is not decoded into.
            if (!trigger_sent_) {
                const auto idle = std::find_if(captures_.begin(), captures_.end(),
                                               [](const Capture& c) { return c.owner == Owner::kIdle; });
                if (idle != captures_.end()) {
                    const int rc = QueueCapture(static_cast<uint32_t>(idle - captures_.begin()));
                    if (rc < 0) return rc;
                    trigger_sent_ = true;
                }
            }
            if (CapturesQueued() > 0) {
                if (ops_.NowMs() < change_deadline_ms_) return 0;
                ++stats_.last_timeouts;
            }
        }
        return SetUpCapture();
    }

    int SetUpCapture() {
        if (capture_streaming_) {
            const int rc = StreamOff(kCapture);
            if (rc < 0) return rc;
        }
        if (!captures_.empty()) {
            uint32_t none = 0;
            const int rc = RequestBuffers(kCapture, V4L2_MEMORY_DMABUF, &none);
            if (rc < 0) return Fail(rc, "REQBUFS(CAPTURE, 0)");
            captures_.clear();
        }
        ++generation_;

        struct v4l2_format f {};
        f.type = kCapture;
        int rc = ops_.Ioctl(fd_, VIDIOC_G_FMT, &f);
        if (rc < 0) return Fail(rc, "G_FMT(CAPTURE)");
        const struct v4l2_pix_format_mplane& pix = f.fmt.pix_mp;
        if (pix.pixelformat != kFmtNv12) return Fail(-EOPNOTSUPP, "G_FMT(CAPTURE): not 8-bit NV12");
        format_ = DecodedFrame{};
        format_.coded_width = pix.width;
        format_.coded_height = pix.height;
        format_.stride = pix.plane_fmt[0].bytesperline;
        format_.uv_offset = format_.stride * pix.height;
        format_.crop_width = pix.width;
        format_.crop_height = pix.height;
        format_.colorspace = pix.colorspace;
        format_.ycbcr_enc = pix.ycbcr_enc;
        format_.quantization = pix.quantization;
        format_.xfer_func = pix.xfer_func;
        struct v4l2_selection sel {};
        sel.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        sel.target = V4L2_SEL_TGT_COMPOSE;
        if (ops_.Ioctl(fd_, VIDIOC_G_SELECTION, &sel) >= 0 && sel.r.width > 0 && sel.r.height > 0) {
            format_.crop_left = sel.r.left;
            format_.crop_top = sel.r.top;
            format_.crop_width = sel.r.width;
            format_.crop_height = sel.r.height;
        }
        rc = ops_.Ioctl(fd_, VIDIOC_S_FMT, &f);  // same format; see the notes at the top of this file
        if (rc < 0) return Fail(rc, "S_FMT(CAPTURE)");
        const Nv12Layout layout = config_.layout(pix.width, pix.height);
        stats_.bytesperline = format_.stride;
        stats_.sizeimage = pix.plane_fmt[0].sizeimage;
        if (layout.stride != format_.stride || layout.uv_offset != format_.uv_offset ||
            layout.pixel_bytes < stats_.sizeimage || layout.alloc_size < layout.pixel_bytes) {
            return Fail(-EPROTO, "gralloc and Venus disagree about the NV12 layout");
        }

        struct v4l2_control min {};
        min.id = V4L2_CID_MIN_BUFFERS_FOR_CAPTURE;
        rc = ops_.Ioctl(fd_, VIDIOC_G_CTRL, &min);
        if (rc < 0) return Fail(rc, "G_CTRL(MIN_BUFFERS_FOR_CAPTURE)");
        stats_.min_capture_buffers = static_cast<uint32_t>(std::max(min.value, 1));
        uint32_t count = std::min<uint32_t>(stats_.min_capture_buffers + config_.extra_capture_buffers, 32);
        rc = RequestBuffers(kCapture, V4L2_MEMORY_DMABUF, &count);
        if (rc < 0) return Fail(rc, "REQBUFS(CAPTURE)");
        if (config_.external_capture) {
            Capture empty;
            empty.owner = Owner::kEmpty;
            captures_.assign(count, empty);
        }
        for (uint32_t i = 0; i < count && !config_.external_capture; ++i) {
            rc = AddCapture(layout);
            if (rc < 0) return rc;
        }
        stats_.capture_buffers = count;
        ++stats_.format_changes;
        change_pending_ = last_seen_ = trigger_sent_ = false;
        rc = QueueIdleCaptures();
        if (rc < 0) return rc;
        rc = StreamOn(kCapture);
        if (rc < 0) return rc;
        CaptureFormat format;
        format.frame = format_;
        format.pixel_bytes = layout.pixel_bytes;
        format.min_buffers = stats_.min_capture_buffers;
        format.slots = count;
        client_.OnFormatChanged(format);
        rc = StartCommand();
        if (rc < 0) return rc;
        return MaybeSendStop();
    }

    int AddCapture(const Nv12Layout& layout) {
        const int fd = ops_.AllocDmaBuf(layout.alloc_size);
        if (fd < 0) return Fail(fd, "dma_heap allocation");
        uint8_t* address = nullptr;
        if (config_.map_capture) {
            address = static_cast<uint8_t*>(ops_.Map(fd, layout.alloc_size, 0));
            if (address == nullptr) {
                ops_.Close(fd);
                return Fail(-ENOMEM, "mmap(CAPTURE)");
            }
            if (config_.capture_fill >= 0) {
                ops_.SyncDmaBuf(fd, DMA_BUF_SYNC_START | DMA_BUF_SYNC_WRITE);
                std::memset(address, config_.capture_fill, layout.pixel_bytes);
                ops_.SyncDmaBuf(fd, DMA_BUF_SYNC_END | DMA_BUF_SYNC_WRITE);
            }
        }
        Capture c;
        c.buffer = std::make_shared<CaptureBuffer>(ops_, fd, layout.alloc_size, address);
        c.fd = fd;
        c.size = layout.alloc_size;
        captures_.push_back(std::move(c));
        return 0;
    }

    // Has no effect in the driver unless it is stopped after a drain.
    int StartCommand() {
        struct v4l2_decoder_cmd cmd {};
        cmd.cmd = V4L2_DEC_CMD_START;
        const int rc = ops_.Ioctl(fd_, VIDIOC_DECODER_CMD, &cmd);
        return rc < 0 ? Fail(rc, "DEC_CMD_START") : 0;
    }

    // STOP goes out only when the driver will act on it: capture streams, no resolution change is under way
    // and the firmware has an input address to reuse.
    int MaybeSendStop() {
        if (!draining_ || stop_sent_ || !has_queued_input_ || !capture_streaming_) return 0;
        // A change that is announced but not read yet counts too: after a flush the driver is then not really
        // streaming, and it would drop the command.
        int rc = ReadEvents();
        if (rc < 0) return rc;
        if (change_pending_) return 0;
        struct v4l2_decoder_cmd cmd {};
        cmd.cmd = V4L2_DEC_CMD_STOP;
        rc = ops_.Ioctl(fd_, VIDIOC_DECODER_CMD, &cmd);
        if (rc < 0) return Fail(rc, "DEC_CMD_STOP");
        stop_sent_ = true;
        ++stats_.stop_commands;
        return 0;
    }

    void FinishDrain(int status) {
        draining_ = stop_sent_ = has_queued_input_ = false;
        stopped_ = last_seen_;
        client_.OnEndOfStream(status);
    }

    // Input after the end of a stream, without a flush in between.
    int Resume() {
        const int rc = StartCommand();
        if (rc < 0) return rc;
        stopped_ = last_seen_ = false;
        return QueueIdleCaptures();
    }

    V4l2Ops& ops_;
    DecoderClient& client_;
    const DecoderConfig config_;
    int fd_ = -1;
    int error_ = 0;
    std::string error_text_;
    DecoderStats stats_;

    std::vector<Input> inputs_;
    std::vector<Capture> captures_;
    DecodedFrame format_;  // everything but the buffer
    uint32_t generation_ = 0;
    bool output_streaming_ = false;
    bool capture_streaming_ = false;

    bool has_queued_input_ = false;  // since the start of the stream, the last flush or the last drain
    bool draining_ = false;
    bool stop_sent_ = false;
    bool stopped_ = false;  // drained; the driver waits for START
    int64_t drain_deadline_ms_ = 0;

    bool change_pending_ = false;  // SOURCE_CHANGE seen, new capture queue not running yet
    bool last_seen_ = false;       // LAST taken from the capture queue
    bool trigger_sent_ = false;
    int64_t change_deadline_ms_ = 0;
};

}  // namespace w737::codec2
