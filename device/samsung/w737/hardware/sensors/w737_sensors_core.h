// SPDX-License-Identifier: Apache-2.0
// State machine between ISensors and the SLPI sensor core: which requests to send, and which events
// to deliver. No sockets, clocks, locks or Android headers; the caller serializes all calls.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "w737_ssc_probe.h"

namespace w737::sensors {

constexpr int32_t kHandleAccel = 1;
constexpr int64_t kMinPeriodNs = 10'000'000;       // 100 Hz
constexpr int64_t kMaxPeriodNs = 200'000'000;      // 5 Hz
constexpr int64_t kDefaultPeriodNs = 40'000'000;   // activate() without batch()

inline float PeriodToRateHz(int64_t period_ns) {
    return 1e9f / static_cast<float>(std::clamp(period_ns, kMinPeriodNs, kMaxPeriodNs));
}

// Converts SLPI times (19.2 MHz QTimer) to strictly increasing CLOCK_BOOTTIME nanoseconds. The
// QTimer only spaces the samples of one indication, so a restarted SLPI leaves nothing to reset.
class TimestampSync {
  public:
    static constexpr int64_t kMaxSpanNs = 500'000'000;

    int64_t Convert(uint64_t tick, uint64_t last_tick, int64_t now_boottime_ns) {
        constexpr uint64_t kMaxSpanTicks = static_cast<uint64_t>(kMaxSpanNs) * 12 / 625;
        int64_t ts = now_boottime_ns;
        if (tick <= last_tick && last_tick - tick <= kMaxSpanTicks) {
            ts -= static_cast<int64_t>((last_tick - tick) * 625 / 12);
        }
        last_emitted_ns_ = std::max(ts, last_emitted_ns_ + 1);
        return last_emitted_ns_;
    }

  private:
    int64_t last_emitted_ns_{0};
};

class SensorsCore {
  public:
    struct Callbacks {
        std::function<void(const std::vector<uint8_t>&)> send;  // A QMI packet for the SSC service
        std::function<void(int64_t ts_ns, const Vec3&)> emit_accel;
        std::function<void(int32_t handle)> emit_flush;
        std::function<void(const std::string&)> log;
    };

    static constexpr int64_t kLookupFastMs = 1000;
    static constexpr int64_t kLookupFastPhaseMs = 30000;
    static constexpr int64_t kLookupSlowMs = 5000;
    static constexpr int64_t kEnableRetryMs = 1000;
    static constexpr int kEnableFastAttempts = 3;
    static constexpr int64_t kEnableSlowRetryMs = 5000;
    static constexpr int64_t kDisableRetryMs = 500;
    static constexpr int kDisableAttempts = 3;
    static constexpr int64_t kStrayQuietMs = 5000;

    explicit SensorsCore(Callbacks cb) : cb_(std::move(cb)) {}

    bool accel_ready() const { return link_ == Link::kReady; }
    bool enabled() const { return desired_enabled_; }

    // ---- Requests from the framework. They take effect at the next Tick(). ----

    void SetEnabled(bool enabled) { desired_enabled_ = enabled; }
    void SetPeriodNs(int64_t period_ns) { desired_rate_hz_ = PeriodToRateHz(period_ns); }

    bool RequestFlush(int32_t handle) {
        if (handle != kHandleAccel || !desired_enabled_) return false;
        ++pending_flushes_;
        return true;
    }

    // The framework died or starts a new session: do not leave the sensor running
    void OnClientDisconnect(int64_t now_ms) {
        desired_enabled_ = false;
        pending_flushes_ = 0;
        Reconcile(now_ms);
    }

    // ---- Events from the SLPI ----

    void OnServiceUp(int64_t now_ms) {
        link_ = Link::kLookupSuid;
        lookup_since_ms_ = now_ms;
        SendLookup(now_ms);
    }

    // Keeps the framework's wishes, so the stream comes back with the service
    void OnServiceDown() {
        link_ = Link::kWaitService;
        accel_suid_ = {};
        stream_active_ = false;
        enable_acked_ = false;
        closing_ = false;
        disable_txns_.clear();
    }

