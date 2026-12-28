// SPDX-License-Identifier: Apache-2.0
// Native AIDL IWifi V3 HAL for Samsung Galaxy Book2 (SM-W737PZ), WCN3990 with ath10k_snoc. It only keeps
// track of the one interface (see w737_wifi_core.h) and changes the MAC address of the hotspot. Everything
// optional answers ERROR_NOT_SUPPORTED, so the framework behaves as it did without this HAL.
// The driver also announces station and access point at the same time; that is not declared here because
// it has never been tested on this device. Log: logcat -s w737_wifi

#include <aidl/android/hardware/wifi/BnWifi.h>
#include <aidl/android/hardware/wifi/BnWifiApIface.h>
#include <aidl/android/hardware/wifi/BnWifiChip.h>
#include <aidl/android/hardware/wifi/BnWifiStaIface.h>
#include <aidl/android/hardware/wifi/IWifiNanIface.h>
#include <aidl/android/hardware/wifi/IWifiP2pIface.h>
#include <aidl/android/hardware/wifi/IWifiRttController.h>
#include <aidl/android/hardware/wifi/WifiStatusCode.h>
#include <android/binder_manager.h>
#include <android/binder_process.h>
#include <android/binder_stability.h>
#include <android/log.h>
#include <errno.h>
#include <net/if.h>
#include <net/if_arp.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/system_properties.h>
#include <unistd.h>

#include <fstream>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "w737_wifi_core.h"

namespace w737::wifi {

namespace aw = ::aidl::android::hardware::wifi;
using ::aidl::android::hardware::wifi::common::OuiKeyedData;
using ::ndk::ScopedAStatus;

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, "w737_wifi", __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "w737_wifi", __VA_ARGS__)

// One line with the address of this tablet, written once from its provisioning data. Never in git.
static constexpr const char* kMacFile = "/mnt/vendor/persist/wlan/mac";

static_assert(static_cast<int32_t>(Status::kOk) == static_cast<int32_t>(aw::WifiStatusCode::SUCCESS));
static_assert(static_cast<int32_t>(Status::kChipInvalid) ==
              static_cast<int32_t>(aw::WifiStatusCode::ERROR_WIFI_CHIP_INVALID));
static_assert(static_cast<int32_t>(Status::kIfaceInvalid) ==
              static_cast<int32_t>(aw::WifiStatusCode::ERROR_WIFI_IFACE_INVALID));
static_assert(static_cast<int32_t>(Status::kNotSupported) ==
              static_cast<int32_t>(aw::WifiStatusCode::ERROR_NOT_SUPPORTED));
static_assert(static_cast<int32_t>(Status::kNotAvailable) ==
              static_cast<int32_t>(aw::WifiStatusCode::ERROR_NOT_AVAILABLE));
static_assert(static_cast<int32_t>(Status::kNotStarted) ==
              static_cast<int32_t>(aw::WifiStatusCode::ERROR_NOT_STARTED));
static_assert(static_cast<int32_t>(Status::kInvalidArgs) ==
              static_cast<int32_t>(aw::WifiStatusCode::ERROR_INVALID_ARGS));
static_assert(static_cast<int32_t>(Status::kUnknown) == static_cast<int32_t>(aw::WifiStatusCode::ERROR_UNKNOWN));

static ScopedAStatus Reply(Status status) {
    return status == Status::kOk ? ScopedAStatus::ok()
                                 : ScopedAStatus::fromServiceSpecificError(static_cast<int32_t>(status));
}
// The framework only takes binders marked as VINTF stable. Mark them where they are made: a binder that nobody
// holds goes away, and the next asBinder() makes a new one.
template <typename Bn>
class Stable : public Bn {
  protected:
    ndk::SpAIBinder createBinder() override {
        ndk::SpAIBinder binder = Bn::createBinder();
        AIBinder_markVintfStability(binder.get());
        return binder;
    }
};

static ScopedAStatus NotSupported() { return Reply(Status::kNotSupported); }

