// SPDX-License-Identifier: Apache-2.0
// Native AIDL ISensors V3 HAL for Samsung Galaxy Book2 (SM-W737PZ): the LSM6DSM accelerometer and
// gyroscope and the AK0991x magnetometer of the Qualcomm sensor core (SLPI), reached over AF_QIPCRTR
// (SSC service 400). Log: logcat -s w737_sensors
//
// One thread owns the QRTR socket and writes the event queue. Binder calls only change SensorsCore
// under a short lock and wake that thread. It sleeps in poll() without a timeout while nothing is due.
//
//   --self-test  check the logic without QRTR or Binder
//   --probe      log the SUIDs and 8 raw samples, then exit (stop vendor.w737-sensors first)

#include <cerrno>
#include <csignal>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#if defined(__has_include) && __has_include(<linux/qrtr.h>)
#include <linux/qrtr.h>
#else
#define QRTR_NODE_BCAST 0xffffffffu
#define QRTR_PORT_CTRL  0xfffffffeu
enum qrtr_pkt_type {
    QRTR_TYPE_DATA = 1,
    QRTR_TYPE_HELLO = 2,
    QRTR_TYPE_BYE = 3,
    QRTR_TYPE_NEW_SERVER = 4,
    QRTR_TYPE_DEL_SERVER = 5,
    QRTR_TYPE_DEL_CLIENT = 6,
    QRTR_TYPE_RESUME_TX = 7,
    QRTR_TYPE_EXIT = 8,
    QRTR_TYPE_PING = 9,
    QRTR_TYPE_NEW_LOOKUP = 10,
    QRTR_TYPE_DEL_LOOKUP = 11,
};
struct sockaddr_qrtr {
    unsigned short sq_family;
    uint32_t sq_node;
    uint32_t sq_port;
};
struct qrtr_ctrl_pkt {
    uint32_t cmd;
    union {
        struct {
            uint32_t service;
            uint32_t instance;
            uint32_t node;
            uint32_t port;
        } server;
        struct {
            uint32_t node;
            uint32_t port;
        } client;
    };
} __attribute__((packed));
#endif
#include <aidl/android/hardware/sensors/BnSensors.h>
#include <android/binder_manager.h>
#include <android/binder_process.h>
#include <android/binder_stability.h>
#include <android/log.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "w737_fmq_view.h"
#include "w737_sensors_core.h"
#include "w737_sensors_selftest.h"
#include "w737_ssc_probe.h"