    void OnPacket(const uint8_t* data, size_t size, int64_t now_ms, int64_t now_boottime_ns) {
        QmiMessage m;
        if (link_ == Link::kWaitService || !ParseQmi({data, size}, &m)) return;
        if (m.type == kQmiResponse && m.msg_id == kQmiMsgClientReq) {
            OnResponse(m, now_ms);
            return;
        }
        if (m.type != kQmiIndication || (m.msg_id != kQmiMsgClientIndSmall && m.msg_id != kQmiMsgClientIndLarge)) {
            return;
        }
        Suid suid;
        std::vector<SscEvent> events;
        if (!ParseSscIndication(m, &suid, &events)) {
            if (!bad_indication_logged_) cb_.log("unreadable indication (" + std::to_string(size) + " bytes)");
            bad_indication_logged_ = true;
            return;
        }
        if (suid == Suid{kSuidLookup, kSuidLookup}) {
            for (const SscEvent& ev : events) {
                if (ev.msg_id == kMsgResponseSuid) OnSuidResponse(ev, now_ms);
            }
        } else if (link_ == Link::kReady && suid == accel_suid_) {
            OnSamples(events, now_ms, now_boottime_ns);
        }
    }

    // Runs whatever is due
    void Tick(int64_t now_ms) {
        DrainFlushes();
        if (link_ == Link::kLookupSuid && now_ms >= next_lookup_ms_) SendLookup(now_ms);
        Reconcile(now_ms);
    }

    // Milliseconds until the next Tick() is needed, or -1 if only an event can change anything
    int NextTimeoutMs(int64_t now_ms) const {
        int64_t due = -1;
        if (link_ == Link::kLookupSuid) due = next_lookup_ms_;
        if (link_ == Link::kReady && closing_) due = next_disable_ms_;
        if (link_ == Link::kReady && stream_active_ && !closing_ && !enable_acked_) due = next_enable_ms_;
        return due < 0 ? -1 : static_cast<int>(std::clamp<int64_t>(due - now_ms, 0, 60000));
    }

  private:
    enum class Link { kWaitService, kLookupSuid, kReady };

    uint16_t Send(const std::vector<uint8_t>& pb) {
        const uint16_t txn = next_txn_++;
        if (next_txn_ == 0) next_txn_ = 1;
        cb_.send(BuildQmiPacket(txn, pb));
        return txn;
    }

    void SendLookup(int64_t now_ms) {
        Send(BuildSuidLookupRequest("accel"));
        next_lookup_ms_ = now_ms + (now_ms - lookup_since_ms_ < kLookupFastPhaseMs ? kLookupFastMs : kLookupSlowMs);
    }

    void DrainFlushes() {
        for (; pending_flushes_ > 0; --pending_flushes_) cb_.emit_flush(kHandleAccel);
    }

    // Moves the stream towards what the framework asked for
    void Reconcile(int64_t now_ms) {
        if (link_ != Link::kReady) return;
        if (desired_enabled_) {
            const bool changed = !stream_active_ || closing_ || std::fabs(desired_rate_hz_ - applied_rate_hz_) >= 0.5f;
            if (changed) {
                cb_.log("accel on, " + std::to_string(std::lround(desired_rate_hz_)) + " Hz");
                enable_attempts_ = 0;
            }
            if (changed || (!enable_acked_ && now_ms >= next_enable_ms_)) SendEnable(now_ms);
        } else if (stream_active_ && !closing_) {
            cb_.log("accel off");
            closing_ = true;
            disable_txns_.clear();
            SendDisable(now_ms);
        } else if (closing_ && now_ms >= next_disable_ms_) {
            if (disable_txns_.size() < static_cast<size_t>(kDisableAttempts)) {
                SendDisable(now_ms);
            } else {
                cb_.log("the SLPI did not acknowledge the disable request");
                StreamClosed(now_ms);
            }
        }
    }

