// SPDX-License-Identifier: Apache-2.0
// Maps a fast message queue that the framework created (AOSP libfmq wire protocol: monotonic byte
// counters, a ring and a futex event flag). system/lib64/libfmq.so is not visible to vendor
// processes. No Android headers here, so the host test can run it.
#pragma once

#include <linux/futex.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <climits>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <map>
#include <string>
#include <type_traits>
#include <vector>

namespace w737::sensors {

constexpr int32_t kFmqSynchronizedReadWrite = 0x01;

// The parts of an AIDL MQDescriptor that matter here. The fds stay owned by the caller.
struct FmqLayout {
    struct Grantor {
        int32_t fd_index;
        int64_t offset;
        int64_t extent;
    };
    std::vector<Grantor> grantors;  // Read counter, write counter, ring, event flag
    std::vector<int> fds;
    int64_t quantum{0};
    int32_t flags{0};
};

template <typename T>
class W737FmqView {
    // For AIDL @FixedSize types. Their unions have user-written copy constructors and destructors, so
    // is_trivially_copyable would reject them although they hold nothing but plain values.
    static_assert(std::is_standard_layout_v<T>, "queue elements are copied as bytes");
    static_assert(std::atomic<uint64_t>::is_always_lock_free && std::atomic<uint32_t>::is_always_lock_free);

  public:
    W737FmqView() = default;
    ~W737FmqView() { reset(); }
    W737FmqView(const W737FmqView&) = delete;
    W737FmqView& operator=(const W737FmqView&) = delete;

    bool attached() const { return ring_ != nullptr; }
    size_t capacity() const { return ring_bytes_ / sizeof(T); }

    // Checks the whole descriptor before touching the shared memory. On failure the view is empty
    // and *error says why.
    bool attach(const FmqLayout& q, bool need_event_flag, bool reset_pointers, std::string* error) {
        reset();
        const auto fail = [&](const std::string& why) {
            reset();
            if (error) *error = why;
            return false;
        };
        if (q.quantum != static_cast<int64_t>(sizeof(T))) {
            return fail("quantum: got " + std::to_string(q.quantum) + ", expected " + std::to_string(sizeof(T)));
        }
        if (q.flags != kFmqSynchronizedReadWrite) return fail("flags: got " + std::to_string(q.flags));
        if (q.grantors.size() < (need_event_flag ? 4u : 3u)) {
            return fail("only " + std::to_string(q.grantors.size()) + " grantors");
        }
        const size_t used = std::min<size_t>(q.grantors.size(), 4);
        const int64_t page = ::sysconf(_SC_PAGESIZE);
        static constexpr int64_t kMinExtent[4] = {8, 8, static_cast<int64_t>(sizeof(T)), 4};
        static constexpr int64_t kAlign[4] = {8, 8, 8, 4};

        struct Range {
            int64_t begin;
            int64_t end;
        };
        std::map<int32_t, Range> ranges;  // By fd index
        for (size_t i = 0; i < used; ++i) {
            const FmqLayout::Grantor& g = q.grantors[i];
            const std::string name = "grantor " + std::to_string(i);
            if (g.fd_index < 0 || static_cast<size_t>(g.fd_index) >= q.fds.size()) return fail(name + ": bad fd index");
            if (g.offset < 0 || g.offset % kAlign[i] != 0) return fail(name + ": bad offset " + std::to_string(g.offset));
            if (g.extent < kMinExtent[i] || g.extent > std::numeric_limits<int64_t>::max() - g.offset) {
                return fail(name + ": bad extent " + std::to_string(g.extent));
            }
            const int64_t begin = g.offset - g.offset % page;
            const int64_t end = g.offset + g.extent;
            const auto [it, added] = ranges.try_emplace(g.fd_index, Range{begin, end});
            if (!added) it->second = {std::min(it->second.begin, begin), std::max(it->second.end, end)};
        }
        if (q.grantors[2].extent % static_cast<int64_t>(sizeof(T)) != 0) return fail("ring is not a whole number of elements");

        std::map<int32_t, uint8_t*> bases;  // Address of each range's begin
        for (const auto& [index, r] : ranges) {
            const int fd = q.fds[static_cast<size_t>(index)];
            struct stat st {};
            // A mapping past the end of the file would raise SIGBUS on first use. ashmem has no size.
            if (::fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && r.end > st.st_size) {
                return fail("queue ends at " + std::to_string(r.end) + " but the file has " + std::to_string(st.st_size) + " bytes");
            }
            const size_t len = static_cast<size_t>(r.end - r.begin);
            void* p = ::mmap(nullptr, len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, static_cast<off_t>(r.begin));
            if (p == MAP_FAILED) return fail(std::string("mmap: ") + std::strerror(errno));
            maps_.push_back({p, len});
            bases[index] = static_cast<uint8_t*>(p);
        }
        const auto at = [&](size_t i) {
            const FmqLayout::Grantor& g = q.grantors[i];
            return bases[g.fd_index] + (g.offset - ranges[g.fd_index].begin);
        };
        read_ptr_ = reinterpret_cast<std::atomic<uint64_t>*>(at(0));
        write_ptr_ = reinterpret_cast<std::atomic<uint64_t>*>(at(1));
        ring_ = at(2);
        ring_bytes_ = static_cast<size_t>(q.grantors[2].extent);
        if (used == 4) ev_flag_ = reinterpret_cast<std::atomic<uint32_t>*>(at(3));
        if (reset_pointers) {
            read_ptr_->store(0, std::memory_order_release);
            write_ptr_->store(0, std::memory_order_release);
            if (ev_flag_) ev_flag_->store(0, std::memory_order_release);
        }
        return true;
    }

