// SPDX-License-Identifier: Apache-2.0
// Decodes the vectors of w737_venus_vectors.h and compares every pixel. The same code runs on the tablet
// (--probe, real driver) and against the driver model (--self-test and the host test).
#pragma once

#include <cstdint>
#include <cstdio>
#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "w737_venus_decoder.h"
#include "w737_venus_vectors.h"
#include "w737_vp9_parser.h"

namespace w737::codec2 {

using LogFn = std::function<void(const std::string&)>;

// One decoder session that knows which pictures must come out.
class ProbeStream : public DecoderClient {
public:
    static constexpr uint8_t kFill = 0xA5;  // in no vector, so an untouched buffer is recognized

    ProbeStream(V4l2Ops& ops, const std::string& path, uint32_t codec, Nv12Layout (*layout)(uint32_t, uint32_t),
                bool hold_frames = false)
        : ops_(ops), hold_(hold_frames), decoder_(ops, *this, Config(codec, layout)) {
        const int rc = decoder_.Open(path);
        if (rc < 0) Error(decoder_.error_text());
    }

    void Feed(const VectorChunk& c) { Feed(c.data, c.size, c, c.shown != 0); }

    void Feed(const uint8_t* data, size_t size, const VectorChunk& picture, bool shown) {
        if (failed()) return;
        const int64_t timestamp = next_timestamp_;
        next_timestamp_ += 40000;
        if (shown) expected_.push_back({timestamp, &picture});
        const int64_t deadline = ops_.NowMs() + kStepTimeoutMs;
        int rc = 0;
        while ((rc = decoder_.QueueInput(data, size, timestamp)) == -EAGAIN) {
            if (!Pump() || TimedOut(deadline, "waiting for a free input buffer")) return;
        }
        if (rc < 0) Error(Format("QueueInput: %s", std::strerror(-rc)));
        Pump(0);
    }

    // Returns false if the frames did not come, which is no error: a decoder may hold pictures back.
    bool WaitForFrames(uint32_t count, int timeout_ms) {
        const int64_t deadline = ops_.NowMs() + timeout_ms;
        while (!failed() && decoder_.stats().frames < count) {
            if (ops_.NowMs() >= deadline || !Pump()) return false;
        }
        return !failed();
    }

    void Drain() {
        if (failed()) return;
        ended_ = false;
        if (decoder_.Drain() < 0) return Error(decoder_.error_text());
        const int64_t deadline = ops_.NowMs() + 2 * kStepTimeoutMs;
        while (!ended_) {
            if (!Pump() || TimedOut(deadline, "waiting for the end of the stream")) return;
        }
        if (end_status_ != 0) return Error(Format("end of stream: %s", std::strerror(-end_status_)));
        if (!expected_.empty()) Error(Format("%zu pictures missing at the end of the stream", expected_.size()));
    }

    void Flush() {
        if (failed()) return;
        expected_.clear();
        if (decoder_.Flush() < 0) Error(decoder_.error_text());
    }

    // Frames kept by hold_frames must not have been written again.
    void CheckHeldFrames() {
        for (const Held& h : held_) CheckPixels(h.frame, *h.picture, "held ");
        for (const Held& h : held_) decoder_.ReleaseFrame(h.frame.generation, h.frame.index);
        held_.clear();
    }

    void Error(const std::string& text) {
        if (error_.empty()) error_ = text;
    }
    bool failed() const { return !error_.empty(); }
    const std::string& error() const { return error_; }
    const std::string& warning() const { return warning_; }
    const DecoderStats& stats() const { return decoder_.stats(); }

    bool OnFrame(const DecodedFrame& f) override {
        if (expected_.empty() || expected_.front().timestamp != f.timestamp_us) {
            Error(Format("unexpected picture, timestamp %lld", static_cast<long long>(f.timestamp_us)));
            return false;
        }
        const VectorChunk& picture = *expected_.front().picture;
        expected_.pop_front();
        CheckPixels(f, picture, "");
        if (hold_) held_.push_back({f, &picture});
        return hold_;
    }
    void OnEndOfStream(int status) override {
        ended_ = true;
        end_status_ = status;
    }

private:
    static constexpr int kStepTimeoutMs = 4000;
    struct Expected {
        int64_t timestamp;
        const VectorChunk* picture;
    };
    struct Held {
        DecodedFrame frame;
        const VectorChunk* picture;
    };

