// SPDX-License-Identifier: Apache-2.0
// One Venus encoder component, without Binder: the state machine behind android.hardware.media.c2.IComponent, the
// counterpart of C2VenusComponent. Every work brings one picture and takes one access unit back, in the same order.
#pragma once

#include <sys/eventfd.h>

#include <algorithm>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "w737_c2_component.h"
#include "w737_c2_interface.h"
#include "w737_c2_params.h"
#include "w737_venus_encoder.h"

namespace w737::codec2 {

// ---- C2Config values to V4L2 values ----

static_assert(C2Config::LEVEL_AVC_5_1 - C2Config::LEVEL_AVC_1 ==
              static_cast<int>(V4L2_MPEG_VIDEO_H264_LEVEL_5_1) - static_cast<int>(V4L2_MPEG_VIDEO_H264_LEVEL_1_0));
static_assert(C2Config::LEVEL_AVC_4 - C2Config::LEVEL_AVC_1 ==
              static_cast<int>(V4L2_MPEG_VIDEO_H264_LEVEL_4_0) - static_cast<int>(V4L2_MPEG_VIDEO_H264_LEVEL_1_0));
static_assert(C2Config::LEVEL_HEVC_MAIN_5_1 - C2Config::LEVEL_HEVC_MAIN_1 ==
              static_cast<int>(V4L2_MPEG_VIDEO_HEVC_LEVEL_5_1) - static_cast<int>(V4L2_MPEG_VIDEO_HEVC_LEVEL_1));
static_assert(C2Config::LEVEL_HEVC_MAIN_4 - C2Config::LEVEL_HEVC_MAIN_1 ==
              static_cast<int>(V4L2_MPEG_VIDEO_HEVC_LEVEL_4) - static_cast<int>(V4L2_MPEG_VIDEO_HEVC_LEVEL_1));

inline EncoderConfig ToEncoderConfig(uint32_t fourcc, const EncoderSettings& s) {
    EncoderConfig c;
    c.codec = fourcc;
    c.width = s.width;
    c.height = s.height;
    c.fps = static_cast<uint32_t>(std::clamp(s.frame_rate + 0.5f, 1.f, 240.f));
    c.bitrate = s.bitrate;
    c.constant_bitrate = s.constant_bitrate;
    if (fourcc == kFmtHevc) {
        c.profile = V4L2_MPEG_VIDEO_HEVC_PROFILE_MAIN;
        c.level = static_cast<int32_t>(s.level - static_cast<uint32_t>(C2Config::LEVEL_HEVC_MAIN_1));
    } else {
        switch (s.profile) {
            case C2Config::PROFILE_AVC_BASELINE:
                c.profile = V4L2_MPEG_VIDEO_H264_PROFILE_BASELINE;
                break;
            case C2Config::PROFILE_AVC_CONSTRAINED_BASELINE:
                c.profile = V4L2_MPEG_VIDEO_H264_PROFILE_CONSTRAINED_BASELINE;
                break;
            case C2Config::PROFILE_AVC_MAIN:
                c.profile = V4L2_MPEG_VIDEO_H264_PROFILE_MAIN;
                break;
            default:
                c.profile = V4L2_MPEG_VIDEO_H264_PROFILE_HIGH;
                break;
        }
        c.level = static_cast<int32_t>(s.level - static_cast<uint32_t>(C2Config::LEVEL_AVC_1));
    }
    c.min_qp = s.min_qp;
    c.max_qp = s.max_qp;
    const bool full = s.color.range == C2Color::RANGE_FULL;
    if (s.color.matrix == C2Color::MATRIX_BT601) {
        c.matrix = full ? kBt601Full : kBt601Limited;
    } else {
        c.matrix = full ? kBt709Full : kBt709Limited;
    }
    return c;
}

// ---- Component ----

class C2VenusEncoder {
public:
    C2VenusEncoder(V4l2Ops& ops, ComponentConfig config, std::shared_ptr<ComponentListener> listener)
        : ops_(ops),
          config_(std::move(config)),
          listener_(std::move(listener)),
          interface_(std::make_shared<W737C2Interface>(*config_.codec)),
          wake_fd_(::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC)) {}
    C2VenusEncoder(const C2VenusEncoder&) = delete;
    C2VenusEncoder& operator=(const C2VenusEncoder&) = delete;
    ~C2VenusEncoder() { Release(); }

