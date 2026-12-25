// SPDX-License-Identifier: Apache-2.0
// Model of the Venus decoder driver for tests: the state machine of vdec.c (Linux 6.12, with kernel patch
// 0005) on top of a firmware that "decodes" the vectors of w737_venus_vectors.h by recognizing them.
// Time is simulated, so nothing sleeps, unless real_time is set. The V4l2Ops calls may come from any thread;
// set the configuration before the first one and read the observations after the last.
#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "w737_venus_decoder.h"
#include "w737_venus_vectors.h"
#include "w737_vp9_parser.h"

namespace w737::codec2::selftest {

namespace fake {

enum class NodeKind { kCamera, kEncoder, kDecoder };
enum class State { kDeinit, kInit, kCaptureSetup, kStopped, kSeek, kDecoding, kDrain, kDrc };
struct Picture {
    bool end_of_stream = false;
    bool shown = false;
    uint32_t width = 0, height = 0;
    uint8_t y = 0, u = 0, v = 0;
    struct timeval timestamp {};
};
struct OutBuffer {
    std::vector<uint8_t> memory;
    bool queued = false;
    uint32_t used = 0;
    struct timeval timestamp {};
};
struct CapBuffer {
    std::shared_ptr<std::vector<uint8_t>> memory;
    bool queued = false;
};
struct FirmwareInput {
    bool end_of_stream = false;
    uint32_t index = 0;
};
struct Done {
    uint32_t index = 0;
    uint32_t flags = 0;
    uint32_t used = 0;
    struct timeval timestamp {};
};
struct Session {
    NodeKind kind = NodeKind::kDecoder;
    // vb2
    std::vector<OutBuffer> out;
    std::vector<CapBuffer> cap;
    bool out_streaming = false, cap_streaming = false, error = false, last_dequeued = false;
    std::deque<uint32_t> out_done, out_waiting;
    std::deque<Done> cap_done;
    std::deque<uint32_t> cap_waiting;  // queued, not given to the firmware yet
    std::deque<struct v4l2_event> events;
    // struct venus_inst
    State state = State::kDeinit;
    bool streamon_out = false, streamon_cap = false;
    bool reconfig = false, next_buf_last = false, drain_active = false;
    bool source_change_subscribed = false, last_input_addr = false;
    uint32_t codec = kFmtH264, width = 96, height = 96, input_size = 0;
    uint32_t crop_width = 96, crop_height = 96;
    uint64_t output_size = 0;  // what new capture buffers are checked against
    // firmware
    std::deque<FirmwareInput> input;
    std::deque<uint32_t> capture;
    std::deque<Picture> pictures;
    std::optional<Picture> new_size;  // announced once the pictures before it are out
    bool halted = false;              // waits for the new capture queue
    uint32_t fw_width = 0, fw_height = 0;
    Picture last_picture, hidden_picture;
};

}  // namespace fake

class FakeVenus : public V4l2Ops {
public:
    using NodeKind = fake::NodeKind;

    // ---- Configuration ----
    std::map<std::string, NodeKind> nodes{{"/dev/video0", NodeKind::kCamera},
                                          {"/dev/video1", NodeKind::kEncoder},
                                          {"/dev/video2", NodeKind::kDecoder}};
    int open_error = 0;        // for every node
    bool real_time = false;    // for tests with threads
    bool eager = false;        // the firmware works during every call instead of only during poll()
    bool late_change = false;  // it also works right before STREAMOFF(OUTPUT)
    bool lose_last = false;    // never flag LAST at a resolution change
    bool ten_bit = false;      // the stream decodes to P010
    uint32_t colorspace = 0;   // reported by G_FMT(CAPTURE), with BT.709 for the other fields
    std::map<unsigned int, int> fail_next;  // request -> errno, once

    // ---- Observations ----
    int violations = 0;     // things that would upset the real driver or firmware
    int ignored_stops = 0;  // DEC_CMD_STOP before both queues streamed
    int stops = 0;
    size_t OpenFds() const {
        const std::lock_guard<std::recursive_mutex> lock(mu_);
        return sessions_.size() + dmabufs_.size();
    }
    size_t mappings = 0;
    int cameras_opened = 0;

