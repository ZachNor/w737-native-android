// SPDX-License-Identifier: Apache-2.0
// Minimal Android libhardware shim for /vendor/lib[64]/libhardware.so
// Implements hw_get_module("gralloc") -> "CrOS Gralloc" perform() adapter over
// W737GrallocHandle so Mesa 25.3.6 (freedreno/turnip) extracts exact DMA-BUF
// plane offsets/strides/fourcc without needing Gralloc0/HWC2 legacy .so modules, and the YUV matrix
// and range from the buffer's dataspace.

#include "../gralloc/w737_color_info.h"
#include "../gralloc/w737_gralloc_handle.h"

#include <cerrno>
#include <cstdarg>
#include <cstdint>
#include <cstring>
#include <dlfcn.h>

namespace {

constexpr uint32_t kHardwareModuleTag =
        (static_cast<uint32_t>('H') << 24) |
        (static_cast<uint32_t>('W') << 16) |
        (static_cast<uint32_t>('M') << 8) |
        static_cast<uint32_t>('T');

constexpr int kCrosGrallocDrmGetBufferInfo = 4;
constexpr int kCrosGrallocDrmGetBufferColorInfo = 6;

struct CrosGralloc0BufferInfo {
    uint32_t drm_fourcc;
    int num_fds;
    int fds[4];
    uint64_t modifier;
    int offset[4];
    int stride[4];
};

struct CrosGralloc0BufferColorInfo {
    int32_t dataspace;
    int32_t chroma_siting;
};
static_assert(sizeof(CrosGralloc0BufferColorInfo) == 8, "ABI of u_gralloc_cros_api.c");

struct hw_module_methods_t;
struct android_ycbcr;

struct hw_module_t {
    uint32_t tag;
    uint16_t module_api_version;
    uint16_t hal_api_version;
    const char* id;
    const char* name;
    const char* author;
    hw_module_methods_t* methods;
    void* dso;
    uint64_t reserved[32 - 7];
};

struct gralloc_module_t {
    hw_module_t common;
    int (*registerBuffer)(const gralloc_module_t* module, buffer_handle_t handle);
    int (*unregisterBuffer)(const gralloc_module_t* module, buffer_handle_t handle);
    int (*lock)(const gralloc_module_t* module, buffer_handle_t handle, int usage,
                int l, int t, int w, int h, void** vaddr);
    int (*unlock)(const gralloc_module_t* module, buffer_handle_t handle);
    int (*perform)(const gralloc_module_t* module, int operation, ...);
    int (*lock_ycbcr)(const gralloc_module_t* module, buffer_handle_t handle, int usage,
                      int l, int t, int w, int h, android_ycbcr* ycbcr);
    int (*lockAsync)(const gralloc_module_t* module, buffer_handle_t handle, int usage,
                     int l, int t, int w, int h, void** vaddr, int fenceFd);
    int (*unlockAsync)(const gralloc_module_t* module, buffer_handle_t handle, int* fenceFd);
    int (*lockAsync_ycbcr)(const gralloc_module_t* module, buffer_handle_t handle, int usage,
                            int l, int t, int w, int h, android_ycbcr* ycbcr, int fenceFd);
    int32_t (*validateBufferSize)(const gralloc_module_t* module, buffer_handle_t handle,
                                  uint32_t w, uint32_t h, int32_t format, int usage,
                                  uint32_t stride);
    void (*getTransportSize)(const gralloc_module_t* module, buffer_handle_t handle,
                             uint32_t* outNumFds, uint32_t* outNumInts);
    void* reserved_proc[3];
};

// An error makes Mesa use BT.601 limited. *info is written only on success.
int get_buffer_color_info(buffer_handle_t handle, CrosGralloc0BufferColorInfo* info) {
    const auto* wg = w737::gralloc::from_native_handle(handle);
    int32_t dataspace = 0;
    if (!wg || !info || !w737::gralloc::read_yuv_dataspace(wg, &dataspace)) {
        return -EINVAL;
    }
    info->dataspace = dataspace;
    info->chroma_siting = 2;  // SITED_INTERSTITIAL, as the mapper reports; Mesa's default too
    return 0;
}

int w737_gralloc_perform(const gralloc_module_t* /*module*/, int operation, ...) {
    if (operation != kCrosGrallocDrmGetBufferInfo && operation != kCrosGrallocDrmGetBufferColorInfo) {
        return -EINVAL;
    }
    va_list args;
    va_start(args, operation);
    const buffer_handle_t handle = va_arg(args, buffer_handle_t);
    void* const result = va_arg(args, void*);
    va_end(args);

    if (operation == kCrosGrallocDrmGetBufferColorInfo) {
        return get_buffer_color_info(handle, static_cast<CrosGralloc0BufferColorInfo*>(result));
    }
    auto* info = static_cast<CrosGralloc0BufferInfo*>(result);
    if (!info) {
        return -EINVAL;
    }
    const auto* wg = w737::gralloc::from_native_handle(handle);
    if (!wg) {
        return -EINVAL;
    }

    std::memset(info, 0, sizeof(*info));
    info->drm_fourcc = wg->drm_format;
    info->num_fds = static_cast<int>(wg->num_planes);
    info->modifier = 0;  // DRM_FORMAT_MOD_LINEAR
    for (uint32_t i = 0; i < wg->num_planes && i < 4; ++i) {
        info->fds[i] = wg->dma_fd;
        info->offset[i] = static_cast<int>(wg->offsets[i]);
        info->stride[i] = static_cast<int>(wg->strides[i]);
    }
    return 0;
}

int w737_stub_ok(const gralloc_module_t*, ...) {
    return 0;
}

gralloc_module_t g_cros_gralloc_module = {
    {
        kHardwareModuleTag,
        0x0100,
        0x0000,
        "gralloc",
        "CrOS Gralloc",
        "W737 Native Android",
        nullptr,
        nullptr,
        {},
    },
    nullptr,  // registerBuffer
    nullptr,  // unregisterBuffer
    nullptr,  // lock
    nullptr,  // unlock
    w737_gralloc_perform,
    nullptr,  // lock_ycbcr
    nullptr,  // lockAsync
    nullptr,  // unlockAsync
    nullptr,  // lockAsync_ycbcr
    nullptr,  // validateBufferSize
    nullptr,  // getTransportSize
    {nullptr, nullptr, nullptr},
};

}  // namespace

extern "C" {

__attribute__((visibility("default")))
int hw_get_module_by_class(const char* class_id, const char* /*inst*/,
                           const hw_module_t** module) {
    (void)w737_stub_ok;
    if (!class_id || !module) {
        return -EINVAL;
    }
    if (std::strcmp(class_id, "gralloc") == 0) {
        // Mesa calls dlclose(gralloc_module->common.dso) in destroy(); keep refcount balanced.
        void* dso = ::dlopen("libhardware.so", RTLD_NOW | RTLD_NOLOAD);
        if (dso) {
            g_cros_gralloc_module.common.dso = dso;
        }
        *module = &g_cros_gralloc_module.common;
        return 0;
    }
    *module = nullptr;
    return -ENOENT;
}

__attribute__((visibility("default")))
int hw_get_module(const char* id, const hw_module_t** module) {
    return hw_get_module_by_class(id, nullptr, module);
}

}  // extern "C"
