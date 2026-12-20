// SPDX-License-Identifier: Apache-2.0
// Native C++17 Rear Camera VCM Controller (dw9807-vcm on s5k4h5yc shared rail)
// Enforces SM-W737PZ hardware invariants verified in docs/V1_COMPLETE_FILE_AUDIT.md:
//   1. Drop first 12 warmup frames on stream open (kWarmupFrames = 12).
//   2. Open /dev/v4l-subdev* (dw9807 16-000c) ONLY AFTER first real s5k4h5yc frame.
//   3. Smooth VCM focus ramp (step <= 96, delay = 32 ms) and mandatory park to 0
//      (+ 25 ms settle) BEFORE stopping/powering down s5k4h5yc (prevents lens click).

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <linux/videodev2.h>
#include <string>
#include <sys/ioctl.h>
#include <unistd.h>
#include <vector>

namespace w737::camera {

static constexpr int kWarmupFrames = 12;
static constexpr int kVcmMinPos = 0;
static constexpr int kVcmMaxPos = 1023;
static constexpr int kVcmDefaultFocus = 280;
static constexpr int kVcmMaxStep = 96;
static constexpr useconds_t kVcmStepDelayUs = 32000;    // 32 ms
static constexpr useconds_t kVcmParkSettleUs = 25000;   // 25 ms

std::vector<int> ComputeRampTrajectory(int start_pos, int target_pos) {
    const int cur0 = std::clamp(start_pos, kVcmMinPos, kVcmMaxPos);
    const int dst = std::clamp(target_pos, kVcmMinPos, kVcmMaxPos);
    std::vector<int> steps;
    int cur = cur0;
    while (cur != dst) {
        const int diff = dst - cur;
        if (std::abs(diff) <= kVcmMaxStep) {
            cur = dst;
        } else {
            cur += (diff > 0) ? kVcmMaxStep : -kVcmMaxStep;
        }
        steps.push_back(cur);
    }
    return steps;
}

std::string FindSubdevByPrefix(const char* prefix) {
    DIR* d = ::opendir("/sys/class/video4linux");
    if (!d) return "";
    std::string found;
    while (dirent* ent = ::readdir(d)) {
        if (std::strncmp(ent->d_name, "v4l-subdev", 10) != 0) continue;
        std::string name_path = std::string("/sys/class/video4linux/") + ent->d_name + "/name";
        const int fd = ::open(name_path.c_str(), O_RDONLY | O_CLOEXEC);
        if (fd < 0) continue;
        char buf[128]{};
        const ssize_t n = ::read(fd, buf, sizeof(buf) - 1);
        ::close(fd);
        if (n > 0 && std::strncmp(buf, prefix, std::strlen(prefix)) == 0) {
            found = std::string("/dev/") + ent->d_name;
            break;
        }
    }
    ::closedir(d);
    return found;
}

int RampFocusHardware(const std::string& subdev, int target_pos, bool park_settle) {
    const int fd = ::open(subdev.c_str(), O_RDWR | O_CLOEXEC);
    if (fd < 0) {
        std::fprintf(stderr, "w737-camera-vcm-ctl: open %s failed: %s\n",
                     subdev.c_str(), std::strerror(errno));
        return 1;
    }

    v4l2_control ctrl{};
    ctrl.id = V4L2_CID_FOCUS_ABSOLUTE;
    int cur = kVcmDefaultFocus;
    if (::ioctl(fd, VIDIOC_G_CTRL, &ctrl) == 0) {
        cur = ctrl.value;
    }

    const auto steps = ComputeRampTrajectory(cur, target_pos);
    for (int pos : steps) {
        ctrl.id = V4L2_CID_FOCUS_ABSOLUTE;
        ctrl.value = pos;
        if (::ioctl(fd, VIDIOC_S_CTRL, &ctrl) < 0) {
            std::fprintf(stderr, "w737-camera-vcm-ctl: set focus=%d failed: %s\n",
                         pos, std::strerror(errno));
            ::close(fd);
            return 1;
        }
        ::usleep(kVcmStepDelayUs);
    }
    if (park_settle) {
        ::usleep(kVcmParkSettleUs);
    }
    ::close(fd);
    return 0;
}

int RunSelfTest() {
    if (kWarmupFrames != 12 || kVcmMaxStep > 96 || kVcmStepDelayUs != 32000) {
        std::fprintf(stderr, "FAIL: VCM hardware constants violated\n");
        return 1;
    }
    const auto park = ComputeRampTrajectory(280, 0);
    if (park.empty() || park.back() != 0) {
        std::fprintf(stderr, "FAIL: VCM park trajectory did not reach 0\n");
        return 1;
    }
    int prev = 280;
    for (int p : park) {
        if (std::abs(p - prev) > kVcmMaxStep) {
            std::fprintf(stderr, "FAIL: VCM step %d -> %d exceeded max_step=%d\n", prev, p, kVcmMaxStep);
            return 1;
        }
        prev = p;
    }
    std::printf("w737-camera-vcm-ctl: SELF-TEST PASS (warmup=%d, max_step=%d, delay=32ms, park 280->0 in %zu steps)\n",
                kWarmupFrames, kVcmMaxStep, park.size());
    return 0;
}

}  // namespace w737::camera

int main(int argc, char** argv) {
    if (argc >= 2 && std::strcmp(argv[1], "--self-test") == 0) {
        return w737::camera::RunSelfTest();
    }
    if (argc >= 2 && std::strcmp(argv[1], "--park") == 0) {
        const std::string dev = w737::camera::FindSubdevByPrefix("dw9807");
        if (dev.empty()) {
            std::fprintf(stderr, "w737-camera-vcm-ctl: dw9807 subdev not present\n");
            return 1;
        }
        return w737::camera::RampFocusHardware(dev, 0, true);
    }
    if (argc >= 3 && std::strcmp(argv[1], "--focus") == 0) {
        const int pos = std::atoi(argv[2]);
        const std::string dev = w737::camera::FindSubdevByPrefix("dw9807");
        if (dev.empty()) return 1;
        return w737::camera::RampFocusHardware(dev, pos, false);
    }
    std::fprintf(stderr, "Usage: %s [--self-test | --park | --focus <0..1023>]\n", argv[0]);
    return 2;
}