    // For a test that plays the client: the memory behind a DMA-BUF.
    std::shared_ptr<std::vector<uint8_t>> Memory(int fd) const {
        const std::lock_guard<std::recursive_mutex> lock(mu_);
        const auto it = dmabufs_.find(fd);
        return it == dmabufs_.end() ? nullptr : it->second;
    }
    // Another descriptor for the same DMA-BUF.
    int AddDmaBuf(std::shared_ptr<std::vector<uint8_t>> memory) {
        const std::lock_guard<std::recursive_mutex> lock(mu_);
        const int fd = next_fd_++;
        dmabufs_[fd] = std::move(memory);
        return fd;
    }

    void BreakSession() {
        const std::lock_guard<std::recursive_mutex> lock(mu_);
        for (auto& [fd, s] : sessions_) s.error = true;
    }

    // ---- V4l2Ops ----
    int Open(const char* path) override {
        const std::lock_guard<std::recursive_mutex> lock(mu_);
        const auto node = nodes.find(path);
        if (node == nodes.end()) return -ENOENT;
        if (open_error != 0) return -open_error;
        if (node->second == NodeKind::kCamera) ++cameras_opened;
        const int fd = next_fd_++;
        sessions_[fd].kind = node->second;
        return fd;
    }
    void Close(int fd) override {
        const std::lock_guard<std::recursive_mutex> lock(mu_);
        if (sessions_.erase(fd) + dmabufs_.erase(fd) != 1) ++violations;
    }
    void* Map(int fd, size_t size, int64_t offset) override {
        const std::lock_guard<std::recursive_mutex> lock(mu_);
        const auto memory = dmabufs_.find(fd);
        if (memory != dmabufs_.end()) {
            if (offset != 0 || size > memory->second->size()) return nullptr;
            ++mappings;
            return memory->second->data();
        }
        const auto session = sessions_.find(fd);
        const size_t index = static_cast<size_t>(offset / kOffsetStep);
        if (session == sessions_.end() || index >= session->second.out.size()) return nullptr;
        std::vector<uint8_t>& m = session->second.out[index].memory;
        if (size > m.size()) return nullptr;
        ++mappings;
        return m.data();
    }
    void Unmap(void* /*address*/, size_t /*size*/) override {
        const std::lock_guard<std::recursive_mutex> lock(mu_);
        --mappings;
    }
    int AllocDmaBuf(uint64_t size) override { return AddDmaBuf(std::make_shared<std::vector<uint8_t>>(size)); }
    void SyncDmaBuf(int fd, uint64_t /*flags*/) override {
        const std::lock_guard<std::recursive_mutex> lock(mu_);
        if (dmabufs_.count(fd) == 0) ++violations;
    }
    int64_t NowMs() override {
        const std::lock_guard<std::recursive_mutex> lock(mu_);
        if (!real_time) return now_ms_;
        return std::chrono::duration_cast<std::chrono::milliseconds>(
                       std::chrono::steady_clock::now().time_since_epoch())
                .count();
    }

    int Poll(int fd, short events, int timeout_ms, short* revents) override {
        const std::lock_guard<std::recursive_mutex> lock(mu_);
        *revents = 0;
        const auto it = sessions_.find(fd);
        if (it == sessions_.end()) return -EBADF;
        Session& s = it->second;
        RunFirmware(s);
        if ((events & (POLLIN | POLLOUT)) != 0) {
            const bool out_empty = s.error || !s.out_streaming || !AnyQueued(s.out);
            const bool cap_empty = s.error || !s.cap_streaming || (!AnyQueued(s.cap) && !s.last_dequeued);
            if (out_empty && cap_empty) {
                *revents = static_cast<short>(*revents | POLLERR);
            } else {
                if (!s.out_done.empty()) *revents = static_cast<short>(*revents | (events & POLLOUT));
                if (!s.cap_done.empty() || s.last_dequeued) *revents = static_cast<short>(*revents | (events & POLLIN));
            }
        }
        if (!s.events.empty()) *revents = static_cast<short>(*revents | (events & POLLPRI));
        if (*revents == 0) {
            now_ms_ += timeout_ms;
            return 0;
        }
        return 1;
    }

