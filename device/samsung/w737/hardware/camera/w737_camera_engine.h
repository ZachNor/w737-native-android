// SPDX-License-Identifier: Apache-2.0
// One camera of libcamera (simple pipeline, software ISP) as a source of XRGB8888 pictures. Always one stream with the
// whole sensor picture: the software ISP cannot scale, it would cut a part out. Android gets its sizes from
// w737_camera_convert.h.
#pragma once

#include <android/log.h>
#include <libcamera/libcamera.h>

#include <fcntl.h>
#include <linux/dma-buf.h>
#include <linux/dma-heap.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <vector>

// In our libcamera (libcamera-0.7.2-half-size.patch): not 0 = pictures of half the width and height, without a restart.
extern "C" std::atomic<int> w737_half_size;

namespace w737::camera {

#define CLOGI(...) __android_log_print(ANDROID_LOG_INFO, "w737_camera", __VA_ARGS__)
#define CLOGE(...) __android_log_print(ANDROID_LOG_ERROR, "w737_camera", __VA_ARGS__)

// A DMA-BUF in this process. The heap is cached: every access by the CPU is bracketed by begin() and end().
class DmaMap {
public:
    DmaMap(int fd, size_t length, bool write) : write_(write), length_(length) {
        fd_ = ::dup(fd);
        if (fd_ < 0) return;
        void* p = ::mmap(nullptr, length_, write ? PROT_READ | PROT_WRITE : PROT_READ, MAP_SHARED, fd_, 0);
        if (p != MAP_FAILED) base_ = static_cast<uint8_t*>(p);
    }
    ~DmaMap() {
        if (base_) ::munmap(base_, length_);
        if (fd_ >= 0) ::close(fd_);
    }
    DmaMap(const DmaMap&) = delete;
    DmaMap& operator=(const DmaMap&) = delete;

    uint8_t* data() const { return base_; }
    size_t size() const { return length_; }
    void begin() const { sync(DMA_BUF_SYNC_START); }
    void end() const { sync(DMA_BUF_SYNC_END); }

private:
    void sync(uint64_t phase) const {
        dma_buf_sync arg{};
        arg.flags = phase | (write_ ? DMA_BUF_SYNC_RW : DMA_BUF_SYNC_READ);
        while (::ioctl(fd_, DMA_BUF_IOCTL_SYNC, &arg) < 0 && (errno == EINTR || errno == EAGAIN)) {
        }
    }
    bool write_;
    size_t length_;
    int fd_{-1};
    uint8_t* base_{nullptr};
};

// A DMA-BUF of the system heap: ordinary cached memory, nothing but the CPU touches these pictures.
inline int system_heap(size_t length) {
    const int heap = ::open("/dev/dma_heap/system", O_RDWR | O_CLOEXEC);
    if (heap < 0) return -1;
    dma_heap_allocation_data arg{};
    arg.len = length;
    arg.fd_flags = O_RDWR | O_CLOEXEC;
    const int ret = ::ioctl(heap, DMA_HEAP_IOCTL_ALLOC, &arg);
    const int saved = errno;
    ::close(heap);
    errno = saved;
    return ret < 0 ? -1 : static_cast<int>(arg.fd);
}

struct SourceFrame {
    libcamera::Request* request{nullptr};
    const DmaMap* map{nullptr};
    uint64_t number{0};  // counts from 1 after every start
    int64_t timestamp_ns{0};
    int64_t exposure_ns{0};
    float gain{0.0f};
    int width{0}, height{0}, stride{0};
    bool full{true};     // every pixel of the sensor mode, not halved
    bool steady{false};  // the exposure is about the same as 5 pictures ago
};

class Engine {
public:
    explicit Engine(std::shared_ptr<libcamera::Camera> camera) : camera_(std::move(camera)) {}
    ~Engine() { close(); }

    bool open() {
        if (opened_) return true;
        const int ret = camera_->acquire();
        if (ret != 0) {
            CLOGE("acquire %s: %d", camera_->id().c_str(), ret);
            return false;
        }
        camera_->requestCompleted.connect(this, &Engine::completed);
        opened_ = true;
        return true;
    }

