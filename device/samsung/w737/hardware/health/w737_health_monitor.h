// SPDX-License-Identifier: Apache-2.0
// Decides when the health HAL looks at the battery and the chargers again: at once when the kernel announces a change
// of a power supply (uevent), a few times shortly after it, and otherwise every 30 s.

#pragma once

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <linux/netlink.h>
#include <string_view>
#include <sys/socket.h>
#include <unistd.h>

namespace w737 {

// A uevent is a list of strings that end with a zero byte: "change@/devices/...", "ACTION=change", ...
inline bool is_power_supply_event(std::string_view message) {
    while (!message.empty()) {
        const size_t end = std::min(message.find('\0'), message.size());
        if (message.substr(0, end) == "SUBSYSTEM=power_supply") return true;
        message.remove_prefix(std::min(end + 1, message.size()));
    }
    return false;
}

class UpdateSchedule {
public:
    static constexpr int64_t kSettleMs = 100;    // one plug makes several events
    static constexpr int64_t kIdleMs = 30'000;
    // The battery reports "Charging" later than the charger is there: its driver sets the current every 10 s.
    static constexpr int64_t kFollowUpMs = 2'000;
    static constexpr int64_t kFollowUpForMs = 14'000;

    explicit UpdateSchedule(int64_t now) : next_(now + kIdleMs) {}

    void on_event(int64_t now) {
        next_ = std::min(next_, now + kSettleMs);
        follow_until_ = now + kFollowUpForMs;
    }
    bool due(int64_t now) const { return now >= next_; }
    void updated(int64_t now) { next_ = now + (now < follow_until_ ? kFollowUpMs : kIdleMs); }
    int timeout_ms(int64_t now) const { return static_cast<int>(std::clamp<int64_t>(next_ - now, 0, kIdleMs)); }

private:
    int64_t next_;
    int64_t follow_until_ = 0;
};

// Returns the socket for uevents of the kernel, or a negative errno value.
inline int open_uevent_socket() {
    const int fd = ::socket(AF_NETLINK, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, NETLINK_KOBJECT_UEVENT);
    if (fd < 0) return -errno;
    const int size = 256 * 1024;
    (void)::setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &size, sizeof(size));
    sockaddr_nl address{};
    address.nl_family = AF_NETLINK;
    address.nl_groups = 1;  // the kernel; 2 is udev
    if (::bind(fd, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0) {
        const int error = errno;
        ::close(fd);
        return -error;
    }
    return fd;
}

// Reads everything that waits. True if a power supply changed, or if messages were lost.
inline bool read_power_supply_events(int fd) {
    bool changed = false;
    for (;;) {
        char buffer[8192];
        sockaddr_nl from{};
        socklen_t from_size = sizeof(from);
        const ssize_t n = ::recvfrom(fd, buffer, sizeof(buffer), 0, reinterpret_cast<sockaddr*>(&from), &from_size);
        if (n < 0) {
            if (errno == EINTR) continue;
            if (errno != ENOBUFS) return changed;
            changed = true;
            continue;
        }
        // Only the kernel has port 0.
        if (from.nl_pid == 0 && is_power_supply_event({buffer, static_cast<size_t>(n)})) changed = true;
    }
}

}  // namespace w737
