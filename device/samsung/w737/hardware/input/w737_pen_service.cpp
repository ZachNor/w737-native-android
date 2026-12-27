// SPDX-License-Identifier: Apache-2.0
// The side button of the S Pen as an eraser. Runs only while persist.vendor.w737.pen_eraser is 1: takes the digitizer
// (Wacom W9013, 2D1F:005D) for itself and passes its events on through uinput, turned over while the button is held, so
// Android reports TOOL_TYPE_ERASER. When this process ends the kernel gives the digitizer back to Android by itself.
//
// Not with the key table of the driver (EVIOCSKEYCODE): hid-input releases BTN_TOOL_RUBBER again in every report in which
// the pen does not say Invert, so the tool flickered.
#include <android/log.h>
#include <dirent.h>
#include <fcntl.h>
#include <linux/input.h>
#include <linux/uinput.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <string>
#include <vector>

#include "w737_pen_eraser.h"

#define LOG(level, ...) __android_log_print(ANDROID_LOG_##level, "w737_pen", __VA_ARGS__)

namespace {

constexpr uint16_t kVendor = 0x2d1f, kProduct = 0x005d;
constexpr int kAxes[] = {ABS_X, ABS_Y, ABS_PRESSURE, ABS_DISTANCE, ABS_TILT_X, ABS_TILT_Y};

int open_pen() {
    DIR* const dir = opendir("/dev/input");
    if (dir == nullptr) return -1;
    int found = -1;
    while (const dirent* entry = readdir(dir)) {
        if (std::strncmp(entry->d_name, "event", 5) != 0) continue;
        const int fd = open((std::string("/dev/input/") + entry->d_name).c_str(), O_RDONLY | O_CLOEXEC);
        if (fd < 0) continue;
        input_id id{};
        char name[80]{};
        // The digitizer has two nodes, only the one called "... Stylus" sends something
        if (ioctl(fd, EVIOCGID, &id) == 0 && id.vendor == kVendor && id.product == kProduct && id.bustype == BUS_I2C &&
            ioctl(fd, EVIOCGNAME(sizeof(name) - 1), name) > 0 && std::strstr(name, "Stylus") != nullptr) {
            found = fd;
            break;
        }
        close(fd);
    }
    closedir(dir);
    return found;
}

// The same ID as the digitizer, so that Android uses the same .idc file
int create_pen(int pen) {
    const int fd = open("/dev/uinput", O_WRONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    uinput_setup setup{};
    setup.id.bustype = BUS_VIRTUAL;
    setup.id.vendor = kVendor;
    setup.id.product = kProduct;
    std::strncpy(setup.name, "w737 S Pen", sizeof(setup.name) - 1);
    bool ok = ioctl(fd, UI_SET_EVBIT, EV_KEY) == 0 && ioctl(fd, UI_SET_EVBIT, EV_ABS) == 0 &&
              ioctl(fd, UI_SET_PROPBIT, INPUT_PROP_DIRECT) == 0;
    for (const int key : {BTN_TOOL_PEN, BTN_TOOL_RUBBER, BTN_TOUCH}) ok = ok && ioctl(fd, UI_SET_KEYBIT, key) == 0;
    for (const int axis : kAxes) {
        uinput_abs_setup abs{};
        abs.code = static_cast<uint16_t>(axis);
        ok = ok && ioctl(pen, EVIOCGABS(axis), &abs.absinfo) == 0 && ioctl(fd, UI_ABS_SETUP, &abs) == 0;
    }
    if (ok && ioctl(fd, UI_DEV_SETUP, &setup) == 0 && ioctl(fd, UI_DEV_CREATE) == 0) return fd;
    close(fd);
    return -1;
}

bool is_down(const unsigned char* keys, int code) { return (keys[code / 8] >> (code % 8) & 1) != 0; }

void resync(int pen, w737::PenEraser* eraser, std::vector<w737::PenEraser::Event>* events) {
    unsigned char keys[KEY_MAX / 8 + 1]{};
    if (ioctl(pen, EVIOCGKEY(sizeof(keys)), keys) < 0) return;
    std::vector<w737::PenEraser::Event> axes;
    for (const int axis : kAxes) {
        input_absinfo info{};
        if (ioctl(pen, EVIOCGABS(axis), &info) == 0) axes.push_back({EV_ABS, static_cast<uint16_t>(axis), info.value});
    }
    eraser->resync(is_down(keys, BTN_TOOL_PEN), is_down(keys, BTN_TOUCH), is_down(keys, BTN_STYLUS), axes, events);
}

}  // namespace

int main() {
    const int pen = open_pen();
    if (pen < 0) {
        LOG(ERROR, "no digitizer, the side button stays as it is");
        for (;;) pause();  // init would start us again and again
    }
    const int out = create_pen(pen);
    if (out < 0 || ioctl(pen, EVIOCGRAB, 1) < 0) {
        LOG(ERROR, "cannot take over the pen: %s", std::strerror(errno));
        for (;;) pause();
    }
    LOG(INFO, "ready, the side button erases");

    w737::PenEraser eraser;
    std::vector<w737::PenEraser::Event> events;
    std::vector<input_event> raw;
    for (;;) {
        input_event in[64];
        const ssize_t n = read(pen, in, sizeof(in));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            LOG(ERROR, "digitizer lost");
            return 1;
        }
        events.clear();
        for (size_t i = 0; i < static_cast<size_t>(n) / sizeof(in[0]); ++i) {
            eraser.on_event({in[i].type, in[i].code, in[i].value}, &events);
        }
        if (eraser.lost()) resync(pen, &eraser, &events);
        if (events.empty()) continue;
        raw.assign(events.size(), input_event{});
        for (size_t i = 0; i < events.size(); ++i) {
            raw[i].type = events[i].type;
            raw[i].code = events[i].code;
            raw[i].value = events[i].value;
        }
        if (write(out, raw.data(), raw.size() * sizeof(raw[0])) < 0) {
            LOG(ERROR, "uinput: %s", std::strerror(errno));
            return 1;
        }
    }
}
