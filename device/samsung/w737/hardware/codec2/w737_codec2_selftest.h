// SPDX-License-Identifier: Apache-2.0
// Checks that need no Venus, Binder or test framework. Run by the service (--self-test) and by
// w737_codec2_test.cpp under the sanitizers on the build host.
#pragma once

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <utility>
#include <vector>

#include "w737_venus_decoder.h"
#include "w737_venus_fake.h"
#include "w737_venus_probe.h"
#include "w737_venus_vectors.h"
#include "w737_vp9_parser.h"

#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            std::exit(1);                                                        \
        }                                                                        \
    } while (0)

namespace w737::codec2::selftest {

using Bytes = std::vector<uint8_t>;

inline Bytes ToBytes(const VectorChunk& c) { return Bytes(c.data, c.data + c.size); }

// ---- VP9 parser ----

inline Vp9Status Parse(const Bytes& b, Vp9FrameHeader* h) { return ParseVp9FrameHeader(b.data(), b.size(), h); }
inline Vp9Status Split(const Bytes& b, Vp9Superframe* s) { return SplitVp9Superframe(b.data(), b.size(), s); }

inline Bytes MakeSuperframe(const std::vector<size_t>& sizes, size_t bytes_per_size) {
    Bytes out;
    for (size_t i = 0; i < sizes.size(); ++i) out.insert(out.end(), sizes[i], static_cast<uint8_t>(0x80 + i));
    const uint8_t marker = static_cast<uint8_t>(0xC0 | ((bytes_per_size - 1) << 3) | (sizes.size() - 1));
    out.push_back(marker);
    for (const size_t size : sizes) {
        for (size_t b = 0; b < bytes_per_size; ++b) out.push_back(static_cast<uint8_t>(size >> (8 * b)));
    }
    out.push_back(marker);
    return out;
}

inline void TestVp9Parser() {
    Vp9FrameHeader h;
    for (const VectorChunk& c : kVp9Vectors) {
        CHECK(Parse(ToBytes(c), &h) == Vp9Status::kOk);
        CHECK(h.profile == 0 && h.keyframe && h.show_frame && !h.show_existing_frame);
        CHECK(h.width == c.width && h.height == c.height);
    }
    // 0b10, profile bits (low first), show_existing_frame, frame_type, show_frame, error_resilient_mode
    CHECK(Parse({0b10001101, 0}, &h) == Vp9Status::kOk);
    CHECK(h.show_existing_frame && h.existing_frame_index == 5 && h.show_frame);
    CHECK(Parse({0b10000110}, &h) == Vp9Status::kOk);
    CHECK(!h.keyframe && h.show_frame);
    CHECK(Parse({0b10000100}, &h) == Vp9Status::kOk);
    CHECK(!h.keyframe && !h.show_frame);
    CHECK(Parse({0b10100010, 0x49, 0x83, 0x42}, &h) == Vp9Status::kUnsupported && h.profile == 1);
    CHECK(Parse({0b10010010, 0x49, 0x83, 0x42}, &h) == Vp9Status::kUnsupported && h.profile == 2);
    CHECK(Parse({0b10110001, 0x49, 0x83, 0x42}, &h) == Vp9Status::kUnsupported && h.profile == 3);
    CHECK(Parse({0b10111000}, &h) == Vp9Status::kInvalid);  // reserved bit
    CHECK(Parse({0b01000010}, &h) == Vp9Status::kInvalid);  // frame marker
    CHECK(Parse({0b10000010, 0x49, 0x83, 0x43, 0, 0, 0, 0, 0}, &h) == Vp9Status::kInvalid);  // sync code
    CHECK(Parse({}, &h) == Vp9Status::kInvalid);
    CHECK(ParseVp9FrameHeader(nullptr, 0, &h) == Vp9Status::kInvalid);
    for (size_t n = 1; n < 9; ++n) {  // the parsed part of a key frame header is 68 bits
        Bytes cut = ToBytes(kVp9Vectors[0]);
        cut.resize(n);
        CHECK(Parse(cut, &h) == Vp9Status::kInvalid);
    }

    Vp9Superframe s;
    for (size_t count = 1; count <= 8; ++count) {
        for (size_t width = 1; width <= 4; ++width) {
            std::vector<size_t> sizes;
            for (size_t i = 0; i < count; ++i) sizes.push_back(width == 1 ? 10 + i : 300 + i);
            CHECK(Split(MakeSuperframe(sizes, width), &s) == Vp9Status::kOk);
            CHECK(s.count == count);
            size_t offset = 0;
            for (size_t i = 0; i < count; ++i) {
                CHECK(s.frames[i].offset == offset && s.frames[i].size == sizes[i]);
                offset += sizes[i];
            }
        }
    }
    const Bytes super = ToBytes(kVp9SuperframeVectors[0]);
    CHECK(Split(super, &s) == Vp9Status::kOk && s.count == 2);
    CHECK(ParseVp9FrameHeader(super.data(), s.frames[0].size, &h) == Vp9Status::kOk);
    CHECK(h.keyframe && !h.show_frame);
    CHECK(ParseVp9FrameHeader(super.data() + s.frames[1].offset, s.frames[1].size, &h) == Vp9Status::kOk);
    CHECK(h.show_existing_frame && h.existing_frame_index == 0);
    CHECK(Split(ToBytes(kVp9Vectors[0]), &s) == Vp9Status::kOk && s.count == 1);
    CHECK(s.frames[0].offset == 0 && s.frames[0].size == kVp9Vectors[0].size);
    CHECK(Split({0x82, 0x11, 0xC9}, &s) == Vp9Status::kOk && s.count == 1);  // marker at the end only
    CHECK(Split({}, &s) == Vp9Status::kInvalid);
    Bytes bad = MakeSuperframe({10, 20}, 1);
    bad[bad.size() - 2] = 21;  // more than there is
    CHECK(Split(bad, &s) == Vp9Status::kInvalid && s.count == 0);
    bad[bad.size() - 2] = 0;  // an empty frame would end the stream in Venus
    CHECK(Split(bad, &s) == Vp9Status::kInvalid);
    Bytes huge = MakeSuperframe({10, 20}, 4);
    for (size_t i = huge.size() - 9; i < huge.size() - 1; ++i) huge[i] = 0xFF;
    CHECK(Split(huge, &s) == Vp9Status::kInvalid);

    // Damaged input must stay inside its buffer (the sanitizers watch) and give slices that do too.
    uint32_t seed = 12345;
    const auto random = [&seed] {
        seed = seed * 1664525u + 1013904223u;
        return seed >> 8;
    };
    const Bytes sources[] = {super, MakeSuperframe({3, 5, 7, 9, 11, 13, 15, 17}, 2), ToBytes(kVp9Vectors[2])};
    for (int round = 0; round < 20000; ++round) {
        Bytes b = sources[random() % 3];
        if (random() % 2 == 0) b.resize(random() % (b.size() + 1));
        for (uint32_t flips = random() % 4; flips > 0 && !b.empty(); --flips) {
            uint8_t& byte = b[random() % 3 == 0 ? b.size() - 1 : random() % b.size()];
            byte = static_cast<uint8_t>(byte ^ (1u << (random() % 8)));
        }
        const Bytes exact(b);  // capacity equal to size, so that an overrun is noticed
        if (Split(exact, &s) != Vp9Status::kOk) continue;
        CHECK(s.count >= 1 && s.count <= 8);
        for (size_t i = 0; i < s.count; ++i) {
            CHECK(s.frames[i].size > 0 && s.frames[i].size <= exact.size() - s.frames[i].offset);
            ParseVp9FrameHeader(exact.data() + s.frames[i].offset, s.frames[i].size, &h);
        }
    }
}

// ---- Syntax of the AVC and HEVC vectors ----
// The generator's output was also compared with a reference decoder; this walks the bits independently, so
// that a damaged header file cannot pass for a firmware fault.

struct Nal {
    Bytes header;
    Bytes rbsp;  // without emulation prevention
};

inline std::vector<Nal> SplitNals(const VectorChunk& c, size_t header_size) {
    std::vector<Nal> nals;
    size_t pos = 0;
    const auto start_code = [&](size_t p) {
        return p + 4 <= c.size && c.data[p] == 0 && c.data[p + 1] == 0 && c.data[p + 2] == 0 && c.data[p + 3] == 1;
    };
    while (pos < c.size) {
        CHECK(start_code(pos));
        pos += 4;
        Nal n;
        CHECK(pos + header_size < c.size);
        n.header.assign(c.data + pos, c.data + pos + header_size);
        CHECK((n.header[0] & 0x80) == 0);  // forbidden_zero_bit
        pos += header_size;
        int zeros = 0;
        while (pos < c.size && !start_code(pos)) {
            const uint8_t byte = c.data[pos++];
            if (zeros >= 2 && byte == 3) {
                zeros = 0;
                continue;
            }
            CHECK(zeros < 2 || byte > 3);
            zeros = byte == 0 ? zeros + 1 : 0;
            n.rbsp.push_back(byte);
        }
        CHECK(!n.rbsp.empty() && n.rbsp.back() != 0);  // ends with the stop bit
        nals.push_back(n);
    }
    return nals;
}

class BitWalker {
public:
    explicit BitWalker(const Bytes& b) : bytes_(b) {}
    uint32_t U(uint32_t n) {
        uint32_t v = 0;
        for (; n > 0; --n) {
            CHECK(pos_ < bytes_.size() * 8);
            v = (v << 1) | ((bytes_[pos_ / 8] >> (7 - pos_ % 8)) & 1u);
            ++pos_;
        }
        return v;
    }
    uint32_t Ue() {
        uint32_t zeros = 0;
        while (U(1) == 0) CHECK(++zeros < 32);
        return ((1u << zeros) - 1) + U(zeros);
    }
    void Align() {
        while (pos_ % 8 != 0) CHECK(U(1) == 0);
    }
    void CheckTrailing() {
        CHECK(U(1) == 1);
        Align();
        CHECK(pos_ == bytes_.size() * 8);
    }

private:
    const Bytes& bytes_;
    size_t pos_ = 0;
};

inline void TestAvcVectors() {
    uint32_t mb_width = 0;
    uint32_t mb_height = 0;
    for (const VectorChunk& c : kAvcVectors) {
        const std::vector<Nal> nals = SplitNals(c, 1);
        CHECK(nals.size() == (c.key ? 3u : 1u));
        if (c.key) {
            CHECK(nals[0].header[0] == 0x67 && nals[1].header[0] == 0x68);
            BitWalker sps(nals[0].rbsp);
            CHECK(sps.U(8) == 66);
            sps.U(16);
            CHECK(sps.Ue() == 0 && sps.Ue() == 0 && sps.Ue() == 2 && sps.Ue() == 1 && sps.U(1) == 0);
            mb_width = sps.Ue() + 1;
            mb_height = sps.Ue() + 1;
            CHECK(sps.U(2) == 3);
            uint32_t crop[4] = {};
            if (sps.U(1) == 1) {
                for (uint32_t& v : crop) v = sps.Ue();
            }
            CHECK(sps.U(1) == 0);
            sps.CheckTrailing();
            CHECK(mb_width * 16 - 2 * (crop[0] + crop[1]) == c.width);
            CHECK(mb_height * 16 - 2 * (crop[2] + crop[3]) == c.height);
        }
        const Nal& slice = nals.back();
        BitWalker b(slice.rbsp);
        CHECK(b.Ue() == 0);
        const uint32_t type = b.Ue();
        CHECK(b.Ue() == 0);
        const uint32_t frame_num = b.U(4);
        if (!c.key) {
            CHECK(slice.header[0] == 0x61 && type == 5 && frame_num == 1);
            CHECK(b.U(3) == 0 && b.Ue() == 0);
            CHECK(b.Ue() == mb_width * mb_height);  // mb_skip_run
            b.CheckTrailing();
            continue;
        }
        CHECK(slice.header[0] == 0x65 && type == 7 && frame_num == 0);
        b.Ue();  // idr_pic_id
        CHECK(b.U(2) == 0 && b.Ue() == 0);
        CHECK(b.Ue() == 25);  // I_PCM
        b.Align();
        for (int i = 0; i < 384; ++i) CHECK(b.U(8) == (i < 256 ? c.y : (i < 320 ? c.u : c.v)));
        for (uint32_t mb = 1; mb < mb_width * mb_height; ++mb) {
            CHECK(b.Ue() == 3 && b.Ue() == 0 && b.Ue() == 0);  // Intra16x16 DC, chroma DC, no QP change
            // Only the two macroblocks next to the I_PCM one use the code table for many coefficients.
            const bool next_to_pcm = mb == 1 || mb == mb_width;
            CHECK(next_to_pcm ? b.U(6) == 3 : b.U(1) == 1);
        }
        b.CheckTrailing();
    }
}

inline void TestHevcVectors() {
    for (const VectorChunk& c : kHevcVectors) {
        const std::vector<Nal> nals = SplitNals(c, 2);
        CHECK(nals.size() == 4);
        const uint32_t types[] = {32, 33, 34, 20};  // VPS, SPS, PPS, IDR_N_LP
        for (size_t i = 0; i < 4; ++i) CHECK(((nals[i].header[0] >> 1) & 63u) == types[i] && nals[i].header[1] == 1);
        BitWalker sps(nals[1].rbsp);
        CHECK(sps.U(8) == 1);   // no sub-layers, temporal nesting
        CHECK(sps.U(8) == 1);   // Main
        for (int i = 0; i < 10; ++i) sps.U(8);
        CHECK(sps.U(8) == 93);  // level 3.1
        CHECK(sps.Ue() == 0 && sps.Ue() == 1);
        CHECK(sps.Ue() == c.width && sps.Ue() == c.height);
        CHECK(nals[3].rbsp[0] == 0xAF);  // the whole slice header: first slice, PPS 0, I, no QP change
    }
}

// ---- Decoder against the driver model ----

inline void TestDiscovery() {
    FakeVenus fake;
    CHECK(FindVenusNode(fake, VenusNode::kDecoder) == "/dev/video2");
    CHECK(FindVenusNode(fake, VenusNode::kEncoder) == "/dev/video1");
    CHECK(fake.OpenFds() == 0);
    fake.nodes = {{"/dev/video0", FakeVenus::NodeKind::kDecoder}, {"/dev/video5", FakeVenus::NodeKind::kCamera}};
    fake.cameras_opened = 0;
    CHECK(FindVenusNode(fake, VenusNode::kDecoder) == "/dev/video0");
    CHECK(fake.cameras_opened == 0);
    int error = 0;
    CHECK(FindVenusNode(fake, VenusNode::kEncoder, &error).empty() && error == -ENODEV);
    fake.open_error = EACCES;
    CHECK(FindVenusNode(fake, VenusNode::kDecoder, &error).empty() && error == -EACCES);
}

// The whole probe must pass on the model, without upsetting it and without leaks.
inline void TestProbe(const LogFn& log) {
    for (const bool eager : {false, true}) {
        FakeVenus fake;
        fake.eager = eager;
        const ProbeResult r = RunProbe(fake, ReferenceNv12Layout, log);
        CHECK(r.failures == 0 && r.notes == 0);
        CHECK(r.superframe_whole && r.superframe_split && r.resume_without_flush);
        CHECK(fake.violations == 0 && fake.ignored_stops == 0);
        CHECK(fake.OpenFds() == 0 && fake.mappings == 0);
    }
}

class CountingClient : public DecoderClient {
public:
    bool OnFrame(const DecodedFrame& f) override {
        ++frames;
        last = f;
        if (keep) held.emplace_back(f.generation, f.index);
        if (release_inside) decoder->ReleaseFrame(f.generation, f.index);
        return keep;
    }
    void OnEndOfStream(int status) override {
        ++ends;
        end_status = status;
    }
    void ReleaseHeld(VenusDecoder& d) {
        for (const auto& [generation, index] : held) d.ReleaseFrame(generation, index);
        held.clear();
    }
    VenusDecoder* decoder = nullptr;
    std::vector<std::pair<uint32_t, uint32_t>> held;
    bool keep = false;
    bool release_inside = false;
    int frames = 0;
    int ends = 0;
    int end_status = 0;
    DecodedFrame last;
};

inline int Run(VenusDecoder& d, int rounds = 20) {
    int rc = 0;
    for (int i = 0; i < rounds && rc == 0; ++i) rc = d.Process(20);
    return rc;
}
inline int Queue(VenusDecoder& d, const VectorChunk& c, int64_t timestamp = 0) {
    return d.QueueInput(c.data, c.size, timestamp);
}

inline void TestDecoder() {
    const std::string node = "/dev/video2";
    DecoderConfig avc;
    {  // End of stream without input never reaches the driver (kernel patch 0005 has no address to reuse).
        FakeVenus fake;
        CountingClient client;
        VenusDecoder d(fake, client, avc);
        CHECK(d.Open(node) == 0 && d.Drain() == 0 && d.Process(20) == 0);
        CHECK(client.ends == 1 && client.end_status == 0 && fake.stops == 0);
        // Requested right after the first input, STOP waits for the capture queue.
        CHECK(Queue(d, kAvcVectors[0], 1234567) == 0 && d.Drain() == 0 && fake.stops == 0);
        CHECK(Queue(d, kAvcVectors[1]) == -EBUSY);
        CHECK(Run(d) == 0 && client.frames == 1 && client.ends == 2 && fake.stops == 1);
        CHECK(client.last.timestamp_us == 1234567);
        // Again without input, now after a flush.
        CHECK(d.Flush() == 0 && d.Drain() == 0 && Run(d) == 0 && client.ends == 3 && fake.stops == 1);
        CHECK(fake.violations == 0 && fake.ignored_stops == 0);
    }
    {  // The visible size survives S_FMT, and frames can be given back from inside the callback.
        FakeVenus fake;
        CountingClient client;
        VenusDecoder d(fake, client, avc);
        client.decoder = &d;
        client.keep = client.release_inside = true;
        CHECK(d.Open(node) == 0 && Queue(d, kAvcVectors[4]) == 0 && d.Drain() == 0 && Run(d) == 0);
        CHECK(client.frames == 1 && client.last.crop_width == 640 && client.last.crop_height == 360);
        CHECK(client.last.coded_height == 384 && client.last.stride == 640 && client.last.uv_offset == 640 * 384);
        CHECK(fake.violations == 0);
    }
    {  // More pictures than capture buffers: decoding stalls while the client keeps them all, then goes on.
        FakeVenus fake;
        CountingClient client;
        client.keep = true;
        VenusDecoder d(fake, client, avc);
        CHECK(d.Open(node) == 0);
        int queued = 0;
        int stalls = 0;
        for (int round = 0; round < 400 && queued < 40; ++round) {
            const int rc = Queue(d, queued == 0 ? kAvcVectors[0] : kAvcVectors[1]);
            CHECK(rc == 0 || rc == -EAGAIN);
            if (rc == 0) ++queued;
            CHECK(d.Process(20) == 0);
            if (rc == -EAGAIN && client.held.size() == d.stats().capture_buffers) {
                ++stalls;
                client.ReleaseHeld(d);
            }
        }
        CHECK(queued == 40 && stalls > 0);
        client.keep = false;
        client.ReleaseHeld(d);
        CHECK(d.Drain() == 0 && Run(d, 60) == 0 && client.frames == 40 && client.end_status == 0);
        d.ReleaseFrame(0, 0);  // stale and out of range: ignored
        d.ReleaseFrame(client.last.generation, 1000);
        CHECK(fake.violations == 0);
    }
    for (int mode = 0; mode < 3; ++mode) {  // A flush in the middle of a resolution change.
        for (int rounds = 0; rounds < 6; ++rounds) {
            FakeVenus fake;
            fake.eager = mode == 1;
            fake.late_change = mode == 2;
            CountingClient client;
            VenusDecoder d(fake, client, avc);
            CHECK(d.Open(node) == 0 && Queue(d, kAvcVectors[0]) == 0 && Run(d) == 0);
            CHECK(Queue(d, kAvcVectors[4]) == 0 && Run(d, rounds) == 0 && d.Flush() == 0);
            const int before = client.frames;
            CHECK(Queue(d, kAvcVectors[2]) == 0 && Queue(d, kAvcVectors[3]) == 0 && d.Drain() == 0);
            CHECK(Run(d, 60) == 0 && client.frames == before + 2 && client.end_status == 0 && client.ends == 1);
            CHECK(client.last.crop_height == 240 && fake.violations == 0 && fake.ignored_stops == 0);
        }
    }
    {  // LAST never comes: the change goes on after the timeout.
        FakeVenus fake;
        fake.lose_last = true;
        CountingClient client;
        VenusDecoder d(fake, client, avc);
        CHECK(d.Open(node) == 0 && Queue(d, kAvcVectors[0]) == 0 && Queue(d, kAvcVectors[4]) == 0 && d.Drain() == 0);
        CHECK(Run(d, 100) == 0 && client.frames == 2 && client.ends == 1 && d.stats().last_timeouts == 1);
    }
    {  // Garbage gives no picture, no format and no end of stream; the drain gives up.
        FakeVenus fake;
        CountingClient client;
        VenusDecoder d(fake, client, avc);
        const uint8_t garbage[16] = {1, 2, 3};
        CHECK(d.Open(node) == 0 && d.QueueInput(garbage, sizeof(garbage), 0) == 0 && d.Drain() == 0);
        CHECK(Run(d, 300) == 0 && client.frames == 0 && client.ends == 1 && client.end_status == -ETIMEDOUT);
        CHECK(fake.violations == 0 && fake.ignored_stops == 0);
    }
    {  // Input that must be refused.
        FakeVenus fake;
        CountingClient client;
        VenusDecoder d(fake, client, avc);
        CHECK(Queue(d, kAvcVectors[0]) == -EBADF && d.Process(0) == -EBADF && d.Drain() == -EBADF);
        CHECK(d.Open(node) == 0 && d.Open(node) == -EBUSY);
        const std::vector<uint8_t> large((2u << 20) + 1);
        CHECK(d.QueueInput(large.data(), large.size(), 0) == -EMSGSIZE);
        CHECK(d.QueueInput(large.data(), 0, 0) == -EINVAL && d.QueueInput(nullptr, 5, 0) == -EINVAL);
        CHECK(fake.violations == 0 && d.error() == 0);
    }
    {  // A session error makes poll() report POLLERR and every later call fail.
        FakeVenus fake;
        CountingClient client;
        VenusDecoder d(fake, client, avc);
        CHECK(d.Open(node) == 0 && Queue(d, kAvcVectors[0]) == 0 && Run(d) == 0);
        fake.BreakSession();
        CHECK(d.Process(20) == -EIO && d.Process(20) == -EIO && Queue(d, kAvcVectors[1]) == -EIO);
        CHECK(d.Drain() == -EIO && d.Flush() == -EIO && !d.error_text().empty());
    }
    {  // 10-bit output and a gralloc that does not match Venus are reported, not decoded into.
        FakeVenus fake;
        fake.ten_bit = true;
        CountingClient client;
        VenusDecoder d(fake, client, avc);
        CHECK(d.Open(node) == 0 && Queue(d, kAvcVectors[0]) == 0 && Run(d) == -EOPNOTSUPP);
        fake.ten_bit = false;
        DecoderConfig other = avc;
        other.layout = [](uint32_t width, uint32_t height) {
            Nv12Layout l = ReferenceNv12Layout(width, height);
            l.stride += 64;
            return l;
        };
        VenusDecoder mismatched(fake, client, other);
        CHECK(mismatched.Open(node) == 0 && Queue(mismatched, kAvcVectors[0]) == 0 && Run(mismatched) == -EPROTO);
        CHECK(client.frames == 0);
        DecoderConfig unknown = avc;
        unknown.codec = Fourcc('A', 'V', '0', '1');
        VenusDecoder unsupported(fake, client, unknown);
        CHECK(unsupported.Open(node) == -EOPNOTSUPP);
    }
    // Every request may fail; the error is kept and nothing leaks.
    const unsigned int requests[] = {VIDIOC_SUBSCRIBE_EVENT, VIDIOC_S_FMT,  VIDIOC_REQBUFS, VIDIOC_QUERYBUF,
                                     VIDIOC_STREAMON,        VIDIOC_QBUF,   VIDIOC_DQBUF,   VIDIOC_DQEVENT,
                                     VIDIOC_G_FMT,           VIDIOC_G_CTRL, VIDIOC_DECODER_CMD};
    for (const unsigned int request : requests) {
        for (const bool after_open : {false, true}) {
            FakeVenus fake;
            CountingClient client;
            {
                VenusDecoder d(fake, client, avc);
                if (!after_open) fake.fail_next[request] = EINVAL;
                int rc = d.Open(node);
                if (after_open) {
                    CHECK(rc == 0);
                    fake.fail_next[request] = EINVAL;
                }
                if (rc == 0) rc = Queue(d, kAvcVectors[0]);
                if (rc == 0) rc = Run(d);
                if (rc == 0) rc = Queue(d, kAvcVectors[4]);
                if (rc == 0) rc = Run(d);
                if (rc == 0) rc = d.Drain();
                if (rc == 0) rc = Run(d);
                const bool only_in_open = request == VIDIOC_QUERYBUF || request == VIDIOC_SUBSCRIBE_EVENT;
                CHECK(rc == (after_open && only_in_open ? 0 : -EINVAL));
                CHECK(d.error() == rc);
            }
            client.last = DecodedFrame{};
            CHECK(fake.OpenFds() == 0 && fake.mappings == 0);
        }
    }
}

inline void RunAll(const LogFn& log) {
    TestVp9Parser();
    log("VP9 parser: ok");
    TestAvcVectors();
    TestHevcVectors();
    log("vector syntax: ok");
    TestDiscovery();
    TestDecoder();
    log("decoder state machine: ok");
    TestProbe(log);
}

}  // namespace w737::codec2::selftest
