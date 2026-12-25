// SPDX-License-Identifier: Apache-2.0
// SLPI SSC probe for Samsung Galaxy Book2 (SM-W737PZ), the first stage of the native Sensors HAL.
// Connects to the Qualcomm sensor core over AF_QIPCRTR (service 400: LSM6DSM + AK0991x), logs the
// SUIDs and a few raw accelerometer samples, closes the stream and exits. ISensors is NOT
// registered yet. Results: logcat -s w737_sensors
// Run it again with: setprop debug.w737.sensors_probe 1

#include <cerrno>
#include <csignal>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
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
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#ifdef __ANDROID__
#include <android/log.h>
#endif

#include "w737_ssc_probe.h"

namespace w737::sensors {

static constexpr int kAfQipcrtr = 42;
static constexpr uint32_t kSscServiceId = 400;
static constexpr int64_t kServiceTimeoutMs = 120000;

static volatile sig_atomic_t g_stop = 0;
static void HandleSignal(int) { g_stop = 1; }

__attribute__((format(printf, 1, 2))) static void Log(const char* fmt, ...) {
    char buf[320];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
#ifdef __ANDROID__
    __android_log_write(ANDROID_LOG_INFO, "w737_sensors", buf);
#endif
    std::fprintf(stderr, "w737-sensors: %s\n", buf);
}

static int64_t NowMs() {
    timespec ts{};
    ::clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<int64_t>(ts.tv_sec) * 1000 + ts.tv_nsec / 1000000;
}

static int RunProbe() {
    struct sigaction sa {};
    sa.sa_handler = HandleSignal;
    ::sigaction(SIGTERM, &sa, nullptr);
    ::sigaction(SIGINT, &sa, nullptr);

    const int fd = ::socket(kAfQipcrtr, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        Log("AF_QIPCRTR socket failed: %s", std::strerror(errno));
        return 1;
    }

    // The name server listens on the control port of our own node
    sockaddr_qrtr ctrl{};
    socklen_t ctrl_len = sizeof(ctrl);
    qrtr_ctrl_pkt lookup{};
    lookup.cmd = QRTR_TYPE_NEW_LOOKUP;
    lookup.server.service = kSscServiceId;
    bool ok = ::getsockname(fd, reinterpret_cast<sockaddr*>(&ctrl), &ctrl_len) == 0;
    ctrl.sq_port = QRTR_PORT_CTRL;
    ok = ok && ::sendto(fd, &lookup, sizeof(lookup), 0, reinterpret_cast<sockaddr*>(&ctrl), sizeof(ctrl)) ==
                       static_cast<ssize_t>(sizeof(lookup));
    if (!ok) {
        Log("QRTR lookup failed: %s", std::strerror(errno));
        ::close(fd);
        return 1;
    }
    Log("probe started, waiting for SSC service %u", kSscServiceId);

    sockaddr_qrtr ssc{};
    ssc.sq_family = kAfQipcrtr;
    bool found = false;
    SscProbe probe(
            [&](const std::vector<uint8_t>& pkt) {
                return ::sendto(fd, pkt.data(), pkt.size(), 0, reinterpret_cast<sockaddr*>(&ssc), sizeof(ssc)) ==
                       static_cast<ssize_t>(pkt.size());
            },
            [](const std::string& line) { Log("%s", line.c_str()); });

    std::vector<uint8_t> rx(65536);
    const int64_t started = NowMs();
    while (!probe.done()) {
        if (g_stop) {
            probe.Abort(NowMs());
            break;
        }
        if (!found && NowMs() - started >= kServiceTimeoutMs) {
            Log("FAIL: SSC service %u did not appear", kSscServiceId);
            break;
        }
        if (found) probe.Tick(NowMs());

        pollfd pfd{fd, POLLIN, 0};
        if (::poll(&pfd, 1, 100) <= 0) continue;
        sockaddr_qrtr src{};
        socklen_t slen = sizeof(src);
        const ssize_t n = ::recvfrom(fd, rx.data(), rx.size(), 0, reinterpret_cast<sockaddr*>(&src), &slen);
        if (n <= 0) continue;

        if (src.sq_port != QRTR_PORT_CTRL) {
            if (found && src.sq_node == ssc.sq_node && src.sq_port == ssc.sq_port) {
                probe.OnPacket(rx.data(), static_cast<size_t>(n), NowMs());
            }
            continue;
        }
        qrtr_ctrl_pkt cp{};
        if (static_cast<size_t>(n) < sizeof(cp)) continue;
        std::memcpy(&cp, rx.data(), sizeof(cp));
        if (cp.server.service != kSscServiceId || cp.server.node == 0) continue;
        if (cp.cmd == QRTR_TYPE_NEW_SERVER && !found) {
            found = true;
            ssc.sq_node = cp.server.node;
            ssc.sq_port = cp.server.port;
            Log("SSC service %u at node %u port %u", kSscServiceId, static_cast<unsigned>(ssc.sq_node),
                static_cast<unsigned>(ssc.sq_port));
            probe.Start(NowMs());
        } else if (cp.cmd == QRTR_TYPE_DEL_SERVER && found && cp.server.node == ssc.sq_node &&
                   cp.server.port == ssc.sq_port) {
            Log("SSC service went away");
            probe.Abort(NowMs());
        }
    }
    ::close(fd);
    return probe.passed() ? 0 : 1;
}

}  // namespace w737::sensors

int main() { return w737::sensors::RunProbe(); }
