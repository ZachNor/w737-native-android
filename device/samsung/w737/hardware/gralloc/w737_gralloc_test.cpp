// SPDX-License-Identifier: Apache-2.0
// Test of the W737 buffer handle, the allocation code, the mapper and the gralloc module for Mesa, all
// compiled into one program.
//   Host (x86_64, sanitizers): a memfd stands in for the DMA-BUF; with W737_FAULTS every system
//   call of allocation and import is made to fail once.
//   QEMU ARM64 (static bionic): --dma-heap uses the real heap of the W737 kernel.
// Not part of vendor.img.

#include "w737_mapper_v5.cpp"

#include "../compat/w737_hardware.cpp"

#include "w737_gralloc_selftest.h"

#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <string>
#include <sys/socket.h>
#include <sys/wait.h>
#include <thread>

using namespace w737::gralloc;
using namespace w737::gralloc::selftest;

#ifdef W737_FAULTS
// The linker sends the calls of this file here (--wrap).
namespace fault {
enum Call { kNone, kMemfd, kFtruncate, kFallocate, kMmap, kFstat, kDupFd, kGetSeals, kAddSeals, kMalloc, kEnd };
const char* const kNames[] = {"none",  "memfd_create", "ftruncate",   "fallocate",  "mmap",
                              "fstat", "F_DUPFD",      "F_GET_SEALS", "F_ADD_SEALS", "malloc"};
Call g_call = kNone;
int g_left = 0;  // calls until the failure
int g_errno = 0;
bool g_hit = false;

void Arm(Call call, int nth, int err) {
    g_call = call;
    g_left = nth;
    g_errno = err;
    g_hit = false;
}
bool Fail(Call call) {
    if (call != g_call || --g_left != 0) return false;
    g_hit = true;
    errno = g_errno;
    return true;
}
}  // namespace fault

extern "C" {
int __real_memfd_create(const char*, unsigned);
int __real_ftruncate64(int, off64_t);
int __real_fallocate64(int, int, off64_t, off64_t);
void* __real_mmap64(void*, size_t, int, int, int, off64_t);
int __real_fstat64(int, struct stat64*);
int __real_fcntl64(int, int, ...);
void* __real_malloc(size_t);

int __wrap_memfd_create(const char* name, unsigned flags) {
    return fault::Fail(fault::kMemfd) ? -1 : __real_memfd_create(name, flags);
}
int __wrap_ftruncate64(int fd, off64_t len) {
    return fault::Fail(fault::kFtruncate) ? -1 : __real_ftruncate64(fd, len);
}
int __wrap_fallocate64(int fd, int mode, off64_t off, off64_t len) {
    return fault::Fail(fault::kFallocate) ? -1 : __real_fallocate64(fd, mode, off, len);
}
void* __wrap_mmap64(void* addr, size_t len, int prot, int flags, int fd, off64_t off) {
    return fault::Fail(fault::kMmap) ? MAP_FAILED : __real_mmap64(addr, len, prot, flags, fd, off);
}
int __wrap_fstat64(int fd, struct stat64* st) {
    return fault::Fail(fault::kFstat) ? -1 : __real_fstat64(fd, st);
}
int __wrap_fcntl64(int fd, int cmd, ...) {
    va_list args;
    va_start(args, cmd);
    const int arg = va_arg(args, int);  // every command used here takes an int or nothing
    va_end(args);
    if (cmd == F_DUPFD_CLOEXEC && fault::Fail(fault::kDupFd)) return -1;
    if (cmd == F_GET_SEALS && fault::Fail(fault::kGetSeals)) return -1;
    if (cmd == F_ADD_SEALS && fault::Fail(fault::kAddSeals)) return -1;
    return __real_fcntl64(fd, cmd, arg);
}
void* __wrap_malloc(size_t size) { return fault::Fail(fault::kMalloc) ? nullptr : __real_malloc(size); }
}
#endif  // W737_FAULTS

