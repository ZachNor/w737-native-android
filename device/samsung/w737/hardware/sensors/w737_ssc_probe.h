// SPDX-License-Identifier: Apache-2.0
// Wire format of the Qualcomm SSC service (QMI service 400) and a one-shot probe on top of it.
// No sockets, clocks or Android headers here, so w737_sensors_test.cpp can run it on any host.
//
// QMI frame:   type(1) txn(2) msg_id(2) len(2), then TLVs: id(1) len(2) value.
// Protobuf data TLVs (0x01 in a request, 0x02 in an indication) start with their own u16 length.
#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace w737::sensors {

constexpr uint8_t kQmiRequest = 0;
constexpr uint8_t kQmiResponse = 2;
constexpr uint8_t kQmiIndication = 4;
constexpr uint16_t kQmiMsgClientReq = 0x0020;
constexpr uint16_t kQmiMsgClientIndSmall = 0x0021;
constexpr uint16_t kQmiMsgClientIndLarge = 0x0022;

constexpr uint64_t kSuidLookup = 0xABABABABABABABABull;
constexpr uint32_t kMsgDisable = 10;
constexpr uint32_t kMsgRequestSuid = 512;
constexpr uint32_t kMsgEnableContinuous = 513;
constexpr uint32_t kMsgEnableOnChange = 514;
constexpr uint32_t kMsgResponseSuid = 768;
constexpr uint32_t kMsgReportCalibration = 1022;
constexpr uint32_t kMsgReportMeasurement = 1025;

struct Suid {
    uint64_t low{0};
    uint64_t high{0};
    bool valid() const { return low != 0 || high != 0; }
    bool operator==(const Suid& o) const { return low == o.low && high == o.high; }
};

struct Vec3 {
    float x{0.0f};
    float y{0.0f};
    float z{0.0f};
};

// ---- Encoding -------------------------------------------------------------------------------

inline void AppendLe(std::vector<uint8_t>& out, uint64_t v, int bytes) {
    for (int i = 0; i < bytes; ++i) out.push_back(static_cast<uint8_t>((v >> (i * 8)) & 0xFFu));
}

inline void AppendVarint(std::vector<uint8_t>& out, uint64_t v) {
    do {
        uint8_t b = static_cast<uint8_t>(v & 0x7Fu);
        v >>= 7;
        if (v != 0) b |= 0x80u;
        out.push_back(b);
    } while (v != 0);
}

inline void AppendTag(std::vector<uint8_t>& out, uint32_t field, uint32_t wire) {
    AppendVarint(out, (static_cast<uint64_t>(field) << 3) | (wire & 7u));
}

inline void AppendBytesField(std::vector<uint8_t>& out, uint32_t field, const std::vector<uint8_t>& payload) {
    AppendTag(out, field, 2);
    AppendVarint(out, payload.size());
    out.insert(out.end(), payload.begin(), payload.end());
}

inline std::vector<uint8_t> EncodeSuid(const Suid& s) {
    std::vector<uint8_t> b;
    AppendTag(b, 1, 1);
    AppendLe(b, s.low, 8);
    AppendTag(b, 2, 1);
    AppendLe(b, s.high, 8);
    return b;
}

// Client request: 1 = SUID, 2 = message id (fixed32, not varint), 3 = {1 = processor (1 = apps),
// 2 = suspend mode (0 = wakeup)}, 4 = {2 = payload}
inline std::vector<uint8_t> BuildSscClientRequest(const Suid& target, uint32_t msg_id,
                                                  const std::vector<uint8_t>& payload) {
    std::vector<uint8_t> body;
    if (!payload.empty()) AppendBytesField(body, 2, payload);
    std::vector<uint8_t> config;
    AppendTag(config, 1, 0);
    AppendVarint(config, 1);
    AppendTag(config, 2, 0);
    AppendVarint(config, 0);

    std::vector<uint8_t> msg;
    AppendBytesField(msg, 1, EncodeSuid(target));
    AppendTag(msg, 2, 5);
    AppendLe(msg, msg_id, 4);
    AppendBytesField(msg, 3, config);
    AppendBytesField(msg, 4, body);
    return msg;
}

