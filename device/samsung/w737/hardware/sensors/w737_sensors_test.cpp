// SPDX-License-Identifier: Apache-2.0
// Host test for w737_ssc_probe.h: exact request bytes, malformed input, and the probe sequence
// against a simulated SLPI.

#include <cstdio>
#include <cstdlib>

#include "w737_ssc_probe.h"

using namespace w737::sensors;
using Bytes = std::vector<uint8_t>;

#define CHECK(cond)                                                        \
    do {                                                                   \
        if (!(cond)) {                                                     \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            std::exit(1);                                                  \
        }                                                                  \
    } while (0)

static const Suid kAccel{0x1122334455667788ull, 0x99AABBCCDDEEFF00ull};
static const Suid kGyro{2, 3};

static void AppendFloat(Bytes& out, float f) {
    uint32_t bits = 0;
    std::memcpy(&bits, &f, sizeof(bits));
    AppendLe(out, bits, 4);
}

static Bytes Indication(const Suid& suid, uint32_t msg_id, const Bytes& payload) {
    Bytes ev;
    AppendTag(ev, 1, 5);
    AppendLe(ev, msg_id, 4);
    AppendTag(ev, 2, 1);
    AppendLe(ev, 12345, 8);
    AppendBytesField(ev, 3, payload);
    Bytes pb;
    AppendBytesField(pb, 1, EncodeSuid(suid));
    AppendBytesField(pb, 2, ev);

    Bytes tlvs{0x01, 0x08, 0x00, 1, 0, 0, 0, 0, 0, 0, 0, 0x02};
    AppendLe(tlvs, pb.size() + 2, 2);
    AppendLe(tlvs, pb.size(), 2);
    tlvs.insert(tlvs.end(), pb.begin(), pb.end());
    Bytes pkt{kQmiIndication, 0, 0};
    AppendLe(pkt, kQmiMsgClientIndLarge, 2);
    AppendLe(pkt, tlvs.size(), 2);
    pkt.insert(pkt.end(), tlvs.begin(), tlvs.end());
    return pkt;
}

static Bytes SuidReply(const std::string& type, const std::vector<Suid>& suids) {
    Bytes p;
    AppendBytesField(p, 1, Bytes(type.begin(), type.end()));
    for (const Suid& s : suids) AppendBytesField(p, 2, EncodeSuid(s));
    return Indication({kSuidLookup, kSuidLookup}, kMsgResponseSuid, p);
}

static Bytes Sample(const Vec3& v, bool packed) {
    Bytes p;
    if (packed) {
        Bytes f;
        for (float x : {v.x, v.y, v.z}) AppendFloat(f, x);
        AppendBytesField(p, 1, f);
    } else {
        for (float x : {v.x, v.y, v.z}) {
            AppendTag(p, 1, 5);
            AppendFloat(p, x);
        }
    }
    AppendTag(p, 2, 0);
    AppendVarint(p, 3);
    return Indication(kAccel, kMsgReportMeasurement, p);
}

static void TestRequestBytes() {
    // Checked against protoc --decode with the libssc schema and the libqmi SSC service definition
    const Bytes want{
            0x00, 0x34, 0x12, 0x20, 0x00, 0x31, 0x00,              // QMI header
            0x01, 0x2a, 0x00, 0x28, 0x00,                          // Data TLV and inner length
            0x0a, 0x12, 0x09, 0x88, 0x77, 0x66, 0x55, 0x44, 0x33, 0x22, 0x11,
            0x11, 0x00, 0xff, 0xee, 0xdd, 0xcc, 0xbb, 0xaa, 0x99,  // SUID
            0x15, 0x01, 0x02, 0x00, 0x00,                          // Message id 513
            0x1a, 0x04, 0x08, 0x01, 0x10, 0x00,                    // Processor, suspend mode
            0x22, 0x07, 0x12, 0x05, 0x0d, 0x00, 0x00, 0xc8, 0x41,  // 25.0 Hz
            0x10, 0x01, 0x00, 0x01};                               // Report type TLV
    Bytes got = BuildQmiPacket(0x1234, BuildEnableStreamRequest(kAccel, 25.0f));
    CHECK(got == want);
}

static void TestMalformed() {
    const auto ignore = [](const std::string&) {};
    const Bytes good = Sample({1, 2, 3}, false);
    for (size_t cut = 0; cut < good.size(); ++cut) {
        const Bytes part(good.begin(), good.begin() + static_cast<std::ptrdiff_t>(cut));  // Exact allocation for ASan
        SscProbe p([](const Bytes&) { return true; }, ignore);
        p.Start(0);
        p.OnPacket(part.data(), part.size(), 0);
    }
    for (size_t i = 0; i < good.size(); ++i) {
        for (int bit = 0; bit < 8; ++bit) {
            Bytes bad = good;
            bad[i] = static_cast<uint8_t>(bad[i] ^ (1u << bit));
            SscProbe p([](const Bytes&) { return true; }, ignore);
            p.Start(0);
            p.OnPacket(bad.data(), bad.size(), 0);
        }
    }
}

struct FakeSlpi {
    int64_t accel_after{0};
    bool has_accel{true};
    int disables_to_ignore{0};
    bool stream_stalls{false};
    bool packed{false};
    int samples_after_ack{0};

    int64_t now{0};
    bool streaming{false};
    int enables{0};
    int disables{0};
    int64_t next_sample{0};
    std::vector<Bytes> out;
    std::vector<std::string> log;