    // The device is polled every few milliseconds between short waits on the real descriptors.
    int PollMany(struct pollfd* fds, size_t count, int timeout_ms) override {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(std::max(timeout_ms, 0));
        for (;;) {
            fds[0].revents = 0;
            int ready = 0;
            if (fds[0].fd >= 0) {
                ready = Poll(fds[0].fd, fds[0].events, 0, &fds[0].revents);
                if (ready < 0) return ready;
            }
            const bool expired = timeout_ms >= 0 && std::chrono::steady_clock::now() >= deadline;
            const int rc = ::poll(fds + 1, static_cast<nfds_t>(count - 1), ready > 0 || expired ? 0 : 2);
            if (rc < 0 && errno != EINTR) return -errno;
            ready += std::max(rc, 0);
            if (ready > 0 || expired) return ready;
        }
    }

    int Ioctl(int fd, unsigned int request, void* arg) override {
        const std::lock_guard<std::recursive_mutex> lock(mu_);
        const auto fault = fail_next.find(request);
        if (fault != fail_next.end()) {
            const int error = fault->second;
            fail_next.erase(fault);
            return -error;
        }
        const auto it = sessions_.find(fd);
        if (it == sessions_.end()) return -EBADF;
        Session& s = it->second;
        const int rc = Dispatch(s, request, arg);
        if (eager) RunFirmware(s);
        return rc;
    }

private:
    static constexpr int64_t kOffsetStep = 0x1000000;
    static constexpr uint32_t kOutput = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
    static constexpr uint32_t kCapture = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;

    using State = fake::State;
    using Picture = fake::Picture;
    using OutBuffer = fake::OutBuffer;
    using CapBuffer = fake::CapBuffer;
    using FirmwareInput = fake::FirmwareInput;
    using Done = fake::Done;
    using Session = fake::Session;

    template <typename T>
    static bool AnyQueued(const std::vector<T>& buffers) {
        for (const T& b : buffers) {
            if (b.queued) return true;
        }
        return false;
    }

    // ---- Firmware ----

    static bool Same(const uint8_t* a, size_t a_size, const std::vector<uint8_t>& b, size_t b_size) {
        return a_size == b_size && std::memcmp(a, b.data(), a_size) == 0;
    }
    static Picture FromVector(const VectorChunk& c) {
        Picture p;
        p.shown = c.shown != 0;
        p.width = c.width;
        p.height = c.height;
        p.y = c.y;
        p.u = c.u;
        p.v = c.v;
        return p;
    }
    static std::optional<Picture> Recognize(Session& s, const OutBuffer& b) {
        const auto key = [&](const VectorChunk& c) { return c.key && Same(c.data, c.size, b.memory, b.used); };
        if (s.codec == kFmtH264) {
            for (const VectorChunk& c : kAvcVectors) {
                if (key(c)) return FromVector(c);
                // A skipped picture repeats the one before it.
                if (!c.key && s.last_picture.shown && Same(c.data, c.size, b.memory, b.used)) return s.last_picture;
            }
        } else if (s.codec == kFmtHevc) {
            for (const VectorChunk& c : kHevcVectors) {
                if (key(c)) return FromVector(c);
            }
        } else if (s.codec == kFmtVp9) {
            for (const VectorChunk& c : kVp9Vectors) {
                if (key(c)) return FromVector(c);
            }
            const VectorChunk& super = kVp9SuperframeVectors[0];
            if (key(super)) return FromVector(super);
            Vp9Superframe parts;
            if (SplitVp9Superframe(super.data, super.size, &parts) == Vp9Status::kOk &&
                Same(super.data, parts.frames[0].size, b.memory, b.used)) {
                Picture p = FromVector(super);
                s.hidden_picture = p;
                p.shown = false;
                return p;
            }
            if (b.used == 1 && b.memory[0] == 0x88 && s.hidden_picture.shown) return s.hidden_picture;
        }
        return std::nullopt;
    }

