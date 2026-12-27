// SPDX-License-Identifier: Apache-2.0
// android.hardware.camera.provider.ICameraProvider/internal/0 for the two cameras of the SM-W737PZ, on libcamera.
//
// libcamera's own Android HAL is not used: it wants NV12 and a list of frame durations from the camera, and the software
// ISP has neither. Here libcamera delivers one XRGB8888 picture, and every stream of Android is made from it.
//
//   (no argument)               the service
//   --shot <back|front> <file>  one JPEG without Android's camera service, for tests

#include "w737_camera_convert.h"
#include "w737_camera_engine.h"
#include "w737_camera_focus.h"
#include "w737_camera_lens.h"
#include "w737_camera_metadata.h"

#include "../audio/w737_fmq.h"
#include "../gralloc/w737_gralloc_handle.h"

#include <aidl/android/hardware/camera/common/CameraDeviceStatus.h>
#include <aidl/android/hardware/camera/common/Status.h>
#include <aidl/android/hardware/camera/device/BnCameraDevice.h>
#include <aidl/android/hardware/camera/device/BnCameraDeviceSession.h>
#include <aidl/android/hardware/camera/device/ICameraDeviceCallback.h>
#include <aidl/android/hardware/camera/provider/BnCameraProvider.h>
#include <aidl/android/hardware/graphics/common/Dataspace.h>

#include <android/binder_manager.h>
#include <android/binder_process.h>
#include <android/binder_stability.h>

#include <poll.h>
#include <sys/stat.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <deque>
#include <map>
#include <string>
#include <thread>
#include <utility>

namespace w737::camera {
namespace {

namespace acommon = ::aidl::android::hardware::camera::common;
namespace adevice = ::aidl::android::hardware::camera::device;
namespace aprovider = ::aidl::android::hardware::camera::provider;
using ::aidl::android::hardware::common::NativeHandle;
using ::aidl::android::hardware::common::fmq::MQDescriptor;
using ::aidl::android::hardware::common::fmq::SynchronizedReadWrite;
using ::aidl::android::hardware::graphics::common::BufferUsage;
using ::aidl::android::hardware::graphics::common::Dataspace;
using ::aidl::android::hardware::graphics::common::PixelFormat;
using ::ndk::ScopedAStatus;

constexpr const char* kInstance = "android.hardware.camera.provider.ICameraProvider/internal/0";
constexpr const char* kDevicePrefix = "device@1.1/internal/";
constexpr int kWarmUpFrames = 12;  // the first pictures are dark and have a green tint
constexpr int kFrameTimeoutMs = 3000;
constexpr size_t kSettingsQueueBytes = 1 << 20;

ScopedAStatus error(acommon::Status status) {
    return ScopedAStatus::fromServiceSpecificError(static_cast<int32_t>(status));
}

template <typename T>
T* vintf(T* binder) {
    AIBinder_markVintfStability(binder->asBinder().get());
    return binder;
}

// A buffer of Android: its memory and where the planes are.
struct Buffer {
    std::unique_ptr<DmaMap> map;
    uint32_t drm_format{0};
    uint32_t planes{0};
    uint32_t strides[2]{};
    uint32_t offsets[2]{};

    static std::shared_ptr<Buffer> from_handle(const NativeHandle& handle) {
        std::vector<int32_t> raw;
        raw.reserve(3 + handle.fds.size() + handle.ints.size());
        raw.push_back(static_cast<int32_t>(sizeof(native_handle_t)));
        raw.push_back(static_cast<int32_t>(handle.fds.size()));
        raw.push_back(static_cast<int32_t>(handle.ints.size()));
        for (const auto& fd : handle.fds) raw.push_back(fd.get());
        raw.insert(raw.end(), handle.ints.begin(), handle.ints.end());
        const auto* h = gralloc::from_native_handle(reinterpret_cast<const native_handle_t*>(raw.data()));
        if (!h) {
            CLOGE("not a buffer of our allocator (%zu fds, %zu ints)", handle.fds.size(), handle.ints.size());
            return nullptr;
        }
        auto out = std::make_shared<Buffer>();
        out->drm_format = h->drm_format;
        out->planes = h->num_planes;
        for (int i = 0; i < 2; ++i) {
            out->strides[i] = h->strides[i];
            out->offsets[i] = h->offsets[i];
        }
        out->map = std::make_unique<DmaMap>(h->dma_fd, h->meta_offset, true);
        if (!out->map->data()) {
            CLOGE("cannot map a buffer: %s", std::strerror(errno));
            return nullptr;
        }
        return out;
    }

