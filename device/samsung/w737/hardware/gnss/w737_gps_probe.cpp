// SPDX-License-Identifier: Apache-2.0
// GPS test for outdoors: does the modem find satellites? Started and stopped by the app "GPS test" through
// vendor.w737.gps_test, ends by itself after 10 minutes, needs no network. The state for the app goes into
// vendor.w737.gps_status, everything else into /data/vendor/w737-gps/<time>.txt. That file holds the POSITION: never into
// git, only read over adb.
//
// The modem comes with its location engine locked (type 4, all sessions). The lock is taken off for the test and put back
// at the end. The old value goes into a file before that, so that "w737-gps-probe relock" can put it back when this program
// died or the tablet was switched off in the middle (etc/init/w737-gps.rc). Nothing else in the modem is changed.
#include <android/log.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/system_properties.h>
#include <unistd.h>

#include <cstdarg>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <string>

#include "../common/w737_qrtr.h"
#include "w737_gps_format.h"

namespace {

constexpr uint32_t kService = 16;
constexpr int kSeconds = 600;
constexpr uint32_t kLockNone = 1;
constexpr const char* kOldLock = "/data/vendor/w737-gps/engine-lock";

std::FILE* file;
volatile std::sig_atomic_t ended = 0;

void note(const char* format, ...) __attribute__((format(printf, 1, 2)));
void note(const char* format, ...) {
    if (file == nullptr) return;
    va_list args;
    va_start(args, format);
    std::vfprintf(file, format, args);
    va_end(args);
    std::fputc('\n', file);
}

void status(const std::string& text) {
    __system_property_set("vendor.w737.gps_status", text.substr(0, PROP_VALUE_MAX - 1).c_str());
}

int64_t now_ms() {
    timespec t{};
    clock_gettime(CLOCK_BOOTTIME, &t);
    return static_cast<int64_t>(t.tv_sec) * 1000 + t.tv_nsec / 1000000;
}

bool wanted() {
    char value[PROP_VALUE_MAX]{};
    __system_property_get("vendor.w737.gps_test", value);
    return std::strcmp(value, "1") == 0;
}

class Modem {
public:
    ~Modem() {
        if (fd_ >= 0) ::close(fd_);
    }
    bool open() {
        fd_ = ::socket(AF_QIPCRTR, SOCK_DGRAM | SOCK_CLOEXEC, 0);
        sockaddr_qrtr me{};
        socklen_t size = sizeof(me);
        if (fd_ < 0 || ::getsockname(fd_, reinterpret_cast<sockaddr*>(&me), &size) < 0) return false;
        qrtr_ctrl_pkt look{};
        look.cmd = QRTR_TYPE_NEW_LOOKUP;
        look.server.service = kService;
        me.sq_port = QRTR_PORT_CTRL;
        if (::sendto(fd_, &look, sizeof(look), 0, reinterpret_cast<sockaddr*>(&me), sizeof(me)) < 0) return false;
        const int64_t end = now_ms() + 3000;
        while (now_ms() < end) {
            pollfd p{fd_, POLLIN, 0};
            if (::poll(&p, 1, 500) <= 0) continue;
            qrtr_ctrl_pkt packet{};
            if (::recv(fd_, &packet, sizeof(packet), 0) < static_cast<ssize_t>(sizeof(packet))) continue;
            if (packet.cmd == QRTR_TYPE_NEW_SERVER && packet.server.service == kService) {
                server_.sq_family = AF_QIPCRTR;
                server_.sq_node = packet.server.node;
                server_.sq_port = packet.server.port;
                return true;
            }
        }
        return false;
    }
    w737::QmiMessage message(uint16_t id) { return w737::QmiMessage(++transaction_, id); }
    void send(const w737::QmiMessage& m) {
        const auto& b = m.bytes();
        if (::sendto(fd_, b.data(), b.size(), 0, reinterpret_cast<sockaddr*>(&server_), sizeof(server_)) < 0) note("# send failed");
    }
    bool receive(w737::QmiReply* reply, int timeout_ms) {
        pollfd p{fd_, POLLIN, 0};
        if (::poll(&p, 1, timeout_ms) <= 0) return false;
        uint8_t data[8192];
        sockaddr_qrtr from{};
        socklen_t size = sizeof(from);
        const ssize_t n = ::recvfrom(fd_, data, sizeof(data), 0, reinterpret_cast<sockaddr*>(&from), &size);
        return n > 0 && from.sq_node == server_.sq_node && from.sq_port == server_.sq_port &&
               reply->parse(data, static_cast<size_t>(n));
    }

private:
    int fd_{-1};
    sockaddr_qrtr server_{};
    uint16_t transaction_{0};
};

uint32_t read_lock(Modem& modem) {
    modem.send(modem.message(0x3B));
    const int64_t end = now_ms() + 2000;
    w737::QmiReply r;
    uint32_t lock = 0;
    while (now_ms() < end) {
        if (modem.receive(&r, 200) && r.type == 4 && r.message == 0x3B && r.get(0x10, &lock)) return lock;
    }
    return 0;
}

// The modem does one request of this kind after the other: until the indication has come it refuses the next one, also a
// question for the lock.
bool set_lock(Modem& modem, uint32_t lock) {
    modem.send(modem.message(0x3A).tlv(0x01, lock));
    const int64_t end = now_ms() + 3000;
    w737::QmiReply r;
    uint32_t result = 0;
    while (now_ms() < end) {
        if (modem.receive(&r, 200) && r.type == 4 && r.message == 0x3A && r.get(0x01, &result)) return result == 0;
    }
    return false;
}

bool keep_lock(uint32_t lock) {
    std::FILE* const f = std::fopen(kOldLock, "we");
    if (f == nullptr) return false;
    const bool ok = std::fprintf(f, "%u\n", lock) > 0 && std::fflush(f) == 0 && ::fsync(::fileno(f)) == 0;
    return std::fclose(f) == 0 && ok;
}

// Puts the lock back that keep_lock() has written down. True: done, or there was nothing to do.
bool restore_lock(Modem& modem) {
    std::FILE* const f = std::fopen(kOldLock, "re");
    if (f == nullptr) return true;
    unsigned lock = 0;
    const bool readable = std::fscanf(f, "%u", &lock) == 1 && lock > kLockNone && lock <= 4;
    std::fclose(f);
    if (!readable) lock = 4;  // cut off while it was written: all sessions, as the modem came
    for (int i = 0; i < 3; ++i) {
        if (set_lock(modem, lock) && read_lock(modem) == lock) {
            ::unlink(kOldLock);
            note("# engine lock is %u again", lock);
            __android_log_print(ANDROID_LOG_INFO, "w737_gps", "engine lock is %u again", lock);
            return true;
        }
    }
    note("# engine lock NOT restored");
    __android_log_print(ANDROID_LOG_ERROR, "w737_gps", "engine lock not restored to %u", lock);
    return false;
}

int relock() {
    if (::access(kOldLock, F_OK) != 0) return 0;
    for (int i = 0; i < 20; ++i) {  // after a start of the tablet the modem needs a while
        Modem modem;
        if (modem.open() && restore_lock(modem)) return 0;
        ::sleep(3);
    }
    return 1;
}

void dump(const w737::QmiReply& r) {
    std::string text;
    char piece[8];
    for (const auto& t : r.tlvs) {
        std::snprintf(piece, sizeof(piece), " %02x=", t.first);
        text += piece;
        for (const uint8_t b : t.second) {
            std::snprintf(piece, sizeof(piece), "%02x", b);
            text += piece;
        }
    }
    note("# %s %04x%s", r.type == 2 ? "response" : "indication", r.message, text.c_str());
}

}  // namespace

