// SPDX-License-Identifier: Apache-2.0
// android.hardware.bluetooth.audio.IBluetoothAudioProviderFactory: the door for Android's Bluetooth stack. It must live
// in the process of the audio HAL, because the PCM goes from one to the other in memory.
//
// Only A2DP that the stack encodes itself. No calls (HFP), no LE Audio, no hearing aids, no offload to the DSP.
#pragma once

#include "w737_bt_session.h"
#include "w737_fmq.h"
#include "w737_tinyalsa_mixer.h"

#include <aidl/android/hardware/bluetooth/audio/BnBluetoothAudioProvider.h>
#include <aidl/android/hardware/bluetooth/audio/BnBluetoothAudioProviderFactory.h>
#include <aidl/android/hardware/bluetooth/audio/IBluetoothAudioPort.h>

#include <android/binder_auto_utils.h>
#include <android/binder_ibinder.h>
#include <android/binder_stability.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace w737 {

namespace btaidl = ::aidl::android::hardware::bluetooth::audio;

class BtPortProxy final : public BtStack {
public:
    explicit BtPortProxy(std::shared_ptr<btaidl::IBluetoothAudioPort> port) : port_(std::move(port)) {}

    bool start() override { return port_->startStream(false).isOk(); }
    bool suspend() override { return port_->suspendStream().isOk(); }
    bool remote_delay_ms(int* ms) override {
        btaidl::PresentationPosition position;
        if (!port_->getPresentationPosition(&position).isOk()) return false;
        *ms = static_cast<int>(position.remoteDeviceAudioDelayNanos / 1'000'000);
        return true;
    }

private:
    const std::shared_ptr<btaidl::IBluetoothAudioPort> port_;
};

class BtFmqQueue final : public BtQueue {
public:
    bool init(size_t bytes) { return fmq_.init(bytes); }
    bool describe(MQDescriptor<int8_t, SynchronizedReadWrite>* out) const { return fmq_.fillDescriptor(out); }

    size_t readable() const override { return fmq_.availableToReadBytes(); }
    size_t writable() const override { return fmq_.availableToWriteBytes(); }
    bool write(const int8_t* data, size_t bytes) override { return fmq_.write(data, bytes); }

private:
    W737Fmq<int8_t> fmq_;
};

class A2dpProvider final : public btaidl::BnBluetoothAudioProvider {
public:
    explicit A2dpProvider(std::shared_ptr<BtSession> session)
        : session_(std::move(session)), recipient_(AIBinder_DeathRecipient_new(&on_died)) {
        AIBinder_DeathRecipient_setOnUnlinked(recipient_.get(), &on_unlinked);
    }
    ~A2dpProvider() override { close(); }