    bool holds(int w, int h) const {
        const size_t size = map->size();
        const auto rows = static_cast<size_t>(h), columns = static_cast<size_t>(w);
        if (drm_format == gralloc::kDrmFormatNv12 || drm_format == gralloc::kDrmFormatNv21) {
            return planes == 2 && strides[0] >= columns && strides[1] >= (columns + 1) / 2 * 2 &&
                   offsets[0] + strides[0] * rows <= size && offsets[1] + strides[1] * ((rows + 1) / 2) <= size;
        }
        return strides[0] >= columns * 4 && offsets[0] + strides[0] * rows <= size;
    }
};

// Puts the picture into an uncompressed buffer.
bool fill(Converter& converter, const ArgbView& picture, const Buffer& buffer) {
    if (!buffer.holds(picture.w, picture.h)) {
        CLOGE("a %dx%d picture does not fit into its buffer", picture.w, picture.h);
        return false;
    }
    uint8_t* const base = buffer.map->data();
    bool ok = false;
    buffer.map->begin();
    if (buffer.drm_format == gralloc::kDrmFormatNv12 || buffer.drm_format == gralloc::kDrmFormatNv21) {
        ok = converter.to_nv12(picture, base + buffer.offsets[0], static_cast<int>(buffer.strides[0]),
                               base + buffer.offsets[1], static_cast<int>(buffer.strides[1]),
                               buffer.drm_format == gralloc::kDrmFormatNv21);
    } else if (buffer.drm_format == gralloc::kDrmFormatAbgr8888 || buffer.drm_format == gralloc::kDrmFormatXbgr8888) {
        ok = converter.to_rgba(picture, base + buffer.offsets[0], static_cast<int>(buffer.strides[0]));
    } else {
        CLOGE("no conversion to DRM format 0x%x", buffer.drm_format);
    }
    buffer.map->end();
    return ok;
}

// The file at the start of the buffer, CameraBlob {JPEG, length} at the end of the size Android gave the stream.
bool fill_blob(const std::vector<uint8_t>& file, const Buffer& buffer, int32_t blob_size) {
    const size_t trailer = 2 * sizeof(int32_t);
    const auto size = static_cast<size_t>(std::max(blob_size, 0));
    if (file.empty() || size < trailer || size > buffer.map->size() || file.size() > size - trailer) {
        CLOGE("a JPEG of %zu bytes does not fit into %d bytes", file.size(), blob_size);
        return false;
    }
    const int32_t blob[2] = {0xFF, static_cast<int32_t>(file.size())};
    buffer.map->begin();
    std::memcpy(buffer.map->data(), file.data(), file.size());
    std::memcpy(buffer.map->data() + size - trailer, blob, trailer);
    buffer.map->end();
    return true;
}

bool wait_fence(const NativeHandle& fence) {
    if (fence.fds.empty() || fence.fds[0].get() < 0) return true;
    pollfd p{fence.fds[0].get(), POLLIN, 0};
    int ret;
    do {
        ret = ::poll(&p, 1, 1000);
    } while (ret < 0 && errno == EINTR);
    return ret > 0 && (p.revents & (POLLERR | POLLNVAL)) == 0;
}

// Keeps both sensors powered while a camera is in use, and for a moment after it.
//
// A sensor without power pulls the lines of its I2C bus down. If the other camera keeps the bus controller (CCI) awake
// meanwhile, the controller takes that for a transfer and the next one times out: rear, front, rear failed every time on
// 2026-12-27. With a pause the controller sleeps and is set up again, and it works. So: no power cycle while one runs.
class SensorPower {
public:
    void hold() {
        const std::lock_guard<std::mutex> lock(mutex_);
        ++generation_;
        if (!on_) set("on");
        on_ = true;
    }
    void let_go() {
        const std::lock_guard<std::mutex> lock(mutex_);
        const uint64_t mine = ++generation_;
        std::thread([this, mine] {
            ::usleep(2500000);  // longer than the controller needs to fall asleep
            const std::lock_guard<std::mutex> later(mutex_);
            if (generation_ != mine) return;
            set("auto");
            on_ = false;
        }).detach();
    }
    void reset() {
        const std::lock_guard<std::mutex> lock(mutex_);
        set("auto");
    }

private:
    static void set(const char* value) {
        DIR* const dir = ::opendir("/sys/bus/i2c/devices");
        if (!dir) return;
        while (const dirent* e = ::readdir(dir)) {
            const std::string node = std::string("/sys/bus/i2c/devices/") + e->d_name;
            char driver[128]{};
            if (::readlink((node + "/driver").c_str(), driver, sizeof(driver) - 1) <= 0 || !std::strstr(driver, "s5k")) continue;
            const int fd = ::open((node + "/power/control").c_str(), O_WRONLY | O_CLOEXEC);
            const auto size = static_cast<ssize_t>(std::strlen(value));
            if (fd < 0 || ::write(fd, value, static_cast<size_t>(size)) != size) {
                CLOGE("%s/power/control: %s", node.c_str(), std::strerror(errno));
            }
            if (fd >= 0) ::close(fd);
        }
        ::closedir(dir);
    }

    std::mutex mutex_;
    uint64_t generation_{0};
    bool on_{false};
};
SensorPower g_power;

class Session : public adevice::BnCameraDeviceSession {
public:
    Session(const CameraInfo& info, std::shared_ptr<libcamera::Camera> camera,
            std::shared_ptr<adevice::ICameraDeviceCallback> callback)
        : info_(info), engine_(std::move(camera)), callback_(std::move(callback)) {}
    ~Session() override { shut_down(); }

