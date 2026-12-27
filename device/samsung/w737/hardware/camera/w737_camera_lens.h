// SPDX-License-Identifier: Apache-2.0
// The dw9807 voice coil of the rear camera. The rules are in w737_camera_focus.h.
#pragma once

#include "w737_camera_engine.h"

#include <dirent.h>
#include <fcntl.h>
#include <linux/videodev2.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

namespace w737::camera {

inline int64_t now_ns() {
    timespec t{};
    ::clock_gettime(CLOCK_MONOTONIC, &t);
    return static_cast<int64_t>(t.tv_sec) * 1000000000 + t.tv_nsec;
}

class Lens {
public:
    ~Lens() { park(); }

    // Only while the sensor streams.
    bool open() {
        if (fd_ >= 0) return true;
        if (missing_) return false;
        const std::string node = find("dw9807");
        fd_ = node.empty() ? -1 : ::open(node.c_str(), O_RDWR | O_CLOEXEC);
        if (fd_ < 0) {
            CLOGE("no lens: %s", node.empty() ? "dw9807 not found" : std::strerror(errno));
            missing_ = true;
            return false;
        }
        position_ = 0;
        return true;
    }

    // One step towards the target, if the last one is long enough ago. True: the lens is there.
    bool step(int target) {
        if (fd_ < 0) return false;
        target = std::clamp(target, 0, 1023);
        if (position_ == target) return true;
        const int64_t now = now_ns();
        if (now - moved_ns_ < kStepNs) return false;
        const int next = position_ + std::clamp(target - position_, -kMaxStep, kMaxStep);
        v4l2_control c{};
        c.id = V4L2_CID_FOCUS_ABSOLUTE;
        c.value = next;
        if (::ioctl(fd_, VIDIOC_S_CTRL, &c) < 0) {
            CLOGE("lens to %d: %s", next, std::strerror(errno));
            return false;
        }
        position_ = next;
        moved_ns_ = now_ns();
        return position_ == target;
    }

    // Was the lens at rest while the rows from `top` (0..1 of the height) on were exposed? The time stamp is the end of
    // the readout, which takes 34 ms from the first to the last row.
    bool still_during(int64_t timestamp_ns, int64_t exposure_ns, double top) const {
        const auto readout = static_cast<int64_t>(34000000 * (1.0 - std::clamp(top, 0.0, 1.0)));
        return timestamp_ns - exposure_ns - readout >= moved_ns_ + 20000000;
    }

    void park() {
        if (fd_ < 0) return;
        for (int i = 0; i < 40 && position_ != 0; ++i) {
            step(0);
            ::usleep(kStepNs / 1000);
        }
        ::usleep(25000);
        ::close(fd_);
        fd_ = -1;
    }

    int position() const { return position_; }

private:
    static constexpr int kMaxStep = 96;
    static constexpr int64_t kStepNs = 32000000;

    static std::string find(const char* prefix) {
        DIR* const dir = ::opendir("/sys/class/video4linux");
        if (!dir) return "";
        std::string found;
        while (const dirent* e = ::readdir(dir)) {
            if (std::strncmp(e->d_name, "v4l-subdev", 10) != 0) continue;
            std::FILE* const f = std::fopen((std::string("/sys/class/video4linux/") + e->d_name + "/name").c_str(), "re");
            char name[64]{};
            const bool ok = f && std::fgets(name, sizeof(name), f) && std::strncmp(name, prefix, std::strlen(prefix)) == 0;
            if (f) std::fclose(f);
            if (ok) {
                found = std::string("/dev/") + e->d_name;
                break;
            }
        }
        ::closedir(dir);
        return found;
    }

    int fd_{-1};
    int position_{0};
    int64_t moved_ns_{0};
    bool missing_{false};
};

}  // namespace w737::camera
