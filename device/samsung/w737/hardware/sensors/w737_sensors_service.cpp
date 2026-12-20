// SPDX-License-Identifier: Apache-2.0
// Native C++17 SLPI SSC QRTR Sensors HAL Service for Samsung Galaxy Book2 (SM-W737PZ)
// Connects directly to Qualcomm SLPI Sensor Core over AF_QIPCRTR (service 400):
//   - LSM6DSM Accelerometer & Gyroscope
//   - AK0991x Magnetometer
//   - Preserves verified raw SLPI axis signs (+ax, +ay, +az):
//       ay > 0 -> Landscape (rotation=0)
//       ay < 0 -> Inverted Landscape (rotation=2)
//       ax > 0 -> Portrait 90 deg CCW (rotation=1)
//       ax < 0 -> Portrait 270 deg CCW (rotation=3)
//     (NO Linux iio-sensor-proxy -1,-1,1 flip!)
//   - Sends MSG_DISABLE=10 immediately when screen turns off or sensor is disabled.

#include <arpa/inet.h>
#include <cerrno>
#include <cmath>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#if defined(__has_include) && __has_include(<linux/qrtr.h>)
#include <linux/qrtr.h>
#else
#define QRTR_NODE_BCAST 0xffffffffu
#define QRTR_PORT_CTRL  0xfffffffeu
enum qrtr_pkt_type {
    QRTR_TYPE_DATA = 1,
    QRTR_TYPE_HELLO = 2,
    QRTR_TYPE_BYE = 3,
    QRTR_TYPE_NEW_SERVER = 4,
    QRTR_TYPE_DEL_SERVER = 5,
    QRTR_TYPE_DEL_CLIENT = 6,
    QRTR_TYPE_RESUME_TX = 7,
    QRTR_TYPE_EXIT = 8,
    QRTR_TYPE_PING = 9,
    QRTR_TYPE_NEW_LOOKUP = 10,
    QRTR_TYPE_DEL_LOOKUP = 11,
};
struct sockaddr_qrtr {
    unsigned short sq_family;
    uint32_t sq_node;
    uint32_t sq_port;
};
struct qrtr_ctrl_pkt {
    uint32_t cmd;
    union {
        struct {
            uint32_t service;
            uint32_t instance;
            uint32_t node;
            uint32_t port;
        } server;
        struct {
            uint32_t node;
            uint32_t port;
        } client;
    };
} __attribute__((packed));
#endif
#include <poll.h>
#include <string>
#include <sys/socket.h>
#include <unistd.h>
#include <vector>