class KernelLink : public NetworkLink {
  public:
    KernelLink() : fd_(::socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0)) {
        if (fd_ < 0) LOGE("socket: %s", strerror(errno));
    }

    bool Exists(const std::string& name) override { return ::if_nametoindex(name.c_str()) != 0; }

    std::optional<MacAddress> GetMac(const std::string& name) override {
        ifreq ifr = Request(name);
        if (::ioctl(fd_, SIOCGIFHWADDR, &ifr) != 0) {
            LOGE("cannot read the address of %s: %s", name.c_str(), strerror(errno));
            return std::nullopt;
        }
        MacAddress mac;
        memcpy(mac.data(), ifr.ifr_hwaddr.sa_data, mac.size());
        return mac;
    }

    // mac80211 refuses a new address while the interface is up
    bool SetMac(const std::string& name, const MacAddress& mac) override {
        ifreq flags = Request(name);
        if (::ioctl(fd_, SIOCGIFFLAGS, &flags) != 0) {
            LOGE("cannot read the flags of %s: %s", name.c_str(), strerror(errno));
            return false;
        }
        const bool was_up = (flags.ifr_flags & IFF_UP) != 0;
        if (was_up && !SetUp(name, flags, false)) return false;
        ifreq ifr = Request(name);
        ifr.ifr_hwaddr.sa_family = ARPHRD_ETHER;
        memcpy(ifr.ifr_hwaddr.sa_data, mac.data(), mac.size());
        bool ok = ::ioctl(fd_, SIOCSIFHWADDR, &ifr) == 0;
        if (!ok) LOGE("cannot change the address of %s: %s", name.c_str(), strerror(errno));
        if (was_up && !SetUp(name, flags, true)) ok = false;
        return ok;
    }

  private:
    static ifreq Request(const std::string& name) {
        ifreq ifr{};
        strlcpy(ifr.ifr_name, name.c_str(), sizeof(ifr.ifr_name));
        return ifr;
    }

    bool SetUp(const std::string& name, const ifreq& current, bool up) {
        ifreq ifr = Request(name);
        const int flags = up ? (current.ifr_flags | IFF_UP) : (current.ifr_flags & ~IFF_UP);
        ifr.ifr_flags = static_cast<short>(flags);
        if (::ioctl(fd_, SIOCSIFFLAGS, &ifr) == 0) return true;
        LOGE("cannot switch %s %s: %s", name.c_str(), up ? "on" : "off", strerror(errno));
        return false;
    }

    const int fd_;
};

// Shared by all binder objects and never destroyed. The callbacks are oneway, so calling them with the
// lock held cannot block, and the framework sees them in the right order.
struct Hal {
    explicit Hal(std::string iface_name) : core(link, std::move(iface_name)) {
        std::ifstream file(kMacFile);
        std::string line;
        if (!file || !std::getline(file, line)) {
            LOGE("no %s, the driver chooses an address", kMacFile);
        } else if (const auto mac = WifiCore::ParseMac(line)) {
            core.UseFactoryMac(*mac);
            LOGI("own address from %s", kMacFile);  // Not the address itself: logs are shared
        } else {
            LOGE("%s holds no address", kMacFile);
        }
    }

    template <typename Callback>
    static void Notify(std::vector<std::shared_ptr<Callback>>* callbacks,
                       const std::function<ScopedAStatus(Callback&)>& call) {
        std::erase_if(*callbacks, [&call](const std::shared_ptr<Callback>& cb) {
            return call(*cb).getStatus() == STATUS_DEAD_OBJECT;
        });
    }

    void NotifyIface(aw::IfaceType type, bool added) {
        Notify<aw::IWifiChipEventCallback>(&chip_callbacks, [&](aw::IWifiChipEventCallback& cb) {
            return added ? cb.onIfaceAdded(type, core.name()) : cb.onIfaceRemoved(type, core.name());
        });
    }

    std::mutex mu;
    KernelLink link;
    WifiCore core;
    std::vector<std::shared_ptr<aw::IWifiEventCallback>> wifi_callbacks;
    std::vector<std::shared_ptr<aw::IWifiChipEventCallback>> chip_callbacks;
};