    bool init() {
        if (!requests_queue_.init(kSettingsQueueBytes) || !results_queue_.init(kSettingsQueueBytes)) return false;
        if (!engine_.open()) return false;
        open_ = true;
        worker_ = std::thread([this] { work(); });
        return true;
    }
    bool is_open() const { return open_; }

    ScopedAStatus close() override {
        shut_down();
        return ScopedAStatus::ok();
    }

    ScopedAStatus configureStreams(const adevice::StreamConfiguration& in, std::vector<adevice::HalStream>* out) override {
        if (!open_) return error(acommon::Status::INTERNAL_ERROR);
        if (!supported(info_, in)) return error(acommon::Status::ILLEGAL_ARGUMENT);
        drop_requests(false);
        const std::lock_guard<std::mutex> lock(mutex_);
        streams_.clear();
        buffers_.clear();
        out->clear();
        for (const adevice::Stream& s : in.streams) {
            const bool blob = s.format == PixelFormat::BLOB;
            streams_[s.id] = {s.width, s.height, blob, s.bufferSize};
            adevice::HalStream hal;
            hal.id = s.id;
            hal.overrideFormat = s.format == PixelFormat::IMPLEMENTATION_DEFINED ? PixelFormat::YCBCR_420_888 : s.format;
            hal.producerUsage = static_cast<BufferUsage>(static_cast<int64_t>(BufferUsage::CPU_WRITE_OFTEN) |
                                                         static_cast<int64_t>(BufferUsage::CAMERA_OUTPUT));
            hal.consumerUsage = static_cast<BufferUsage>(0);
            hal.maxBuffers = blob ? 2 : 4;
            hal.overrideDataSpace = blob ? s.dataSpace : Dataspace::JFIF;
            hal.supportOffline = false;
            out->push_back(std::move(hal));
            CLOGI("stream %d: %dx%d format 0x%x usage 0x%llx size %d", s.id, s.width, s.height, static_cast<int>(s.format),
                  static_cast<unsigned long long>(s.usage), s.bufferSize);
        }
        return ScopedAStatus::ok();
    }

    ScopedAStatus constructDefaultRequestSettings(adevice::RequestTemplate type, adevice::CameraMetadata* out) override {
        const auto id = static_cast<int32_t>(type);
        if (id < 1 || id > 4) return error(acommon::Status::ILLEGAL_ARGUMENT);  // no reprocessing, no manual control
        out->metadata = default_request(info_, id).bytes();
        return ScopedAStatus::ok();
    }

    ScopedAStatus flush() override {
        drop_requests(false);
        return ScopedAStatus::ok();
    }

    ScopedAStatus getCaptureRequestMetadataQueue(MQDescriptor<int8_t, SynchronizedReadWrite>* out) override {
        return requests_queue_.fillDescriptor(out) ? ScopedAStatus::ok() : error(acommon::Status::INTERNAL_ERROR);
    }
    ScopedAStatus getCaptureResultMetadataQueue(MQDescriptor<int8_t, SynchronizedReadWrite>* out) override {
        return results_queue_.fillDescriptor(out) ? ScopedAStatus::ok() : error(acommon::Status::INTERNAL_ERROR);
    }

    ScopedAStatus isReconfigurationRequired(const adevice::CameraMetadata&, const adevice::CameraMetadata&,
                                            bool* out) override {
        *out = false;
        return ScopedAStatus::ok();
    }

    ScopedAStatus processCaptureRequest(const std::vector<adevice::CaptureRequest>& in,
                                        const std::vector<adevice::BufferCache>& remove, int32_t* done) override {
        *done = 0;
        if (!open_) return error(acommon::Status::INTERNAL_ERROR);
        const std::lock_guard<std::mutex> lock(mutex_);
        for (const adevice::BufferCache& b : remove) buffers_.erase({b.streamId, b.bufferId});
        for (const adevice::CaptureRequest& r : in) {
            Pending p;
            p.frame = r.frameNumber;
            if (r.fmqSettingsSize > 0) {
                if (r.fmqSettingsSize > static_cast<int64_t>(kSettingsQueueBytes)) {
                    return error(acommon::Status::ILLEGAL_ARGUMENT);
                }
                std::vector<int8_t> bytes(static_cast<size_t>(r.fmqSettingsSize));
                if (!requests_queue_.read(bytes.data(), bytes.size())) return error(acommon::Status::ILLEGAL_ARGUMENT);
                settings_.assign(bytes.begin(), bytes.end());
            } else if (!r.settings.metadata.empty()) {
                settings_ = r.settings.metadata;
            }
            if (settings_.empty() || r.outputBuffers.empty() || r.inputBuffer.streamId != -1) {
                return error(acommon::Status::ILLEGAL_ARGUMENT);
            }
            p.settings = settings_;
            for (const adevice::StreamBuffer& b : r.outputBuffers) {
                const auto stream = streams_.find(b.streamId);
                if (stream == streams_.end()) return error(acommon::Status::ILLEGAL_ARGUMENT);
                const auto key = std::make_pair(b.streamId, b.bufferId);
                auto known = buffers_.find(key);
                if (known == buffers_.end()) {
                    auto buffer = Buffer::from_handle(b.buffer);
                    if (!buffer) return error(acommon::Status::ILLEGAL_ARGUMENT);
                    known = buffers_.emplace(key, std::move(buffer)).first;
                }
                Output o;
                o.stream = b.streamId;
                o.buffer_id = b.bufferId;
                o.what = stream->second;
                o.buffer = known->second;
                for (const auto& fd : b.acquireFence.fds) o.fence.fds.emplace_back(::dup(fd.get()));
                p.outputs.push_back(std::move(o));
            }
            queue_.push_back(std::move(p));
            ++*done;
        }
        wake_.notify_all();
        return ScopedAStatus::ok();
    }

