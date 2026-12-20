// SPDX-License-Identifier: Apache-2.0
// Native C++17 Light HAL Service for Samsung Galaxy Book2 (SM-W737PZ)
// Directly drives /sys/class/backlight/w737_bl/{brightness,max_brightness,bl_power}
// replacing v1 libw737_light_fix.so LD_PRELOAD Parcel hook.

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <string>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

namespace w737::light {

static constexpr const char* kBacklightDir = "/sys/class/backlight/w737_bl";
static constexpr const char* kControlSock = "/dev/socket/w737_light_hal";
static constexpr int kDefaultMaxBrightness = 400;

static volatile sig_atomic_t g_stop = 0;

static void HandleSignal(int) { g_stop = 1; }

// Exact verified perceptual/linear mapping from v1 libw737_light_fix.so:
// ARGB color 0xAARRGGBB -> luminance 0..255 -> raw 0..max_brightness (400).
// Level 0 turns backlight off (raw=0, bl_power=4); level 1..255 maps to 1..max_b.
int ArgbToRawBrightness(uint32_t argb, int max_brightness) {
    const int r = static_cast<int>((argb >> 16) & 0xFFu);
    const int g = static_cast<int>((argb >> 8) & 0xFFu);
    const int b = static_cast<int>(argb & 0xFFu);
    const int lvl = (77 * r + 150 * g + 29 * b) >> 8;
    if (lvl <= 0 || max_brightness <= 0) {
        return 0;
    }
    const int raw = 1 + (lvl * (max_brightness - 1) + 127) / 255;
    return std::clamp(raw, 1, max_brightness);
}

int ReadIntFile(const std::string& path, int fallback) {
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return fallback;
    char buf[64]{};
    const ssize_t n = ::read(fd, buf, sizeof(buf) - 1);
    ::close(fd);
    if (n <= 0) return fallback;
    char* end = nullptr;
    const long v = std::strtol(buf, &end, 10);
    if (end == buf) return fallback;
    return static_cast<int>(v);
}

bool WriteIntFile(const std::string& path, int value) {
    const int fd = ::open(path.c_str(), O_WRONLY | O_CLOEXEC);
    if (fd < 0) return false;
    char buf[32];
    const int len = std::snprintf(buf, sizeof(buf), "%d\n", value);
    const ssize_t n = ::pwrite(fd, buf, static_cast<size_t>(len), 0);
    ::close(fd);
    return n == len;
}

class W737BacklightController {
  public:
    explicit W737BacklightController(std::string dir = kBacklightDir)
        : dir_(std::move(dir)) {
        max_brightness_ = ReadIntFile(dir_ + "/max_brightness", kDefaultMaxBrightness);
        if (max_brightness_ <= 0) max_brightness_ = kDefaultMaxBrightness;
    }

    int max_brightness() const { return max_brightness_; }

    bool SetArgb(uint32_t argb) {
        const int raw = ArgbToRawBrightness(argb, max_brightness_);
        if (raw == 0) {
            const bool ok1 = WriteIntFile(dir_ + "/brightness", 0);
            const bool ok2 = WriteIntFile(dir_ + "/bl_power", 4);
            return ok1 || ok2;
        }
        WriteIntFile(dir_ + "/bl_power", 0);
        return WriteIntFile(dir_ + "/brightness", raw);
    }

    int GetCurrentRaw() const {
        return ReadIntFile(dir_ + "/brightness", -1);
    }

