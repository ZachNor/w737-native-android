// SPDX-License-Identifier: Apache-2.0
// HCI packet framing on a kernel HCI socket: one H4 type byte, then exactly one packet.

#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace w737 {

enum class PacketType : uint8_t {
    kCommand = 0x01,
    kAcl = 0x02,
    kSco = 0x03,
    kEvent = 0x04,
    kIso = 0x05,
};

// The kernel refuses larger writes on HCI_CHANNEL_USER (HCI_MAX_FRAME_SIZE, type byte included) and
// does not let this channel change the limit.
constexpr size_t kMaxSendFrame = 1028;
constexpr uint16_t kMaxAclData = kMaxSendFrame - 1 - 4;

// Checks that the length in the packet header matches the packet. `data` excludes the type byte.
inline bool is_well_formed(PacketType type, const uint8_t* data, size_t size) {
    switch (type) {
    case PacketType::kCommand:
    case PacketType::kSco:
        return size >= 3 && size == 3u + data[2];
    case PacketType::kEvent:
        return size >= 2 && size == 2u + data[1];
    case PacketType::kAcl:
        return size >= 4 && size == 4u + (data[2] | data[3] << 8);
    case PacketType::kIso:
        return size >= 4 && size == 4u + ((data[2] | data[3] << 8) & 0x3FFF);
    }
    return false;
}

// Builds the frame to send. Returns an empty vector if the packet must not be sent.
inline std::vector<uint8_t> make_frame(PacketType type, const std::vector<uint8_t>& packet) {
    if (type == PacketType::kEvent || packet.size() + 1 > kMaxSendFrame ||
        !is_well_formed(type, packet.data(), packet.size())) {
        return {};
    }
    std::vector<uint8_t> frame;
    frame.reserve(packet.size() + 1);
    frame.push_back(static_cast<uint8_t>(type));
    frame.insert(frame.end(), packet.begin(), packet.end());
    return frame;
}

// Splits a received frame. Returns false for unknown types, commands and damaged packets.
inline bool split_frame(const std::vector<uint8_t>& frame, PacketType* type,
                        std::vector<uint8_t>* packet) {
    if (frame.empty()) return false;
    *type = static_cast<PacketType>(frame[0]);
    if (*type == PacketType::kCommand ||
        !is_well_formed(*type, frame.data() + 1, frame.size() - 1)) {
        return false;
    }
    packet->assign(frame.begin() + 1, frame.end());
    return true;
}

// Lowers the ACL data length the controller reports to what can be sent through the kernel.
// Otherwise the stack builds full 1024-byte packets and every one of them is refused.
inline void clamp_acl_length(std::vector<uint8_t>* event) {
    std::vector<uint8_t>& e = *event;
    // Command Complete: code, length, packet count, opcode (2), status, ACL data length (2), ...
    if (e.size() < 8 || e[0] != 0x0E || e[5] != 0) return;
    const int opcode = e[3] | e[4] << 8;
    // Read Buffer Size, LE Read Buffer Size v1 and v2
    if (opcode != 0x1005 && opcode != 0x2002 && opcode != 0x2060) return;
    if ((e[6] | e[7] << 8) > kMaxAclData) {
        e[6] = kMaxAclData & 0xFF;
        e[7] = kMaxAclData >> 8;
    }
}

}  // namespace w737