    void RunFirmware(Session& s) {
        if (s.kind != NodeKind::kDecoder || s.error) return;
        for (;;) {
            while (s.streamon_cap && !s.halted && !s.pictures.empty() && !s.capture.empty()) {
                // Like the real one, keep the newest picture until something follows it.
                if (s.pictures.size() == 1 && !s.pictures.front().end_of_stream && !s.new_size) break;
                Emit(s, s.pictures.front());
                s.pictures.pop_front();
            }
            if (s.new_size && s.pictures.empty()) {
                const Picture p = *s.new_size;
                s.new_size.reset();
                s.fw_width = p.width;
                s.fw_height = p.height;
                s.halted = true;
                EventChange(s, p.width, p.height);
            }
            if (s.halted || s.new_size || s.input.empty()) return;
            if (s.pictures.size() > 2) return;  // no room: the client holds the capture buffers
            const FirmwareInput in = s.input.front();
            if (in.end_of_stream) {
                s.input.pop_front();
                Picture end;
                end.end_of_stream = true;
                s.pictures.push_back(end);
                continue;
            }
            OutBuffer& b = s.out[in.index];
            std::optional<Picture> p = Recognize(s, b);
            if (p && (p->width != s.fw_width || p->height != s.fw_height)) {
                s.new_size = p;  // the input stays until the new buffers are there
                continue;
            }
            s.input.pop_front();
            s.out_done.push_back(in.index);
            if (!p) continue;  // garbage is consumed silently
            p->timestamp = b.timestamp;
            if (p->shown) {
                s.last_picture = *p;
                s.pictures.push_back(*p);
            }
        }
    }

    void Emit(Session& s, const Picture& p) {
        const uint32_t index = s.capture.front();
        s.capture.pop_front();
        Done d;
        d.index = index;
        if (p.end_of_stream) {
            d.flags = V4L2_BUF_FLAG_LAST;
            PushEvent(s, V4L2_EVENT_EOS);
            if (s.state == State::kDrain) {
                s.drain_active = false;
                s.state = State::kStopped;
            }
        } else {
            const Nv12Layout l = ReferenceNv12Layout(s.width, s.height);
            if (s.cap[index].memory->size() < l.pixel_bytes) {
                ++violations;
                return;
            }
            uint8_t* m = s.cap[index].memory->data();
            std::memset(m, p.y, l.uv_offset);
            for (size_t i = l.uv_offset; i + 1 < l.pixel_bytes; i += 2) {
                m[i] = p.u;
                m[i + 1] = p.v;
            }
            d.used = static_cast<uint32_t>(l.pixel_bytes);
            d.timestamp = p.timestamp;
        }
        s.cap_done.push_back(d);
    }

    static void PushEvent(Session& s, uint32_t type) {
        struct v4l2_event ev {};
        ev.type = type;
        if (type == V4L2_EVENT_SOURCE_CHANGE) {
            if (!s.source_change_subscribed) return;
            ev.u.src_change.changes = V4L2_EVENT_SRC_CH_RESOLUTION;
        }
        s.events.push_back(ev);
    }

    static void EventChange(Session& s, uint32_t width, uint32_t height) {
        s.width = (width + 15) & ~15u;
        s.height = (height + 31) & ~31u;
        s.crop_width = width;
        s.crop_height = height;
        if (s.state == State::kInit) {
            s.state = State::kCaptureSetup;
        } else if (s.state == State::kDecoding || s.state == State::kDrain) {
            s.state = State::kDrc;
        }
        if (s.state == State::kDrc) FlushCapture(s);
        s.next_buf_last = true;
        s.reconfig = true;
        PushEvent(s, V4L2_EVENT_SOURCE_CHANGE);
    }

    static void FlushCapture(Session& s) {
        for (const uint32_t index : s.capture) {
            Done d;
            d.index = index;
            d.flags = V4L2_BUF_FLAG_ERROR;
            s.cap_done.push_back(d);
        }
        s.capture.clear();
    }
    static void FlushAll(Session& s) {
        for (const FirmwareInput& in : s.input) {
            if (!in.end_of_stream) s.out_done.push_back(in.index);
        }
        s.input.clear();
        s.pictures.clear();
        s.new_size.reset();
        FlushCapture(s);
    }

