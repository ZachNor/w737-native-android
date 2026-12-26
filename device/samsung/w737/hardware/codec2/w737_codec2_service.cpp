// SPDX-License-Identifier: Apache-2.0
// android.hardware.media.c2 V1 IComponentStore/default: hardware video decoders and encoders of the Qualcomm Venus
// core (SDM850) for Android's Codec2 framework. Log: logcat -s w737_codec2
//
//   (no argument)  the Binder service. It always registers, because Android waits for a declared codec service;
//                  without a usable Venus, or with persist.vendor.w737.codec2.disable=1, it offers no codecs.
//                  persist.vendor.w737.codec2.encoder.disable=1 takes away only the encoders.
//   --self-test    checks against models of the driver and of the client; opens no device
//   --probe        decodes the built-in pictures on the real hardware, then encodes pictures and decodes them again
//
// This file only translates between parcels and the components.

#include <aidl/android/hardware/media/bufferpool2/BnClientManager.h>
#include <aidl/android/hardware/media/bufferpool2/ResultStatus.h>
#include <aidl/android/hardware/media/c2/BnComponent.h>
#include <aidl/android/hardware/media/c2/BnComponentInterface.h>
#include <aidl/android/hardware/media/c2/BnComponentStore.h>
#include <aidl/android/hardware/media/c2/BnConfigurable.h>
#include <android/binder_manager.h>
#include <android/binder_process.h>
#include <android/binder_stability.h>
#include <android/hardware_buffer.h>
#include <android/log.h>
#include <cutils/native_handle.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <sys/system_properties.h>
#include <unistd.h>

#include <atomic>
#include <algorithm>
#include <cinttypes>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "../gralloc/w737_gralloc_handle.h"
#include "w737_c2_component.h"
#include "w737_c2_encoder.h"
#include "w737_c2_interface.h"
#include "w737_c2_params.h"
#include "w737_c2_selftest.h"
#include "w737_codec2_selftest.h"
#include "w737_encoder_probe.h"
#include "w737_encoder_selftest.h"
#include "w737_venus_decoder.h"
#include "w737_venus_probe.h"

namespace w737::codec2 {
namespace {

namespace c2 = ::aidl::android::hardware::media::c2;
namespace pool2 = ::aidl::android::hardware::media::bufferpool2;
using ::aidl::android::hardware::HardwareBuffer;
using ::aidl::android::hardware::common::NativeHandle;
using ::ndk::ScopedAStatus;
using ::ndk::SharedRefBase;

constexpr int kMaxSessions = 4;
constexpr int kMaxEncoderSessions = 2;

// For tests on the tablet: setprop debug.w737.venc_capture_kb <size of the encoder's output buffers>
uint32_t DebugCaptureSize() {
    char value[PROP_VALUE_MAX] = {};
    __system_property_get("debug.w737.venc_capture_kb", value);
    return static_cast<uint32_t>(std::clamp(std::atoi(value), 0, 65536)) * 1024;
}

void Log(const std::string& line) {
    std::printf("%s\n", line.c_str());
    std::fflush(stdout);
    __android_log_write(ANDROID_LOG_INFO, "w737_codec2", line.c_str());
}
void LogError(const std::string& line) { __android_log_write(ANDROID_LOG_ERROR, "w737_codec2", line.c_str()); }

// Every binder object that goes to the framework must have the stability of the interface.
template <typename T, typename... Args>
std::shared_ptr<T> MakeBinder(Args&&... args) {
    std::shared_ptr<T> object = SharedRefBase::make<T>(std::forward<Args>(args)...);
    AIBinder_markVintfStability(object->asBinder().get());
    return object;
}

static_assert(static_cast<int32_t>(c2::Status::OK) == kC2Ok);
ScopedAStatus ToStatus(int32_t status) {
    return status == kC2Ok ? ScopedAStatus::ok() : ScopedAStatus::fromServiceSpecificError(status);
}

// ---- Graphic buffers ----

// What the graphics allocator gives us for a video buffer.
Nv12Layout GrallocLayout(uint32_t width, uint32_t height, uint32_t format) {
    using ::aidl::android::hardware::graphics::common::BufferUsage;
    using ::aidl::android::hardware::graphics::common::PixelFormat;
    const auto layout = w737::gralloc::compute_layout(
            static_cast<int32_t>(width), static_cast<int32_t>(height), 1, static_cast<PixelFormat>(format),
            static_cast<uint64_t>(BufferUsage::VIDEO_DECODER) | static_cast<uint64_t>(BufferUsage::GPU_TEXTURE), 0);
    Nv12Layout out;
    if (!layout.supported || layout.num_planes != 2 || layout.strides[0] != layout.strides[1]) return out;
    out.stride = layout.strides[0];
    out.uv_offset = layout.offsets[1];
    out.pixel_bytes = layout.total_pixel_bytes;
    out.alloc_size = layout.total_alloc_size;
    return out;
}
Nv12Layout GrallocNv12Layout(uint32_t width, uint32_t height) {
    return GrallocLayout(width, height, kPixelFormatYuv420);
}

// LL-NDK, but not declared in the NDK.
const native_handle_t* GetNativeHandle(const AHardwareBuffer* buffer) {
    using Fn = const native_handle_t* (*)(const AHardwareBuffer*);
    static const Fn fn = [] {
        void* lib = ::dlopen("libnativewindow.so", RTLD_NOW);
        return lib != nullptr ? reinterpret_cast<Fn>(::dlsym(lib, "AHardwareBuffer_getNativeHandle")) : nullptr;
    }();
    return fn != nullptr ? fn(buffer) : nullptr;
}

class AndroidBuffer : public HwBuffer {
public:
    // Takes over the reference.
    explicit AndroidBuffer(AHardwareBuffer* buffer) : buffer_(buffer) {
        AHardwareBuffer_getId(buffer_, &id_);
        const native_handle_t* handle = GetNativeHandle(buffer_);
        const auto* own = w737::gralloc::from_native_handle(handle);
        if (own == nullptr || own->drm_format != w737::gralloc::kDrmFormatNv12) return;
        fd_ = own->dma_fd;
        size_ = static_cast<uint64_t>(own->alloc_size_hi) << 32 | own->alloc_size_lo;
    }
    ~AndroidBuffer() override { AHardwareBuffer_release(buffer_); }
    uint64_t id() const override { return id_; }
    int dmabuf_fd() const override { return fd_; }
    uint64_t size() const override { return size_; }
    AHardwareBuffer* get() const { return buffer_; }

private:
    AHardwareBuffer* const buffer_;
    uint64_t id_ = 0;
    int fd_ = -1;  // belongs to buffer_
    uint64_t size_ = 0;
};

std::shared_ptr<HwBuffer> AllocateLocal(uint32_t width, uint32_t height, uint64_t usage) {
    AHardwareBuffer_Desc d{};
    d.width = width;
    d.height = height;
    d.layers = 1;
    d.format = AHARDWAREBUFFER_FORMAT_Y8Cb8Cr8_420;
    // The bits of AHardwareBuffer and gralloc are the same.
    d.usage = usage | AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN;
    AHardwareBuffer* buffer = nullptr;
    if (AHardwareBuffer_allocate(&d, &buffer) != 0 || buffer == nullptr) return nullptr;
    return std::make_shared<AndroidBuffer>(buffer);
}

// The client's allocator for its surface.
class Igba : public BufferAllocator {
public:
    Igba(std::shared_ptr<c2::IGraphicBufferAllocator> remote, int waitable)
        : remote_(std::move(remote)), waitable_(waitable) {}