int main(int argc, char** argv) {
    if (argc == 2 && std::strcmp(argv[1], "relock") == 0) return relock();
    std::signal(SIGTERM, [](int) { ended = 1; });
    status("start|0");
    ::umask(022);
    ::mkdir("/data/vendor/w737-gps", 0755);
    char name[64];
    const time_t start_time = std::time(nullptr);
    tm local{};
    localtime_r(&start_time, &local);
    std::strftime(name, sizeof(name), "/data/vendor/w737-gps/%Y%m%d-%H%M%S.txt", &local);
    file = std::fopen(name, "we");
    if (file == nullptr) {
        status("error|cannot write the file");
        return 1;
    }
    Modem modem;
    if (!modem.open()) {
        note("# no location service");
        status("error|the modem offers no location service");
        return 1;
    }
    const uint32_t lock = read_lock(modem);
    note("# engine lock was %u", lock);
    if (lock == 0 || (lock > kLockNone && !keep_lock(lock))) {
        note("# cannot read or keep the lock, not touching it");
        status("error|cannot read the lock of the modem");
        return 1;
    }
    if (lock > kLockNone && !set_lock(modem, kLockNone)) {
        note("# the modem keeps its lock");
        restore_lock(modem);
        status("error|the modem keeps its lock");
        return 1;
    }
    // position, satellites, NMEA, engine state, session state
    modem.send(modem.message(0x21).tlv(0x01, uint64_t{0x1 | 0x2 | 0x4 | 0x80 | 0x100}));
    if (start_time > 1700000000) {
        modem.send(modem.message(0x38).tlv(0x01, static_cast<uint64_t>(start_time) * 1000).tlv(0x02, uint32_t{2000}));
    }
    // session 1: again and again, with intermediate reports, once a second
    modem.send(modem.message(0x22).tlv(0x01, uint8_t{1}).tlv(0x10, uint32_t{1}).tlv(0x12, uint32_t{1}).tlv(0x13, uint32_t{1000}));

    const int64_t begin = now_ms();
    int64_t shown = 0;
    int first_fix = -1, most_heard = 0;
    float accuracy = 0;
    uint32_t session = 99;
    w737::NmeaSummary sky;
    while (!ended && wanted() && now_ms() - begin < kSeconds * 1000) {
        w737::QmiReply r;
        if (modem.receive(&r, 500)) {
            if (r.type == 4 && r.message == 0x26 && r.tlvs.count(1) != 0) {
                const std::string line(r.tlvs[1].begin(), r.tlvs[1].end());
                sky.line(line);
                std::fputs(line.c_str(), file);
                if (line.empty() || line.back() != '\n') std::fputc('\n', file);
            } else {
                dump(r);
                if (r.type == 4 && r.message == 0x24) {
                    r.get(0x01, &session);
                    if (r.get(0x12, &accuracy) && session == 0 && first_fix < 0) {
                        first_fix = static_cast<int>((now_ms() - begin) / 1000);
                    }
                }
            }
        }
        if (now_ms() - shown < 1000) continue;
        shown = now_ms();
        most_heard = sky.heard() > most_heard ? sky.heard() : most_heard;
        const int seconds = static_cast<int>((shown - begin) / 1000);
        char text[PROP_VALUE_MAX];
        std::snprintf(text, sizeof(text), "run|%d|%d|%d|%d|%d|%d|%.0f|%u", seconds, sky.seen(), sky.heard(), sky.used(), sky.best(),
                      first_fix, static_cast<double>(accuracy), session);
        status(text);
        if (seconds % 10 == 0) std::fflush(file);
    }
    modem.send(modem.message(0x23).tlv(0x01, uint8_t{1}));
    restore_lock(modem);
    char text[PROP_VALUE_MAX];
    std::snprintf(text, sizeof(text), "done|%d|%d|%d|%.0f", static_cast<int>((now_ms() - begin) / 1000), most_heard, first_fix,
                  static_cast<double>(accuracy));
    note("# %s", text);
    std::fclose(file);
    status(text);
    __system_property_set("vendor.w737.gps_test", "0");
    return 0;
}