inline std::vector<uint8_t> BuildSuidLookupRequest(const std::string& data_type) {
    std::vector<uint8_t> payload;
    AppendBytesField(payload, 1, std::vector<uint8_t>(data_type.begin(), data_type.end()));
    return BuildSscClientRequest({kSuidLookup, kSuidLookup}, kMsgRequestSuid, payload);
}

inline std::vector<uint8_t> BuildEnableStreamRequest(const Suid& suid, float rate_hz) {
    uint32_t bits = 0;
    std::memcpy(&bits, &rate_hz, sizeof(bits));
    std::vector<uint8_t> payload;
    AppendTag(payload, 1, 5);
    AppendLe(payload, bits, 4);
    return BuildSscClientRequest(suid, kMsgEnableContinuous, payload);
}

inline std::vector<uint8_t> BuildEnableOnChangeRequest(const Suid& suid) {
    return BuildSscClientRequest(suid, kMsgEnableOnChange, {});
}

inline std::vector<uint8_t> BuildDisableStreamRequest(const Suid& suid) {
    return BuildSscClientRequest(suid, kMsgDisable, {});
}

inline std::vector<uint8_t> BuildQmiPacket(uint16_t txn_id, const std::vector<uint8_t>& pb) {
    std::vector<uint8_t> tlvs;
    tlvs.push_back(0x01);  // Protobuf data
    AppendLe(tlvs, pb.size() + 2, 2);
    AppendLe(tlvs, pb.size(), 2);
    tlvs.insert(tlvs.end(), pb.begin(), pb.end());
    tlvs.push_back(0x10);  // Report type: 1 = large indications
    AppendLe(tlvs, 1, 2);
    tlvs.push_back(0x01);

    std::vector<uint8_t> pkt;
    pkt.push_back(kQmiRequest);
    AppendLe(pkt, txn_id, 2);
    AppendLe(pkt, kQmiMsgClientReq, 2);
    AppendLe(pkt, tlvs.size(), 2);
    pkt.insert(pkt.end(), tlvs.begin(), tlvs.end());
    return pkt;
}

// ---- Decoding -------------------------------------------------------------------------------

struct Span {
    const uint8_t* data{nullptr};
    size_t size{0};
};

inline uint64_t ReadLe(const uint8_t* p, int bytes) {
    uint64_t v = 0;
    for (int i = 0; i < bytes; ++i) v |= static_cast<uint64_t>(p[i]) << (i * 8);
    return v;
}

struct PbField {
    uint32_t number{0};
    uint32_t wire{0};
    uint64_t value{0};  // Wire types 0, 1 and 5
    Span bytes;         // Wire type 2
};

class PbReader {
  public:
    explicit PbReader(Span s) : p_(s.data), left_(s.size) {}

    // False at the end of the message and on malformed input; ok() tells them apart.
    bool Next(PbField* f) {
        if (left_ == 0) return false;
        uint64_t tag = 0;
        if (!Varint(&tag)) return Fail();
        *f = PbField{};
        f->number = static_cast<uint32_t>(tag >> 3);
        f->wire = static_cast<uint32_t>(tag & 7u);
        switch (f->wire) {
            case 0:
                return Varint(&f->value) || Fail();
            case 1:
            case 5: {
                const int n = f->wire == 1 ? 8 : 4;
                if (left_ < static_cast<size_t>(n)) return Fail();
                f->value = ReadLe(p_, n);
                Skip(n);
                return true;
            }
            case 2: {
                uint64_t len = 0;
                if (!Varint(&len) || len > left_) return Fail();
                f->bytes = {p_, static_cast<size_t>(len)};
                Skip(static_cast<size_t>(len));
                return true;
            }
            default:
                return Fail();
        }
    }
    bool ok() const { return ok_; }

