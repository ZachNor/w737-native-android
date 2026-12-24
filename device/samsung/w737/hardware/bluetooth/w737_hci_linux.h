// SPDX-License-Identifier: Apache-2.0
// Linux side of w737_hci_kernel.h and the address file.

#pragma once

#include "w737_bdaddr.h"
#include "w737_hci_kernel.h"

#include <algorithm>
#include <cerrno>
#include <climits>
#include <cstdio>
#include <string>

#include <fcntl.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

namespace w737 {

class LinuxHciSocket : public HciSocket {
public:
    // Takes ownership of fd.
    explicit LinuxHciSocket(int fd) : fd_(fd), wake_(::eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK)) {}
    ~LinuxHciSocket() override {
        ::close(fd_);
        if (wake_ >= 0) ::close(wake_);
    }
    LinuxHciSocket(const LinuxHciSocket&) = delete;
    LinuxHciSocket& operator=(const LinuxHciSocket&) = delete;

    bool valid() const { return fd_ >= 0 && wake_ >= 0; }

    Result send(const std::vector<uint8_t>& frame, Clock::time_point deadline) override {
        for (;;) {
            const ssize_t n = ::send(fd_, frame.data(), frame.size(), MSG_DONTWAIT | MSG_NOSIGNAL);
            if (n == static_cast<ssize_t>(frame.size())) return Result::kOk;
            if (n >= 0) return Result::kError;
            if (errno == EINTR) continue;
            if (errno != EAGAIN) return Result::kError;
            const Result ready = wait(POLLOUT, deadline);
            if (ready != Result::kOk) return ready;
        }
    }

    Result receive(std::vector<uint8_t>* frame, Clock::time_point deadline) override {
        for (;;) {
            const Result ready = wait(POLLIN, deadline);
            if (ready != Result::kOk) return ready;
            frame->resize(kMaxReceiveFrame);
            // With MSG_TRUNC the kernel returns the real length of the frame.
            const ssize_t n = ::recv(fd_, frame->data(), frame->size(), MSG_DONTWAIT | MSG_TRUNC);
            if (n < 0 && (errno == EINTR || errno == EAGAIN)) continue;
            if (n <= 0) return Result::kError;
            if (static_cast<size_t>(n) > frame->size()) return Result::kTruncated;
            frame->resize(static_cast<size_t>(n));
            return Result::kOk;
        }
    }

    void interrupt() override {
        const uint64_t one = 1;
        [[maybe_unused]] const ssize_t n = ::write(wake_, &one, sizeof(one));  // never read back
    }

    static constexpr size_t kMaxReceiveFrame = 4096;

private:
    Result wait(short events, Clock::time_point deadline) {
        for (;;) {
            int timeout = -1;
            if (deadline != kNoDeadline) {
                const auto left = std::chrono::ceil<std::chrono::milliseconds>(deadline - Clock::now());
                timeout = static_cast<int>(std::clamp<long long>(left.count(), 0, INT_MAX));
            }
            pollfd fds[2] = {{wake_, POLLIN, 0}, {fd_, events, 0}};
            const int n = ::poll(fds, 2, timeout);
            if (n < 0 && errno == EINTR) continue;
            if (n < 0) return Result::kError;
            if (fds[0].revents) return Result::kInterrupted;
            // Errors are reported by the send or receive call that follows.
            if (fds[1].revents) return Result::kOk;
            return Result::kTimeout;
        }
    }

    const int fd_;
    const int wake_;
};

class LinuxHciKernel : public HciKernel {
public:
    std::unique_ptr<HciSocket> open_control(int* error) override {
        return open(kNoDevice, kChannelControl, error);
    }

    std::unique_ptr<HciSocket> open_user_channel(uint16_t device, int* error) override {
        return open(device, kChannelUser, error);
    }

    int device_down(uint16_t device) override {
        const int fd = new_socket();
        if (fd < 0) return errno;
        const int error = ::ioctl(fd, kHciDevDown, static_cast<unsigned long>(device)) < 0 ? errno : 0;
        ::close(fd);
        return error;
    }

private:
    // From include/net/bluetooth/{bluetooth,hci_sock}.h; the NDK has no Bluetooth headers.
    static constexpr int kAfBluetooth = 31;
    static constexpr int kProtoHci = 1;
    static constexpr uint16_t kNoDevice = 0xFFFF;
    static constexpr uint16_t kChannelUser = 1;
    static constexpr uint16_t kChannelControl = 3;
    static constexpr unsigned long kHciDevDown = _IOW('H', 202, int);
    struct SockAddrHci {
        sa_family_t family;
        uint16_t device;
        uint16_t channel;
    };

    static int new_socket() { return ::socket(kAfBluetooth, SOCK_RAW | SOCK_CLOEXEC, kProtoHci); }

    static std::unique_ptr<HciSocket> open(uint16_t device, uint16_t channel, int* error) {
        const int fd = new_socket();
        if (fd < 0) {
            *error = errno;
            return nullptr;
        }
        auto socket = std::make_unique<LinuxHciSocket>(fd);
        if (!socket->valid()) {
            *error = EMFILE;
            return nullptr;
        }
        // The kernel silently drops packets that do not fit into the receive buffer.
        const int buffer = 1 << 20;
        if (::setsockopt(fd, SOL_SOCKET, SO_RCVBUFFORCE, &buffer, sizeof(buffer)) < 0) {
            ::setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &buffer, sizeof(buffer));
        }
        const SockAddrHci address{static_cast<sa_family_t>(kAfBluetooth), device, channel};
        if (::bind(fd, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) < 0) {
            // EUSERS: another process has the user channel
            *error = errno == EUSERS ? EBUSY : errno;
            return nullptr;
        }
        return socket;
    }
};

class FileBdAddrStore : public BdAddrStore {
public:
    explicit FileBdAddrStore(std::string directory) : directory_(std::move(directory)) {}

    Read read(std::string* text) override {
        const int fd = ::open((directory_ + "/bdaddr").c_str(), O_RDONLY | O_CLOEXEC);
        if (fd < 0) return errno == ENOENT ? Read::kMissing : Read::kError;
        char buffer[64];
        const ssize_t n = ::read(fd, buffer, sizeof(buffer));
        ::close(fd);
        if (n < 0) return Read::kError;
        text->assign(buffer, static_cast<size_t>(n));
        return Read::kOk;
    }

    bool write(const std::string& text) override {
        const std::string path = directory_ + "/bdaddr", temporary = path + ".tmp";
        const int fd = ::open(temporary.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
        if (fd < 0) return false;
        bool ok = ::write(fd, text.data(), text.size()) == static_cast<ssize_t>(text.size()) &&
                  ::fsync(fd) == 0;
        ok = ::close(fd) == 0 && ok;
        if (!ok || ::rename(temporary.c_str(), path.c_str()) != 0) {
            ::unlink(temporary.c_str());
            return false;
        }
        // Makes the rename itself survive a power loss.
        const int dir = ::open(directory_.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (dir >= 0) {
            ::fsync(dir);
            ::close(dir);
        }
        return true;
    }

private:
    const std::string directory_;
};

}  // namespace w737