    ScopedAStatus signalStreamFlush(const std::vector<int32_t>&, int32_t) override { return ScopedAStatus::ok(); }
    ScopedAStatus switchToOffline(const std::vector<int32_t>&, adevice::CameraOfflineSessionInfo*,
                                  std::shared_ptr<adevice::ICameraOfflineSession>*) override {
        return error(acommon::Status::ILLEGAL_ARGUMENT);
    }
    ScopedAStatus repeatingRequestEnd(int32_t, const std::vector<int32_t>&) override { return ScopedAStatus::ok(); }

    static bool supported(const CameraInfo& info, const adevice::StreamConfiguration& in) {
        if (in.streams.empty() || in.streams.size() > 3 || in.operationMode != adevice::StreamConfigurationMode::NORMAL_MODE) {
            return false;
        }
        int blobs = 0;
        for (const adevice::Stream& s : in.streams) {
            const bool blob = s.format == PixelFormat::BLOB;
            const bool plain = s.format == PixelFormat::YCBCR_420_888 || s.format == PixelFormat::IMPLEMENTATION_DEFINED;
            const auto sizes = picture_sizes(info);
            const bool size = std::any_of(sizes.begin(), sizes.end(),
                                          [&](const PictureSize& p) { return p.w == s.width && p.h == s.height; });
            blobs += blob;
            if (s.streamType != adevice::StreamType::OUTPUT || s.rotation != adevice::StreamRotation::ROTATION_0 ||
                !(blob || plain) || !size || !s.physicalCameraId.empty()) {
                CLOGE("stream %d not supported: %dx%d format 0x%x", s.id, s.width, s.height, static_cast<int>(s.format));
                return false;
            }
        }
        return blobs <= 1;
    }

private:
    struct StreamInfo {
        int32_t w{0}, h{0};
        bool blob{false};
        int32_t blob_size{0};
    };
    struct Output {
        int32_t stream{0};
        int64_t buffer_id{0};
        StreamInfo what;
        std::shared_ptr<Buffer> buffer;
        NativeHandle fence;
    };
    struct Pending {
        int32_t frame{0};
        std::vector<uint8_t> settings;
        std::vector<Output> outputs;
    };

    // Gives back everything that waits, and waits for the request that is being worked on.
    void drop_requests(bool stopping) {
        std::deque<Pending> dropped;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            if (stopping) open_ = false;
            dropped.swap(queue_);
            wake_.notify_all();
            idle_.wait(lock, [this] { return !busy_; });
        }
        for (Pending& p : dropped) fail(p);
    }

    void shut_down() {
        const std::lock_guard<std::mutex> once(closing_);
        if (!worker_.joinable()) return;
        drop_requests(true);
        worker_.join();
        lens_.park();
        engine_.close();
        g_power.let_go();
        CLOGI("closed");
    }

    void work() {
        while (true) {
            Pending p;
            {
                std::unique_lock<std::mutex> lock(mutex_);
                wake_.wait(lock, [this] { return !open_ || !queue_.empty(); });
                if (!open_) return;
                p = std::move(queue_.front());
                queue_.pop_front();
                busy_ = true;
            }
            handle(p);
            {
                const std::lock_guard<std::mutex> lock(mutex_);
                busy_ = false;
            }
            idle_.notify_all();
        }
    }

    bool get_frame(const Pending& p, SourceFrame* frame) {
        bool every_pixel = false;
        for (const Output& o : p.outputs) every_pixel = every_pixel || needs_full_mode(info_, o.what.w, o.what.h, o.what.blob);
        const bool full = every_pixel || info_.small_is_cut;  // the sensor mode
        const bool changed = !engine_.running() || full != full_;
        Engine::halve(info_.small_is_cut && !every_pixel);
        // libcamera cuts a border of a few pixels, so ask for a bit less than the sensor mode has
        const int w = full ? info_.full_w : info_.small_w;
        const int h = full ? info_.full_h : info_.small_h;
        if (changed) {
            lens_.park();  // the sensor takes the supply of the lens away
            if (!engine_.start(w - 16, h - 16)) return false;
            full_ = full;
            last_ = kWarmUpFrames;
            count_ = 0;
            if (!raise_lens()) return false;
        }
        if (!engine_.wait(last_, kFrameTimeoutMs, frame, every_pixel)) return false;
        last_ = frame->number;
        return true;
    }

