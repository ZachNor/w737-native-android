// SPDX-License-Identifier: Apache-2.0
// Native Android 16 AIDL Graphics Allocator V2 Service for SM-W737PZ (SDM850 / Adreno 630 + Venus).
// Allocates DMA-BUFs exclusively from /dev/dma_heap/system and binds to Stable-C SP-HAL
// /vendor/lib[64]/hw/mapper.w737.so.

#include "w737_gralloc_handle.h"

#include <aidl/android/hardware/graphics/allocator/AllocationError.h>
#include <aidl/android/hardware/graphics/allocator/AllocationResult.h>
#include <aidl/android/hardware/graphics/allocator/BnAllocator.h>
#include <aidl/android/hardware/graphics/allocator/BufferDescriptorInfo.h>
#include <aidl/android/hardware/graphics/common/BlendMode.h>
#include <aidl/android/hardware/graphics/common/Dataspace.h>

#include <android/binder_manager.h>
#include <android/binder_process.h>
#include <android/binder_stability.h>

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <iostream>
#include <linux/ioctl.h>
#include <memory>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <vector>

namespace {

using ::aidl::android::hardware::common::NativeHandle;
using ::aidl::android::hardware::graphics::allocator::AllocationError;
using ::aidl::android::hardware::graphics::allocator::AllocationResult;
using ::aidl::android::hardware::graphics::allocator::BnAllocator;
using ::aidl::android::hardware::graphics::allocator::BufferDescriptorInfo;
using ::aidl::android::hardware::graphics::common::BlendMode;
using ::aidl::android::hardware::graphics::common::BufferUsage;
using ::aidl::android::hardware::graphics::common::Dataspace;
using ::aidl::android::hardware::graphics::common::PixelFormat;

// Kernel UAPI <linux/dma-heap.h> struct & ioctl number
struct W737DmaHeapAllocData {
    uint64_t len;
    uint32_t fd;
    uint32_t fd_flags;
    uint64_t heap_flags;
};
#define W737_DMA_HEAP_IOCTL_ALLOC _IOWR('H', 0x0, W737DmaHeapAllocData)

ndk::ScopedAStatus alloc_err(AllocationError err) {
    return ndk::ScopedAStatus::fromServiceSpecificError(static_cast<int32_t>(err));
}

int allocate_dma_buf(uint64_t size) {
    const int heap_fd = ::open("/dev/dma_heap/system", O_RDONLY | O_CLOEXEC);
    if (heap_fd < 0) {
        return -errno;
    }
    W737DmaHeapAllocData data{};
    data.len = size;
    data.fd_flags = O_RDWR | O_CLOEXEC;
    data.heap_flags = 0;
    const int rc = ::ioctl(heap_fd, W737_DMA_HEAP_IOCTL_ALLOC, &data);
    const int saved_err = errno;
    ::close(heap_fd);
    if (rc < 0) {
        return -saved_err;
    }
    return static_cast<int>(data.fd);
}

bool init_shared_meta(int dmabuf_fd, uint32_t meta_offset) {
    void* p = ::mmap(nullptr, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, dmabuf_fd,
                     static_cast<off_t>(meta_offset));
    if (p == MAP_FAILED) return false;
    auto* meta = static_cast<w737::gralloc::W737SharedMeta*>(p);
    std::memset(meta, 0, sizeof(*meta));
    meta->magic = w737::gralloc::kW737MetaMagic;
    meta->dataspace = static_cast<int32_t>(Dataspace::UNKNOWN);
    meta->blend_mode = static_cast<int32_t>(BlendMode::INVALID);
    ::munmap(p, 4096);
    return true;
}

class W737Allocator : public BnAllocator {
public:
    ndk::ScopedAStatus allocate(const std::vector<uint8_t>& /*in_descriptor*/,
                                int32_t /*in_count*/,
                                AllocationResult* /*_aidl_return*/) override {
        return alloc_err(AllocationError::UNSUPPORTED);
    }