    void SendEnable(int64_t now_ms) {
        stream_active_ = true;
        closing_ = false;
        disable_txns_.clear();
        applied_rate_hz_ = desired_rate_hz_;
        enable_acked_ = false;
        next_enable_ms_ = now_ms + (++enable_attempts_ <= kEnableFastAttempts ? kEnableRetryMs : kEnableSlowRetryMs);
        enable_txn_ = Send(BuildEnableStreamRequest(accel_suid_, applied_rate_hz_));
    }

    void SendDisable(int64_t now_ms) {
        next_disable_ms_ = now_ms + kDisableRetryMs;
        disable_txns_.push_back(Send(BuildDisableStreamRequest(accel_suid_)));
    }

    void StreamClosed(int64_t now_ms) {
        stream_active_ = false;
        closing_ = false;
        disable_txns_.clear();
        closed_at_ms_ = now_ms;
    }

    void OnResponse(const QmiMessage& m, int64_t now_ms) {
        Span tlv;
        if (!m.Tlv(0x02, &tlv) || tlv.size < 4) return;
        if (const uint64_t result = ReadLe(tlv.data, 2); result != 0) {
            // The retry timers repeat what matters
            if (!rejection_logged_) {
                cb_.log("request rejected: QMI result " + std::to_string(result) + " error " +
                        std::to_string(ReadLe(tlv.data + 2, 2)));
            }
            rejection_logged_ = true;
            return;
        }
        if (closing_) {
            if (std::find(disable_txns_.begin(), disable_txns_.end(), m.txn) != disable_txns_.end()) StreamClosed(now_ms);
        } else if (stream_active_ && m.txn == enable_txn_) {
            enable_acked_ = true;
        }
    }

    void OnSuidResponse(const SscEvent& ev, int64_t now_ms) {
        std::string type;
        std::vector<Suid> suids;
        // The list stays empty until the sensor registry has been read
        if (link_ != Link::kLookupSuid || !ParseSuidResponse(ev.payload, &type, &suids)) return;
        if (type != "accel" || suids.empty() || !suids[0].valid()) return;
        accel_suid_ = suids[0];
        link_ = Link::kReady;
        cb_.log("accel found");
        Reconcile(now_ms);
    }

    void OnSamples(const std::vector<SscEvent>& events, int64_t now_ms, int64_t now_boottime_ns) {
        std::vector<std::pair<uint64_t, Vec3>> samples;
        for (const SscEvent& ev : events) {
            Vec3 v;
            if (ev.msg_id == kMsgReportMeasurement && ParseVec3(ev.payload, &v) && std::isfinite(v.x) &&
                std::isfinite(v.y) && std::isfinite(v.z)) {
                samples.emplace_back(ev.timestamp, v);
            }
        }
        if (samples.empty()) return;
        if (!desired_enabled_) {
            // Still streaming long after the last close: every disable request was lost
            if (!stream_active_ && now_ms - closed_at_ms_ >= kStrayQuietMs) stream_active_ = true;
            return;
        }
        DrainFlushes();
        for (const auto& [tick, v] : samples) {
            cb_.emit_accel(timestamps_.Convert(tick, samples.back().first, now_boottime_ns), v);
        }
    }

    Callbacks cb_;

    // What the framework wants
    bool desired_enabled_{false};
    float desired_rate_hz_{PeriodToRateHz(kDefaultPeriodNs)};
    uint32_t pending_flushes_{0};

    // What the SLPI does
    Link link_{Link::kWaitService};
    Suid accel_suid_;
    int64_t lookup_since_ms_{0};
    int64_t next_lookup_ms_{0};
    bool stream_active_{false};
    float applied_rate_hz_{0.0f};
    bool enable_acked_{false};
    int enable_attempts_{0};
    uint16_t enable_txn_{0};
    int64_t next_enable_ms_{0};
    bool closing_{false};
    std::vector<uint16_t> disable_txns_;
    int64_t next_disable_ms_{0};
    int64_t closed_at_ms_{0};
    uint16_t next_txn_{1};

    TimestampSync timestamps_;
    bool bad_indication_logged_{false};
    bool rejection_logged_{false};
};

}  // namespace w737::sensors
