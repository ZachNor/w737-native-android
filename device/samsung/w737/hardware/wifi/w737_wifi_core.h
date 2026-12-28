// SPDX-License-Identifier: Apache-2.0
// State behind the IWifi HAL: one chip with one interface that is either a station or an access point.
// The framework needs this HAL to learn that switching to the hotspot destroys the station interface;
// without it the old station stays registered and takes wlan0 away later. wpa_supplicant, hostapd and
// wificond do the real work on wlan0. No Android headers, no locks: the caller serializes all calls.
#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>

namespace w737::wifi {

using MacAddress = std::array<uint8_t, 6>;

// The values of android.hardware.wifi.WifiStatusCode
enum class Status : int32_t {
    kOk = 0,
    kChipInvalid = 1,
    kIfaceInvalid = 2,
    kNotSupported = 4,
    kNotAvailable = 5,
    kNotStarted = 6,
    kInvalidArgs = 7,
    kUnknown = 9,
};

enum class IfaceKind { kStation, kAccessPoint };

class NetworkLink {
  public:
    virtual ~NetworkLink() = default;
    virtual bool Exists(const std::string& name) = 0;
    virtual std::optional<MacAddress> GetMac(const std::string& name) = 0;
    // Takes the interface down for the change if it is up, and up again
    virtual bool SetMac(const std::string& name, const MacAddress& mac) = 0;
};

// Chip and interface objects of the framework outlive the state they stand for, so every call names the
// chip start or the interface it belongs to.
class WifiCore {
  public:
    static constexpr int32_t kChipId = 0;
    static constexpr int32_t kModeId = 1;

    WifiCore(NetworkLink& link, std::string iface_name) : link_(link), name_(std::move(iface_name)) {}

    const std::string& name() const { return name_; }
    // The address of this tablet. The firmware does not know it, so ath10k makes up another one at every boot.
    void UseFactoryMac(const MacAddress& mac) { factory_mac_ = mac; }
    // Six pairs of hex digits with colons, nothing else; no multicast and no zero address
    static std::optional<MacAddress> ParseMac(const std::string& text) {
        const std::string t = text.substr(0, text.find_last_not_of(" \r\n") + 1);
        if (t.size() != 17) return std::nullopt;
        MacAddress mac{};
        for (size_t i = 0; i < t.size(); ++i) {
            const char c = t[i];
            if (i % 3 == 2) {
                if (c != ':') return std::nullopt;
                continue;
            }
            int digit;
            if (c >= '0' && c <= '9') {
                digit = c - '0';
            } else if (c >= 'a' && c <= 'f') {
                digit = c - 'a' + 10;
            } else if (c >= 'A' && c <= 'F') {
                digit = c - 'A' + 10;
            } else {
                return std::nullopt;
            }
            mac[i / 3] = static_cast<uint8_t>(mac[i / 3] * 16 + digit);
        }
        if ((mac[0] & 1) != 0 || mac == MacAddress{}) return std::nullopt;
        return mac;
    }

    bool started() const { return started_; }
    uint64_t chip() const { return chip_; }

    // True if this call changed the state
    bool Start() {
        if (started_) return false;
        started_ = true;
        ++chip_;
        return true;
    }

    bool Stop() {
        if (!started_) return false;
        started_ = false;
        configured_ = false;
        iface_.reset();
        return true;
    }

    Status CheckChip(uint64_t chip) const { return started_ && chip == chip_ ? Status::kOk : Status::kChipInvalid; }

    Status Configure(uint64_t chip, int32_t mode) {
        if (const Status s = CheckChip(chip); s != Status::kOk) return s;
        if (mode != kModeId) return Status::kInvalidArgs;
        configured_ = true;
        iface_.reset();
        return Status::kOk;
    }

    Status GetMode(uint64_t chip, int32_t* mode) const {
        if (const Status s = CheckChip(chip); s != Status::kOk) return s;
        if (!configured_) return Status::kNotAvailable;
        *mode = kModeId;
        return Status::kOk;
    }

    Status Create(uint64_t chip, IfaceKind kind, uint64_t* id) {
        if (const Status s = CheckChip(chip); s != Status::kOk) return s;
        if (!configured_ || iface_ || !link_.Exists(name_)) return Status::kNotAvailable;
        // The hotspot leaves its random address on the interface
        if (kind == IfaceKind::kStation) RestoreMac();
        // Wi-Fi also works with the address of the driver, so a failure is no reason to do without it
        if (factory_mac_ && link_.GetMac(name_) != factory_mac_) link_.SetMac(name_, *factory_mac_);
        iface_ = Iface{++last_iface_, kind};
        *id = iface_->id;
        return Status::kOk;
    }

    Status Remove(uint64_t chip, IfaceKind kind, const std::string& name) {
        uint64_t id;
        if (const Status s = Find(chip, kind, name, &id); s != Status::kOk) return s;
        iface_.reset();
        return Status::kOk;
    }

    Status Find(uint64_t chip, IfaceKind kind, const std::string& name, uint64_t* id) const {
        if (const Status s = CheckChip(chip); s != Status::kOk) return s;
        if (!iface_ || iface_->kind != kind || name != name_) return Status::kInvalidArgs;
        *id = iface_->id;
        return Status::kOk;
    }

    bool Has(IfaceKind kind) const { return iface_ && iface_->kind == kind; }

    Status CheckIface(uint64_t id) const { return iface_ && iface_->id == id ? Status::kOk : Status::kIfaceInvalid; }

    Status SetApMac(uint64_t id, const MacAddress& mac) {
        if (const Status s = CheckIface(id); s != Status::kOk) return s;
        if ((mac[0] & 1) != 0 || mac == MacAddress{}) return Status::kInvalidArgs;
        const auto current = link_.GetMac(name_);
        if (!current) return Status::kUnknown;
        if (*current == mac) return Status::kOk;
        if (!own_mac_) own_mac_ = current;
        return link_.SetMac(name_, mac) ? Status::kOk : Status::kUnknown;
    }

    Status ResetApMac(uint64_t id) {
        if (const Status s = CheckIface(id); s != Status::kOk) return s;
        return RestoreMac() ? Status::kOk : Status::kUnknown;
    }

    // The address the driver gave the interface
    Status GetOwnMac(uint64_t id, MacAddress* mac) const {
        if (const Status s = CheckIface(id); s != Status::kOk) return s;
        const auto found = own_mac_ ? own_mac_ : link_.GetMac(name_);
        if (!found) return Status::kUnknown;
        *mac = *found;
        return Status::kOk;
    }

  private:
    struct Iface {
        uint64_t id;
        IfaceKind kind;
    };

    bool RestoreMac() {
        if (!own_mac_) return true;
        if (link_.GetMac(name_) != own_mac_ && !link_.SetMac(name_, *own_mac_)) return false;
        own_mac_.reset();
        return true;
    }

    NetworkLink& link_;
    const std::string name_;
    bool started_{false};
    bool configured_{false};
    uint64_t chip_{0};
    uint64_t last_iface_{0};
    std::optional<Iface> iface_;
    std::optional<MacAddress> factory_mac_;
    std::optional<MacAddress> own_mac_;  // Set while the interface has another address
};

}  // namespace w737::wifi
