// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <aidl/android/hardware/common/fmq/GrantorDescriptor.h>
#include <aidl/android/hardware/common/fmq/MQDescriptor.h>
#include <aidl/android/hardware/common/fmq/SynchronizedReadWrite.h>

#include <fcntl.h>
#include <linux/futex.h>
#include <linux/memfd.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <limits>

namespace w737 {

using ::aidl::android::hardware::common::fmq::GrantorDescriptor;
using ::aidl::android::hardware::common::fmq::MQDescriptor;
using ::aidl::android::hardware::common::fmq::SynchronizedReadWrite;

inline constexpr uint32_t kFmqSynchronizedReadWrite = 0x01;
inline constexpr uint32_t kFmqNotFull = 0x01;
inline constexpr uint32_t kFmqNotEmpty = 0x02;

// Self-contained shared-memory FMQ matching AOSP libfmq MessageQueueBase + EventFlag wire protocol.
template <typename T>
class W737Fmq {
public:
    W737Fmq() = default;
    ~W737Fmq() { reset(); }

    W737Fmq(const W737Fmq&) = delete;
    W737Fmq& operator=(const W737Fmq&) = delete;

    bool init(size_t num_elements) {
        reset();
        if (num_elements == 0) {
            return false;
        }
        const size_t ring_bytes = num_elements * sizeof(T);
        const size_t ev_offset = (16U + ring_bytes + 7U) & ~size_t{7};
        const size_t total_min = ev_offset + sizeof(uint32_t);
        const size_t page_sz = static_cast<size_t>(::sysconf(_SC_PAGESIZE));
        const size_t map_bytes = ((total_min + page_sz - 1U) / page_sz) * page_sz;

        int fd = ::memfd_create("w737_audio_fmq", MFD_CLOEXEC);
        if (fd < 0) {
            return false;
        }
        if (::ftruncate(fd, static_cast<off_t>(map_bytes)) != 0) {
            ::close(fd);
            return false;
        }
        void* base = ::mmap(nullptr, map_bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        if (base == MAP_FAILED) {
            ::close(fd);
            return false;
        }
        std::memset(base, 0, map_bytes);

        fd_ = fd;
        base_ = static_cast<uint8_t*>(base);
        map_bytes_ = map_bytes;
        ring_bytes_ = ring_bytes;
        ev_offset_ = ev_offset;

        read_ptr_ = reinterpret_cast<std::atomic<uint64_t>*>(base_ + 0);
        write_ptr_ = reinterpret_cast<std::atomic<uint64_t>*>(base_ + 8);
        ring_ = base_ + 16;
        ev_flag_ = reinterpret_cast<std::atomic<uint32_t>*>(base_ + ev_offset_);
        return true;
    }

    void reset() {
        if (base_ != nullptr) {
            ::munmap(base_, map_bytes_);
            base_ = nullptr;
        }
        if (fd_ >= 0) {
            ::close(fd_);
            fd_ = -1;
        }
        map_bytes_ = 0;
        ring_bytes_ = 0;
        ev_offset_ = 0;
        read_ptr_ = nullptr;
        write_ptr_ = nullptr;
        ring_ = nullptr;
        ev_flag_ = nullptr;
    }

    bool fillDescriptor(MQDescriptor<T, SynchronizedReadWrite>* desc) const {
        if (fd_ < 0 || desc == nullptr) {
            return false;
        }
        int dup_fd = ::fcntl(fd_, F_DUPFD_CLOEXEC, 0);
        if (dup_fd < 0) {
            return false;
        }
        desc->grantors.clear();
        desc->grantors.push_back(GrantorDescriptor{.fdIndex = 0, .offset = 0, .extent = 8});
        desc->grantors.push_back(GrantorDescriptor{.fdIndex = 0, .offset = 8, .extent = 8});
        desc->grantors.push_back(GrantorDescriptor{
                .fdIndex = 0, .offset = 16, .extent = static_cast<int64_t>(ring_bytes_)});
        desc->grantors.push_back(GrantorDescriptor{
                .fdIndex = 0, .offset = static_cast<int32_t>(ev_offset_), .extent = 4});
        desc->handle.fds.clear();
        desc->handle.fds.emplace_back(dup_fd);
        desc->handle.ints.clear();
        desc->quantum = static_cast<int32_t>(sizeof(T));
        desc->flags = static_cast<int32_t>(kFmqSynchronizedReadWrite);
        return true;
    }

    size_t availableToReadBytes() const {
        if (!read_ptr_ || !write_ptr_) {
            return 0;
        }
        const uint64_t wp = write_ptr_->load(std::memory_order_acquire);
        const uint64_t rp = read_ptr_->load(std::memory_order_acquire);
        if (wp < rp || (wp - rp) > ring_bytes_) {
            return 0;
        }
        return static_cast<size_t>(wp - rp);
    }

    size_t availableToWriteBytes() const {
        if (!read_ptr_ || !write_ptr_) {
            return 0;
        }
        const uint64_t wp = write_ptr_->load(std::memory_order_acquire);
        const uint64_t rp = read_ptr_->load(std::memory_order_acquire);
        if (wp < rp || (wp - rp) > ring_bytes_) {
            return 0;
        }
        return ring_bytes_ - static_cast<size_t>(wp - rp);
    }

    bool read(T* out, size_t count) {
        if (!read_ptr_ || !write_ptr_ || !ring_) {
            return false;
        }
        const size_t nbytes = count * sizeof(T);
        if (nbytes == 0) {
            return true;
        }
        const uint64_t wp = write_ptr_->load(std::memory_order_acquire);
        const uint64_t rp = read_ptr_->load(std::memory_order_relaxed);
        if (wp < rp || (wp - rp) < nbytes || (rp % sizeof(T)) != 0 || (wp % sizeof(T)) != 0) {
            return false;
        }
        const size_t off = static_cast<size_t>(rp % ring_bytes_);
        const size_t first = std::min(nbytes, ring_bytes_ - off);
        uint8_t* dst = reinterpret_cast<uint8_t*>(out);
        std::memcpy(dst, ring_ + off, first);
        if (first < nbytes) {
            std::memcpy(dst + first, ring_, nbytes - first);
        }
        read_ptr_->store(rp + nbytes, std::memory_order_release);
        return true;
    }

    bool write(const T* data, size_t count) {
        if (!read_ptr_ || !write_ptr_ || !ring_) {
            return false;
        }
        const size_t nbytes = count * sizeof(T);
        if (nbytes == 0) {
            return true;
        }
        const uint64_t rp = read_ptr_->load(std::memory_order_acquire);
        const uint64_t wp = write_ptr_->load(std::memory_order_relaxed);
        if (wp < rp || (ring_bytes_ - (wp - rp)) < nbytes || (rp % sizeof(T)) != 0 ||
            (wp % sizeof(T)) != 0) {
            return false;
        }
        const size_t off = static_cast<size_t>(wp % ring_bytes_);
        const size_t first = std::min(nbytes, ring_bytes_ - off);
        const uint8_t* src = reinterpret_cast<const uint8_t*>(data);
        std::memcpy(ring_ + off, src, first);
        if (first < nbytes) {
            std::memcpy(ring_, src + first, nbytes - first);
        }
        write_ptr_->store(wp + nbytes, std::memory_order_release);
        return true;
    }

    void wake(uint32_t bitmask) {
        if (!ev_flag_ || bitmask == 0) {
            return;
        }
        const uint32_t old = ev_flag_->fetch_or(bitmask, std::memory_order_seq_cst);
        if ((~old & bitmask) != 0) {
            ::syscall(__NR_futex, ev_flag_, FUTEX_WAKE_BITSET, std::numeric_limits<int>::max(),
                      nullptr, nullptr, bitmask);
        }
    }

    bool readBlocking(T* out, size_t count, const std::atomic<bool>& stop) {
        if (read(out, count)) {
            wake(kFmqNotFull);
            return true;
        }
        while (!stop.load(std::memory_order_seq_cst)) {
            if (!ev_flag_) {
                return false;
            }
            const uint32_t old = ev_flag_->fetch_and(~kFmqNotEmpty, std::memory_order_seq_cst);
            if ((old & kFmqNotEmpty) != 0) {
                if (read(out, count)) {
                    wake(kFmqNotFull);
                    return true;
                }
                continue;
            }
            if (stop.load(std::memory_order_seq_cst)) {
                return false;
            }
            if (read(out, count)) {
                wake(kFmqNotFull);
                return true;
            }
            struct timespec ts{};
            ::clock_gettime(CLOCK_MONOTONIC, &ts);
            ts.tv_nsec += 500'000'000L;
            if (ts.tv_nsec >= 1'000'000'000L) {
                ts.tv_sec += 1;
                ts.tv_nsec -= 1'000'000'000L;
            }
            const uint32_t expected = old & ~kFmqNotEmpty;
            ::syscall(__NR_futex, ev_flag_, FUTEX_WAIT_BITSET, expected, &ts, nullptr, kFmqNotEmpty);
        }
        return false;
    }

    bool writeBlocking(const T* data, size_t count, const std::atomic<bool>& stop) {
        if (write(data, count)) {
            wake(kFmqNotEmpty);
            return true;
        }
        while (!stop.load(std::memory_order_seq_cst)) {
            if (!ev_flag_) {
                return false;
            }
            const uint32_t old = ev_flag_->fetch_and(~kFmqNotFull, std::memory_order_seq_cst);
            if ((old & kFmqNotFull) != 0) {
                if (write(data, count)) {
                    wake(kFmqNotEmpty);
                    return true;
                }
                continue;
            }
            if (stop.load(std::memory_order_seq_cst)) {
                return false;
            }
            if (write(data, count)) {
                wake(kFmqNotEmpty);
                return true;
            }
            struct timespec ts{};
            ::clock_gettime(CLOCK_MONOTONIC, &ts);
            ts.tv_nsec += 500'000'000L;
            if (ts.tv_nsec >= 1'000'000'000L) {
                ts.tv_sec += 1;
                ts.tv_nsec -= 1'000'000'000L;
            }
            const uint32_t expected = old & ~kFmqNotFull;
            ::syscall(__NR_futex, ev_flag_, FUTEX_WAIT_BITSET, expected, &ts, nullptr, kFmqNotFull);
        }
        return false;
    }

private:
    int fd_ = -1;
    uint8_t* base_ = nullptr;
    size_t map_bytes_ = 0;
    size_t ring_bytes_ = 0;
    size_t ev_offset_ = 0;
    std::atomic<uint64_t>* read_ptr_ = nullptr;
    std::atomic<uint64_t>* write_ptr_ = nullptr;
    uint8_t* ring_ = nullptr;
    std::atomic<uint32_t>* ev_flag_ = nullptr;
};

}  // namespace w737