    // After a start of the sensor: opens the lens with the first picture and puts it where it was.
    bool raise_lens() {
        if (info_.front) return true;
        SourceFrame first;
        if (!engine_.wait(0, kFrameTimeoutMs, &first)) return false;
        engine_.release(first);
        if (!lens_.open()) return true;
        for (int i = 0; i < 100 && !lens_.step(hold_); ++i) ::usleep(8000);
        return true;
    }

    // One step of the autofocus per picture. Continuous modes sweep once, when the exposure has settled, and then hold.
    uint8_t focus(const Metadata& settings, const ArgbView& source, const SourceFrame& frame) {
        if (info_.front || !lens_.open()) return ANDROID_CONTROL_AF_STATE_INACTIVE;
        const uint8_t mode = settings.u8(ANDROID_CONTROL_AF_MODE, ANDROID_CONTROL_AF_MODE_OFF);
        const uint8_t trigger = settings.u8(ANDROID_CONTROL_AF_TRIGGER, ANDROID_CONTROL_AF_TRIGGER_IDLE);
        const bool touch = mode == ANDROID_CONTROL_AF_MODE_AUTO || mode == ANDROID_CONTROL_AF_MODE_MACRO;
        const bool continuous = mode == ANDROID_CONTROL_AF_MODE_CONTINUOUS_PICTURE ||
                                mode == ANDROID_CONTROL_AF_MODE_CONTINUOUS_VIDEO;
        // A full picture between halved ones (a photo) says nothing about the sharpness of the others
        const bool comparable = !info_.small_is_cut || !frame.full;
        if (trigger == ANDROID_CONTROL_AF_TRIGGER_CANCEL) {
            locked_ = false;
            if (touch) sweep_.cancel();
        } else if (trigger == ANDROID_CONTROL_AF_TRIGGER_START) {
            locked_ = true;
            if (touch) begin_sweep(settings, source);
        }
        if (continuous && !swept_ && comparable && (frame.steady || frame.number > 90)) begin_sweep(settings, source);
        if (sweep_.active()) {
            const double top = static_cast<double>(area_.y) / std::max(1, source.h);
            if (lens_.step(sweep_.target()) && comparable && lens_.still_during(frame.timestamp_ns, frame.exposure_ns, top)) {
                const double value = sharpness(source.data, source.stride, area_.x, area_.y, area_.w, area_.h);
                const int at = sweep_.target();
                sweep_.measured(value);
                CLOGI("focus: %d -> %.1f (picture %llu)", at, value, static_cast<unsigned long long>(frame.number));
                lens_.step(sweep_.target());  // at once, not with the next picture
                if (!sweep_.active()) {
                    hold_ = sweep_.target();
                    CLOGI("focus: %s, lens at %d", sweep_.focused() ? "sharp" : "nothing to focus on", hold_);
                }
            }
        } else {
            lens_.step(hold_);
        }
        if (sweep_.active()) {
            return touch ? ANDROID_CONTROL_AF_STATE_ACTIVE_SCAN : ANDROID_CONTROL_AF_STATE_PASSIVE_SCAN;
        }
        if (locked_ && (touch || continuous)) {
            return sweep_.focused() ? ANDROID_CONTROL_AF_STATE_FOCUSED_LOCKED : ANDROID_CONTROL_AF_STATE_NOT_FOCUSED_LOCKED;
        }
        if (!continuous || !swept_) return ANDROID_CONTROL_AF_STATE_INACTIVE;
        return sweep_.focused() ? ANDROID_CONTROL_AF_STATE_PASSIVE_FOCUSED : ANDROID_CONTROL_AF_STATE_PASSIVE_UNFOCUSED;
    }

    // Around the touched point, otherwise the middle third.
    void begin_sweep(const Metadata& settings, const ArgbView& source) {
        area_ = {source.w / 3, source.h / 3, source.w / 3, source.h / 3};
        camera_metadata_ro_entry_t r{};
        if (settings.find(ANDROID_CONTROL_AF_REGIONS, &r) && r.count >= 5 && r.data.i32[4] > 0 &&
            r.data.i32[2] > r.data.i32[0] && r.data.i32[3] > r.data.i32[1]) {
            const int w = std::clamp((r.data.i32[2] - r.data.i32[0]) * source.w / info_.full_w, source.w / 8, source.w / 2);
            const int h = std::clamp((r.data.i32[3] - r.data.i32[1]) * source.h / info_.full_h, source.h / 8, source.h / 2);
            const int cx = (r.data.i32[0] + r.data.i32[2]) / 2 * source.w / info_.full_w;
            const int cy = (r.data.i32[1] + r.data.i32[3]) / 2 * source.h / info_.full_h;
            area_ = {std::clamp(cx - w / 2, 0, source.w - w), std::clamp(cy - h / 2, 0, source.h - h), w, h};
        }
        swept_ = true;
        sweep_.begin();
    }