  private:
    bool Varint(uint64_t* out) {
        uint64_t v = 0;
        for (int shift = 0; shift < 64; shift += 7) {
            if (left_ == 0) return false;
            const uint8_t b = *p_;
            Skip(1);
            v |= static_cast<uint64_t>(b & 0x7Fu) << shift;
            if ((b & 0x80u) == 0) {
                *out = v;
                return true;
            }
        }
        return false;
    }
    void Skip(size_t n) {
        p_ += n;
        left_ -= n;
    }
    bool Fail() {
        ok_ = false;
        left_ = 0;
        return false;
    }

    const uint8_t* p_;
    size_t left_;
    bool ok_{true};
};

struct QmiMessage {
    uint8_t type{0};
    uint16_t txn{0};
    uint16_t msg_id{0};
    Span tlvs;

    bool Tlv(uint8_t id, Span* out) const {
        size_t off = 0;
        while (tlvs.size - off >= 3) {
            const size_t len = static_cast<size_t>(ReadLe(tlvs.data + off + 1, 2));
            if (len > tlvs.size - off - 3) return false;
            if (tlvs.data[off] == id) {
                *out = {tlvs.data + off + 3, len};
                return true;
            }
            off += 3 + len;
        }
        return false;
    }
};

inline bool ParseQmi(Span s, QmiMessage* m) {
    if (s.size < 7) return false;
    const size_t len = static_cast<size_t>(ReadLe(s.data + 5, 2));
    if (len > s.size - 7) return false;
    m->type = s.data[0];
    m->txn = static_cast<uint16_t>(ReadLe(s.data + 1, 2));
    m->msg_id = static_cast<uint16_t>(ReadLe(s.data + 3, 2));
    m->tlvs = {s.data + 7, len};
    return true;
}

inline bool ParseSuid(Span s, Suid* out) {
    PbReader r(s);
    PbField f;
    while (r.Next(&f)) {
        if (f.wire != 1) continue;
        if (f.number == 1) out->low = f.value;
        if (f.number == 2) out->high = f.value;
    }
    return r.ok();
}

struct SscEvent {
    uint32_t msg_id{0};
    uint64_t timestamp{0};
    Span payload;
};

// Indication payload: 1 = SUID, repeated 2 = {1 = message id, 2 = timestamp, 3 = payload}
inline bool ParseSscIndication(const QmiMessage& m, Suid* suid, std::vector<SscEvent>* events) {
    Span tlv;
    if (!m.Tlv(0x02, &tlv) || tlv.size < 2) return false;
    const size_t len = static_cast<size_t>(ReadLe(tlv.data, 2));
    if (len > tlv.size - 2) return false;
    PbReader r({tlv.data + 2, len});
    PbField f;
    while (r.Next(&f)) {
        if (f.wire != 2) continue;
        if (f.number == 1 && !ParseSuid(f.bytes, suid)) return false;
        if (f.number == 2) {
            SscEvent ev;
            PbReader er(f.bytes);
            PbField ef;
            while (er.Next(&ef)) {
                if (ef.number == 1 && ef.wire == 5) ev.msg_id = static_cast<uint32_t>(ef.value);
                if (ef.number == 2 && ef.wire == 1) ev.timestamp = ef.value;
                if (ef.number == 3 && ef.wire == 2) ev.payload = ef.bytes;
            }
            if (!er.ok()) return false;
            events->push_back(ev);
        }
    }
    return r.ok();
}

// SUID response: 1 = data type, repeated 2 = SUID (none while the sensor is not available)
inline bool ParseSuidResponse(Span s, std::string* data_type, std::vector<Suid>* suids) {
    PbReader r(s);
    PbField f;
    while (r.Next(&f)) {
        if (f.wire != 2) continue;
        if (f.number == 1) data_type->assign(f.bytes.data, f.bytes.data + f.bytes.size);
        if (f.number == 2) {
            Suid suid;
            if (!ParseSuid(f.bytes, &suid)) return false;
            suids->push_back(suid);
        }
    }
    return r.ok();
}