    // ---- Driver ----

    void QueueToDriver(Session& s, uint32_t index) {  // vdec_vb2_buf_queue(), capture side
        if (s.next_buf_last && s.state == State::kDrc && !lose_last) {
            Done d;
            d.index = index;
            d.flags = V4L2_BUF_FLAG_LAST;
            s.cap_done.push_back(d);
            PushEvent(s, V4L2_EVENT_EOS);
            s.next_buf_last = false;
        } else if (s.state == State::kDrc || !s.streamon_cap) {
            s.cap_waiting.push_back(index);
        } else {
            s.capture.push_back(index);
        }
    }

    void StartCapture(Session& s) {
        if (!s.streamon_out) return;
        const bool configure = s.state == State::kStopped || (s.state == State::kDecoding && s.reconfig);
        if (!configure && s.state != State::kDecoding) return;
        for (const uint32_t index : s.cap_waiting) s.capture.push_back(index);
        s.cap_waiting.clear();
        s.streamon_cap = true;
        if (!configure) return;
        s.output_size = PictureSize(s);
        for (const uint32_t index : s.capture) {
            if (s.cap[index].memory->size() < s.output_size) ++violations;  // the firmware would write past it
        }
        s.next_buf_last = false;
        s.halted = false;
        s.state = s.drain_active ? State::kDrain : State::kDecoding;
        s.reconfig = false;
        s.drain_active = false;
    }

    static void StopCapture(Session& s) {
        switch (s.state) {
            case State::kDecoding:
                FlushAll(s);
                s.state = State::kStopped;
                break;
            case State::kDrain:
                s.state = State::kStopped;
                s.drain_active = false;
                break;
            case State::kDrc:
                FlushCapture(s);
                s.state = State::kCaptureSetup;
                break;
            default:
                break;
        }
        s.capture.clear();
        s.cap_waiting.clear();
        s.cap_done.clear();
        for (CapBuffer& b : s.cap) b.queued = false;
        s.cap_streaming = s.streamon_cap = s.last_dequeued = false;
    }

    static int StartOutput(Session& s) {
        switch (s.state) {
            case State::kSeek:
                s.state = s.next_buf_last ? State::kDrc : State::kDecoding;
                break;
            case State::kInit:
            case State::kCaptureSetup:
                break;
            case State::kDeinit:
                s.state = State::kInit;
                s.output_size = PictureSize(s);
                break;
            default:
                return -EINVAL;
        }
        for (const uint32_t index : s.out_waiting) Submit(s, index);
        s.out_waiting.clear();
        s.streamon_out = true;
        return 0;
    }
    static void Submit(Session& s, uint32_t index) {
        s.last_input_addr = true;
        FirmwareInput in;
        in.index = index;
        in.end_of_stream = s.out[index].used == 0;
        s.input.push_back(in);
    }

    static void StopOutput(Session& s) {
        FlushAll(s);
        if (s.state == State::kDecoding || s.state == State::kDrain || s.state == State::kStopped ||
            s.state == State::kDrc) {
            s.state = State::kSeek;
        }
        s.out_done.clear();
        s.out_waiting.clear();
        for (OutBuffer& b : s.out) b.queued = false;
        s.out_streaming = s.streamon_out = false;
    }

