// SPDX-License-Identifier: Apache-2.0
// Client handling of the Bluetooth HAL: background start, packet transfer, close, client death.

#pragma once

#include "w737_h4.h"
#include "w737_hci_setup.h"

#include "../common/w737_sco.h"

#include <condition_variable>
#include <thread>
#include <utility>

namespace w737 {

enum class InitStatus { kSuccess, kAlreadyInitialized, kNoInterface, kHardwareError };

// The Bluetooth stack of Android. Calls to a dead client must return without blocking.
class HciClient {
public:
    virtual ~HciClient() = default;
    virtual void initialization_complete(InitStatus status) = 0;
    virtual void packet_received(PacketType type, const std::vector<uint8_t>& packet) = 0;
    virtual bool is_alive() = 0;
    // Calls on_death once, on any thread, when the client process dies. False if it is dead already.
    virtual bool link_death(std::function<void()> on_death) = 0;
    virtual void unlink_death() = 0;
};

struct SessionConfig {
    // Android gives up after 3 s (bluetooth.gd.start_timeout) and restarts its process. This limit is
    // for the kernel side only.
    std::chrono::milliseconds init_timeout{8000};
    // At boot hci0 can appear late.
    std::chrono::milliseconds warm_up_timeout{60000};
    std::chrono::milliseconds send_timeout{2000};
    // Takes the sound of calls out of the packets; nullptr = off, everything goes to Android.
    ScoTap* sco{nullptr};
};

// One use of hci0, from initialize() to close(). The worker thread sets hci0 up, then reads packets
// and finally closes the socket. Without a client it only sets the address.
class HciSession : public std::enable_shared_from_this<HciSession> {
public:
    HciSession(HciKernel& kernel, const SessionConfig& config, LogFn log, const BdAddr& address,
               std::shared_ptr<HciClient> client, std::shared_ptr<HciSession> previous,
               std::function<void()> on_init_failed)
        : kernel_(kernel), config_(config), log_(std::move(log)), address_(address),
          client_(std::move(client)), previous_(std::move(previous)),
          on_init_failed_(std::move(on_init_failed)) {}

    ~HciSession() {
        // Only reached with a running thread if that thread drops the last reference itself.
        if (worker_.joinable()) worker_.detach();
        if (watchdog_.joinable()) watchdog_.detach();
    }

    const std::shared_ptr<HciClient>& client() const { return client_; }

    void start() {
        std::lock_guard<std::mutex> lock(threads_mu_);
        if (canceller_.cancelled()) return;
        const Clock::time_point begin = Clock::now();
        auto self = shared_from_this();
        if (client_) {
            const auto deadline = begin + config_.init_timeout;
            watchdog_ = std::thread([self, deadline] {
                running_ = self.get();
                self->watch_init(deadline);
            });
        }
        worker_ = std::thread([self, begin] {
            running_ = self.get();
            self->run(begin);
        });
    }

    // When this returns true, the socket is closed and the client gets no more calls. It returns false
    // if called from inside a client callback: the threads then end on their own right after it.
    bool stop() {
        canceller_.cancel();
        {
            std::lock_guard<std::mutex> lock(mu_);
            stopping_ = true;
        }
        cv_.notify_all();
        if (client_) client_->unlink_death();
        // Another thread may hold threads_mu_ and be waiting for this one.
        if (running_ == this) return false;
        std::lock_guard<std::mutex> lock(threads_mu_);
        for (std::thread* t : {&watchdog_, &worker_}) {
            if (t->joinable()) t->join();
        }
        // Still set only if the worker never ran.
        if (previous_) previous_->stop();
        return true;
    }

    enum class SendResult { kOk, kNotReady, kBadPacket, kFailed };

