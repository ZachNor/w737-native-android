// SPDX-License-Identifier: Apache-2.0
// Host test of w737_double_tap.h
#include "w737_double_tap.h"

#include <cstdio>
#include <cstdlib>

namespace {

void check(bool ok, const char* what) {
    if (ok) return;
    std::fprintf(stderr, "w737_double_tap_test: FAIL: %s\n", what);
    std::exit(1);
}

// 10 units per mm, as the touchscreen of the W737 reports
struct Screen {
    w737::DoubleTap detector{10};
    int64_t now = 1000;
    int id = 0;

    bool event(uint16_t type, uint16_t code, int value) { return detector.on_event(type, code, value, now); }
    bool sync() { return event(EV_SYN, SYN_REPORT, 0); }
    bool down(int slot, int x, int y) {
        event(EV_ABS, ABS_MT_SLOT, slot);
        event(EV_ABS, ABS_MT_TRACKING_ID, id++);
        event(EV_ABS, ABS_MT_POSITION_X, x);
        event(EV_ABS, ABS_MT_POSITION_Y, y);
        return sync();
    }
    bool move(int slot, int x, int y) {
        event(EV_ABS, ABS_MT_SLOT, slot);
        event(EV_ABS, ABS_MT_POSITION_X, x);
        event(EV_ABS, ABS_MT_POSITION_Y, y);
        return sync();
    }
    bool up(int slot) {
        event(EV_ABS, ABS_MT_SLOT, slot);
        event(EV_ABS, ABS_MT_TRACKING_ID, -1);
        return sync();
    }
    bool tap(int x, int y, int ms = 60) {
        const bool early = down(0, x, y);
        now += ms;
        const bool late = up(0);
        check(!early, "never before the finger is up");
        return late;
    }
};

}  // namespace

int main() {
    {
        Screen s;
        check(!s.tap(1000, 800), "one tap");
        s.now += 150;
        check(s.tap(1040, 830), "two taps");
        s.now += 150;
        check(!s.tap(1040, 830), "a third tap starts again");
        s.now += 150;
        check(s.tap(1040, 830), "four taps are two double taps");
    }
    {
        Screen s;
        s.tap(1000, 800);
        s.now += 401;
        check(!s.tap(1000, 800), "too late");
        s.now += 150;
        check(s.tap(1000, 800), "but the late tap is a first one");
    }
    {
        Screen s;
        s.tap(1000, 800);
        s.now += 10;
        check(!s.tap(1000, 800), "bouncing contact");
    }
    {
        Screen s;
        s.tap(1000, 800);
        s.now += 150;
        check(!s.tap(1000, 1000), "too far apart");
    }
    {
        Screen s;
        s.tap(1000, 800, 300);
        s.now += 150;
        check(!s.tap(1000, 800), "the first was held too long");
        s.now += 150;
        check(!s.tap(1000, 800, 300), "the second was held too long");
    }
    {
        Screen s;
        s.tap(1000, 800);
        s.now += 150;
        s.down(0, 1000, 800);
        s.now += 30;
        s.move(0, 1080, 800);
        s.now += 30;
        s.move(0, 1000, 800);
        check(!s.up(0), "a swipe is no tap, even if it comes back");
    }
    {
        Screen s;
        s.tap(1000, 800);
        s.now += 150;
        s.down(0, 1000, 800);
        s.down(1, 1500, 800);
        s.now += 40;
        check(!s.up(1), "two fingers");
        check(!s.up(0), "two fingers, last one up");
        s.now += 150;
        check(!s.tap(1000, 800), "and no first tap is left over");
    }
    {
        // A finger that was down when the screen went off
        Screen s;
        s.detector.reset(0);
        s.move(0, 500, 500);
        check(!s.up(0), "old finger up");
        s.now += 100;
        check(!s.tap(500, 500), "the old finger is not a tap");
        s.now += 150;
        check(s.tap(500, 500), "after it everything works");
    }
    {
        // Lost events between two taps
        Screen s;
        s.tap(1000, 800);
        s.detector.reset(0);
        s.now += 150;
        check(!s.tap(1000, 800), "reset forgets the first tap");
    }
    {
        // The first tap began with the screen on, the service leaves its start out
        Screen s;
        s.event(EV_ABS, ABS_MT_SLOT, 2);
        s.detector.forget();
        s.event(EV_ABS, ABS_MT_POSITION_X, 1000);
        s.event(EV_ABS, ABS_MT_POSITION_Y, 800);
        s.sync();
        s.now += 50;
        check(!s.up(2), "touch that began with the screen on");
        s.now += 150;
        check(!s.tap(1000, 800), "is not a first tap");
    }
    {
        // The device does not repeat a slot that did not change, and slots outside the table do no harm.
        Screen s;
        s.detector.reset(3);
        for (int i = 0; i < 2; ++i) {
            s.event(EV_ABS, ABS_MT_TRACKING_ID, i);
            s.event(EV_ABS, ABS_MT_POSITION_X, 700);
            s.event(EV_ABS, ABS_MT_POSITION_Y, 700);
            s.sync();
            s.now += 50;
            s.event(EV_ABS, ABS_MT_TRACKING_ID, -1);
            check(s.sync() == (i == 1), "start slot from the device");
            s.now += 100;
        }
        s.down(12, 1, 1);
        s.down(-1, 1, 1);
        check(!s.up(12), "bad slots are ignored");
    }
    std::puts("w737_double_tap_test: OK");
    return 0;
}
