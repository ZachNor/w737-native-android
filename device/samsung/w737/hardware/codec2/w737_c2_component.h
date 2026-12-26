// SPDX-License-Identifier: Apache-2.0
// One Venus decoder component, without Binder: the state machine behind android.hardware.media.c2.IComponent.
//
// A running component has one worker thread. It owns the VenusDecoder and every buffer, and it makes every
// call out of the component (callbacks, buffer allocator). No lock is held during such a call. The API may be
// used from any thread; Queue() and Config() never wait for the worker.
//
// Output buffers, by the pool that the client chooses:
//  - Its own allocator (IGBA, used with a surface). We ask for buffers when waitable_fd() is readable. A buffer
//    that the client gets with OnWorkDone() is no longer ours; one that we keep must be given back with
//    Deallocate(). The same buffers come back again and again, so their V4L2 slot is remembered.
//  - Ours (no surface). Every picture is a new buffer, freed when the client drops it.
#pragma once

#include <errno.h>
#include <fcntl.h>
#include <linux/dma-buf.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "w737_c2_interface.h"
#include "w737_c2_params.h"
#include "w737_venus_decoder.h"
#include "w737_venus_encoder.h"
#include "w737_vp9_parser.h"

namespace w737::codec2 {

class UniqueFd {
public:
    UniqueFd() = default;
    explicit UniqueFd(int fd) : fd_(fd) {}
    UniqueFd(UniqueFd&& other) noexcept : fd_(other.release()) {}
    UniqueFd& operator=(UniqueFd&& other) noexcept {
        reset(other.release());
        return *this;
    }
    ~UniqueFd() { reset(); }
    int get() const { return fd_; }
    int release() { return std::exchange(fd_, -1); }
    void reset(int fd = -1) {
        if (fd_ >= 0) ::close(fd_);
        fd_ = fd;
    }

private:
    int fd_ = -1;
};

// ---- What the Binder layer provides ----

// An allocated graphic buffer (AHardwareBuffer). Destroying the object drops our reference.
class HwBuffer {
public:
    virtual ~HwBuffer() = default;
    virtual uint64_t id() const = 0;
    virtual int dmabuf_fd() const = 0;
    virtual uint64_t size() const = 0;
};

class BufferAllocator {
public:
    virtual ~BufferAllocator() = default;
    enum class Result { kOk, kBlocking, kDead, kFailed };
    // Readable while Allocate() can succeed; POLLHUP after the client has closed the allocator.
    virtual int waitable_fd() const = 0;
    // *fence is empty, or a sync fence to wait for before the buffer is written.
    virtual Result Allocate(uint32_t width, uint32_t height, uint64_t usage, std::shared_ptr<HwBuffer>* buffer,
                            UniqueFd* fence) = 0;
    virtual void Deallocate(uint64_t id) = 0;