    int waitable_fd() const override { return waitable_.get(); }

    Result Allocate(uint32_t width, uint32_t height, uint64_t usage, std::shared_ptr<HwBuffer>* buffer,
                    UniqueFd* fence) override {
        c2::IGraphicBufferAllocator::Description d;
        d.width = static_cast<int32_t>(width);
        d.height = static_cast<int32_t>(height);
        // Never what the client has configured: that is IMPLEMENTATION_DEFINED with a surface.
        d.format = static_cast<int32_t>(kPixelFormatYuv420);
        d.usage = static_cast<int64_t>(usage);
        c2::IGraphicBufferAllocator::Allocation a;
        const ScopedAStatus status = remote_->allocate(d, &a);
        if (!status.isOk()) {
            if (status.getExceptionCode() != EX_SERVICE_SPECIFIC) {
                LogError("output allocator: " + status.getDescription());
                return Result::kDead;
            }
            const int32_t error = status.getServiceSpecificError();
            const Result result = FromStatus(error);
            if (result != Result::kBlocking) {  // BLOCKING is normal; after the others nobody asks again
                LogError(Format("output allocator: %ux%u, usage 0x%" PRIx64 ": ", width, height, usage) +
                         StatusText(error));
            }
            return result;
        }
        AHardwareBuffer* raw = a.buffer.release();
        if (raw == nullptr) {
            LogError("output allocator: no buffer");
            return Result::kFailed;
        }
        *buffer = std::make_shared<AndroidBuffer>(raw);
        fence->reset(a.fence.release());
        return Result::kOk;
    }

    void Deallocate(uint64_t id) override {
        bool ok = false;
        const ScopedAStatus status = remote_->deallocate(static_cast<int64_t>(id), &ok);
        // Normal when the client has gone away or has closed the allocator.
        if (!status.isOk() || !ok) Log("output allocator: a buffer was not taken back");
    }

private:
    const std::shared_ptr<c2::IGraphicBufferAllocator> remote_;
    const UniqueFd waitable_;
};

// ---- Parameters ----

c2::FieldSupportedValues ToAidl(const FieldValues& v) {
    c2::FieldSupportedValues out;
    switch (v.kind) {
        case FieldValues::Kind::kEmpty:
            out.set<c2::FieldSupportedValues::empty>(true);
            break;
        case FieldValues::Kind::kRange: {
            c2::ValueRange r;
            r.min = v.min;
            r.max = v.max;
            r.step = v.step;
            r.num = v.num;
            r.denom = v.denom;
            out.set<c2::FieldSupportedValues::range>(r);
            break;
        }
        case FieldValues::Kind::kValues:
            out.set<c2::FieldSupportedValues::values>(v.values);
            break;
    }
    return out;
}

c2::StructDescriptor ToAidl(const StructInfo& s) {
    c2::StructDescriptor out;
    out.type = static_cast<int32_t>(s.core_index);
    for (const FieldInfo& f : s.fields) {
        c2::FieldDescriptor d;
        d.fieldId.offset = static_cast<int32_t>(f.offset);
        d.fieldId.sizeBytes = static_cast<int32_t>(f.size);
        d.type = static_cast<c2::FieldDescriptor::Type>(f.type);
        d.extent = static_cast<int32_t>(f.extent);
        d.name = f.name;
        for (const auto& [name, value] : f.named_values) {
            c2::FieldDescriptor::NamedValue n;
            n.name = name;
            n.value = value;
            d.namedValues.push_back(std::move(n));
        }
        out.fields.push_back(std::move(d));
    }
    return out;
}

class Configurable : public c2::BnConfigurable {
public:
    // Without parameters of its own if interface is nullptr (the store and the block pools).
    Configurable(std::string name, std::shared_ptr<W737C2Interface> interface)
        : name_(std::move(name)), interface_(std::move(interface)) {}