    ndk::ScopedAStatus startSession(const std::shared_ptr<btaidl::IBluetoothAudioPort>& port,
                                    const btaidl::AudioConfiguration& audio_config,
                                    const std::vector<btaidl::LatencyMode>&,
                                    MQDescriptor<int8_t, SynchronizedReadWrite>* out) override {
        BtPcmConfig config;
        if (port == nullptr || !to_config(audio_config, &config)) {
            log_audio("Bluetooth session refused: " + audio_config.toString());
            return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
        }
        auto queue = std::make_shared<BtFmqQueue>();
        if (!queue->init(static_cast<size_t>(config.queue_frames()) *
                         static_cast<size_t>(config.queue_frame_bytes())) ||
            !queue->describe(out)) {
            log_audio("Bluetooth session refused: no memory for the queue");
            return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
        }
        close();
        const std::lock_guard<std::mutex> lock(mu_);
        const uint64_t id = session_->begin(std::make_shared<BtPortProxy>(port), std::move(queue), config);
        session_id_ = id;
        binder_ = port->asBinder();
        // Freed by on_unlinked, which libbinder also calls if linking fails.
        auto* cookie = new std::function<void()>([session = session_, id] { session->end(id); });
        if (AIBinder_linkToDeath(binder_.get(), recipient_.get(), cookie) == STATUS_OK) cookie_ = cookie;
        log_audio("Bluetooth session started: " + config.text());
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus endSession() override {
        close();
        log_audio("Bluetooth session ended");
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus streamStarted(btaidl::BluetoothAudioStatus status) override {
        session_->on_started(to_status(status));
        return ndk::ScopedAStatus::ok();
    }
    ndk::ScopedAStatus streamSuspended(btaidl::BluetoothAudioStatus status) override {
        session_->on_suspended(to_status(status));
        return ndk::ScopedAStatus::ok();
    }

    // The queue was made for one format. The stack opens a new session for another one.
    ndk::ScopedAStatus updateAudioConfiguration(const btaidl::AudioConfiguration& audio_config) override {
        BtPcmConfig config;
        const auto current = session_->config();
        if (!current.has_value() || !to_config(audio_config, &config) || config != *current) {
            return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
        }
        return ndk::ScopedAStatus::ok();
    }
    ndk::ScopedAStatus setLowLatencyModeAllowed(bool) override { return ndk::ScopedAStatus::ok(); }

    // Codecs that the HAL would encode, and LE Audio
    ndk::ScopedAStatus parseA2dpConfiguration(const btaidl::CodecId&, const std::vector<uint8_t>&,
                                              btaidl::CodecParameters*, btaidl::A2dpStatus*) override {
        return unsupported();
    }
    ndk::ScopedAStatus getA2dpConfiguration(const std::vector<btaidl::A2dpRemoteCapabilities>&,
                                            const btaidl::A2dpConfigurationHint&,
                                            std::optional<btaidl::A2dpConfiguration>*) override {
        return unsupported();
    }
    ndk::ScopedAStatus setCodecPriority(const btaidl::CodecId&, int32_t) override { return unsupported(); }
    ndk::ScopedAStatus getLeAudioAseConfiguration(
            const std::optional<std::vector<std::optional<LeAudioDeviceCapabilities>>>&,
            const std::optional<std::vector<std::optional<LeAudioDeviceCapabilities>>>&,
            const std::vector<LeAudioConfigurationRequirement>&,
            std::vector<LeAudioAseConfigurationSetting>*) override {
        return unsupported();
    }
    ndk::ScopedAStatus getLeAudioAseQosConfiguration(const LeAudioAseQosConfigurationRequirement&,
                                                     LeAudioAseQosConfigurationPair*) override {
        return unsupported();
    }
    ndk::ScopedAStatus getLeAudioAseDatapathConfiguration(const std::optional<StreamConfig>&,
                                                          const std::optional<StreamConfig>&,
                                                          LeAudioDataPathConfigurationPair*) override {
        return unsupported();
    }
    ndk::ScopedAStatus onSinkAseMetadataChanged(
            AseState, int32_t, int32_t,
            const std::optional<std::vector<std::optional<btaidl::MetadataLtv>>>&) override {
        return unsupported();
    }
    ndk::ScopedAStatus onSourceAseMetadataChanged(
            AseState, int32_t, int32_t,
            const std::optional<std::vector<std::optional<btaidl::MetadataLtv>>>&) override {
        return unsupported();
    }
    ndk::ScopedAStatus getLeAudioBroadcastConfiguration(
            const std::optional<std::vector<std::optional<LeAudioDeviceCapabilities>>>&,
            const LeAudioBroadcastConfigurationRequirement&, LeAudioBroadcastConfigurationSetting*) override {
        return unsupported();
    }
    ndk::ScopedAStatus getLeAudioBroadcastDatapathConfiguration(
            const btaidl::AudioContext&,
            const std::vector<btaidl::LeAudioBroadcastConfiguration::BroadcastStreamMap>&,
            LeAudioDataPathConfiguration*) override {
        return unsupported();
    }

private:
    static ndk::ScopedAStatus unsupported() {
        return ndk::ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
    }

    static bool to_config(const btaidl::AudioConfiguration& in, BtPcmConfig* out) {
        if (in.getTag() != btaidl::AudioConfiguration::Tag::pcmConfig) return false;
        const auto& pcm = in.get<btaidl::AudioConfiguration::Tag::pcmConfig>();
        out->rate = pcm.sampleRateHz;
        out->bits = pcm.bitsPerSample;
        out->channels = pcm.channelMode == btaidl::ChannelMode::STEREO ? 2
                        : pcm.channelMode == btaidl::ChannelMode::MONO ? 1
                                                                       : 0;
        return out->valid();
    }

    static BtStatus to_status(btaidl::BluetoothAudioStatus status) {
        if (status == btaidl::BluetoothAudioStatus::SUCCESS) return BtStatus::kSuccess;
        if (status == btaidl::BluetoothAudioStatus::RECONFIGURATION) return BtStatus::kReconfiguration;
        return BtStatus::kFailure;
    }

    void close() {
        const std::lock_guard<std::mutex> lock(mu_);
        if (cookie_ != nullptr) AIBinder_unlinkToDeath(binder_.get(), recipient_.get(), cookie_);
        cookie_ = nullptr;
        binder_ = ndk::SpAIBinder();
        session_->end(session_id_);
    }

    static void on_died(void* cookie) {
        const auto on_death = *static_cast<std::function<void()>*>(cookie);
        log_audio("the Bluetooth stack died");
        on_death();
    }
    static void on_unlinked(void* cookie) { delete static_cast<std::function<void()>*>(cookie); }

    const std::shared_ptr<BtSession> session_;
    const ndk::ScopedAIBinder_DeathRecipient recipient_;
    std::mutex mu_;
    ndk::SpAIBinder binder_;
    void* cookie_ = nullptr;
    uint64_t session_id_ = 0;
};

class BtProviderFactory final : public btaidl::BnBluetoothAudioProviderFactory {
public:
    explicit BtProviderFactory(std::shared_ptr<BtSession> session) : session_(std::move(session)) {}

    // An empty list tells the stack that this kind of session does not exist here.
    ndk::ScopedAStatus getProviderCapabilities(btaidl::SessionType type,
                                               std::vector<btaidl::AudioCapabilities>* out) override {
        out->clear();
        if (type != kSession) return ndk::ScopedAStatus::ok();
        btaidl::PcmCapabilities pcm;
        pcm.sampleRateHz = {44100, 48000, 88200, 96000};
        pcm.channelMode = {btaidl::ChannelMode::MONO, btaidl::ChannelMode::STEREO};
        pcm.bitsPerSample = {16, 24, 32};
        out->push_back(btaidl::AudioCapabilities::make<btaidl::AudioCapabilities::Tag::pcmCapabilities>(pcm));
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus openProvider(btaidl::SessionType type,
                                    std::shared_ptr<btaidl::IBluetoothAudioProvider>* out) override {
        *out = nullptr;
        if (type != kSession) return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
        auto provider = ndk::SharedRefBase::make<A2dpProvider>(session_);
        AIBinder_markVintfStability(provider->asBinder().get());
        *out = std::move(provider);
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus getProviderInfo(btaidl::SessionType, std::optional<ProviderInfo>* out) override {
        *out = std::nullopt;
        return ndk::ScopedAStatus::ok();
    }

private:
    static constexpr btaidl::SessionType kSession = btaidl::SessionType::A2DP_SOFTWARE_ENCODING_DATAPATH;
    const std::shared_ptr<BtSession> session_;
};

}  // namespace w737
