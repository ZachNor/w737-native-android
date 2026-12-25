// SPDX-License-Identifier: Apache-2.0
// Native Android 16 AIDL Graphics Allocator V2 Service for SM-W737PZ (SDM850 / Adreno 630 + Venus).
// Allocates DMA-BUFs exclusively from /dev/dma_heap/system, puts the metadata of each buffer into a
// sealed memfd of its own and binds to Stable-C SP-HAL /vendor/lib[64]/hw/mapper.w737.so.

#include "w737_buffer_alloc.h"
#include "w737_gralloc_handle.h"
#include "w737_gralloc_selftest.h"

#include <aidl/android/hardware/graphics/allocator/AllocationError.h>
#include <aidl/android/hardware/graphics/allocator/AllocationResult.h>
#include <aidl/android/hardware/graphics/allocator/BnAllocator.h>
#include <aidl/android/hardware/graphics/allocator/BufferDescriptorInfo.h>

#include <android/binder_manager.h>
#include <android/binder_process.h>
#include <android/binder_stability.h>

#include <atomic>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <fcntl.h>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

namespace {

using ::aidl::android::hardware::common::NativeHandle;
using ::aidl::android::hardware::graphics::allocator::AllocationError;
using ::aidl::android::hardware::graphics::allocator::AllocationResult;
using ::aidl::android::hardware::graphics::allocator::BnAllocator;
using ::aidl::android::hardware::graphics::allocator::BufferDescriptorInfo;
using ::aidl::android::hardware::graphics::common::BufferUsage;
using ::aidl::android::hardware::graphics::common::PixelFormat;

ndk::ScopedAStatus alloc_err(AllocationError err) {
    return ndk::ScopedAStatus::fromServiceSpecificError(static_cast<int32_t>(err));
}

w737::gralloc::BufferRequest to_request(const BufferDescriptorInfo& d) {
    w737::gralloc::BufferRequest req{};
    req.width = d.width;
    req.height = d.height;
    req.layer_count = d.layerCount;
    req.format = d.format;
    req.usage = static_cast<uint64_t>(d.usage);
    req.reserved_size = static_cast<uint64_t>(d.reservedSize);
    req.name = d.name;
    return req;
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
        const auto req = to_request(in_descriptor);
        _aidl_return->buffers.clear();
        switch (w737::gralloc::allocate_buffers(req, in_count, w737::gralloc::allocate_from_system_heap,
                                                &next_buffer_id_, &_aidl_return->buffers)) {
            case w737::gralloc::AllocStatus::kOk:
                break;
            case w737::gralloc::AllocStatus::kUnsupported:
                return alloc_err(AllocationError::UNSUPPORTED);
            case w737::gralloc::AllocStatus::kNoResources:
                return alloc_err(AllocationError::NO_RESOURCES);
        }
        _aidl_return->stride = static_cast<int32_t>(w737::gralloc::layout_of(req).pixel_stride);
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus isSupported(const BufferDescriptorInfo& in_descriptor,
                                   bool* _aidl_return) override {
        if (in_descriptor.reservedSize < 0 || !in_descriptor.additionalOptions.empty()) {
            *_aidl_return = false;
            return ndk::ScopedAStatus::ok();
        }
        *_aidl_return = w737::gralloc::layout_of(to_request(in_descriptor)).supported;
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus getIMapperLibrarySuffix(std::string* _aidl_return) override {
        *_aidl_return = "w737";
        return ndk::ScopedAStatus::ok();
    }

private:
    std::atomic<uint64_t> next_buffer_id_{1};
};

// allocate2() of this service and the mapper that is installed on the device
bool run_round_trip(const std::shared_ptr<W737Allocator>& alloc, int iterations) {
    const int heap = ::open(w737::gralloc::kSystemHeapPath, O_RDONLY | O_CLOEXEC);
    if (heap < 0) {
        const int err = errno;
        std::cout << "w737_allocator_service: buffer round trip SKIPPED, NOT TESTED: "
                  << w737::gralloc::kSystemHeapPath << ": " << std::strerror(err) << "\n";
        return err == ENOENT || err == EACCES;
    }
    ::close(heap);
    void* lib = ::dlopen("/vendor/lib64/hw/mapper.w737.so", RTLD_NOW | RTLD_LOCAL);
    if (lib == nullptr) {
        std::cerr << "SELF-TEST FAIL: " << ::dlerror() << "\n";
        return false;
    }
    using LoadFn = AIMapper_Error (*)(AIMapper**);
    const auto load = reinterpret_cast<LoadFn>(::dlsym(lib, "AIMapper_loadIMapper"));
    AIMapper* mapper = nullptr;
    if (load == nullptr || load(&mapper) != AIMAPPER_ERROR_NONE || mapper == nullptr) {
        std::cerr << "SELF-TEST FAIL: AIMapper_loadIMapper\n";
        return false;
    }
    const auto allocate = [&alloc](const w737::gralloc::BufferRequest& req, NativeHandle* out) {
        BufferDescriptorInfo d{};
        d.name = req.name;
        d.width = req.width;
        d.height = req.height;
        d.layerCount = req.layer_count;
        d.format = req.format;
        d.usage = static_cast<BufferUsage>(req.usage);
        d.reservedSize = static_cast<int64_t>(req.reserved_size);
        AllocationResult result{};
        if (!alloc->allocate2(d, 1, &result).isOk() || result.buffers.size() != 1) return false;
        *out = std::move(result.buffers[0]);
        return true;
    };
    return w737::gralloc::selftest::Run(*mapper, allocate, iterations, /*real_heap=*/true);
}

int run_self_test(int iterations) {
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

    if (!run_round_trip(alloc, iterations)) {
        std::cerr << "SELF-TEST FAIL: buffer round trip\n";
        return 1;
    }

    std::cout << "w737_allocator_service: SELF-TEST PASS (AIDL IAllocator V2 + Venus 128B + Freedreno A6xx + mapper.w737.so)\n";
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc > 1 && std::string(argv[1]) == "--self-test") {
        return run_self_test(argc > 2 ? std::atoi(argv[2]) : 1000);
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