    const std::shared_ptr<W737C2Interface>& interface() const { return interface_; }

    int32_t Start() {
        const std::lock_guard<std::mutex> api(api_mu_);
        if (state_ != State::kStopped || wake_fd_.get() < 0) return kC2BadState;
        auto worker = std::make_unique<Worker>(*this);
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
        return kC2Ok;
    }

    int32_t Release() {
        const std::lock_guard<std::mutex> api(api_mu_);
        StopWorker();
        state_ = State::kReleased;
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

    int32_t Drain() {
        InputWork w;
        w.flags = kFlagEndOfStream;
        w.ordinal.frame_index = kInternalDrain;
        std::vector<InputWork> works;
        works.push_back(std::move(w));
        return Queue(std::move(works));
    }

    // Output is linear and ours, so there are no pools (see W737C2Interface::BuildEncoder()).
    uint64_t CreatePool(std::shared_ptr<BufferAllocator>) { return kPoolBasicLinear; }
    int32_t DestroyPool(uint64_t) { return kC2NotFound; }

private:
    enum class State { kStopped, kRunning, kReleased };
    static constexpr int64_t kInternalDrain = -1;
    static constexpr int kFenceTimeoutMs = 1000;

    // Everything that belongs to one Start()..Stop(). Created by Start(), then used by the worker thread only.
    class Worker : public EncoderClient {
    public:
        explicit Worker(C2VenusEncoder& component) : c_(component), encoder_(component.ops_, *this) {}

        int Open() {
            settings_ = c_.interface_->Encoder();
            EncoderConfig config = ToEncoderConfig(c_.config_.codec->fourcc, settings_);
            config.capture_size = c_.config_.encoder_capture_size;
            const int rc = encoder_.Open(c_.config_.node, config);
            if (rc == 0 && !logged_) {
                logged_ = true;
                c_.Log(Format("encoding %ux%u, %.1f pictures/s, %u bit/s %s, profile 0x%x level 0x%x", settings_.width,
                              settings_.height, static_cast<double>(settings_.frame_rate), settings_.bitrate,
                              settings_.constant_bitrate ? "constant" : "variable", settings_.profile, settings_.level));
            }
            return rc;
        }
        const std::string& error_text() const { return encoder_.error_text(); }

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
                if (flush) {
                    Flush();
                    continue;
                }
                again_ = false;
                if (!failed_ && encoder_.is_open() && encoder_.Process(0) < 0) Fail(encoder_.error_text());
                if (!failed_) Feed();
                Deliver();
                if (!again_) Wait();
            }
            Deliver();
            encoder_.Close();
        }

        // ---- EncoderClient ----

        void OnPacket(const EncodedPacket& p) override {
            if (!p.headers->empty() && *p.headers != headers_) {
                headers_ = *p.headers;
                headers_sent_ = false;
            }
            if (p.size == 0) return;
            // The encoder does not reorder. Pictures before this one were dropped by the firmware.
            while (!pending_.empty() && pending_.front().key < p.key) {
                outputs_.push_back(Finished(pending_.front()));
                pending_.pop_front();
            }
            if (pending_.empty() || pending_.front().key != p.key) return c_.Log("a packet without a picture was dropped");
            const Pending work = pending_.front();
            pending_.pop_front();

            const bool prepend = p.sync && settings_.prepend_headers;
            const size_t size = p.size + (prepend ? headers_.size() : 0);
            auto packet = std::make_shared<LinearPacket>();
            if (!Allocate(size, packet.get(), prepend, p)) return Fail("no memory for the output");
            WorkResult out = Finished(work);
            packet->sync = p.sync;
            out.packet = std::move(packet);
            if (!headers_sent_ && !headers_.empty()) {
                headers_sent_ = true;
                const std::unique_ptr<C2StreamInitDataInfo::output> csd =
                        C2StreamInitDataInfo::output::AllocUnique(headers_.size(), 0u);
                std::memcpy(csd->m.value, headers_.data(), headers_.size());
                AppendParam(&out.config_update, *csd);
            }
            if (work.end_of_stream) {
                held_ = std::move(out);  // goes out last, with the flag
            } else {
                outputs_.push_back(std::move(out));
            }
        }