class StaIface : public Stable<aw::BnWifiStaIface> {
  public:
    StaIface(Hal& hal, uint64_t id) : hal_(hal), id_(id) {}

    ScopedAStatus getName(std::string* out) override {
        std::lock_guard<std::mutex> lock(hal_.mu);
        *out = hal_.core.name();
        return Reply(hal_.core.CheckIface(id_));
    }
    // None of the events of this callback can happen here
    ScopedAStatus registerEventCallback(const std::shared_ptr<aw::IWifiStaIfaceEventCallback>& callback) override {
        std::lock_guard<std::mutex> lock(hal_.mu);
        return Reply(callback == nullptr ? Status::kInvalidArgs : hal_.core.CheckIface(id_));
    }
    ScopedAStatus getFeatureSet(int32_t* out) override {
        std::lock_guard<std::mutex> lock(hal_.mu);
        *out = 0;
        return Reply(hal_.core.CheckIface(id_));
    }
    ScopedAStatus getFactoryMacAddress(MacAddress*) override { return NotSupported(); }
    ScopedAStatus setMacAddress(const MacAddress&) override { return NotSupported(); }

    ScopedAStatus configureRoaming(const aw::StaRoamingConfig&) override { return NotSupported(); }
    ScopedAStatus disableLinkLayerStatsCollection() override { return NotSupported(); }
    ScopedAStatus enableLinkLayerStatsCollection(bool) override { return NotSupported(); }
    ScopedAStatus enableNdOffload(bool) override { return NotSupported(); }
    ScopedAStatus getApfPacketFilterCapabilities(aw::StaApfPacketFilterCapabilities*) override {
        return NotSupported();
    }
    ScopedAStatus getBackgroundScanCapabilities(aw::StaBackgroundScanCapabilities*) override {
        return NotSupported();
    }
    ScopedAStatus getDebugRxPacketFates(std::vector<aw::WifiDebugRxPacketFateReport>*) override {
        return NotSupported();
    }
    ScopedAStatus getDebugTxPacketFates(std::vector<aw::WifiDebugTxPacketFateReport>*) override {
        return NotSupported();
    }
    ScopedAStatus getLinkLayerStats(aw::StaLinkLayerStats*) override { return NotSupported(); }
    ScopedAStatus getRoamingCapabilities(aw::StaRoamingCapabilities*) override { return NotSupported(); }
    ScopedAStatus installApfPacketFilter(const std::vector<uint8_t>&) override { return NotSupported(); }
    ScopedAStatus readApfPacketFilterData(std::vector<uint8_t>*) override { return NotSupported(); }
    ScopedAStatus setRoamingState(aw::StaRoamingState) override { return NotSupported(); }
    ScopedAStatus setScanMode(bool) override { return NotSupported(); }
    ScopedAStatus startBackgroundScan(int32_t, const aw::StaBackgroundScanParameters&) override {
        return NotSupported();
    }
    ScopedAStatus startDebugPacketFateMonitoring() override { return NotSupported(); }
    ScopedAStatus startRssiMonitoring(int32_t, int32_t, int32_t) override { return NotSupported(); }
    ScopedAStatus startSendingKeepAlivePackets(int32_t, const std::vector<uint8_t>&, char16_t, const MacAddress&,
                                               const MacAddress&, int32_t) override {
        return NotSupported();
    }
    ScopedAStatus stopBackgroundScan(int32_t) override { return NotSupported(); }
    ScopedAStatus stopRssiMonitoring(int32_t) override { return NotSupported(); }
    ScopedAStatus stopSendingKeepAlivePackets(int32_t) override { return NotSupported(); }
    ScopedAStatus setDtimMultiplier(int32_t) override { return NotSupported(); }
    ScopedAStatus getCachedScanData(aw::CachedScanData*) override { return NotSupported(); }
    ScopedAStatus twtGetCapabilities(aw::TwtCapabilities*) override { return NotSupported(); }
    ScopedAStatus twtSessionSetup(int32_t, const aw::TwtRequest&) override { return NotSupported(); }
    ScopedAStatus twtSessionUpdate(int32_t, int32_t, const aw::TwtRequest&) override { return NotSupported(); }
    ScopedAStatus twtSessionSuspend(int32_t, int32_t) override { return NotSupported(); }
    ScopedAStatus twtSessionResume(int32_t, int32_t) override { return NotSupported(); }
    ScopedAStatus twtSessionTeardown(int32_t, int32_t) override { return NotSupported(); }
    ScopedAStatus twtSessionGetStats(int32_t, int32_t) override { return NotSupported(); }