namespace {

std::atomic<uint64_t> g_next_id{1};

ScopedFd FakeHeap(uint64_t size) {
    ScopedFd fd(::memfd_create("fake-dmabuf", MFD_CLOEXEC));
    if (!fd.ok() || ::ftruncate(fd.get(), static_cast<off_t>(size)) != 0) return ScopedFd();
    return fd;
}

DmaHeapFn g_heap = FakeHeap;

bool Allocate(const BufferRequest& req, NativeHandle* out) {
    std::vector<NativeHandle> buffers;
    if (allocate_buffers(req, 1, g_heap, &g_next_id, &buffers) != AllocStatus::kOk) return false;
    *out = std::move(buffers[0]);
    return true;
}

#ifdef W737_FAULTS
// Three buffers and an import: whichever call fails, the whole must fail and leave nothing behind.
void TestFaults(const AIMapper& m) {
    const BufferRequest req = Requests()[1];
    const auto attempt = [&](std::vector<NativeHandle>* buffers) {
        if (allocate_buffers(req, 3, g_heap, &g_next_id, buffers) != AllocStatus::kOk) return false;
        const RawHandle raw((*buffers)[2]);
        if (raw.get() == nullptr) return false;
        buffer_handle_t out = nullptr;
        if (m.v5.importBuffer(raw.get(), &out) != AIMAPPER_ERROR_NONE) {
            W737_EXPECT(out == nullptr);
            return false;
        }
        return m.v5.freeBuffer(out) == AIMAPPER_ERROR_NONE;
    };
    const int fds = OpenFdCount();
    for (int call = fault::kNone + 1; call < fault::kEnd; ++call) {
        int hits = 0;
        for (int nth = 1; nth < 100; ++nth) {
            bool ok;
            {
                std::vector<NativeHandle> buffers;
                fault::Arm(static_cast<fault::Call>(call), nth, ENOMEM);
                ok = attempt(&buffers);
                const bool hit = fault::g_hit;
                fault::Arm(fault::kNone, 0, 0);
                if (!hit) {
                    W737_EXPECT(ok && buffers.size() == 3);
                    break;
                }
                W737_EXPECT(!ok);
                // Either the allocation was complete or there is nothing at all.
                W737_EXPECT(buffers.empty() || buffers.size() == 3);
            }
            ++hits;
            W737_EXPECT(OpenFdCount() == fds && BufferMapCount() == 0);
        }
        std::printf("[GRALLOC] injected failures: %-12s %d places\n", fault::kNames[call], hits);
        W737_EXPECT(hits > 0 && hits < 99);
    }
    // An interrupted fallocate() is repeated.
    std::vector<NativeHandle> buffers;
    fault::Arm(fault::kFallocate, 1, EINTR);
    W737_EXPECT(attempt(&buffers) && fault::g_hit);
    fault::Arm(fault::kNone, 0, 0);
}
#endif

// The fds of a handle and of its clone must be gone in a program that is started later.
void TestExec() {
    NativeHandle nh{};
    if (!W737_EXPECT(Allocate(Requests()[0], &nh))) return;
    const RawHandle raw(nh);
    native_handle_t* clone = native_handle_clone(raw.get());
    if (!W737_EXPECT(clone != nullptr && clone->numFds == 2)) return;
    std::vector<std::string> args = {"w737-gralloc-test", "--closed"};
    for (int i = 0; i < 2; ++i) {
        args.push_back(std::to_string(raw.get()->data[i]));
        args.push_back(std::to_string(clone->data[i]));
    }
    std::vector<char*> argv;
    for (std::string& a : args) argv.push_back(a.data());
    argv.push_back(nullptr);
    const pid_t pid = ::fork();
    if (pid == 0) {
        ::execv("/proc/self/exe", argv.data());
        ::_exit(99);
    }
    int status = -1;
    W737_EXPECT(pid > 0 && ::waitpid(pid, &status, 0) == pid);
    W737_EXPECT(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    native_handle_close(clone);
    native_handle_delete(clone);
}

// Another process gets the two fds over a socket and the ints, as with AHardwareBuffer. Binder
// itself is not covered.
void TestOtherProcess(const AIMapper& m) {
    const BufferRequest req = Requests()[1];
    NativeHandle nh{};
    if (!W737_EXPECT(Allocate(req, &nh))) return;
    const RawHandle raw(nh);
    buffer_handle_t mine = nullptr;
    int sv[2];
    if (!W737_EXPECT(m.v5.importBuffer(raw.get(), &mine) == AIMAPPER_ERROR_NONE)) return;
    if (!W737_EXPECT(::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) == 0)) return;
    W737_EXPECT(SetDataspace(m, mine, 0x101) == AIMAPPER_ERROR_NONE);

    alignas(cmsghdr) char control[CMSG_SPACE(2 * sizeof(int))] = {};
    iovec iov{nh.ints.data(), nh.ints.size() * sizeof(int32_t)};
    msghdr msg{};
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    msg.msg_control = control;
    msg.msg_controllen = sizeof(control);

    const pid_t pid = ::fork();
    if (pid == 0) {
        ::close(sv[0]);
        nh.fds.clear();  // only what comes over the socket
        std::vector<int32_t> ints(static_cast<size_t>(kW737HandleNumInts));
        iov.iov_base = ints.data();
        int fds[2] = {-1, -1};
        if (::recvmsg(sv[1], &msg, MSG_CMSG_CLOEXEC | MSG_WAITALL) != static_cast<ssize_t>(iov.iov_len)) ::_exit(1);
        const cmsghdr* c = CMSG_FIRSTHDR(&msg);
        if (c == nullptr || c->cmsg_type != SCM_RIGHTS || c->cmsg_len != CMSG_LEN(sizeof(fds))) ::_exit(2);
        std::memcpy(fds, CMSG_DATA(c), sizeof(fds));
        const RawHandle received({fds[0], fds[1]}, ints);
        buffer_handle_t theirs = nullptr;
        if (m.v5.importBuffer(received.get(), &theirs) != AIMAPPER_ERROR_NONE) ::_exit(3);
        if (GetDataspace(m, theirs) != 0x101) ::_exit(4);
        if (SetDataspace(m, theirs, 0x10c10000) != AIMAPPER_ERROR_NONE) ::_exit(5);
        uint8_t* px = Lock(m, theirs, req);
        if (px == nullptr) ::_exit(6);
        px[12345] = 0x5a;
        if (!Unlock(m, theirs) || m.v5.freeBuffer(theirs) != AIMAPPER_ERROR_NONE) ::_exit(7);
        ::_exit(0);
    }
    W737_EXPECT(pid > 0);
    ::close(sv[1]);
    cmsghdr* c = CMSG_FIRSTHDR(&msg);
    c->cmsg_level = SOL_SOCKET;
    c->cmsg_type = SCM_RIGHTS;
    c->cmsg_len = CMSG_LEN(2 * sizeof(int));
    const int fds[2] = {nh.fds[0].get(), nh.fds[1].get()};
    std::memcpy(CMSG_DATA(c), fds, sizeof(fds));
    W737_EXPECT(::sendmsg(sv[0], &msg, 0) == static_cast<ssize_t>(iov.iov_len));
    int status = -1;
    W737_EXPECT(::waitpid(pid, &status, 0) == pid);
    if (!W737_EXPECT(WIFEXITED(status) && WEXITSTATUS(status) == 0)) {
        std::fprintf(stderr, "[GRALLOC] child status 0x%x\n", static_cast<unsigned>(status));
    }
    ::close(sv[0]);
    W737_EXPECT(GetDataspace(m, mine) == 0x10c10000);
    const uint8_t* px = Lock(m, mine, req);
    W737_EXPECT(px != nullptr && px[12345] == 0x5a);
    W737_EXPECT(Unlock(m, mine) && m.v5.freeBuffer(mine) == AIMAPPER_ERROR_NONE);
}

// What Mesa gets for each dataspace that a producer sets, through the module that it loads.
void TestColorInfo(const AIMapper& m) {
    const hw_module_t* module = nullptr;
    if (!W737_EXPECT(hw_get_module("gralloc", &module) == 0 && module != nullptr)) return;
    const auto* gralloc = reinterpret_cast<const gralloc_module_t*>(module);
    const auto ask = [gralloc](buffer_handle_t handle, CrosGralloc0BufferColorInfo* info) {
        *info = {-7, -7};
        return gralloc->perform(gralloc, 6, handle, info);
    };
    constexpr int kNone = 0;  // refused: Mesa uses BT.601 limited
    struct Case {
        const char* name;
        int dataspace;
        int expected;
    };
    static constexpr Case kCases[] = {
            {"BT.709 limited", 0x10c10000, 0x10c10000},
            {"BT.709 full", 0x08c10000, 0x08c10000},
            {"BT.601 625 limited", 0x10c20000, 0x10c20000},
            {"BT.601 625 full (JFIF)", 0x08c20000, 0x08c20000},
            {"BT.601 525 limited", 0x10c40000, 0x10c40000},
            {"BT.601 525 full", 0x08c40000, 0x08c40000},
            {"BT.2020 limited", 0x10c60000, 0x10c60000},
            {"BT.2020 PQ full", 0x09c60000, 0x09c60000},
            {"legacy JFIF", 0x101, 0x08c20000},
            {"legacy BT.601 625", 0x102, 0x10c20000},
            {"legacy BT.601 525", 0x103, 0x10c40000},
            {"legacy BT.709", 0x104, 0x10c10000},
            {"BT.709, range unspecified", 0x00c10000, 0x10c10000},
            {"BT.709, range extended", 0x18c10000, 0x10c10000},
            {"standard unspecified, full", 0x08000000, 0x08000000},
            {"unknown", 0, kNone},
            {"arbitrary", 1, kNone},
            {"only a transfer function", 0x00c00000, kNone},
            {"DCI-P3", 0x10ca0000, kNone},
    };
    const int fds = OpenFdCount();
    for (const BufferRequest& req : {Requests()[1], Requests()[5], Requests()[7]}) {  // NV12, YV12, P010
        NativeHandle nh{};
        if (!W737_EXPECT(Allocate(req, &nh))) return;
        const RawHandle raw(nh);
        buffer_handle_t buffer = nullptr;
        if (!W737_EXPECT(m.v5.importBuffer(raw.get(), &buffer) == AIMAPPER_ERROR_NONE)) return;
        CrosGralloc0BufferColorInfo info{};
        W737_EXPECT(ask(raw.get(), &info) == -EINVAL && info.dataspace == -7);  // nothing written yet
        for (const Case& c : kCases) {
            // The producer writes through its import, the GPU driver reads through another handle.
            W737_EXPECT(SetDataspace(m, buffer, c.dataspace) == AIMAPPER_ERROR_NONE);
            const int rc = ask(raw.get(), &info);
            const bool ok = c.expected == kNone
                                    ? rc == -EINVAL && info.dataspace == -7 && info.chroma_siting == -7
                                    : rc == 0 && info.dataspace == c.expected && info.chroma_siting == 2;
            if (!W737_EXPECT(ok)) {
                std::fprintf(stderr, "[GRALLOC]   %s: rc %d, 0x%x\n", c.name, rc, static_cast<unsigned>(info.dataspace));
            }
        }
        CrosGralloc0BufferInfo layout{};
        W737_EXPECT(gralloc->perform(gralloc, 4, raw.get(), &layout) == 0 && layout.fds[0] == nh.fds[0].get());
        W737_EXPECT(gralloc->perform(gralloc, 5, raw.get(), &info) == -EINVAL);
        W737_EXPECT(gralloc->perform(gralloc, 6, raw.get(), static_cast<void*>(nullptr)) == -EINVAL);
        W737_EXPECT(m.v5.freeBuffer(buffer) == AIMAPPER_ERROR_NONE);

        // Metadata that cannot be trusted is not read.
        const ScopedFd plain(::memfd_create("not-metadata", MFD_CLOEXEC));
        W737_EXPECT(plain.ok() && ::ftruncate(plain.get(), 4096) == 0);
        const RawHandle foreign({nh.fds[0].get(), plain.get()}, nh.ints);
        W737_EXPECT(ask(foreign.get(), &info) == -EINVAL && info.dataspace == -7);
        const RawHandle old({nh.fds[0].get()}, nh.ints);
        W737_EXPECT(ask(old.get(), &info) == -EINVAL && ask(nullptr, &info) == -EINVAL);
    }

    // RGB buffers have a dataspace too, but no YUV matrix.
    NativeHandle rgb{};
    buffer_handle_t buffer = nullptr;
    if (!W737_EXPECT(Allocate(Requests()[0], &rgb))) return;
    const RawHandle raw(rgb);
    CrosGralloc0BufferColorInfo info{};
    if (!W737_EXPECT(m.v5.importBuffer(raw.get(), &buffer) == AIMAPPER_ERROR_NONE)) return;
    W737_EXPECT(SetDataspace(m, buffer, 0x08810000) == AIMAPPER_ERROR_NONE && ask(raw.get(), &info) == -EINVAL);
    W737_EXPECT(m.v5.freeBuffer(buffer) == AIMAPPER_ERROR_NONE);
    rgb.fds.clear();
    W737_EXPECT(OpenFdCount() == fds && BufferMapCount() == 0);
    std::printf("[GRALLOC] color info: %zu dataspaces on 3 YUV formats checked\n", std::size(kCases));
}

// What was written before the dataspace is visible to whoever sees the new dataspace.
void TestPublication() {
    const ScopedFd fd = create_shared_meta(0);
    SharedMetaMapping map{};
    if (!W737_EXPECT(map_shared_meta(fd.get(), 0, &map) == MetaStatus::kOk)) return;
    W737SharedMeta* meta = map.meta();
    constexpr int kRounds = 20000;
    std::atomic<int> seen{0};
    std::atomic<int> wrong{0};
    std::thread reader([&] {
        for (int i = 1; i <= kRounds; ++i) {
            while (load_dataspace(meta) != i) std::this_thread::yield();
            wrong += meta->blend_mode != i || meta->cta861_3[0] != static_cast<float>(i);
            seen.store(i, std::memory_order_release);
        }
    });
    for (int i = 1; i <= kRounds; ++i) {
        meta->blend_mode = i;
        meta->cta861_3[0] = static_cast<float>(i);
        store_dataspace(meta, i);
        while (seen.load(std::memory_order_acquire) != i) std::this_thread::yield();
    }
    reader.join();
    W737_EXPECT(wrong == 0);
    unmap_shared_meta(&map);
}

// Several threads import, use and free the same buffer.
void TestThreads(const AIMapper& m) {
    const BufferRequest req = Requests()[0];
    NativeHandle nh{};
    if (!W737_EXPECT(Allocate(req, &nh))) return;
    std::atomic<int> errors{0};
    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t) {
        threads.emplace_back([&, t] {
            for (int i = 0; i < 100; ++i) {
                const RawHandle raw(nh);
                buffer_handle_t b = nullptr;
                if (m.v5.importBuffer(raw.get(), &b) != AIMAPPER_ERROR_NONE) {
                    ++errors;
                    continue;
                }
                errors += SetDataspace(m, b, 1 + t) != AIMAPPER_ERROR_NONE;
                const int32_t ds = GetDataspace(m, b);
                errors += ds < 1 || ds > 4;
                errors += Lock(m, b, req) == nullptr;
                errors += !Unlock(m, b);
                errors += m.v5.freeBuffer(b) != AIMAPPER_ERROR_NONE;
            }
        });
    }
    for (std::thread& t : threads) t.join();
    W737_EXPECT(errors == 0);
}