        void OnEndOfStream(int status) override {
            if (status != 0) c_.Log("the firmware did not confirm the end of the stream");
            for (const Pending& p : pending_) {
                if (!p.end_of_stream) outputs_.push_back(Finished(p));
            }
            pending_.clear();
            if (eos_) {
                WorkResult out = held_ ? std::move(*held_) : Finished(*eos_);
                out.output_flags |= kFlagEndOfStream;
                if (eos_->ordinal.frame_index != kInternalDrain) outputs_.push_back(std::move(out));
            }
            held_.reset();
            eos_.reset();
            again_ = true;  // there can be input for the next stream
        }

    private:
        struct Pending {
            int64_t key = 0;
            Ordinal ordinal;
            uint32_t flags = 0;
            bool end_of_stream = false;
        };

        static WorkResult Finished(const Pending& p) {
            WorkResult r;
            r.ordinal = p.ordinal;
            r.input_flags = p.flags;
            return r;
        }

        void Fail(const std::string& why) {
            if (failed_) return;
            failed_ = true;
            c_.Log("failed: " + why);
            c_.listener_->OnError(kC2Corrupted);
        }

        bool Allocate(size_t size, LinearPacket* out, bool prepend, const EncodedPacket& p) {
            const uint64_t capacity = (static_cast<uint64_t>(size) + 4095) & ~uint64_t{4095};
            const int fd = c_.ops_.AllocDmaBuf(capacity);
            if (fd < 0) return false;
            auto* address = static_cast<uint8_t*>(c_.ops_.Map(fd, capacity, 0));
            if (address == nullptr) {
                c_.ops_.Close(fd);
                return false;
            }
            c_.ops_.SyncDmaBuf(fd, DMA_BUF_SYNC_START | DMA_BUF_SYNC_WRITE);
            size_t at = 0;
            if (prepend && !headers_.empty()) {
                std::memcpy(address, headers_.data(), headers_.size());
                at = headers_.size();
            }
            std::memcpy(address + at, p.data, p.size);
            c_.ops_.SyncDmaBuf(fd, DMA_BUF_SYNC_END | DMA_BUF_SYNC_WRITE);
            c_.ops_.Unmap(address, capacity);
            out->fd = fd;
            out->close = [&ops = c_.ops_](int f) { ops.Close(f); };
            out->capacity = capacity;
            out->length = static_cast<uint32_t>(size);
            return true;
        }

        // ---- Input ----