  private:
    Hal& hal_;
    const uint64_t id_;
};

class ApIface : public Stable<aw::BnWifiApIface> {
  public:
    ApIface(Hal& hal, uint64_t id) : hal_(hal), id_(id) {}

    ScopedAStatus getName(std::string* out) override {
        std::lock_guard<std::mutex> lock(hal_.mu);
        *out = hal_.core.name();
        return Reply(hal_.core.CheckIface(id_));
    }
    ScopedAStatus getBridgedInstances(std::vector<std::string>* out) override {
        std::lock_guard<std::mutex> lock(hal_.mu);
        out->clear();
        return Reply(hal_.core.CheckIface(id_));
    }
    ScopedAStatus getFactoryMacAddress(MacAddress* out) override {
        std::lock_guard<std::mutex> lock(hal_.mu);
        return Reply(hal_.core.GetOwnMac(id_, out));
    }
    // The framework always gives the hotspot a random address and does not start it if this fails
    ScopedAStatus setMacAddress(const MacAddress& mac) override {
        std::lock_guard<std::mutex> lock(hal_.mu);
        return Reply(hal_.core.SetApMac(id_, mac));
    }
    ScopedAStatus resetToFactoryMacAddress() override {
        std::lock_guard<std::mutex> lock(hal_.mu);
        return Reply(hal_.core.ResetApMac(id_));
    }
    ScopedAStatus setCountryCode(const std::array<uint8_t, 2>&) override { return NotSupported(); }
    ScopedAStatus usesMlo(bool* out) override {
        *out = false;
        return ScopedAStatus::ok();
    }

  private:
    Hal& hal_;
    const uint64_t id_;
};

class Chip : public Stable<aw::BnWifiChip> {
  public:
    Chip(Hal& hal, uint64_t chip) : hal_(hal), chip_(chip) {}

    ScopedAStatus getId(int32_t* out) override {
        *out = WifiCore::kChipId;
        return Checked();
    }
    ScopedAStatus registerEventCallback(const std::shared_ptr<aw::IWifiChipEventCallback>& callback) override {
        std::lock_guard<std::mutex> lock(hal_.mu);
        if (callback == nullptr) return Reply(Status::kInvalidArgs);
        const Status status = hal_.core.CheckChip(chip_);
        if (status == Status::kOk) hal_.chip_callbacks.push_back(callback);
        return Reply(status);
    }
    ScopedAStatus getFeatureSet(int32_t* out) override {
        *out = 0;
        return Checked();
    }

    // One interface: a station or an access point
    ScopedAStatus getAvailableModes(std::vector<ChipMode>* out) override {
        ChipConcurrencyCombinationLimit limit;
        limit.types = {aw::IfaceConcurrencyType::STA, aw::IfaceConcurrencyType::AP};
        limit.maxIfaces = 1;
        ChipConcurrencyCombination combination;
        combination.limits.push_back(std::move(limit));
        ChipMode mode;
        mode.id = WifiCore::kModeId;
        mode.availableCombinations.push_back(std::move(combination));
        out->clear();
        out->push_back(std::move(mode));
        return Checked();
    }
    ScopedAStatus configureChip(int32_t mode) override {
        std::lock_guard<std::mutex> lock(hal_.mu);
        const Status status = hal_.core.Configure(chip_, mode);
        if (status == Status::kOk) {
            LOGI("chip configured");
            Hal::Notify<aw::IWifiChipEventCallback>(
                    &hal_.chip_callbacks,
                    [mode](aw::IWifiChipEventCallback& cb) { return cb.onChipReconfigured(mode); });
        }
        return Reply(status);
    }
    ScopedAStatus getMode(int32_t* out) override {
        std::lock_guard<std::mutex> lock(hal_.mu);
        return Reply(hal_.core.GetMode(chip_, out));
    }