    int Dispatch(Session& s, unsigned int request, void* arg) {
        if (request == VIDIOC_QUERYCAP) return QueryCap(s, static_cast<struct v4l2_capability*>(arg));
        if (request == VIDIOC_ENUM_FMT) return EnumFormat(s, static_cast<struct v4l2_fmtdesc*>(arg));
        if (s.kind != NodeKind::kDecoder) return -ENOTTY;
        switch (request) {
            case VIDIOC_ENUM_FRAMESIZES: {
                auto* f = static_cast<struct v4l2_frmsizeenum*>(arg);
                if (f->index != 0) return -EINVAL;
                f->type = V4L2_FRMSIZE_TYPE_STEPWISE;
                f->stepwise.min_width = f->stepwise.min_height = 96;
                f->stepwise.max_width = 4096;
                f->stepwise.max_height = 2304;
                f->stepwise.step_width = f->stepwise.step_height = 1;
                return 0;
            }
            case VIDIOC_SUBSCRIBE_EVENT: {
                const auto* sub = static_cast<struct v4l2_event_subscription*>(arg);
                if (sub->type == V4L2_EVENT_SOURCE_CHANGE) s.source_change_subscribed = true;
                return 0;
            }
            case VIDIOC_DQEVENT:
                if (s.events.empty()) return -ENOENT;
                *static_cast<struct v4l2_event*>(arg) = s.events.front();
                s.events.pop_front();
                return 0;
            case VIDIOC_S_FMT:
                return SetFormat(s, static_cast<struct v4l2_format*>(arg));
            case VIDIOC_G_FMT:
                return GetFormat(s, static_cast<struct v4l2_format*>(arg));
            case VIDIOC_G_SELECTION: {
                auto* sel = static_cast<struct v4l2_selection*>(arg);
                if (sel->type != V4L2_BUF_TYPE_VIDEO_CAPTURE || sel->target != V4L2_SEL_TGT_COMPOSE) return -EINVAL;
                sel->r.left = sel->r.top = 0;
                sel->r.width = s.crop_width;
                sel->r.height = s.crop_height;
                return 0;
            }
            case VIDIOC_G_CTRL: {
                auto* c = static_cast<struct v4l2_control*>(arg);
                if (c->id != V4L2_CID_MIN_BUFFERS_FOR_CAPTURE) return -EINVAL;
                c->value = static_cast<int32_t>(MinCaptureBuffers(s));
                return 0;
            }
            case VIDIOC_REQBUFS:
                return RequestBuffers(s, static_cast<struct v4l2_requestbuffers*>(arg));
            case VIDIOC_QUERYBUF: {
                auto* b = static_cast<struct v4l2_buffer*>(arg);
                if (b->type != kOutput || b->index >= s.out.size()) return -EINVAL;
                b->m.planes[0].length = static_cast<uint32_t>(s.out[b->index].memory.size());
                b->m.planes[0].m.mem_offset = static_cast<uint32_t>(b->index * kOffsetStep);
                return 0;
            }
            case VIDIOC_QBUF: {
                auto* b = static_cast<struct v4l2_buffer*>(arg);
                return b->type == kOutput ? QueueOutput(s, *b) : QueueCapture(s, *b);
            }
            case VIDIOC_DQBUF: {
                auto* b = static_cast<struct v4l2_buffer*>(arg);
                return b->type == kOutput ? DequeueOutput(s, b) : DequeueCapture(s, b);
            }
            case VIDIOC_STREAMON:
                return StreamOn(s, static_cast<uint32_t>(*static_cast<int*>(arg)));
            case VIDIOC_STREAMOFF:
                if (static_cast<uint32_t>(*static_cast<int*>(arg)) == kOutput) {
                    if (late_change) RunFirmware(s);
                    if (s.out_streaming) StopOutput(s);
                } else if (s.cap_streaming) {
                    StopCapture(s);
                }
                s.error = false;
                return 0;
            case VIDIOC_DECODER_CMD:
                return DecoderCommand(s, static_cast<struct v4l2_decoder_cmd*>(arg)->cmd);
            default:
                return -ENOTTY;
        }
    }

