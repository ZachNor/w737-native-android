// SPDX-License-Identifier: Apache-2.0
// The side button of the S Pen as an eraser: turns the events of the digitizer (evdev) into those of a pen that is turned
// over while the button is held. Pure, runs in w737_pen_eraser_test.cpp on the build host.
#pragma once

#include <linux/input.h>

#include <cstdint>
#include <vector>

namespace w737 {

class PenEraser {
public:
    struct Event {
        uint16_t type, code;
        int32_t value;
        bool operator==(const Event& o) const { return type == o.type && code == o.code && value == o.value; }
    };

    // One event in. *out gets what has to be written now: nothing until the end of a frame (SYN_REPORT).
    void on_event(const Event& e, std::vector<Event>* out) {
        if (e.type == EV_SYN && e.code == SYN_DROPPED) {
            // We were too slow and the kernel threw events away. Nothing up to the next SYN_REPORT is of use, and what did
            // not change since then is not sent again: the caller has to ask for the state, see resync().
            axes_.clear();
            dropped_ = true;
            return;
        }
        if (dropped_) {
            if (e.type == EV_SYN && e.code == SYN_REPORT) {
                dropped_ = false;
                lost_ = true;
            }
            return;
        }
        if (e.type == EV_KEY) {
            if (e.code == BTN_TOOL_PEN) near_ = e.value != 0;
            if (e.code == BTN_TOUCH) touch_ = e.value != 0;
            if (e.code == BTN_STYLUS) button_ = e.value != 0;
            return;
        }
        if (e.type != EV_SYN) {
            if (e.type == EV_ABS) axes_.push_back(e);
            return;
        }
        if (e.code == SYN_REPORT) frame(out);
    }

    // True once after lost events
    bool lost() {
        const bool lost = lost_;
        lost_ = false;
        return lost;
    }
    // The state of the digitizer now. A line that is being drawn goes on.
    void resync(bool near, bool touch, bool button, const std::vector<Event>& axes, std::vector<Event>* out) {
        near_ = near;
        touch_ = touch;
        button_ = button;
        axes_ = axes;
        frame(out);
    }

private:
    void frame(std::vector<Event>* out) {
        if (!near_) {
            axes_.clear();
            leave(out);
            return;
        }
        const uint16_t tool = button_ ? BTN_TOOL_RUBBER : BTN_TOOL_PEN;
        // Another tool in the middle of a line: Android takes the tool from the first contact, so end this line first
        if (sent_tool_ != 0 && sent_tool_ != tool) leave(out);
        out->insert(out->end(), axes_.begin(), axes_.end());
        axes_.clear();
        if (sent_tool_ != tool) out->push_back({EV_KEY, tool, 1});
        sent_tool_ = tool;
        if (sent_touch_ != touch_) out->push_back({EV_KEY, BTN_TOUCH, touch_});
        sent_touch_ = touch_;
        out->push_back({EV_SYN, SYN_REPORT, 0});
    }
    void leave(std::vector<Event>* out) {
        if (sent_tool_ == 0) return;
        if (sent_touch_) out->push_back({EV_KEY, BTN_TOUCH, 0});
        out->push_back({EV_KEY, sent_tool_, 0});
        out->push_back({EV_SYN, SYN_REPORT, 0});
        sent_touch_ = false;
        sent_tool_ = 0;
    }

    std::vector<Event> axes_;  // of the frame that is being read
    bool near_{false}, touch_{false}, button_{false}, dropped_{false}, lost_{false};
    uint16_t sent_tool_{0};
    bool sent_touch_{false};
};

}  // namespace w737