    void close() {
        if (!opened_) return;
        stop();
        camera_->requestCompleted.disconnect(this, &Engine::completed);
        camera_->release();
        opened_ = false;
    }

    // Starts the smallest sensor mode with at least min_w x min_h, or the largest one. Restarts if it is another one.
    bool start(int min_w, int min_h) {
        if (running() && min_w == asked_w_ && min_h == asked_h_) return true;
        stop();
        auto config = camera_->generateConfiguration({libcamera::StreamRole::Viewfinder});
        if (!config || config->empty()) {
            CLOGE("no configuration");
            return false;
        }
        libcamera::StreamConfiguration& stream = config->at(0);
        stream.pixelFormat = libcamera::formats::XRGB8888;
        stream.size = libcamera::Size(static_cast<unsigned int>(min_w), static_cast<unsigned int>(min_h));
        stream.bufferCount = 4;
        if (config->validate() == libcamera::CameraConfiguration::Invalid ||
            stream.pixelFormat != libcamera::formats::XRGB8888) {
            CLOGE("configuration refused: %s", stream.toString().c_str());
            return false;
        }
        int ret = camera_->configure(config.get());
        if (ret != 0) ret = camera_->configure(config.get());  // the sensors refuse the very first format after a boot
        if (ret != 0) {
            CLOGE("configure %s: %d", stream.toString().c_str(), ret);
            return false;
        }
        width_ = static_cast<int>(stream.size.width);
        height_ = static_cast<int>(stream.size.height);
        stride_ = static_cast<int>(stream.stride);
        config_ = std::move(config);
        libcamera::Stream* const s = config_->at(0).stream();
        // Our own buffers: the allocator of libcamera takes the CMA heap first, which has room for only one of them.
        const size_t bytes = stream.frameSize;
        for (unsigned int i = 0; i < stream.bufferCount; ++i) {
            int fd = system_heap(bytes);
            if (fd < 0 || bytes < static_cast<size_t>(stride_) * static_cast<size_t>(height_)) {
                CLOGE("no frame buffer of %zu bytes: %s", bytes, std::strerror(errno));
                if (fd >= 0) ::close(fd);
                clear();
                return false;
            }
            libcamera::FrameBuffer::Plane plane;
            plane.fd = libcamera::SharedFD(std::move(fd));
            plane.offset = 0;
            plane.length = static_cast<unsigned int>(bytes);
            const std::vector<libcamera::FrameBuffer::Plane> planes{plane};
            auto buffer = std::make_unique<libcamera::FrameBuffer>(planes);
            auto map = std::make_unique<DmaMap>(plane.fd.get(), bytes, false);
            auto request = camera_->createRequest(maps_.size());
            if (!map->data() || !request || request->addBuffer(s, buffer.get()) < 0) {
                CLOGE("cannot use a frame buffer");
                clear();
                return false;
            }
            frames_.push_back(std::move(buffer));
            maps_.push_back(std::move(map));
            requests_.push_back(std::move(request));
        }
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            number_ = 0;
            ready_ = {};
            running_ = true;
        }
        // The I2C bus of the sensors can time out while a supply settles; a second try works.
        for (int attempt = 1; (ret = camera_->start()) != 0 && attempt < 3; ++attempt) {
            CLOGE("start: %d, trying again", ret);
            ::usleep(300000);
        }
        if (ret != 0) {
            CLOGE("start: %d", ret);
            stop();
            return false;
        }
        for (const auto& request : requests_) camera_->queueRequest(request.get());
        asked_w_ = min_w;
        asked_h_ = min_h;
        CLOGI("streaming %s", config_->at(0).toString().c_str());
        return true;
    }

