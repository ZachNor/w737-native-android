// SPDX-License-Identifier: Apache-2.0
// The two ends of the socket described in w737_sco.h: ScoServer in the Bluetooth HAL, ScoClient in the audio HAL.
#pragma once

#include "w737_sco.h"

#include <poll.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace w737 {

inline socklen_t sco_address(sockaddr_un* address) {
    *address = {};
    address->sun_family = AF_UNIX;
    std::memcpy(address->sun_path + 1, kScoSocket, sizeof(kScoSocket) - 1);  // a leading 0: abstract
    return static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + sizeof(kScoSocket));
}

// Lives as long as the process of the Bluetooth HAL. One client: the audio HAL, known by its user.
class ScoServer {
public:
    ScoServer(ScoTap& tap, uid_t client) : tap_(tap), client_uid_(client) {}

    bool start() {
        listener_ = ::socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
        sockaddr_un address;
        const socklen_t size = sco_address(&address);
        if (listener_ < 0 || ::bind(listener_, reinterpret_cast<sockaddr*>(&address), size) < 0 ||
            ::listen(listener_, 1) < 0) {
            return false;
        }
        std::thread([this] { serve(); }).detach();
        return true;
    }
    void rate(int hz) {
        const auto value = static_cast<uint32_t>(hz);
        send(kScoRate, &value, sizeof(value));
    }
    void sound(const int16_t* samples, size_t count) { send(kScoData, samples, count * sizeof(int16_t)); }

private:
    void serve() {
        while (true) {
            const int fd = ::accept4(listener_, nullptr, nullptr, SOCK_CLOEXEC);
            if (fd < 0) {
                ::usleep(100000);
                continue;
            }
            ucred who{};
            socklen_t size = sizeof(who);
            if (::getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &who, &size) < 0 || who.uid != client_uid_) {
                ::close(fd);
                continue;
            }
            {
                const std::lock_guard<std::mutex> lock(mu_);
                fd_ = fd;
            }
            rate(tap_.rate());
            std::vector<uint8_t> message(4096);
            while (true) {
                const ssize_t n = ::recv(fd, message.data(), message.size(), 0);
                if (n <= 0) break;
                if (message[0] != kScoData) continue;
                std::vector<int16_t> samples(static_cast<size_t>(n - 1) / 2);
                if (samples.empty()) continue;
                std::memcpy(samples.data(), message.data() + 1, samples.size() * 2);
                tap_.speak(samples.data(), samples.size());
            }
            const std::lock_guard<std::mutex> lock(mu_);
            fd_ = -1;
            ::close(fd);
        }
    }
    // Never waits: the thread that reads the controller calls this.
    void send(uint8_t kind, const void* data, size_t bytes) {
        const std::vector<uint8_t> message = sco_message(kind, data, bytes);
        const std::lock_guard<std::mutex> lock(mu_);
        if (fd_ >= 0) static_cast<void>(::send(fd_, message.data(), message.size(), MSG_DONTWAIT | MSG_NOSIGNAL));
    }

    ScoTap& tap_;
    const uid_t client_uid_;
    int listener_{-1};
    std::mutex mu_;
    int fd_{-1};
};

// Connected only while a stream of the framework uses the headset.
class ScoClient {
public:
    using Log = std::function<void(const std::string&)>;
    explicit ScoClient(Log log, bool keep = false) : log_(std::move(log)), keep_(keep) {}
    ~ScoClient() {
        users_ = 1;
        release();
    }
    ScoClient(const ScoClient&) = delete;
    ScoClient& operator=(const ScoClient&) = delete;

    void use() {
        const std::lock_guard<std::mutex> lock(control_);
        if (users_++ > 0) return;
        stop_ = false;
        wake_ = ::eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
        thread_ = std::thread([this] { run(); });
    }
    void release() {
        const std::lock_guard<std::mutex> lock(control_);
        if (users_ == 0 || --users_ > 0 || !thread_.joinable()) return;
        stop_ = true;
        const uint64_t one = 1;
        static_cast<void>(!::write(wake_, &one, sizeof(one)));
        thread_.join();
        ::close(wake_);
    }

    // 48 kHz stereo for the headset. Waits as the headset needs it: for every packet that it sends one goes back, see
    // ScoPace.
    // False: no call, the caller has to keep the time.
    bool write(const int16_t* stereo, size_t frames, const std::atomic<bool>& stop) {
        std::unique_lock<std::mutex> lock(mu_);
        const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(100);
        while (fd_ >= 0 && rate_ != 0 && !pace_.may_write() && !stop &&
               std::chrono::steady_clock::now() < end) {
            arrived_.wait_for(lock, std::chrono::milliseconds(5));
        }
        if (fd_ < 0 || rate_ == 0) return false;
        writes_ += 1;
        smallest_ = std::min(smallest_, frames);
        largest_ = std::max(largest_, frames);
        std::vector<int16_t> low;
        down_->down(stereo, frames, &low);
        const auto message = sco_message(kScoData, low.data(), low.size() * 2);
        const bool sent = ::send(fd_, message.data(), message.size(), MSG_DONTWAIT | MSG_NOSIGNAL) >= 0;
        refused_ += !sent;
        if (sent) pace_.written(low.size());
        return true;
    }