    void handle(Pending& p) {
        SourceFrame frame;
        if (!get_frame(p, &frame)) {
            CLOGE("no picture for request %d", p.frame);
            lens_.park();
            engine_.stop();
            fail(p);
            return;
        }
        const Metadata settings(p.settings);
        if (settings.entries() == 0) CLOGE("request %d: the settings of the application are not readable", p.frame);
        FrameFacts facts;
        facts.timestamp_ns = frame.timestamp_ns;
        facts.exposure_ns = frame.exposure_ns;
        facts.iso = std::clamp(static_cast<int32_t>(frame.gain * 100.0f / 32.0f), 100, 1600);  // gain code 32 = 1x

        adevice::ShutterMsg shutter;
        shutter.frameNumber = p.frame;
        shutter.timestamp = frame.timestamp_ns;
        shutter.readoutTimestamp = frame.timestamp_ns;
        std::vector<adevice::NotifyMsg> messages(1);
        messages[0].set<adevice::NotifyMsg::Tag::shutter>(shutter);
        static_cast<void>(callback_->notify(messages));

        Rect zoom;
        camera_metadata_ro_entry_t region{};
        if (settings.find(ANDROID_SCALER_CROP_REGION, &region) && region.count == 4) {
            zoom = {region.data.i32[0], region.data.i32[1], region.data.i32[2], region.data.i32[3]};
        }
        const ArgbView source{frame.map->data(), frame.stride, frame.width, frame.height};
        const int64_t begun = now_ns();
        std::vector<bool> good;
        frame.map->begin();
        facts.af_state = focus(settings, source, frame);
        facts.lens_moving = sweep_.active();
        facts.lens_position = lens_.position();
        for (const Output& o : p.outputs) good.push_back(wait_fence(o.fence) && make(source, zoom, settings, o));
        frame.map->end();
        engine_.release(frame);
        measure(begun, frame);

        std::vector<adevice::CaptureResult> results(1);
        results[0].result.metadata = capture_result(info_, p.settings, facts).bytes();
        results[0].partialResult = 1;
        send(p, results, good);
    }

    // One line in the log per 150 pictures: how fast, and how long this thread works on one.
    void measure(int64_t begun, const SourceFrame& frame) {
        const int64_t now = now_ns();
        if (count_ == 0) {
            since_ = now;
            work_ = 0;
        } else {
            work_ += now - begun;
        }
        if (++count_ <= 150) return;
        CLOGI("rate: %.1f pictures per second, %.1f ms of work each, %dx%d, exposure %lld us, gain code %.0f",
              150e9 / static_cast<double>(now - since_), static_cast<double>(work_) / 150e6, frame.width, frame.height,
              static_cast<long long>(frame.exposure_ns / 1000), static_cast<double>(frame.gain));
        count_ = 0;
    }

    bool make(const ArgbView& source, const Rect& zoom, const Metadata& settings, const Output& o) {
        const Rect crop = output_crop(source.w, source.h, info_.full_w, info_.full_h, zoom, o.what.w, o.what.h);
        ArgbView picture;
        if (!converter_.scale(source, crop, o.what.w, o.what.h, o.what.blob, &picture)) return false;
        if (!o.what.blob) return fill(converter_, picture, *o.buffer);
        const int quality = std::clamp<int>(settings.u8(ANDROID_JPEG_QUALITY, 95), 1, 100);
        return fill_blob(Converter::to_jpeg(picture, quality, settings.i32(ANDROID_JPEG_ORIENTATION, 0)), *o.buffer,
                         o.what.blob_size);
    }

    void send(const Pending& p, std::vector<adevice::CaptureResult>& results, const std::vector<bool>& good) {
        adevice::CaptureResult& r = results[0];
        r.frameNumber = p.frame;
        r.inputBuffer.streamId = -1;
        std::vector<adevice::NotifyMsg> errors;
        for (size_t i = 0; i < p.outputs.size(); ++i) {
            adevice::StreamBuffer b;
            b.streamId = p.outputs[i].stream;
            b.bufferId = p.outputs[i].buffer_id;
            b.status = good[i] ? adevice::BufferStatus::OK : adevice::BufferStatus::ERROR;
            r.outputBuffers.push_back(std::move(b));
            if (!good[i] && !r.result.metadata.empty()) {
                errors.push_back(message(p.frame, p.outputs[i].stream, adevice::ErrorCode::ERROR_BUFFER));
            }
        }
        if (!errors.empty()) static_cast<void>(callback_->notify(errors));
        static_cast<void>(callback_->processCaptureResult(results));
    }

    static adevice::NotifyMsg message(int32_t frame, int32_t stream, adevice::ErrorCode code) {
        adevice::ErrorMsg e;
        e.frameNumber = frame;
        e.errorStreamId = stream;
        e.errorCode = code;
        adevice::NotifyMsg m;
        m.set<adevice::NotifyMsg::Tag::error>(e);
        return m;
    }

    void fail(const Pending& p) {
        std::vector<adevice::NotifyMsg> messages;
        messages.push_back(message(p.frame, -1, adevice::ErrorCode::ERROR_REQUEST));
        static_cast<void>(callback_->notify(messages));
        std::vector<adevice::CaptureResult> results(1);
        results[0].partialResult = 0;
        send(p, results, std::vector<bool>(p.outputs.size(), false));
    }

    const CameraInfo& info_;
    Engine engine_;
    const std::shared_ptr<adevice::ICameraDeviceCallback> callback_;
    W737Fmq<int8_t> requests_queue_;
    W737Fmq<int8_t> results_queue_;  // Android wants one; the results travel in the call itself
    std::mutex closing_;
    std::thread worker_;

