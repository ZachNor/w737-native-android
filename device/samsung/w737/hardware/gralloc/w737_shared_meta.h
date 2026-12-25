// SPDX-License-Identifier: Apache-2.0
// The metadata memfd of a W737 buffer (base.data[1] of W737GrallocHandle): creation by the
// allocator, checks and mapping by the mapper.
//
// Size: W737SharedMeta + reserved region, rounded up to whole pages. Sealed against any change of
// size: a mapping beyond the end of a memfd succeeds and then kills the process with SIGBUS, so the
// mapper must know that the size it has checked cannot change later.

#pragma once

#include "w737_gralloc_handle.h"

#include <aidl/android/hardware/graphics/common/BlendMode.h>
#include <aidl/android/hardware/graphics/common/Dataspace.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#ifndef MFD_NOEXEC_SEAL
#define MFD_NOEXEC_SEAL 0x0008U  // Linux 6.3; also allows sealing
#endif

namespace w737::gralloc {

// F_SEAL_WRITE is left out on purpose: the mapper writes. MFD_NOEXEC_SEAL adds F_SEAL_EXEC, so the
// seals are always compared as a mask.
static constexpr int kSharedMetaSeals = F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_SEAL;

class ScopedFd {
public:
    ScopedFd() = default;
    explicit ScopedFd(int fd) : fd_(fd) {}
    ScopedFd(ScopedFd&& other) noexcept : fd_(other.release()) {}
    ScopedFd& operator=(ScopedFd&& other) noexcept {
        if (this != &other) reset(other.release());
        return *this;
    }
    ~ScopedFd() { reset(); }

    int get() const { return fd_; }
    bool ok() const { return fd_ >= 0; }
    [[nodiscard]] int release() {
        const int fd = fd_;
        fd_ = -1;
        return fd;
    }
    void reset(int fd = -1) {
        if (fd_ >= 0) ::close(fd_);
        fd_ = fd;
    }

private:
    int fd_ = -1;
};

enum class MetaStatus { kOk, kBadBuffer, kNoResources };

struct SharedMetaMapping {
    void* addr{nullptr};
    size_t len{0};
    bool writable{false};

    W737SharedMeta* meta() const { return static_cast<W737SharedMeta*>(addr); }
};

// Bytes in the memfd, 0 if the reserved size cannot be served.
inline size_t shared_meta_length(uint64_t reserved_size) {
    constexpr uint64_t kMax = 0x7fffffffull;
    if (reserved_size > kMax) return 0;
    const uint64_t len = align_up_u64(sizeof(W737SharedMeta) + reserved_size, 4096ull);
    return len <= kMax ? static_cast<size_t>(len) : 0;
}

// The dataspace is read by other processes that do not take part in the locking of this one.
inline void store_dataspace(W737SharedMeta* meta, int32_t dataspace) {
    __atomic_store_n(&meta->dataspace, dataspace, __ATOMIC_RELEASE);
}
inline int32_t load_dataspace(const W737SharedMeta* meta) {
    return __atomic_load_n(&meta->dataspace, __ATOMIC_ACQUIRE);
}

// Seals, type and size. Nothing in the file may be touched before this has returned true.
inline bool check_shared_meta_fd(int fd, uint64_t reserved_size) {
    const size_t len = shared_meta_length(reserved_size);
    if (len == 0) return false;
    const int seals = ::fcntl(fd, F_GET_SEALS);  // fails for everything that is not a memfd
    if (seals < 0 || (seals & kSharedMetaSeals) != kSharedMetaSeals) return false;
    struct stat st {};
    if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) return false;
    return st.st_size >= 0 && static_cast<uint64_t>(st.st_size) == len;
}

inline void unmap_shared_meta(SharedMetaMapping* map) {
    if (map->addr != nullptr) ::munmap(map->addr, map->len);
    *map = {};
}

inline MetaStatus map_shared_meta(int fd, uint64_t reserved_size, SharedMetaMapping* out, bool write = true) {
    if (!check_shared_meta_fd(fd, reserved_size)) return MetaStatus::kBadBuffer;
    SharedMetaMapping map{};
    map.len = shared_meta_length(reserved_size);
    map.writable = write;
    void* p = ::mmap(nullptr, map.len, write ? PROT_READ | PROT_WRITE : PROT_READ, MAP_SHARED, fd, 0);
    if (p == MAP_FAILED && write && (errno == EACCES || errno == EPERM)) {
        map.writable = false;
        p = ::mmap(nullptr, map.len, PROT_READ, MAP_SHARED, fd, 0);
    }
    if (p == MAP_FAILED) return MetaStatus::kNoResources;
    map.addr = p;
    if (__atomic_load_n(&map.meta()->magic, __ATOMIC_ACQUIRE) != kW737MetaMagic) {
        unmap_shared_meta(&map);
        return MetaStatus::kBadBuffer;
    }
    *out = map;
    return MetaStatus::kOk;
}

// Returns a complete, sealed metadata file, or an fd of -1.
inline ScopedFd create_shared_meta(uint64_t reserved_size) {
    using ::aidl::android::hardware::graphics::common::BlendMode;
    using ::aidl::android::hardware::graphics::common::Dataspace;

    const size_t len = shared_meta_length(reserved_size);
    if (len == 0) return ScopedFd();
    ScopedFd fd(::memfd_create("w737-gralloc-meta", MFD_CLOEXEC | MFD_NOEXEC_SEAL));
    if (!fd.ok()) return ScopedFd();
    if (::ftruncate(fd.get(), static_cast<off_t>(len)) != 0) return ScopedFd();
    // Without it, a lack of memory would show up as SIGBUS at the first store.
    int rc;
    do {
        rc = ::fallocate(fd.get(), 0, 0, static_cast<off_t>(len));
    } while (rc != 0 && errno == EINTR);
    if (rc != 0) return ScopedFd();

    void* p = ::mmap(nullptr, len, PROT_READ | PROT_WRITE, MAP_SHARED, fd.get(), 0);
    if (p == MAP_FAILED) return ScopedFd();
    auto* meta = static_cast<W737SharedMeta*>(p);  // the file is all zeros
    meta->blend_mode = static_cast<int32_t>(BlendMode::INVALID);
    store_dataspace(meta, static_cast<int32_t>(Dataspace::UNKNOWN));
    __atomic_store_n(&meta->magic, kW737MetaMagic, __ATOMIC_RELEASE);
    ::munmap(p, len);

    if (::fcntl(fd.get(), F_ADD_SEALS, kSharedMetaSeals) != 0) return ScopedFd();
    if (!check_shared_meta_fd(fd.get(), reserved_size)) return ScopedFd();
    return fd;
}

}  // namespace w737::gralloc