    ndk::ScopedAStatus allocate2(const BufferDescriptorInfo& in_descriptor, int32_t in_count,
                                 AllocationResult* _aidl_return) override {
        if (in_count <= 0 || in_count > 64 || in_descriptor.reservedSize < 0) {
            return alloc_err(AllocationError::BAD_DESCRIPTOR);
        }
        if (!in_descriptor.additionalOptions.empty()) {
            return alloc_err(AllocationError::UNSUPPORTED);
        }
        const auto layout = w737::gralloc::compute_layout(
                in_descriptor.width, in_descriptor.height, in_descriptor.layerCount,
                in_descriptor.format, static_cast<uint64_t>(in_descriptor.usage),
                static_cast<uint64_t>(in_descriptor.reservedSize));
        if (!layout.supported) {
            return alloc_err(AllocationError::UNSUPPORTED);
        }

        _aidl_return->stride = static_cast<int32_t>(layout.pixel_stride);
        _aidl_return->buffers.clear();
        _aidl_return->buffers.reserve(static_cast<size_t>(in_count));

        for (int32_t i = 0; i < in_count; ++i) {
            const int fd = allocate_dma_buf(layout.total_alloc_size);
            if (fd < 0) {
                _aidl_return->buffers.clear();
                return alloc_err(AllocationError::NO_RESOURCES);
            }
            if (!init_shared_meta(fd, layout.meta_offset)) {
                ::close(fd);
                _aidl_return->buffers.clear();
                return alloc_err(AllocationError::NO_RESOURCES);
            }

            w737::gralloc::W737GrallocHandle wg{};
            wg.base.version = static_cast<int>(sizeof(native_handle_t));
            wg.base.numFds = 1;
            wg.base.numInts = w737::gralloc::kW737HandleNumInts;
            wg.dma_fd = fd;
            wg.unused_fds[0] = -1;
            wg.unused_fds[1] = -1;
            wg.unused_fds[2] = -1;
            for (uint32_t p = 0; p < 4; ++p) {
                wg.strides[p] = layout.strides[p];
                wg.offsets[p] = layout.offsets[p];
                wg.plane_sizes[p] = layout.plane_sizes[p];
            }
            wg.width = static_cast<uint32_t>(in_descriptor.width);
            wg.height = static_cast<uint32_t>(in_descriptor.height);
            wg.drm_format = layout.drm_format;
            wg.use_flags[0] = static_cast<uint32_t>(layout.sanitized_usage & 0xffffffffull);
            wg.use_flags[1] = static_cast<uint32_t>(layout.sanitized_usage >> 32);
            wg.magic = w737::gralloc::kCrosHandleMagic;
            wg.pixel_stride = layout.pixel_stride;
            wg.droid_format = static_cast<int32_t>(in_descriptor.format);
            wg.w737_magic = w737::gralloc::kW737OwnMagic;

            const uint64_t bid = next_buffer_id_.fetch_add(1, std::memory_order_relaxed);
            wg.buffer_id_lo = static_cast<uint32_t>(bid & 0xffffffffull);
            wg.buffer_id_hi = static_cast<uint32_t>(bid >> 32);
            wg.alloc_size_lo = static_cast<uint32_t>(layout.total_alloc_size & 0xffffffffull);
            wg.alloc_size_hi = static_cast<uint32_t>(layout.total_alloc_size >> 32);
            wg.meta_offset = layout.meta_offset;
            const uint64_t rsz = static_cast<uint64_t>(in_descriptor.reservedSize);
            wg.reserved_size_lo = static_cast<uint32_t>(rsz & 0xffffffffull);
            wg.reserved_size_hi = static_cast<uint32_t>(rsz >> 32);
            wg.num_planes = layout.num_planes;
            wg.layer_count = static_cast<uint32_t>(in_descriptor.layerCount);

            std::array<uint8_t, 128> safe_name = in_descriptor.name;
            safe_name[127] = '\0';
            std::memcpy(wg.name_words, safe_name.data(), 128);

            NativeHandle nh{};
            nh.fds.emplace_back(fd);
            const auto* raw_ints = reinterpret_cast<const int32_t*>(&wg.unused_fds[0]);
            nh.ints.assign(raw_ints, raw_ints + w737::gralloc::kW737HandleNumInts);
            _aidl_return->buffers.push_back(std::move(nh));
        }
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus isSupported(const BufferDescriptorInfo& in_descriptor,
                                   bool* _aidl_return) override {
        if (in_descriptor.reservedSize < 0 || !in_descriptor.additionalOptions.empty()) {
            *_aidl_return = false;
            return ndk::ScopedAStatus::ok();
        }
        const auto layout = w737::gralloc::compute_layout(
                in_descriptor.width, in_descriptor.height, in_descriptor.layerCount,
                in_descriptor.format, static_cast<uint64_t>(in_descriptor.usage),
                static_cast<uint64_t>(in_descriptor.reservedSize));
        *_aidl_return = layout.supported;
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus getIMapperLibrarySuffix(std::string* _aidl_return) override {
        *_aidl_return = "w737";
        return ndk::ScopedAStatus::ok();
    }

private:
    std::atomic<uint64_t> next_buffer_id_{1};
};

int run_self_test() {
    auto alloc = ndk::SharedRefBase::make<W737Allocator>();
    std::string suffix;
    if (!alloc->getIMapperLibrarySuffix(&suffix).isOk() || suffix != "w737") {
        std::cerr << "SELF-TEST FAIL: mapper suffix\n";
        return 1;
    }

    // 1. NV12 / YCBCR_420_888 128-byte Venus stride alignment
    const auto nv12 = w737::gralloc::compute_layout(
            1920, 1080, 1, PixelFormat::YCBCR_420_888,
            static_cast<uint64_t>(BufferUsage::VIDEO_DECODER), 0);
    if (!nv12.supported || nv12.num_planes != 2 || nv12.strides[0] != 1920u ||
        nv12.drm_format != w737::gralloc::kDrmFormatNv12) {
        std::cerr << "SELF-TEST FAIL: NV12 layout (1920)\n";
        return 1;
    }
    const auto nv12_unaligned = w737::gralloc::compute_layout(
            1280 + 2, 720, 1, PixelFormat::YCBCR_420_888,
            static_cast<uint64_t>(BufferUsage::VIDEO_DECODER), 0);
    if (!nv12_unaligned.supported || (nv12_unaligned.strides[0] % 128u) != 0 ||
        nv12_unaligned.strides[0] != 1408u) {
        std::cerr << "SELF-TEST FAIL: NV12 128B alignment\n";
        return 1;
    }

    // 2. RGBA camera usage sanitization + isSupported PROTECTED rejection
    const auto rgba = w737::gralloc::compute_layout(
            2160, 1440, 1, PixelFormat::RGBA_8888,
            static_cast<uint64_t>(BufferUsage::CAMERA_OUTPUT) |
                    static_cast<uint64_t>(BufferUsage::GPU_RENDER_TARGET),
            256);
    if (!rgba.supported ||
        (rgba.sanitized_usage & static_cast<uint64_t>(BufferUsage::CAMERA_OUTPUT)) != 0 ||
        (rgba.strides[0] % 64u) != 0) {
        std::cerr << "SELF-TEST FAIL: RGBA sanitization / stride\n";
        return 1;
    }

    BufferDescriptorInfo prot_desc{};
    prot_desc.width = 640;
    prot_desc.height = 480;
    prot_desc.layerCount = 1;
    prot_desc.format = PixelFormat::RGBA_8888;
    prot_desc.usage = BufferUsage::PROTECTED;
    bool ok = true;
    if (!alloc->isSupported(prot_desc, &ok).isOk() || ok) {
        std::cerr << "SELF-TEST FAIL: PROTECTED should report unsupported\n";
        return 1;
    }

    // 3. Adreno 630 Freedreno A6xx height & pitch alignment invariants
    const auto taskbar = w737::gralloc::compute_layout(
            2160, 175, 1, PixelFormat::RGBA_8888,
            static_cast<uint64_t>(BufferUsage::GPU_RENDER_TARGET) |
                    static_cast<uint64_t>(BufferUsage::COMPOSER_OVERLAY),
            0);
    if (!taskbar.supported || taskbar.strides[0] != 8640u ||
        taskbar.plane_sizes[0] != 8640u * 176u || taskbar.meta_offset < 8640u * 176u ||
        taskbar.total_alloc_size <= 8640u * 176u) {
        std::cerr << "SELF-TEST FAIL: Taskbar [2160,175] RGBA_8888 alignment\n";
        return 1;
    }

    const auto statusbar = w737::gralloc::compute_layout(
            2160, 42, 1, PixelFormat::RGBA_8888,
            static_cast<uint64_t>(BufferUsage::GPU_RENDER_TARGET) |
                    static_cast<uint64_t>(BufferUsage::COMPOSER_OVERLAY),
            0);
    if (!statusbar.supported || statusbar.strides[0] != 8640u ||
        statusbar.plane_sizes[0] != 8640u * 48u || statusbar.meta_offset < 8640u * 44u) {
        std::cerr << "SELF-TEST FAIL: StatusBar [2160,42] RGBA_8888 alignment\n";
        return 1;
    }

    const auto fp16 = w737::gralloc::compute_layout(
            100, 17, 1, PixelFormat::RGBA_FP16,
            static_cast<uint64_t>(BufferUsage::GPU_TEXTURE), 0);
    if (!fp16.supported || (fp16.strides[0] % 128u) != 0 ||
        fp16.plane_sizes[0] != fp16.strides[0] * 32u) {
        std::cerr << "SELF-TEST FAIL: RGBA_FP16 128B stride / 16-row height\n";
        return 1;
    }

    const auto rgb888 = w737::gralloc::compute_layout(
            100, 17, 1, PixelFormat::RGB_888,
            static_cast<uint64_t>(BufferUsage::GPU_TEXTURE), 0);
    if (!rgb888.supported || (rgb888.strides[0] % 256u) != 0 ||
        rgb888.strides[0] != rgb888.pixel_stride * 3u ||
        rgb888.plane_sizes[0] != rgb888.strides[0] * 32u) {
        std::cerr << "SELF-TEST FAIL: RGB_888 256B stride / 16-row height\n";
        return 1;
    }

    const auto blob = w737::gralloc::compute_layout(
            4096, 1, 1, PixelFormat::BLOB,
            static_cast<uint64_t>(BufferUsage::CPU_READ_OFTEN), 0);
    if (!blob.supported || blob.strides[0] != 4096u || blob.plane_sizes[0] != 4096u) {
        std::cerr << "SELF-TEST FAIL: BLOB 1D layout must remain unaligned\n";
        return 1;
    }

    std::cout << "w737_allocator_service: SELF-TEST PASS (AIDL IAllocator V2 + Venus 128B + Freedreno A6xx + mapper.w737.so)\n";
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc > 1 && std::string(argv[1]) == "--self-test") {
        return run_self_test();
    }

    ABinderProcess_setThreadPoolMaxThreadCount(4);
    ABinderProcess_startThreadPool();

    auto allocator = ndk::SharedRefBase::make<W737Allocator>();
    auto binder = allocator->asBinder();
    AIBinder_markVintfStability(binder.get());
    const binder_status_t st = AServiceManager_addService(
            binder.get(), "android.hardware.graphics.allocator.IAllocator/default");
    if (st != STATUS_OK) {
        std::cerr << "w737_allocator_service: FAILED to register IAllocator/default status="
                  << st << "\n";
        return 1;
    }
    std::cout << "w737_allocator_service: registered android.hardware.graphics.allocator.IAllocator/default\n";
    ABinderProcess_joinThreadPool();
    return 0;
}
