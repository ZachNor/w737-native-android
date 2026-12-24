// SPDX-License-Identifier: Apache-2.0
// Bluetooth device address of this tablet: parsing, checks, fallback generation and storage policy.
// Never log an address: only where it came from.

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>

namespace w737 {

// Least significant byte first, like the kernel's bdaddr_t. Text form is most significant byte first.
using BdAddr = std::array<uint8_t, 6>;

inline bool is_valid_bdaddr(const BdAddr& a) {
    bool all_zero = true, all_ones = true;
    for (uint8_t b : a) {
        all_zero = all_zero && b == 0x00;
        all_ones = all_ones && b == 0xFF;
    }
    if (all_zero || all_ones) return false;
    // Address every WCN3990 has before it is given its own one (checked before the multicast bit,
    // which it also has set).
    if (a[5] == 0x39 && a[4] == 0x90 && a[3] == 0x21) return false;
    if (a[5] & 0x01) return false;  // multicast
    // Lower 24 bits 9E8B00-9E8B3F are the reserved inquiry access codes.
    if (a[2] == 0x9E && a[1] == 0x8B && a[0] < 0x40) return false;
    return true;
}

// Accepts exactly "XX:XX:XX:XX:XX:XX", with optional whitespace around it.
inline std::optional<BdAddr> parse_bdaddr(const std::string& text) {
    const char* space = " \t\r\n";
    const size_t begin = text.find_first_not_of(space);
    if (begin == std::string::npos) return std::nullopt;
    const std::string s = text.substr(begin, text.find_last_not_of(space) - begin + 1);
    if (s.size() != 17) return std::nullopt;
    auto digit = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    BdAddr out{};
    for (size_t i = 0; i < 6; ++i) {
        const int hi = digit(s[i * 3]), lo = digit(s[i * 3 + 1]);
        if (hi < 0 || lo < 0 || (i < 5 && s[i * 3 + 2] != ':')) return std::nullopt;
        out[5 - i] = static_cast<uint8_t>(hi << 4 | lo);
    }
    return out;
}

inline std::string format_bdaddr(const BdAddr& a) {
    static const char* hex = "0123456789ABCDEF";
    std::string out;
    for (size_t i = 6; i-- > 0;) {
        out += hex[a[i] >> 4];
        out += hex[a[i] & 0x0F];
        if (i) out += ':';
    }
    return out;
}

using RandomFn = std::function<void(uint8_t* data, size_t size)>;

// Random unicast, locally administered address.
inline BdAddr generate_bdaddr(const RandomFn& random) {
    BdAddr a{};
    do {
        random(a.data(), a.size());
        a[5] = static_cast<uint8_t>((a[5] & 0xFE) | 0x02);
    } while (!is_valid_bdaddr(a));
    return a;
}

class BdAddrStore {
public:
    enum class Read { kOk, kMissing, kError };
    virtual ~BdAddrStore() = default;
    virtual Read read(std::string* text) = 0;
    virtual bool write(const std::string& text) = 0;  // atomic and durable
};

struct ChosenBdAddr {
    BdAddr address{};
    const char* source = "";  // for the log
};

// The stored address wins. A missing or unusable one is replaced by a generated address. A file that
// exists but cannot be read may hold the real address, so it is left alone.
inline ChosenBdAddr choose_bdaddr(BdAddrStore& store, const RandomFn& random) {
    std::string text;
    const BdAddrStore::Read result = store.read(&text);
    if (result == BdAddrStore::Read::kOk) {
        const auto parsed = parse_bdaddr(text);
        if (parsed && is_valid_bdaddr(*parsed)) return {*parsed, "stored file"};
    }
    const BdAddr generated = generate_bdaddr(random);
    if (result == BdAddrStore::Read::kError) {
        return {generated, "generated for this run only: the stored file cannot be read"};
    }
    if (!store.write(format_bdaddr(generated) + "\n")) {
        return {generated, "generated for this run only: it cannot be stored"};
    }
    return {generated, result == BdAddrStore::Read::kMissing
                               ? "generated and stored: there was no file"
                               : "generated and stored: the file held no usable address"};
}

}  // namespace w737