namespace w737::sensors {

static constexpr int kAfQipcrtr = 42;
static constexpr uint32_t kSscServiceId = 400;
static constexpr int64_t kServiceTimeoutMs = 120000;

static volatile sig_atomic_t g_stop = 0;
static void HandleSignal(int) { g_stop = 1; }

__attribute__((format(printf, 1, 2))) static void Log(const char* fmt, ...) {
    char buf[320];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    __android_log_write(ANDROID_LOG_INFO, "w737_sensors", buf);
    std::fprintf(stderr, "w737-sensors: %s\n", buf);
}

static int64_t NowNs(clockid_t clock) {
    timespec ts{};
    ::clock_gettime(clock, &ts);
    return static_cast<int64_t>(ts.tv_sec) * 1'000'000'000 + ts.tv_nsec;
}

static int64_t NowMs() { return NowNs(CLOCK_MONOTONIC) / 1'000'000; }

// Asks the name server on our own node to report SSC servers on this socket. -1 and errno on failure.
static int OpenSscLookup() {
    const int fd = ::socket(kAfQipcrtr, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    sockaddr_qrtr ctrl{};
    socklen_t ctrl_len = sizeof(ctrl);
    qrtr_ctrl_pkt lookup{};
    lookup.cmd = QRTR_TYPE_NEW_LOOKUP;
    lookup.server.service = kSscServiceId;
    bool ok = ::getsockname(fd, reinterpret_cast<sockaddr*>(&ctrl), &ctrl_len) == 0;
    ctrl.sq_port = QRTR_PORT_CTRL;
    ok = ok && ::sendto(fd, &lookup, sizeof(lookup), 0, reinterpret_cast<sockaddr*>(&ctrl), sizeof(ctrl)) ==
                       static_cast<ssize_t>(sizeof(lookup));
    if (ok) return fd;
    const int error = errno;
    ::close(fd);
    errno = error;
    return -1;
}

static int RunProbe() {
    struct sigaction sa {};
    sa.sa_handler = HandleSignal;
    ::sigaction(SIGTERM, &sa, nullptr);
    ::sigaction(SIGINT, &sa, nullptr);

    const int fd = OpenSscLookup();
    if (fd < 0) {
        Log("QRTR lookup failed: %s", std::strerror(errno));
        return 1;
    }
    Log("probe started, waiting for SSC service %u", kSscServiceId);

    sockaddr_qrtr ssc{};
    ssc.sq_family = kAfQipcrtr;
    bool found = false;
    SscProbe probe(
            [&](const std::vector<uint8_t>& pkt) {
                return ::sendto(fd, pkt.data(), pkt.size(), 0, reinterpret_cast<sockaddr*>(&ssc), sizeof(ssc)) ==
                       static_cast<ssize_t>(pkt.size());
            },
            [](const std::string& line) { Log("%s", line.c_str()); });

    std::vector<uint8_t> rx(65536);
    const int64_t started = NowMs();
    while (!probe.done()) {
        if (g_stop) {
            probe.Abort(NowMs());
            break;
        }
        if (!found && NowMs() - started >= kServiceTimeoutMs) {
            Log("FAIL: SSC service %u did not appear", kSscServiceId);
            break;
        }
        if (found) probe.Tick(NowMs());

        pollfd pfd{fd, POLLIN, 0};
        if (::poll(&pfd, 1, 100) <= 0) continue;
        sockaddr_qrtr src{};
        socklen_t slen = sizeof(src);
        const ssize_t n = ::recvfrom(fd, rx.data(), rx.size(), 0, reinterpret_cast<sockaddr*>(&src), &slen);
        if (n <= 0) continue;

        if (src.sq_port != QRTR_PORT_CTRL) {
            if (found && src.sq_node == ssc.sq_node && src.sq_port == ssc.sq_port) {
                probe.OnPacket(rx.data(), static_cast<size_t>(n), NowMs());
            }
            continue;
        }
        qrtr_ctrl_pkt cp{};
        if (static_cast<size_t>(n) < sizeof(cp)) continue;
        std::memcpy(&cp, rx.data(), sizeof(cp));
        if (cp.server.service != kSscServiceId || cp.server.node == 0) continue;
        if (cp.cmd == QRTR_TYPE_NEW_SERVER && !found) {
            found = true;
            ssc.sq_node = cp.server.node;
            ssc.sq_port = cp.server.port;
            Log("SSC service %u at node %u port %u", kSscServiceId, static_cast<unsigned>(ssc.sq_node),
                static_cast<unsigned>(ssc.sq_port));
            probe.Start(NowMs());
        } else if (cp.cmd == QRTR_TYPE_DEL_SERVER && found && cp.server.node == ssc.sq_node &&
                   cp.server.port == ssc.sq_port) {
            Log("SSC service went away");
            probe.Abort(NowMs());
        }
    }
    ::close(fd);
    return probe.passed() ? 0 : 1;
}

// ---- ISensors V3 ------------------------------------------------------------------------------

namespace aidl_sensors = ::aidl::android::hardware::sensors;
using aidl_sensors::Event;
using aidl_sensors::ISensors;
using aidl_sensors::ISensorsCallback;
using aidl_sensors::SensorInfo;
using aidl_sensors::SensorStatus;
using aidl_sensors::SensorType;
using ::aidl::android::hardware::common::fmq::MQDescriptor;
using ::aidl::android::hardware::common::fmq::SynchronizedReadWrite;
using ::ndk::ScopedAStatus;

// The queue holds raw Event structs that sensorservice reads with its own copy of this type. The
// generated header asserts the offset of every field.
static_assert(sizeof(Event) == 96);

template <typename T>
static FmqLayout ToLayout(const MQDescriptor<T, SynchronizedReadWrite>& d) {
    FmqLayout q;
    for (const auto& g : d.grantors) q.grantors.push_back({g.fdIndex, g.offset, g.extent});
    for (const auto& fd : d.handle.fds) q.fds.push_back(fd.get());
    q.quantum = d.quantum;
    q.flags = d.flags;
    return q;
}

// Never destroyed: its thread and the binder threads use it until the process ends.
class SensorsDaemon {
  public:
    static constexpr int64_t kReopenMs = 1000;
    static constexpr int kStuckFlushRetryMs = 100;
    static constexpr int64_t kQueueFullWaitNs = 20'000'000;
    static constexpr int64_t kDropLogPeriodMs = 10000;

    SensorsDaemon()
        : core_({.send = [this](const std::vector<uint8_t>& pkt) { packets_.push_back(pkt); },
                 .emit_sample =
                         [this](int32_t handle, int64_t ts, const Vec3& v, int32_t status) {
                             events_.push_back({session_, SampleEvent(handle, ts, v, status)});
                         },
                 .emit_flush = [this](int32_t handle) { events_.push_back({session_, FlushEvent(handle)}); },
                 .log = [](const std::string& line) { Log("%s", line.c_str()); }}) {}

    // False if the kernel has no QRTR at all (QEMU): then there is no sensor to offer
    bool Start() {
        const int fd = ::socket(kAfQipcrtr, SOCK_DGRAM | SOCK_CLOEXEC, 0);
        if (fd < 0 && errno == EAFNOSUPPORT) {
            Log("no AF_QIPCRTR in this kernel, offering no sensors");
            return false;
        }
        if (fd >= 0) ::close(fd);
        wake_efd_ = ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
        if (wake_efd_ < 0) {
            Log("eventfd: %s", std::strerror(errno));
            return false;
        }
        available_ = true;
        std::thread([this] { Run(); }).detach();
        return true;
    }

    bool available() const { return available_; }

    bool WaitAllReady(std::chrono::seconds timeout) {
        std::unique_lock<std::mutex> lock(core_mu_);
        return ready_cv_.wait_for(lock, timeout, [this] { return core_.all_ready(); });
    }

    bool SensorReady(int32_t handle) {
        std::lock_guard<std::mutex> lock(core_mu_);
        return core_.ready(handle);
    }

    // Ends the current session: stops the stream and forgets events that are not delivered yet
    uint64_t EndSession() {
        uint64_t session;
        {
            std::lock_guard<std::mutex> lock(core_mu_);
            session = ++session_;
            initialized_ = false;
            core_.OnClientDisconnect(NowMs());
        }
        Wake();
        return session;
    }

    // A late death notice of a former client must not end the session of the next one
    void EndSessionIfCurrent(uint64_t session) {
        {
            std::lock_guard<std::mutex> lock(core_mu_);
            if (session != session_) return;
            ++session_;
            initialized_ = false;
            core_.OnClientDisconnect(NowMs());
        }
        Wake();
        Log("sensorservice died, streams closed");
    }

    bool AttachQueues(uint64_t session, const FmqLayout& events, const FmqLayout& wake_lock) {
        std::lock_guard<std::mutex> lock(fmq_mu_);
        std::string error;
        // Nothing reads the wake lock queue: there is no wake-up sensor yet
        if (!event_fmq_.attach(events, true, true, &error)) {
            Log("event queue: %s", error.c_str());
        } else if (!wakelock_fmq_.attach(wake_lock, false, true, &error)) {
            Log("wake lock queue: %s", error.c_str());
        } else {
            queue_session_ = session;
            Log("event queue: %d events of %d bytes", static_cast<int>(event_fmq_.capacity()),
                static_cast<int>(sizeof(Event)));
            return true;
        }
        event_fmq_.reset();
        wakelock_fmq_.reset();
        return false;
    }

    void BeginSession(uint64_t session) {
        std::lock_guard<std::mutex> lock(core_mu_);
        if (session == session_) initialized_ = true;
    }

    // Runs fn on the core and wakes the QRTR thread if it returns STATUS_OK
    int32_t Update(const std::function<int32_t(SensorsCore&, bool initialized)>& fn) {
        int32_t status;
        {
            std::lock_guard<std::mutex> lock(core_mu_);
            status = fn(core_, initialized_);
        }
        if (status == STATUS_OK) Wake();
        return status;
    }

  private:
    struct OutEvent {
        uint64_t session;
        Event event;
        bool is_flush() const { return event.sensorType == SensorType::META_DATA; }
    };

    static SensorType TypeOf(int32_t handle) {
        if (handle == kHandleGyro) return SensorType::GYROSCOPE;
        return handle == kHandleMag ? SensorType::MAGNETIC_FIELD : SensorType::ACCELEROMETER;
    }

    static Event SampleEvent(int32_t handle, int64_t ts, const Vec3& v, int32_t status) {
        Event::EventPayload::Vec3 vec{};
        vec.x = v.x;
        vec.y = v.y;
        vec.z = v.z;
        vec.status = static_cast<SensorStatus>(status);
        Event e{};
        e.timestamp = ts;
        e.sensorHandle = handle;
        e.sensorType = TypeOf(handle);
        e.payload.set<Event::EventPayload::vec3>(vec);
        return e;
    }

    static Event FlushEvent(int32_t handle) {
        Event::EventPayload::MetaData meta{};
        meta.what = Event::EventPayload::MetaData::MetaDataEventType::META_DATA_FLUSH_COMPLETE;
        Event e{};
        e.timestamp = 0;
        e.sensorHandle = handle;
        e.sensorType = SensorType::META_DATA;
        e.payload.set<Event::EventPayload::meta>(meta);
        return e;
    }

    void Wake() {
        if (wake_efd_ < 0) return;
        const uint64_t one = 1;
        // EAGAIN means the counter is full, so the thread wakes up anyway
        [[maybe_unused]] const ssize_t n = ::write(wake_efd_, &one, sizeof(one));
    }

    void Run() {
        std::vector<uint8_t> rx(65536);
        std::vector<OutEvent> outbox;
        int64_t reopen_at = 0;
        bool open_error_logged = false;
        while (true) {
            if (qrtr_fd_ < 0 && NowMs() >= reopen_at) {
                qrtr_fd_ = OpenSscLookup();
                if (qrtr_fd_ >= 0) {
                    Log("waiting for SSC service %u", kSscServiceId);
                    open_error_logged = false;
                } else {
                    if (!open_error_logged) Log("QRTR lookup failed, retrying: %s", std::strerror(errno));
                    open_error_logged = true;
                    reopen_at = NowMs() + kReopenMs;
                }
            }

            std::vector<std::vector<uint8_t>> packets;
            int timeout;
            {
                std::lock_guard<std::mutex> lock(core_mu_);
                const int64_t now = NowMs();
                core_.Tick(now);
                packets.swap(packets_);
                outbox.insert(outbox.end(), events_.begin(), events_.end());
                events_.clear();
                timeout = core_.NextTimeoutMs(now);
            }
            for (const auto& pkt : packets) Send(pkt);
            const auto wake_within = [&timeout](int64_t ms) {
                if (timeout < 0 || ms < timeout) timeout = static_cast<int>(std::max<int64_t>(ms, 0));
            };
            if (!Deliver(&outbox)) wake_within(kStuckFlushRetryMs);
            if (qrtr_fd_ < 0) wake_within(reopen_at - NowMs());

            pollfd pfds[2] = {{wake_efd_, POLLIN, 0}, {qrtr_fd_, POLLIN, 0}};  // poll() skips fd -1
            if (::poll(pfds, 2, timeout) <= 0) continue;
            if (pfds[0].revents != 0) {
                uint64_t count;
                [[maybe_unused]] const ssize_t n = ::read(wake_efd_, &count, sizeof(count));
            }
            if (pfds[1].revents != 0 && !Receive(&rx)) {
                // ENETRESET when the name server (re)starts: it no longer knows about our lookup
                Log("QRTR socket error: %s, reopening", std::strerror(errno));
                ::close(qrtr_fd_);
                qrtr_fd_ = -1;
                reopen_at = NowMs() + kReopenMs;
                ServiceDown();
            }
        }
    }

    void Send(const std::vector<uint8_t>& pkt) {
        if (qrtr_fd_ < 0 || !service_up_) return;
        // SensorsCore repeats requests that get no answer
        if (::sendto(qrtr_fd_, pkt.data(), pkt.size(), MSG_DONTWAIT, reinterpret_cast<const sockaddr*>(&ssc_),
                     sizeof(ssc_)) != static_cast<ssize_t>(pkt.size())) {
            Log("request not sent: %s", std::strerror(errno));
        }
    }

    // False with errno set if the socket is unusable
    bool Receive(std::vector<uint8_t>* rx) {
        for (int i = 0; i < 32; ++i) {
            sockaddr_qrtr src{};
            socklen_t slen = sizeof(src);
            const ssize_t n = ::recvfrom(qrtr_fd_, rx->data(), rx->size(), MSG_DONTWAIT,
                                         reinterpret_cast<sockaddr*>(&src), &slen);
            if (n < 0) return errno == EAGAIN || errno == EINTR;
            if (src.sq_port == QRTR_PORT_CTRL) {
                OnControl(rx->data(), static_cast<size_t>(n));
            } else if (service_up_ && src.sq_node == ssc_.sq_node && src.sq_port == ssc_.sq_port) {
                std::lock_guard<std::mutex> lock(core_mu_);
                const bool was_ready = core_.all_ready();
                core_.OnPacket(rx->data(), static_cast<size_t>(n), NowMs(), NowNs(CLOCK_BOOTTIME));
                if (!was_ready && core_.all_ready()) ready_cv_.notify_all();
            }
        }
        return true;
    }

    void OnControl(const uint8_t* data, size_t size) {
        qrtr_ctrl_pkt cp{};
        if (size < sizeof(cp)) return;
        std::memcpy(&cp, data, sizeof(cp));
        if (cp.server.service != kSscServiceId || cp.server.node == 0) return;
        const bool current = service_up_ && cp.server.node == ssc_.sq_node && cp.server.port == ssc_.sq_port;
        if (cp.cmd == QRTR_TYPE_NEW_SERVER && !current) {
            if (service_up_) ServiceDown();
            ssc_ = {};
            ssc_.sq_family = kAfQipcrtr;
            ssc_.sq_node = cp.server.node;
            ssc_.sq_port = cp.server.port;
            service_up_ = true;
            Log("SSC service %u at node %u port %u", kSscServiceId, static_cast<unsigned>(ssc_.sq_node),
                static_cast<unsigned>(ssc_.sq_port));
            std::lock_guard<std::mutex> lock(core_mu_);
            core_.OnServiceUp(NowMs());
        } else if (cp.cmd == QRTR_TYPE_DEL_SERVER && current) {
            Log("SSC service went away");
            ServiceDown();
        }
    }

    void ServiceDown() {
        service_up_ = false;
        std::lock_guard<std::mutex> lock(core_mu_);
        core_.OnServiceDown();
        packets_.clear();
    }

    // Writes the outbox to the framework's queue. While the queue is full, samples are dropped but
    // flush events stay in the outbox: false if any are left.
    bool Deliver(std::vector<OutEvent>* outbox) {
        if (outbox->empty()) return true;
        std::vector<OutEvent> kept;
        int dropped = 0;
        {
            std::lock_guard<std::mutex> lock(fmq_mu_);
            bool may_wait = true;
            bool full = false;
            for (const OutEvent& out : *outbox) {
                if (!event_fmq_.attached() || out.session != queue_session_) continue;
                if (!full) full = !Write(out.event, &may_wait);
                if (!full) continue;
                if (out.is_flush()) {
                    kept.push_back(out);
                } else {
                    ++dropped;
                }
            }
        }
        outbox->swap(kept);
        if (dropped > 0) {
            dropped_ += dropped;
            if (const int64_t now = NowMs(); now >= next_drop_log_ms_) {
                next_drop_log_ms_ = now + kDropLogPeriodMs;
                Log("event queue full, %lld samples dropped so far", static_cast<long long>(dropped_));
            }
        }
        return outbox->empty();
    }

    // Waits for the reader once per Deliver(), so a stuck sensorservice cannot stall this thread
    bool Write(const Event& event, bool* may_wait) {
        bool written = event_fmq_.write(&event, 1);
        if (!written && *may_wait) {
            *may_wait = false;
            const int64_t deadline = NowNs(CLOCK_MONOTONIC) + kQueueFullWaitNs;
            // The first wait can return at once because of an old EVENTS_READ bit
            for (int64_t left = kQueueFullWaitNs; !written && left > 0; left = deadline - NowNs(CLOCK_MONOTONIC)) {
                event_fmq_.waitBits(ISensors::EVENT_QUEUE_FLAG_BITS_EVENTS_READ, left);
                written = event_fmq_.write(&event, 1);
            }
        }
        if (written) event_fmq_.wake(ISensors::EVENT_QUEUE_FLAG_BITS_READ_AND_PROCESS);
        return written;
    }

    bool available_{false};
    int wake_efd_{-1};

    std::mutex core_mu_;  // Never held during a system call that can block
    std::condition_variable ready_cv_;
    SensorsCore core_;
    std::vector<std::vector<uint8_t>> packets_;
    std::vector<OutEvent> events_;
    uint64_t session_{0};
    bool initialized_{false};

    std::mutex fmq_mu_;  // Never taken together with core_mu_
    W737FmqView<Event> event_fmq_;
    W737FmqView<uint32_t> wakelock_fmq_;
    uint64_t queue_session_{0};

    // QRTR thread only
    int qrtr_fd_{-1};
    bool service_up_{false};
    sockaddr_qrtr ssc_{};
    int64_t dropped_{0};
    int64_t next_drop_log_ms_{0};
};

class SensorsService : public aidl_sensors::BnSensors {
  public:
    explicit SensorsService(SensorsDaemon& daemon)
        : daemon_(daemon), recipient_(AIBinder_DeathRecipient_new(&OnDied)) {
        AIBinder_DeathRecipient_setOnUnlinked(recipient_.get(), &OnUnlinked);
    }

    ScopedAStatus getSensorsList(std::vector<SensorInfo>* out) override {
        out->clear();
        if (!daemon_.available()) return ScopedAStatus::ok();
        out->push_back(Info(kHandleAccel, "LSM6DSM Accelerometer", "STMicroelectronics", SensorType::ACCELEROMETER,
                            "android.sensor.accelerometer", 78.4532f, 0.0023956f, 0.25f));
        // The framework reads this list once, so do not offer what the SLPI does not have
        if (daemon_.SensorReady(kHandleGyro)) {
            out->push_back(Info(kHandleGyro, "LSM6DSM Gyroscope", "STMicroelectronics", SensorType::GYROSCOPE,
                                "android.sensor.gyroscope", 34.906586f, 0.0012217f, 0.6f));
        }
        if (daemon_.SensorReady(kHandleMag)) {
            out->push_back(Info(kHandleMag, "AK0991x Magnetometer", "Asahi Kasei Microdevices",
                                SensorType::MAGNETIC_FIELD, "android.sensor.magnetic_field", 4912.0f, 0.15f, 1.1f));
        }
        return ScopedAStatus::ok();
    }

    ScopedAStatus initialize(const MQDescriptor<Event, SynchronizedReadWrite>& events,
                             const MQDescriptor<int32_t, SynchronizedReadWrite>& wake_lock,
                             const std::shared_ptr<ISensorsCallback>& callback) override {
        std::lock_guard<std::mutex> lock(client_mu_);
        if (callback == nullptr) return Status(STATUS_BAD_VALUE);
        const uint64_t session = daemon_.EndSession();
        Unlink();
        if (!daemon_.AttachQueues(session, ToLayout(events), ToLayout(wake_lock))) return Status(STATUS_BAD_VALUE);

        callback_ = callback;
        // Freed by OnUnlinked, which libbinder also calls if linking fails
        cookie_ = new std::function<void()>([this, session] { daemon_.EndSessionIfCurrent(session); });
        if (const binder_status_t status =
                    AIBinder_linkToDeath(callback_->asBinder().get(), recipient_.get(), cookie_);
            status != STATUS_OK) {
            Log("cannot watch sensorservice, status %d", status);
            cookie_ = nullptr;
            callback_ = nullptr;
            return Status(status);
        }
        daemon_.BeginSession(session);
        Log("initialized");
        return ScopedAStatus::ok();
    }

    ScopedAStatus activate(int32_t handle, bool enabled) override {
        if (!IsSensor(handle)) return Status(STATUS_BAD_VALUE);
        return Status(daemon_.Update([&](SensorsCore& core, bool initialized) {
            if (!initialized) return STATUS_INVALID_OPERATION;
            core.SetEnabled(handle, enabled);
            return STATUS_OK;
        }));
    }

    ScopedAStatus batch(int32_t handle, int64_t period_ns, int64_t max_latency_ns) override {
        if (!IsSensor(handle) || period_ns <= 0 || max_latency_ns < 0) return Status(STATUS_BAD_VALUE);
        return Status(daemon_.Update([&](SensorsCore& core, bool) {
            core.SetPeriodNs(handle, period_ns);
            return STATUS_OK;
        }));
    }

    ScopedAStatus flush(int32_t handle) override {
        if (!IsSensor(handle)) return Status(STATUS_BAD_VALUE);
        return Status(daemon_.Update([&](SensorsCore& core, bool) {
            return core.RequestFlush(handle) ? STATUS_OK : STATUS_BAD_VALUE;
        }));
    }

    ScopedAStatus setOperationMode(OperationMode mode) override {
        return Status(mode == OperationMode::NORMAL ? STATUS_OK : STATUS_INVALID_OPERATION);
    }

    ScopedAStatus injectSensorData(const Event&) override { return Status(STATUS_INVALID_OPERATION); }
    ScopedAStatus registerDirectChannel(const SharedMemInfo&, int32_t*) override {
        return Status(STATUS_INVALID_OPERATION);
    }
    ScopedAStatus unregisterDirectChannel(int32_t) override { return Status(STATUS_INVALID_OPERATION); }
    ScopedAStatus configDirectReport(int32_t, int32_t, RateLevel, int32_t*) override {
        return Status(STATUS_INVALID_OPERATION);
    }

  private:
    static ScopedAStatus Status(int32_t status) {
        return status == STATUS_OK ? ScopedAStatus::ok() : ScopedAStatus::fromServiceSpecificError(status);
    }

    static void OnDied(void* cookie) { (*static_cast<std::function<void()>*>(cookie))(); }
    static void OnUnlinked(void* cookie) { delete static_cast<std::function<void()>*>(cookie); }

    bool IsSensor(int32_t handle) const { return daemon_.available() && SensorsCore::IsHandle(handle); }

    static SensorInfo Info(int32_t handle, const char* name, const char* vendor, SensorType type, const char* type_name,
                           float max_range, float resolution, float power_ma) {
        SensorInfo s;
        s.sensorHandle = handle;
        s.name = name;
        s.vendor = vendor;
        s.version = 1;
        s.type = type;
        s.typeAsString = type_name;
        s.maxRange = max_range;
        s.resolution = resolution;
        s.power = power_ma;
        s.minDelayUs = static_cast<int32_t>(kMinPeriodNs / 1000);
        s.maxDelayUs = static_cast<int32_t>(kMaxPeriodNs / 1000);
        s.fifoReservedEventCount = 0;
        s.fifoMaxEventCount = 0;
        s.flags = SensorInfo::SENSOR_FLAG_BITS_CONTINUOUS_MODE;
        return s;
    }

    void Unlink() {
        if (cookie_) AIBinder_unlinkToDeath(callback_->asBinder().get(), recipient_.get(), cookie_);
        cookie_ = nullptr;
        callback_ = nullptr;
    }

    SensorsDaemon& daemon_;
    std::mutex client_mu_;
    std::shared_ptr<ISensorsCallback> callback_;
    ndk::ScopedAIBinder_DeathRecipient recipient_;
    std::function<void()>* cookie_{nullptr};
};

static int RunService() {
    auto& daemon = *new SensorsDaemon;
    // sensorservice reads the sensor list once, so give the SLPI a moment to come up
    if (daemon.Start() && !daemon.WaitAllReady(std::chrono::seconds(8))) {
        Log("not all sensors are up yet, registering anyway");
    }

    ABinderProcess_setThreadPoolMaxThreadCount(2);
    ABinderProcess_startThreadPool();
    const auto service = ndk::SharedRefBase::make<SensorsService>(daemon);
    const std::string name = std::string(ISensors::descriptor) + "/default";
    const ndk::SpAIBinder binder = service->asBinder();
    AIBinder_markVintfStability(binder.get());
    const binder_status_t status = AServiceManager_addService(binder.get(), name.c_str());
    if (status != STATUS_OK) {
        Log("cannot register %s, status %d", name.c_str(), status);
        return 1;
    }
    Log("registered %s", name.c_str());
    ABinderProcess_joinThreadPool();
    return 1;
}

}  // namespace w737::sensors

int main(int argc, char** argv) {
    const std::string_view mode = argc > 1 ? argv[1] : "";
    if (mode == "--self-test") return w737::sensors::selftest::Run();
    if (mode == "--probe") return w737::sensors::RunProbe();
    if (!mode.empty()) {
        std::fprintf(stderr, "usage: %s [--self-test | --probe]\n", argv[0]);
        return 2;
    }
    return w737::sensors::RunService();
}