    ScopedAStatus getId(int32_t* out) override {
        *out = 0;
        return ScopedAStatus::ok();
    }
    ScopedAStatus getName(std::string* out) override {
        *out = name_;
        return ScopedAStatus::ok();
    }
    ScopedAStatus query(const std::vector<int32_t>& indices, bool /*may_block*/, QueryResult* out) override {
        out->status.status = indices.empty() ? kC2Ok : kC2BadIndex;
        if (interface_ != nullptr) out->status.status = interface_->Query(indices, &out->params.params);
        return ScopedAStatus::ok();
    }
    ScopedAStatus config(const c2::Params& params, bool /*may_block*/, ConfigResult* out) override {
        if (interface_ == nullptr) {
            out->status.status = params.params.empty() ? kC2Ok : kC2BadIndex;
            LogRefusals(params.params, out->status.status, {});
            return ScopedAStatus::ok();
        }
        std::vector<ConfigFailure> failures;
        out->status.status = interface_->Config(params.params, &out->params.params, &failures);
        LogRefusals(params.params, out->status.status, failures);
        for (const ConfigFailure& f : failures) {
            c2::SettingResult r;
            r.failure = static_cast<c2::SettingResult::Failure>(f.reason);
            r.field.paramOrField.index = static_cast<int32_t>(f.index);
            r.field.paramOrField.fieldId.offset = static_cast<int32_t>(f.offset);
            r.field.paramOrField.fieldId.sizeBytes = static_cast<int32_t>(f.size);
            for (const FieldValues& v : f.supported) r.field.values.push_back(ToAidl(v));
            out->failures.push_back(std::move(r));
        }
        return ScopedAStatus::ok();
    }
    ScopedAStatus querySupportedParams(int32_t start, int32_t count, std::vector<c2::ParamDescriptor>* out) override {
        if (interface_ == nullptr) return ScopedAStatus::ok();
        // The framework asks for UINT32_MAX parameters.
        for (const ParamInfo& p : interface_->SupportedParams(static_cast<uint32_t>(start),
                                                              static_cast<uint32_t>(count))) {
            c2::ParamDescriptor d;
            d.index = static_cast<int32_t>(p.index);
            d.attrib = static_cast<int32_t>(p.attributes);
            d.name = p.name;
            d.dependencies.assign(p.dependencies.begin(), p.dependencies.end());
            out->push_back(std::move(d));
        }
        return ScopedAStatus::ok();
    }
    ScopedAStatus querySupportedValues(const std::vector<c2::FieldSupportedValuesQuery>& fields, bool /*may_block*/,
                                       QuerySupportedValuesResult* out) override {
        out->status.status = kC2Ok;
        for (const c2::FieldSupportedValuesQuery& q : fields) {
            FieldValues values;
            int32_t status = kC2BadIndex;
            if (interface_ != nullptr) {
                status = interface_->SupportedValues(static_cast<uint32_t>(q.field.index),
                                                     static_cast<uint32_t>(q.field.fieldId.offset),
                                                     static_cast<uint32_t>(q.field.fieldId.sizeBytes), &values);
            }
            c2::FieldSupportedValuesQueryResult r;
            r.status.status = status;
            r.values = ToAidl(values);
            if (status != kC2Ok) out->status.status = status;
            out->values.push_back(std::move(r));
        }
        return ScopedAStatus::ok();
    }

private:
    void LogRefusals(const Blob& request, int32_t status, const std::vector<ConfigFailure>& failures) {
        for (const std::string& line : refusals_.Lines(interface_.get(), request, status, failures)) {
            Log(name_ + ": " + line);
        }
    }