    void reset() {
        for (const Mapping& m : maps_) ::munmap(m.addr, m.len);
        maps_.clear();
        read_ptr_ = nullptr;
        write_ptr_ = nullptr;
        ring_ = nullptr;
        ring_bytes_ = 0;
        ev_flag_ = nullptr;
    }

    // All or nothing. False when there is not enough room.
    bool write(const T* data, size_t count) {
        if (!ring_ || count > capacity()) return false;
        const size_t bytes = count * sizeof(T);
        const uint64_t rp = read_ptr_->load(std::memory_order_acquire);
        const uint64_t wp = write_ptr_->load(std::memory_order_relaxed);
        if (!Sane(rp, wp) || ring_bytes_ - (wp - rp) < bytes) return false;
        const size_t off = static_cast<size_t>(wp % ring_bytes_);
        const size_t first = std::min(bytes, ring_bytes_ - off);
        const uint8_t* src = reinterpret_cast<const uint8_t*>(data);
        std::memcpy(ring_ + off, src, first);
        std::memcpy(ring_, src + first, bytes - first);
        write_ptr_->store(wp + bytes, std::memory_order_release);
        return true;
    }

    bool read(T* out, size_t count) {
        if (!ring_ || count > capacity()) return false;
        const size_t bytes = count * sizeof(T);
        const uint64_t wp = write_ptr_->load(std::memory_order_acquire);
        const uint64_t rp = read_ptr_->load(std::memory_order_relaxed);
        if (!Sane(rp, wp) || wp - rp < bytes) return false;
        const size_t off = static_cast<size_t>(rp % ring_bytes_);
        const size_t first = std::min(bytes, ring_bytes_ - off);
        uint8_t* dst = reinterpret_cast<uint8_t*>(out);
        std::memcpy(dst, ring_ + off, first);
        std::memcpy(dst + first, ring_, bytes - first);
        read_ptr_->store(rp + bytes, std::memory_order_release);
        return true;
    }

    // The waiter is another process, so the futex must not be FUTEX_PRIVATE.
    void wake(uint32_t bits) {
        if (!ev_flag_ || bits == 0) return;
        const uint32_t old = ev_flag_->fetch_or(bits, std::memory_order_seq_cst);
        if ((~old & bits) != 0) {
            ::syscall(__NR_futex, ev_flag_, FUTEX_WAKE_BITSET, INT_MAX, nullptr, nullptr, bits);
        }
    }

    // Consumes and returns the bits that were set, or 0 after timeout_ns.
    uint32_t waitBits(uint32_t bits, int64_t timeout_ns) {
        if (!ev_flag_ || bits == 0) return 0;
        // FUTEX_WAIT_BITSET takes an absolute CLOCK_MONOTONIC time
        timespec deadline{};
        ::clock_gettime(CLOCK_MONOTONIC, &deadline);
        timeout_ns = std::max<int64_t>(timeout_ns, 0);
        deadline.tv_sec += static_cast<time_t>(timeout_ns / 1'000'000'000);
        deadline.tv_nsec += static_cast<long>(timeout_ns % 1'000'000'000);
        if (deadline.tv_nsec >= 1'000'000'000) {
            ++deadline.tv_sec;
            deadline.tv_nsec -= 1'000'000'000;
        }
        while (true) {
            const uint32_t old = ev_flag_->fetch_and(~bits, std::memory_order_seq_cst);
            if ((old & bits) != 0) return old & bits;
            const uint32_t cur = old & ~bits;
            if (::syscall(__NR_futex, ev_flag_, FUTEX_WAIT_BITSET, cur, &deadline, nullptr, bits) != 0 &&
                errno != EAGAIN && errno != EINTR) {
                return ev_flag_->fetch_and(~bits, std::memory_order_seq_cst) & bits;
            }
        }
    }

  private:
    struct Mapping {
        void* addr;
        size_t len;
    };

    bool Sane(uint64_t rp, uint64_t wp) const {
        return wp >= rp && wp - rp <= ring_bytes_ && rp % sizeof(T) == 0 && wp % sizeof(T) == 0;
    }

    std::vector<Mapping> maps_;
    std::atomic<uint64_t>* read_ptr_{nullptr};
    std::atomic<uint64_t>* write_ptr_{nullptr};
    uint8_t* ring_{nullptr};
    size_t ring_bytes_{0};
    std::atomic<uint32_t>* ev_flag_{nullptr};
};

}  // namespace w737::sensors