// A software decoder writes YV12 where Android defines the planes; the GPU driver, the display and Codec2 must
// find them there.
void TestYv12Planes(const AIMapper& m) {
    const hw_module_t* module = nullptr;
    if (!W737_EXPECT(hw_get_module("gralloc", &module) == 0 && module != nullptr)) return;
    const auto* gralloc = reinterpret_cast<const gralloc_module_t*>(module);
    const int fds = OpenFdCount();
    for (const int height : {852, 854, 1018, 1278, 1280}) {
        BufferRequest req = Requests()[5];
        req.width = 480;
        req.height = height;
        NativeHandle nh{};
        if (!W737_EXPECT(Allocate(req, &nh))) return;
        const RawHandle raw(nh);
        buffer_handle_t buffer = nullptr;
        if (!W737_EXPECT(m.v5.importBuffer(raw.get(), &buffer) == AIMAPPER_ERROR_NONE)) return;

        // The writer knows the stride and the height only.
        const size_t rows = static_cast<size_t>(height);
        const size_t stride = layout_of(req).pixel_stride;
        const size_t c_stride = (stride / 2 + 15) / 16 * 16;
        const auto value = [](int plane, size_t row) {
            return static_cast<uint8_t>(row % 83 + 85 * static_cast<size_t>(plane));
        };
        uint8_t* px = Lock(m, buffer, req);
        if (!W737_EXPECT(px != nullptr)) return;
        uint8_t* out = px;
        for (size_t y = 0; y < rows; ++y, out += stride) std::memset(out, value(0, y), stride);
        for (int plane = 1; plane <= 2; ++plane) {
            for (size_t y = 0; y < rows / 2; ++y, out += c_stride) std::memset(out, value(plane, y), c_stride);
        }
        W737_EXPECT(Unlock(m, buffer));

        CrosGralloc0BufferInfo info{};
        W737_EXPECT(gralloc->perform(gralloc, 4, raw.get(), &info) == 0 && info.drm_fourcc == kDrmFormatYvu420);
        uint8_t data[2048];
        const int32_t n = m.v5.getStandardMetadata(buffer, static_cast<int64_t>(StandardMetadataType::PLANE_LAYOUTS),
                                                   data, sizeof(data));
        if (!W737_EXPECT(n > 0 && n <= static_cast<int32_t>(sizeof(data)))) return;
        const auto planes =
                StandardMetadata<StandardMetadataType::PLANE_LAYOUTS>::value::decode(data, static_cast<size_t>(n));
        if (!W737_EXPECT(planes.has_value() && planes->size() == 3)) return;

        px = Lock(m, buffer, req);
        if (!W737_EXPECT(px != nullptr)) return;
        for (int plane = 0; plane < 3; ++plane) {
            const auto& p = (*planes)[static_cast<size_t>(plane)];
            W737_EXPECT(p.offsetInBytes == info.offset[plane] && p.strideInBytes == info.stride[plane]);
            const size_t plane_rows = plane == 0 ? rows : rows / 2;
            const size_t width = plane == 0 ? 480 : 240;
            size_t wrong = 0;
            for (size_t y = 0; y < plane_rows; ++y) {
                const uint8_t* row = px + info.offset[plane] + y * static_cast<size_t>(info.stride[plane]);
                wrong += row[0] != value(plane, y) || row[width - 1] != value(plane, y);
            }
            if (!W737_EXPECT(wrong == 0)) {
                std::fprintf(stderr, "[GRALLOC]   YV12 480x%d plane %d: %zu rows wrong\n", height, plane, wrong);
            }
        }
        W737_EXPECT(Unlock(m, buffer) && m.v5.freeBuffer(buffer) == AIMAPPER_ERROR_NONE);
    }
    W737_EXPECT(OpenFdCount() == fds && BufferMapCount() == 0);
    std::printf("[GRALLOC] YV12 planes: written as Android defines them, read through libhardware and the mapper\n");
}
}  // namespace