    void stop() {
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            running_ = false;
            ready_ = {};
        }
        arrived_.notify_all();
        if (config_) camera_->stop();
        clear();
    }

    bool running() {
        const std::lock_guard<std::mutex> lock(mutex_);
        return running_;
    }

    // Halved pictures from the next one on, or full ones. One camera runs at a time, so one switch is enough.
    static void halve(bool on) { w737_half_size.store(on ? 1 : 0, std::memory_order_relaxed); }

    // The newest picture with a number above `after`, on request a full one. The caller gives it back with release().
    bool wait(uint64_t after, int timeout_ms, SourceFrame* out, bool full = false) {
        std::unique_lock<std::mutex> lock(mutex_);
        const auto have = [&] {
            return !running_ || (ready_.request && ready_.number > after && (ready_.full || !full));
        };
        if (!arrived_.wait_for(lock, std::chrono::milliseconds(timeout_ms), have) || !running_) return false;
        *out = ready_;
        ready_ = {};
        return true;
    }

    void release(const SourceFrame& frame) {
        const std::lock_guard<std::mutex> lock(mutex_);
        requeue(frame.request);
    }

private:
    void requeue(libcamera::Request* request) {  // with mutex_
        if (!running_ || !request) return;
        request->reuse(libcamera::Request::ReuseBuffers);
        camera_->queueRequest(request);
    }

    void completed(libcamera::Request* request) {  // on the thread of libcamera
        const std::lock_guard<std::mutex> lock(mutex_);
        if (!running_ || request->status() == libcamera::Request::RequestCancelled) return;
        const auto& [stream, buffer] = *request->buffers().begin();
        static_cast<void>(stream);
        if (buffer->metadata().status != libcamera::FrameMetadata::FrameSuccess) {
            requeue(request);
            return;
        }
        SourceFrame frame;
        frame.request = request;
        frame.map = maps_[request->cookie()].get();
        frame.number = ++number_;
        const libcamera::ControlList& facts = request->metadata();
        frame.timestamp_ns = facts.get(libcamera::controls::SensorTimestamp)
                                     .value_or(static_cast<int64_t>(buffer->metadata().timestamp));
        frame.exposure_ns = static_cast<int64_t>(facts.get(libcamera::controls::ExposureTime).value_or(10000)) * 1000;
        frame.gain = facts.get(libcamera::controls::AnalogueGain).value_or(1.0f);
        const auto halved = static_cast<size_t>(width_ / 2 * 4) * static_cast<size_t>(height_ / 2);
        frame.full = buffer->metadata().planes()[0].bytesused != halved;
        frame.width = frame.full ? width_ : width_ / 2;
        frame.height = frame.full ? height_ : height_ / 2;
        frame.stride = frame.full ? stride_ : width_ / 2 * 4;
        // The statistics come with every 4th picture, so the exposure stands still for 4 pictures at any time
        const float light = static_cast<float>(frame.exposure_ns) * frame.gain;
        float& old = light_[number_ % kLights];
        frame.steady = number_ > kLights && std::fabs(light - old) < 0.1f * old;
        old = light;
        libcamera::Request* const unused = ready_.request;  // nobody took the last one
        ready_ = frame;
        requeue(unused);
        arrived_.notify_all();
    }

    void clear() {
        requests_.clear();
        maps_.clear();
        frames_.clear();
        config_.reset();
        asked_w_ = asked_h_ = 0;
        const std::lock_guard<std::mutex> lock(mutex_);
        running_ = false;
    }

    const std::shared_ptr<libcamera::Camera> camera_;
    std::unique_ptr<libcamera::CameraConfiguration> config_;
    std::vector<std::unique_ptr<libcamera::FrameBuffer>> frames_;
    std::vector<std::unique_ptr<libcamera::Request>> requests_;
    std::vector<std::unique_ptr<DmaMap>> maps_;
    int width_{0}, height_{0}, stride_{0};
    int asked_w_{0}, asked_h_{0};
    bool opened_{false};

    std::mutex mutex_;
    std::condition_variable arrived_;
    bool running_{false};
    uint64_t number_{0};
    static constexpr uint64_t kLights = 5;
    float light_[kLights]{};
    SourceFrame ready_;
};

}  // namespace w737::camera