// Measurement: repeated float 1, packed or not
inline bool ParseVec3(Span s, Vec3* out) {
    std::vector<float> v;
    const auto add = [&v](uint64_t raw) {
        const uint32_t bits = static_cast<uint32_t>(raw);
        float value = 0.0f;
        std::memcpy(&value, &bits, sizeof(value));
        v.push_back(value);
    };
    PbReader r(s);
    PbField f;
    while (r.Next(&f)) {
        if (f.number != 1) continue;
        if (f.wire == 5) add(f.value);
        if (f.wire == 2) {
            for (size_t i = 0; i + 4 <= f.bytes.size; i += 4) add(ReadLe(f.bytes.data + i, 4));
        }
    }
    if (!r.ok() || v.size() < 3) return false;
    *out = {v[0], v[1], v[2]};
    return true;
}

// Calibration: repeated float 1 = offset, repeated float 2 = matrix (not used), 3 = accuracy 0 to 3
inline bool ParseCalibration(Span s, Vec3* bias, int32_t* status) {
    if (!ParseVec3(s, bias)) return false;
    PbReader r(s);
    PbField f;
    while (r.Next(&f)) {
        if (f.number == 3 && f.wire == 0) *status = f.value <= 3 ? static_cast<int32_t>(f.value) : 0;
    }
    return r.ok();
}

// SM-W737PZ convention, the same as Android's sensor axes (0 and 1 measured on the tablet):
// ay > 0 -> 0 (landscape), ax > 0 -> 1, ay < 0 -> 2, ax < 0 -> 3
inline int ClassifyRotationFromAccel(const Vec3& a) {
    if (std::fabs(a.y) >= std::fabs(a.x)) return (a.y >= 0.0f) ? 0 : 2;
    return (a.x >= 0.0f) ? 1 : 3;
}

// ---- Probe ----------------------------------------------------------------------------------

// Finds the accel, gyro and mag SUIDs, logs kSamples raw accelerometer samples, then disables the
// stream and waits for the acknowledgement. Never leaves the stream enabled.
class SscProbe {
  public:
    using SendFn = std::function<bool(const std::vector<uint8_t>&)>;
    using LogFn = std::function<void(const std::string&)>;

    static constexpr int kSamples = 8;
    static constexpr float kRateHz = 25.0f;
    static constexpr int64_t kLookupPeriodMs = 2000;
    static constexpr int64_t kLookupTimeoutMs = 120000;
    static constexpr int64_t kOtherSensorsMs = 3000;  // Extra wait for gyro and mag after accel
    static constexpr int64_t kStreamTimeoutMs = 5000;
    static constexpr int64_t kDisablePeriodMs = 500;
    static constexpr int kDisableAttempts = 3;
    static constexpr int64_t kQuietMs = 500;  // Watch for late samples after the acknowledgement

    SscProbe(SendFn send, LogFn log) : send_(std::move(send)), log_(std::move(log)) {}

    bool done() const { return state_ == State::kDone; }
    bool passed() const { return passed_; }

    void Start(int64_t now) {
        state_ = State::kLookup;
        state_since_ = now;
        SendLookups(now);
    }

