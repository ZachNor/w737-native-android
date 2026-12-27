// SPDX-License-Identifier: Apache-2.0
// The messages of the location service of the modem (QMI service 16) and what the NMEA sentences say about the satellites.
// Numbers from libqmi (data/qmi-service-loc.json). Pure, runs in w737_gps_test.cpp on the build host.
#pragma once

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

namespace w737 {

using Bytes = std::vector<uint8_t>;

// type (0 request, 2 response, 4 indication), transaction, message, length, then TLVs: id, length, value
class QmiMessage {
public:
    QmiMessage(uint16_t transaction, uint16_t message) : data_{0} {
        put(transaction);
        put(message);
        put(uint16_t{0});
    }
    template <typename T>
    QmiMessage& tlv(uint8_t id, T value) {
        data_.push_back(id);
        put(static_cast<uint16_t>(sizeof(T)));
        put(value);
        const auto length = static_cast<uint16_t>(data_.size() - 7);
        std::memcpy(data_.data() + 5, &length, 2);
        return *this;
    }
    const Bytes& bytes() const { return data_; }

private:
    template <typename T>
    void put(T value) {
        const auto* p = reinterpret_cast<const uint8_t*>(&value);
        data_.insert(data_.end(), p, p + sizeof(T));
    }
    Bytes data_;
};

struct QmiReply {
    uint8_t type{0};
    uint16_t message{0};
    std::map<uint8_t, Bytes> tlvs;

    bool parse(const uint8_t* p, size_t n) {
        if (n < 7) return false;
        type = p[0];
        std::memcpy(&message, p + 3, 2);
        tlvs.clear();
        size_t at = 7;
        while (at + 3 <= n) {
            const size_t length = p[at + 1] | static_cast<size_t>(p[at + 2]) << 8;
            if (at + 3 + length > n) return false;
            tlvs[p[at]] = Bytes(p + at + 3, p + at + 3 + length);
            at += 3 + length;
        }
        return at == n;
    }
    template <typename T>
    bool get(uint8_t id, T* value) const {
        const auto it = tlvs.find(id);
        if (it == tlvs.end() || it->second.size() < sizeof(T)) return false;
        std::memcpy(value, it->second.data(), sizeof(T));
        return true;
    }
};

// Satellites and fix from GSV and GGA sentences
class NmeaSummary {
public:
    void line(const std::string& text) {
        std::vector<std::string> f(1);
        for (const char c : text) {
            if (c == '*' || c == '\r' || c == '\n') break;
            if (c == ',') {
                f.emplace_back();
            } else {
                f.back().push_back(c);
            }
        }
        if (f[0].size() != 6 || f[0][0] != '$') return;
        const std::string kind = f[0].substr(3);
        if (kind == "GSV" && f.size() >= 4) {
            auto& seen = systems_[f[0].substr(1, 2)];
            if (f[2] == "1") seen.clear();
            for (size_t i = 4; i + 3 < f.size(); i += 4) {
                if (!f[i].empty()) seen[f[i]] = std::atoi(f[i + 3].c_str());
            }
        } else if (kind == "GGA" && f.size() >= 9) {
            fix_ = std::atoi(f[6].c_str()) > 0;
            used_ = std::atoi(f[7].c_str());
        }
    }
    int seen() const { return count(0); }
    int heard() const { return count(1); }  // with a signal
    int best() const {
        int best = 0;
        for (const auto& s : systems_) {
            for (const auto& v : s.second) best = v.second > best ? v.second : best;
        }
        return best;
    }
    int used() const { return used_; }
    bool fix() const { return fix_; }

private:
    int count(int least) const {
        int n = 0;
        for (const auto& s : systems_) {
            for (const auto& v : s.second) n += v.second >= least;
        }
        return n;
    }
    std::map<std::string, std::map<std::string, int>> systems_;  // GP, GL, ...: satellite -> dB-Hz
    int used_{0};
    bool fix_{false};
};

}  // namespace w737
