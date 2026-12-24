// SPDX-License-Identifier: Apache-2.0
// The kernel Bluetooth interface used by the HAL, separated so that tests can simulate it.

#pragma once

#include <chrono>
#include <cstdint>
#include <memory>
#include <vector>

namespace w737 {

using Clock = std::chrono::steady_clock;
constexpr Clock::time_point kNoDeadline = Clock::time_point::max();

// A bound HCI socket. The destructor closes it; for the user channel that also powers hci0 down.
class HciSocket {
public:
    enum class Result { kOk, kTruncated, kTimeout, kInterrupted, kError };

    virtual ~HciSocket() = default;
    // Sends one whole frame. Waits for buffer space, but not beyond the deadline.
    virtual Result send(const std::vector<uint8_t>& frame, Clock::time_point deadline) = 0;
    // Receives one whole frame.
    virtual Result receive(std::vector<uint8_t>* frame, Clock::time_point deadline) = 0;
    // Makes current and future send/receive calls return kInterrupted. Callable from any thread.
    virtual void interrupt() = 0;
};

class HciKernel {
public:
    virtual ~HciKernel() = default;
    // Both return null and set *error to an errno value on failure.
    virtual std::unique_ptr<HciSocket> open_control(int* error) = 0;
    // Takes exclusive control of the device. Blocks while the kernel loads the firmware.
    virtual std::unique_ptr<HciSocket> open_user_channel(uint16_t device, int* error) = 0;
    // Powers the device down (HCIDEVDOWN). Returns 0 or an errno value.
    virtual int device_down(uint16_t device) = 0;
};

}  // namespace w737
