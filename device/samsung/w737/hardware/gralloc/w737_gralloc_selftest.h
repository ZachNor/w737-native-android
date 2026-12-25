// SPDX-License-Identifier: Apache-2.0
// Checks of the buffer life cycle: allocate -> import -> set/get -> lock -> free.
// Runs against any allocator function and any mapper: in the allocator service (--self-test) with
// allocate2() and the installed mapper.w737.so, in w737_gralloc_test.cpp with the same sources.
// It says nothing about the GPU, the display, Venus or several decoders at once.

#pragma once

#include "w737_buffer_alloc.h"
#include "w737_gralloc_handle.h"
#include "w737_shared_meta.h"

#include <aidl/android/hardware/common/NativeHandle.h>
#include <aidl/android/hardware/graphics/common/BlendMode.h>
#include <aidl/android/hardware/graphics/common/Dataspace.h>
#include <aidl/android/hardware/graphics/common/StandardMetadataType.h>
#include <android/hardware/graphics/mapper/IMapper.h>
#include <android/hardware/graphics/mapper/utils/IMapperMetadataTypes.h>

#include <chrono>
#include <climits>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <functional>
#include <string>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>
#include <vector>

namespace w737::gralloc::selftest {

using ::aidl::android::hardware::common::NativeHandle;
using ::aidl::android::hardware::graphics::common::BlendMode;
using ::aidl::android::hardware::graphics::common::Dataspace;
using ::aidl::android::hardware::graphics::common::StandardMetadataType;
using ::android::hardware::graphics::mapper::StandardMetadata;

using AllocateFn = std::function<bool(const BufferRequest&, NativeHandle*)>;

inline int g_failures = 0;

inline bool Expect(bool ok, const char* what, int line) {
    if (!ok) {
        ++g_failures;
        if (g_failures <= 20) std::fprintf(stderr, "[GRALLOC] FAIL line %d: %s\n", line, what);
    }
    return ok;
}
#define W737_EXPECT(cond) ::w737::gralloc::selftest::Expect((cond), #cond, __LINE__)

inline int OpenFdCount() {
    DIR* dir = ::opendir("/proc/self/fd");
    if (dir == nullptr) return -1;
    int n = -1;  // the fd of the directory itself
    while (const dirent* e = ::readdir(dir)) n += e->d_name[0] != '.';
    ::closedir(dir);
    return n;
}

// Mappings of buffers and of their metadata
inline int BufferMapCount() {
    std::FILE* f = std::fopen("/proc/self/maps", "re");
    if (f == nullptr) return -1;
    int n = 0;
    char line[1024];
    while (std::fgets(line, sizeof(line), f) != nullptr) {
        n += std::strstr(line, "w737-gralloc-meta") != nullptr || std::strstr(line, "dmabuf") != nullptr;
    }
    std::fclose(f);
    return n;
}

inline std::string FdPath(int fd) {
    char link[64];
    char path[PATH_MAX];
    std::snprintf(link, sizeof(link), "/proc/self/fd/%d", fd);
    const ssize_t n = ::readlink(link, path, sizeof(path));
    return n > 0 ? std::string(path, static_cast<size_t>(n)) : std::string();
}

inline bool SameFile(int a, int b) {
    struct stat sa {}, sb {};
    return ::fstat(a, &sa) == 0 && ::fstat(b, &sb) == 0 && sa.st_dev == sb.st_dev && sa.st_ino == sb.st_ino;
}

// A native_handle_t that only borrows the fds, like makeFromAidl() of the platform
class RawHandle {
public:
    RawHandle(const std::vector<int>& fds, const std::vector<int32_t>& ints)
        : handle_(native_handle_create(static_cast<int>(fds.size()), static_cast<int>(ints.size()))) {
        if (handle_ == nullptr) return;
        for (size_t i = 0; i < fds.size(); ++i) handle_->data[i] = fds[i];
        for (size_t i = 0; i < ints.size(); ++i) handle_->data[fds.size() + i] = ints[i];
    }
    explicit RawHandle(const NativeHandle& nh) : RawHandle(Fds(nh), nh.ints) {}
    ~RawHandle() { native_handle_delete(handle_); }
    RawHandle(const RawHandle&) = delete;
    RawHandle& operator=(const RawHandle&) = delete;