    SendResult send(PacketType type, const std::vector<uint8_t>& packet) {
        if (config_.sco && type == PacketType::kCommand) {
            std::vector<uint8_t> changed = packet;
            config_.sco->on_command(&changed);
            return send_now(type, changed);
        }
        return send_now(type, packet);
    }

private:
    SendResult send_now(PacketType type, const std::vector<uint8_t>& packet) {
        const std::vector<uint8_t> frame = make_frame(type, packet);
        if (frame.empty()) {
            log_(true, "refused to send a damaged or oversized packet, type " +
                               std::to_string(static_cast<int>(type)) + ", " +
                               std::to_string(packet.size()) + " bytes");
            return SendResult::kBadPacket;
        }
        // Keeps packets in order and the socket open during the call.
        std::lock_guard<std::mutex> lock(send_mu_);
        if (!channel_) return SendResult::kNotReady;
        const auto result = channel_->send(frame, Clock::now() + config_.send_timeout);
        if (result == HciSocket::Result::kOk) return SendResult::kOk;
        if (result != HciSocket::Result::kInterrupted) log_(true, "sending a packet failed");
        return SendResult::kFailed;
    }

    static long long ms_since(Clock::time_point begin) {
        return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - begin).count();
    }

    // True for exactly one caller, and never after stop().
    bool claim_report() {
        {
            std::lock_guard<std::mutex> lock(mu_);
            if (stopping_ || reported_) return false;
            reported_ = true;
        }
        cv_.notify_all();
        return true;
    }

    void report_failure(InitStatus status) {
        if (!claim_report()) return;
        canceller_.cancel();
        on_init_failed_();  // first, so that the client may call initialize() again
        client_->initialization_complete(status);
    }

    // The kernel can block for seconds inside one call, so the deadline needs its own thread.
    void watch_init(Clock::time_point deadline) {
        {
            std::unique_lock<std::mutex> lock(mu_);
            if (cv_.wait_until(lock, deadline, [this] { return stopping_ || reported_; })) return;
        }
        log_(true, "initialization timed out");
        report_failure(InitStatus::kHardwareError);
    }

    void run(Clock::time_point begin) {
        if (previous_) {
            previous_->stop();
            previous_.reset();
        }
        std::unique_ptr<HciSocket> channel;
        const auto timeout = client_ ? config_.init_timeout : config_.warm_up_timeout;
        const SetupResult result = HciSetup(kernel_, canceller_, log_, address_, begin + timeout)
                                           .run(client_ ? &channel : nullptr);
        if (result != SetupResult::kCancelled) {
            log_(result != SetupResult::kOk, std::string(client_ ? "initialization" : "address setup") +
                                                     ": " + to_string(result) + " after " +
                                                     std::to_string(ms_since(begin)) + " ms");
        }
        if (!client_) return;
        if (result != SetupResult::kOk) {
            report_failure(result == SetupResult::kNoInterface ? InitStatus::kNoInterface
                                                               : InitStatus::kHardwareError);
            return;
        }
        HciSocket& socket = *channel;
        {
            std::lock_guard<std::mutex> lock(send_mu_);
            channel_ = std::move(channel);
        }
        {
            Canceller::Watch watch(canceller_, socket);
            if (claim_report()) {
                client_->initialization_complete(InitStatus::kSuccess);
                read_packets(socket);
                if (config_.sco) config_.sco->end();
            }
        }
        std::lock_guard<std::mutex> lock(send_mu_);
        channel_.reset();
    }

    void read_packets(HciSocket& socket) {
        std::vector<uint8_t> frame, packet;
        PacketType type{};
        unsigned dropped = 0;
        for (;;) {
            const HciSocket::Result result = socket.receive(&frame, kNoDeadline);
            if (result == HciSocket::Result::kInterrupted) return;
            if (result == HciSocket::Result::kOk && split_frame(frame, &type, &packet)) {
                if (type == PacketType::kEvent) clamp_acl_length(&packet);
                if (config_.sco && type == PacketType::kEvent) config_.sco->on_event(packet);
                if (std::vector<uint8_t> reply;
                    config_.sco && type == PacketType::kSco && config_.sco->on_packet(packet, &reply)) {
                    const Clock::time_point begin = Clock::now();
                    send_now(PacketType::kSco, reply);
                    config_.sco->on_sent(
                            std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - begin).count());
                    continue;
                }
                client_->packet_received(type, packet);
                continue;
            }
            if (result == HciSocket::Result::kOk || result == HciSocket::Result::kTruncated) {
                // Log the 1st, 2nd, 4th, 8th, ... so that a broken controller cannot flood the log.
                ++dropped;
                if ((dropped & (dropped - 1)) == 0) {
                    log_(true, "dropped " + std::to_string(dropped) + " damaged packets so far");
                }
                continue;
            }
            // hci0 is gone. Android notices only through a Hardware Error event: it then restarts.
            log_(true, "lost the connection to hci0");
            client_->packet_received(PacketType::kEvent, {0x10, 0x01, 0x00});
            return;
        }
    }

    static inline thread_local const HciSession* running_ = nullptr;  // set in the session's threads

    HciKernel& kernel_;
    const SessionConfig config_;
    const LogFn log_;
    const BdAddr address_;
    const std::shared_ptr<HciClient> client_;
    std::shared_ptr<HciSession> previous_;  // used by the worker, or after it was joined
    const std::function<void()> on_init_failed_;

    Canceller canceller_;
    std::mutex threads_mu_;  // held while joining
    std::thread worker_, watchdog_;

    std::mutex mu_;
    std::condition_variable cv_;
    bool stopping_ = false, reported_ = false;

    std::mutex send_mu_;
    std::unique_ptr<HciSocket> channel_;
};