    // The error that IGraphicBufferAllocator.allocate() reports. GraphicsTracker says CANCELED when a signal
    // interrupts it, which passes like BLOCKING, and BAD_STATE after the client has stopped it.
    static Result FromStatus(int32_t error) {
        switch (error) {
            case kC2Blocking:
            case kC2Canceled:
                return Result::kBlocking;
            case kC2BadState:
                return Result::kDead;
            default:
                return Result::kFailed;
        }
    }
};

using LocalAllocateFn = std::function<std::shared_ptr<HwBuffer>(uint32_t width, uint32_t height, uint64_t usage)>;

// C2FrameData flags.
inline constexpr uint32_t kFlagDropFrame = 1u << 0;
inline constexpr uint32_t kFlagEndOfStream = 1u << 1;
inline constexpr uint32_t kFlagCodecConfig = 1u << 31;

struct Ordinal {
    int64_t timestamp_us = 0;
    int64_t frame_index = 0;
    int64_t custom = 0;
};

// A picture for an encoder. view.data is set only while the picture is mapped.
struct InputImage {
    UniqueFd fd;
    UniqueFd fence;  // may be empty
    ImageView view;
};

struct InputWork {
    Ordinal ordinal;
    uint32_t flags = 0;
    std::shared_ptr<const InputImage> image;  // encoder; the linear buffer below is then empty
    // Linear buffer; empty for a work without data.
    UniqueFd fd;
    uint64_t capacity = 0;
    uint32_t offset = 0;
    uint32_t length = 0;
};

// The output of an encoder: a DMA-BUF that nobody else has.
struct LinearPacket {
    LinearPacket() = default;
    LinearPacket(const LinearPacket&) = delete;
    LinearPacket& operator=(const LinearPacket&) = delete;
    ~LinearPacket() {
        if (fd >= 0 && close) close(fd);
    }
    int fd = -1;
    std::function<void(int)> close;
    uint64_t capacity = 0;
    uint32_t length = 0;
    bool sync = false;
};

struct WorkResult {
    Ordinal ordinal;
    uint32_t input_flags = 0;
    uint32_t output_flags = 0;
    int32_t status = kC2Ok;
    std::shared_ptr<HwBuffer> picture;
    RectInfo crop;
    std::shared_ptr<const LinearPacket> packet;  // encoder
    Blob config_update;
};

class ComponentListener {
public:
    virtual ~ComponentListener() = default;
    // False if the client did not get it; then the buffers are still ours.
    virtual bool OnWorkDone(const std::vector<WorkResult>& works) = 0;
    virtual void OnInputReleased(int64_t frame_index) = 0;
    virtual void OnError(int32_t status) = 0;
};

// At most `max` sessions; the token gives its place back when it is destroyed.
class SessionLimiter {
public:
    explicit SessionLimiter(int max) : state_(std::make_shared<State>()) { state_->free = max; }
    std::shared_ptr<void> TryAcquire() {
        const std::shared_ptr<State> state = state_;
        {
            const std::lock_guard<std::mutex> lock(state->mu);
            if (state->free == 0) return nullptr;
            --state->free;
        }
        return std::shared_ptr<void>(state.get(), [state](void*) {
            const std::lock_guard<std::mutex> lock(state->mu);
            ++state->free;
        });
    }

private:
    struct State {
        std::mutex mu;
        int free = 0;
    };
    std::shared_ptr<State> state_;
};

struct ComponentConfig {
    const CodecInfo* codec = nullptr;
    std::string node;
    Nv12Layout (*layout)(uint32_t width, uint32_t height) = ReferenceNv12Layout;
    LocalAllocateFn local_allocate;
    std::function<void(const std::string&)> log;
    uint32_t encoder_capture_size = 0;  // tests only, see EncoderConfig
};

class C2VenusComponent {
public:
    C2VenusComponent(V4l2Ops& ops, ComponentConfig config, std::shared_ptr<ComponentListener> listener)
        : ops_(ops),
          config_(std::move(config)),
          listener_(std::move(listener)),
          interface_(std::make_shared<W737C2Interface>(*config_.codec)),
          wake_fd_(std::make_shared<UniqueFd>(::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC))) {
        // The client can keep the interface longer than the component, so the listener owns what it uses.
        interface_->SetPoolListener([fd = wake_fd_] { WakeFd(*fd); });
    }
    C2VenusComponent(const C2VenusComponent&) = delete;
    C2VenusComponent& operator=(const C2VenusComponent&) = delete;
    ~C2VenusComponent() {
        interface_->SetPoolListener(nullptr);
        Release();
    }

    const std::shared_ptr<W737C2Interface>& interface() const { return interface_; }

    int32_t Start() {
        const std::lock_guard<std::mutex> api(api_mu_);
        if (state_ != State::kStopped || wake_fd_->get() < 0) return kC2BadState;
        DecoderConfig c;
        c.codec = config_.codec->fourcc;
        const auto [width, height] = interface_->PictureSize();
        c.width_hint = width;
        c.height_hint = height;
        c.input_buffer_size = interface_->MaxInputSize();
        c.layout = config_.layout;
        c.external_capture = true;
        auto worker = std::make_unique<Worker>(*this, c);
        if (const int rc = worker->Open(); rc < 0) {
            Log("cannot start: " + worker->error_text());
            return rc == -ENOMEM || rc == -EBUSY || rc == -EAGAIN ? kC2NoMemory : kC2Corrupted;
        }
        {
            const std::lock_guard<std::mutex> lock(mu_);
            incoming_.clear();
            exit_ = flush_requested_ = false;
            running_ = true;
        }
        state_ = State::kRunning;
        thread_ = std::thread([w = std::move(worker)] { w->Run(); });
        return kC2Ok;
    }

    int32_t Stop() {
        const std::lock_guard<std::mutex> api(api_mu_);
        if (state_ != State::kRunning) return kC2BadState;
        StopWorker();
        state_ = State::kStopped;
        return kC2Ok;
    }