    const native_handle_t* get() const { return handle_; }

    static std::vector<int> Fds(const NativeHandle& nh) {
        std::vector<int> fds;
        for (const auto& fd : nh.fds) fds.push_back(fd.get());
        return fds;
    }

private:
    native_handle_t* handle_;
};

inline AIMapper_Error SetDataspace(const AIMapper& m, buffer_handle_t buffer, int32_t dataspace) {
    uint8_t data[256];
    const int32_t n = StandardMetadata<StandardMetadataType::DATASPACE>::value::encode(
            static_cast<Dataspace>(dataspace), data, sizeof(data));
    if (n <= 0 || n > static_cast<int32_t>(sizeof(data))) return AIMAPPER_ERROR_BAD_VALUE;
    return m.v5.setStandardMetadata(buffer, static_cast<int64_t>(StandardMetadataType::DATASPACE), data,
                                    static_cast<size_t>(n));
}

// INT32_MIN if there is none
inline int32_t GetDataspace(const AIMapper& m, buffer_handle_t buffer) {
    uint8_t data[256];
    const int32_t n = m.v5.getStandardMetadata(
            buffer, static_cast<int64_t>(StandardMetadataType::DATASPACE), data, sizeof(data));
    if (n <= 0 || n > static_cast<int32_t>(sizeof(data))) return INT32_MIN;
    const auto v = StandardMetadata<StandardMetadataType::DATASPACE>::value::decode(data, static_cast<size_t>(n));
    return v.has_value() ? static_cast<int32_t>(*v) : INT32_MIN;
}

inline constexpr uint64_t kCpuUsage = 0x33;  // CPU_READ_OFTEN | CPU_WRITE_OFTEN

inline uint8_t* Lock(const AIMapper& m, buffer_handle_t buffer, const BufferRequest& req) {
    void* data = nullptr;
    const ARect whole{0, 0, req.width, req.height};
    const AIMapper_Error e = m.v5.lock(buffer, kCpuUsage, whole, -1, &data);
    return e == AIMAPPER_ERROR_NONE ? static_cast<uint8_t*>(data) : nullptr;
}

inline bool Unlock(const AIMapper& m, buffer_handle_t buffer) {
    int fence = 0;
    return m.v5.unlock(buffer, &fence) == AIMAPPER_ERROR_NONE && fence == -1;
}

inline std::vector<BufferRequest> Requests() {
    const uint64_t cpu = kCpuUsage;
    const uint64_t video = cpu | static_cast<uint64_t>(BufferUsage::VIDEO_DECODER);
    std::vector<BufferRequest> r;
    const auto add = [&r](int32_t w, int32_t h, PixelFormat f, uint64_t usage, uint64_t reserved) {
        BufferRequest q{};
        q.width = w;
        q.height = h;
        q.format = f;
        q.usage = usage;
        q.reserved_size = reserved;
        std::memcpy(q.name.data(), "w737-self-test", 15);
        r.push_back(q);
    };
    add(64, 64, PixelFormat::RGBA_8888, cpu, 0);
    add(1280, 720, PixelFormat::YCBCR_420_888, video, 256);
    add(1, 1, PixelFormat::BLOB, cpu, 0);
    add(1920, 1080, PixelFormat::IMPLEMENTATION_DEFINED, video, 0);
    add(4095, 1, PixelFormat::BLOB, cpu, 256);
    add(640, 480, PixelFormat::YV12, cpu, 5000);
    add(4097, 1, PixelFormat::BLOB, cpu, 5000);
    add(256, 66, PixelFormat::YCBCR_P010, cpu, 0);
    add(100, 17, PixelFormat::RGB_888, cpu, 4016);
    add(65536, 1, PixelFormat::BLOB, cpu, 0);
    add(2160, 42, PixelFormat::RGBA_8888, cpu, 4017);
    return r;
}

// The planes of YV12 must be where Android defines them, for every height: clients that lock() the buffer
// compute the offsets themselves. And Mesa must be able to import each plane.
inline void CheckYv12Layouts() {
    const auto check = [](uint32_t w, uint32_t h) {
        const ResolvedLayout l = compute_layout(static_cast<int32_t>(w), static_cast<int32_t>(h), 1,
                                                PixelFormat::YV12, kCpuUsage, 0);
        const uint64_t stride = l.pixel_stride;
        const uint64_t c_stride = align_up_u64(stride / 2, 16);
        const uint64_t cr = stride * h;
        const uint64_t cb = cr + c_stride * (h / 2);
        bool ok = l.supported && l.num_planes == 3 && l.drm_format == kDrmFormatYvu420 && stride >= w;
        ok &= l.strides[0] == stride && l.strides[1] == c_stride && l.strides[2] == c_stride;
        ok &= l.offsets[0] == 0 && l.offsets[1] == cr && l.offsets[2] == cb;
        ok &= l.plane_sizes[0] == cr && l.plane_sizes[1] == c_stride * (h / 2) && l.plane_sizes[2] == l.plane_sizes[1];
        for (uint32_t p = 0; p < 3; ++p) {
            ok &= l.offsets[p] % 64 == 0 && l.strides[p] % 64 == 0;
            // fdl6_layout(): the size of an import is its offset plus its rows, rounded up to 4.
            const uint64_t rows = align_up_u64(p == 0 ? h : h / 2, 4);
            ok &= l.offsets[p] + l.strides[p] * rows <= l.total_alloc_size;
        }
        // The size from when the heights of the planes were rounded up to 16 and 8, plus the guard page
        const uint64_t padded = stride * align_up_u64(h, 16) + 2 * c_stride * align_up_u64(h / 2, 8);
        ok &= l.meta_offset == align_up_u64(padded, 4096) && l.total_alloc_size == l.meta_offset + 4096ull;
        return ok;
    };
    for (const uint32_t w : {480u, 576u, 720u, 1080u, 3074u}) {
        for (const uint32_t h : {34u, 852u, 854u, 1018u, 1278u}) {
            if (!W737_EXPECT(check(w, h))) std::fprintf(stderr, "[GRALLOC]   YV12 %ux%u\n", w, h);
        }
    }
    const ResolvedLayout l = compute_layout(480, 854, 1, PixelFormat::YV12, kCpuUsage, 0);
    W737_EXPECT(l.offsets[1] == 437248 && l.offsets[2] == 546560);

    // The width counts only through the stride, a multiple of 128: its smallest and largest even width will do.
    uint32_t wrong = 0;
    for (uint32_t stride = 128; stride <= 4096; stride += 128) {
        for (uint32_t h = 2; h <= 4096; h += 2) wrong += (check(stride - 126, h) ? 0 : 1) + (check(stride, h) ? 0 : 1);
    }
    W737_EXPECT(wrong == 0);
}

// The sizes of the DMA-BUF must be those from before the metadata moved out of it.
inline void CheckLayouts() {
    for (const BufferRequest& req : Requests()) {
        const ResolvedLayout l = layout_of(req);
        W737_EXPECT(l.supported);
        const uint64_t before = l.meta_offset + align_up_u64(sizeof(W737SharedMeta) + req.reserved_size, 4096);
        W737_EXPECT(l.total_alloc_size == before && l.total_alloc_size - l.meta_offset >= 4096);
        for (uint32_t p = 0; p < l.num_planes; ++p) {
            W737_EXPECT(l.offsets[p] + l.plane_sizes[p] <= l.meta_offset);
        }
    }
    const auto size = [](int32_t w, int32_t h, PixelFormat f) {
        return compute_layout(w, h, 1, f, 0, 0).total_alloc_size;
    };
    W737_EXPECT(size(1, 1, PixelFormat::BLOB) == 8192 && size(4096, 1, PixelFormat::BLOB) == 8192);
    W737_EXPECT(size(4097, 1, PixelFormat::BLOB) == 12288);
    W737_EXPECT(size(1280, 720, PixelFormat::YCBCR_420_888) == 1280 * 736 + 1280 * 368 + 4096);
    W737_EXPECT(size(1920, 1080, PixelFormat::YCBCR_420_888) == 1920 * 1088 + 1920 * 544 + 4096);
    W737_EXPECT(size(2160, 1440, PixelFormat::RGBA_8888) == align_up_u64(8640 * 1440, 4096) + 4096);

    // Venus: 128-byte NV12 stride. GPU (freedreno A6xx): pitch, and heights padded to 16 rows.
    const auto layout = [](int32_t w, int32_t h, PixelFormat f, uint64_t usage = 0) {
        return compute_layout(w, h, 1, f, usage, 0);
    };
    const ResolvedLayout nv12 = layout(1920, 1080, PixelFormat::YCBCR_420_888);
    W737_EXPECT(nv12.num_planes == 2 && nv12.strides[0] == 1920 && nv12.drm_format == kDrmFormatNv12);
    W737_EXPECT(layout(1282, 720, PixelFormat::YCBCR_420_888).strides[0] == 1408);
    const ResolvedLayout taskbar = layout(2160, 175, PixelFormat::RGBA_8888);
    W737_EXPECT(taskbar.strides[0] == 8640 && taskbar.plane_sizes[0] == 8640 * 176);
    W737_EXPECT(layout(2160, 42, PixelFormat::RGBA_8888).plane_sizes[0] == 8640 * 48);
    const ResolvedLayout blob = layout(4096, 1, PixelFormat::BLOB);
    W737_EXPECT(blob.strides[0] == 4096 && blob.plane_sizes[0] == 4096);
    constexpr uint64_t kCamera = static_cast<uint64_t>(BufferUsage::CAMERA_OUTPUT);
    W737_EXPECT((layout(2160, 1440, PixelFormat::RGBA_8888, kCamera).sanitized_usage & kCamera) == 0);

    // The byte stride must be whole pixels: clients compute one from the other.
    struct Packed {
        PixelFormat format;
        uint32_t bytes;
        uint32_t pitch;
    };
    static constexpr Packed kPacked[] = {{PixelFormat::RGBA_8888, 4, 64}, {PixelFormat::RGB_888, 3, 256},
                                         {PixelFormat::RGB_565, 2, 64}, {PixelFormat::RGBA_FP16, 8, 128},
                                         {PixelFormat::R_8, 1, 64}, {PixelFormat::RAW16, 2, 64}};
    for (const Packed& p : kPacked) {
        bool ok = true;
        for (int32_t w = 1; w <= 4096; ++w) {
            const ResolvedLayout l = layout(w, 17, p.format);
            const uint32_t need = static_cast<uint32_t>(w) * p.bytes;
            ok &= l.strides[0] == l.pixel_stride * p.bytes && l.strides[0] % p.pitch == 0 && l.strides[0] >= need &&
                  l.strides[0] < need + p.pitch * p.bytes && l.plane_sizes[0] == l.strides[0] * 32;
        }
        W737_EXPECT(ok);
    }
}

inline void RoundTrip(const AIMapper& m, const AllocateFn& allocate, const BufferRequest& req, int seed,
                      bool real_heap) {
    const ResolvedLayout layout = layout_of(req);
    NativeHandle nh{};
    if (!W737_EXPECT(allocate(req, &nh))) return;

    // Order and kind of the two files
    if (!W737_EXPECT(nh.fds.size() == 2 && nh.ints.size() == static_cast<size_t>(kW737HandleNumInts))) return;
    const int dma_fd = nh.fds[0].get();
    const int meta_fd = nh.fds[1].get();
    if (real_heap) W737_EXPECT(FdPath(dma_fd).rfind("/dmabuf:", 0) == 0);
    W737_EXPECT(FdPath(meta_fd).rfind("/memfd:w737-gralloc-meta", 0) == 0);
    W737_EXPECT(::lseek(dma_fd, 0, SEEK_END) == static_cast<off_t>(layout.total_alloc_size));
    W737_EXPECT(check_shared_meta_fd(meta_fd, req.reserved_size));
    W737_EXPECT((::fcntl(meta_fd, F_GET_SEALS) & F_SEAL_WRITE) == 0);
    W737_EXPECT(::ftruncate(meta_fd, 0) != 0 && ::ftruncate(meta_fd, 1 << 20) != 0);
    W737_EXPECT(::fcntl(meta_fd, F_ADD_SEALS, F_SEAL_WRITE) != 0);
    for (const auto& fd : nh.fds) W737_EXPECT((::fcntl(fd.get(), F_GETFD) & FD_CLOEXEC) != 0);

    const RawHandle raw(nh);
    const W737GrallocHandle* wg = from_native_handle(raw.get());
    if (!W737_EXPECT(wg != nullptr)) return;
    W737_EXPECT(wg->dma_fd == dma_fd && wg->meta_fd == meta_fd && wg->base.data[0] == dma_fd);
    W737_EXPECT(wg->meta_offset == layout.meta_offset && wg->offsets[0] == 0 && wg->strides[0] == layout.strides[0]);
    W737_EXPECT(std::strcmp(reinterpret_cast<const char*>(wg->name_words), "w737-self-test") == 0);

    // A pattern in the unused end of the DMA-BUF: neither metadata nor pixels may get there.
    const size_t guard_len = static_cast<size_t>(layout.total_alloc_size - layout.meta_offset);
    void* guard = ::mmap(nullptr, guard_len, PROT_READ | PROT_WRITE, MAP_SHARED, dma_fd,
                         static_cast<off_t>(layout.meta_offset));
    if (!W737_EXPECT(guard != MAP_FAILED)) return;
    std::memset(guard, 0xA5, guard_len);

    buffer_handle_t first = nullptr;
    buffer_handle_t second = nullptr;
    W737_EXPECT(m.v5.importBuffer(raw.get(), &first) == AIMAPPER_ERROR_NONE);

    // Import of a clone, as GraphicBuffer does when it sends a buffer on
    native_handle_t* clone = first != nullptr ? native_handle_clone(first) : nullptr;
    if (W737_EXPECT(clone != nullptr)) {
        W737_EXPECT(clone->numFds == 2 && clone->numInts == kW737HandleNumInts);
        for (int i = 0; i < 2; ++i) {
            W737_EXPECT(clone->data[i] != first->data[i] && SameFile(clone->data[i], raw.get()->data[i]));
            W737_EXPECT((::fcntl(clone->data[i], F_GETFD) & FD_CLOEXEC) != 0);
            W737_EXPECT((::fcntl(first->data[i], F_GETFD) & FD_CLOEXEC) != 0);
        }
        W737_EXPECT(m.v5.importBuffer(clone, &second) == AIMAPPER_ERROR_NONE);
        native_handle_close(clone);
        native_handle_delete(clone);
    }

    if (first != nullptr && second != nullptr) {
        uint32_t fds = 0;
        uint32_t ints = 0;
        W737_EXPECT(m.v5.getTransportSize(first, &fds, &ints) == AIMAPPER_ERROR_NONE);
        W737_EXPECT(fds == 2 && ints == static_cast<uint32_t>(kW737HandleNumInts));

        static constexpr int32_t kDataspaces[] = {0x10c10000, 0x08810000, 0x101, 0x0dc60000, -1};
        const int32_t ds = kDataspaces[seed % 5];
        W737_EXPECT(GetDataspace(m, first) == static_cast<int32_t>(Dataspace::UNKNOWN));
        W737_EXPECT(SetDataspace(m, first, ds) == AIMAPPER_ERROR_NONE);
        W737_EXPECT(GetDataspace(m, first) == ds && GetDataspace(m, second) == ds);

        void* region = nullptr;
        void* region2 = nullptr;
        uint64_t region_len = 0;
        W737_EXPECT(m.v5.getReservedRegion(second, &region2, &region_len) == AIMAPPER_ERROR_NONE);
        W737_EXPECT(m.v5.getReservedRegion(first, &region, &region_len) == AIMAPPER_ERROR_NONE);
        W737_EXPECT(region_len == req.reserved_size && (region != nullptr) == (region_len != 0));
        if (region != nullptr && region2 != nullptr) {
            std::memset(region, seed & 0xff, region_len);
            W737_EXPECT(std::memcmp(region, region2, region_len) == 0);
        }

        // All pixels up to meta_offset, twice at the same time, then once more
        const size_t last = layout.meta_offset - 1;
        uint8_t* px = Lock(m, first, req);
        uint8_t* again = Lock(m, first, req);
        if (W737_EXPECT(px != nullptr && px == again)) {
            px[0] = static_cast<uint8_t>(seed);
            px[last] = static_cast<uint8_t>(seed + 1);
            W737_EXPECT(m.v5.flushLockedBuffer(first) == AIMAPPER_ERROR_NONE);
            W737_EXPECT(m.v5.rereadLockedBuffer(first) == AIMAPPER_ERROR_NONE);
        }
        W737_EXPECT(Unlock(m, first) && Unlock(m, first) && !Unlock(m, first));
        px = Lock(m, second, req);
        if (W737_EXPECT(px != nullptr)) {
            W737_EXPECT(px[0] == static_cast<uint8_t>(seed) && px[last] == static_cast<uint8_t>(seed + 1));
        }
        W737_EXPECT(Unlock(m, second));

        // Locking and the other user do not disturb the metadata
        W737_EXPECT(GetDataspace(m, second) == ds);
        W737_EXPECT(m.v5.freeBuffer(first) == AIMAPPER_ERROR_NONE);
        W737_EXPECT(m.v5.freeBuffer(first) == AIMAPPER_ERROR_BAD_BUFFER);
        W737_EXPECT(GetDataspace(m, second) == ds);
        W737_EXPECT(SetDataspace(m, second, 0) == AIMAPPER_ERROR_NONE && GetDataspace(m, second) == 0);
        first = nullptr;
    }
    if (first != nullptr) m.v5.freeBuffer(first);
    if (second != nullptr) W737_EXPECT(m.v5.freeBuffer(second) == AIMAPPER_ERROR_NONE);

    bool intact = true;
    for (size_t i = 0; i < guard_len; ++i) intact &= static_cast<const uint8_t*>(guard)[i] == 0xA5;
    W737_EXPECT(intact);
    ::munmap(guard, guard_len);
}

// Handles that the mapper must refuse, and a metadata file that it can only read
inline void Rejections(const AIMapper& m, const AllocateFn& allocate) {
    BufferRequest req = Requests()[5];  // 5000 reserved bytes: two pages of metadata
    NativeHandle nh{};
    if (!W737_EXPECT(allocate(req, &nh)) || !W737_EXPECT(nh.fds.size() == 2)) return;
    const int dma_fd = nh.fds[0].get();
    const int meta_fd = nh.fds[1].get();
    const int fds_before = OpenFdCount();
    const int maps_before = BufferMapCount();

    const auto import = [&](const std::vector<int>& fds, const std::vector<int32_t>& ints) {
        const RawHandle raw(fds, ints);
        buffer_handle_t out = nullptr;
        const AIMapper_Error e = m.v5.importBuffer(raw.get(), &out);
        W737_EXPECT((e == AIMAPPER_ERROR_NONE) == (out != nullptr));
        if (out != nullptr) m.v5.freeBuffer(out);
        W737_EXPECT(OpenFdCount() == fds_before && BufferMapCount() == maps_before);
        return e;
    };
    W737_EXPECT(import({dma_fd, meta_fd}, nh.ints) == AIMAPPER_ERROR_NONE);

    // Number and order of the fds
    std::vector<int32_t> old_ints = nh.ints;
    old_ints.insert(old_ints.begin(), -1);
    W737_EXPECT(import({dma_fd}, old_ints) == AIMAPPER_ERROR_BAD_BUFFER);  // the layout with one fd
    W737_EXPECT(import({dma_fd}, nh.ints) == AIMAPPER_ERROR_BAD_BUFFER);
    W737_EXPECT(import({dma_fd, meta_fd, meta_fd}, nh.ints) == AIMAPPER_ERROR_BAD_BUFFER);
    W737_EXPECT(import({}, nh.ints) == AIMAPPER_ERROR_BAD_BUFFER);
    W737_EXPECT(import({meta_fd, dma_fd}, nh.ints) == AIMAPPER_ERROR_BAD_BUFFER);
    W737_EXPECT(import({-1, meta_fd}, nh.ints) == AIMAPPER_ERROR_BAD_BUFFER);
    W737_EXPECT(import({dma_fd, -1}, nh.ints) == AIMAPPER_ERROR_BAD_BUFFER);
    W737_EXPECT(import({dma_fd, 30000}, nh.ints) != AIMAPPER_ERROR_NONE);  // not open
    W737_EXPECT(import({30000, meta_fd}, nh.ints) != AIMAPPER_ERROR_NONE);
    const RawHandle not_imported(nh);
    W737_EXPECT(m.v5.freeBuffer(not_imported.get()) == AIMAPPER_ERROR_BAD_BUFFER);

    // Seals, size, content
    const size_t len = shared_meta_length(req.reserved_size);
    const auto meta_file = [](size_t size, int seals, uint32_t magic) {
        ScopedFd fd(::memfd_create("w737-test-meta", MFD_CLOEXEC | MFD_ALLOW_SEALING));
        W737_EXPECT(fd.ok() && ::ftruncate(fd.get(), static_cast<off_t>(size)) == 0);
        W737_EXPECT(size < 4 || ::pwrite(fd.get(), &magic, 4, 0) == 4);
        W737_EXPECT(seals == 0 || ::fcntl(fd.get(), F_ADD_SEALS, seals) == 0);
        return fd;
    };
    const auto import_meta = [&](const ScopedFd& fd) {
        // fd was opened after fds_before was taken
        const RawHandle raw({dma_fd, fd.get()}, nh.ints);
        buffer_handle_t out = nullptr;
        const AIMapper_Error e = m.v5.importBuffer(raw.get(), &out);
        if (out != nullptr) m.v5.freeBuffer(out);
        W737_EXPECT(OpenFdCount() == fds_before + 1 && BufferMapCount() == maps_before);
        return e;
    };
    constexpr int kAll = kSharedMetaSeals;
    W737_EXPECT(import_meta(meta_file(len, kAll, kW737MetaMagic)) == AIMAPPER_ERROR_NONE);
    W737_EXPECT(import_meta(meta_file(len, kAll | F_SEAL_FUTURE_WRITE, kW737MetaMagic)) == AIMAPPER_ERROR_NONE);
    W737_EXPECT(import_meta(meta_file(len, 0, kW737MetaMagic)) == AIMAPPER_ERROR_BAD_BUFFER);
    W737_EXPECT(import_meta(meta_file(len, kAll & ~F_SEAL_SHRINK, kW737MetaMagic)) == AIMAPPER_ERROR_BAD_BUFFER);
    W737_EXPECT(import_meta(meta_file(len, kAll & ~F_SEAL_GROW, kW737MetaMagic)) == AIMAPPER_ERROR_BAD_BUFFER);
    W737_EXPECT(import_meta(meta_file(len, kAll & ~F_SEAL_SEAL, kW737MetaMagic)) == AIMAPPER_ERROR_BAD_BUFFER);
    for (const size_t bad : {size_t{0}, size_t{4}, size_t{4096}, len - 1, len + 1, len + 4096}) {
        W737_EXPECT(import_meta(meta_file(bad, kAll, kW737MetaMagic)) == AIMAPPER_ERROR_BAD_BUFFER);
    }
    W737_EXPECT(import_meta(meta_file(len, kAll, 0)) == AIMAPPER_ERROR_BAD_BUFFER);
    W737_EXPECT(import_meta(meta_file(len, kAll, kW737MetaMagic + 1)) == AIMAPPER_ERROR_BAD_BUFFER);
    W737_EXPECT(import_meta(ScopedFd(::open("/proc/self/maps", O_RDONLY | O_CLOEXEC))) == AIMAPPER_ERROR_BAD_BUFFER);

    // A reserved size in the handle that does not fit the file, or that overflows
    const size_t lo = (offsetof(W737GrallocHandle, reserved_size_lo) - offsetof(W737GrallocHandle, unused_fds)) / 4;
    const std::vector<std::pair<int32_t, int32_t>> sizes = {{0, 0}, {9000, 0}, {-1, -1}, {-80, -1}, {5000, 1}};
    for (const auto& [low, high] : sizes) {
        std::vector<int32_t> ints = nh.ints;
        ints[lo] = low;
        ints[lo + 1] = high;
        W737_EXPECT(import({dma_fd, meta_fd}, ints) == AIMAPPER_ERROR_BAD_BUFFER);
    }

    // Opened for reading only: usable, but every write is refused instead of crashing
    {
        char path[64];
        std::snprintf(path, sizeof(path), "/proc/self/fd/%d", meta_fd);
        const ScopedFd ro(::open(path, O_RDONLY | O_CLOEXEC));
        W737_EXPECT(ro.ok());
        const RawHandle raw({dma_fd, ro.get()}, nh.ints);
        buffer_handle_t out = nullptr;
        if (W737_EXPECT(m.v5.importBuffer(raw.get(), &out) == AIMAPPER_ERROR_NONE)) {
            void* region = nullptr;
            uint64_t region_len = 0;
            W737_EXPECT(GetDataspace(m, out) == 0);
            W737_EXPECT(SetDataspace(m, out, 0x10c10000) == AIMAPPER_ERROR_NO_RESOURCES);
            W737_EXPECT(GetDataspace(m, out) == 0);
            W737_EXPECT(m.v5.getReservedRegion(out, &region, &region_len) == AIMAPPER_ERROR_NO_RESOURCES);
            W737_EXPECT(Lock(m, out, req) != nullptr && Unlock(m, out));
            W737_EXPECT(m.v5.freeBuffer(out) == AIMAPPER_ERROR_NONE);
        }
    }
    W737_EXPECT(OpenFdCount() == fds_before && BufferMapCount() == maps_before);
}

// Everything above. Prints one line with the result.
inline bool Run(const AIMapper& m, const AllocateFn& allocate, int iterations, bool real_heap) {
    const int failures_before = g_failures;
    const std::vector<BufferRequest> requests = Requests();
    CheckLayouts();
    CheckYv12Layouts();
    RoundTrip(m, allocate, requests[0], 0, real_heap);  // whatever is opened once stays open
    const int fds = OpenFdCount();
    const int maps = BufferMapCount();
    const auto start = std::chrono::steady_clock::now();
    Rejections(m, allocate);
    int done = 0;
    for (; done < iterations && g_failures == failures_before; ++done) {
        RoundTrip(m, allocate, requests[static_cast<size_t>(done) % requests.size()], done, real_heap);
    }
    const int fds_after = OpenFdCount();
    const int maps_after = BufferMapCount();
    W737_EXPECT(iterations > 0 && done == iterations);
    W737_EXPECT(fds > 0 && fds_after == fds);
    W737_EXPECT(maps == 0 && maps_after == 0);
    const long long ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                 std::chrono::steady_clock::now() - start).count();
    const bool ok = g_failures == failures_before;
    std::printf("[GRALLOC] round trip %s: iterations=%d/%d heap=%s open_fds=%d->%d buffer_maps=%d->%d time_ms=%lld\n",
                ok ? "PASS" : "FAIL", done, iterations, real_heap ? "dma-buf" : "memfd", fds, fds_after, maps,
                maps_after, ms);
    std::fflush(stdout);
    return ok;
}

}  // namespace w737::gralloc::selftest
