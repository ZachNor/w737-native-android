// SPDX-License-Identifier: Apache-2.0
// Host test of w737_pen_eraser.h
#include "w737_pen_eraser.h"

#include <cstdio>
#include <cstdlib>

namespace {

using Event = w737::PenEraser::Event;

void check(bool ok, const char* what) {
    if (ok) return;
    std::fprintf(stderr, "w737_pen_eraser_test: FAIL: %s\n", what);
    std::exit(1);
}

// Keeps what Android would see after each frame and refuses impossible states
struct Android {
    w737::PenEraser pen;
    bool stylus = false, rubber = false, touch = false;
    int frames = 0, strokes_pen = 0, strokes_rubber = 0, x = -1;

    void in(std::initializer_list<Event> events) {
        std::vector<Event> out;
        for (const Event& e : events) pen.on_event(e, &out);
        pen.on_event({EV_SYN, SYN_REPORT, 0}, &out);
        read(out);
    }
    void read(const std::vector<Event>& out) {
        for (const Event& e : out) {
            check(!(e.type == EV_KEY && e.code == BTN_STYLUS), "the button itself is not passed on");
            if (e.type == EV_ABS && e.code == ABS_X) x = e.value;
            if (e.type == EV_KEY && e.code == BTN_TOOL_PEN) stylus = e.value;
            if (e.type == EV_KEY && e.code == BTN_TOOL_RUBBER) rubber = e.value;
            if (e.type == EV_KEY && e.code == BTN_TOUCH) {
                touch = e.value;
                if (touch) ++(rubber ? strokes_rubber : strokes_pen);
            }
            if (e.type != EV_SYN) continue;
            ++frames;
            check(!(stylus && rubber), "never two tools at once");
            check(!touch || stylus || rubber, "no contact without a tool");
        }
        check(out.empty() || out.back() == Event{EV_SYN, SYN_REPORT, 0}, "only whole frames");
    }
};

constexpr Event kNear{EV_KEY, BTN_TOOL_PEN, 1}, kAway{EV_KEY, BTN_TOOL_PEN, 0};
constexpr Event kDown{EV_KEY, BTN_TOUCH, 1}, kUp{EV_KEY, BTN_TOUCH, 0};
constexpr Event kPress{EV_KEY, BTN_STYLUS, 1}, kRelease{EV_KEY, BTN_STYLUS, 0};
Event at(int x) { return {EV_ABS, ABS_X, x}; }

}  // namespace

int main() {
    Android a;
    a.in({kNear, at(10)});
    check(a.stylus && !a.touch && a.x == 10, "hover");
    a.in({at(11), kDown});
    a.in({at(12)});
    a.in({kUp});
    check(a.strokes_pen == 1 && a.strokes_rubber == 0 && !a.touch, "a line without the button is a line");

    a.in({kPress});
    check(a.rubber && !a.stylus, "the button turns a hovering pen over");
    a.in({at(20), kDown});
    for (int i = 0; i < 100; ++i) a.in({at(21 + i)});
    check(a.rubber && a.touch && a.strokes_rubber == 1, "and it stays so for the whole stroke");
    a.in({kUp});
    a.in({kRelease});
    check(a.stylus && !a.rubber, "back to a pen");

    a.in({at(30), kDown});
    a.in({at(31), kPress});
    check(a.rubber && a.touch && a.strokes_pen == 2 && a.strokes_rubber == 2 && a.x == 31, "pressed in the middle of a line");
    a.in({at(32), kRelease});
    check(a.stylus && a.touch && a.strokes_pen == 3, "and let go again");
    a.in({kUp, kAway});
    check(!a.stylus && !a.rubber && !a.touch, "away");
    const int frames = a.frames;
    a.in({at(33)});
    check(a.frames == frames, "nothing while the pen is away");

    a.in({kNear, kPress, kDown, at(40)});
    std::vector<Event> out;
    a.pen.on_event({EV_ABS, ABS_X, 41}, &out);
    a.pen.on_event({EV_SYN, SYN_DROPPED, 0}, &out);
    a.pen.on_event({EV_ABS, ABS_X, 42}, &out);
    a.pen.on_event({EV_SYN, SYN_REPORT, 0}, &out);
    check(out.empty() && a.pen.lost() && !a.pen.lost(), "lost events are reported once");
    const int strokes = a.strokes_rubber;
    a.pen.resync(true, true, true, {at(43)}, &out);
    a.read(out);
    check(a.rubber && a.touch && a.x == 43 && a.strokes_rubber == strokes, "the stroke goes on where the pen is");
    a.in({at(44)});
    check(a.x == 44, "and so do the events");
    out.clear();
    a.pen.resync(false, false, false, {}, &out);
    a.read(out);
    check(!a.stylus && !a.rubber && !a.touch, "or the pen has gone meanwhile");
    std::printf("w737_pen_eraser_test: PASS\n");
    return 0;
}