    int32_t Reset() {
        const std::lock_guard<std::mutex> api(api_mu_);
        if (state_ == State::kReleased) return kC2BadState;
        StopWorker();
        state_ = State::kStopped;
        interface_->Reset();
        const std::lock_guard<std::mutex> lock(mu_);
        pools_.clear();
        return kC2Ok;
    }

    int32_t Release() {
        const std::lock_guard<std::mutex> api(api_mu_);
        StopWorker();
        state_ = State::kReleased;
        const std::lock_guard<std::mutex> lock(mu_);
        pools_.clear();
        return kC2Ok;
    }

    int32_t Queue(std::vector<InputWork> works) {
        {
            const std::lock_guard<std::mutex> lock(mu_);
            if (!running_) return kC2BadState;
            for (InputWork& w : works) incoming_.push_back(std::move(w));
        }
        Wake();
        return kC2Ok;
    }

    // Returns every work that is not finished, with status NOT_FOUND.
    int32_t Flush(std::vector<WorkResult>* flushed) {
        const std::lock_guard<std::mutex> api(api_mu_);
        if (state_ != State::kRunning) return kC2BadState;
        std::unique_lock<std::mutex> lock(mu_);
        flush_requested_ = true;
        flushed_.clear();
        lock.unlock();
        Wake();
        lock.lock();
        flush_done_.wait(lock, [this] { return !flush_requested_; });
        *flushed = std::move(flushed_);
        flushed_.clear();
        return kC2Ok;
    }

    // End of the stream without a work of its own.
    int32_t Drain() {
        InputWork w;
        w.flags = kFlagEndOfStream;
        w.ordinal.frame_index = kInternalDrain;
        std::vector<InputWork> works;
        works.push_back(std::move(w));
        return Queue(std::move(works));
    }

    // allocator is nullptr for a pool of our own buffers. The client selects a pool with
    // C2PortBlockPoolsTuning::output.
    uint64_t CreatePool(std::shared_ptr<BufferAllocator> allocator) {
        const std::lock_guard<std::mutex> lock(mu_);
        const uint64_t id = next_pool_++;
        pools_[id] = std::move(allocator);
        return id;
    }
    // Buffers from the pool that are in use now are given back when they leave the driver.
    int32_t DestroyPool(uint64_t id) {
        const std::lock_guard<std::mutex> lock(mu_);
        return pools_.erase(id) == 1 ? kC2Ok : kC2NotFound;
    }

private:
    enum class State { kStopped, kRunning, kReleased };
    static constexpr int64_t kInternalDrain = -1;
    static constexpr size_t kMaxCsd = 64 * 1024;
    static constexpr int kFenceTimeoutMs = 1000;
    static constexpr int kBlockedRetryMs = 5;
    // An input whose picture has not come after this many later ones has none (H.264 and H.265 reorder at most
    // 16 pictures).
    static constexpr int64_t kLostDistance = 18;

    struct Pool {
        bool local = false;
        std::shared_ptr<BufferAllocator> allocator;  // nullptr if local, or if there is no pool
    };

    // Everything that belongs to one Start()..Stop(). Created by Start(), then used by the worker thread only.
    class Worker : public DecoderClient {
    public:
        Worker(C2VenusComponent& component, const DecoderConfig& config)
            : c_(component), decoder_(component.ops_, *this, config) {}

        int Open() { return decoder_.Open(c_.config_.node); }
        const std::string& error_text() const { return decoder_.error_text(); }

        void Run() {
            for (;;) {
                bool exit = false;
                bool flush = false;
                {
                    const std::lock_guard<std::mutex> lock(c_.mu_);
                    exit = c_.exit_;
                    flush = c_.flush_requested_;
                    for (InputWork& w : c_.incoming_) todo_.push_back(std::move(w));
                    c_.incoming_.clear();
                }
                if (exit) break;
                pool_ = c_.CurrentPool();
                if (flush) {
                    Flush();
                    continue;
                }
                again_ = false;
                if (!failed_) {
                    if (decoder_.Process(0) < 0) Fail(kC2Corrupted, decoder_.error_text());
                    Feed();
                    CheckFences();
                    FillCaptures();
                }
                Deliver();
                if (!again_) Wait();
            }
            Deliver();
            decoder_.Close();
            DropSlots();
            DropHeld();
        }

