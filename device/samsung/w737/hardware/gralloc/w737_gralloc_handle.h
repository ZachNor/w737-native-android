// SPDX-License-Identifier: Apache-2.0
// Shared buffer handle ABI & format layout calculator for W737 Native Android 16 Gralloc
// (AIDL graphics.allocator V2 + Stable-C graphics.mapper V5 + Mesa freedreno/drm_hwcomposer).

#pragma once

#include <aidl/android/hardware/graphics/common/BufferUsage.h>
#include <aidl/android/hardware/graphics/common/PixelFormat.h>
#include <cutils/native_handle.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace w737::gralloc {

using ::aidl::android::hardware::graphics::common::BufferUsage;
using ::aidl::android::hardware::graphics::common::PixelFormat;

static constexpr uint32_t kCrosHandleMagic = 0xabcddcbau;
static constexpr uint32_t kW737OwnMagic = 0x57373530u;  // "W750"
static constexpr uint32_t kW737MetaMagic = 0x4D543757u; // "W7TM"

// DRM FourCC definitions matching <drm/drm_fourcc.h> (little-endian)
constexpr uint32_t fourcc(char a, char b, char c, char d) {
    return static_cast<uint32_t>(static_cast<uint8_t>(a)) |
           (static_cast<uint32_t>(static_cast<uint8_t>(b)) << 8) |
           (static_cast<uint32_t>(static_cast<uint8_t>(c)) << 16) |
           (static_cast<uint32_t>(static_cast<uint8_t>(d)) << 24);
}

static constexpr uint32_t kDrmFormatR8 = fourcc('R', '8', ' ', ' ');
static constexpr uint32_t kDrmFormatR16 = fourcc('R', '1', '6', ' ');
static constexpr uint32_t kDrmFormatRgb565 = fourcc('R', 'G', '1', '6');
static constexpr uint32_t kDrmFormatBgr888 = fourcc('B', 'G', '2', '4');
static constexpr uint32_t kDrmFormatAbgr8888 = fourcc('A', 'B', '2', '4');  // Android RGBA_8888
static constexpr uint32_t kDrmFormatXbgr8888 = fourcc('X', 'B', '2', '4');  // Android RGBX_8888
static constexpr uint32_t kDrmFormatArgb8888 = fourcc('A', 'R', '2', '4');  // Android BGRA_8888
static constexpr uint32_t kDrmFormatAbgr2101010 = fourcc('A', 'B', '3', '0');  // RGBA_1010102
static constexpr uint32_t kDrmFormatAbgr16161616F = fourcc('A', 'B', '4', 'H');  // RGBA_FP16
static constexpr uint32_t kDrmFormatNv12 = fourcc('N', 'V', '1', '2');
static constexpr uint32_t kDrmFormatNv21 = fourcc('N', 'V', '2', '1');
static constexpr uint32_t kDrmFormatYvu420 = fourcc('Y', 'V', '1', '2');
static constexpr uint32_t kDrmFormatYuyv = fourcc('Y', 'U', 'Y', 'V');
static constexpr uint32_t kDrmFormatP010 = fourcc('P', '0', '1', '0');

// NativeHandle with two fds followed by N ints (strictly matching
// sizeof(native_handle_t) + (numFds + numInts) * sizeof(int32_t)).
// The order of the fds is part of the ABI: drm_hwcomposer takes data[0] as the prime fd and uses
// its inode as the key of the framebuffer cache.
struct W737GrallocHandle {
    native_handle_t base;        // base.numFds = kW737HandleNumFds, base.numInts = kW737HandleNumInts
    int32_t dma_fd;              // base.data[0]: DMA-BUF with the pixels
    int32_t meta_fd;             // base.data[1]: sealed memfd with W737SharedMeta + reserved region
    int32_t unused_fds[2];       // -1, -1 (first 2 ints)
    uint32_t strides[4];         // byte stride per plane
    uint32_t offsets[4];         // byte offset per plane
    uint32_t format_modifiers[8];  // 0 = DRM_FORMAT_MOD_LINEAR
    uint32_t width;
    uint32_t height;
    uint32_t drm_format;
    uint32_t use_flags[2];       // low, high 32 bits of BufferUsage
    uint32_t magic;              // kCrosHandleMagic (0xabcddcba)
    uint32_t pixel_stride;
    int32_t droid_format;
    uint32_t w737_magic;         // kW737OwnMagic
    uint32_t buffer_id_lo;
    uint32_t buffer_id_hi;
    uint32_t alloc_size_lo;
    uint32_t alloc_size_hi;
    uint32_t meta_offset;        // end of the pixels in the DMA-BUF; lock() maps this many bytes
    uint32_t reserved_size_lo;
    uint32_t reserved_size_hi;
    uint32_t num_planes;
    uint32_t layer_count;
    uint32_t plane_sizes[4];
    uint32_t name_words[32];     // 128-byte ASCII name
};

