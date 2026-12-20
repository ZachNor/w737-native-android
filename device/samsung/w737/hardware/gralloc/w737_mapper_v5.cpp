// SPDX-License-Identifier: Apache-2.0
// Native Android 16 Stable-C IMapper V5 SP-HAL (/vendor/lib[64]/hw/mapper.w737.so)
// Strictly LL-NDK clean (libc, libm, libdl, liblog only — zero libcutils / libbinder_ndk).

#define _FILE_OFFSET_BITS 64

#include "w737_gralloc_handle.h"

#include <aidl/android/hardware/graphics/common/BlendMode.h>
#include <aidl/android/hardware/graphics/common/BufferUsage.h>
#include <aidl/android/hardware/graphics/common/ChromaSiting.h>
#include <aidl/android/hardware/graphics/common/Compression.h>
#include <aidl/android/hardware/graphics/common/Cta861_3.h>
#include <aidl/android/hardware/graphics/common/Dataspace.h>
#include <aidl/android/hardware/graphics/common/ExtendableType.h>
#include <aidl/android/hardware/graphics/common/Interlaced.h>
#include <aidl/android/hardware/graphics/common/PixelFormat.h>
#include <aidl/android/hardware/graphics/common/PlaneLayout.h>
#include <aidl/android/hardware/graphics/common/PlaneLayoutComponent.h>
#include <aidl/android/hardware/graphics/common/PlaneLayoutComponentType.h>
#include <aidl/android/hardware/graphics/common/Rect.h>
#include <aidl/android/hardware/graphics/common/Smpte2086.h>
#include <aidl/android/hardware/graphics/common/StandardMetadataType.h>

#include <android/hardware/graphics/mapper/IMapper.h>
#include <android/hardware/graphics/mapper/utils/IMapperMetadataTypes.h>

#include <cerrno>
#include <cstring>
#include <linux/dma-buf.h>
#include <mutex>
#include <optional>
#include <poll.h>
#include <string>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <unordered_map>
#include <vector>