    static DecoderConfig Config(uint32_t codec, Nv12Layout (*layout)(uint32_t, uint32_t)) {
        DecoderConfig c;
        c.codec = codec;
        c.layout = layout;
        c.map_capture = true;
        c.capture_fill = kFill;
        return c;
    }

    bool Pump(int timeout_ms = 20) {
        if (decoder_.Process(timeout_ms) < 0) Error(decoder_.error_text());
        return !failed();
    }
    bool TimedOut(int64_t deadline, const char* what) {
        if (ops_.NowMs() < deadline) return false;
        Error(Format("timeout %s", what));
        return true;
    }

    void CheckPixels(const DecodedFrame& f, const VectorChunk& want, const char* prefix) {
        if (f.crop_left < 0 || f.crop_top < 0 || f.coded_width < want.width || f.coded_height < want.height) {
            return Error(Format("%spicture is %ux%u, expected %ux%u", prefix, f.coded_width, f.coded_height,
                                want.width, want.height));
        }
        // Some firmware reports the coded size instead of the visible one; the pixels are still right.
        if (f.crop_left != 0 || f.crop_top != 0 || f.crop_width != want.width || f.crop_height != want.height) {
            warning_ = Format("visible size %ux%u at %d,%d, expected %ux%u", f.crop_width, f.crop_height, f.crop_left,
                              f.crop_top, want.width, want.height);
        }
        const uint8_t* base = f.buffer->address();
        ops_.SyncDmaBuf(f.buffer->fd(), DMA_BUF_SYNC_START | DMA_BUF_SYNC_READ);
        std::string bad;
        for (uint32_t y = 0; y < want.height && bad.empty(); ++y) {
            const uint8_t* row = base + static_cast<size_t>(f.stride) * y;
            for (uint32_t x = 0; x < want.width; ++x) {
                if (row[x] == want.y) continue;
                bad = Format("%sluma at %u,%u is %u, expected %u%s", prefix, x, y, row[x], want.y,
                             row[x] == kFill ? " (buffer never written)" : "");
                break;
            }
        }
        for (uint32_t y = 0; y < want.height / 2 && bad.empty(); ++y) {
            const uint8_t* row = base + f.uv_offset + static_cast<size_t>(f.stride) * y;
            for (uint32_t x = 0; x + 1 < want.width; x += 2) {
                if (row[x] == want.u && row[x + 1] == want.v) continue;
                bad = Format("%schroma at %u,%u is %u,%u, expected %u,%u", prefix, x / 2, y, row[x], row[x + 1],
                             want.u, want.v);
                break;
            }
        }
        ops_.SyncDmaBuf(f.buffer->fd(), DMA_BUF_SYNC_END | DMA_BUF_SYNC_READ);
        if (!bad.empty()) Error(bad);
    }

    V4l2Ops& ops_;
    const bool hold_;
    std::string error_;
    std::string warning_;
    std::deque<Expected> expected_;
    std::vector<Held> held_;
    int64_t next_timestamp_ = 40000;
    bool ended_ = false;
    int end_status_ = 0;
    VenusDecoder decoder_;  // last: it calls back into the members above until it is destroyed
};

// The client supplies the capture buffers itself, like the Codec2 component.
class ExternalStream : public DecoderClient {
public:
    ExternalStream(V4l2Ops& ops, const std::string& path, Nv12Layout (*layout)(uint32_t, uint32_t))
        : ops_(ops), layout_(layout), decoder_(ops, *this, Config(layout)) {
        if (decoder_.Open(path) < 0) Error(decoder_.error_text());
    }
    ~ExternalStream() override { decoder_.Close(); }