  private:
    std::string dir_;
    int max_brightness_{kDefaultMaxBrightness};
};

int RunSelfTest() {
    if (ArgbToRawBrightness(0xFF000000u, 400) != 0) {
        std::fprintf(stderr, "FAIL: black did not map to 0\n");
        return 1;
    }
    if (ArgbToRawBrightness(0xFFFFFFFFu, 400) != 400) {
        std::fprintf(stderr, "FAIL: white did not map to 400\n");
        return 1;
    }
    const int mid = ArgbToRawBrightness(0xFF808080u, 400);
    if (mid < 195 || mid > 205) {
        std::fprintf(stderr, "FAIL: mid-gray mapped to unexpected %d\n", mid);
        return 1;
    }
    if (ArgbToRawBrightness(0xFF010101u, 400) < 1) {
        std::fprintf(stderr, "FAIL: min non-zero dimmed to 0\n");
        return 1;
    }
    std::printf("w737-light-hal: SELF-TEST PASS (0->0, 1->%d, 128->%d, 255->400)\n",
                ArgbToRawBrightness(0xFF010101u, 400), mid);
    return 0;
}

int RunService() {
    std::signal(SIGTERM, HandleSignal);
    std::signal(SIGINT, HandleSignal);

    W737BacklightController ctrl;
    std::printf("w737-light-hal: initialized (%s, max_brightness=%d)\n",
                kBacklightDir, ctrl.max_brightness());

    int srv = -1;
    if (const char* env_fd = std::getenv("ANDROID_SOCKET_w737_light_hal")) {
        char* end = nullptr;
        const long parsed = std::strtol(env_fd, &end, 10);
        if (end != env_fd && *end == '\0' && parsed >= 0) {
            srv = static_cast<int>(parsed);
        }
    }
    const bool owns_socket = (srv < 0);
    if (owns_socket) {
        ::unlink(kControlSock);
        srv = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (srv < 0) {
            std::fprintf(stderr, "w737-light-hal: socket failed: %s\n", std::strerror(errno));
            return 1;
        }

        sockaddr_un addr{};
        addr.sun_family = AF_UNIX;
        std::strncpy(addr.sun_path, kControlSock, sizeof(addr.sun_path) - 1);
        if (::bind(srv, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
            std::fprintf(stderr, "w737-light-hal: bind %s failed: %s\n", kControlSock, std::strerror(errno));
            ::close(srv);
            return 1;
        }
        ::chmod(kControlSock, 0660);
    }
    if (::listen(srv, 8) < 0) {
        std::fprintf(stderr, "w737-light-hal: listen failed: %s\n", std::strerror(errno));
        ::close(srv);
        return 1;
    }

    while (!g_stop) {
        const int cli = ::accept(srv, nullptr, nullptr);
        if (cli < 0) {
            if (errno == EINTR) continue;
            break;
        }
        char buf[64]{};
        const ssize_t n = ::read(cli, buf, sizeof(buf) - 1);
        if (n > 0) {
            uint32_t argb = 0;
            if (std::sscanf(buf, "SET %x", &argb) == 1) {
                const bool ok = ctrl.SetArgb(argb);
                const char* resp = ok ? "OK\n" : "ERR\n";
                if (::write(cli, resp, std::strlen(resp)) < 0) {
                    // Best-effort client reply
                }
            } else if (std::strncmp(buf, "GET", 3) == 0) {
                char out[64];
                const int len = std::snprintf(out, sizeof(out), "%d/%d\n",
                                              ctrl.GetCurrentRaw(), ctrl.max_brightness());
                if (len > 0 && ::write(cli, out, static_cast<size_t>(len)) < 0) {
                    // Best-effort client reply
                }
            }
        }
        ::close(cli);
    }

    ::close(srv);
    if (owns_socket) {
        ::unlink(kControlSock);
    }
    return 0;
}

}  // namespace w737::light

int main(int argc, char** argv) {
    if (argc >= 2 && std::strcmp(argv[1], "--self-test") == 0) {
        return w737::light::RunSelfTest();
    }
    if (argc >= 3 && std::strcmp(argv[1], "--set-argb") == 0) {
        const uint32_t argb = static_cast<uint32_t>(std::strtoul(argv[2], nullptr, 16));
        w737::light::W737BacklightController ctrl;
        return ctrl.SetArgb(argb) ? 0 : 1;
    }
    return w737::light::RunService();
}