static constexpr int kW737HandleNumFds = 2;
static constexpr int kW737HandleNumInts =
        static_cast<int>((sizeof(W737GrallocHandle) - sizeof(native_handle_t)) / sizeof(int32_t)) -
        kW737HandleNumFds;

// Kept in every binary that includes this file. The build refuses a vendor.img in which one of the
// handle users lacks it, i.e. was built from another handle layout. Change it with the layout.
[[gnu::used]] static const char kW737HandleAbiTag[] = "w737-gralloc-handle:2fd:dmabuf+memfd:1";

static_assert(sizeof(native_handle_t) == 12, "Expected 12-byte native_handle_t header");
static_assert((sizeof(W737GrallocHandle) - sizeof(native_handle_t)) % sizeof(int32_t) == 0,
              "Handle payload must be integer multiple of int32");
static_assert(sizeof(W737GrallocHandle) == 308 && kW737HandleNumInts == 72, "Handle size changed");
static_assert(offsetof(W737GrallocHandle, dma_fd) == sizeof(native_handle_t) &&
                      offsetof(W737GrallocHandle, meta_fd) == sizeof(native_handle_t) + 4 &&
                      offsetof(W737GrallocHandle, strides) == 28 &&
                      offsetof(W737GrallocHandle, magic) == 112,
              "Handle fields moved");

// Shared mutable metadata at the start of the memfd (meta_fd), followed by the reserved region.
// It is not in the DMA-BUF: cache maintenance for a device covers the whole DMA-BUF and could drop
// a value that the CPU has just written.
struct W737SharedMeta {
    uint32_t magic;
    int32_t dataspace;
    int32_t blend_mode;
    uint32_t has_smpte2086;
    float smpte2086[10];  // red(x,y), green(x,y), blue(x,y), white(x,y), maxLum, minLum
    uint32_t has_cta861_3;
    float cta861_3[2];    // maxCLL, maxFALL
    uint32_t reserved_pad[3];
};

static_assert(sizeof(W737SharedMeta) % 16 == 0, "Reserved region after W737SharedMeta must stay 16B aligned");
static_assert(sizeof(W737SharedMeta) <= 4096, "Metadata header must fit in 1 page");
static_assert(offsetof(W737SharedMeta, dataspace) == 4 && sizeof(W737SharedMeta::dataspace) == 4 &&
                      __atomic_always_lock_free(sizeof(uint32_t), nullptr),
              "magic and dataspace are accessed with lock-free atomics");

struct ResolvedLayout {
    bool supported{false};
    PixelFormat effective_format{PixelFormat::RGBA_8888};
    uint32_t drm_format{kDrmFormatAbgr8888};
    uint32_t num_planes{1};
    uint32_t pixel_stride{0};
    uint32_t strides[4]{};
    uint32_t offsets[4]{};
    uint32_t plane_sizes[4]{};
    uint32_t total_pixel_bytes{0};
    uint32_t meta_offset{0};
    uint64_t total_alloc_size{0};
    uint64_t sanitized_usage{0};
};

inline uint64_t align_up_u64(uint64_t v, uint64_t a) {
    return (v + (a - 1ull)) & ~(a - 1ull);
}