    const std::string name_;
    const std::shared_ptr<W737C2Interface> interface_;
    RefusalLog refusals_;
};

class ComponentInterface : public c2::BnComponentInterface {
public:
    explicit ComponentInterface(const std::shared_ptr<W737C2Interface>& interface)
        : configurable_(MakeBinder<Configurable>(interface->codec().name, interface)) {}
    ScopedAStatus getConfigurable(std::shared_ptr<c2::IConfigurable>* out) override {
        *out = configurable_;
        return ScopedAStatus::ok();
    }

private:
    const std::shared_ptr<Configurable> configurable_;
};

// ---- Works ----

// Fences of input buffers are rare: the client has written the data before it queues the work.
void WaitForFence(const NativeHandle& fence) {
    for (const auto& fd : fence.fds) {
        struct pollfd p {};
        p.fd = fd.get();
        p.events = POLLIN;
        if (p.fd >= 0 && ::poll(&p, 1, 1000) <= 0) LogError("an input fence did not signal");
    }
}

// ---- Pictures for an encoder ----

bool SetLayout(const w737::gralloc::W737GrallocHandle& h, ImageView* view) {
    using Layout = ImageView::Layout;
    for (const uint32_t modifier : h.format_modifiers) {
        if (modifier != 0) return false;
    }
    int planes = 1;
    switch (h.drm_format) {
        case w737::gralloc::kDrmFormatAbgr8888:
        case w737::gralloc::kDrmFormatXbgr8888:
            view->layout = Layout::kRgba;
            break;
        case w737::gralloc::kDrmFormatArgb8888:
            view->layout = Layout::kBgra;
            break;
        case w737::gralloc::kDrmFormatNv12:
            view->layout = Layout::kNv12;
            planes = 2;
            break;
        case w737::gralloc::kDrmFormatNv21:
            view->layout = Layout::kNv21;
            planes = 2;
            break;
        case w737::gralloc::kDrmFormatYvu420:
            view->layout = Layout::kYv12;
            planes = 3;
            break;
        default:
            return false;
    }
    view->width = h.width;
    view->height = h.height;
    for (int i = 0; i < planes; ++i) {
        view->strides[i] = h.strides[i];
        view->offsets[i] = h.offsets[i];
    }
    return true;
}

// Takes a duplicate of the descriptor with the pixels.
bool SetImage(const native_handle_t* handle, InputImage* out) {
    const auto* own = w737::gralloc::from_native_handle(handle);
    if (own == nullptr || !SetLayout(*own, &out->view)) return false;
    out->view.size = own->meta_offset;  // end of the pixels
    out->fd.reset(::fcntl(own->dma_fd, F_DUPFD_CLOEXEC, 0));
    return out->fd.get() >= 0;
}

// The framework appends its own numbers to the handle of the buffer: C2HandleGralloc or C2HandleAhwb, recognized by
// their last one ('\xc2gr\0' and '\xc2hw\0' in C2AllocatorGralloc.cpp).
bool ImageFromHandle(const NativeHandle& handle, InputImage* out) {
    size_t ints = handle.ints.size();
    const uint32_t last = ints != 0 ? static_cast<uint32_t>(handle.ints[ints - 1]) : 0;
    const size_t extra = last == 0xC2677200u ? 11 : last == 0xC2687700u ? 9 : 0;
    if (ints < extra) return false;
    ints -= extra;
    if (handle.fds.size() != static_cast<size_t>(w737::gralloc::kW737HandleNumFds) ||
        ints != static_cast<size_t>(w737::gralloc::kW737HandleNumInts)) {
        return false;
    }
    int32_t fds[w737::gralloc::kW737HandleNumFds];
    for (size_t i = 0; i < handle.fds.size(); ++i) fds[i] = handle.fds[i].get();  // they stay with the parcel
    w737::gralloc::W737GrallocHandle own{};
    own.base.version = static_cast<int>(sizeof(native_handle_t));
    own.base.numFds = w737::gralloc::kW737HandleNumFds;
    own.base.numInts = w737::gralloc::kW737HandleNumInts;
    static_assert(sizeof(own) == sizeof(native_handle_t) + sizeof(fds) + w737::gralloc::kW737HandleNumInts * sizeof(int32_t));
    auto* const data = reinterpret_cast<uint8_t*>(&own) + sizeof(native_handle_t);
    std::memcpy(data, fds, sizeof(fds));
    std::memcpy(data + sizeof(fds), handle.ints.data(), ints * sizeof(int32_t));
    return SetImage(&own.base, out);
}

bool ImageFromAidl(const c2::Block& block, const std::vector<c2::BaseBlock>& blocks, InputWork* out) {
    if (block.index < 0 || static_cast<size_t>(block.index) >= blocks.size()) return false;
    const c2::BaseBlock& base = blocks[static_cast<size_t>(block.index)];
    auto image = std::make_shared<InputImage>();
    bool ok = false;
    if (base.getTag() == c2::BaseBlock::nativeBlock) {
        ok = ImageFromHandle(base.get<c2::BaseBlock::nativeBlock>(), image.get());
    } else if (base.getTag() == c2::BaseBlock::hwbBlock) {
        AHardwareBuffer* buffer = base.get<c2::BaseBlock::hwbBlock>().get();
        ok = buffer != nullptr && SetImage(GetNativeHandle(buffer), image.get());
    }
    if (!ok) {
        LogError(Format("encoder input: buffer type %d is not one of ours", static_cast<int>(base.getTag())));
        return false;
    }
    if (!block.fence.fds.empty() && block.fence.fds[0].get() >= 0) {
        image->fence.reset(::fcntl(block.fence.fds[0].get(), F_DUPFD_CLOEXEC, 0));
    }
    out->image = std::move(image);
    return true;
}

// False if the work cannot be understood.
bool FromAidl(const c2::Work& work, const std::vector<c2::BaseBlock>& blocks, bool encoder, InputWork* out) {
    out->ordinal.timestamp_us = work.input.ordinal.timestampUs;
    out->ordinal.frame_index = work.input.ordinal.frameIndex;
    out->ordinal.custom = work.input.ordinal.customOrdinal;
    out->flags = static_cast<uint32_t>(work.input.flags);
    if (work.worklets.size() != 1) return false;
    if (work.input.buffers.empty() || work.input.buffers[0].blocks.empty()) return true;
    if (work.input.buffers.size() > 1 || work.input.buffers[0].blocks.size() > 1) return false;
    const c2::Block& block = work.input.buffers[0].blocks[0];
    if (encoder) return ImageFromAidl(block, blocks, out);
    if (block.index < 0 || static_cast<size_t>(block.index) >= blocks.size()) return false;
    const c2::BaseBlock& base = blocks[static_cast<size_t>(block.index)];
    if (base.getTag() == c2::BaseBlock::pooledBlock) {
        LogError("unexpected bufferpool2 input; check c2-poolmask");
        return false;
    }
    if (base.getTag() != c2::BaseBlock::nativeBlock) return false;
    const NativeHandle& handle = base.get<c2::BaseBlock::nativeBlock>();
    RangeInfo range;
    if (handle.fds.empty() || handle.fds[0].get() < 0 || !DecodeRange(block.meta.params, &range)) return false;
    WaitForFence(block.fence);

    out->fd.reset(::fcntl(handle.fds[0].get(), F_DUPFD_CLOEXEC, 0));
    const off_t end = ::lseek(out->fd.get(), 0, SEEK_END);
    if (end <= 0) return false;
    out->capacity = static_cast<uint64_t>(end);
    // C2HandleBuf of the DMA-BUF heap allocator: size (low, high) and a magic number.
    if (handle.ints.size() == 3 && static_cast<uint32_t>(handle.ints[2]) == 0xC2696F00u) {
        const uint64_t size = static_cast<uint64_t>(static_cast<uint32_t>(handle.ints[1])) << 32 |
                              static_cast<uint32_t>(handle.ints[0]);
        out->capacity = std::min(out->capacity, size);
    }
    out->offset = range.offset;
    out->length = range.length;
    return true;
}

void ToAidl(const std::vector<WorkResult>& works, c2::WorkBundle* out) {
    for (const WorkResult& w : works) {
        c2::Work work;
        work.input.flags = static_cast<int32_t>(w.input_flags);
        work.input.ordinal.timestampUs = w.ordinal.timestamp_us;
        work.input.ordinal.frameIndex = w.ordinal.frame_index;
        work.input.ordinal.customOrdinal = w.ordinal.custom;
        c2::Worklet worklet;
        worklet.output.flags = static_cast<int32_t>(w.output_flags);
        worklet.output.ordinal = work.input.ordinal;
        worklet.output.configUpdate.params = w.config_update;
        if (w.picture != nullptr) {
            AHardwareBuffer* raw = static_cast<const AndroidBuffer&>(*w.picture).get();
            AHardwareBuffer_acquire(raw);  // for the parcel
            HardwareBuffer parcel;
            parcel.reset(raw);
            c2::Block block;
            block.index = static_cast<int32_t>(out->baseBlocks.size());
            block.meta.params = EncodeRect(w.crop);
            out->baseBlocks.push_back(c2::BaseBlock::make<c2::BaseBlock::hwbBlock>(std::move(parcel)));
            c2::Buffer buffer;
            buffer.blocks.push_back(std::move(block));
            worklet.output.buffers.push_back(std::move(buffer));
        }
        if (w.packet != nullptr) {
            // C2HandleBuf of the DMA-BUF heap allocator: size (low, high) and a magic number.
            NativeHandle handle;
            handle.fds.emplace_back(::fcntl(w.packet->fd, F_DUPFD_CLOEXEC, 0));
            handle.ints = {static_cast<int32_t>(w.packet->capacity & 0xffffffffu),
                           static_cast<int32_t>(w.packet->capacity >> 32), static_cast<int32_t>(0xC2696F00u)};
            c2::Block block;
            block.index = static_cast<int32_t>(out->baseBlocks.size());
            block.meta.params = EncodeRange({0, w.packet->length});
            out->baseBlocks.push_back(c2::BaseBlock::make<c2::BaseBlock::nativeBlock>(std::move(handle)));
            c2::Buffer buffer;
            if (w.packet->sync) {
                AppendParam(&buffer.info.params, C2StreamPictureTypeMaskInfo::output(0u, C2Config::SYNC_FRAME));
            }
            buffer.blocks.push_back(std::move(block));
            worklet.output.buffers.push_back(std::move(buffer));
        }
        work.worklets.push_back(std::move(worklet));
        work.workletsProcessed = w.status == kC2Ok ? 1 : 0;
        work.result.status = w.status;
        out->works.push_back(std::move(work));
    }
}

class ListenerProxy : public ComponentListener {
public:
    explicit ListenerProxy(std::shared_ptr<c2::IComponentListener> remote) : remote_(std::move(remote)) {}