    static int QueryCap(const Session& s, struct v4l2_capability* cap) {
        const char* driver = s.kind == NodeKind::kCamera ? "qcom-camss" : "qcom-venus";
        std::memcpy(cap->driver, driver, std::strlen(driver) + 1);
        std::memcpy(cap->card, "model", 6);
        cap->device_caps =
                V4L2_CAP_STREAMING | (s.kind == NodeKind::kCamera ? V4L2_CAP_VIDEO_CAPTURE_MPLANE
                                                                  : V4L2_CAP_VIDEO_M2M_MPLANE);
        cap->capabilities = cap->device_caps | V4L2_CAP_DEVICE_CAPS;
        return 0;
    }
    static int EnumFormat(const Session& s, struct v4l2_fmtdesc* d) {
        static constexpr uint32_t kCoded[] = {kFmtH264, kFmtVp8, kFmtVp9, kFmtHevc};
        const bool coded = d->type == (s.kind == NodeKind::kEncoder ? kCapture : kOutput);
        if (s.kind == NodeKind::kCamera || d->index >= (coded ? 4u : 1u)) return -EINVAL;
        d->pixelformat = coded ? kCoded[d->index] : kFmtNv12;
        return 0;
    }
    static int SetFormat(Session& s, struct v4l2_format* f) {
        if (f->type == kCapture) {
            if (!s.cap.empty()) return -EBUSY;
            s.output_size = PictureSize(s);
            s.crop_width = s.width;
            s.crop_height = s.height;
            return 0;
        }
        if (!s.out.empty()) return -EBUSY;
        struct v4l2_pix_format_mplane& p = f->fmt.pix_mp;
        const uint32_t wanted = p.pixelformat;
        if (wanted != kFmtH264 && wanted != kFmtHevc && wanted != kFmtVp8 && wanted != kFmtVp9) p.pixelformat = kFmtH264;
        s.codec = p.pixelformat;
        s.width = p.width;
        s.height = (p.height + 31) & ~31u;
        const uint32_t asked = p.plane_fmt[0].sizeimage;
        s.input_size = asked < 65536 ? 65536 : (asked > (8u << 20) ? (8u << 20) : asked);
        p.plane_fmt[0].sizeimage = s.input_size;
        return 0;
    }
    int GetFormat(const Session& s, struct v4l2_format* f) {
        if (f->type != kCapture) return -EINVAL;
        if (s.state == State::kInit && !s.reconfig) return -EINVAL;
        const Nv12Layout l = ReferenceNv12Layout(s.width, s.height);
        struct v4l2_pix_format_mplane& p = f->fmt.pix_mp;
        p.pixelformat = ten_bit ? Fourcc('P', '0', '1', '0') : kFmtNv12;
        p.width = s.width;
        p.height = s.height;
        p.num_planes = 1;
        p.colorspace = colorspace;
        p.ycbcr_enc = colorspace == 0 ? V4L2_YCBCR_ENC_DEFAULT : V4L2_YCBCR_ENC_709;
        p.quantization = colorspace == 0 ? V4L2_QUANTIZATION_DEFAULT : V4L2_QUANTIZATION_FULL_RANGE;
        p.xfer_func = colorspace == 0 ? V4L2_XFER_FUNC_DEFAULT : V4L2_XFER_FUNC_709;
        p.plane_fmt[0].bytesperline = l.stride;
        p.plane_fmt[0].sizeimage = static_cast<uint32_t>(l.pixel_bytes);
        return 0;
    }
    static uint64_t PictureSize(const Session& s) { return ReferenceNv12Layout(s.width, s.height).pixel_bytes; }
    static uint32_t MinCaptureBuffers(const Session& s) { return s.codec == kFmtVp9 ? 11 : 6; }

    int RequestBuffers(Session& s, struct v4l2_requestbuffers* r) {
        if (r->type == kOutput) {
            if (s.out_streaming) return -EBUSY;
            r->count = r->count == 0 ? 0 : (r->count < 4 ? 4 : r->count);
            s.out.assign(r->count, OutBuffer{});
            for (OutBuffer& b : s.out) b.memory.resize(s.input_size);
            return 0;
        }
        if (s.cap_streaming) return -EBUSY;
        if (r->memory != V4L2_MEMORY_DMABUF) return -EINVAL;
        s.cap.clear();
        s.capture.clear();
        s.cap_waiting.clear();
        s.cap_done.clear();
        if (r->count == 0) return 0;
        if (r->count < MinCaptureBuffers(s)) r->count = MinCaptureBuffers(s);
        s.cap.resize(r->count);
        if (s.state == State::kCaptureSetup) s.state = State::kStopped;
        return 0;
    }