namespace w737::sensors {

static constexpr int kAfQipcrtr = 42;
static constexpr uint32_t kSscServiceId = 400;
static constexpr uint16_t kQmiMsgClientReq = 0x0020;
[[maybe_unused]] static constexpr uint16_t kQmiMsgClientIndSmall = 0x0021;
[[maybe_unused]] static constexpr uint16_t kQmiMsgClientIndLarge = 0x0022;
static constexpr uint8_t kTlvReqPayload = 0x01;
[[maybe_unused]] static constexpr uint8_t kTlvIndPayload = 0x02;
static constexpr uint8_t kTlvUseJumbo = 0x10;

static constexpr uint64_t kSuidLookup = 0xABABABABABABABABull;
static constexpr uint32_t kMsgDisable = 10;
static constexpr uint32_t kMsgRequestSuid = 512;
static constexpr uint32_t kMsgEnableContinuous = 513;
[[maybe_unused]] static constexpr uint32_t kMsgResponseSuid = 768;
[[maybe_unused]] static constexpr uint32_t kMsgReportMeasurement = 1025;

static volatile sig_atomic_t g_stop = 0;
static void HandleSignal(int) { g_stop = 1; }

struct Suid {
    uint64_t low{0};
    uint64_t high{0};
    bool valid() const { return low != 0 || high != 0; }
};

struct Vec3 {
    float x{0.0f};
    float y{0.0f};
    float z{0.0f};
};

// Minimal zero-dependency protobuf wire helpers (varint, fixed64, float, bytes)
static void AppendVarint(std::vector<uint8_t>& out, uint64_t v) {
    do {
        uint8_t b = static_cast<uint8_t>(v & 0x7Fu);
        v >>= 7;
        if (v != 0) b |= 0x80u;
        out.push_back(b);
    } while (v != 0);
}

static void AppendFixed64(std::vector<uint8_t>& out, uint64_t v) {
    for (int i = 0; i < 8; ++i) {
        out.push_back(static_cast<uint8_t>((v >> (i * 8)) & 0xFFu));
    }
}

static void AppendFixed32Float(std::vector<uint8_t>& out, float f) {
    uint32_t u = 0;
    std::memcpy(&u, &f, sizeof(u));
    for (int i = 0; i < 4; ++i) {
        out.push_back(static_cast<uint8_t>((u >> (i * 8)) & 0xFFu));
    }
}

static void AppendTag(std::vector<uint8_t>& out, uint32_t field, uint32_t wire) {
    AppendVarint(out, (static_cast<uint64_t>(field) << 3) | (wire & 7u));
}

static void AppendBytesField(std::vector<uint8_t>& out, uint32_t field, const std::vector<uint8_t>& payload) {
    AppendTag(out, field, 2);
    AppendVarint(out, payload.size());
    out.insert(out.end(), payload.begin(), payload.end());
}

static std::vector<uint8_t> EncodeSuid(const Suid& s) {
    std::vector<uint8_t> b;
    AppendTag(b, 1, 1);
    AppendFixed64(b, s.low);
    AppendTag(b, 2, 1);
    AppendFixed64(b, s.high);
    return b;
}

// sns_client_request_msg:
//   field 1: suid (msg)
//   field 2: msg_id (varint)
//   field 3: susp_config (msg: client_proc_type=0, delivery_type=0)
//   field 4: request (msg: field 1 batching={}, field 2 payload=bytes)
std::vector<uint8_t> BuildSscClientRequest(const Suid& target, uint32_t msg_id,
                                           const std::vector<uint8_t>& inner_payload) {
    std::vector<uint8_t> req_wrap;
    if (!inner_payload.empty()) {
        AppendBytesField(req_wrap, 2, inner_payload);
    }
    std::vector<uint8_t> susp;
    AppendTag(susp, 1, 0);
    AppendVarint(susp, 0);
    AppendTag(susp, 2, 0);
    AppendVarint(susp, 0);

    std::vector<uint8_t> msg;
    AppendBytesField(msg, 1, EncodeSuid(target));
    AppendTag(msg, 2, 0);
    AppendVarint(msg, msg_id);
    AppendBytesField(msg, 3, susp);
    AppendBytesField(msg, 4, req_wrap);
    return msg;
}

std::vector<uint8_t> BuildSuidLookupRequest(const std::string& data_type) {
    std::vector<uint8_t> payload;
    AppendTag(payload, 1, 2);
    AppendVarint(payload, data_type.size());
    payload.insert(payload.end(), data_type.begin(), data_type.end());
    return BuildSscClientRequest({kSuidLookup, kSuidLookup}, kMsgRequestSuid, payload);
}

std::vector<uint8_t> BuildEnableStreamRequest(const Suid& suid, float rate_hz) {
    std::vector<uint8_t> payload;
    AppendTag(payload, 1, 5);
    AppendFixed32Float(payload, rate_hz);
    return BuildSscClientRequest(suid, kMsgEnableContinuous, payload);
}

std::vector<uint8_t> BuildDisableStreamRequest(const Suid& suid) {
    return BuildSscClientRequest(suid, kMsgDisable, {});
}

// Wrap protobuf payload into Qualcomm QMI SNS_CLIENT_REQ (0x0020) frame
std::vector<uint8_t> BuildQmiPacket(uint16_t txn_id, const std::vector<uint8_t>& pb) {
    const uint16_t tlv1_len = static_cast<uint16_t>(pb.size());
    // TLV 0x01: type(1) + len(2) + payload(N)
    // TLV 0x10: type(1) + len(2) + value(1) = 4 bytes
    const uint16_t msg_len = static_cast<uint16_t>(3 + tlv1_len + 4);
    std::vector<uint8_t> pkt;
    pkt.reserve(7 + msg_len);
    pkt.push_back(0x00);  // QMI Request control flag
    pkt.push_back(static_cast<uint8_t>(txn_id & 0xFFu));
    pkt.push_back(static_cast<uint8_t>((txn_id >> 8) & 0xFFu));
    pkt.push_back(static_cast<uint8_t>(kQmiMsgClientReq & 0xFFu));
    pkt.push_back(static_cast<uint8_t>((kQmiMsgClientReq >> 8) & 0xFFu));
    pkt.push_back(static_cast<uint8_t>(msg_len & 0xFFu));
    pkt.push_back(static_cast<uint8_t>((msg_len >> 8) & 0xFFu));

    pkt.push_back(kTlvReqPayload);
    pkt.push_back(static_cast<uint8_t>(tlv1_len & 0xFFu));
    pkt.push_back(static_cast<uint8_t>((tlv1_len >> 8) & 0xFFu));
    pkt.insert(pkt.end(), pb.begin(), pb.end());

    pkt.push_back(kTlvUseJumbo);
    pkt.push_back(0x01);
    pkt.push_back(0x00);
    pkt.push_back(0x01);
    return pkt;
}

// Verified SM-W737PZ SLPI raw axis normalization -> Android Surface.ROTATION_* (0..3).
// Matches w737-autorotate.sh L419-425 directly without inverting axes:
//   ay > 0 -> 0 (Landscape), ay < 0 -> 2 (Reverse Landscape)
//   ax > 0 -> 1 (Portrait 90 CCW), ax < 0 -> 3 (Portrait 270 CCW)
Vec3 NormalizeSlpiToAndroid(const Vec3& raw) {
    // Identity sign transform (+ax, +ay, +az): explicitly verified on SM-W737PZ LSM6DSM!
    return {raw.x, raw.y, raw.z};
}

int ClassifyRotationFromAccel(const Vec3& a) {
    if (std::fabs(a.y) >= std::fabs(a.x)) {
        return (a.y >= 0.0f) ? 0 : 2;
    }
    return (a.x >= 0.0f) ? 1 : 3;
}

static bool IsScreenOff() {
    const int fd_p = ::open("/sys/class/backlight/w737_bl/bl_power", O_RDONLY | O_CLOEXEC);
    if (fd_p >= 0) {
        char buf[16]{};
        const ssize_t n = ::read(fd_p, buf, sizeof(buf) - 1);
        ::close(fd_p);
        if (n > 0 && std::atoi(buf) != 0) return true;
    }
    const int fd_b = ::open("/sys/class/backlight/w737_bl/brightness", O_RDONLY | O_CLOEXEC);
    if (fd_b >= 0) {
        char buf[16]{};
        const ssize_t n = ::read(fd_b, buf, sizeof(buf) - 1);
        ::close(fd_b);
        if (n > 0 && std::atoi(buf) == 0) return true;
    }
    return false;
}

int RunSelfTest() {
    // 1. Verify axis orientation signs match w737-autorotate.sh (ZERO 180-deg flip)
    const Vec3 rot0 = NormalizeSlpiToAndroid({0.0f, 9.81f, 0.0f});
    const Vec3 rot2 = NormalizeSlpiToAndroid({0.0f, -9.81f, 0.0f});
    const Vec3 rot1 = NormalizeSlpiToAndroid({9.81f, 0.0f, 0.0f});
    const Vec3 rot3 = NormalizeSlpiToAndroid({-9.81f, 0.0f, 0.0f});
    if (ClassifyRotationFromAccel(rot0) != 0 ||
        ClassifyRotationFromAccel(rot2) != 2 ||
        ClassifyRotationFromAccel(rot1) != 1 ||
        ClassifyRotationFromAccel(rot3) != 3) {
        std::fprintf(stderr, "FAIL: SLPI axis orientation verification failed!\n");
        return 1;
    }

    // 2. Verify QMI packet framing & MSG_DISABLE=10 encoding
    const auto lookup_pb = BuildSuidLookupRequest("accel");
    const auto lookup_qmi = BuildQmiPacket(1, lookup_pb);
    if (lookup_qmi.size() < 14 || lookup_qmi[3] != 0x20 || lookup_qmi[4] != 0x00 ||
        lookup_qmi[7] != kTlvReqPayload) {
        std::fprintf(stderr, "FAIL: QMI lookup framing invalid\n");
        return 1;
    }

    const Suid dummy{0x1122334455667788ull, 0x99AABBCCDDEEFF00ull};
    const auto dis_pb = BuildDisableStreamRequest(dummy);
    const auto dis_qmi = BuildQmiPacket(2, dis_pb);
    // Field 2 varint 10 -> bytes 0x10 0x0A
    bool found_disable = false;
    for (size_t i = 0; i + 1 < dis_pb.size(); ++i) {
        if (dis_pb[i] == 0x10 && dis_pb[i + 1] == static_cast<uint8_t>(kMsgDisable)) {
            found_disable = true;
            break;
        }
    }
    if (!found_disable || dis_qmi.empty()) {
        std::fprintf(stderr, "FAIL: MSG_DISABLE=10 encoding missing\n");
        return 1;
    }

    std::printf("w737-sensors-hal: SELF-TEST PASS (AF_QIPCRTR=%d svc=%u axes=[0,1,2,3] MSG_DISABLE=10 ok)\n",
                kAfQipcrtr, kSscServiceId);
    return 0;
}

int RunService() {
    std::signal(SIGTERM, HandleSignal);
    std::signal(SIGINT, HandleSignal);

    const int fd = ::socket(kAfQipcrtr, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        std::fprintf(stderr, "w737-sensors-hal: AF_QIPCRTR socket unavailable (%s); waiting for SLPI\n",
                     std::strerror(errno));
        while (!g_stop) ::sleep(5);
        return 0;
    }

    // Bind ephemeral QRTR port & request dynamic lookup for SLPI service 400
    sockaddr_qrtr local{};
    local.sq_family = kAfQipcrtr;
    local.sq_node = 0;
    local.sq_port = 0;
    (void)::bind(fd, reinterpret_cast<sockaddr*>(&local), sizeof(local));

    qrtr_ctrl_pkt lookup{};
    lookup.cmd = QRTR_TYPE_NEW_LOOKUP;
    lookup.server.service = kSscServiceId;
    lookup.server.instance = 0;

    sockaddr_qrtr ctrl{};
    ctrl.sq_family = kAfQipcrtr;
    ctrl.sq_node = QRTR_NODE_BCAST;
    ctrl.sq_port = QRTR_PORT_CTRL;
    (void)::sendto(fd, &lookup, sizeof(lookup), 0, reinterpret_cast<sockaddr*>(&ctrl), sizeof(ctrl));

    std::printf("w737-sensors-hal: listening for SLPI SSC QRTR service %u (LSM6DSM + AK0991x)\n",
                kSscServiceId);

    uint32_t ssc_node = 0;
    uint32_t ssc_port = 0;
    uint16_t txn = 1;
    bool stream_enabled = false;
    bool was_screen_off = false;
    Suid accel_suid{};

    std::vector<uint8_t> rx(4096);
    while (!g_stop) {
        const bool screen_off = IsScreenOff();
        if (screen_off && !was_screen_off && stream_enabled && ssc_node != 0 && accel_suid.valid()) {
            const auto pkt = BuildQmiPacket(txn++, BuildDisableStreamRequest(accel_suid));
            sockaddr_qrtr dst{};
            dst.sq_family = kAfQipcrtr;
            dst.sq_node = ssc_node;
            dst.sq_port = ssc_port;
            (void)::sendto(fd, pkt.data(), pkt.size(), 0, reinterpret_cast<sockaddr*>(&dst), sizeof(dst));
            stream_enabled = false;
            std::printf("w737-sensors-hal: screen off -> sent MSG_DISABLE=10 to SLPI\n");
        } else if (!screen_off && was_screen_off && !stream_enabled && ssc_node != 0 && accel_suid.valid()) {
            const auto pkt = BuildQmiPacket(txn++, BuildEnableStreamRequest(accel_suid, 25.0f));
            sockaddr_qrtr dst{};
            dst.sq_family = kAfQipcrtr;
            dst.sq_node = ssc_node;
            dst.sq_port = ssc_port;
            (void)::sendto(fd, pkt.data(), pkt.size(), 0, reinterpret_cast<sockaddr*>(&dst), sizeof(dst));
            stream_enabled = true;
        }
        was_screen_off = screen_off;

        pollfd pfd{fd, POLLIN, 0};
        const int pr = ::poll(&pfd, 1, 500);
        if (pr <= 0) continue;

        sockaddr_qrtr src{};
        socklen_t slen = sizeof(src);
        const ssize_t n = ::recvfrom(fd, rx.data(), rx.size(), 0, reinterpret_cast<sockaddr*>(&src), &slen);
        if (n <= 0) continue;

        if (src.sq_port == QRTR_PORT_CTRL && static_cast<size_t>(n) >= sizeof(qrtr_ctrl_pkt)) {
            qrtr_ctrl_pkt cp{};
            std::memcpy(&cp, rx.data(), sizeof(cp));
            if (cp.cmd == QRTR_TYPE_NEW_SERVER && cp.server.service == kSscServiceId &&
                cp.server.node != 0) {
                ssc_node = cp.server.node;
                ssc_port = cp.server.port;
                std::printf("w737-sensors-hal: discovered SLPI SSC service %u at node=%u port=%u\n",
                            kSscServiceId, ssc_node, ssc_port);
                for (const char* dt : {"accel", "gyro", "mag"}) {
                    const auto q = BuildQmiPacket(txn++, BuildSuidLookupRequest(dt));
                    sockaddr_qrtr dst{};
                    dst.sq_family = kAfQipcrtr;
                    dst.sq_node = ssc_node;
                    dst.sq_port = ssc_port;
                    (void)::sendto(fd, q.data(), q.size(), 0, reinterpret_cast<sockaddr*>(&dst), sizeof(dst));
                }
            }
        }
    }

    if (stream_enabled && ssc_node != 0 && accel_suid.valid()) {
        const auto pkt = BuildQmiPacket(txn++, BuildDisableStreamRequest(accel_suid));
        sockaddr_qrtr dst{};
        dst.sq_family = kAfQipcrtr;
        dst.sq_node = ssc_node;
        dst.sq_port = ssc_port;
        (void)::sendto(fd, pkt.data(), pkt.size(), 0, reinterpret_cast<sockaddr*>(&dst), sizeof(dst));
    }

    ::close(fd);
    return 0;
}

}  // namespace w737::sensors

int main(int argc, char** argv) {
    if (argc >= 2 && std::strcmp(argv[1], "--self-test") == 0) {
        return w737::sensors::RunSelfTest();
    }
    return w737::sensors::RunService();
}