    ScopedAStatus createStaIface(std::shared_ptr<aw::IWifiStaIface>* out) override {
        return Create<StaIface>(IfaceKind::kStation, aw::IfaceType::STA, out);
    }
    ScopedAStatus getStaIfaceNames(std::vector<std::string>* out) override { return Names(IfaceKind::kStation, out); }
    ScopedAStatus getStaIface(const std::string& name, std::shared_ptr<aw::IWifiStaIface>* out) override {
        return Get<StaIface>(IfaceKind::kStation, name, out);
    }
    ScopedAStatus removeStaIface(const std::string& name) override {
        return Remove(IfaceKind::kStation, aw::IfaceType::STA, name);
    }

    ScopedAStatus createApIface(std::shared_ptr<aw::IWifiApIface>* out) override {
        return Create<ApIface>(IfaceKind::kAccessPoint, aw::IfaceType::AP, out);
    }
    ScopedAStatus createApOrBridgedApIface(aw::IfaceConcurrencyType type, const std::vector<OuiKeyedData>&,
                                           std::shared_ptr<aw::IWifiApIface>* out) override {
        return type == aw::IfaceConcurrencyType::AP ? createApIface(out) : NotSupported();
    }
    ScopedAStatus createApOrBridgedApIfaceWithParams(const ApIfaceParams& params,
                                                     std::shared_ptr<aw::IWifiApIface>* out) override {
        const bool plain = params.ifaceType == aw::IfaceConcurrencyType::AP && !params.usesMlo;
        return plain ? createApIface(out) : NotSupported();
    }
    ScopedAStatus getApIfaceNames(std::vector<std::string>* out) override {
        return Names(IfaceKind::kAccessPoint, out);
    }
    ScopedAStatus getApIface(const std::string& name, std::shared_ptr<aw::IWifiApIface>* out) override {
        return Get<ApIface>(IfaceKind::kAccessPoint, name, out);
    }
    ScopedAStatus removeApIface(const std::string& name) override {
        return Remove(IfaceKind::kAccessPoint, aw::IfaceType::AP, name);
    }

    // The framework reads these lists before every change and needs them empty, not refused
    ScopedAStatus getNanIfaceNames(std::vector<std::string>* out) override {
        out->clear();
        return Checked();
    }
    ScopedAStatus getP2pIfaceNames(std::vector<std::string>* out) override {
        out->clear();
        return Checked();
    }

