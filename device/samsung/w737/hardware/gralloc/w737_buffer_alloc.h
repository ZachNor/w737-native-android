// SPDX-License-Identifier: Apache-2.0
// Allocation of W737 buffers, without binder: used by the allocator service and by the tests.

#pragma once

#include "w737_gralloc_handle.h"
#include "w737_shared_meta.h"

#include <aidl/android/hardware/common/NativeHandle.h>

#include <array>
#include <atomic>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <fcntl.h>
#include <linux/ioctl.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <utility>
#include <vector>

namespace w737::gralloc {

struct BufferRequest {
    int32_t width{0};
    int32_t height{0};
    int32_t layer_count{1};
    PixelFormat format{PixelFormat::RGBA_8888};
    uint64_t usage{0};
    uint64_t reserved_size{0};
    std::array<uint8_t, 128> name{};
};

enum class AllocStatus { kOk, kUnsupported, kNoResources };

// Returns a DMA-BUF of that many bytes, or an fd of -1.
using DmaHeapFn = ScopedFd (*)(uint64_t size);

// Kernel UAPI <linux/dma-heap.h> struct & ioctl number
struct W737DmaHeapAllocData {
    uint64_t len;
    uint32_t fd;
    uint32_t fd_flags;
    uint64_t heap_flags;
};
#define W737_DMA_HEAP_IOCTL_ALLOC _IOWR('H', 0x0, ::w737::gralloc::W737DmaHeapAllocData)

inline constexpr char kSystemHeapPath[] = "/dev/dma_heap/system";

inline ScopedFd allocate_from_system_heap(uint64_t size) {
    const ScopedFd heap(::open(kSystemHeapPath, O_RDONLY | O_CLOEXEC));
    if (!heap.ok()) return ScopedFd();
    W737DmaHeapAllocData data{};
    data.len = size;
    data.fd_flags = O_RDWR | O_CLOEXEC;
    if (::ioctl(heap.get(), W737_DMA_HEAP_IOCTL_ALLOC, &data) < 0) return ScopedFd();
    return ScopedFd(static_cast<int>(data.fd));
}

inline ResolvedLayout layout_of(const BufferRequest& req) {
    return compute_layout(req.width, req.height, req.layer_count, req.format, req.usage,
                          req.reserved_size);
}

// The ints of the handle, without the fds.
inline std::vector<int32_t> handle_ints(const BufferRequest& req, const ResolvedLayout& layout,
                                        uint64_t buffer_id) {
    W737GrallocHandle wg{};
    wg.unused_fds[0] = -1;
    wg.unused_fds[1] = -1;
    for (uint32_t p = 0; p < 4; ++p) {
        wg.strides[p] = layout.strides[p];
        wg.offsets[p] = layout.offsets[p];
        wg.plane_sizes[p] = layout.plane_sizes[p];
    }
    wg.width = static_cast<uint32_t>(req.width);
    wg.height = static_cast<uint32_t>(req.height);
    wg.drm_format = layout.drm_format;
    wg.use_flags[0] = static_cast<uint32_t>(layout.sanitized_usage & 0xffffffffull);
    wg.use_flags[1] = static_cast<uint32_t>(layout.sanitized_usage >> 32);
    wg.magic = kCrosHandleMagic;
    wg.pixel_stride = layout.pixel_stride;
    wg.droid_format = static_cast<int32_t>(req.format);
    wg.w737_magic = kW737OwnMagic;
    wg.buffer_id_lo = static_cast<uint32_t>(buffer_id & 0xffffffffull);
    wg.buffer_id_hi = static_cast<uint32_t>(buffer_id >> 32);
    wg.alloc_size_lo = static_cast<uint32_t>(layout.total_alloc_size & 0xffffffffull);
    wg.alloc_size_hi = static_cast<uint32_t>(layout.total_alloc_size >> 32);
    wg.meta_offset = layout.meta_offset;
    wg.reserved_size_lo = static_cast<uint32_t>(req.reserved_size & 0xffffffffull);
    wg.reserved_size_hi = static_cast<uint32_t>(req.reserved_size >> 32);
    wg.num_planes = layout.num_planes;
    wg.layer_count = static_cast<uint32_t>(req.layer_count);
    std::array<uint8_t, 128> name = req.name;
    name[127] = '\0';
    std::memcpy(wg.name_words, name.data(), name.size());

    std::vector<int32_t> ints(static_cast<size_t>(kW737HandleNumInts));
    std::memcpy(ints.data(),
                reinterpret_cast<const char*>(&wg) + offsetof(W737GrallocHandle, unused_fds),
                ints.size() * sizeof(int32_t));
    return ints;
}

// Appends nothing to *out unless every buffer is complete.
inline AllocStatus allocate_buffers(const BufferRequest& req, int32_t count, DmaHeapFn heap,
                                    std::atomic<uint64_t>* next_id,
                                    std::vector<::aidl::android::hardware::common::NativeHandle>* out) {
    const ResolvedLayout layout = layout_of(req);
    if (!layout.supported) return AllocStatus::kUnsupported;

    std::vector<::aidl::android::hardware::common::NativeHandle> buffers;
    buffers.reserve(static_cast<size_t>(count));
    for (int32_t i = 0; i < count; ++i) {
        ScopedFd dma_fd = heap(layout.total_alloc_size);
        if (!dma_fd.ok()) return AllocStatus::kNoResources;
        ScopedFd meta_fd = create_shared_meta(req.reserved_size);
        if (!meta_fd.ok()) return AllocStatus::kNoResources;

        ::aidl::android::hardware::common::NativeHandle nh{};
        nh.ints = handle_ints(req, layout, next_id->fetch_add(1, std::memory_order_relaxed));
        nh.fds.reserve(kW737HandleNumFds);
        nh.fds.emplace_back(dma_fd.release());   // data[0]
        nh.fds.emplace_back(meta_fd.release());  // data[1]
        buffers.push_back(std::move(nh));
    }
    for (auto& nh : buffers) out->push_back(std::move(nh));
    return AllocStatus::kOk;
}

}  // namespace w737::gralloc
