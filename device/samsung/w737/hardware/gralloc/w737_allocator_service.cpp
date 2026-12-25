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
        std::cerr << "SELF-TEST FAIL: " << w737::gralloc::kSystemHeapPath << ": " << std::strerror(errno) << "\n";
        return false;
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

    w737::gralloc::selftest::CheckLayouts();  // also run by CI, on the host and in QEMU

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

    const bool round_trip = run_round_trip(alloc, iterations);
    if (!round_trip || w737::gralloc::selftest::g_failures != 0) {
        std::cerr << "SELF-TEST FAIL: " << (round_trip ? "layouts" : "buffer round trip") << "\n";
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