    ScopedAStatus createBridgedApIface(std::shared_ptr<aw::IWifiApIface>*) override { return NotSupported(); }
    ScopedAStatus createNanIface(std::shared_ptr<aw::IWifiNanIface>*) override { return NotSupported(); }
    ScopedAStatus createP2pIface(std::shared_ptr<aw::IWifiP2pIface>*) override { return NotSupported(); }
    ScopedAStatus createRttController(const std::shared_ptr<aw::IWifiStaIface>&,
                                      std::shared_ptr<aw::IWifiRttController>*) override {
        return NotSupported();
    }
    ScopedAStatus getNanIface(const std::string&, std::shared_ptr<aw::IWifiNanIface>*) override {
        return NotSupported();
    }
    ScopedAStatus getP2pIface(const std::string&, std::shared_ptr<aw::IWifiP2pIface>*) override {
        return NotSupported();
    }
    ScopedAStatus removeNanIface(const std::string&) override { return NotSupported(); }
    ScopedAStatus removeP2pIface(const std::string&) override { return NotSupported(); }
    ScopedAStatus removeIfaceInstanceFromBridgedApIface(const std::string&, const std::string&) override {
        return NotSupported();
    }
    ScopedAStatus enableDebugErrorAlerts(bool) override { return NotSupported(); }
    ScopedAStatus flushRingBufferToFile() override { return NotSupported(); }
    ScopedAStatus forceDumpToDebugRingBuffer(const std::string&) override { return NotSupported(); }
    ScopedAStatus getDebugHostWakeReasonStats(aw::WifiDebugHostWakeReasonStats*) override { return NotSupported(); }
    ScopedAStatus getDebugRingBuffersStatus(std::vector<aw::WifiDebugRingBufferStatus>*) override {
        return NotSupported();
    }
    ScopedAStatus getSupportedRadioCombinations(std::vector<aw::WifiRadioCombination>*) override {
        return NotSupported();
    }
    ScopedAStatus getWifiChipCapabilities(aw::WifiChipCapabilities*) override { return NotSupported(); }
    ScopedAStatus getUsableChannels(aw::WifiBand, int32_t, int32_t, std::vector<aw::WifiUsableChannel>*) override {
        return NotSupported();
    }
    ScopedAStatus setAfcChannelAllowance(const aw::AfcChannelAllowance&) override { return NotSupported(); }
    ScopedAStatus requestChipDebugInfo(ChipDebugInfo*) override { return NotSupported(); }
    ScopedAStatus requestDriverDebugDump(std::vector<uint8_t>*) override { return NotSupported(); }
    ScopedAStatus requestFirmwareDebugDump(std::vector<uint8_t>*) override { return NotSupported(); }
    ScopedAStatus resetTxPowerScenario() override { return NotSupported(); }
    ScopedAStatus selectTxPowerScenario(TxPowerScenario) override { return NotSupported(); }
    ScopedAStatus setCoexUnsafeChannels(const std::vector<CoexUnsafeChannel>&, int32_t) override {
        return NotSupported();
    }
    ScopedAStatus setCountryCode(const std::array<uint8_t, 2>&) override { return NotSupported(); }
    ScopedAStatus setLatencyMode(LatencyMode) override { return NotSupported(); }
    ScopedAStatus setMultiStaPrimaryConnection(const std::string&) override { return NotSupported(); }
    ScopedAStatus setMultiStaUseCase(MultiStaUseCase) override { return NotSupported(); }
    ScopedAStatus startLoggingToDebugRingBuffer(const std::string&, aw::WifiDebugRingBufferVerboseLevel, int32_t,
                                                int32_t) override {
        return NotSupported();
    }
    ScopedAStatus stopLoggingToDebugRingBuffer() override { return NotSupported(); }
    ScopedAStatus triggerSubsystemRestart() override { return NotSupported(); }
    ScopedAStatus enableStaChannelForPeerNetwork(int32_t) override { return NotSupported(); }
    ScopedAStatus setMloMode(ChipMloMode) override { return NotSupported(); }
    ScopedAStatus setVoipMode(VoipMode) override { return NotSupported(); }

  private:
    ScopedAStatus Checked() {
        std::lock_guard<std::mutex> lock(hal_.mu);
        return Reply(hal_.core.CheckChip(chip_));
    }

    template <typename Impl, typename Interface>
    ScopedAStatus Create(IfaceKind kind, aw::IfaceType type, std::shared_ptr<Interface>* out) {
        std::lock_guard<std::mutex> lock(hal_.mu);
        uint64_t id = 0;
        const Status status = hal_.core.Create(chip_, kind, &id);
        LOGI("create %s on %s: status %d", aw::toString(type).c_str(), hal_.core.name().c_str(),
             static_cast<int>(status));
        if (status != Status::kOk) return Reply(status);
        *out = ndk::SharedRefBase::make<Impl>(hal_, id);
        hal_.NotifyIface(type, true);
        return ScopedAStatus::ok();
    }

    template <typename Impl, typename Interface>
    ScopedAStatus Get(IfaceKind kind, const std::string& name, std::shared_ptr<Interface>* out) {
        std::lock_guard<std::mutex> lock(hal_.mu);
        uint64_t id = 0;
        const Status status = hal_.core.Find(chip_, kind, name, &id);
        if (status == Status::kOk) *out = ndk::SharedRefBase::make<Impl>(hal_, id);
        return Reply(status);
    }

