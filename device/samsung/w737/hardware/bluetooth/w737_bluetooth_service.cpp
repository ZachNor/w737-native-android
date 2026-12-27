// SPDX-License-Identifier: Apache-2.0
// android.hardware.bluetooth.IBluetoothHci V1 for the WCN3990 behind the kernel's hci0.

#include "w737_hci_linux.h"
#include "w737_hci_session.h"

#include "../common/w737_sco_socket.h"

#include <aidl/android/hardware/bluetooth/BnBluetoothHci.h>
#include <aidl/android/hardware/bluetooth/IBluetoothHciCallbacks.h>
#include <aidl/android/hardware/bluetooth/Status.h>
#include <android/binder_manager.h>
#include <android/binder_process.h>
#include <android/binder_stability.h>
#include <android/log.h>
#include <sys/system_properties.h>

#include <cstdlib>

using aidl::android::hardware::bluetooth::BnBluetoothHci;
using aidl::android::hardware::bluetooth::IBluetoothHciCallbacks;
using aidl::android::hardware::bluetooth::Status;

namespace {

constexpr char kAddressDirectory[] = "/mnt/vendor/persist/bluetooth";
constexpr uid_t kAudioServer = 1041;

// Calls through a headset, see w737_sco.h. Off by default; read once, so a change needs a restart.
w737::ScoTap* start_sco() {
    char value[PROP_VALUE_MAX] = {};
    if (__system_property_get("persist.vendor.w737.bt_call", value) <= 0 || value[0] != '1') return nullptr;
    auto& tap = *new w737::ScoTap;
    auto& server = *new w737::ScoServer(tap, kAudioServer);
    if (!server.start()) return nullptr;
    tap.connect([&server](int rate) { server.rate(rate); },
                [&server](const int16_t* samples, size_t count) { server.sound(samples, count); },
                [](const std::string& text) { __android_log_write(ANDROID_LOG_INFO, "w737_sco", text.c_str()); });
    if (__system_property_get("persist.vendor.w737.bt_call_keep", value) > 0 && value[0] == '1') {
        tap.keep([](const std::vector<int16_t>& heard, const std::vector<int16_t>& sent) {
            w737::sco_save("/data/vendor/w737-sco/1-chip.pcm", heard);
            w737::sco_save("/data/vendor/w737-sco/3-to-chip.pcm", sent);
        });
    }
    return &tap;
}

void log_message(bool error, const std::string& message) {
    __android_log_write(error ? ANDROID_LOG_ERROR : ANDROID_LOG_INFO, "w737_bluetooth",
                        message.c_str());
}

class BinderClient : public w737::HciClient {
public:
    explicit BinderClient(std::shared_ptr<IBluetoothHciCallbacks> callbacks)
        : callbacks_(std::move(callbacks)), binder_(callbacks_->asBinder()),
          recipient_(AIBinder_DeathRecipient_new(&on_died)) {
        AIBinder_DeathRecipient_setOnUnlinked(recipient_.get(), &on_unlinked);
    }

    void initialization_complete(w737::InitStatus status) override {
        callbacks_->initializationComplete(to_aidl(status));
    }

    void packet_received(w737::PacketType type, const std::vector<uint8_t>& packet) override {
        switch (type) {
        case w737::PacketType::kEvent: callbacks_->hciEventReceived(packet); break;
        case w737::PacketType::kAcl: callbacks_->aclDataReceived(packet); break;
        case w737::PacketType::kSco: callbacks_->scoDataReceived(packet); break;
        case w737::PacketType::kIso: callbacks_->isoDataReceived(packet); break;
        case w737::PacketType::kCommand: break;  // never received
        }
    }

    bool is_alive() override { return AIBinder_ping(binder_.get()) == STATUS_OK; }

    bool link_death(std::function<void()> on_death) override {
        std::lock_guard<std::mutex> lock(mu_);
        // Freed by on_unlinked, which libbinder also calls if linking fails.
        cookie_ = new std::function<void()>(std::move(on_death));
        if (AIBinder_linkToDeath(binder_.get(), recipient_.get(), cookie_) == STATUS_OK) return true;
        cookie_ = nullptr;
        return false;
    }

