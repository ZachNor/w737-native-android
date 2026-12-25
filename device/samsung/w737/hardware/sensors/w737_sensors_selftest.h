// SPDX-License-Identifier: Apache-2.0
// Checks that need no QRTR, Binder or test framework. Run by the HAL itself (--self-test, on ARM64 in
// the QEMU smoke test) and by w737_sensors_test.cpp under the sanitizers on the build host.
#pragma once

#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include "w737_fmq_view.h"
#include "w737_sensors_core.h"
#include "w737_ssc_probe.h"

#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            std::exit(1);                                                        \
        }                                                                        \
    } while (0)

namespace w737::sensors::selftest {

using Bytes = std::vector<uint8_t>;

inline constexpr Suid kAccel{0x1122334455667788ull, 0x99AABBCCDDEEFF00ull};

// ---- SLPI messages ----

inline void AppendFloat(Bytes& out, float f) {
    uint32_t bits = 0;
    std::memcpy(&bits, &f, sizeof(bits));
    AppendLe(out, bits, 4);
}

struct TestEvent {
    uint32_t msg_id;
    uint64_t tick;
    Bytes payload;
};

inline Bytes Indication(const Suid& suid, const std::vector<TestEvent>& events) {
    Bytes pb;
    AppendBytesField(pb, 1, EncodeSuid(suid));
    for (const TestEvent& e : events) {
        Bytes ev;
        AppendTag(ev, 1, 5);
        AppendLe(ev, e.msg_id, 4);
        AppendTag(ev, 2, 1);
        AppendLe(ev, e.tick, 8);
        AppendBytesField(ev, 3, e.payload);
        AppendBytesField(pb, 2, ev);
    }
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

inline Bytes SuidReply(const std::string& type, const std::vector<Suid>& suids) {
    Bytes p;
    AppendBytesField(p, 1, Bytes(type.begin(), type.end()));
    for (const Suid& s : suids) AppendBytesField(p, 2, EncodeSuid(s));
    return Indication({kSuidLookup, kSuidLookup}, {{kMsgResponseSuid, 12345, p}});
}

inline TestEvent SampleEvent(const Vec3& v, bool packed, uint64_t tick) {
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
    return {kMsgReportMeasurement, tick, p};
}

inline Bytes Sample(const Vec3& v, bool packed) { return Indication(kAccel, {SampleEvent(v, packed, 12345)}); }

inline Bytes Response(uint16_t txn, uint16_t result = 0) {
    Bytes r{kQmiResponse};
    AppendLe(r, txn, 2);
    AppendLe(r, kQmiMsgClientReq, 2);
    AppendLe(r, 7, 2);
    r.push_back(0x02);
    AppendLe(r, 4, 2);
    AppendLe(r, result, 2);
    AppendLe(r, 0, 2);
    return r;
}

inline void TestRequestBytes() {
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
    CHECK(BuildQmiPacket(0x1234, BuildEnableStreamRequest(kAccel, 25.0f)) == want);
}

// ---- Fast message queue ----

struct Element {
    uint64_t a;
    uint32_t b[4];
};
static_assert(sizeof(Element) == 24);

// Lays a queue out in a memfd the way libfmq does, plus an offset
struct TestQueue {
    static constexpr int64_t kElements = 4;
    int fd;
    int64_t size;
    FmqLayout layout;

    explicit TestQueue(int64_t offset) {
        const int64_t ring = kElements * static_cast<int64_t>(sizeof(Element));
        size = offset + 16 + ring + 8;
        fd = ::memfd_create("w737_fmq_test", MFD_CLOEXEC);
        CHECK(fd >= 0 && ::ftruncate(fd, size) == 0);
        layout.grantors = {{0, offset, 8}, {0, offset + 8, 8}, {0, offset + 16, ring}, {0, offset + 16 + ring, 4}};
        layout.fds = {fd};
        layout.quantum = sizeof(Element);
        layout.flags = kFmqSynchronizedReadWrite;
    }
    ~TestQueue() { ::close(fd); }
    TestQueue(const TestQueue&) = delete;
    TestQueue& operator=(const TestQueue&) = delete;

    uint64_t Word(int64_t at) const {
        uint64_t v = 0;
        CHECK(::pread(fd, &v, sizeof(v), at) == static_cast<ssize_t>(sizeof(v)));
        return v;
    }
};

inline void TestFmqRing(int64_t offset) {
    TestQueue q(offset);
    const uint64_t junk = 77;
    CHECK(::pwrite(q.fd, &junk, 8, offset) == 8 && ::pwrite(q.fd, &junk, 8, offset + 8) == 8);

    W737FmqView<Element> writer;
    W737FmqView<Element> reader;
    std::string error;
    CHECK(writer.attach(q.layout, true, true, &error) && writer.capacity() == 4);
    CHECK(q.Word(offset) == 0 && q.Word(offset + 8) == 0);
    CHECK(reader.attach(q.layout, true, false, &error));

    Element e{};
    CHECK(!reader.read(&e, 1));
    uint64_t next_in = 1;
    uint64_t next_out = 1;
    for (int round = 0; round < 20; ++round) {
        Element in[3];
        for (Element& x : in) {
            x.a = next_in;
            for (uint32_t& w : x.b) w = static_cast<uint32_t>(next_in * 3);
            ++next_in;
        }
        CHECK(writer.write(in, 3));      // Wraps around in most rounds
        CHECK(!writer.write(in, 2));     // Only one slot left: all or nothing
        for (int i = 0; i < 3; ++i) {
            CHECK(reader.read(&e, 1) && e.a == next_out && e.b[0] == next_out * 3 && e.b[3] == next_out * 3);
            ++next_out;
        }
        CHECK(!reader.read(&e, 1));
    }
    // The counters are bytes and never wrap
    CHECK(q.Word(offset) == 60 * sizeof(Element) && q.Word(offset + 8) == 60 * sizeof(Element));

    // A reader that corrupts its counter must not make us write out of bounds
    const uint64_t bad = 60 * sizeof(Element) + 1;
    CHECK(::pwrite(q.fd, &bad, 8, offset) == 8 && !writer.write(&e, 1));

    CHECK(writer.attach(q.layout, true, true, &error) && writer.attached());  // Again on the same object
    writer.reset();
    CHECK(!writer.attached() && !writer.write(&e, 1));
}

inline void TestFmqRejects() {
    using Edit = void (*)(FmqLayout&);
    const Edit edits[] = {
            [](FmqLayout& q) { q.quantum = 20; },
            [](FmqLayout& q) { q.flags = 2; },
            [](FmqLayout& q) { q.grantors.resize(3); },          // No event flag
            [](FmqLayout& q) { q.grantors.clear(); },
            [](FmqLayout& q) { q.fds.clear(); },
            [](FmqLayout& q) { q.fds[0] = -1; },
            [](FmqLayout& q) { q.grantors[1].fd_index = 1; },
            [](FmqLayout& q) { q.grantors[1].fd_index = -1; },
            [](FmqLayout& q) { q.grantors[0].extent = 4; },
            [](FmqLayout& q) { q.grantors[1].extent = 4; },
            [](FmqLayout& q) { q.grantors[2].extent = 0; },
            [](FmqLayout& q) { q.grantors[2].extent -= 1; },
            [](FmqLayout& q) { q.grantors[2].extent += 24 * 1000; },  // Past the end of the file
            [](FmqLayout& q) { q.grantors[2].extent = INT64_MAX; },
            [](FmqLayout& q) { q.grantors[3].extent = 2; },
            [](FmqLayout& q) { q.grantors[0].offset += 4; },
            [](FmqLayout& q) { q.grantors[3].offset += 2; },
            [](FmqLayout& q) { q.grantors[0].offset = -8; },
    };
    for (const Edit edit : edits) {
        TestQueue q(0);
        const uint64_t mark = 0x5A5A;
        CHECK(::pwrite(q.fd, &mark, 8, 0) == 8);
        FmqLayout bad = q.layout;
        edit(bad);
        W737FmqView<Element> view;
        std::string error;
        CHECK(!view.attach(bad, true, true, &error) && !error.empty() && !view.attached());
        CHECK(q.Word(0) == mark);  // Nothing was written
    }
    TestQueue q(0);
    q.layout.quantum = 20;
    W737FmqView<Element> view;
    std::string error;
    CHECK(!view.attach(q.layout, true, true, &error) && error == "quantum: got 20, expected 24");
    q.layout.quantum = 24;
    q.layout.grantors.resize(3);
    CHECK(view.attach(q.layout, false, true, &error) && view.waitBits(1, 1'000'000'000) == 0);
}

inline int64_t MonotonicNs() {
    timespec ts{};
    ::clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<int64_t>(ts.tv_sec) * 1'000'000'000 + ts.tv_nsec;
}

inline void TestEventFlag() {
    TestQueue q(4096 + 8);
    W737FmqView<Element> a;
    W737FmqView<Element> b;
    std::string error;
    CHECK(a.attach(q.layout, true, true, &error) && b.attach(q.layout, true, false, &error));

    // An expired wait takes the requested time: too short means the deadline was not absolute
    for (const int64_t timeout : {int64_t{0}, int64_t{30'000'000}, int64_t{1'050'000'000}}) {
        const int64_t start = MonotonicNs();
        CHECK(a.waitBits(2, timeout) == 0);
        CHECK(MonotonicNs() - start >= timeout);
    }
    b.wake(3);
    CHECK(a.waitBits(2, 0) == 2 && a.waitBits(1, 0) == 1 && a.waitBits(3, 0) == 0);

    // Producer and consumer on separate mappings, both sleeping on the flag
    constexpr uint64_t kCount = 2000;
    std::thread consumer([&b] {
        for (uint64_t want = 1; want <= kCount;) {
            Element e{};
            if (b.read(&e, 1)) {
                CHECK(e.a == want);
                ++want;
                b.wake(2);
            } else {
                b.waitBits(1, 5'000'000'000);
            }
        }
    });
    for (uint64_t i = 1; i <= kCount; ++i) {
        const Element e{i, {}};
        while (!a.write(&e, 1)) a.waitBits(2, 5'000'000'000);
        a.wake(1);
    }
    consumer.join();
}

// ---- Timestamps ----

inline void TestTimestamps() {
    constexpr int64_t kNow = 1'000'000'000'000;
    constexpr uint64_t kTick40Ms = 768000;  // 19.2 MHz
    TimestampSync t;
    CHECK(t.Convert(5, 5, kNow) == kNow);
    CHECK(t.Convert(5, 5, kNow) == kNow + 1);  // Same time again
    CHECK(t.Convert(5, 5, kNow - 1000) == kNow + 2);

    const int64_t later = kNow + 200'000'000;
    const uint64_t last = 100'000'000;
    CHECK(t.Convert(last - 2 * kTick40Ms, last, later) == later - 80'000'000);
    CHECK(t.Convert(last - kTick40Ms, last, later) == later - 40'000'000);
    CHECK(t.Convert(last, last, later) == later);

    // Older than the last event, too far apart, or running backwards
    CHECK(t.Convert(last - 2 * kTick40Ms, last, later + 40'000'000) == later + 1);
    const int64_t much_later = later + 10'000'000'000;
    CHECK(t.Convert(last - 9'600'000, last, much_later) == much_later - 500'000'000);
    CHECK(t.Convert(last - 9'600'001, last, much_later) == much_later);
    CHECK(t.Convert(last + 1, last, much_later + 5) == much_later + 5);
    CHECK(t.Convert(0, UINT64_MAX, much_later + 6) == much_later + 6);
}

// ---- SensorsCore ----

struct Request {
    uint16_t txn;
    uint32_t msg_id;
    Suid suid;
    float rate;
};

inline constexpr Suid kGyroSuid{21, 1};
inline constexpr Suid kMagSuid{22, 1};
inline constexpr Suid kGyroCalSuid{23, 1};
inline constexpr Suid kMagCalSuid{24, 1};

struct Harness {
    std::vector<Request> sent;
    std::vector<int64_t> accel_ts;
    std::vector<std::string> events;  // "accel" and "flush", in order
    struct Other {
        int32_t handle;
        Vec3 v;
        int32_t status;
    };
    std::vector<Other> others;  // Samples of the gyroscope and the magnetometer
    int64_t now{1000};
    SensorsCore core{{.send = [this](const Bytes& p) { sent.push_back(Decode(p)); },
                      .emit_sample =
                              [this](int32_t handle, int64_t ts, const Vec3& v, int32_t status) {
                                  if (handle == kHandleAccel) {
                                      CHECK(status == kStatusHigh);
                                      accel_ts.push_back(ts);
                                      events.push_back("accel");
                                  } else {
                                      others.push_back({handle, v, status});
                                  }
                              },
                      .emit_flush =
                              [this](int32_t handle) {
                                  CHECK(SensorsCore::IsHandle(handle));
                                  events.push_back(handle == kHandleAccel ? "flush" : "other flush");
                              },
                      .log = [](const std::string&) {}}};

    static Request Decode(const Bytes& pkt) {
        QmiMessage m;
        Span tlv;
        CHECK(ParseQmi({pkt.data(), pkt.size()}, &m) && m.type == kQmiRequest && m.Tlv(0x01, &tlv));
        Request r{m.txn, 0, {}, 0.0f};
        PbReader reader({tlv.data + 2, tlv.size - 2});
        PbField f;
        while (reader.Next(&f)) {
            if (f.number == 1) CHECK(ParseSuid(f.bytes, &r.suid));
            if (f.number == 2) r.msg_id = static_cast<uint32_t>(f.value);
            if (f.number == 4 && r.msg_id == kMsgEnableContinuous) {
                PbReader body(f.bytes);
                PbField b;
                CHECK(body.Next(&b));
                PbReader rate(b.bytes);
                CHECK(rate.Next(&b) && b.wire == 5);
                const uint32_t bits = static_cast<uint32_t>(b.value);
                std::memcpy(&r.rate, &bits, sizeof(r.rate));
            }
        }
        CHECK(reader.ok());
        return r;
    }

    void Packet(const Bytes& p) { core.OnPacket(p.data(), p.size(), now, now * 1'000'000); }
    void Ack() { Packet(Response(sent.back().txn)); }
    void Tick(int64_t advance = 0) {
        now += advance;
        core.Tick(now);
    }
    int64_t Timeout() const { return core.NextTimeoutMs(now); }
    size_t Count(uint32_t msg_id) const {
        size_t n = 0;
        for (const Request& r : sent) n += r.msg_id == msg_id;
        return n;
    }
    void FindOthers() {
        Packet(SuidReply("gyro", {kGyroSuid}));
        Packet(SuidReply("mag", {kMagSuid}));
        Packet(SuidReply("gyro_cal", {kGyroCalSuid}));
        Packet(SuidReply("mag_cal", {kMagCalSuid}));
    }
    // Connected, SUIDs known, nothing enabled
    void Connect() {
        core.OnServiceUp(now);
        Packet(SuidReply("accel", {kAccel}));
        FindOthers();
        CHECK(core.ready(kHandleAccel));
        Tick();
    }
    void Enable(int64_t period_ns = 20'000'000) {
        core.SetPeriodNs(kHandleAccel, period_ns);
        core.SetEnabled(kHandleAccel, true);
        Tick();
        CHECK(sent.back().msg_id == kMsgEnableContinuous && sent.back().suid == kAccel);
        Ack();
    }
};

inline void TestLookup() {
    Harness h;
    CHECK(h.Timeout() == -1);  // No service: nothing to do
    h.core.OnServiceUp(h.now);
    CHECK(h.Count(kMsgRequestSuid) == kStreamCount && h.Timeout() == 1000);
    h.Tick(999);
    CHECK(h.Count(kMsgRequestSuid) == kStreamCount);
    for (int i = 0; i < 100; ++i) {  // Registry not read yet: empty lists, wrong types
        h.Packet(SuidReply("accel", {}));
        h.Packet(SuidReply("light", {kAccel}));
        h.Tick(h.Timeout());
    }
    CHECK(!h.core.ready(kHandleAccel) && h.Timeout() == 5000);
    h.Packet(SuidReply("accel", {kAccel}));
    CHECK(h.core.ready(kHandleAccel) && h.Timeout() == -1);
    h.sent.clear();
    h.Tick(3600'000);
    CHECK(h.sent.empty());  // Idle
}

inline void TestLookupSchedule() {
    Harness h;
    h.core.OnServiceUp(h.now);
    const int64_t start = h.now;
    std::vector<int64_t> at;
    while (h.now - start < 60000) {
        const size_t before = h.sent.size();
        h.Tick(h.Timeout());
        // The optional sensors are given up after the fast phase, the accelerometer never is
        CHECK(h.sent.size() == before + (h.now - start < 30000 ? kStreamCount : 1));
        at.push_back(h.now - start);
    }
    CHECK(at[0] == 1000 && at[29] == 30000 && at[30] == 35000 && at[31] == 40000);
}

inline void TestStream() {
    Harness h;
    h.core.SetEnabled(kHandleAccel, true);  // Before the SLPI is up, and without batch()
    h.Tick();
    CHECK(h.sent.empty());
    h.core.OnServiceUp(h.now);
    h.Packet(SuidReply("accel", {kAccel}));
    CHECK(h.sent.back().msg_id == kMsgEnableContinuous && h.sent.back().rate == 25.0f);
    h.FindOthers();
    CHECK(h.Count(kMsgEnableContinuous) == 1 && h.Timeout() == 1000);
    h.Packet(Response(h.sent.back().txn, 1));  // Rejected: try again
    h.Tick(1000);
    CHECK(h.Count(kMsgEnableContinuous) == 2);
    h.Ack();
    CHECK(h.Timeout() == -1);
    h.Tick(60000);
    CHECK(h.Count(kMsgEnableContinuous) == 2);

    h.core.SetPeriodNs(kHandleAccel, 39'500'000);  // Less than 0.5 Hz away
    h.Tick();
    CHECK(h.Count(kMsgEnableContinuous) == 2);
    h.core.SetPeriodNs(kHandleAccel, 1);  // Clamped to 100 Hz
    h.Tick();
    CHECK(h.Count(kMsgEnableContinuous) == 3 && h.sent.back().rate == 100.0f);
    h.Ack();
    h.core.SetPeriodNs(kHandleAccel, INT64_MAX);
    h.Tick();
    CHECK(h.Count(kMsgEnableContinuous) == 4 && h.sent.back().rate == 5.0f);
    h.Ack();
    CHECK(h.Count(kMsgDisable) == 0);

    // Three samples in one indication, 40 ms apart
    h.now += 1000;
    h.Packet(Indication(kAccel, {SampleEvent({1, 2, 3}, true, 1'000'000), SampleEvent({1, 2, 3}, false, 1'768'000),
                                 SampleEvent({NAN, 2, 3}, true, 1'768'001), SampleEvent({1, 2, 3}, true, 2'536'000)}));
    const int64_t ns = h.now * 1'000'000;
    CHECK((h.accel_ts == std::vector<int64_t>{ns - 80'000'000, ns - 40'000'000, ns}));
    h.Packet(Indication({7, 7}, {SampleEvent({1, 2, 3}, true, 1)}));  // Not our sensor
    CHECK(h.accel_ts.size() == 3);
}

inline void TestDisable() {
    Harness h;
    h.Connect();
    h.Enable();
    h.core.SetEnabled(kHandleAccel, false);
    h.Tick();
    CHECK(h.sent.back().msg_id == kMsgDisable && h.sent.back().suid == kAccel && h.Timeout() == 500);
    const uint16_t first = h.sent.back().txn;
    h.Packet(Response(static_cast<uint16_t>(first + 100)));  // Someone else's answer
    h.Tick(500);
    CHECK(h.Count(kMsgDisable) == 2);
    h.Packet(Sample({1, 2, 3}, true));
    CHECK(h.accel_ts.empty());  // Nothing after activate(false)
    h.Packet(Response(first));  // A late answer to the first request counts
    CHECK(h.Timeout() == -1);
    h.Tick(60000);
    CHECK(h.Count(kMsgDisable) == 2);

    // No answer at all: three requests, then give up until samples show it still runs
    h.Enable();
    h.core.SetEnabled(kHandleAccel, false);
    h.Tick();
    for (int i = 0; i < 10; ++i) h.Tick(500);
    CHECK(h.Count(kMsgDisable) == 5 && h.Timeout() == -1);
    h.now += 10000;
    h.Packet(Sample({1, 2, 3}, true));
    h.Tick();
    CHECK(h.Count(kMsgDisable) == 6 && h.accel_ts.empty());
    h.Ack();
    h.Packet(Sample({1, 2, 3}, true));  // Was already on its way
    h.Tick();
    CHECK(h.Count(kMsgDisable) == 6 && h.Timeout() == -1);

    // Enabled again while the disable request is pending: the last request must be an enable
    h.Enable();
    h.core.SetEnabled(kHandleAccel, false);
    h.Tick();
    const uint16_t disable = h.sent.back().txn;
    h.core.SetEnabled(kHandleAccel, true);
    h.Tick();
    CHECK(h.sent.back().msg_id == kMsgEnableContinuous);
    h.Packet(Response(disable));
    h.Ack();
    h.Packet(Sample({1, 2, 3}, true));
    CHECK(h.accel_ts.size() == 1 && h.Timeout() == -1);
}

inline void TestServiceRestart() {
    Harness h;
    h.Connect();
    h.Enable();
    h.Packet(Indication(kAccel, {SampleEvent({1, 2, 3}, true, 900'000'000'000)}));
    h.core.OnServiceDown();
    CHECK(!h.core.ready(kHandleAccel) && h.core.enabled(kHandleAccel) && h.Timeout() == -1);
    const size_t sent = h.sent.size();
    h.Packet(Sample({1, 2, 3}, true));
    h.Tick(5000);
    CHECK(h.sent.size() == sent && h.accel_ts.size() == 1);

    h.core.OnServiceUp(h.now);
    CHECK(h.sent.back().msg_id == kMsgRequestSuid);
    const Suid moved{42, 43};
    h.FindOthers();
    h.Packet(SuidReply("accel", {moved}));
    CHECK(h.sent.back().msg_id == kMsgEnableContinuous && h.sent.back().suid == moved && h.sent.back().rate == 50.0f);
    h.Ack();
    h.Packet(Indication(moved, {SampleEvent({1, 2, 3}, true, 5)}));  // The tick counter may start over
    CHECK(h.accel_ts.size() == 2 && h.accel_ts[1] == h.now * 1'000'000 && h.accel_ts[1] > h.accel_ts[0]);
}

inline void TestFlush() {
    Harness h;
    CHECK(!h.core.RequestFlush(kHandleAccel));  // Not enabled
    h.core.SetEnabled(kHandleAccel, true);
    CHECK(!h.core.RequestFlush(0) && !h.core.RequestFlush(kHandleGyro) && !h.core.RequestFlush(4));
    CHECK(h.core.RequestFlush(kHandleAccel));
    h.Tick();
    CHECK(h.events == std::vector<std::string>{"flush"});  // Even without the SLPI

    h.Connect();
    h.Ack();
    h.events.clear();
    CHECK(h.core.RequestFlush(kHandleAccel) && h.core.RequestFlush(kHandleAccel));
    h.Packet(Sample({1, 2, 3}, true));
    h.Tick();
    CHECK((h.events == std::vector<std::string>{"flush", "flush", "accel"}));

    h.core.SetEnabled(kHandleAccel, false);
    CHECK(!h.core.RequestFlush(kHandleAccel));
}

inline Bytes CalEvent(const Vec3& bias, uint64_t status) {
    Bytes p;
    for (const float f : {bias.x, bias.y, bias.z}) {
        uint32_t bits = 0;
        std::memcpy(&bits, &f, sizeof(bits));
        AppendTag(p, 1, 5);
        AppendLe(p, bits, 4);
    }
    AppendTag(p, 3, 0);
    AppendVarint(p, status);
    return p;
}

// Gyroscope and magnetometer run next to the accelerometer, each with its calibration
inline void TestOtherStreams() {
    Harness h;
    h.Connect();
    h.Enable();
    const auto last = [&h](size_t back) { return h.sent[h.sent.size() - 1 - back]; };

    h.core.SetPeriodNs(kHandleMag, 100'000'000);
    h.core.SetEnabled(kHandleMag, true);
    h.Tick();
    CHECK(last(1).msg_id == kMsgEnableContinuous && last(1).suid == kMagSuid && last(1).rate == 10.0f);
    CHECK(last(0).msg_id == kMsgEnableOnChange && last(0).suid == kMagCalSuid);
    h.Packet(Response(last(1).txn));
    h.Packet(Response(last(0).txn));
    CHECK(h.Timeout() == -1);

    h.Packet(Indication(kMagSuid, {SampleEvent({10, 20, 30}, true, 1)}));
    CHECK(h.others.size() == 1 && h.others[0].handle == kHandleMag && h.others[0].status == kStatusUnreliable);
    CHECK(h.others[0].v.x == 10.0f);
    h.Packet(Indication(kMagCalSuid, {{kMsgReportCalibration, 1, CalEvent({1, 2, NAN}, 3)}}));  // Ignored
    h.Packet(Indication(kMagCalSuid, {{kMsgReportCalibration, 1, CalEvent({1, 2, 3}, 2)}}));
    h.Packet(Indication(kMagSuid, {SampleEvent({10, 20, 30}, false, 2)}));
    CHECK(h.others.size() == 2 && h.others[1].status == 2);
    CHECK(h.others[1].v.x == 9.0f && h.others[1].v.y == 18.0f && h.others[1].v.z == 27.0f);
    h.Packet(Sample({1, 2, 3}, true));
    CHECK(h.accel_ts.size() == 1);
    CHECK(h.core.RequestFlush(kHandleMag));
    h.Tick();
    CHECK(h.events.back() == "other flush");

    // Only the magnetometer and its calibration stop
    h.sent.clear();
    h.core.SetEnabled(kHandleMag, false);
    h.Tick();
    CHECK(h.sent.size() == 2 && h.Count(kMsgDisable) == 2 && last(1).suid == kMagSuid && last(0).suid == kMagCalSuid);
    h.Packet(Response(last(0).txn));  // In any order
    h.Packet(Response(last(1).txn));
    CHECK(h.Timeout() == -1 && h.core.enabled(kHandleAccel));

    // A calibration that never answers is given up, the sensor itself is not
    h.sent.clear();
    h.core.SetEnabled(kHandleGyro, true);
    h.Tick();
    h.Packet(Response(last(1).txn));
    for (int i = 0; i < 10; ++i) h.Tick(1000);
    CHECK(h.Count(kMsgEnableContinuous) == 1 && h.Count(kMsgEnableOnChange) == 3 && h.Timeout() == -1);
    h.Packet(Indication(kGyroSuid, {SampleEvent({1, 2, 3}, true, 3)}));
    CHECK(h.others.size() == 3 && h.others[2].handle == kHandleGyro && h.others[2].status == kStatusMedium);
    CHECK(!h.core.RequestFlush(kHandleMag) && h.core.all_ready());
}

inline void TestDisconnect() {
    Harness h;
    h.Connect();
    h.Enable();
    CHECK(h.core.RequestFlush(kHandleAccel));
    h.core.OnClientDisconnect(h.now);
    CHECK(h.sent.back().msg_id == kMsgDisable && !h.core.enabled(kHandleAccel));
    h.Ack();
    h.Tick();
    CHECK(h.events.empty() && h.Timeout() == -1);
    h.core.OnClientDisconnect(h.now);
    CHECK(h.Count(kMsgDisable) == 1);  // Nothing left to stop
}

inline int Run() {
    TestRequestBytes();
    TestFmqRing(0);
    TestFmqRing(24);
    TestFmqRing(::sysconf(_SC_PAGESIZE) - 40);  // The ring crosses a page boundary
    TestFmqRing(3 * ::sysconf(_SC_PAGESIZE) + 8);
    TestFmqRejects();
    TestEventFlag();
    TestTimestamps();
    TestLookup();
    TestLookupSchedule();
    TestStream();
    TestDisable();
    TestServiceRestart();
    TestFlush();
    TestOtherStreams();
    TestDisconnect();
    std::printf("w737_sensors_selftest: PASS\n");
    return 0;
}

}  // namespace w737::sensors::selftest