    ScopedAStatus Remove(IfaceKind kind, aw::IfaceType type, const std::string& name) {
        std::lock_guard<std::mutex> lock(hal_.mu);
        const Status status = hal_.core.Remove(chip_, kind, name);
        LOGI("remove %s %s: status %d", aw::toString(type).c_str(), name.c_str(), static_cast<int>(status));
        if (status == Status::kOk) hal_.NotifyIface(type, false);
        return Reply(status);
    }

    ScopedAStatus Names(IfaceKind kind, std::vector<std::string>* out) {
        std::lock_guard<std::mutex> lock(hal_.mu);
        out->clear();
        if (hal_.core.Has(kind)) out->push_back(hal_.core.name());
        return Reply(hal_.core.CheckChip(chip_));
    }

    Hal& hal_;
    const uint64_t chip_;
};

class Wifi : public Stable<aw::BnWifi> {
  public:
    explicit Wifi(Hal& hal) : hal_(hal) {}

    ScopedAStatus registerEventCallback(const std::shared_ptr<aw::IWifiEventCallback>& callback) override {
        std::lock_guard<std::mutex> lock(hal_.mu);
        if (callback == nullptr) return Reply(Status::kInvalidArgs);
        hal_.wifi_callbacks.push_back(callback);
        return ScopedAStatus::ok();
    }
    ScopedAStatus isStarted(bool* out) override {
        std::lock_guard<std::mutex> lock(hal_.mu);
        *out = hal_.core.started();
        return ScopedAStatus::ok();
    }
    ScopedAStatus start() override {
        std::lock_guard<std::mutex> lock(hal_.mu);
        if (hal_.core.Start()) {
            LOGI("started");
            Hal::Notify<aw::IWifiEventCallback>(&hal_.wifi_callbacks,
                                                [](aw::IWifiEventCallback& cb) { return cb.onStart(); });
        }
        return ScopedAStatus::ok();
    }
    ScopedAStatus stop() override {
        std::lock_guard<std::mutex> lock(hal_.mu);
        if (hal_.core.Stop()) {
            LOGI("stopped");
            hal_.chip_callbacks.clear();
            Hal::Notify<aw::IWifiEventCallback>(&hal_.wifi_callbacks,
                                                [](aw::IWifiEventCallback& cb) { return cb.onStop(); });
        }
        return ScopedAStatus::ok();
    }
    ScopedAStatus getChipIds(std::vector<int32_t>* out) override {
        std::lock_guard<std::mutex> lock(hal_.mu);
        out->clear();
        if (hal_.core.started()) out->push_back(WifiCore::kChipId);
        return ScopedAStatus::ok();
    }
    ScopedAStatus getChip(int32_t id, std::shared_ptr<aw::IWifiChip>* out) override {
        std::lock_guard<std::mutex> lock(hal_.mu);
        if (!hal_.core.started()) return Reply(Status::kNotStarted);
        if (id != WifiCore::kChipId) return Reply(Status::kInvalidArgs);
        *out = ndk::SharedRefBase::make<Chip>(hal_, hal_.core.chip());
        return ScopedAStatus::ok();
    }

  private:
    Hal& hal_;
};

static int Run() {
    char name[PROP_VALUE_MAX] = {};
    if (__system_property_get("wifi.interface", name) <= 0) strlcpy(name, "wlan0", sizeof(name));
    auto& hal = *new Hal(name);

    ABinderProcess_setThreadPoolMaxThreadCount(1);
    ABinderProcess_startThreadPool();
    const auto service = ndk::SharedRefBase::make<Wifi>(hal);
    const std::string instance = std::string(Wifi::descriptor) + "/default";
    const ndk::SpAIBinder binder = service->asBinder();
    const binder_status_t status = AServiceManager_addService(binder.get(), instance.c_str());
    if (status != STATUS_OK) {
        LOGE("cannot register %s, status %d", instance.c_str(), status);
        return 1;
    }
    LOGI("registered %s for %s", instance.c_str(), name);
    ABinderProcess_joinThreadPool();
    return 1;
}

}  // namespace w737::wifi

int main(int argc, char**) {
    // A second copy started by hand would take over the service name
    if (argc > 1) return 2;
    return w737::wifi::Run();
}