    // Decodes the chunks. At most one new buffer is supplied per round, always a new DMA-BUF. slots_used limits
    // how many capture slots are used; 0 is all of them.
    void Run(const VectorChunk* chunks, size_t count, uint32_t slots_used) {
        const int64_t deadline = ops_.NowMs() + 8000;
        size_t next = 0;
        bool draining = false;
        while (!ended_ && error_.empty()) {
            if (next < count) {
                const int rc = decoder_.QueueInput(chunks[next].data, chunks[next].size, static_cast<int64_t>(next + 1));
                if (rc == 0) {
                    expected_.push_back({static_cast<int64_t>(++next), &chunks[next - 1]});
                } else if (rc != -EAGAIN) {
                    return Error(decoder_.error_text());
                }
            } else if (!draining) {
                draining = true;
                if (decoder_.Drain() < 0) return Error(decoder_.error_text());
            }
            if (decoder_.Process(20) < 0) return Error(decoder_.error_text());
            if (!Supply(slots_used)) return;
            if (ops_.NowMs() >= deadline) return Error("timeout");
        }
        if (error_.empty() && (end_status_ != 0 || !expected_.empty())) Error("pictures missing at the end");
    }

    const std::string& error() const { return error_; }
    const DecoderStats& stats() const { return decoder_.stats(); }
    uint32_t buffers_supplied() const { return supplied_; }

    void OnFormatChanged(const CaptureFormat& f) override {
        format_ = f;
        slots_.clear();
        slots_.resize(f.slots);
    }
    bool OnFrame(const DecodedFrame& f) override {
        if (expected_.empty() || expected_.front().first != f.timestamp_us || f.index >= slots_.size()) {
            Error("unexpected picture");
            return false;
        }
        const VectorChunk& want = *expected_.front().second;
        expected_.pop_front();
        const std::shared_ptr<CaptureBuffer> buffer = std::move(slots_[f.index]);
        ops_.SyncDmaBuf(buffer->fd(), DMA_BUF_SYNC_START | DMA_BUF_SYNC_READ);
        const uint8_t* p = buffer->address();
        const size_t last_y = static_cast<size_t>(f.stride) * (want.height - 1) + want.width - 1;
        const size_t last_uv = f.uv_offset + static_cast<size_t>(f.stride) * (want.height / 2 - 1) + want.width - 2;
        if (p[0] != want.y || p[last_y] != want.y || p[f.uv_offset] != want.u || p[last_uv + 1] != want.v) {
            Error(Format("wrong pixels: %u %u %u %u", p[0], p[last_y], p[f.uv_offset], p[last_uv + 1]));
        }
        ops_.SyncDmaBuf(buffer->fd(), DMA_BUF_SYNC_END | DMA_BUF_SYNC_READ);
        return true;
    }
    void OnEndOfStream(int status) override {
        ended_ = true;
        end_status_ = status;
    }

private:
    static DecoderConfig Config(Nv12Layout (*layout)(uint32_t, uint32_t)) {
        DecoderConfig c;
        c.layout = layout;
        c.external_capture = true;
        return c;
    }
    void Error(const std::string& text) {
        if (error_.empty()) error_ = text;
    }
    // Adds at most one buffer per call.
    bool Supply(uint32_t slots_used) {
        if (!decoder_.CanQueueCapture()) return true;
        const size_t limit = slots_used == 0 ? slots_.size() : std::min<size_t>(slots_used, slots_.size());
        for (size_t i = 0; i < limit; ++i) {
            if (slots_[i] != nullptr) continue;
            const Nv12Layout l = layout_(format_.frame.coded_width, format_.frame.coded_height);
            const int fd = ops_.AllocDmaBuf(l.alloc_size);
            if (fd < 0) return Error("dma_heap allocation"), false;
            auto* address = static_cast<uint8_t*>(ops_.Map(fd, l.alloc_size, 0));
            slots_[i] = std::make_shared<CaptureBuffer>(ops_, fd, l.alloc_size, address);
            if (address == nullptr) return Error("mmap"), false;
            ++supplied_;
            const int rc = decoder_.QueueCaptureSlot(static_cast<uint32_t>(i), fd, l.alloc_size);
            if (rc < 0) return Error("QueueCaptureSlot: " + decoder_.error_text()), false;
            return true;
        }
        return true;
    }