    void unlink_death() override {
        std::lock_guard<std::mutex> lock(mu_);
        if (cookie_) AIBinder_unlinkToDeath(binder_.get(), recipient_.get(), cookie_);
        cookie_ = nullptr;
    }

private:
    static void on_died(void* cookie) {
        const auto on_death = *static_cast<std::function<void()>*>(cookie);
        on_death();
    }
    static void on_unlinked(void* cookie) { delete static_cast<std::function<void()>*>(cookie); }

    static Status to_aidl(w737::InitStatus status) {
        switch (status) {
        case w737::InitStatus::kSuccess: return Status::SUCCESS;
        case w737::InitStatus::kAlreadyInitialized: return Status::ALREADY_INITIALIZED;
        case w737::InitStatus::kNoInterface: return Status::UNABLE_TO_OPEN_INTERFACE;
        case w737::InitStatus::kHardwareError: return Status::HARDWARE_INITIALIZATION_ERROR;
        }
        return Status::UNKNOWN;
    }

    const std::shared_ptr<IBluetoothHciCallbacks> callbacks_;
    const ndk::SpAIBinder binder_;
    const ndk::ScopedAIBinder_DeathRecipient recipient_;
    std::mutex mu_;
    void* cookie_ = nullptr;
};

class BluetoothHci : public BnBluetoothHci {
public:
    explicit BluetoothHci(w737::HciController& controller) : controller_(controller) {}

    ndk::ScopedAStatus initialize(const std::shared_ptr<IBluetoothHciCallbacks>& callback) override {
        if (!callback) return ndk::ScopedAStatus::fromExceptionCode(EX_NULL_POINTER);
        controller_.initialize(std::make_shared<BinderClient>(callback));
        return ndk::ScopedAStatus::ok();
    }
    ndk::ScopedAStatus close() override {
        controller_.close();
        return ndk::ScopedAStatus::ok();
    }
    ndk::ScopedAStatus sendHciCommand(const std::vector<uint8_t>& command) override {
        return send(w737::PacketType::kCommand, command);
    }
    ndk::ScopedAStatus sendAclData(const std::vector<uint8_t>& data) override {
        return send(w737::PacketType::kAcl, data);
    }
    ndk::ScopedAStatus sendScoData(const std::vector<uint8_t>& data) override {
        return send(w737::PacketType::kSco, data);
    }
    ndk::ScopedAStatus sendIsoData(const std::vector<uint8_t>& data) override {
        return send(w737::PacketType::kIso, data);
    }

private:
    ndk::ScopedAStatus send(w737::PacketType type, const std::vector<uint8_t>& packet) {
        using Result = w737::HciSession::SendResult;
        switch (controller_.send(type, packet)) {
        case Result::kOk: return ndk::ScopedAStatus::ok();
        case Result::kBadPacket: return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
        case Result::kNotReady: return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_STATE);
        case Result::kFailed: break;
        }
        return ndk::ScopedAStatus::fromStatus(STATUS_FAILED_TRANSACTION);
    }

    w737::HciController& controller_;
};

}  // namespace

int main() {
    w737::FileBdAddrStore store(kAddressDirectory);
    const w737::ChosenBdAddr chosen = w737::choose_bdaddr(
            store, [](uint8_t* data, size_t size) { arc4random_buf(data, size); });
    log_message(false, std::string("address: ") + chosen.source);

    // Never destroyed: binder threads use them until the process ends.
    auto& kernel = *new w737::LinuxHciKernel;
    w737::SessionConfig config;
    config.sco = start_sco();
    if (config.sco) log_message(false, "calls through a headset are on (test)");
    auto& controller = *new w737::HciController(kernel, chosen.address, log_message, config);
    controller.warm_up();

    // A death notification can wait for the kernel while a new client already calls in.
    ABinderProcess_setThreadPoolMaxThreadCount(4);
    ABinderProcess_startThreadPool();
    const auto service = ndk::SharedRefBase::make<BluetoothHci>(controller);
    const std::string name = std::string(BluetoothHci::descriptor) + "/default";
    const ndk::SpAIBinder binder = service->asBinder();
    AIBinder_markVintfStability(binder.get());
    const binder_status_t status = AServiceManager_addService(binder.get(), name.c_str());
    if (status != STATUS_OK) {
        log_message(true, "cannot register " + name + ", status " + std::to_string(status));
        return 1;
    }
    log_message(false, "registered " + name);
    ABinderProcess_joinThreadPool();
    return 1;
}