        // ---- DecoderClient ----

        bool OnFrame(const DecodedFrame& f) override {
            Slot& slot = slots_[f.index];
            const auto it = pending_.find(f.timestamp_us);
            if (it == pending_.end()) return false;  // a second picture for one input; the buffer is used again
            const Pending p = it->second;
            newest_ = std::max(newest_, f.timestamp_us);
            if ((p.flags & kFlagDropFrame) != 0) {
                pending_.erase(it);
                if (p.end_of_stream) {
                    held_ = Output{Finished(p), nullptr};
                } else {
                    outputs_.push_back({Finished(p), nullptr});
                }
                return false;
            }
            pending_.erase(it);
            Output out{Finished(p), slot.allocator};
            out.work.picture = std::move(slot.buffer);
            out.work.crop.left = static_cast<uint32_t>(f.crop_left);
            out.work.crop.top = static_cast<uint32_t>(f.crop_top);
            out.work.crop.width = f.crop_width;
            out.work.crop.height = f.crop_height;
            out.work.config_update = std::exchange(update_, {});
            slot.buffer.reset();
            if (slot.allocator == nullptr) {
                slot = Slot{};
            } else {
                slot.state = Slot::kWithClient;
                slot.used = ++use_counter_;
            }
            if (p.end_of_stream) {
                held_ = std::move(out);  // goes out last, with the flag
            } else {
                outputs_.push_back(std::move(out));
            }
            FinishLost();
            return true;
        }

        void OnFrameLost(int64_t timestamp_us) override {
            const auto it = pending_.find(timestamp_us);
            if (it == pending_.end() || it->second.end_of_stream) return;
            outputs_.push_back({Finished(it->second), nullptr});
            pending_.erase(it);
        }

        void OnEndOfStream(int status) override {
            if (status != 0) c_.Log("the firmware did not confirm the end of the stream");
            for (const auto& [key, p] : pending_) {
                if (!p.end_of_stream) outputs_.push_back({Finished(p), nullptr});
            }
            pending_.clear();
            if (eos_) {
                Output out = held_ ? std::move(*held_) : Output{Finished(*eos_), nullptr};
                held_.reset();
                out.work.output_flags |= kFlagEndOfStream;
                if (eos_->ordinal.frame_index != kInternalDrain) outputs_.push_back(std::move(out));
            }
            eos_.reset();
            again_ = true;  // there can be input for the next stream
        }

        void OnFormatChanged(const CaptureFormat& f) override {
            DropSlots();
            slots_.clear();
            slots_.resize(f.slots);
            format_ = f;
            update_ = c_.interface_->OnStreamFormat(f);
            c_.Log(Format("stream %ux%u (coded %ux%u), %u capture slots, minimum %u", f.frame.crop_width,
                          f.frame.crop_height, f.frame.coded_width, f.frame.coded_height, f.slots, f.min_buffers));
        }

    private:
        struct Slot {
            enum State { kEmpty, kFence, kDriver, kWithClient };
            State state = kEmpty;
            uint64_t id = 0;
            std::shared_ptr<HwBuffer> buffer;            // while it is ours
            std::shared_ptr<BufferAllocator> allocator;  // nullptr for our own buffers
            UniqueFd fence;
            int64_t fence_deadline_ms = 0;
            uint64_t used = 0;
        };
        struct Pending {
            Ordinal ordinal;
            uint32_t flags = 0;
            bool end_of_stream = false;  // it is also eos_
            bool EndsStream() const { return (flags & kFlagEndOfStream) != 0; }
        };
        struct Output {
            WorkResult work;
            std::shared_ptr<BufferAllocator> allocator;  // owner of work.picture
        };

        static WorkResult Finished(const Pending& p) {
            WorkResult w;
            w.ordinal = p.ordinal;
            w.input_flags = p.flags;
            return w;
        }

        void Fail(int32_t status, const std::string& why) {
            if (failed_) return;
            failed_ = true;
            c_.Log("error " + StatusText(status) + ": " + why);
            Deliver();
            c_.listener_->OnError(status);
        }

        // ---- Input ----