    V4l2Ops& ops_;
    Nv12Layout (*const layout_)(uint32_t, uint32_t);
    std::string error_;
    CaptureFormat format_;
    std::vector<std::shared_ptr<CaptureBuffer>> slots_;
    std::deque<std::pair<int64_t, const VectorChunk*>> expected_;
    uint32_t supplied_ = 0;
    bool ended_ = false;
    int end_status_ = 0;
    VenusDecoder decoder_;
};

struct ProbeResult {
    int failures = 0;
    int notes = 0;
    bool superframe_whole = false;  // the firmware accepts a VP9 superframe in one buffer
    bool superframe_split = false;  // ... and its frames one by one
    bool resume_without_flush = false;
};

inline void LogCaps(const VenusCaps& caps, const LogFn& log) {
    log("driver \"" + caps.driver + "\", card \"" + caps.card + "\"");
    std::string line = "input formats:";
    for (const uint32_t f : caps.output_formats) line += " " + FourccName(f);
    log(line);
    line = "capture formats:";
    for (const uint32_t f : caps.capture_formats) line += " " + FourccName(f);
    log(line);
    for (const VenusCaps::Codec& c : caps.codecs) {
        if (!c.accepted) {
            log(FourccName(c.fourcc) + ": not supported");
        } else if (!c.sizes_known) {
            log(FourccName(c.fourcc) + ": supported, no frame sizes reported");
        } else {
            log(Format("%s: %ux%u to %ux%u, step %ux%u, default input buffer %u", FourccName(c.fourcc).c_str(),
                       c.min_width, c.min_height, c.max_width, c.max_height, c.step_width, c.step_height, c.sizeimage));
        }
    }
}

inline ProbeResult RunProbe(V4l2Ops& ops, Nv12Layout (*layout)(uint32_t, uint32_t), const LogFn& log) {
    ProbeResult result;
    int open_error = 0;
    const std::string path = FindVenusNode(ops, VenusNode::kDecoder, &open_error);
    if (path.empty()) {
        log(Format("FAIL no Venus decoder node (%s)", std::strerror(-open_error)));
        result.failures = 1;
        return result;
    }
    log("decoder node " + path);
    VenusCaps caps;
    const int rc = ProbeVenusCaps(ops, path, &caps);
    if (rc < 0) {
        log(Format("FAIL capabilities: %s", std::strerror(-rc)));
        result.failures = 1;
        return result;
    }
    LogCaps(caps, log);

    // required == false: the answer is wanted for the design, a "no" is not a failure.
    const auto run = [&](const char* name, uint32_t codec, bool hold, bool required,
                         const std::function<void(ProbeStream&)>& body) {
        ProbeStream s(ops, path, codec, layout, hold);
        if (!s.failed()) body(s);
        const DecoderStats& st = s.stats();
        const std::string numbers = Format(
                "in=%u frames=%u empty=%u bad=%u formats=%u last_timeouts=%u eos_events=%u stops=%u buffers=%u(min %u) "
                "stride=%u size=%u",
                st.inputs, st.frames, st.empty_buffers, st.bad_frames, st.format_changes, st.last_timeouts,
                st.eos_events, st.stop_commands, st.capture_buffers, st.min_capture_buffers, st.bytesperline,
                st.sizeimage);
        const char* verdict = !s.failed() ? "PASS" : (required ? "FAIL" : "INFO not supported:");
        log(std::string(verdict) + " " + name + (s.failed() ? ": " + s.error() : "") + " [" + numbers + "]");
        if (!s.warning().empty()) {
            log("     note: " + s.warning());
            ++result.notes;
        }
        if (s.failed() && required) ++result.failures;
        return !s.failed();
    };
    const auto want = [](ProbeStream& s, bool ok, const char* what) {
        if (!ok) s.Error(what);
    };

    run("AVC decode and end of stream", kFmtH264, false, true, [&](ProbeStream& s) {
        for (int i = 0; i < 4; ++i) s.Feed(kAvcVectors[i]);
        s.Drain();
        want(s, s.stats().frames == 4, "expected 4 pictures");
    });
    run("AVC resolution change 320x240 -> 640x360", kFmtH264, false, true, [&](ProbeStream& s) {
        for (const VectorChunk& c : kAvcVectors) s.Feed(c);
        s.Drain();
        want(s, s.stats().frames == 6, "expected 6 pictures");
        want(s, s.stats().format_changes >= 2, "no resolution change was seen");
    });
    run("AVC resolution change 640x360 -> 320x240", kFmtH264, false, true, [&](ProbeStream& s) {
        for (const int i : {4, 5, 0, 1}) s.Feed(kAvcVectors[i]);
        s.Drain();
        want(s, s.stats().frames == 4, "expected 4 pictures");
    });
    run("AVC resolution change while the client holds every picture", kFmtH264, true, true, [&](ProbeStream& s) {
        for (const VectorChunk& c : kAvcVectors) s.Feed(c);
        s.Drain();
        s.CheckHeldFrames();
        want(s, s.stats().frames == 6, "expected 6 pictures");
    });
    run("AVC flush and seek", kFmtH264, false, true, [&](ProbeStream& s) {
        s.Feed(kAvcVectors[0]);
        s.Feed(kAvcVectors[1]);
        s.WaitForFrames(1, 500);
        s.Flush();
        const uint32_t before = s.stats().frames;
        s.Feed(kAvcVectors[2]);
        s.Feed(kAvcVectors[3]);
        s.Drain();
        want(s, s.stats().frames == before + 2, "expected 2 pictures after the seek");
        s.Flush();  // once more, from the drained state
        s.Feed(kAvcVectors[0]);
        s.Drain();
        want(s, s.stats().frames == before + 3, "expected 1 picture after the end of the stream and a seek");
    });
    run("end of stream without input, then decode", kFmtH264, false, true, [&](ProbeStream& s) {
        s.Drain();
        want(s, s.stats().stop_commands == 0, "DEC_CMD_STOP was sent before any input");
        s.Feed(kAvcVectors[0]);
        s.Feed(kAvcVectors[1]);
        s.Drain();
        want(s, s.stats().frames == 2, "expected 2 pictures");
    });
    run("HEVC Main decode", kFmtHevc, false, true, [&](ProbeStream& s) {
        for (const VectorChunk& c : kHevcVectors) s.Feed(c);
        s.Drain();
        want(s, s.stats().frames == 2, "expected 2 pictures");
    });
    run("VP9 decode and resolution change 320x256 -> 640x384", kFmtVp9, false, true, [&](ProbeStream& s) {
        for (const VectorChunk& c : kVp9Vectors) s.Feed(c);
        s.Drain();
        want(s, s.stats().frames == 4, "expected 4 pictures");
    });

    const auto run_external = [&](const char* name, size_t first, size_t count, uint32_t slots_used) {
        ExternalStream s(ops, path, layout);
        if (s.error().empty()) s.Run(kAvcVectors + first, count, slots_used);
        const DecoderStats& st = s.stats();
        log(Format("%s %s%s%s [in=%u frames=%u empty=%u supplied=%u slots=%u(min %u)]",
                   s.error().empty() ? "PASS" : "FAIL", name, s.error().empty() ? "" : ": ", s.error().c_str(), st.inputs,
                   st.frames, st.empty_buffers, s.buffers_supplied(), st.capture_buffers, st.min_capture_buffers));
        if (!s.error().empty()) ++result.failures;
    };
    run_external("AVC with capture buffers supplied one by one after STREAMON", 0, 6, 0);
    run_external("AVC with a new DMA-BUF in the same two capture slots every time", 0, 4, 2);

    const VectorChunk& super = kVp9SuperframeVectors[0];
    result.superframe_whole = run("VP9 superframe in one buffer", kFmtVp9, false, false, [&](ProbeStream& s) {
        s.Feed(super);
        s.Drain();
    });
    result.superframe_split = run("VP9 superframe split by us", kFmtVp9, false, false, [&](ProbeStream& s) {
        Vp9Superframe parts;
        if (SplitVp9Superframe(super.data, super.size, &parts) != Vp9Status::kOk) return s.Error("bad vector");
        for (size_t i = 0; i < parts.count; ++i) {
            const uint8_t* data = super.data + parts.frames[i].offset;
            Vp9FrameHeader header;
            if (ParseVp9FrameHeader(data, parts.frames[i].size, &header) != Vp9Status::kOk) return s.Error("bad vector");
            s.Feed(data, parts.frames[i].size, super, header.show_frame);
        }
        s.Drain();
    });
    result.resume_without_flush =
            run("AVC input after the end of the stream without a flush", kFmtH264, false, false, [&](ProbeStream& s) {
                s.Feed(kAvcVectors[0]);
                s.Drain();
                s.Feed(kAvcVectors[2]);
                s.Drain();
                want(s, s.stats().frames == 2, "expected 2 pictures");
            });
    log(Format("%s: %d failure(s)", result.failures == 0 ? "PROBE PASS" : "PROBE FAIL", result.failures));
    return result;
}

}  // namespace w737::codec2