    bool OnWorkDone(const std::vector<WorkResult>& works) override {
        c2::WorkBundle bundle;
        ToAidl(works, &bundle);
        return remote_->onWorkDone(bundle).isOk();
    }
    void OnInputReleased(int64_t frame_index) override {
        c2::IComponentListener::InputBuffer b;
        b.frameIndex = frame_index;
        b.arrayIndex = 0;
        // A dead client is noticed by the death recipient.
        [[maybe_unused]] const ScopedAStatus status = remote_->onInputBuffersReleased({b});
    }
    void OnError(int32_t status) override {
        c2::Status s;
        s.status = kC2Ok;  // like AOSP: the framework then takes the second argument
        [[maybe_unused]] const ScopedAStatus sent = remote_->onError(s, status);
    }

private:
    const std::shared_ptr<c2::IComponentListener> remote_;
};

// ---- Component ----

class Component : public c2::BnComponent {
public:
    Component(V4l2Ops& ops, const CodecInfo& codec, const std::string& node,
              std::shared_ptr<c2::IComponentListener> listener, std::shared_ptr<void> session)
        : session_(std::move(session)),
          listener_(std::move(listener)),
          encoder_(codec.encoder),
          core_(MakeCore(ops, Config(codec, node), std::make_shared<ListenerProxy>(listener_))),
          interface_(MakeBinder<ComponentInterface>(core_->interface())),
          recipient_(AIBinder_DeathRecipient_new(&OnClientDied)) {
        AIBinder_DeathRecipient_setOnUnlinked(recipient_.get(), &OnUnlinked);
        Log(std::string(codec.name) + ": created");
    }
    ~Component() override {
        if (cookie_ != nullptr) AIBinder_unlinkToDeath(listener_->asBinder().get(), recipient_.get(), cookie_);
        core_->Release();
        Log(name() + ": destroyed");
    }