    std::mutex mutex_;
    std::condition_variable wake_, idle_;
    std::atomic<bool> open_{false};
    bool busy_{false};
    std::deque<Pending> queue_;
    std::map<int32_t, StreamInfo> streams_;
    std::map<std::pair<int32_t, int64_t>, std::shared_ptr<Buffer>> buffers_;
    std::vector<uint8_t> settings_;

    // Only the worker thread
    Converter converter_;
    bool full_{false};
    uint64_t last_{0};
    Lens lens_;
    FocusSweep sweep_;
    Rect area_;
    int hold_{FocusSweep::kFirst};  // where the lens stays
    bool swept_{false};   // the one sweep of the continuous modes is done or running
    bool locked_{false};  // by a trigger of the application
    int count_{0};        // for measure()
    int64_t since_{0}, work_{0};
};

// The CSID and the VFE lines are shared, so only one camera runs at a time.
std::mutex g_open_mutex;
std::weak_ptr<Session> g_session;

// Without cameraserver nobody closes the session. init starts this service again, which puts everything in order.
void camera_server_died(void*) {
    const std::lock_guard<std::mutex> lock(g_open_mutex);
    const auto session = g_session.lock();
    if (session && session->is_open()) {
        CLOGE("the camera service of Android died with an open camera, starting again");
        _exit(0);
    }
}

class Device : public adevice::BnCameraDevice {
public:
    Device(const CameraInfo& info, std::shared_ptr<libcamera::Camera> camera, std::vector<std::string> others)
        : info_(info), camera_(std::move(camera)), others_(std::move(others)),
          death_(AIBinder_DeathRecipient_new(camera_server_died)) {}

    ScopedAStatus getCameraCharacteristics(adevice::CameraMetadata* out) override {
        out->metadata = characteristics(info_).bytes();
        return ScopedAStatus::ok();
    }
    ScopedAStatus getPhysicalCameraCharacteristics(const std::string&, adevice::CameraMetadata*) override {
        return error(acommon::Status::ILLEGAL_ARGUMENT);
    }
    ScopedAStatus getResourceCost(acommon::CameraResourceCost* out) override {
        out->resourceCost = 100;
        out->conflictingDevices = others_;
        return ScopedAStatus::ok();
    }
    ScopedAStatus isStreamCombinationSupported(const adevice::StreamConfiguration& in, bool* out) override {
        *out = Session::supported(info_, in);
        return ScopedAStatus::ok();
    }
    ScopedAStatus open(const std::shared_ptr<adevice::ICameraDeviceCallback>& callback,
                       std::shared_ptr<adevice::ICameraDeviceSession>* out) override {
        if (!callback) return error(acommon::Status::ILLEGAL_ARGUMENT);
        const std::lock_guard<std::mutex> lock(g_open_mutex);
        const auto old = g_session.lock();
        if (old && old->is_open()) return error(acommon::Status::CAMERA_IN_USE);
        auto session = ndk::SharedRefBase::make<Session>(info_, camera_, callback);
        g_power.hold();
        if (!session->init()) {
            g_power.let_go();
            return error(acommon::Status::INTERNAL_ERROR);
        }
        vintf(session.get());
        static_cast<void>(AIBinder_linkToDeath(callback->asBinder().get(), death_.get(), nullptr));
        g_session = session;
        *out = session;
        CLOGI("%s opened", info_.sensor);
        return ScopedAStatus::ok();
    }
    ScopedAStatus openInjectionSession(const std::shared_ptr<adevice::ICameraDeviceCallback>&,
                                       std::shared_ptr<adevice::ICameraInjectionSession>*) override {
        return error(acommon::Status::OPERATION_NOT_SUPPORTED);
    }
    ScopedAStatus setTorchMode(bool) override { return error(acommon::Status::OPERATION_NOT_SUPPORTED); }
    ScopedAStatus turnOnTorchWithStrengthLevel(int32_t) override {
        return error(acommon::Status::OPERATION_NOT_SUPPORTED);
    }
    ScopedAStatus getTorchStrengthLevel(int32_t*) override { return error(acommon::Status::OPERATION_NOT_SUPPORTED); }

private:
    const CameraInfo& info_;
    const std::shared_ptr<libcamera::Camera> camera_;
    const std::vector<std::string> others_;
    const ndk::ScopedAIBinder_DeathRecipient death_;
};

using Cameras = std::map<int, std::shared_ptr<libcamera::Camera>>;  // key: index in kCameras

// The device tree puts the rear sensor on the first and the front sensor on the second bus of the CCI.
Cameras find_cameras(libcamera::CameraManager& manager) {
    Cameras out;
    for (const auto& camera : manager.cameras()) {
        const auto place = camera->properties().get(libcamera::properties::Location);
        const std::string& id = camera->id();
        const bool front = place ? *place == libcamera::properties::CameraLocationFront
                                 : id.find("i2c-bus@1") != std::string::npos;
        CLOGI("libcamera: %s is the %s camera", id.c_str(), front ? "front" : "back");
        out.emplace(front ? 1 : 0, camera);
    }
    return out;
}

class Provider : public aprovider::BnCameraProvider {
public:
    explicit Provider(const Cameras& cameras) {
        std::vector<std::string> names;
        for (const auto& [index, camera] : cameras) names.push_back(kDevicePrefix + std::to_string(index));
        for (const auto& [index, camera] : cameras) {
            const std::string name = kDevicePrefix + std::to_string(index);
            std::vector<std::string> others;
            for (const std::string& n : names) {
                if (n != name) others.push_back(n);
            }
            auto device = ndk::SharedRefBase::make<Device>(kCameras[index], camera, std::move(others));
            vintf(device.get());
            devices_.emplace(name, std::move(device));
        }
    }