        void Feed() {
            while (!todo_.empty() && !failed_ && !eos_) {
                InputWork& w = todo_.front();
                const bool end = (w.flags & kFlagEndOfStream) != 0;
                Pending p;
                p.ordinal = w.ordinal;
                p.flags = w.flags;
                p.end_of_stream = end;
                if (w.image == nullptr) {
                    if (end) {
                        todo_.pop_front();
                        End(p);
                        return;
                    }
                    outputs_.push_back(Finished(p));
                    todo_.pop_front();
                    continue;
                }
                if (!encoder_.is_open() || encoder_.ended()) {  // after a flush or the end of a stream
                    encoder_.Close();
                    if (const int rc = Open(); rc < 0) return Fail(encoder_.error_text());
                    last_sync_.reset();
                    last_key_ = 0;
                }
                if (encoder_.FreeInputs() == 0) return;

                encoder_.SetBitrate(c_.interface_->Bitrate());
                p.key = std::max(w.ordinal.timestamp_us, last_key_ + 1);
                const bool wanted = c_.interface_->TakeSyncRequest();
                if (!last_sync_) {
                    last_sync_ = p.key;
                } else if (wanted || IntervalOver(p.key)) {
                    encoder_.RequestKeyFrame();
                    last_sync_ = p.key;
                }
                pending_.push_back(p);
                const int rc = Encode(*w.image, p.key);
                if (rc < 0) {
                    pending_.pop_back();
                    if (encoder_.failed()) return Fail(encoder_.error_text());
                    if (!complained_) c_.Log(Format("a picture of %ux%u cannot be used", w.image->view.width, w.image->view.height));
                    complained_ = true;
                    if (!end) outputs_.push_back(Finished(p));
                } else {
                    last_key_ = p.key;
                }
                c_.listener_->OnInputReleased(w.ordinal.frame_index);
                todo_.pop_front();
                if (end) return End(p);
            }
        }

        bool IntervalOver(int64_t key) const {
            if (settings_.sync_interval_us < 0) return false;
            // Half a picture early is better than one picture late.
            const auto tolerance = static_cast<int64_t>(500000.f / settings_.frame_rate);
            return key - *last_sync_ >= settings_.sync_interval_us - tolerance;
        }

        void End(const Pending& p) {
            eos_ = p;
            if (!encoder_.is_open() || encoder_.ended()) return OnEndOfStream(0);
            if (encoder_.Drain() < 0) Fail(encoder_.error_text());
        }

        int Encode(const InputImage& image, int64_t key) {
            if (image.fence.get() >= 0) {
                struct pollfd f {};
                f.fd = image.fence.get();
                f.events = POLLIN;
                if (::poll(&f, 1, kFenceTimeoutMs) <= 0) c_.Log("an input fence did not signal");
            }
            void* const address = c_.ops_.Map(image.fd.get(), image.view.size, 0);
            if (address == nullptr) return -EINVAL;
            ImageView view = image.view;
            view.data = static_cast<const uint8_t*>(address);
            c_.ops_.SyncDmaBuf(image.fd.get(), DMA_BUF_SYNC_START | DMA_BUF_SYNC_READ);
            const int rc = encoder_.QueuePicture(view, key);
            c_.ops_.SyncDmaBuf(image.fd.get(), DMA_BUF_SYNC_END | DMA_BUF_SYNC_READ);
            c_.ops_.Unmap(address, image.view.size);
            return rc;
        }

        // ---- Commands and waiting ----

        void Flush() {
            Deliver();  // finished works are not part of the flush
            std::vector<WorkResult> flushed;
            const auto add = [&flushed](const Pending& p) {
                WorkResult w = Finished(p);
                w.status = kC2NotFound;
                if (p.ordinal.frame_index != kInternalDrain) flushed.push_back(std::move(w));
            };
            encoder_.Close();  // opened again for the next picture
            for (const Pending& p : pending_) {
                if (!p.end_of_stream) add(p);
            }
            pending_.clear();
            held_.reset();
            if (eos_) add(*eos_);
            eos_.reset();
            const auto add_input = [&add](const InputWork& w) {
                Pending p;
                p.ordinal = w.ordinal;
                p.flags = w.flags;
                add(p);
            };
            for (const InputWork& w : todo_) add_input(w);
            todo_.clear();
            {
                const std::lock_guard<std::mutex> lock(c_.mu_);
                for (const InputWork& w : c_.incoming_) add_input(w);
                c_.incoming_.clear();
                c_.flushed_ = std::move(flushed);
                c_.flush_requested_ = false;
            }
            c_.flush_done_.notify_all();
        }

        void Deliver() {
            if (outputs_.empty()) return;
            std::vector<WorkResult> works;
            works.swap(outputs_);
            c_.listener_->OnWorkDone(works);
        }