// The HAL without its binder part.
class HciController {
public:
    HciController(HciKernel& kernel, const BdAddr& address, LogFn log, SessionConfig config = {})
        : kernel_(kernel), address_(address), log_(std::move(log)), config_(config) {}

    ~HciController() { close(); }

    // Sets the address in the background, so that the first initialize() is fast enough.
    void warm_up() {
        std::lock_guard<std::mutex> lock(mu_);
        if (active_ || ending_) return;
        ending_ = std::make_shared<HciSession>(kernel_, config_, log_, address_, nullptr, nullptr,
                                               nullptr);
        ending_->start();
    }

    // Never blocks on hci0; the result goes to the client's initialization_complete().
    void initialize(const std::shared_ptr<HciClient>& client) {
        // The death notification of a crashed client can arrive after its successor.
        const auto current = active();
        if (current && !current->client()->is_alive()) retire(current.get());

        std::shared_ptr<HciSession> session;
        {
            std::lock_guard<std::mutex> lock(mu_);
            if (!active_) {
                const uint64_t id = ++last_id_;
                session = std::make_shared<HciSession>(kernel_, config_, log_, address_, client,
                                                       ending_, [this, id] { retire(id); });
                active_ = session;
                active_id_ = id;
                ending_.reset();
            }
        }
        if (!session) {
            log_(true, "refused a second client");
            client->initialization_complete(InitStatus::kAlreadyInitialized);
            return;
        }
        const std::weak_ptr<HciSession> weak = session;
        const bool linked = client->link_death([this, weak] {
            if (const auto dead = weak.lock()) {
                log_(true, "the client died, closing hci0");
                retire(dead.get());
                dead->stop();
            }
        });
        if (linked) {
            session->start();
        } else {
            log_(true, "the client died before initialization");
            retire(session.get());
            session->stop();
        }
    }

    void close() {
        std::shared_ptr<HciSession> session;
        {
            std::lock_guard<std::mutex> lock(mu_);
            if (active_) ending_ = std::move(active_);
            active_.reset();
            session = ending_;
        }
        if (!session || !session->stop()) return;
        std::lock_guard<std::mutex> lock(mu_);
        if (ending_ == session) ending_.reset();
    }

    HciSession::SendResult send(PacketType type, const std::vector<uint8_t>& packet) {
        const auto session = active();
        return session ? session->send(type, packet) : HciSession::SendResult::kNotReady;
    }

private:
    std::shared_ptr<HciSession> active() {
        std::lock_guard<std::mutex> lock(mu_);
        return active_;
    }

    // Makes room for a new client. The next session waits until this one has closed its socket.
    void retire(const HciSession* session) {
        std::lock_guard<std::mutex> lock(mu_);
        if (active_.get() == session) ending_ = std::move(active_);
    }
    void retire(uint64_t id) {
        std::lock_guard<std::mutex> lock(mu_);
        if (active_ && active_id_ == id) ending_ = std::move(active_);
    }

    HciKernel& kernel_;
    const BdAddr address_;
    const LogFn log_;
    const SessionConfig config_;
    std::mutex mu_;
    std::shared_ptr<HciSession> active_;  // has the client
    std::shared_ptr<HciSession> ending_;  // no client any more, but may still hold hci0
    uint64_t last_id_ = 0, active_id_ = 0;
};

}  // namespace w737