    // After construction, because it needs a weak reference.
    void WatchClient() {
        auto* cookie = new std::weak_ptr<Component>(ref<Component>());  // deleted by OnUnlinked, also on failure
        if (AIBinder_linkToDeath(listener_->asBinder().get(), recipient_.get(), cookie) == STATUS_OK) cookie_ = cookie;
    }

    ScopedAStatus createBlockPool(const BlockPoolAllocator& allocator, BlockPool* out) override {
        std::shared_ptr<BufferAllocator> igba;
        if (static_cast<uint32_t>(allocator.allocatorId) == kAllocatorIgba) {
            if (!allocator.gbAllocator || allocator.gbAllocator->igba == nullptr) {
                return Finish("createBlockPool", kC2BadValue, "no IGraphicBufferAllocator");
            }
            const int waitable = ::fcntl(allocator.gbAllocator->waitableFd.get(), F_DUPFD_CLOEXEC, 0);
            if (waitable < 0) return Finish("createBlockPool", kC2BadValue, "no waitable descriptor");
            igba = std::make_shared<Igba>(allocator.gbAllocator->igba, waitable);
        } else if (static_cast<uint32_t>(allocator.allocatorId) != kAllocatorGralloc) {
            return Finish("createBlockPool", kC2BadValue, Format("allocator %d", allocator.allocatorId));
        }
        const bool surface = igba != nullptr;
        const uint64_t id = core_->CreatePool(std::move(igba));
        Log(name() + Format(": output pool %" PRIu64 ", %s", id, surface ? "surface" : "own buffers"));
        out->blockPoolId = static_cast<int64_t>(id);
        out->configurable = MakeBinder<Configurable>("C2BlockPool:" + std::to_string(id), nullptr);
        return ScopedAStatus::ok();
    }
    ScopedAStatus destroyBlockPool(int64_t id) override {
        return Finish("destroyBlockPool", core_->DestroyPool(static_cast<uint64_t>(id)), Format("pool %" PRId64, id));
    }

    ScopedAStatus queue(const c2::WorkBundle& bundle) override {
        std::vector<InputWork> works(bundle.works.size());
        for (size_t i = 0; i < works.size(); ++i) {
            if (!FromAidl(bundle.works[i], bundle.baseBlocks, encoder_, &works[i])) {
                return Finish("queue", kC2Corrupted, "a work bundle cannot be read");
            }
        }
        return Finish("queue", core_->Queue(std::move(works)));
    }
    ScopedAStatus flush(c2::WorkBundle* out) override {
        std::vector<WorkResult> works;
        const int32_t status = core_->Flush(&works);
        if (status == kC2Ok) ToAidl(works, out);
        return Finish("flush", status);
    }
    ScopedAStatus drain(bool /*with_eos*/) override { return Finish("drain", core_->Drain()); }
    ScopedAStatus start() override {
        const int32_t status = core_->Start();
        if (status == kC2Ok) Log(name() + ": started");
        return Finish("start", status);
    }
    ScopedAStatus stop() override { return Finish("stop", core_->Stop()); }
    ScopedAStatus reset() override { return Finish("reset", core_->Reset()); }
    ScopedAStatus release() override {
        const int32_t status = core_->Release();
        const std::lock_guard<std::mutex> lock(session_mu_);
        session_.reset();
        return ToStatus(status);
    }
    ScopedAStatus getInterface(std::shared_ptr<c2::IComponentInterface>* out) override {
        *out = interface_;
        return ScopedAStatus::ok();
    }

    ScopedAStatus configureVideoTunnel(int32_t, NativeHandle*) override { return ToStatus(kC2Omitted); }
    ScopedAStatus connectToInputSurface(const std::shared_ptr<c2::IInputSurface>&,
                                        std::shared_ptr<c2::IInputSurfaceConnection>*) override {
        return ToStatus(kC2Omitted);
    }
    ScopedAStatus asInputSink(std::shared_ptr<c2::IInputSink>*) override { return ToStatus(kC2Omitted); }

private:
    std::string name() const { return core_->interface()->codec().name; }

    // Logs a failure of a call. The number of lines is limited, for a client that goes on calling.
    ScopedAStatus Finish(const char* call, int32_t status, const std::string& why = std::string()) {
        constexpr uint32_t kMaxLines = 16;
        if (status != kC2Ok && failures_.fetch_add(1) < kMaxLines) {
            LogError(name() + ": " + call + "() failed, " + StatusText(status) + (why.empty() ? why : ", " + why));
        }
        return ToStatus(status);
    }

    static ComponentConfig Config(const CodecInfo& codec, const std::string& node) {
        ComponentConfig c;
        c.codec = &codec;
        c.node = node;
        c.layout = GrallocNv12Layout;
        c.local_allocate = AllocateLocal;
        c.log = Log;
        c.encoder_capture_size = DebugCaptureSize();
        return c;
    }
    static void OnClientDied(void* cookie) {
        if (const std::shared_ptr<Component> self = static_cast<std::weak_ptr<Component>*>(cookie)->lock()) {
            Log("the client died");
            self->release();
        }
    }
    static void OnUnlinked(void* cookie) { delete static_cast<std::weak_ptr<Component>*>(cookie); }

