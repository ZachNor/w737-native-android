// SPDX-License-Identifier: Apache-2.0
// Finds a double tap of one finger in the events of a multitouch screen (protocol B, one frame per SYN_REPORT).
#pragma once

#include <linux/input-event-codes.h>

#include <array>
#include <cstddef>
#include <cstdint>

namespace w737 {

class DoubleTap {
public:
    static constexpr int kSlots = 10;
    static constexpr int64_t kMaxTapMs = 250;  // finger down to finger up
    static constexpr int64_t kMinGapMs = 30;   // first up to second down; less is a bouncing contact
    static constexpr int64_t kMaxGapMs = 400;
    static constexpr int kMoveMm = 5;          // within one tap
    static constexpr int kDistanceMm = 12;     // between both taps

    explicit DoubleTap(int units_per_mm) : units_(units_per_mm > 0 ? units_per_mm : 1) {}

    // The screen is on, or events were lost. slot is the slot the device is at. Fingers that are down now do not
    // count until they were lifted.
    void reset(int slot) {
        slots_ = {};
        slot_ = slot;
        down_ = 0;
        tap_ok_ = false;
        have_first_ = false;
    }

    void forget() { reset(slot_); }

    // Returns true when the second tap ends.
    bool on_event(uint16_t type, uint16_t code, int32_t value, int64_t now_ms) {
        if (type == EV_SYN && code == SYN_REPORT) return on_frame(now_ms);
        if (type != EV_ABS) return false;
        if (code == ABS_MT_SLOT) {
            slot_ = value;
            return false;
        }
        if (slot_ < 0 || slot_ >= kSlots) return false;
        Slot& s = slots_[static_cast<size_t>(slot_)];
        if (code == ABS_MT_TRACKING_ID) {
            s.now = value >= 0;
            s.fresh = s.now;
        } else if (code == ABS_MT_POSITION_X) {
            s.x = value;
        } else if (code == ABS_MT_POSITION_Y) {
            s.y = value;
        }
        return false;
    }

private:
    struct Slot {
        bool now = false;     // what the events say
        bool before = false;  // at the end of the last frame
        bool fresh = false;   // came down in this frame
        int x = 0, y = 0;
    };

    static bool within(int dx, int dy, int limit) {
        return static_cast<int64_t>(dx) * dx + static_cast<int64_t>(dy) * dy <= static_cast<int64_t>(limit) * limit;
    }

    bool on_frame(int64_t now) {
        bool done = false;
        for (Slot& s : slots_) {
            if (s.fresh) {
                if (!s.before) ++down_;
                begin(s, now);
            } else if (s.now && down_ == 1 && !within(s.x - x_, s.y - y_, kMoveMm * units_)) {
                tap_ok_ = false;
            } else if (s.before && !s.now) {
                --down_;
                if (down_ == 0) done = end(now);
            }
            s.before = s.now;
            s.fresh = false;
        }
        return done;
    }

    void begin(const Slot& s, int64_t now) {
        if (down_ != 1) {  // more than one finger
            tap_ok_ = false;
            return;
        }
        tap_ok_ = true;
        down_ms_ = now;
        x_ = s.x;
        y_ = s.y;
        const int64_t gap = now - first_up_ms_;
        if (have_first_ && (gap < kMinGapMs || gap > kMaxGapMs ||
                            !within(x_ - first_x_, y_ - first_y_, kDistanceMm * units_))) {
            have_first_ = false;
        }
    }

    bool end(int64_t now) {
        if (!tap_ok_ || now - down_ms_ > kMaxTapMs) {
            have_first_ = false;
            return false;
        }
        if (have_first_) {
            have_first_ = false;
            return true;
        }
        have_first_ = true;
        first_up_ms_ = now;
        first_x_ = x_;
        first_y_ = y_;
        return false;
    }

    int units_;
    std::array<Slot, kSlots> slots_{};
    int slot_ = 0;
    int down_ = 0;         // fingers
    bool tap_ok_ = false;  // the present touch can still be a tap
    int64_t down_ms_ = 0;
    int x_ = 0, y_ = 0;
    bool have_first_ = false;
    int64_t first_up_ms_ = 0;
    int first_x_ = 0, first_y_ = 0;
};

}  // namespace w737
