// SPDX-License-Identifier: Apache-2.0
// Gives hci0 its address through the kernel management interface, then takes the user channel.
//
// The WCN3990 starts with a default address, so the kernel keeps hci0 "unconfigured" until
// MGMT_OP_SET_PUBLIC_ADDRESS. That lasts until reboot: a restarted HAL finds hci0 configured.

#pragma once

#include "w737_bdaddr.h"
#include "w737_hci_kernel.h"

#include <algorithm>
#include <cerrno>
#include <functional>
#include <mutex>
#include <string>

namespace w737 {

using LogFn = std::function<void(bool error, const std::string& message)>;

constexpr uint16_t kHciDevice = 0;

// Lets another thread abort the socket call its owner is waiting in.
class Canceller {
public:
    void cancel() {
        std::lock_guard<std::mutex> lock(mu_);
        cancelled_ = true;
        if (socket_) socket_->interrupt();
    }
    bool cancelled() const {
        std::lock_guard<std::mutex> lock(mu_);
        return cancelled_;
    }
    // Keeps the socket interruptible for as long as this object lives.
    class Watch {
    public:
        Watch(Canceller& owner, HciSocket& socket) : owner_(owner) {
            std::lock_guard<std::mutex> lock(owner_.mu_);
            owner_.socket_ = &socket;
            if (owner_.cancelled_) socket.interrupt();
        }
        ~Watch() {
            std::lock_guard<std::mutex> lock(owner_.mu_);
            owner_.socket_ = nullptr;
        }
        Watch(const Watch&) = delete;
        Watch& operator=(const Watch&) = delete;

    private:
        Canceller& owner_;
    };

private:
    mutable std::mutex mu_;
    HciSocket* socket_ = nullptr;
    bool cancelled_ = false;
};

// Management commands on a HCI_CHANNEL_CONTROL socket.
class Mgmt {
public:
    enum Opcode : uint16_t {
        kReadIndexList = 0x0003,
        kReadInfo = 0x0004,
        kReadUnconfIndexList = 0x0036,
        kSetPublicAddress = 0x0039,
    };
    enum Status : int {
        kNoReply = -1,  // timeout, cancelled or socket error
        kSuccess = 0x00,
        kInvalidIndex = 0x11,
    };
    static constexpr uint16_t kNoIndex = 0xFFFF;

    explicit Mgmt(HciSocket& socket) : socket_(socket) {}

    static std::vector<uint8_t> encode(uint16_t opcode, uint16_t index,
                                       const std::vector<uint8_t>& params) {
        std::vector<uint8_t> out;
        for (uint16_t v : {opcode, index, static_cast<uint16_t>(params.size())}) {
            out.push_back(static_cast<uint8_t>(v & 0xFF));
            out.push_back(static_cast<uint8_t>(v >> 8));
        }
        out.insert(out.end(), params.begin(), params.end());
        return out;
    }

    int command(uint16_t opcode, uint16_t index, const std::vector<uint8_t>& params,
                std::vector<uint8_t>* reply, Clock::time_point deadline) {
        if (socket_.send(encode(opcode, index, params), deadline) != HciSocket::Result::kOk) {
            return kNoReply;
        }
        std::vector<uint8_t> event;
        while (next_event(&event, deadline)) {
            // Command Complete (1) or Command Status (2): opcode (2), status, data
            const uint16_t code = le16(event, 0);
            if ((code != 0x0001 && code != 0x0002) || event.size() < 9 ||
                le16(event, 2) != index || le16(event, 6) != opcode) {
                continue;
            }
            if (reply) reply->assign(event.begin() + 9, event.end());
            return event[8];
        }
        return kNoReply;
    }

    // Tells whether the list (configured or unconfigured controllers) contains the device.
    // Controllers that are being set up or are in use by a user channel are in neither list.
    bool lists(uint16_t opcode, uint16_t device, Clock::time_point deadline) {
        std::vector<uint8_t> reply;
        if (command(opcode, kNoIndex, {}, &reply, deadline) != kSuccess || reply.size() < 2) {
            return false;
        }
        const size_t count = std::min<size_t>(le16(reply, 0), (reply.size() - 2) / 2);
        for (size_t i = 0; i < count; ++i) {
            if (le16(reply, 2 + i * 2) == device) return true;
        }
        return false;
    }

    // wait_for_change() returns at once if a controller appeared since the last forget_changes().
    void forget_changes() { changed_ = false; }
    bool wait_for_change(Clock::time_point deadline) {
        std::vector<uint8_t> event;
        while (!changed_) {
            if (!next_event(&event, deadline)) return false;
        }
        return true;
    }

private:
    static uint16_t le16(const std::vector<uint8_t>& v, size_t at) {
        return static_cast<uint16_t>(v[at] | v[at + 1] << 8);
    }