        void Feed() {
            while (!todo_.empty() && !failed_ && !eos_) {
                InputWork& w = todo_.front();
                Pending p;
                p.ordinal = w.ordinal;
                p.flags = w.flags;
                const bool end = (w.flags & kFlagEndOfStream) != 0;
                if (w.fd.get() < 0 || w.length == 0) {
                    if (end) {
                        BeginDrain(p);
                    } else {
                        outputs_.push_back({Finished(p), nullptr});
                    }
                    todo_.pop_front();
                    continue;
                }
                if ((w.flags & kFlagCodecConfig) == 0 && decoder_.FreeInputs() == 0) return;
                if (!FeedData(w, p)) return;
                todo_.pop_front();
                if (end) BeginDrain(p);
            }
        }

        // False after an error.
        bool FeedData(const InputWork& w, const Pending& p) {
            if (w.offset > w.capacity || w.length > w.capacity - w.offset) {
                Fail(kC2BadValue, "input range outside its buffer");
                return false;
            }
            const size_t map_size = static_cast<size_t>(w.offset) + w.length;
            void* map = ::mmap(nullptr, map_size, PROT_READ, MAP_SHARED, w.fd.get(), 0);
            if (map == MAP_FAILED) {
                Fail(kC2Corrupted, "cannot map an input buffer");
                return false;
            }
            Sync(w.fd.get(), DMA_BUF_SYNC_START | DMA_BUF_SYNC_READ);
            const bool ok = TakeData(static_cast<const uint8_t*>(map) + w.offset, w.length, p);
            Sync(w.fd.get(), DMA_BUF_SYNC_END | DMA_BUF_SYNC_READ);
            ::munmap(map, map_size);
            // The data is copied. Tell the client at once: it has only a few input buffers.
            if (ok) c_.listener_->OnInputReleased(p.ordinal.frame_index);
            return ok;
        }

        static void Sync(int fd, uint64_t flags) {
            struct dma_buf_sync sync {};
            sync.flags = flags;
            ::ioctl(fd, static_cast<unsigned int>(DMA_BUF_IOCTL_SYNC), &sync);
        }

        bool TakeData(const uint8_t* data, size_t size, const Pending& p) {
            const bool vp9 = c_.config_.codec->fourcc == kFmtVp9;
            if ((p.flags & kFlagCodecConfig) != 0) {
                // The CSD of VP9 describes the profile; it is not part of the bitstream.
                if (!vp9) {
                    if (csd_is_copy_) csd_.clear();
                    csd_is_copy_ = false;
                    if (size > kMaxCsd - csd_.size()) {
                        Fail(kC2BadValue, "too much codec config data");
                        return false;
                    }
                    csd_.insert(csd_.end(), data, data + size);
                }
                if (!p.EndsStream()) outputs_.push_back({Finished(p), nullptr});
                return true;
            }
            bool shown = true;
            if (vp9 && !CheckVp9(data, size, &shown)) return false;
            // 0 is what the driver reports for a picture without a timestamp.
            const int64_t key = p.ordinal.frame_index + 1;
            const int rc = decoder_.QueueInput(csd_.data(), csd_.size(), data, size, key);
            if (rc < 0) {
                Fail(rc == -EMSGSIZE ? kC2BadValue : kC2Corrupted, rc == -EMSGSIZE ? "access unit too large"
                                                                                    : decoder_.error_text());
                return false;
            }
            if (!csd_.empty()) sent_csd_ = std::exchange(csd_, {});
            csd_is_copy_ = false;
            if (shown) {
                Pending entry = p;
                entry.end_of_stream = p.EndsStream();
                pending_[key] = entry;
            } else if (!p.EndsStream()) {
                outputs_.push_back({Finished(p), nullptr});
            }
            again_ = true;
            return true;
        }

        // False if Venus cannot decode this stream; the framework then takes a software decoder.
        bool CheckVp9(const uint8_t* data, size_t size, bool* shown) {
            Vp9Superframe parts;
            if (SplitVp9Superframe(data, size, &parts) != Vp9Status::kOk) return true;  // the firmware decides
            *shown = false;
            for (size_t i = 0; i < parts.count; ++i) {
                Vp9FrameHeader h;
                const Vp9Status s = ParseVp9FrameHeader(data + parts.frames[i].offset, parts.frames[i].size, &h);
                if (s == Vp9Status::kUnsupported) {
                    Fail(kC2BadValue, Format("VP9 profile %u is not supported", h.profile));
                    return false;
                }
                *shown |= s != Vp9Status::kOk || h.show_frame;
            }
            return true;
        }