int main(int argc, char** argv) {
    if (argc > 1 && std::string(argv[1]) == "--closed") {
        for (int i = 2; i < argc; ++i) {
            if (::fcntl(std::atoi(argv[i]), F_GETFD) != -1 || errno != EBADF) return 1;
        }
        return argc == 6 ? 0 : 2;
    }
    const bool real_heap = argc > 1 && std::string(argv[1]) == "--dma-heap";
    const int iterations = argc > 2 ? std::atoi(argv[2]) : 1000;
    if (real_heap) g_heap = allocate_from_system_heap;

    AIMapper* mapper = nullptr;
    if (!W737_EXPECT(AIMapper_loadIMapper(&mapper) == AIMAPPER_ERROR_NONE && mapper != nullptr)) return 1;

    TestExec();
    TestOtherProcess(*mapper);
    selftest::Run(*mapper, Allocate, iterations, real_heap);
    TestColorInfo(*mapper);
    TestYv12Planes(*mapper);
#ifdef W737_FAULTS
    TestFaults(*mapper);
#endif
    TestPublication();
    TestThreads(*mapper);
    W737_EXPECT(g_buffers.empty());

    std::printf("W737_GRALLOC_TEST_RESULT=%s heap=%s iterations=%d failures=%d\n", g_failures == 0 ? "PASS" : "FAIL",
                real_heap ? "dma-buf" : "memfd", iterations, g_failures);
    return g_failures == 0 ? 0 : 1;
}