    // Header: event code, index, length of the rest.
    bool next_event(std::vector<uint8_t>* event, Clock::time_point deadline) {
        for (;;) {
            const HciSocket::Result result = socket_.receive(event, deadline);
            if (result == HciSocket::Result::kTruncated) continue;
            if (result != HciSocket::Result::kOk) return false;
            if (event->size() < 6 || event->size() != 6u + le16(*event, 4)) continue;
            const uint16_t code = le16(*event, 0);
            // Index Added, Unconfigured Index Added
            if (code == 0x0004 || code == 0x001D) changed_ = true;
            return true;
        }
    }

    HciSocket& socket_;
    bool changed_ = false;
};

enum class SetupResult { kOk, kCancelled, kTimeout, kNoInterface, kFailed };

inline const char* to_string(SetupResult r) {
    switch (r) {
    case SetupResult::kOk: return "ok";
    case SetupResult::kCancelled: return "cancelled";
    case SetupResult::kTimeout: return "timeout";
    case SetupResult::kNoInterface: return "no Bluetooth interface";
    case SetupResult::kFailed: return "failed";
    }
    return "?";
}

class HciSetup {
public:
    HciSetup(HciKernel& kernel, Canceller& canceller, LogFn log, const BdAddr& address,
             Clock::time_point deadline)
        : kernel_(kernel), canceller_(canceller), log_(std::move(log)), address_(address),
          deadline_(deadline) {}

    // Leaves hci0 configured and down. With `channel`, also opens the user channel on it.
    SetupResult run(std::unique_ptr<HciSocket>* channel) {
        if (canceller_.cancelled()) return SetupResult::kCancelled;
        int error = 0;
        const std::unique_ptr<HciSocket> control = kernel_.open_control(&error);
        if (!control) {
            log_(true, "cannot open the management channel, errno " + std::to_string(error));
            return SetupResult::kNoInterface;
        }
        Canceller::Watch watch(canceller_, *control);
        Mgmt mgmt(*control);
        for (;;) {
            mgmt.forget_changes();
            Step step = configure(mgmt);
            if (step == Step::kDone && channel) step = open_channel(channel);
            if (step == Step::kDone) return SetupResult::kOk;
            if (step == Step::kFailed) return SetupResult::kFailed;
            // hci0 is missing, still being set up or in use: wait until the kernel announces it.
            if (step == Step::kWait && mgmt.wait_for_change(deadline_)) continue;
            if (canceller_.cancelled()) return SetupResult::kCancelled;
            if (Clock::now() >= deadline_) return SetupResult::kTimeout;
            if (step == Step::kWait) {
                log_(true, "the management channel failed");
                return SetupResult::kFailed;
            }
        }
    }

private:
    enum class Step { kDone, kAgain, kWait, kFailed };

    Step configure(Mgmt& mgmt) {
        const bool configured = mgmt.lists(Mgmt::kReadIndexList, kHciDevice, deadline_);
        if (!configured && !mgmt.lists(Mgmt::kReadUnconfIndexList, kHciDevice, deadline_)) {
            return Step::kWait;
        }
        // Needed before the user channel, and also before a new address: if hci0 is still up after
        // its setup, the kernel (6.12) never finishes the address change.
        const int error = kernel_.device_down(kHciDevice);
        if (error == EBUSY || error == ENODEV) return Step::kWait;
        if (error) {
            log_(true, "cannot power hci0 down, errno " + std::to_string(error));
            return Step::kFailed;
        }
        if (configured) {
            std::vector<uint8_t> info;
            const int status = mgmt.command(Mgmt::kReadInfo, kHciDevice, {}, &info, deadline_);
            if (status == Mgmt::kInvalidIndex || status == Mgmt::kNoReply) return Step::kWait;
            if (status == Mgmt::kSuccess && info.size() >= address_.size() &&
                std::equal(address_.begin(), address_.end(), info.begin())) {
                return Step::kDone;
            }
            if (address_sent_) {
                log_(true, "hci0 is configured but does not report the address it was given");
                return Step::kDone;
            }
        } else if (address_sent_) {
            log_(true, "hci0 is still unconfigured after it was given an address");
            return Step::kFailed;
        }
        const int status = mgmt.command(Mgmt::kSetPublicAddress, kHciDevice,
                                        {address_.begin(), address_.end()}, nullptr, deadline_);
        if (status == Mgmt::kInvalidIndex || status == Mgmt::kNoReply) return Step::kWait;
        if (status != Mgmt::kSuccess) {
            log_(true, "setting the address failed, status " + std::to_string(status));
            return Step::kFailed;
        }
        // The kernel now loads the firmware again; hci0 is in neither list until that is done.
        address_sent_ = true;
        return Step::kAgain;
    }

    Step open_channel(std::unique_ptr<HciSocket>* channel) {
        int error = 0;
        *channel = kernel_.open_user_channel(kHciDevice, &error);
        if (*channel) return Step::kDone;
        if (error == EBUSY || error == ENODEV) return Step::kWait;
        log_(true, "cannot open the user channel, errno " + std::to_string(error));
        return Step::kFailed;
    }

    HciKernel& kernel_;
    Canceller& canceller_;
    const LogFn log_;
    const BdAddr address_;
    const Clock::time_point deadline_;
    bool address_sent_ = false;
};

}  // namespace w737