    std::mutex session_mu_;
    std::shared_ptr<void> session_;
    const std::shared_ptr<c2::IComponentListener> listener_;
    const bool encoder_;
    const std::unique_ptr<CodecCore> core_;
    const std::shared_ptr<ComponentInterface> interface_;
    ndk::ScopedAIBinder_DeathRecipient recipient_;
    void* cookie_ = nullptr;
    std::atomic<uint32_t> failures_{0};
};

// ---- Store ----

// Input comes as plain descriptors (see C2PortAllocatorsTuning in w737_c2_interface.h), so nobody should
// register a buffer pool here. The interface does not allow to return no manager.
class StubClientManager : public pool2::BnClientManager {
public:
    ScopedAStatus registerSender(const std::shared_ptr<pool2::IAccessor>&, Registration*) override { return Refuse(); }
    ScopedAStatus registerPassiveSender(const std::shared_ptr<pool2::IAccessor>&, Registration*) override {
        return Refuse();
    }

private:
    static ScopedAStatus Refuse() {
        LogError("unexpected bufferpool2 registerSender; check c2-poolmask");
        return ScopedAStatus::fromServiceSpecificError(pool2::ResultStatus::CRITICAL_ERROR);
    }
};

class ComponentStore : public c2::BnComponentStore {
public:
    // No decoders if node is empty, no encoders if encoder_node is.
    ComponentStore(V4l2Ops& ops, std::string node, const VenusCaps& caps, std::string encoder_node)
        : ops_(ops),
          node_(std::move(node)),
          encoder_node_(std::move(encoder_node)),
          configurable_(MakeBinder<Configurable>("w737.venus", nullptr)),
          pool_manager_(MakeBinder<StubClientManager>()),
          reference_(kCodecs[0]),
          encoder_reference_(kEncoders[0]) {
        if (!encoder_node_.empty()) {
            const int fd = ops_.Open(encoder_node_.c_str());
            for (const CodecInfo& codec : kEncoders) {
                if (fd >= 0 && HasFormat(ops_, fd, V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE, codec.fourcc)) codecs_.push_back(&codec);
            }
            if (fd >= 0) ops_.Close(fd);
        }
        if (node_.empty()) return;
        for (const CodecInfo& codec : kCodecs) {
            for (const VenusCaps::Codec& c : caps.codecs) {
                if (c.fourcc == codec.fourcc && c.accepted) codecs_.push_back(&codec);
            }
        }
    }
    size_t codec_count() const { return codecs_.size(); }

    ScopedAStatus listComponents(std::vector<ComponentTraits>* out) override {
        for (const CodecInfo* codec : codecs_) {
            ComponentTraits t;
            t.name = codec->name;
            t.domain = ComponentTraits::Domain::VIDEO;
            t.kind = codec->encoder ? ComponentTraits::Kind::ENCODER : ComponentTraits::Kind::DECODER;
            t.rank = 100;  // the same as in media_codecs_v4l2_c2_video.xml
            t.mediaType = codec->media_type;
            out->push_back(std::move(t));
        }
        return ScopedAStatus::ok();
    }
    ScopedAStatus createComponent(const std::string& name, const std::shared_ptr<c2::IComponentListener>& listener,
                                  const std::shared_ptr<pool2::IClientManager>&,
                                  std::shared_ptr<c2::IComponent>* out) override {
        const CodecInfo* codec = Find(name);
        if (codec == nullptr) return ToStatus(kC2NotFound);
        if (listener == nullptr) return ToStatus(kC2BadValue);
        std::shared_ptr<void> session = (codec->encoder ? encoder_sessions_ : sessions_).TryAcquire();
        if (session == nullptr) {
            Log(Format("%s: refused, %d sessions are open", name.c_str(),
                       codec->encoder ? kMaxEncoderSessions : kMaxSessions));
            return ToStatus(kC2NoMemory);
        }
        const auto component = MakeBinder<Component>(ops_, *codec, codec->encoder ? encoder_node_ : node_, listener,
                                                     std::move(session));
        component->WatchClient();
        *out = component;
        return ScopedAStatus::ok();
    }
    ScopedAStatus createInterface(const std::string& name, std::shared_ptr<c2::IComponentInterface>* out) override {
        const CodecInfo* codec = Find(name);
        if (codec == nullptr) return ToStatus(kC2NotFound);
        *out = MakeBinder<ComponentInterface>(std::make_shared<W737C2Interface>(*codec));
        return ScopedAStatus::ok();
    }
    ScopedAStatus getStructDescriptors(const std::vector<int32_t>& indices,
                                       std::vector<c2::StructDescriptor>* out) override {
        // The list has the length of the request also when something is missing.
        int32_t status = kC2Ok;
        for (const int32_t index : indices) {
            StructInfo s;
            if (!reference_.Describe(static_cast<uint32_t>(index), &s) &&
                !encoder_reference_.Describe(static_cast<uint32_t>(index), &s)) {
                status = kC2NotFound;
            }
            out->push_back(ToAidl(s));
        }
        return ToStatus(status);
    }
    ScopedAStatus getConfigurable(std::shared_ptr<c2::IConfigurable>* out) override {
        *out = configurable_;
        return ScopedAStatus::ok();
    }
    ScopedAStatus getPoolClientManager(std::shared_ptr<pool2::IClientManager>* out) override {
        *out = pool_manager_;
        return ScopedAStatus::ok();
    }
    ScopedAStatus copyBuffer(const c2::Buffer&, const c2::Buffer&) override { return ToStatus(kC2Omitted); }
    ScopedAStatus createInputSurface(std::shared_ptr<c2::IInputSurface>*) override { return ToStatus(kC2Omitted); }

private:
    const CodecInfo* Find(const std::string& name) const {
        for (const CodecInfo* codec : codecs_) {
            if (name == codec->name) return codec;
        }
        return nullptr;
    }