    ScopedAStatus setCallback(const std::shared_ptr<aprovider::ICameraProviderCallback>& callback) override {
        if (!callback) return error(acommon::Status::ILLEGAL_ARGUMENT);
        const std::lock_guard<std::mutex> lock(mutex_);
        callback_ = callback;
        return ScopedAStatus::ok();
    }
    ScopedAStatus getVendorTags(std::vector<acommon::VendorTagSection>* out) override {
        out->clear();
        return ScopedAStatus::ok();
    }
    ScopedAStatus getCameraIdList(std::vector<std::string>* out) override {
        out->clear();
        for (const auto& [name, device] : devices_) out->push_back(name);
        return ScopedAStatus::ok();
    }
    ScopedAStatus getCameraDeviceInterface(const std::string& name, std::shared_ptr<adevice::ICameraDevice>* out) override {
        const auto found = devices_.find(name);
        if (found == devices_.end()) return error(acommon::Status::ILLEGAL_ARGUMENT);
        *out = found->second;
        return ScopedAStatus::ok();
    }
    ScopedAStatus notifyDeviceStateChange(int64_t) override { return ScopedAStatus::ok(); }
    ScopedAStatus getConcurrentCameraIds(std::vector<aprovider::ConcurrentCameraIdCombination>* out) override {
        out->clear();
        return ScopedAStatus::ok();
    }
    ScopedAStatus isConcurrentStreamCombinationSupported(const std::vector<aprovider::CameraIdAndStreamCombination>&,
                                                         bool* out) override {
        *out = false;
        return ScopedAStatus::ok();
    }

private:
    std::mutex mutex_;
    std::shared_ptr<aprovider::ICameraProviderCallback> callback_;
    std::map<std::string, std::shared_ptr<Device>> devices_;
};

int take_shot(const Cameras& cameras, bool front, const char* path) {
    const auto found = cameras.find(front ? 1 : 0);
    if (found == cameras.end()) {
        CLOGE("shot: no such camera");
        return 1;
    }
    const CameraInfo& info = kCameras[found->first];
    Engine engine(found->second);
    SourceFrame frame;
    // The software ISP sets the exposure in small steps: give it more time than the service does.
    if (!engine.open() || !engine.start(info.full_w - 16, info.full_h - 16) || !engine.wait(45, 15000, &frame, true)) {
        CLOGE("shot: no picture");
        return 1;
    }
    const ArgbView source{frame.map->data(), frame.stride, frame.width, frame.height};
    frame.map->begin();
    const std::vector<uint8_t> file = Converter::to_jpeg(source, 95, 0);
    frame.map->end();
    CLOGI("shot: %dx%d, exposure %lld us, gain code %.0f, %zu bytes", source.w, source.h,
          static_cast<long long>(frame.exposure_ns / 1000), static_cast<double>(frame.gain), file.size());
    engine.release(frame);
    engine.close();
    std::FILE* const out = file.empty() ? nullptr : std::fopen(path, "wb");
    if (!out) return 1;
    const bool ok = std::fwrite(file.data(), 1, file.size(), out) == file.size();
    ::fchmod(::fileno(out), 0644);
    return std::fclose(out) == 0 && ok ? 0 : 1;
}

}  // namespace
}  // namespace w737::camera

int main(int argc, char** argv) {
    using namespace w737::camera;
    libcamera::CameraManager manager;
    const int ret = manager.start();
    if (ret != 0) CLOGE("libcamera does not start: %d", ret);
    int status = 0;
    {
        const Cameras cameras = ret == 0 ? find_cameras(manager) : Cameras{};
        if (argc == 4 && std::strcmp(argv[1], "--shot") == 0) {
            status = take_shot(cameras, std::strcmp(argv[2], "front") == 0, argv[3]);
        } else {
            g_power.reset();  // a crash may have left the sensors on
            ABinderProcess_setThreadPoolMaxThreadCount(4);
            ABinderProcess_startThreadPool();
            const auto provider = ndk::SharedRefBase::make<Provider>(cameras);
            vintf(provider.get());
            const binder_status_t added = AServiceManager_addService(provider->asBinder().get(), kInstance);
            if (added != STATUS_OK) {
                CLOGE("cannot register %s: %d", kInstance, added);
                return 1;
            }
            CLOGI("registered %s with %zu cameras", kInstance, cameras.size());
            ABinderProcess_joinThreadPool();
        }
    }
    if (ret == 0) manager.stop();
    return status;
}