    // 48 kHz stereo from the headset: always `frames`, filled with silence. Takes about as long as the sound lasts.
    void read(int16_t* stereo, size_t frames, const std::atomic<bool>& stop) {
        const auto patience = std::chrono::microseconds(frames * 1000000 / 48000 + 10000);
        const auto end = std::chrono::steady_clock::now() + patience;
        std::unique_lock<std::mutex> lock(mu_);
        while (heard_.size() < frames * 2 && !stop && std::chrono::steady_clock::now() < end) {
            arrived_.wait_for(lock, std::chrono::milliseconds(5));
        }
        const size_t n = std::min(heard_.size(), frames * 2);
        reads_ += 1;
        if (n < frames * 2) {
            short_reads_ += 1;
            missing_ += static_cast<int64_t>(frames - n / 2);
        }
        std::copy_n(heard_.begin(), n, stereo);
        std::fill(stereo + n, stereo + frames * 2, int16_t{0});
        heard_.erase(heard_.begin(), heard_.begin() + static_cast<std::ptrdiff_t>(n));
        if (keep_ && kept_.size() < kKeep) {
            for (size_t i = 0; i < frames; ++i) kept_.push_back(stereo[2 * i]);
        }
    }

private:
    void run() {
        while (!stop_) {
            const int fd = ::socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
            sockaddr_un address;
            const socklen_t size = sco_address(&address);
            if (fd >= 0 && ::connect(fd, reinterpret_cast<sockaddr*>(&address), size) == 0) {
                {
                    const std::lock_guard<std::mutex> lock(mu_);
                    fd_ = fd;
                }
                listen(fd);
                const std::lock_guard<std::mutex> lock(mu_);
                fd_ = -1;
                set_rate(0);
            }
            if (fd >= 0) ::close(fd);
            pollfd p{wake_, POLLIN, 0};
            if (!stop_) ::poll(&p, 1, 200);
        }
    }
    void listen(int fd) {
        std::vector<uint8_t> message(4096);
        while (true) {
            pollfd p[2] = {{wake_, POLLIN, 0}, {fd, POLLIN, 0}};
            if (::poll(p, 2, -1) < 0 && errno != EINTR) return;
            if (stop_) return;
            if ((p[1].revents) == 0) continue;
            const ssize_t n = ::recv(fd, message.data(), message.size(), 0);
            if (n <= 0) return;
            const std::lock_guard<std::mutex> lock(mu_);
            if (message[0] == kScoRate && n >= 5) {
                uint32_t hz;
                std::memcpy(&hz, message.data() + 1, 4);
                set_rate(hz == 8000 || hz == 16000 ? static_cast<int>(hz) : 0);
            } else if (message[0] == kScoData && rate_ != 0) {
                std::vector<int16_t> low(static_cast<size_t>(n - 1) / 2), high;
                if (!low.empty()) std::memcpy(low.data(), message.data() + 1, low.size() * 2);
                pace_.heard(low.size());
                if (ticks_ == 0) first_ = std::chrono::steady_clock::now();
                latest_ = std::chrono::steady_clock::now();
                ticks_ += static_cast<int64_t>(low.size());
                last_tick_ = static_cast<int64_t>(low.size());
                up_->up(low.data(), low.size(), &high);
                heard_.insert(heard_.end(), high.begin(), high.end());
                constexpr size_t kLimit = 48000 * 2 * 120 / 1000;  // 120 ms: old sound is dropped, the delay stays
                if (heard_.size() > kLimit) {
                    dropped_ += static_cast<int64_t>(heard_.size() - kLimit) / 2;
                    heard_.erase(heard_.begin(), heard_.end() - kLimit);
                }
                arrived_.notify_all();
            }
        }
    }
    void set_rate(int hz) {  // with mu_
        if (hz == rate_) return;
        if (rate_ != 0) {
            log_("headset call: " + std::to_string(reads_) + " reads, " + std::to_string(short_reads_) + " short by " +
                 std::to_string(missing_) + " frames, " + std::to_string(dropped_) + " frames dropped, " +
                 std::to_string(refused_) + " messages to the headset refused, " + std::to_string(writes_) + " writes of " +
                 std::to_string(writes_ ? smallest_ : 0) + " to " + std::to_string(largest_) + " frames");
            const double seconds = std::chrono::duration<double>(latest_ - first_).count();
            if (seconds > 1) {
                const double real = static_cast<double>(ticks_ - last_tick_) / seconds;
                log_("headset clock: " + std::to_string(real) + " Hz for " + std::to_string(rate_) + " over " +
                     std::to_string(static_cast<int>(seconds)) + " s, " +
                     std::to_string(static_cast<int>(std::lround((real / rate_ - 1) * 1e6))) + " ppm");
            }
            if (keep_ && !kept_.empty()) sco_save("/data/vendor/w737-sco/2-48k.pcm", kept_);
        }
        reads_ = short_reads_ = missing_ = dropped_ = refused_ = writes_ = ticks_ = last_tick_ = 0;
        pace_.reset(hz);
        smallest_ = SIZE_MAX;
        largest_ = 0;
        kept_.clear();
        rate_ = hz;
        heard_.clear();
        if (hz != 0) {
            down_ = std::make_unique<RateStep>(48000 / hz);
            up_ = std::make_unique<RateStep>(48000 / hz);
        }
        log_(hz == 0 ? "headset call: closed" : "headset call: " + std::to_string(hz) + " Hz");
    }

    const Log log_;
    const bool keep_;
    static constexpr size_t kKeep = 48000 * 90;
    std::mutex control_;
    int users_{0};
    std::thread thread_;
    std::atomic<bool> stop_{false};
    int wake_{-1};

    std::mutex mu_;
    std::condition_variable arrived_;
    int fd_{-1};
    int rate_{0};
    std::deque<int16_t> heard_;
    std::unique_ptr<RateStep> down_, up_;
    ScoPace pace_;
    int64_t reads_{0}, short_reads_{0}, missing_{0}, dropped_{0}, refused_{0}, writes_{0};
    int64_t ticks_{0}, last_tick_{0};
    size_t smallest_{SIZE_MAX}, largest_{0};
    std::chrono::steady_clock::time_point first_{}, latest_{};
    std::vector<int16_t> kept_;
};

}  // namespace w737