    void Tick(int64_t now) {
        switch (state_) {
            case State::kLookup:
                if (sensors_[0].suid.valid() && (AllFound() || now - accel_found_at_ >= kOtherSensorsMs)) {
                    OpenStream(now);
                } else if (now - state_since_ >= kLookupTimeoutMs) {
                    Log("FAIL: no accel SUID after %d s (%d SUID replies); is hexagonrpcd serving the registry?",
                        static_cast<int>(kLookupTimeoutMs / 1000), suid_replies_);
                    state_ = State::kDone;
                } else if (now - last_send_ >= kLookupPeriodMs) {
                    SendLookups(now);
                }
                break;
            case State::kStreaming:
                if (now - state_since_ >= kStreamTimeoutMs) {
                    Log("only %d of %d samples in %d ms", samples_, kSamples, static_cast<int>(kStreamTimeoutMs));
                    CloseStream(now);
                }
                break;
            case State::kClosing:
                if (disable_acked_) {
                    if (now - acked_at_ >= kQuietMs) Finish();
                } else if (now - last_send_ >= kDisablePeriodMs) {
                    if (disable_sent_ < kDisableAttempts) {
                        SendDisable(now);
                    } else {
                        Finish();
                    }
                }
                break;
            case State::kIdle:
            case State::kDone:
                break;
        }
    }

    // For SIGTERM or a lost service: one last disable, without waiting for the reply
    void Abort(int64_t now) {
        if (state_ == State::kStreaming || (state_ == State::kClosing && !disable_acked_)) SendDisable(now);
        if (state_ != State::kDone) Log("aborted");
        state_ = State::kDone;
    }

    void OnPacket(const uint8_t* data, size_t size, int64_t now) {
        QmiMessage m;
        if (!ParseQmi({data, size}, &m)) return;
        if (m.type == kQmiResponse && m.msg_id == kQmiMsgClientReq) {
            OnResponse(m, now);
            return;
        }
        if (m.type != kQmiIndication ||
            (m.msg_id != kQmiMsgClientIndSmall && m.msg_id != kQmiMsgClientIndLarge)) {
            return;
        }
        Suid suid;
        std::vector<SscEvent> events;
        if (!ParseSscIndication(m, &suid, &events)) {
            if (!bad_indication_logged_) Log("unreadable indication (%d bytes)", static_cast<int>(size));
            bad_indication_logged_ = true;
            return;
        }
        for (const SscEvent& ev : events) OnEvent(suid, ev, now);
    }

  private:
    enum class State { kIdle, kLookup, kStreaming, kClosing, kDone };
    struct Sensor {
        const char* type;
        Suid suid;
    };

    template <typename... Args>
    void Log(const char* fmt, Args... args) {
        char buf[256];
        if constexpr (sizeof...(args) == 0) {
            std::snprintf(buf, sizeof(buf), "%s", fmt);
        } else {
            std::snprintf(buf, sizeof(buf), fmt, args...);
        }
        log_(buf);
    }

    uint16_t Send(const std::vector<uint8_t>& pb, int64_t now) {
        const uint16_t txn = next_txn_++;
        if (next_txn_ == 0) next_txn_ = 1;
        last_send_ = now;
        if (!send_(BuildQmiPacket(txn, pb)) && !send_error_logged_) {
            Log("send failed");
            send_error_logged_ = true;
        }
        return txn;
    }

    bool AllFound() const {
        for (const Sensor& s : sensors_) {
            if (!s.suid.valid()) return false;
        }
        return true;
    }

    void SendLookups(int64_t now) {
        for (const Sensor& s : sensors_) {
            if (!s.suid.valid()) Send(BuildSuidLookupRequest(s.type), now);
        }
    }

    void OpenStream(int64_t now) {
        for (const Sensor& s : sensors_) {
            if (!s.suid.valid()) Log("%s: no SUID", s.type);
        }
        state_ = State::kStreaming;
        state_since_ = now;
        Send(BuildEnableStreamRequest(sensors_[0].suid, kRateHz), now);
    }

    void CloseStream(int64_t now) {
        state_ = State::kClosing;
        SendDisable(now);
    }

    void SendDisable(int64_t now) {
        ++disable_sent_;
        disable_txns_.push_back(Send(BuildDisableStreamRequest(sensors_[0].suid), now));
    }