        void Wait() {
            const bool device = !failed_ && encoder_.is_open() && !encoder_.ended();
            struct pollfd fds[2] = {};
            fds[0].fd = device ? encoder_.fd() : -1;
            fds[0].events = device ? encoder_.PollEvents() : static_cast<short>(0);
            fds[1].fd = c_.wake_fd_.get();
            fds[1].events = POLLIN;
            if (c_.ops_.PollMany(fds, 2, device && encoder_.draining() ? 50 : -1) < 0) Fail("poll");
            if ((fds[1].revents & POLLIN) != 0) {
                uint64_t count = 0;
                [[maybe_unused]] const ssize_t n = ::read(c_.wake_fd_.get(), &count, sizeof(count));
            }
        }

        C2VenusEncoder& c_;
        EncoderSettings settings_;
        bool failed_ = false, again_ = false, logged_ = false, complained_ = false;
        std::deque<InputWork> todo_;
        std::deque<Pending> pending_;        // in the encoder, oldest first
        int64_t last_key_ = 0;
        std::optional<int64_t> last_sync_;   // key of the last picture that was to be a key frame
        std::vector<uint8_t> headers_;
        bool headers_sent_ = false;
        std::optional<Pending> eos_;         // the stream is being drained
        std::optional<WorkResult> held_;     // the packet of the work that ends the stream
        std::vector<WorkResult> outputs_;
        VenusEncoder encoder_;               // last: it calls back into the members above
    };

    void Log(const std::string& line) const {
        if (config_.log) config_.log(std::string(config_.codec->name) + ": " + line);
    }
    void Wake() const {
        const uint64_t one = 1;
        [[maybe_unused]] const ssize_t n = ::write(wake_fd_.get(), &one, sizeof(one));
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
    const UniqueFd wake_fd_;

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
};

// ---- The same calls for both kinds ----

class CodecCore {
public:
    virtual ~CodecCore() = default;
    virtual const std::shared_ptr<W737C2Interface>& interface() const = 0;
    virtual int32_t Start() = 0;
    virtual int32_t Stop() = 0;
    virtual int32_t Reset() = 0;
    virtual int32_t Release() = 0;
    virtual int32_t Queue(std::vector<InputWork> works) = 0;
    virtual int32_t Flush(std::vector<WorkResult>* flushed) = 0;
    virtual int32_t Drain() = 0;
    virtual uint64_t CreatePool(std::shared_ptr<BufferAllocator> allocator) = 0;
    virtual int32_t DestroyPool(uint64_t id) = 0;
};

template <typename T>
class CoreOf : public CodecCore {
public:
    CoreOf(V4l2Ops& ops, ComponentConfig config, std::shared_ptr<ComponentListener> listener)
        : core_(ops, std::move(config), std::move(listener)) {}
    const std::shared_ptr<W737C2Interface>& interface() const override { return core_.interface(); }
    int32_t Start() override { return core_.Start(); }
    int32_t Stop() override { return core_.Stop(); }
    int32_t Reset() override { return core_.Reset(); }
    int32_t Release() override { return core_.Release(); }
    int32_t Queue(std::vector<InputWork> works) override { return core_.Queue(std::move(works)); }
    int32_t Flush(std::vector<WorkResult>* flushed) override { return core_.Flush(flushed); }
    int32_t Drain() override { return core_.Drain(); }
    uint64_t CreatePool(std::shared_ptr<BufferAllocator> a) override { return core_.CreatePool(std::move(a)); }
    int32_t DestroyPool(uint64_t id) override { return core_.DestroyPool(id); }

private:
    T core_;
};

inline std::unique_ptr<CodecCore> MakeCore(V4l2Ops& ops, ComponentConfig config,
                                           std::shared_ptr<ComponentListener> listener) {
    if (config.codec->encoder) return std::make_unique<CoreOf<C2VenusEncoder>>(ops, std::move(config), std::move(listener));
    return std::make_unique<CoreOf<C2VenusComponent>>(ops, std::move(config), std::move(listener));
}

}  // namespace w737::codec2