        void BeginDrain(const Pending& p) {
            eos_ = p;
            again_ = true;
            if (decoder_.Drain() < 0) Fail(kC2Corrupted, decoder_.error_text());
        }

        void FinishLost() {
            while (!pending_.empty() && pending_.begin()->first + kLostDistance < newest_ &&
                   !pending_.begin()->second.end_of_stream) {
                outputs_.push_back({Finished(pending_.begin()->second), nullptr});
                pending_.erase(pending_.begin());
            }
        }

        // ---- Output buffers ----

        // A slot for a buffer we have not seen: an unused one, else the one the client has had the longest.
        Slot* FreeSlot() {
            Slot* oldest = nullptr;
            for (Slot& s : slots_) {
                if (s.state == Slot::kEmpty) return &s;
                if (s.state == Slot::kWithClient && (oldest == nullptr || s.used < oldest->used)) oldest = &s;
            }
            return oldest;
        }

        bool WantsBuffer() {
            return !failed_ && decoder_.CanQueueCapture() && pool_.allocator != nullptr &&
                   pool_.allocator != dead_allocator_ && FreeSlot() != nullptr;
        }

        void FillCaptures() {
            if (pool_.local) return FillLocal();
            while (WantsBuffer() && c_.ops_.NowMs() >= retry_ms_) {
                struct pollfd p {};
                p.fd = pool_.allocator->waitable_fd();
                p.events = POLLIN;
                if (::poll(&p, 1, 0) <= 0) return;
                if ((p.revents & POLLIN) == 0) {
                    dead_allocator_ = pool_.allocator;  // stopped, or replaced by another pool
                    return;
                }
                std::shared_ptr<HwBuffer> buffer;
                UniqueFd fence;
                const uint64_t usage = c_.interface_->OutputGrallocUsage();
                const BufferAllocator::Result r = pool_.allocator->Allocate(
                        format_.frame.coded_width, format_.frame.coded_height, usage, &buffer, &fence);
                if (r == BufferAllocator::Result::kBlocking) {
                    retry_ms_ = c_.ops_.NowMs() + kBlockedRetryMs;
                    return;
                }
                if (r == BufferAllocator::Result::kDead) {
                    dead_allocator_ = pool_.allocator;
                    return;
                }
                if (r != BufferAllocator::Result::kOk || buffer == nullptr) {
                    return Fail(kC2NoMemory, "no output buffer");
                }
                if (!Accept(std::move(buffer), std::move(fence))) return;
            }
        }

        bool Accept(std::shared_ptr<HwBuffer> buffer, UniqueFd fence) {
            Slot* slot = nullptr;
            for (Slot& s : slots_) {
                if (s.state != Slot::kEmpty && s.allocator == pool_.allocator && s.id == buffer->id()) slot = &s;
            }
            if (buffer->dmabuf_fd() < 0 || buffer->size() < format_.pixel_bytes ||
                (slot != nullptr && slot->state != Slot::kWithClient)) {
                pool_.allocator->Deallocate(buffer->id());
                Fail(kC2Corrupted, "the allocator returned an unusable buffer");
                return false;
            }
            if (slot == nullptr) slot = FreeSlot();
            slot->id = buffer->id();
            slot->allocator = pool_.allocator;
            slot->buffer = std::move(buffer);
            slot->fence = std::move(fence);
            slot->fence_deadline_ms = c_.ops_.NowMs() + kFenceTimeoutMs;
            slot->state = Slot::kFence;
            return slot->fence.get() >= 0 && !Signaled(slot->fence.get()) ? true : ToDriver(slot);
        }

        static bool Signaled(int fence) {
            struct pollfd p {};
            p.fd = fence;
            p.events = POLLIN;
            return ::poll(&p, 1, 0) > 0;
        }

        bool ToDriver(Slot* slot) {
            slot->fence.reset();
            const int rc = decoder_.QueueCaptureSlot(static_cast<uint32_t>(slot - slots_.data()),
                                                     slot->buffer->dmabuf_fd(), slot->buffer->size());
            if (rc < 0) {
                Drop(slot);
                if (rc != -EAGAIN) Fail(kC2Corrupted, "QBUF(CAPTURE): " + decoder_.error_text());
                return false;
            }
            slot->state = Slot::kDriver;
            return true;
        }