    void Finish() {
        if (samples_ > 0) {
            const float n = static_cast<float>(samples_);
            const Vec3 mean{sum_.x / n, sum_.y / n, sum_.z / n};
            Log("accel mean of %d: x=%+.3f y=%+.3f z=%+.3f |a|=%.3f -> rotation %d",
                samples_, static_cast<double>(mean.x), static_cast<double>(mean.y), static_cast<double>(mean.z),
                std::sqrt(static_cast<double>(mean.x * mean.x + mean.y * mean.y + mean.z * mean.z)),
                ClassifyRotationFromAccel(mean));
        }
        passed_ = samples_ == kSamples && disable_acked_ && late_samples_ == 0;
        Log("%s: %d samples, disable %s after %d request(s), %d late sample(s)", passed_ ? "PASS" : "FAIL",
            samples_, disable_acked_ ? "acknowledged" : "NOT acknowledged", disable_sent_, late_samples_);
        state_ = State::kDone;
    }

    void OnResponse(const QmiMessage& m, int64_t now) {
        Span tlv;
        if (!m.Tlv(0x02, &tlv) || tlv.size < 4) return;
        const unsigned result = static_cast<unsigned>(ReadLe(tlv.data, 2));
        const unsigned error = static_cast<unsigned>(ReadLe(tlv.data + 2, 2));
        if (result != 0) {
            if (!qmi_error_logged_) Log("request rejected: QMI result %u error %u", result, error);
            qmi_error_logged_ = true;
            return;
        }
        if (state_ != State::kClosing || disable_acked_) return;
        for (const uint16_t txn : disable_txns_) {
            if (txn == m.txn) {
                disable_acked_ = true;
                acked_at_ = now;
            }
        }
    }

    void OnEvent(const Suid& suid, const SscEvent& ev, int64_t now) {
        if (suid == Suid{kSuidLookup, kSuidLookup}) {
            if (ev.msg_id == kMsgResponseSuid) OnSuidResponse(ev, now);
            return;
        }
        if (!(suid == sensors_[0].suid) || ev.msg_id != kMsgReportMeasurement) return;
        Vec3 v;
        if (!ParseVec3(ev.payload, &v)) return;
        if (state_ == State::kClosing && disable_acked_) {
            ++late_samples_;
        } else if (state_ == State::kStreaming) {
            ++samples_;
            sum_ = {sum_.x + v.x, sum_.y + v.y, sum_.z + v.z};
            Log("accel raw %d/%d: x=%+.3f y=%+.3f z=%+.3f", samples_, kSamples, static_cast<double>(v.x),
                static_cast<double>(v.y), static_cast<double>(v.z));
            if (samples_ == kSamples) CloseStream(now);
        }
    }

    void OnSuidResponse(const SscEvent& ev, int64_t now) {
        std::string type;
        std::vector<Suid> suids;
        if (!ParseSuidResponse(ev.payload, &type, &suids)) return;
        ++suid_replies_;
        if (suids.empty()) return;
        for (Sensor& s : sensors_) {
            if (type != s.type || s.suid.valid()) continue;
            s.suid = suids[0];
            Log("%s: SUID %016llx%016llx (%d found)", s.type, static_cast<unsigned long long>(s.suid.high),
                static_cast<unsigned long long>(s.suid.low), static_cast<int>(suids.size()));
            if (&s == &sensors_[0]) accel_found_at_ = now;
        }
    }

    SendFn send_;
    LogFn log_;
    State state_{State::kIdle};
    Sensor sensors_[3]{{"accel", {}}, {"gyro", {}}, {"mag", {}}};
    int64_t state_since_{0};
    int64_t last_send_{0};
    int64_t accel_found_at_{0};
    int64_t acked_at_{0};
    uint16_t next_txn_{1};
    std::vector<uint16_t> disable_txns_;
    int disable_sent_{0};
    int suid_replies_{0};
    int samples_{0};
    int late_samples_{0};
    Vec3 sum_;
    bool disable_acked_{false};
    bool passed_{false};
    bool send_error_logged_{false};
    bool qmi_error_logged_{false};
    bool bad_indication_logged_{false};
};

}  // namespace w737::sensors