namespace {

using ::aidl::android::hardware::graphics::common::BlendMode;
using ::aidl::android::hardware::graphics::common::BufferUsage;
using ::aidl::android::hardware::graphics::common::ChromaSiting;
using ::aidl::android::hardware::graphics::common::Compression;
using ::aidl::android::hardware::graphics::common::Cta861_3;
using ::aidl::android::hardware::graphics::common::Dataspace;
using ::aidl::android::hardware::graphics::common::ExtendableType;
using ::aidl::android::hardware::graphics::common::Interlaced;
using ::aidl::android::hardware::graphics::common::PixelFormat;
using ::aidl::android::hardware::graphics::common::PlaneLayout;
using ::aidl::android::hardware::graphics::common::PlaneLayoutComponent;
using ::aidl::android::hardware::graphics::common::PlaneLayoutComponentType;
using ::aidl::android::hardware::graphics::common::Rect;
using ::aidl::android::hardware::graphics::common::Smpte2086;
using ::aidl::android::hardware::graphics::common::StandardMetadataType;
using ::android::hardware::graphics::mapper::provideStandardMetadata;
using ::android::hardware::graphics::mapper::StandardMetadata;

constexpr const char* kStdMetaName = "android.hardware.graphics.common.StandardMetadataType";
constexpr const char* kCompressionName = "android.hardware.graphics.common.Compression";
constexpr const char* kInterlacedName = "android.hardware.graphics.common.Interlaced";
constexpr const char* kChromaSitingName = "android.hardware.graphics.common.ChromaSiting";
constexpr const char* kComponentTypeName =
        "android.hardware.graphics.common.PlaneLayoutComponentType";

struct ImportedBuffer {
    native_handle_t* handle{nullptr};
    const w737::gralloc::W737GrallocHandle* wg{nullptr};
    uint64_t alloc_size{0};
    uint64_t reserved_size{0};
    void* meta_map{nullptr};
    size_t meta_map_len{0};
    void* px_map{nullptr};
    size_t px_map_len{0};
    int lock_count{0};
};

std::mutex g_mu;
std::unordered_map<buffer_handle_t, ImportedBuffer> g_buffers;

uint64_t u64_from_halves(uint32_t lo, uint32_t hi) {
    return static_cast<uint64_t>(lo) | (static_cast<uint64_t>(hi) << 32);
}

ExtendableType make_component_type(PlaneLayoutComponentType t) {
    ExtendableType et{};
    et.name = kComponentTypeName;
    et.value = static_cast<int64_t>(t);
    return et;
}

std::vector<PlaneLayout> build_plane_layouts(const w737::gralloc::W737GrallocHandle* wg) {
    std::vector<PlaneLayout> out;
    const PixelFormat fmt = static_cast<PixelFormat>(wg->droid_format);
    const PixelFormat eff = w737::gralloc::resolve_implementation_defined(
            fmt, u64_from_halves(wg->use_flags[0], wg->use_flags[1]));
    const int64_t w = wg->width;
    const int64_t h = wg->height;

    if (eff == PixelFormat::YCBCR_420_888 || eff == PixelFormat::YCRCB_420_SP) {
        PlaneLayout y{};
        y.components = {{make_component_type(PlaneLayoutComponentType::Y), 0, 8}};
        y.offsetInBytes = wg->offsets[0];
        y.sampleIncrementInBits = 8;
        y.strideInBytes = wg->strides[0];
        y.widthInSamples = w;
        y.heightInSamples = h;
        y.totalSizeInBytes = wg->plane_sizes[0];
        y.horizontalSubsampling = 1;
        y.verticalSubsampling = 1;
        out.push_back(std::move(y));

        const bool is_nv21 = (eff == PixelFormat::YCRCB_420_SP);
        PlaneLayout uv{};
        if (is_nv21) {
            uv.components = {
                    {make_component_type(PlaneLayoutComponentType::CR), 0, 8},
                    {make_component_type(PlaneLayoutComponentType::CB), 8, 8},
            };
        } else {
            uv.components = {
                    {make_component_type(PlaneLayoutComponentType::CB), 0, 8},
                    {make_component_type(PlaneLayoutComponentType::CR), 8, 8},
            };
        }
        uv.offsetInBytes = wg->offsets[1];
        uv.sampleIncrementInBits = 16;
        uv.strideInBytes = wg->strides[1];
        uv.widthInSamples = (w + 1) / 2;
        uv.heightInSamples = (h + 1) / 2;
        uv.totalSizeInBytes = wg->plane_sizes[1];
        uv.horizontalSubsampling = 2;
        uv.verticalSubsampling = 2;
        out.push_back(std::move(uv));
        return out;
    }

    if (eff == PixelFormat::YV12) {
        PlaneLayout y{};
        y.components = {{make_component_type(PlaneLayoutComponentType::Y), 0, 8}};
        y.offsetInBytes = wg->offsets[0];
        y.sampleIncrementInBits = 8;
        y.strideInBytes = wg->strides[0];
        y.widthInSamples = w;
        y.heightInSamples = h;
        y.totalSizeInBytes = wg->plane_sizes[0];
        y.horizontalSubsampling = 1;
        y.verticalSubsampling = 1;
        out.push_back(std::move(y));

        for (int i = 1; i <= 2; ++i) {
            PlaneLayout c{};
            c.components = {
                    {make_component_type(i == 1 ? PlaneLayoutComponentType::CR
                                                : PlaneLayoutComponentType::CB),
                     0, 8},
            };
            c.offsetInBytes = wg->offsets[i];
            c.sampleIncrementInBits = 8;
            c.strideInBytes = wg->strides[i];
            c.widthInSamples = (w + 1) / 2;
            c.heightInSamples = (h + 1) / 2;
            c.totalSizeInBytes = wg->plane_sizes[i];
            c.horizontalSubsampling = 2;
            c.verticalSubsampling = 2;
            out.push_back(std::move(c));
        }
        return out;
    }

    if (eff == PixelFormat::YCBCR_P010) {
        PlaneLayout y{};
        y.components = {{make_component_type(PlaneLayoutComponentType::Y), 6, 10}};
        y.offsetInBytes = wg->offsets[0];
        y.sampleIncrementInBits = 16;
        y.strideInBytes = wg->strides[0];
        y.widthInSamples = w;
        y.heightInSamples = h;
        y.totalSizeInBytes = wg->plane_sizes[0];
        y.horizontalSubsampling = 1;
        y.verticalSubsampling = 1;
        out.push_back(std::move(y));

        PlaneLayout uv{};
        uv.components = {
                {make_component_type(PlaneLayoutComponentType::CB), 6, 10},
                {make_component_type(PlaneLayoutComponentType::CR), 22, 10},
        };
        uv.offsetInBytes = wg->offsets[1];
        uv.sampleIncrementInBits = 32;
        uv.strideInBytes = wg->strides[1];
        uv.widthInSamples = (w + 1) / 2;
        uv.heightInSamples = (h + 1) / 2;
        uv.totalSizeInBytes = wg->plane_sizes[1];
        uv.horizontalSubsampling = 2;
        uv.verticalSubsampling = 2;
        out.push_back(std::move(uv));
        return out;
    }

    PlaneLayout p{};
    p.offsetInBytes = wg->offsets[0];
    p.strideInBytes = wg->strides[0];
    p.widthInSamples = w;
    p.heightInSamples = h;
    p.totalSizeInBytes = wg->plane_sizes[0];
    p.horizontalSubsampling = 1;
    p.verticalSubsampling = 1;

    switch (eff) {
        case PixelFormat::RGB_888:
            p.sampleIncrementInBits = 24;
            p.components = {
                    {make_component_type(PlaneLayoutComponentType::R), 0, 8},
                    {make_component_type(PlaneLayoutComponentType::G), 8, 8},
                    {make_component_type(PlaneLayoutComponentType::B), 16, 8},
            };
            break;
        case PixelFormat::RGB_565:
            p.sampleIncrementInBits = 16;
            p.components = {
                    {make_component_type(PlaneLayoutComponentType::B), 0, 5},
                    {make_component_type(PlaneLayoutComponentType::G), 5, 6},
                    {make_component_type(PlaneLayoutComponentType::R), 11, 5},
            };
            break;
        case PixelFormat::BGRA_8888:
            p.sampleIncrementInBits = 32;
            p.components = {
                    {make_component_type(PlaneLayoutComponentType::B), 0, 8},
                    {make_component_type(PlaneLayoutComponentType::G), 8, 8},
                    {make_component_type(PlaneLayoutComponentType::R), 16, 8},
                    {make_component_type(PlaneLayoutComponentType::A), 24, 8},
            };
            break;
        case PixelFormat::RGBA_FP16:
            p.sampleIncrementInBits = 64;
            p.components = {
                    {make_component_type(PlaneLayoutComponentType::R), 0, 16},
                    {make_component_type(PlaneLayoutComponentType::G), 16, 16},
                    {make_component_type(PlaneLayoutComponentType::B), 32, 16},
                    {make_component_type(PlaneLayoutComponentType::A), 48, 16},
            };
            break;
        case PixelFormat::RGBA_1010102:
            p.sampleIncrementInBits = 32;
            p.components = {
                    {make_component_type(PlaneLayoutComponentType::R), 0, 10},
                    {make_component_type(PlaneLayoutComponentType::G), 10, 10},
                    {make_component_type(PlaneLayoutComponentType::B), 20, 10},
                    {make_component_type(PlaneLayoutComponentType::A), 30, 2},
            };
            break;
        case PixelFormat::BLOB:
        case PixelFormat::R_8:
        case PixelFormat::Y8:
            p.sampleIncrementInBits = 8;
            p.components = {{make_component_type(PlaneLayoutComponentType::RAW), 0, 8}};
            break;
        case PixelFormat::RAW16:
        case PixelFormat::Y16:
        case PixelFormat::DEPTH_16:
            p.sampleIncrementInBits = 16;
            p.components = {{make_component_type(PlaneLayoutComponentType::RAW), 0, 16}};
            break;
        case PixelFormat::RGBX_8888:
            p.sampleIncrementInBits = 32;
            p.components = {
                    {make_component_type(PlaneLayoutComponentType::R), 0, 8},
                    {make_component_type(PlaneLayoutComponentType::G), 8, 8},
                    {make_component_type(PlaneLayoutComponentType::B), 16, 8},
            };
            break;
        case PixelFormat::RGBA_8888:
        default:
            p.sampleIncrementInBits = 32;
            p.components = {
                    {make_component_type(PlaneLayoutComponentType::R), 0, 8},
                    {make_component_type(PlaneLayoutComponentType::G), 8, 8},
                    {make_component_type(PlaneLayoutComponentType::B), 16, 8},
                    {make_component_type(PlaneLayoutComponentType::A), 24, 8},
            };
            break;
    }
    out.push_back(std::move(p));
    return out;
}

int32_t get_std_meta_locked(const ImportedBuffer& buf, int64_t std_type, void* dest, size_t dest_sz) {
    const auto* wg = buf.wg;
    const auto* meta = static_cast<const w737::gralloc::W737SharedMeta*>(buf.meta_map);
    const auto st = static_cast<StandardMetadataType>(std_type);

    return provideStandardMetadata(st, dest, dest_sz, [&]<StandardMetadataType T>(auto&& encode) -> int32_t {
        if constexpr (T == StandardMetadataType::BUFFER_ID) {
            return encode(u64_from_halves(wg->buffer_id_lo, wg->buffer_id_hi));
        } else if constexpr (T == StandardMetadataType::NAME) {
            const char* raw_name = reinterpret_cast<const char*>(wg->name_words);
            const size_t nlen = ::strnlen(raw_name, 128);
            return encode(std::string(raw_name, nlen));
        } else if constexpr (T == StandardMetadataType::WIDTH) {
            return encode(static_cast<uint64_t>(wg->width));
        } else if constexpr (T == StandardMetadataType::HEIGHT) {
            return encode(static_cast<uint64_t>(wg->height));
        } else if constexpr (T == StandardMetadataType::LAYER_COUNT) {
            return encode(static_cast<uint64_t>(wg->layer_count));
        } else if constexpr (T == StandardMetadataType::PIXEL_FORMAT_REQUESTED) {
            return encode(static_cast<PixelFormat>(wg->droid_format));
        } else if constexpr (T == StandardMetadataType::PIXEL_FORMAT_FOURCC) {
            return encode(wg->drm_format);
        } else if constexpr (T == StandardMetadataType::PIXEL_FORMAT_MODIFIER) {
            return encode(static_cast<uint64_t>(0));
        } else if constexpr (T == StandardMetadataType::USAGE) {
            return encode(static_cast<BufferUsage>(u64_from_halves(wg->use_flags[0], wg->use_flags[1])));
        } else if constexpr (T == StandardMetadataType::ALLOCATION_SIZE) {
            return encode(buf.alloc_size);
        } else if constexpr (T == StandardMetadataType::PROTECTED_CONTENT) {
            return encode(static_cast<uint64_t>(0));
        } else if constexpr (T == StandardMetadataType::COMPRESSION) {
            return encode(ExtendableType{kCompressionName, static_cast<int64_t>(Compression::NONE)});
        } else if constexpr (T == StandardMetadataType::INTERLACED) {
            return encode(ExtendableType{kInterlacedName, static_cast<int64_t>(Interlaced::NONE)});
        } else if constexpr (T == StandardMetadataType::CHROMA_SITING) {
            const bool is_yuv = (wg->num_planes > 1);
            return encode(ExtendableType{
                    kChromaSitingName,
                    static_cast<int64_t>(is_yuv ? ChromaSiting::SITED_INTERSTITIAL
                                                : ChromaSiting::NONE)});
        } else if constexpr (T == StandardMetadataType::PLANE_LAYOUTS) {
            return encode(build_plane_layouts(wg));
        } else if constexpr (T == StandardMetadataType::CROP) {
            const auto planes = build_plane_layouts(wg);
            std::vector<Rect> crops;
            crops.reserve(planes.size());
            for (const auto& pl : planes) {
                crops.push_back(Rect{0, 0, static_cast<int32_t>(pl.widthInSamples),
                                     static_cast<int32_t>(pl.heightInSamples)});
            }
            return encode(crops);
        } else if constexpr (T == StandardMetadataType::DATASPACE) {
            return encode(meta ? static_cast<Dataspace>(meta->dataspace) : Dataspace::UNKNOWN);
        } else if constexpr (T == StandardMetadataType::BLEND_MODE) {
            return encode(meta ? static_cast<BlendMode>(meta->blend_mode) : BlendMode::INVALID);
        } else if constexpr (T == StandardMetadataType::SMPTE2086) {
            std::optional<Smpte2086> opt;
            if (meta && meta->has_smpte2086) {
                Smpte2086 s{};
                s.primaryRed.x = meta->smpte2086[0];
                s.primaryRed.y = meta->smpte2086[1];
                s.primaryGreen.x = meta->smpte2086[2];
                s.primaryGreen.y = meta->smpte2086[3];
                s.primaryBlue.x = meta->smpte2086[4];
                s.primaryBlue.y = meta->smpte2086[5];
                s.whitePoint.x = meta->smpte2086[6];
                s.whitePoint.y = meta->smpte2086[7];
                s.maxLuminance = meta->smpte2086[8];
                s.minLuminance = meta->smpte2086[9];
                opt = s;
            }
            return encode(opt);
        } else if constexpr (T == StandardMetadataType::CTA861_3) {
            std::optional<Cta861_3> opt;
            if (meta && meta->has_cta861_3) {
                Cta861_3 c{};
                c.maxContentLightLevel = meta->cta861_3[0];
                c.maxFrameAverageLightLevel = meta->cta861_3[1];
                opt = c;
            }
            return encode(opt);
        } else if constexpr (T == StandardMetadataType::SMPTE2094_10 ||
                             T == StandardMetadataType::SMPTE2094_40) {
            return -AIMAPPER_ERROR_UNSUPPORTED;
        } else if constexpr (T == StandardMetadataType::STRIDE) {
            return encode(wg->pixel_stride);
        } else {
            return -AIMAPPER_ERROR_UNSUPPORTED;
        }
    });
}

AIMapper_Error w737_importBuffer(const native_handle_t* handle, buffer_handle_t* outBufferHandle) {
    const auto* raw_wg = w737::gralloc::from_native_handle(handle);
    if (!raw_wg || !outBufferHandle) return AIMAPPER_ERROR_BAD_BUFFER;

    native_handle_t* cloned = native_handle_clone(handle);
    if (!cloned) return AIMAPPER_ERROR_NO_RESOURCES;
    const auto* wg = w737::gralloc::from_native_handle(cloned);
    if (!wg) {
        native_handle_close(cloned);
        native_handle_delete(cloned);
        return AIMAPPER_ERROR_BAD_BUFFER;
    }

    const uint64_t rsz = u64_from_halves(wg->reserved_size_lo, wg->reserved_size_hi);
    const size_t meta_len = static_cast<size_t>(
            w737::gralloc::align_up_u64(sizeof(w737::gralloc::W737SharedMeta) + rsz, 4096ull));
    void* meta_ptr = ::mmap(nullptr, meta_len, PROT_READ | PROT_WRITE, MAP_SHARED, wg->dma_fd,
                            static_cast<off_t>(wg->meta_offset));
    if (meta_ptr == MAP_FAILED) {
        meta_ptr = ::mmap(nullptr, meta_len, PROT_READ, MAP_SHARED, wg->dma_fd,
                          static_cast<off_t>(wg->meta_offset));
    }
    if (meta_ptr == MAP_FAILED) {
        native_handle_close(cloned);
        native_handle_delete(cloned);
        return AIMAPPER_ERROR_NO_RESOURCES;
    }

    ImportedBuffer ent{};
    ent.handle = cloned;
    ent.wg = wg;
    ent.alloc_size = u64_from_halves(wg->alloc_size_lo, wg->alloc_size_hi);
    ent.reserved_size = rsz;
    ent.meta_map = meta_ptr;
    ent.meta_map_len = meta_len;

    {
        std::lock_guard<std::mutex> lk(g_mu);
        g_buffers[cloned] = ent;
    }
    *outBufferHandle = cloned;
    return AIMAPPER_ERROR_NONE;
}

AIMapper_Error w737_freeBuffer(buffer_handle_t buffer) {
    ImportedBuffer ent{};
    {
        std::lock_guard<std::mutex> lk(g_mu);
        auto it = g_buffers.find(buffer);
        if (it == g_buffers.end()) return AIMAPPER_ERROR_BAD_BUFFER;
        ent = it->second;
        g_buffers.erase(it);
    }
    if (ent.px_map && ent.px_map_len > 0) {
        ::munmap(ent.px_map, ent.px_map_len);
    }
    if (ent.meta_map && ent.meta_map_len > 0) {
        ::munmap(ent.meta_map, ent.meta_map_len);
    }
    native_handle_close(ent.handle);
    native_handle_delete(ent.handle);
    return AIMAPPER_ERROR_NONE;
}

AIMapper_Error w737_getTransportSize(buffer_handle_t buffer, uint32_t* outNumFds,
                                     uint32_t* outNumInts) {
    std::lock_guard<std::mutex> lk(g_mu);
    auto it = g_buffers.find(buffer);
    if (it == g_buffers.end() || !outNumFds || !outNumInts) return AIMAPPER_ERROR_BAD_BUFFER;
    *outNumFds = static_cast<uint32_t>(it->second.wg->base.numFds);
    *outNumInts = static_cast<uint32_t>(it->second.wg->base.numInts);
    return AIMAPPER_ERROR_NONE;
}

AIMapper_Error w737_lock(buffer_handle_t buffer, uint64_t cpuUsage, ARect accessRegion,
                         int acquireFence, void** outData) {
    if (acquireFence >= 0) {
        struct pollfd pfd { acquireFence, POLLIN, 0 };
        (void)::poll(&pfd, 1, 3000);
        ::close(acquireFence);
    }
    if (cpuUsage == 0) return AIMAPPER_ERROR_BAD_VALUE;
    if (!outData) return AIMAPPER_ERROR_BAD_VALUE;

    std::lock_guard<std::mutex> lk(g_mu);
    auto it = g_buffers.find(buffer);
    if (it == g_buffers.end()) return AIMAPPER_ERROR_BAD_BUFFER;
    ImportedBuffer& ent = it->second;

    if (accessRegion.left < 0 || accessRegion.top < 0 ||
        accessRegion.right < accessRegion.left || accessRegion.bottom < accessRegion.top ||
        static_cast<uint32_t>(accessRegion.right) > ent.wg->width ||
        static_cast<uint32_t>(accessRegion.bottom) > ent.wg->height) {
        return AIMAPPER_ERROR_BAD_VALUE;
    }

    if (!ent.px_map) {
        const size_t px_len = static_cast<size_t>(ent.wg->meta_offset);
        void* mapped = ::mmap(nullptr, px_len, PROT_READ | PROT_WRITE, MAP_SHARED,
                              ent.wg->dma_fd, 0);
        if (mapped == MAP_FAILED) {
            mapped = ::mmap(nullptr, px_len, PROT_READ, MAP_SHARED, ent.wg->dma_fd, 0);
        }
        if (mapped == MAP_FAILED) {
            return AIMAPPER_ERROR_NO_RESOURCES;
        }
        ent.px_map = mapped;
        ent.px_map_len = px_len;
    }
    ent.lock_count++;

    struct dma_buf_sync sync_arg {};
    sync_arg.flags = DMA_BUF_SYNC_START | DMA_BUF_SYNC_RW;
    (void)::ioctl(ent.wg->dma_fd, DMA_BUF_IOCTL_SYNC, &sync_arg);

    *outData = ent.px_map;
    return AIMAPPER_ERROR_NONE;
}

AIMapper_Error w737_unlock(buffer_handle_t buffer, int* releaseFence) {
    std::lock_guard<std::mutex> lk(g_mu);
    auto it = g_buffers.find(buffer);
    if (it == g_buffers.end() || it->second.lock_count <= 0) return AIMAPPER_ERROR_BAD_BUFFER;
    ImportedBuffer& ent = it->second;

    struct dma_buf_sync sync_arg {};
    sync_arg.flags = DMA_BUF_SYNC_END | DMA_BUF_SYNC_RW;
    (void)::ioctl(ent.wg->dma_fd, DMA_BUF_IOCTL_SYNC, &sync_arg);

    ent.lock_count--;
    if (ent.lock_count == 0 && ent.px_map) {
        ::munmap(ent.px_map, ent.px_map_len);
        ent.px_map = nullptr;
        ent.px_map_len = 0;
    }
    if (releaseFence) *releaseFence = -1;
    return AIMAPPER_ERROR_NONE;
}

AIMapper_Error w737_flushLockedBuffer(buffer_handle_t buffer) {
    std::lock_guard<std::mutex> lk(g_mu);
    auto it = g_buffers.find(buffer);
    if (it == g_buffers.end() || it->second.lock_count <= 0) return AIMAPPER_ERROR_BAD_BUFFER;
    struct dma_buf_sync sync_arg {};
    sync_arg.flags = DMA_BUF_SYNC_END | DMA_BUF_SYNC_RW;
    (void)::ioctl(it->second.wg->dma_fd, DMA_BUF_IOCTL_SYNC, &sync_arg);
    return AIMAPPER_ERROR_NONE;
}

AIMapper_Error w737_rereadLockedBuffer(buffer_handle_t buffer) {
    std::lock_guard<std::mutex> lk(g_mu);
    auto it = g_buffers.find(buffer);
    if (it == g_buffers.end() || it->second.lock_count <= 0) return AIMAPPER_ERROR_BAD_BUFFER;
    struct dma_buf_sync sync_arg {};
    sync_arg.flags = DMA_BUF_SYNC_START | DMA_BUF_SYNC_RW;
    (void)::ioctl(it->second.wg->dma_fd, DMA_BUF_IOCTL_SYNC, &sync_arg);
    return AIMAPPER_ERROR_NONE;
}

int32_t w737_getStandardMetadata(buffer_handle_t buffer, int64_t standardMetadataType,
                                 void* destBuffer, size_t destBufferSize) {
    std::lock_guard<std::mutex> lk(g_mu);
    auto it = g_buffers.find(buffer);
    if (it == g_buffers.end()) return -AIMAPPER_ERROR_BAD_BUFFER;
    return get_std_meta_locked(it->second, standardMetadataType, destBuffer, destBufferSize);
}

int32_t w737_getMetadata(buffer_handle_t buffer, AIMapper_MetadataType metadataType,
                         void* destBuffer, size_t destBufferSize) {
    if (!metadataType.name || std::strcmp(metadataType.name, kStdMetaName) != 0) {
        return -AIMAPPER_ERROR_UNSUPPORTED;
    }
    return w737_getStandardMetadata(buffer, metadataType.value, destBuffer, destBufferSize);
}

AIMapper_Error w737_setStandardMetadata(buffer_handle_t buffer, int64_t standardMetadataType,
                                        const void* metadata, size_t metadataSize) {
    if (!metadata && metadataSize > 0) return AIMAPPER_ERROR_BAD_VALUE;
    std::lock_guard<std::mutex> lk(g_mu);
    auto it = g_buffers.find(buffer);
    if (it == g_buffers.end()) return AIMAPPER_ERROR_BAD_BUFFER;
    auto* meta = static_cast<w737::gralloc::W737SharedMeta*>(it->second.meta_map);
    if (!meta) return AIMAPPER_ERROR_NO_RESOURCES;

    const auto st = static_cast<StandardMetadataType>(standardMetadataType);
    switch (st) {
        case StandardMetadataType::BUFFER_ID:
        case StandardMetadataType::NAME:
        case StandardMetadataType::WIDTH:
        case StandardMetadataType::HEIGHT:
        case StandardMetadataType::LAYER_COUNT:
        case StandardMetadataType::PIXEL_FORMAT_REQUESTED:
        case StandardMetadataType::USAGE:
        case StandardMetadataType::STRIDE:
            return AIMAPPER_ERROR_BAD_VALUE;
        case StandardMetadataType::DATASPACE: {
            auto v = StandardMetadata<StandardMetadataType::DATASPACE>::value::decode(metadata,
                                                                                     metadataSize);
            if (!v.has_value()) return AIMAPPER_ERROR_BAD_VALUE;
            meta->dataspace = static_cast<int32_t>(*v);
            return AIMAPPER_ERROR_NONE;
        }
        case StandardMetadataType::BLEND_MODE: {
            auto v = StandardMetadata<StandardMetadataType::BLEND_MODE>::value::decode(metadata,
                                                                                      metadataSize);
            if (!v.has_value()) return AIMAPPER_ERROR_BAD_VALUE;
            meta->blend_mode = static_cast<int32_t>(*v);
            return AIMAPPER_ERROR_NONE;
        }
        case StandardMetadataType::SMPTE2086: {
            auto v = StandardMetadata<StandardMetadataType::SMPTE2086>::value::decode(metadata,
                                                                                     metadataSize);
            if (!v.has_value()) return AIMAPPER_ERROR_BAD_VALUE;
            if (v->has_value()) {
                meta->has_smpte2086 = 1;
                meta->smpte2086[0] = (*v)->primaryRed.x;
                meta->smpte2086[1] = (*v)->primaryRed.y;
                meta->smpte2086[2] = (*v)->primaryGreen.x;
                meta->smpte2086[3] = (*v)->primaryGreen.y;
                meta->smpte2086[4] = (*v)->primaryBlue.x;
                meta->smpte2086[5] = (*v)->primaryBlue.y;
                meta->smpte2086[6] = (*v)->whitePoint.x;
                meta->smpte2086[7] = (*v)->whitePoint.y;
                meta->smpte2086[8] = (*v)->maxLuminance;
                meta->smpte2086[9] = (*v)->minLuminance;
            } else {
                meta->has_smpte2086 = 0;
            }
            return AIMAPPER_ERROR_NONE;
        }
        case StandardMetadataType::CTA861_3: {
            auto v = StandardMetadata<StandardMetadataType::CTA861_3>::value::decode(metadata,
                                                                                    metadataSize);
            if (!v.has_value()) return AIMAPPER_ERROR_BAD_VALUE;
            if (v->has_value()) {
                meta->has_cta861_3 = 1;
                meta->cta861_3[0] = (*v)->maxContentLightLevel;
                meta->cta861_3[1] = (*v)->maxFrameAverageLightLevel;
            } else {
                meta->has_cta861_3 = 0;
            }
            return AIMAPPER_ERROR_NONE;
        }
        default:
            return AIMAPPER_ERROR_UNSUPPORTED;
    }
}

AIMapper_Error w737_setMetadata(buffer_handle_t buffer, AIMapper_MetadataType metadataType,
                                const void* metadata, size_t metadataSize) {
    if (!metadataType.name || std::strcmp(metadataType.name, kStdMetaName) != 0) {
        return AIMAPPER_ERROR_UNSUPPORTED;
    }
    return w737_setStandardMetadata(buffer, metadataType.value, metadata, metadataSize);
}

constexpr AIMapper_MetadataTypeDescription make_desc(StandardMetadataType t, bool settable) {
    return AIMapper_MetadataTypeDescription{{kStdMetaName, static_cast<int64_t>(t)},
                                            nullptr,
                                            true,
                                            settable,
                                            {}};
}

static const AIMapper_MetadataTypeDescription kSupportedMetadata[] = {
        make_desc(StandardMetadataType::BUFFER_ID, false),
        make_desc(StandardMetadataType::NAME, false),
        make_desc(StandardMetadataType::WIDTH, false),
        make_desc(StandardMetadataType::HEIGHT, false),
        make_desc(StandardMetadataType::LAYER_COUNT, false),
        make_desc(StandardMetadataType::PIXEL_FORMAT_REQUESTED, false),
        make_desc(StandardMetadataType::PIXEL_FORMAT_FOURCC, false),
        make_desc(StandardMetadataType::PIXEL_FORMAT_MODIFIER, false),
        make_desc(StandardMetadataType::USAGE, false),
        make_desc(StandardMetadataType::ALLOCATION_SIZE, false),
        make_desc(StandardMetadataType::PROTECTED_CONTENT, false),
        make_desc(StandardMetadataType::COMPRESSION, false),
        make_desc(StandardMetadataType::INTERLACED, false),
        make_desc(StandardMetadataType::CHROMA_SITING, false),
        make_desc(StandardMetadataType::PLANE_LAYOUTS, false),
        make_desc(StandardMetadataType::CROP, false),
        make_desc(StandardMetadataType::DATASPACE, true),
        make_desc(StandardMetadataType::BLEND_MODE, true),
        make_desc(StandardMetadataType::SMPTE2086, true),
        make_desc(StandardMetadataType::CTA861_3, true),
        make_desc(StandardMetadataType::STRIDE, false),
};

AIMapper_Error w737_listSupportedMetadataTypes(
        const AIMapper_MetadataTypeDescription** outDescriptionList,
        size_t* outNumberOfDescriptions) {
    if (!outDescriptionList || !outNumberOfDescriptions) return AIMAPPER_ERROR_BAD_VALUE;
    *outDescriptionList = kSupportedMetadata;
    *outNumberOfDescriptions = sizeof(kSupportedMetadata) / sizeof(kSupportedMetadata[0]);
    return AIMAPPER_ERROR_NONE;
}

void dump_single_locked(const ImportedBuffer& buf, AIMapper_DumpBufferCallback cb, void* ctx) {
    std::vector<uint8_t> tmp(512);
    for (const auto& d : kSupportedMetadata) {
        const int32_t needed =
                get_std_meta_locked(buf, d.metadataType.value, tmp.data(), tmp.size());
        if (needed > static_cast<int32_t>(tmp.size())) {
            tmp.resize(static_cast<size_t>(needed));
            const int32_t sz2 =
                    get_std_meta_locked(buf, d.metadataType.value, tmp.data(), tmp.size());
            if (sz2 > 0) cb(ctx, d.metadataType, tmp.data(), static_cast<size_t>(sz2));
        } else if (needed >= 0) {
            cb(ctx, d.metadataType, tmp.data(), static_cast<size_t>(needed));
        }
    }
}

AIMapper_Error w737_dumpBuffer(buffer_handle_t buffer, AIMapper_DumpBufferCallback dumpBufferCallback,
                               void* context) {
    if (!dumpBufferCallback) return AIMAPPER_ERROR_BAD_VALUE;
    std::lock_guard<std::mutex> lk(g_mu);
    auto it = g_buffers.find(buffer);
    if (it == g_buffers.end()) return AIMAPPER_ERROR_BAD_BUFFER;
    dump_single_locked(it->second, dumpBufferCallback, context);
    return AIMAPPER_ERROR_NONE;
}

AIMapper_Error w737_dumpAllBuffers(AIMapper_BeginDumpBufferCallback beginDumpCallback,
                                   AIMapper_DumpBufferCallback dumpBufferCallback, void* context) {
    if (!beginDumpCallback || !dumpBufferCallback) return AIMAPPER_ERROR_BAD_VALUE;
    std::lock_guard<std::mutex> lk(g_mu);
    for (const auto& kv : g_buffers) {
        beginDumpCallback(context);
        dump_single_locked(kv.second, dumpBufferCallback, context);
    }
    return AIMAPPER_ERROR_NONE;
}

AIMapper_Error w737_getReservedRegion(buffer_handle_t buffer, void** outReservedRegion,
                                      uint64_t* outReservedSize) {
    if (!outReservedRegion || !outReservedSize) return AIMAPPER_ERROR_BAD_VALUE;
    std::lock_guard<std::mutex> lk(g_mu);
    auto it = g_buffers.find(buffer);
    if (it == g_buffers.end()) return AIMAPPER_ERROR_BAD_BUFFER;
    if (it->second.reserved_size == 0) {
        *outReservedRegion = nullptr;
        *outReservedSize = 0;
        return AIMAPPER_ERROR_NONE;
    }
    auto* base = static_cast<uint8_t*>(it->second.meta_map);
    *outReservedRegion = base + sizeof(w737::gralloc::W737SharedMeta);
    *outReservedSize = it->second.reserved_size;
    return AIMAPPER_ERROR_NONE;
}

AIMapper g_w737_mapper = {
        AIMAPPER_VERSION_5,
        {
                w737_importBuffer,
                w737_freeBuffer,
                w737_getTransportSize,
                w737_lock,
                w737_unlock,
                w737_flushLockedBuffer,
                w737_rereadLockedBuffer,
                w737_getMetadata,
                w737_getStandardMetadata,
                w737_setMetadata,
                w737_setStandardMetadata,
                w737_listSupportedMetadataTypes,
                w737_dumpBuffer,
                w737_dumpAllBuffers,
                w737_getReservedRegion,
        },
};

}  // namespace

extern "C" {

__attribute__((visibility("default")))
uint32_t ANDROID_HAL_STABLEC_VERSION = AIMAPPER_VERSION_5;

__attribute__((visibility("default")))
AIMapper_Error AIMapper_loadIMapper(AIMapper** outImplementation) {
    if (!outImplementation) return AIMAPPER_ERROR_BAD_VALUE;
    *outImplementation = &g_w737_mapper;
    return AIMAPPER_ERROR_NONE;
}

}  // extern "C"
