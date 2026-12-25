// SPDX-License-Identifier: Apache-2.0
// State machine between ISensors and the SLPI sensor core: which requests to send, and which events
// to deliver. No sockets, clocks, locks or Android headers; the caller serializes all calls.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

#include "w737_ssc_probe.h"

namespace w737::sensors {

constexpr int32_t kHandleAccel = 1;
constexpr int32_t kHandleGyro = 2;
constexpr int32_t kHandleMag = 3;
constexpr int64_t kMinPeriodNs = 10'000'000;       // 100 Hz
constexpr int64_t kMaxPeriodNs = 200'000'000;      // 5 Hz
constexpr int64_t kDefaultPeriodNs = 40'000'000;   // activate() without batch()

// Accuracy of a sample: the SLPI and Android use the same values
constexpr int32_t kStatusUnreliable = 0;
constexpr int32_t kStatusMedium = 2;
constexpr int32_t kStatusHigh = 3;

// One SLPI data stream. The calibration streams have no handle: they run while their parent does and
// report the offset that is subtracted from its samples.
struct StreamSpec {
    int32_t handle;
    const char* type;
    int parent;               // Index of the stream this one calibrates, or -1
    int32_t default_status;   // Until a calibration has been reported
};
inline constexpr StreamSpec kStreamSpecs[] = {
        {kHandleAccel, "accel", -1, kStatusHigh},
        {kHandleGyro, "gyro", -1, kStatusMedium},
        {kHandleMag, "mag", -1, kStatusUnreliable},
        {0, "gyro_cal", 1, 0},
        {0, "mag_cal", 2, 0},
};
constexpr size_t kStreamCount = sizeof(kStreamSpecs) / sizeof(kStreamSpecs[0]);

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

// Accel must be there; the other streams are optional and only looked for in the fast phase.
class SensorsCore {
  public:
    struct Callbacks {
        std::function<void(const std::vector<uint8_t>&)> send;  // A QMI packet for the SSC service
        std::function<void(int32_t handle, int64_t ts_ns, const Vec3&, int32_t status)> emit_sample;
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

    explicit SensorsCore(Callbacks cb) : cb_(std::move(cb)) {
        for (size_t i = 0; i < kStreamCount; ++i) {
            streams_[i].spec = &kStreamSpecs[i];
            streams_[i].status = kStreamSpecs[i].default_status;
        }
    }

    static bool IsHandle(int32_t handle) { return handle >= kHandleAccel && handle <= kHandleMag; }

    // The SLPI has this sensor
    bool ready(int32_t handle) const { return IsHandle(handle) && Get(handle).suid.valid(); }
    bool all_ready() const { return ready(kHandleAccel) && ready(kHandleGyro) && ready(kHandleMag); }
    bool enabled(int32_t handle) const { return IsHandle(handle) && Get(handle).wanted; }

    // ---- Requests from the framework. They take effect at the next Tick(). ----

    void SetEnabled(int32_t handle, bool enabled) {
        if (IsHandle(handle)) Get(handle).wanted = enabled;
    }
    void SetPeriodNs(int32_t handle, int64_t period_ns) {
        if (IsHandle(handle)) Get(handle).desired_rate_hz = PeriodToRateHz(period_ns);
    }

    bool RequestFlush(int32_t handle) {
        if (!enabled(handle)) return false;
        ++Get(handle).pending_flushes;
        return true;
    }

    // The framework died or starts a new session: do not leave a sensor running
    void OnClientDisconnect(int64_t now_ms) {
        for (Stream& s : streams_) {
            s.wanted = false;
            s.pending_flushes = 0;
        }
        ReconcileAll(now_ms);
    }

    // ---- Events from the SLPI ----

    void OnServiceUp(int64_t now_ms) {
        service_up_ = true;
        lookup_since_ms_ = now_ms;
        SendLookups(now_ms);
    }

    // Keeps the framework's wishes, so the streams come back with the service
    void OnServiceDown() {
        service_up_ = false;
        for (Stream& s : streams_) {
            s.suid = {};
            s.active = false;
            s.enable_acked = false;
            s.closing = false;
            s.disable_txns.clear();
        }
    }

    void OnPacket(const uint8_t* data, size_t size, int64_t now_ms, int64_t now_boottime_ns) {
        QmiMessage m;
        if (!service_up_ || !ParseQmi({data, size}, &m)) return;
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
            return;
        }
        for (Stream& s : streams_) {
            if (!s.suid.valid() || !(suid == s.suid)) continue;
            if (s.spec->parent < 0) {
                OnSamples(s, events, now_ms, now_boottime_ns);
            } else {
                OnCalibration(s, events);
            }
            return;
        }
    }