inline uint32_t align_up_u32(uint32_t v, uint32_t a) {  // a must be a power of two
    return (v + (a - 1u)) & ~(a - 1u);
}

inline uint32_t round_up_to_multiple(uint32_t v, uint32_t m) {
    return (v + (m - 1u)) / m * m;
}

inline uint64_t sanitize_usage(PixelFormat fmt, uint64_t usage) {
    const uint64_t cam_mask = static_cast<uint64_t>(BufferUsage::CAMERA_OUTPUT) |
                              static_cast<uint64_t>(BufferUsage::CAMERA_INPUT) | 0xc0ull;
    if (fmt == PixelFormat::RGBA_8888 || fmt == PixelFormat::RGBX_8888 ||
        fmt == PixelFormat::BGRA_8888) {
        return usage & ~cam_mask;
    }
    return usage;
}

inline PixelFormat resolve_implementation_defined(PixelFormat fmt, uint64_t usage) {
    if (fmt == PixelFormat::YCBCR_420_888) return PixelFormat::YCBCR_420_888;
    if (fmt != PixelFormat::IMPLEMENTATION_DEFINED) return fmt;
    const uint64_t yuv_hints = static_cast<uint64_t>(BufferUsage::VIDEO_ENCODER) |
                               static_cast<uint64_t>(BufferUsage::VIDEO_DECODER) |
                               static_cast<uint64_t>(BufferUsage::CAMERA_OUTPUT) |
                               static_cast<uint64_t>(BufferUsage::CAMERA_INPUT);
    if ((usage & yuv_hints) != 0) {
        return PixelFormat::YCBCR_420_888;
    }
    return PixelFormat::RGBA_8888;
}

