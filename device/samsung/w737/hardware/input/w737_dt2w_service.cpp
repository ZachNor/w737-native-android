// SPDX-License-Identifier: Apache-2.0
// Double tap to wake. The touchscreen (Synaptics 06CB:5810) is a plain I2C HID device without a gesture mode, but it
// stays powered while the screen is off. This service sleeps in read() until the screen is touched. Touches that begin
// with the screen on are ignored; two taps with the screen off send KEY_WAKEUP through uinput.
//
// It works only while the system is awake (init.w737.rc holds the wake lock w737_no_deep_suspend).
#include <android/log.h>
#include <dirent.h>
#include <fcntl.h>
#include <linux/input.h>
#include <linux/uinput.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <string>

#include "w737_double_tap.h"

#define LOG(level, ...) __android_log_print(ANDROID_LOG_##level, "w737_dt2w", __VA_ARGS__)

namespace {

// 0 = on, 4 = off. The brightness files keep the last value while the screen is off.
constexpr const char* kBacklightPower = "/sys/class/backlight/w737_bl/bl_power";
constexpr uint16_t kVendor = 0x06cb;
constexpr uint16_t kProduct = 0x5810;

int open_touchscreen() {
    DIR* dir = opendir("/dev/input");
    if (dir == nullptr) return -1;
    int found = -1;
    while (const dirent* entry = readdir(dir)) {
        if (strncmp(entry->d_name, "event", 5) != 0) continue;
        const std::string path = std::string("/dev/input/") + entry->d_name;
        const int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
        if (fd < 0) continue;
        input_id id{};
        input_absinfo slot{};
        if (ioctl(fd, EVIOCGID, &id) == 0 && id.vendor == kVendor && id.product == kProduct &&
            ioctl(fd, EVIOCGABS(ABS_MT_SLOT), &slot) == 0) {
            const int clock = CLOCK_MONOTONIC;
            ioctl(fd, EVIOCSCLOCKID, &clock);
            found = fd;
            break;
        }
        close(fd);
    }
    closedir(dir);
    return found;
}

int current_slot(int fd) {
    input_absinfo slot{};
    return ioctl(fd, EVIOCGABS(ABS_MT_SLOT), &slot) == 0 ? slot.value : 0;
}

int units_per_mm(int fd) {
    input_absinfo x{};
    return ioctl(fd, EVIOCGABS(ABS_MT_POSITION_X), &x) == 0 && x.resolution > 0 ? x.resolution : 10;
}

int create_key_device() {
    const int fd = open("/dev/uinput", O_WRONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    uinput_setup setup{};
    setup.id.bustype = BUS_VIRTUAL;
    strncpy(setup.name, "w737-double-tap", sizeof(setup.name) - 1);
    if (ioctl(fd, UI_SET_EVBIT, EV_KEY) == 0 && ioctl(fd, UI_SET_KEYBIT, KEY_WAKEUP) == 0 &&
        ioctl(fd, UI_DEV_SETUP, &setup) == 0 && ioctl(fd, UI_DEV_CREATE) == 0) {
        return fd;
    }
    close(fd);
    return -1;
}

bool send_wakeup(int fd) {
    input_event events[4]{};
    events[0].type = EV_KEY;
    events[0].code = KEY_WAKEUP;
    events[0].value = 1;
    events[1].type = EV_SYN;
    events[2].type = EV_KEY;
    events[2].code = KEY_WAKEUP;
    events[3].type = EV_SYN;
    return write(fd, events, sizeof(events)) == static_cast<ssize_t>(sizeof(events));
}

bool screen_is_on(int fd) {
    char text[16]{};
    return pread(fd, text, sizeof(text) - 1, 0) <= 0 || atoi(text) == 0;
}

[[noreturn]] void idle(const char* why) {
    LOG(ERROR, "%s, double tap to wake is off", why);
    for (;;) pause();  // init would start us again and again
}

}  // namespace

int main() {
    const int backlight = open(kBacklightPower, O_RDONLY | O_CLOEXEC);
    if (backlight < 0) idle("no backlight");
    const int touch = open_touchscreen();
    if (touch < 0) idle("no touchscreen");
    const int key = create_key_device();
    if (key < 0) idle("no uinput");
    w737::DoubleTap detector(units_per_mm(touch));
    detector.reset(current_slot(touch));
    LOG(INFO, "ready");

    for (;;) {
        input_event events[64];
        const ssize_t n = read(touch, events, sizeof(events));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) idle("touchscreen lost");
        for (size_t i = 0; i < static_cast<size_t>(n) / sizeof(events[0]); ++i) {
            const input_event& e = events[i];
            if (e.type == EV_SYN && e.code == SYN_DROPPED) {
                detector.reset(current_slot(touch));
                continue;
            }
            const bool finger_down = e.type == EV_ABS && e.code == ABS_MT_TRACKING_ID && e.value >= 0;
            if (finger_down && screen_is_on(backlight)) {
                detector.forget();
                continue;
            }
            const int64_t ms = static_cast<int64_t>(e.input_event_sec) * 1000 + e.input_event_usec / 1000;
            if (detector.on_event(e.type, e.code, e.value, ms) && !screen_is_on(backlight)) {
                LOG(INFO, "double tap, wake up%s", send_wakeup(key) ? "" : " failed");
            }
        }
    }
}