    // Runs whatever is due
    void Tick(int64_t now_ms) {
        for (Stream& s : streams_) DrainFlushes(s);
        if (LookupPending(next_lookup_ms_) && now_ms >= next_lookup_ms_) SendLookups(now_ms);
        ReconcileAll(now_ms);
    }

    // Milliseconds until the next Tick() is needed, or -1 if only an event can change anything
    int NextTimeoutMs(int64_t now_ms) const {
        int64_t due = -1;
        const auto at = [&due](int64_t t) { due = due < 0 ? t : std::min(due, t); };
        if (LookupPending(next_lookup_ms_)) at(next_lookup_ms_);
        for (const Stream& s : streams_) {
            if (!s.suid.valid()) continue;
            if (s.closing) at(s.next_disable_ms);
            if (s.active && !s.closing && !s.enable_acked) at(s.next_enable_ms);
        }
        return due < 0 ? -1 : static_cast<int>(std::clamp<int64_t>(due - now_ms, 0, 60000));
    }

  private:
    struct Stream {
        const StreamSpec* spec{nullptr};

        // What the framework wants
        bool wanted{false};
        float desired_rate_hz{PeriodToRateHz(kDefaultPeriodNs)};
        uint32_t pending_flushes{0};

        // What the SLPI does
        Suid suid;
        bool active{false};
        float applied_rate_hz{0.0f};
        bool enable_acked{false};
        int enable_attempts{0};
        uint16_t enable_txn{0};
        int64_t next_enable_ms{0};
        bool closing{false};
        std::vector<uint16_t> disable_txns;
        int64_t next_disable_ms{0};
        int64_t closed_at_ms{0};

        TimestampSync timestamps;
        Vec3 bias;
        int32_t status{0};
    };

    Stream& Get(int32_t handle) { return streams_[handle - kHandleAccel]; }
    const Stream& Get(int32_t handle) const { return streams_[handle - kHandleAccel]; }

    bool Wanted(const Stream& s) const { return s.spec->parent < 0 ? s.wanted : streams_[s.spec->parent].wanted; }

    // Whether a lookup of this stream is still worth sending at that time
    bool Missing(const Stream& s, int64_t at_ms) const {
        return !s.suid.valid() && (s.spec->handle == kHandleAccel || at_ms - lookup_since_ms_ < kLookupFastPhaseMs);
    }
    bool LookupPending(int64_t at_ms) const {
        return service_up_ &&
               std::any_of(std::begin(streams_), std::end(streams_), [&](const Stream& s) { return Missing(s, at_ms); });
    }

    uint16_t Send(const std::vector<uint8_t>& pb) {
        const uint16_t txn = next_txn_++;
        if (next_txn_ == 0) next_txn_ = 1;
        cb_.send(BuildQmiPacket(txn, pb));
        return txn;
    }

    void SendLookups(int64_t now_ms) {
        for (const Stream& s : streams_) {
            if (Missing(s, now_ms)) Send(BuildSuidLookupRequest(s.spec->type));
        }
        next_lookup_ms_ = now_ms + (now_ms - lookup_since_ms_ < kLookupFastPhaseMs ? kLookupFastMs : kLookupSlowMs);
    }

    void DrainFlushes(Stream& s) {
        for (; s.pending_flushes > 0; --s.pending_flushes) cb_.emit_flush(s.spec->handle);
    }

    void ReconcileAll(int64_t now_ms) {
        for (Stream& s : streams_) Reconcile(s, now_ms);
    }

    // Moves the stream towards what the framework asked for
    void Reconcile(Stream& s, int64_t now_ms) {
        if (!s.suid.valid()) return;
        const bool on_change = s.spec->parent >= 0;
        if (Wanted(s)) {
            const bool new_rate = !on_change && std::fabs(s.desired_rate_hz - s.applied_rate_hz) >= 0.5f;
            const bool changed = !s.active || s.closing || new_rate;
            if (changed) {
                cb_.log(std::string(s.spec->type) + " on" +
                        (on_change ? "" : ", " + std::to_string(std::lround(s.desired_rate_hz)) + " Hz"));
                s.enable_attempts = 0;
            }
            if (changed || (!s.enable_acked && now_ms >= s.next_enable_ms)) {
                if (on_change && s.enable_attempts >= kEnableFastAttempts) {
                    // The samples are usable without it, so do not keep the thread busy
                    cb_.log(std::string(s.spec->type) + " does not answer");
                    s.enable_acked = true;
                } else {
                    SendEnable(s, now_ms);
                }
            }
        } else if (s.active && !s.closing) {
            cb_.log(std::string(s.spec->type) + " off");
            s.closing = true;
            s.disable_txns.clear();
            SendDisable(s, now_ms);
        } else if (s.closing && now_ms >= s.next_disable_ms) {
            if (s.disable_txns.size() < static_cast<size_t>(kDisableAttempts)) {
                SendDisable(s, now_ms);
            } else {
                cb_.log("the SLPI did not acknowledge the disable request");
                StreamClosed(s, now_ms);
            }
        }
    }

