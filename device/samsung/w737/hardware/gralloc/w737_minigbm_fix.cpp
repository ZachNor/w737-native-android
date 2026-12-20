// SPDX-License-Identifier: Apache-2.0
// Clean source-built minigbm_gbm_mesa W737 gralloc fix library
// Replaces binary-injected v1 libminigbm_gralloc_w737_fix.so + 32B->128B binary patch.
//
// Implements the 3 verified SM-W737PZ (Adreno 630 + Venus SDM850) gralloc invariants:
//   1. 128-byte HW-video linear stride alignment (DRM_FORMAT_NV12 / Venus scanout).
//   2. DMA-BUF mmap + DMA_BUF_IOCTL_SYNC fallback for cros_gralloc_handle (magic 0xabcddcba).
//   3. Clear CAMERA_INPUT|CAMERA_OUTPUT (0xc0) usage retry for RGBA_8888 / RGBX_8888.

#include <cerrno>
#include <cstdint>
#include <cstring>
#include <dlfcn.h>
#include <fcntl.h>
#include <linux/dma-buf.h>
#include <mutex>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <unordered_map>

namespace {

static constexpr uint32_t kCrosHandleMagic = 0xabcddcbau;
static constexpr uint64_t kCameraUsageMask = 0xc0ull;
static constexpr uint32_t kDroidFmtRgba8888 = 1u;
static constexpr uint32_t kDroidFmtRgbx8888 = 2u;
static constexpr uint32_t kDrmFmtAb24 = 0x34324241u;
static constexpr uint32_t kDrmFmtXb24 = 0x34324258u;
static constexpr uint32_t kVenusStrideAlign = 128u;

struct MappedEntry {
    void* base{nullptr};
    size_t size{0};
    int fd{-1};
};

std::mutex g_map_mu;
std::unordered_map<const void*, MappedEntry> g_fallback_maps;

}  // namespace

extern "C" {

// Exported 128-byte stride alignment helper for Qualcomm Venus SDM850 NV12 buffers
__attribute__((visibility("default")))
uint32_t w737_minigbm_align_video_stride(uint32_t width) {
    return (width + (kVenusStrideAlign - 1u)) & ~(kVenusStrideAlign - 1u);
}

// Exported DMA-BUF heap path guard: never use /dev/dma_heap/reserved on SM-W737PZ
__attribute__((visibility("default")))
const char* w737_minigbm_dma_heap_path(void) {
    return "/dev/dma_heap/system";
}

// Fallback DMA-BUF CPU lock with DMA_BUF_IOCTL_SYNC for foreign camera/codec handles
__attribute__((visibility("default")))
int w737_dmabuf_fallback_lock(const void* handle_key, int dma_fd, uint32_t num_planes,
                              const uint32_t* plane_offsets, void** out_addrs) {
    if (!handle_key || dma_fd < 0 || !out_addrs || num_planes == 0 || num_planes > 4) {
        return -EINVAL;
    }
    const off_t sz = ::lseek(dma_fd, 0, SEEK_END);
    if (sz <= 0) return -EINVAL;

    void* ptr = ::mmap(nullptr, static_cast<size_t>(sz), PROT_READ | PROT_WRITE, MAP_SHARED, dma_fd, 0);
    if (ptr == MAP_FAILED) {
        ptr = ::mmap(nullptr, static_cast<size_t>(sz), PROT_READ, MAP_SHARED, dma_fd, 0);
    }
    if (ptr == MAP_FAILED) {
        return -errno;
    }

    dma_buf_sync sync_arg{};
    sync_arg.flags = DMA_BUF_SYNC_START | DMA_BUF_SYNC_RW;
    (void)::ioctl(dma_fd, DMA_BUF_IOCTL_SYNC, &sync_arg);

    {
        std::lock_guard<std::mutex> lk(g_map_mu);
        g_fallback_maps[handle_key] = MappedEntry{ptr, static_cast<size_t>(sz), dma_fd};
    }

    auto* base = static_cast<uint8_t*>(ptr);
    for (uint32_t i = 0; i < num_planes; ++i) {
        const uint32_t off = plane_offsets ? plane_offsets[i] : 0u;
        out_addrs[i] = (off < static_cast<uint32_t>(sz)) ? (base + off) : base;
    }
    return 0;
}

__attribute__((visibility("default")))
int w737_dmabuf_fallback_unlock(const void* handle_key) {
    MappedEntry ent{};
    {
        std::lock_guard<std::mutex> lk(g_map_mu);
        auto it = g_fallback_maps.find(handle_key);
        if (it == g_fallback_maps.end()) return -ENOENT;
        ent = it->second;
        g_fallback_maps.erase(it);
    }
    dma_buf_sync sync_arg{};
    sync_arg.flags = DMA_BUF_SYNC_END | DMA_BUF_SYNC_RW;
    (void)::ioctl(ent.fd, DMA_BUF_IOCTL_SYNC, &sync_arg);
    ::munmap(ent.base, ent.size);
    return 0;
}

// Camera RGBA_8888 / RGBX_8888 usage flag sanitization helper
__attribute__((visibility("default")))
uint64_t w737_sanitize_camera_rgba_usage(uint32_t fmt, uint64_t use_flags) {
    const bool is_rgba = (fmt == kDroidFmtRgba8888 || fmt == kDroidFmtRgbx8888 ||
                          fmt == kDrmFmtAb24 || fmt == kDrmFmtXb24);
    if (is_rgba && (use_flags & kCameraUsageMask) != 0) {
        return use_flags & ~kCameraUsageMask;
    }
    return use_flags;
}

__attribute__((visibility("default")))
int w737_verify_cros_handle_magic(const uint32_t* hwords, uint32_t word_count) {
    if (!hwords || word_count <= 34) return 0;
    return (hwords[29] == kCrosHandleMagic) ? 1 : 0;
}

}  // extern "C"