        void CheckFences() {
            for (Slot& s : slots_) {
                if (s.state != Slot::kFence) continue;
                if (Signaled(s.fence.get())) {
                    if (decoder_.CanQueueCapture()) ToDriver(&s);
                } else if (c_.ops_.NowMs() >= s.fence_deadline_ms) {
                    c_.Log("an output buffer's fence did not signal");
                    Drop(&s);
                }
            }
        }

        void FillLocal() {
            size_t ours = 0;
            for (const Slot& s : slots_) ours += s.state == Slot::kDriver ? 1 : 0;
            for (Slot& s : slots_) {
                if (failed_ || ours >= format_.min_buffers || !decoder_.CanQueueCapture()) return;
                if (s.state != Slot::kEmpty) continue;
                s.buffer = c_.config_.local_allocate(format_.frame.coded_width, format_.frame.coded_height,
                                                     c_.interface_->OutputGrallocUsage());
                if (s.buffer == nullptr || s.buffer->dmabuf_fd() < 0 || s.buffer->size() < format_.pixel_bytes) {
                    s.buffer.reset();
                    return Fail(kC2NoMemory, "no output buffer");
                }
                s.id = s.buffer->id();
                if (!ToDriver(&s)) return;
                ++ours;
            }
        }

        // Gives up a buffer that is ours.
        void Drop(Slot* slot) {
            if (slot->buffer != nullptr && slot->allocator != nullptr) slot->allocator->Deallocate(slot->id);
            *slot = Slot{};
        }
        void DropSlots() {
            for (Slot& s : slots_) Drop(&s);
        }
        void DropHeld() {
            if (held_ && held_->work.picture != nullptr && held_->allocator != nullptr) {
                held_->allocator->Deallocate(held_->work.picture->id());
            }
            held_.reset();
        }

        // ---- Commands and waiting ----

        void Flush() {
            Deliver();  // finished works are not part of the flush
            std::vector<WorkResult> flushed;
            const auto add = [&flushed](WorkResult w) {
                w.status = kC2NotFound;
                w.picture.reset();
                w.config_update.clear();
                if (w.ordinal.frame_index != kInternalDrain) flushed.push_back(std::move(w));
            };
            if (!failed_ && decoder_.Flush() < 0) Fail(kC2Corrupted, decoder_.error_text());
            for (const auto& [key, p] : pending_) {
                if (!p.end_of_stream) add(Finished(p));
            }
            pending_.clear();
            if (held_ && update_.empty()) update_ = std::move(held_->work.config_update);
            DropHeld();
            if (eos_) add(Finished(*eos_));
            eos_.reset();
            for (const InputWork& w : todo_) {
                Pending p;
                p.ordinal = w.ordinal;
                p.flags = w.flags;
                add(Finished(p));
            }
            todo_.clear();
            newest_ = 0;
            // The next picture may be a key frame without parameter sets of its own.
            if (csd_.empty()) {
                csd_ = sent_csd_;
                csd_is_copy_ = true;
            }
            {
                const std::lock_guard<std::mutex> lock(c_.mu_);
                for (const InputWork& w : c_.incoming_) {
                    Pending p;
                    p.ordinal = w.ordinal;
                    p.flags = w.flags;
                    add(Finished(p));
                }
                c_.incoming_.clear();
                c_.flushed_ = std::move(flushed);
                c_.flush_requested_ = false;
            }
            c_.flush_done_.notify_all();
        }

        void Deliver() {
            if (outputs_.empty()) return;
            std::vector<WorkResult> works;
            std::vector<std::shared_ptr<BufferAllocator>> owners;
            for (Output& o : outputs_) {
                works.push_back(std::move(o.work));
                owners.push_back(std::move(o.allocator));
            }
            outputs_.clear();
            if (c_.listener_->OnWorkDone(works)) return;  // the client owns the pictures now
            for (size_t i = 0; i < works.size(); ++i) {
                if (works[i].picture != nullptr && owners[i] != nullptr) owners[i]->Deallocate(works[i].picture->id());
            }
        }