    void SendEnable(Stream& s, int64_t now_ms) {
        s.active = true;
        s.closing = false;
        s.disable_txns.clear();
        s.applied_rate_hz = s.desired_rate_hz;
        s.enable_acked = false;
        s.next_enable_ms =
                now_ms + (++s.enable_attempts <= kEnableFastAttempts ? kEnableRetryMs : kEnableSlowRetryMs);
        s.enable_txn = Send(s.spec->parent < 0 ? BuildEnableStreamRequest(s.suid, s.applied_rate_hz)
                                               : BuildEnableOnChangeRequest(s.suid));
    }

    void SendDisable(Stream& s, int64_t now_ms) {
        s.next_disable_ms = now_ms + kDisableRetryMs;
        s.disable_txns.push_back(Send(BuildDisableStreamRequest(s.suid)));
    }

    void StreamClosed(Stream& s, int64_t now_ms) {
        s.active = false;
        s.closing = false;
        s.disable_txns.clear();
        s.closed_at_ms = now_ms;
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
        for (Stream& s : streams_) {
            if (s.closing) {
                if (std::find(s.disable_txns.begin(), s.disable_txns.end(), m.txn) != s.disable_txns.end()) {
                    StreamClosed(s, now_ms);
                    return;
                }
            } else if (s.active && m.txn == s.enable_txn) {
                s.enable_acked = true;
                return;
            }
        }
    }

    void OnSuidResponse(const SscEvent& ev, int64_t now_ms) {
        std::string type;
        std::vector<Suid> suids;
        // The list stays empty until the sensor registry has been read
        if (!ParseSuidResponse(ev.payload, &type, &suids) || suids.empty() || !suids[0].valid()) return;
        for (Stream& s : streams_) {
            if (type != s.spec->type || s.suid.valid()) continue;
            s.suid = suids[0];
            cb_.log(type + " found");
            Reconcile(s, now_ms);
        }
    }

    void OnSamples(Stream& s, const std::vector<SscEvent>& events, int64_t now_ms, int64_t now_boottime_ns) {
        std::vector<std::pair<uint64_t, Vec3>> samples;
        for (const SscEvent& ev : events) {
            Vec3 v;
            if (ev.msg_id == kMsgReportMeasurement && ParseVec3(ev.payload, &v) && std::isfinite(v.x) &&
                std::isfinite(v.y) && std::isfinite(v.z)) {
                samples.emplace_back(ev.timestamp, v);
            }
        }
        if (samples.empty()) return;
        if (!s.wanted) {
            // Still streaming long after the last close: every disable request was lost
            if (!s.active && now_ms - s.closed_at_ms >= kStrayQuietMs) s.active = true;
            return;
        }
        DrainFlushes(s);
        for (const auto& [tick, v] : samples) {
            cb_.emit_sample(s.spec->handle, s.timestamps.Convert(tick, samples.back().first, now_boottime_ns),
                            {v.x - s.bias.x, v.y - s.bias.y, v.z - s.bias.z}, s.status);
        }
    }

    void OnCalibration(const Stream& s, const std::vector<SscEvent>& events) {
        Stream& target = streams_[s.spec->parent];
        for (const SscEvent& ev : events) {
            Vec3 bias;
            int32_t status = 0;
            if (ev.msg_id != kMsgReportCalibration || !ParseCalibration(ev.payload, &bias, &status)) continue;
            if (!std::isfinite(bias.x) || !std::isfinite(bias.y) || !std::isfinite(bias.z)) continue;
            if (status != target.status) {
                char line[96];
                std::snprintf(line, sizeof(line), "%s: accuracy %d, offset %.3f %.3f %.3f", s.spec->type,
                              static_cast<int>(status), static_cast<double>(bias.x), static_cast<double>(bias.y),
                              static_cast<double>(bias.z));
                cb_.log(line);
            }
            target.bias = bias;
            target.status = status;
        }
    }

    Callbacks cb_;
    Stream streams_[kStreamCount];

    bool service_up_{false};
    int64_t lookup_since_ms_{0};
    int64_t next_lookup_ms_{0};
    uint16_t next_txn_{1};
    bool bad_indication_logged_{false};
    bool rejection_logged_{false};
};

}  // namespace w737::sensors