    bool OnRequest(const Bytes& pkt) {
        QmiMessage m;
        CHECK(ParseQmi({pkt.data(), pkt.size()}, &m));
        CHECK(m.type == kQmiRequest && m.msg_id == kQmiMsgClientReq && m.tlvs.size == pkt.size() - 7);
        Span tlv;
        CHECK(m.Tlv(0x01, &tlv) && ReadLe(tlv.data, 2) == tlv.size - 2);
        Suid suid;
        uint32_t msg_id = 0;
        std::string type;
        PbReader r({tlv.data + 2, tlv.size - 2});
        PbField f;
        while (r.Next(&f)) {
            if (f.number == 1) CHECK(ParseSuid(f.bytes, &suid));
            if (f.number == 2) {
                CHECK(f.wire == 5);
                msg_id = static_cast<uint32_t>(f.value);
            }
            if (f.number == 4 && msg_id == kMsgRequestSuid) {
                PbReader body(f.bytes);
                PbField b;
                CHECK(body.Next(&b) && b.number == 2);
                std::vector<Suid> none;
                CHECK(ParseSuidResponse(b.bytes, &type, &none));
            }
        }
        CHECK(r.ok());
        if (msg_id == kMsgDisable) {
            ++disables;
            CHECK(suid == kAccel);
            if (disables <= disables_to_ignore) return true;
            streaming = false;
        }
        Bytes ack{kQmiResponse};
        AppendLe(ack, m.txn, 2);
        AppendLe(ack, kQmiMsgClientReq, 2);
        for (uint8_t b : {7, 0, 2, 4, 0, 0, 0, 0, 0}) ack.push_back(b);
        out.push_back(ack);
        if (msg_id == kMsgDisable) {
            for (int i = 0; i < samples_after_ack; ++i) out.push_back(Sample({0, 0, 1}, packed));
        } else if (msg_id == kMsgRequestSuid) {
            std::vector<Suid> suids;
            if (type == "accel" && has_accel && now >= accel_after) suids = {kAccel};
            if (type == "gyro" && now >= accel_after) suids = {kGyro};
            out.push_back(SuidReply(type, suids));
        } else if (msg_id == kMsgEnableContinuous) {
            CHECK(suid == kAccel);
            ++enables;
            streaming = true;
            next_sample = now + 40;
        }
        return true;
    }

    bool Logged(const char* text) const {
        for (const std::string& line : log) {
            if (line.find(text) != std::string::npos) return true;
        }
        return false;
    }

    bool Run(int64_t abort_at = -1) {
        SscProbe probe([this](const Bytes& p) { return OnRequest(p); },
                       [this](const std::string& s) { log.push_back(s); });
        probe.Start(now);
        for (; !probe.done(); now += 20) {
            CHECK(now < 200000);
            if (abort_at >= 0 && now >= abort_at) probe.Abort(now);
            if (streaming && !stream_stalls && now >= next_sample) {
                out.push_back(Sample({0.1f, 9.7f, -1.5f}, packed));
                next_sample += 40;
            }
            std::vector<Bytes> batch;
            batch.swap(out);
            for (const Bytes& p : batch) probe.OnPacket(p.data(), p.size(), now);
            probe.Tick(now);
        }
        return probe.passed();
    }
};

static void TestProbe() {
    for (bool packed : {false, true}) {
        FakeSlpi s;
        s.packed = packed;
        s.accel_after = 9000;  // The registry comes up late
        CHECK(s.Run());
        CHECK(s.enables == 1 && s.disables == 1 && !s.streaming);
        CHECK(s.Logged("accel: SUID 99aabbccddeeff001122334455667788") && s.Logged("gyro: SUID"));
        CHECK(s.Logged("mag: no SUID"));
        CHECK(s.Logged("accel raw 8/8: x=+0.100 y=+9.700 z=-1.500") && !s.Logged("accel raw 9"));
        CHECK(s.Logged("rotation 0") && s.Logged("PASS"));
    }
    {
        FakeSlpi s;
        s.has_accel = false;
        CHECK(!s.Run());
        CHECK(s.now >= SscProbe::kLookupTimeoutMs && s.enables == 0 && s.disables == 0 && s.Logged("no accel SUID"));
    }
    {
        FakeSlpi s;
        s.disables_to_ignore = 1;
        CHECK(s.Run());
        CHECK(s.disables == 2 && !s.streaming);
    }
    {
        FakeSlpi s;
        s.disables_to_ignore = 99;
        CHECK(!s.Run());
        CHECK(s.disables == SscProbe::kDisableAttempts && s.Logged("NOT acknowledged"));
    }
    {
        FakeSlpi s;
        s.stream_stalls = true;
        CHECK(!s.Run());
        CHECK(s.disables == 1 && !s.streaming && s.Logged("only 0 of 8"));
    }
    {
        FakeSlpi s;
        s.samples_after_ack = 2;
        CHECK(!s.Run());
        CHECK(s.Logged("2 late sample"));
    }
    {
        FakeSlpi s;
        CHECK(!s.Run(3200));  // Mid-stream: gyro found, mag missing, so the stream opens at 3 s
        CHECK(s.enables == 1 && s.disables == 1 && !s.streaming && s.Logged("aborted"));
    }
}

static void TestRotation() {
    CHECK(ClassifyRotationFromAccel({0, 9.81f, 0}) == 0);
    CHECK(ClassifyRotationFromAccel({9.81f, 0, 0}) == 1);
    CHECK(ClassifyRotationFromAccel({0, -9.81f, 0}) == 2);
    CHECK(ClassifyRotationFromAccel({-9.81f, 0, 0}) == 3);
}

int main() {
    TestRequestBytes();
    TestMalformed();
    TestProbe();
    TestRotation();
    std::printf("w737_sensors_test: PASS\n");
    return 0;
}