        void Wait() {
            std::vector<struct pollfd> fds(2);
            fds[0].fd = failed_ ? -1 : decoder_.fd();
            fds[0].events = failed_ ? static_cast<short>(0) : decoder_.PollEvents();
            fds[1].fd = c_.wake_fd_->get();
            fds[1].events = POLLIN;
            int timeout = !failed_ && decoder_.HasDeadline() ? 50 : -1;
            const auto within = [&timeout](int64_t ms) {
                const int limit = static_cast<int>(std::max<int64_t>(ms, 0));
                if (timeout < 0 || limit < timeout) timeout = limit;
            };
            const auto add = [&fds](int fd) {
                struct pollfd p {};
                p.fd = fd;
                p.events = POLLIN;
                fds.push_back(p);
            };
            const int64_t now = c_.ops_.NowMs();
            if (WantsBuffer()) {
                if (now < retry_ms_) {
                    within(retry_ms_ - now);
                } else {
                    add(pool_.allocator->waitable_fd());
                }
            }
            for (const Slot& s : slots_) {
                // During a resolution change and after the end of the stream fences do not matter.
                if (failed_ || s.state != Slot::kFence || !decoder_.CanQueueCapture()) continue;
                add(s.fence.get());
                within(s.fence_deadline_ms - now);
            }
            const int rc = c_.ops_.PollMany(fds.data(), fds.size(), timeout);
            if (rc < 0) Fail(kC2Corrupted, "poll");
            if ((fds[1].revents & POLLIN) != 0) {
                uint64_t count = 0;
                [[maybe_unused]] const ssize_t n = ::read(c_.wake_fd_->get(), &count, sizeof(count));
            }
        }

        C2VenusComponent& c_;
        bool failed_ = false;
        bool again_ = false;  // go round once more before waiting
        Pool pool_;
        std::shared_ptr<BufferAllocator> dead_allocator_;
        int64_t retry_ms_ = 0;

        std::deque<InputWork> todo_;
        std::vector<uint8_t> csd_;       // goes in front of the next access unit
        std::vector<uint8_t> sent_csd_;  // the last one that did
        bool csd_is_copy_ = false;       // csd_ repeats sent_csd_ after a flush; new data replaces it
        std::map<int64_t, Pending> pending_;  // by V4L2 timestamp: frame index + 1
        int64_t newest_ = 0;                  // key of the latest picture that came out
        std::optional<Pending> eos_;          // the stream is being drained
        std::optional<Output> held_;          // the picture of the work that ends the stream

        CaptureFormat format_;
        std::vector<Slot> slots_;
        uint64_t use_counter_ = 0;
        Blob update_;  // for the next picture
        std::vector<Output> outputs_;

        VenusDecoder decoder_;  // last: it calls back into the members above
    };

    void Log(const std::string& line) const {
        if (config_.log) config_.log(std::string(config_.codec->name) + ": " + line);
    }

    static void WakeFd(const UniqueFd& fd) {
        const uint64_t one = 1;
        [[maybe_unused]] const ssize_t n = ::write(fd.get(), &one, sizeof(one));
    }
    void Wake() const { WakeFd(*wake_fd_); }

    Pool CurrentPool() const {
        Pool pool;
        uint64_t id = 0;
        if (!interface_->OutputPool(&id)) return pool;
        if (id == kPoolBasicGraphic) {
            pool.local = true;
            return pool;
        }
        const std::lock_guard<std::mutex> lock(mu_);
        const auto it = pools_.find(id);
        if (it == pools_.end()) return pool;
        pool.local = it->second == nullptr;
        pool.allocator = it->second;
        return pool;
    }

    // With api_mu_ held.
    void StopWorker() {
        if (!thread_.joinable()) return;
        {
            const std::lock_guard<std::mutex> lock(mu_);
            exit_ = true;
            running_ = false;
        }
        Wake();
        thread_.join();
        const std::lock_guard<std::mutex> lock(mu_);
        incoming_.clear();
    }

    V4l2Ops& ops_;
    const ComponentConfig config_;
    const std::shared_ptr<ComponentListener> listener_;
    const std::shared_ptr<W737C2Interface> interface_;
    const std::shared_ptr<UniqueFd> wake_fd_;

    std::mutex api_mu_;  // one state change at a time; held while the worker is waited for
    State state_ = State::kStopped;
    std::thread thread_;

    mutable std::mutex mu_;  // below; never held during a call to the outside
    std::condition_variable flush_done_;
    std::deque<InputWork> incoming_;
    std::vector<WorkResult> flushed_;
    bool running_ = false;
    bool exit_ = false;
    bool flush_requested_ = false;
    std::map<uint64_t, std::shared_ptr<BufferAllocator>> pools_;
    uint64_t next_pool_ = kPoolPlatformStart;
};

}  // namespace w737::codec2