    int QueueOutput(Session& s, const struct v4l2_buffer& b) {
        if (s.error) return -EIO;
        if (b.index >= s.out.size() || s.out[b.index].queued || b.length != 1) return Violation(-EINVAL);
        OutBuffer& o = s.out[b.index];
        o.used = b.m.planes[0].bytesused;
        if (o.used > o.memory.size()) return Violation(-EINVAL);
        if (o.used == 0) ++violations;  // would end the stream
        o.timestamp = b.timestamp;
        o.queued = true;
        if (s.streamon_out) {
            Submit(s, b.index);
        } else {
            s.out_waiting.push_back(b.index);
        }
        return 0;
    }
    int QueueCapture(Session& s, const struct v4l2_buffer& b) {
        if (s.error) return -EIO;
        if (b.index >= s.cap.size() || s.cap[b.index].queued || b.length != 1) return Violation(-EINVAL);
        const auto memory = dmabufs_.find(b.m.planes[0].m.fd);
        if (b.memory != V4L2_MEMORY_DMABUF || memory == dmabufs_.end()) return Violation(-EINVAL);
        if (b.m.planes[0].length < s.output_size || memory->second->size() < b.m.planes[0].length) {
            return Violation(-EINVAL);
        }
        s.cap[b.index].memory = memory->second;
        s.cap[b.index].queued = true;
        if (s.cap_streaming) {
            QueueToDriver(s, b.index);
        } else {
            s.cap_waiting.push_back(b.index);
        }
        return 0;
    }
    int Violation(int rc) {
        ++violations;
        return rc;
    }

    static int DequeueOutput(Session& s, struct v4l2_buffer* b) {
        if (!s.out_streaming) return -EINVAL;
        if (s.error) return -EIO;
        if (s.out_done.empty()) return -EAGAIN;
        b->index = s.out_done.front();
        s.out_done.pop_front();
        s.out[b->index].queued = false;
        return 0;
    }
    static int DequeueCapture(Session& s, struct v4l2_buffer* b) {
        if (!s.cap_streaming) return -EINVAL;
        if (s.error) return -EIO;
        if (s.last_dequeued) return -EPIPE;
        if (s.cap_done.empty()) return -EAGAIN;
        const Done d = s.cap_done.front();
        s.cap_done.pop_front();
        b->index = d.index;
        b->flags = d.flags;
        b->timestamp = d.timestamp;
        b->m.planes[0].bytesused = d.used;
        s.cap[d.index].queued = false;
        s.last_dequeued = (d.flags & V4L2_BUF_FLAG_LAST) != 0;
        return 0;
    }

    int StreamOn(Session& s, uint32_t type) {
        if (type == kOutput) {
            if (s.out.empty()) return -EINVAL;
            if (s.out_streaming) return 0;
            const int rc = StartOutput(s);
            s.out_streaming = rc == 0;
            return rc;
        }
        if (s.cap.empty()) return -EINVAL;
        if (s.cap_streaming) return 0;
        s.cap_streaming = true;
        std::deque<uint32_t> waiting;
        waiting.swap(s.cap_waiting);
        for (const uint32_t index : waiting) QueueToDriver(s, index);
        StartCapture(s);
        return 0;
    }

    int DecoderCommand(Session& s, uint32_t cmd) {
        if (cmd == V4L2_DEC_CMD_STOP) {
            ++stops;
            if (!s.streamon_out || !s.streamon_cap) {
                ++ignored_stops;
                return 0;
            }
            if (!s.last_input_addr) {  // the firmware rejects the address and fails the session
                ++violations;
                s.error = true;
                return 0;
            }
            FirmwareInput end;
            end.end_of_stream = true;
            s.input.push_back(end);
            if (s.state == State::kDecoding) {
                s.state = State::kDrain;
                s.drain_active = true;
            }
            return 0;
        }
        if (cmd == V4L2_DEC_CMD_START) {
            if (s.state == State::kStopped) {
                s.last_dequeued = false;
                s.state = State::kDecoding;
            }
            return 0;
        }
        return -EINVAL;
    }

    mutable std::recursive_mutex mu_;
    int next_fd_ = 100;
    int64_t now_ms_ = 1000;
    std::map<int, Session> sessions_;
    std::map<int, std::shared_ptr<std::vector<uint8_t>>> dmabufs_;
};

}  // namespace w737::codec2::selftest