    V4l2Ops& ops_;
    const std::string node_, encoder_node_;
    std::vector<const CodecInfo*> codecs_;
    const std::shared_ptr<Configurable> configurable_;
    const std::shared_ptr<StubClientManager> pool_manager_;
    // For getStructDescriptors: the types are the same for every decoder and for every encoder.
    const W737C2Interface reference_, encoder_reference_;
    SessionLimiter sessions_{kMaxSessions}, encoder_sessions_{kMaxEncoderSessions};
};

bool Disabled(const char* property) {
    char value[PROP_VALUE_MAX] = {};
    __system_property_get(property, value);
    return std::string_view(value) == "1" || std::string_view(value) == "true";
}

int RunService() {
    static PosixV4l2Ops ops;
    std::string node, encoder_node;
    VenusCaps caps;
    if (Disabled("persist.vendor.w737.codec2.disable")) {
        Log("disabled by persist.vendor.w737.codec2.disable, offering no codecs");
    } else {
        int error = 0;
        node = FindVenusNode(ops, VenusNode::kDecoder, &error);
        if (node.empty()) {
            Log(Format("no Venus decoder (%s), offering no codecs", std::strerror(-error)));
        } else if (const int rc = ProbeVenusCaps(ops, node, &caps); rc < 0) {
            Log(Format("%s: %s, offering no codecs", node.c_str(), std::strerror(-rc)));
            node.clear();
        }
        if (Disabled("persist.vendor.w737.codec2.encoder.disable")) {
            Log("encoders are disabled by persist.vendor.w737.codec2.encoder.disable");
        } else if (!node.empty()) {
            encoder_node = FindVenusNode(ops, VenusNode::kEncoder, &error);
            if (encoder_node.empty()) Log(Format("no Venus encoder (%s)", std::strerror(-error)));
        }
    }

    ABinderProcess_setThreadPoolMaxThreadCount(4);
    ABinderProcess_startThreadPool();
    const auto store = MakeBinder<ComponentStore>(ops, node, caps, encoder_node);
    const std::string name = std::string(c2::IComponentStore::descriptor) + "/default";
    const ndk::SpAIBinder binder = store->asBinder();
    const binder_status_t status = AServiceManager_addService(binder.get(), name.c_str());
    if (status != STATUS_OK) {
        Log(Format("cannot register %s, status %d", name.c_str(), status));
        return 1;
    }
    Log(Format("registered %s with %zu codecs, decoders on %s, encoders on %s", name.c_str(), store->codec_count(),
               node.empty() ? "no device" : node.c_str(), encoder_node.empty() ? "no device" : encoder_node.c_str()));
    ABinderProcess_joinThreadPool();
    return 1;
}

bool CheckGrallocLayout() {
    for (uint32_t width = 2; width <= 4096; width += 62) {
        for (uint32_t height = 2; height <= 2304; height += 14) {
            const Nv12Layout g = GrallocNv12Layout(width, height);
            const Nv12Layout r = ReferenceNv12Layout(width, height);
            // Same buffer if someone on the way replaces the format.
            const Nv12Layout any = GrallocLayout(width, height, kPixelFormatImplDefined);
            if (any.stride != g.stride || any.uv_offset != g.uv_offset || any.pixel_bytes != g.pixel_bytes ||
                any.alloc_size != g.alloc_size) {
                Log(Format("FAIL gralloc IMPLEMENTATION_DEFINED is not NV12 at %ux%u", width, height));
                return false;
            }
            if (g.stride != r.stride || g.uv_offset != r.uv_offset || g.pixel_bytes != r.pixel_bytes ||
                g.alloc_size < r.alloc_size) {
                Log(Format("FAIL gralloc NV12 layout differs from Venus at %ux%u", width, height));
                return false;
            }
        }
    }
    Log("gralloc NV12 layout: ok");
    return true;
}

}  // namespace
}  // namespace w737::codec2

int main(int argc, char** argv) {
    using namespace w737::codec2;
    const std::string_view mode = argc > 1 ? argv[1] : "";
    if (mode == "--self-test") {
        if (!CheckGrallocLayout()) return 1;
        selftest::RunAll(Log);  // these exit with 1 at the first failure
        selftest::RunCodec2(Log);
        selftest::RunEncoder(Log);
        Log("w737_codec2 self-test: PASS");
        return 0;
    }
    if (mode == "--probe") {
        PosixV4l2Ops ops;
        const int failures = RunProbe(ops, GrallocNv12Layout, Log).failures;
        return failures + RunEncoderProbe(ops, GrallocNv12Layout, Log, DebugCaptureSize()) == 0 ? 0 : 1;
    }
    if (!mode.empty()) {
        std::fprintf(stderr, "usage: %s [--self-test | --probe]\n", argv[0]);
        return 2;
    }
    return RunService();
}