inline ResolvedLayout compute_layout(int32_t width, int32_t height, int32_t layer_count,
                                     PixelFormat req_fmt, uint64_t raw_usage,
                                     uint64_t reserved_size) {
    ResolvedLayout out{};
    if (width <= 0 || height <= 0 || layer_count <= 0) return out;
    if ((raw_usage & static_cast<uint64_t>(BufferUsage::PROTECTED)) != 0) return out;

    const PixelFormat eff = resolve_implementation_defined(req_fmt, raw_usage);
    out.effective_format = eff;
    out.sanitized_usage = sanitize_usage(eff, raw_usage);

    const uint32_t w = static_cast<uint32_t>(width);
    const uint32_t h = static_cast<uint32_t>(height);
    // Adreno 630 (Mesa freedreno fd6_layout.c:279-280) aligns linear 2D image heights
    // up to a multiple of 4 (16x4 GMEM blit over-fetch) and rejects DMA-BUF imports in
    // fd6_resource.cc:291 when rsc->layout.size > fd_bo_size(bo). Aligning 2D plane
    // heights to 16 satisfies Freedreno and keeps GPU over-fetch inside the plane.
    const uint32_t aligned_h = align_up_u32(h, 16u);
    const uint64_t lc = static_cast<uint64_t>(layer_count);
    uint64_t layer_bytes = 0;  // a format may ask for more than its planes need

    switch (eff) {
        case PixelFormat::RGBA_8888:
        case PixelFormat::RGBX_8888:
        case PixelFormat::BGRA_8888:
        case PixelFormat::RGBA_1010102: {
            out.drm_format = (eff == PixelFormat::RGBX_8888)
                                     ? kDrmFormatXbgr8888
                                     : ((eff == PixelFormat::BGRA_8888)
                                                ? kDrmFormatArgb8888
                                                : ((eff == PixelFormat::RGBA_1010102)
                                                           ? kDrmFormatAbgr2101010
                                                           : kDrmFormatAbgr8888));
            out.num_planes = 1;
            const uint32_t bpp = 4u;
            const uint32_t stride_bytes = align_up_u32(w * bpp, 64u);
            out.strides[0] = stride_bytes;
            out.offsets[0] = 0;
            out.plane_sizes[0] = stride_bytes * aligned_h;
            out.pixel_stride = stride_bytes / bpp;
            out.supported = true;
            break;
        }
        case PixelFormat::RGB_888: {
            out.drm_format = kDrmFormatBgr888;
            out.num_planes = 1;
            const uint32_t bpp = 3u;
            // 768 = 256 bytes for the GPU and whole pixels of 3 bytes; not a power of two
            const uint32_t stride_bytes = round_up_to_multiple(w * bpp, 768u);
            out.strides[0] = stride_bytes;
            out.offsets[0] = 0;
            out.plane_sizes[0] = stride_bytes * aligned_h;
            out.pixel_stride = stride_bytes / bpp;
            out.supported = true;
            break;
        }
        case PixelFormat::RGB_565: {
            out.drm_format = kDrmFormatRgb565;
            out.num_planes = 1;
            const uint32_t bpp = 2u;
            const uint32_t stride_bytes = align_up_u32(w * bpp, 64u);
            out.strides[0] = stride_bytes;
            out.offsets[0] = 0;
            out.plane_sizes[0] = stride_bytes * aligned_h;
            out.pixel_stride = stride_bytes / bpp;
            out.supported = true;
            break;
        }
        case PixelFormat::RGBA_FP16: {
            out.drm_format = kDrmFormatAbgr16161616F;
            out.num_planes = 1;
            const uint32_t bpp = 8u;
            const uint32_t stride_bytes = align_up_u32(w * bpp, 128u);
            out.strides[0] = stride_bytes;
            out.offsets[0] = 0;
            out.plane_sizes[0] = stride_bytes * aligned_h;
            out.pixel_stride = stride_bytes / bpp;
            out.supported = true;
            break;
        }
        case PixelFormat::BLOB:
            if (h != 1u || lc != 1u) return out;
            out.drm_format = kDrmFormatR8;
            out.num_planes = 1;
            out.strides[0] = w;
            out.offsets[0] = 0;
            out.plane_sizes[0] = w;
            out.pixel_stride = w;
            out.supported = true;
            break;
        case PixelFormat::R_8:
        case PixelFormat::Y8: {
            out.drm_format = kDrmFormatR8;
            out.num_planes = 1;
            const uint32_t stride_bytes = align_up_u32(w, 64u);
            out.strides[0] = stride_bytes;
            out.offsets[0] = 0;
            out.plane_sizes[0] = stride_bytes * aligned_h;
            out.pixel_stride = stride_bytes;
            out.supported = true;
            break;
        }
        case PixelFormat::RAW16:
        case PixelFormat::Y16:
        case PixelFormat::DEPTH_16: {
            out.drm_format = kDrmFormatR16;
            out.num_planes = 1;
            const uint32_t stride_bytes = align_up_u32(w * 2u, 64u);
            out.strides[0] = stride_bytes;
            out.offsets[0] = 0;
            out.plane_sizes[0] = stride_bytes * aligned_h;
            out.pixel_stride = stride_bytes / 2u;
            out.supported = true;
            break;
        }
        case PixelFormat::YCBCR_420_888:
        case PixelFormat::YCRCB_420_SP: {
            // SDM850 Venus hardware codec & display require 128-byte NV12/NV21 stride alignment.
            out.drm_format = (eff == PixelFormat::YCRCB_420_SP) ? kDrmFormatNv21 : kDrmFormatNv12;
            out.num_planes = 2;
            const uint32_t y_stride = align_up_u32(w, 128u);
            const uint32_t y_height = align_up_u32(h, 32u);
            const uint32_t uv_height = align_up_u32((h + 1u) / 2u, 16u);
            out.strides[0] = y_stride;
            out.offsets[0] = 0;
            out.plane_sizes[0] = y_stride * y_height;
            out.strides[1] = y_stride;
            out.offsets[1] = align_up_u32(out.plane_sizes[0], 4096u);
            out.plane_sizes[1] = y_stride * uv_height;
            out.pixel_stride = y_stride;
            out.supported = true;
            break;
        }
        case PixelFormat::YV12: {
            out.drm_format = kDrmFormatYvu420;
            out.num_planes = 3;
            const uint32_t y_stride = align_up_u32(w, 128u);
            const uint32_t c_stride = align_up_u32(y_stride / 2u, 16u);
            const uint32_t c_height = (h + 1u) / 2u;
            // Android defines where the planes are (PixelFormat::YV12): Cr right after stride * height, then Cb.
            // Software decoders write there after lock() without asking for the offsets, so no rows may be
            // added between the planes.
            out.strides[0] = y_stride;
            out.offsets[0] = 0;
            out.plane_sizes[0] = y_stride * h;
            out.strides[1] = c_stride;
            out.offsets[1] = out.plane_sizes[0];
            out.plane_sizes[1] = c_stride * c_height;
            out.strides[2] = c_stride;
            out.offsets[2] = out.offsets[1] + out.plane_sizes[1];
            out.plane_sizes[2] = out.plane_sizes[1];
            // Freedreno wants the rows of every plane padded to 4 inside the buffer. The padding goes to the end.
            layer_bytes = static_cast<uint64_t>(y_stride) * aligned_h +
                          2ull * c_stride * align_up_u32(c_height, 8u);
            out.pixel_stride = y_stride;
            out.supported = true;
            break;
        }
        case PixelFormat::YCBCR_422_I: {
            out.drm_format = kDrmFormatYuyv;
            out.num_planes = 1;
            const uint32_t stride_bytes = align_up_u32(w * 2u, 64u);
            out.strides[0] = stride_bytes;
            out.offsets[0] = 0;
            out.plane_sizes[0] = stride_bytes * aligned_h;
            out.pixel_stride = stride_bytes / 2u;
            out.supported = true;
            break;
        }
        case PixelFormat::YCBCR_P010: {
            out.drm_format = kDrmFormatP010;
            out.num_planes = 2;
            const uint32_t y_stride = align_up_u32(w * 2u, 128u);
            const uint32_t y_height = align_up_u32(h, 16u);
            const uint32_t uv_height = align_up_u32((h + 1u) / 2u, 8u);
            out.strides[0] = y_stride;
            out.offsets[0] = 0;
            out.plane_sizes[0] = y_stride * y_height;
            out.strides[1] = y_stride;
            out.offsets[1] = align_up_u32(out.plane_sizes[0], 4096u);
            out.plane_sizes[1] = y_stride * uv_height;
            out.pixel_stride = y_stride / 2u;
            out.supported = true;
            break;
        }
        default:
            return out;
    }

    for (uint32_t i = 0; i < out.num_planes; ++i) {
        layer_bytes = std::max(layer_bytes,
                               static_cast<uint64_t>(out.offsets[i]) + out.plane_sizes[i]);
    }
    const uint64_t total_px = align_up_u64(layer_bytes * lc, 4096ull);
    if (total_px > 0x7fffffffULL) {
        out.supported = false;
        return out;
    }
    out.total_pixel_bytes = static_cast<uint32_t>(total_px);
    out.meta_offset = out.total_pixel_bytes;
    // Unused guard of at least one page, where the metadata used to be. Must stay: Mesa refuses to
    // import some BLOB sizes without it, and it is the only reserve for reads past the last plane.
    const uint64_t guard = align_up_u64(sizeof(W737SharedMeta) + reserved_size, 4096ull);
    out.total_alloc_size = static_cast<uint64_t>(out.meta_offset) + guard;
    return out;
}

inline const W737GrallocHandle* from_native_handle(const native_handle_t* h) {
    if (!h) return nullptr;
    if (h->version != static_cast<int>(sizeof(native_handle_t))) return nullptr;
    if (h->numFds != kW737HandleNumFds || h->numInts != kW737HandleNumInts) return nullptr;
    const auto* wg = reinterpret_cast<const W737GrallocHandle*>(h);
    if (wg->magic != kCrosHandleMagic || wg->w737_magic != kW737OwnMagic) return nullptr;
    if (wg->dma_fd < 0 || wg->meta_fd < 0) return nullptr;
    if (wg->num_planes == 0 || wg->num_planes > 4) return nullptr;
    return wg;
}

}  // namespace w737::gralloc
