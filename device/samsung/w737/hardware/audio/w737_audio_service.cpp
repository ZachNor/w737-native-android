// SPDX-License-Identifier: Apache-2.0
// Native Android 16 AIDL Audio HAL V3 Service for Samsung Galaxy Book2 (SM-W737PZ).
// Registers android.hardware.audio.core.IConfig/default, IModule/default, and
// android.hardware.audio.effect.IFactory/default with memfd-backed FMQ streams so
// audioserver, AudioFlinger, and AudioService start cleanly without HIDL. IModule/bluetooth and
// android.hardware.bluetooth.audio.IBluetoothAudioProviderFactory/default carry A2DP. IModule/r_submix lets apps
// record what the tablet plays.

#include "w737_bt_provider.h"
#include "w737_bt_session.h"
#include "w737_sco_route.h"
#include "w737_capture.h"
#include "w737_fmq.h"
#include "w737_playback.h"
#include "w737_submix.h"
#include "w737_tinyalsa_mic.h"
#include "w737_tinyalsa_speaker.h"
#include "w737_volume_groups.h"

#include <aidl/android/hardware/audio/common/AudioOffloadMetadata.h>
#include <aidl/android/hardware/audio/common/SinkMetadata.h>
#include <aidl/android/hardware/audio/common/SourceMetadata.h>
#include <aidl/android/hardware/audio/core/AudioPatch.h>
#include <aidl/android/hardware/audio/core/AudioRoute.h>
#include <aidl/android/hardware/audio/core/BnBluetoothA2dp.h>
#include <aidl/android/hardware/audio/core/BnConfig.h>
#include <aidl/android/hardware/audio/core/BnModule.h>
#include <aidl/android/hardware/audio/core/BnStreamCommon.h>
#include <aidl/android/hardware/audio/core/BnStreamIn.h>
#include <aidl/android/hardware/audio/core/BnStreamOut.h>
#include <aidl/android/hardware/audio/core/IBluetooth.h>
#include <aidl/android/hardware/audio/core/IBluetoothA2dp.h>
#include <aidl/android/hardware/audio/core/IBluetoothLe.h>
#include <aidl/android/hardware/audio/core/IStreamCallback.h>
#include <aidl/android/hardware/audio/core/IStreamOutEventCallback.h>
#include <aidl/android/hardware/audio/core/ITelephony.h>
#include <aidl/android/hardware/audio/core/ModuleDebug.h>
#include <aidl/android/hardware/audio/core/StreamDescriptor.h>
#include <aidl/android/hardware/audio/core/SurroundSoundConfig.h>
#include <aidl/android/hardware/audio/core/VendorParameter.h>
#include <aidl/android/hardware/audio/core/sounddose/ISoundDose.h>
#include <aidl/android/hardware/audio/effect/BnFactory.h>
#include <aidl/android/hardware/audio/effect/Descriptor.h>
#include <aidl/android/hardware/audio/effect/IEffect.h>
#include <aidl/android/hardware/audio/effect/Processing.h>
#include <aidl/android/hardware/common/NativeHandle.h>
#include <aidl/android/hardware/common/fmq/MQDescriptor.h>
#include <aidl/android/hardware/common/fmq/SynchronizedReadWrite.h>
#include <aidl/android/media/audio/common/AudioChannelLayout.h>
#include <aidl/android/media/audio/common/AudioDevice.h>
#include <aidl/android/media/audio/common/AudioDeviceAddress.h>
#include <aidl/android/media/audio/common/AudioDeviceDescription.h>
#include <aidl/android/media/audio/common/AudioDeviceType.h>
#include <aidl/android/media/audio/common/AudioDualMonoMode.h>
#include <aidl/android/media/audio/common/AudioFormatDescription.h>
#include <aidl/android/media/audio/common/AudioFormatType.h>
#include <aidl/android/media/audio/common/AudioHalEngineConfig.h>
#include <aidl/android/media/audio/common/AudioHalVolumeCurve.h>
#include <aidl/android/media/audio/common/AudioHalVolumeGroup.h>
#include <aidl/android/media/audio/common/AudioInputFlags.h>
#include <aidl/android/media/audio/common/AudioIoFlags.h>
#include <aidl/android/media/audio/common/AudioLatencyMode.h>
#include <aidl/android/media/audio/common/AudioMMapPolicy.h>
#include <aidl/android/media/audio/common/AudioMMapPolicyInfo.h>
#include <aidl/android/media/audio/common/AudioMMapPolicyType.h>
#include <aidl/android/media/audio/common/AudioMode.h>
#include <aidl/android/media/audio/common/AudioOutputFlags.h>
#include <aidl/android/media/audio/common/AudioPlaybackRate.h>
#include <aidl/android/media/audio/common/AudioPort.h>
#include <aidl/android/media/audio/common/AudioPortConfig.h>
#include <aidl/android/media/audio/common/AudioPortDeviceExt.h>
#include <aidl/android/media/audio/common/AudioPortExt.h>
#include <aidl/android/media/audio/common/AudioPortMixExt.h>
#include <aidl/android/media/audio/common/AudioPortMixExtUseCase.h>
#include <aidl/android/media/audio/common/AudioProfile.h>
#include <aidl/android/media/audio/common/Int.h>
#include <aidl/android/media/audio/common/MicrophoneDynamicInfo.h>
#include <aidl/android/media/audio/common/MicrophoneInfo.h>
#include <aidl/android/media/audio/common/PcmType.h>

#include <android/binder_manager.h>
#include <android/binder_process.h>
#include <android/binder_stability.h>

#include <sys/system_properties.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <iostream>
#include <iterator>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace {

using ::aidl::android::hardware::audio::common::AudioOffloadMetadata;
using ::aidl::android::hardware::audio::common::SinkMetadata;
using ::aidl::android::hardware::audio::common::SourceMetadata;
using ::aidl::android::hardware::audio::core::AudioPatch;
using ::aidl::android::hardware::audio::core::AudioRoute;
using ::aidl::android::hardware::audio::core::BnBluetoothA2dp;
using ::aidl::android::hardware::audio::core::BnConfig;
using ::aidl::android::hardware::audio::core::BnModule;
using ::aidl::android::hardware::audio::core::BnStreamCommon;
using ::aidl::android::hardware::audio::core::BnStreamIn;
using ::aidl::android::hardware::audio::core::BnStreamOut;
using ::aidl::android::hardware::audio::core::IBluetooth;
using ::aidl::android::hardware::audio::core::IBluetoothA2dp;
using ::aidl::android::hardware::audio::core::IBluetoothLe;
using ::aidl::android::hardware::audio::core::IStreamCallback;
using ::aidl::android::hardware::audio::core::IStreamCommon;
using ::aidl::android::hardware::audio::core::IStreamIn;
using ::aidl::android::hardware::audio::core::IStreamOut;
using ::aidl::android::hardware::audio::core::IStreamOutEventCallback;
using ::aidl::android::hardware::audio::core::ITelephony;
using ::aidl::android::hardware::audio::core::ModuleDebug;
using ::aidl::android::hardware::audio::core::StreamDescriptor;
using ::aidl::android::hardware::audio::core::SurroundSoundConfig;
using ::aidl::android::hardware::audio::core::VendorParameter;
using ::aidl::android::hardware::audio::core::sounddose::ISoundDose;
using ::aidl::android::hardware::audio::effect::BnFactory;
using ::aidl::android::hardware::audio::effect::Descriptor;
using ::aidl::android::hardware::audio::effect::IEffect;
using ::aidl::android::hardware::audio::effect::Processing;
using ::aidl::android::hardware::common::fmq::MQDescriptor;
using ::aidl::android::hardware::common::fmq::SynchronizedReadWrite;
using ::aidl::android::media::audio::common::AudioChannelLayout;
using ::aidl::android::media::audio::common::AudioDevice;
using ::aidl::android::media::audio::common::AudioDeviceAddress;
using ::aidl::android::media::audio::common::AudioDeviceDescription;
using ::aidl::android::media::audio::common::AudioDeviceType;
using ::aidl::android::media::audio::common::AudioDualMonoMode;
using ::aidl::android::media::audio::common::AudioFormatDescription;
using ::aidl::android::media::audio::common::AudioFormatType;
using ::aidl::android::media::audio::common::AudioHalEngineConfig;
using ::aidl::android::media::audio::common::AudioIoFlags;
using ::aidl::android::media::audio::common::AudioLatencyMode;
using ::aidl::android::media::audio::common::AudioMMapPolicy;
using ::aidl::android::media::audio::common::AudioMMapPolicyInfo;
using ::aidl::android::media::audio::common::AudioMMapPolicyType;
using ::aidl::android::media::audio::common::AudioMode;
using ::aidl::android::media::audio::common::AudioOutputFlags;
using ::aidl::android::media::audio::common::AudioPlaybackRate;
using ::aidl::android::media::audio::common::AudioPort;
using ::aidl::android::media::audio::common::AudioPortConfig;
using ::aidl::android::media::audio::common::AudioPortDeviceExt;
using ::aidl::android::media::audio::common::AudioPortExt;
using ::aidl::android::media::audio::common::AudioPortMixExt;
using ::aidl::android::media::audio::common::AudioPortMixExtUseCase;
using ::aidl::android::media::audio::common::AudioProfile;
using ::aidl::android::media::audio::common::AudioUuid;
using ::aidl::android::media::audio::common::Int;
using ::aidl::android::media::audio::common::MicrophoneDynamicInfo;
using ::aidl::android::media::audio::common::MicrophoneInfo;
using ::aidl::android::media::audio::common::PcmType;
using ::w737::kFmqNotEmpty;
using ::w737::kFmqNotFull;
using ::w737::W737Fmq;

int64_t monotonic_now_ns() {
    struct timespec ts{};
    ::clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<int64_t>(ts.tv_sec) * 1'000'000'000LL + static_cast<int64_t>(ts.tv_nsec);
}

int32_t compute_channel_count(const std::optional<AudioChannelLayout>& mask) {
    if (!mask.has_value()) {
        return 2;
    }
    switch (mask->getTag()) {
        case AudioChannelLayout::Tag::layoutMask: {
            uint32_t bits = static_cast<uint32_t>(mask->get<AudioChannelLayout::Tag::layoutMask>());
            int cnt = __builtin_popcount(bits);
            return cnt > 0 ? cnt : 2;
        }
        case AudioChannelLayout::Tag::indexMask: {
            uint32_t bits = static_cast<uint32_t>(mask->get<AudioChannelLayout::Tag::indexMask>());
            int cnt = __builtin_popcount(bits);
            return cnt > 0 ? cnt : 2;
        }
        case AudioChannelLayout::Tag::voiceMask: {
            uint32_t bits = static_cast<uint32_t>(mask->get<AudioChannelLayout::Tag::voiceMask>());
            int cnt = __builtin_popcount(bits);
            return cnt > 0 ? cnt : 1;
        }
        default:
            return 2;
    }
}

int32_t compute_pcm_bytes(const std::optional<AudioFormatDescription>& fmt) {
    if (!fmt.has_value() || fmt->type != AudioFormatType::PCM) {
        return 2;
    }
    switch (fmt->pcm) {
        case PcmType::UINT_8_BIT:
            return 1;
        case PcmType::INT_16_BIT:
            return 2;
        case PcmType::INT_24_BIT:
            return 3;
        case PcmType::INT_32_BIT:
        case PcmType::FIXED_Q_8_24:
        case PcmType::FLOAT_32_BIT:
            return 4;
        default:
            return 2;
    }
}

// productStrategies stays empty on purpose: the policy engine then uses its own defaults.
AudioHalEngineConfig make_engine_config() {
    using ::aidl::android::media::audio::common::AudioHalVolumeCurve;
    using ::aidl::android::media::audio::common::AudioHalVolumeGroup;
    using DeviceCategory = AudioHalVolumeCurve::DeviceCategory;
    static_assert(static_cast<int>(DeviceCategory::HEADSET) == w737::kHeadset);
    static_assert(static_cast<int>(DeviceCategory::SPEAKER) == w737::kSpeaker);
    static_assert(static_cast<int>(DeviceCategory::EARPIECE) == w737::kEarpiece);
    static_assert(static_cast<int>(DeviceCategory::EXT_MEDIA) == w737::kExtMedia);
    static_assert(static_cast<int>(DeviceCategory::HEARING_AID) == w737::kHearingAid);

    AudioHalEngineConfig config{};
    for (const auto& def : w737::kVolumeGroups) {
        AudioHalVolumeGroup group{};
        group.name = std::string(def.name);
        group.minIndex = def.min_index;
        group.maxIndex = def.max_index;
        for (int category = 0; category < w737::kDeviceCategoryCount; ++category) {
            AudioHalVolumeCurve curve{};
            curve.deviceCategory = static_cast<DeviceCategory>(category);
            const w737::VolumeCurveRef& ref = def.curves[category];
            for (size_t i = 0; i < ref.count; ++i) {
                AudioHalVolumeCurve::CurvePoint point{};
                point.index = static_cast<int8_t>(ref.points[i].index);
                point.attenuationMb = ref.points[i].attenuation_mb;
                curve.curvePoints.push_back(point);
            }
            group.volumeCurves.push_back(std::move(curve));
        }
        config.volumeGroups.push_back(std::move(group));
    }
    return config;
}

class W737Config final : public BnConfig {
public:
    ndk::ScopedAStatus getSurroundSoundConfig(SurroundSoundConfig* _aidl_return) override {
        *_aidl_return = SurroundSoundConfig{};
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus getEngineConfig(AudioHalEngineConfig* _aidl_return) override {
        *_aidl_return = make_engine_config();
        return ndk::ScopedAStatus::ok();
    }
};

class W737EffectFactory final : public BnFactory {
public:
    ndk::ScopedAStatus queryEffects(const std::optional<AudioUuid>&,
                                    const std::optional<AudioUuid>&,
                                    const std::optional<AudioUuid>&,
                                    std::vector<Descriptor>* _aidl_return) override {
        _aidl_return->clear();
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus queryProcessing(const std::optional<Processing::Type>&,
                                       std::vector<Processing>* _aidl_return) override {
        _aidl_return->clear();
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus createEffect(const AudioUuid&,
                                    std::shared_ptr<IEffect>* _aidl_return) override {
        *_aidl_return = nullptr;
        return ndk::ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
    }

    ndk::ScopedAStatus destroyEffect(const std::shared_ptr<IEffect>&) override {
        return ndk::ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
    }
};

class W737StreamCommon final : public BnStreamCommon {
public:
    using CloseFn = std::function<void()>;

    explicit W737StreamCommon(CloseFn close_fn) : close_fn_(std::move(close_fn)) {}

    ndk::ScopedAStatus close() override {
        if (close_fn_) {
            close_fn_();
        }
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus prepareToClose() override { return ndk::ScopedAStatus::ok(); }

    ndk::ScopedAStatus updateHwAvSyncId(int32_t) override { return ndk::ScopedAStatus::ok(); }

    ndk::ScopedAStatus getVendorParameters(const std::vector<std::string>&,
                                           std::vector<VendorParameter>* _aidl_return) override {
        _aidl_return->clear();
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus setVendorParameters(const std::vector<VendorParameter>&, bool) override {
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus addEffect(const std::shared_ptr<IEffect>&) override {
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus removeEffect(const std::shared_ptr<IEffect>&) override {
        return ndk::ScopedAStatus::ok();
    }

private:
    CloseFn close_fn_;
};

class W737StreamWorker {
public:
    W737StreamWorker(bool is_input, int32_t sample_rate, int32_t frame_size_bytes,
                     int64_t buffer_frames, int32_t port_config_id,
                     std::function<void(int32_t)> on_close,
                     std::unique_ptr<w737::OutputPlayback> playback,
                     std::unique_ptr<w737::InputCapture> capture)
        : is_input_(is_input),
          sample_rate_(sample_rate > 0 ? sample_rate : 48000),
          frame_size_bytes_(frame_size_bytes > 0 ? frame_size_bytes : 4),
          buffer_frames_(buffer_frames > 0 ? buffer_frames : 960),
          port_config_id_(port_config_id),
          on_close_(std::move(on_close)),
          playback_(std::move(playback)),
          capture_(std::move(capture)) {}

    ~W737StreamWorker() { shutdown(); }

    bool start(StreamDescriptor* out_desc) {
        if (!cmd_mq_.init(4) || !reply_mq_.init(4)) {
            return false;
        }
        size_t data_bytes = static_cast<size_t>(buffer_frames_ * frame_size_bytes_ * 2);
        data_bytes = std::max<size_t>(data_bytes, 4096U);
        data_bytes = ((data_bytes + static_cast<size_t>(frame_size_bytes_) - 1U) /
                      static_cast<size_t>(frame_size_bytes_)) *
                     static_cast<size_t>(frame_size_bytes_);
        if (!data_mq_.init(data_bytes)) {
            return false;
        }
        if (!cmd_mq_.fillDescriptor(&out_desc->command) ||
            !reply_mq_.fillDescriptor(&out_desc->reply)) {
            return false;
        }
        MQDescriptor<int8_t, SynchronizedReadWrite> audio_desc;
        if (!data_mq_.fillDescriptor(&audio_desc)) {
            return false;
        }
        out_desc->frameSizeBytes = frame_size_bytes_;
        out_desc->bufferSizeFrames = buffer_frames_;
        out_desc->audio.set<StreamDescriptor::AudioBuffer::Tag::fmq>(std::move(audio_desc));

        worker_ = std::thread([this] {
            loop();
            if (playback_) playback_->close();
            if (capture_) capture_->close();
        });
        return true;
    }

    void shutdown() {
        bool already_stopped = stop_.exchange(true, std::memory_order_seq_cst);
        cmd_mq_.wake(kFmqNotEmpty);
        reply_mq_.wake(kFmqNotFull);
        data_mq_.wake(kFmqNotEmpty | kFmqNotFull);
        if (worker_.joinable()) {
            worker_.join();
        }
        if (!already_stopped && on_close_) {
            auto cb = std::move(on_close_);
            cb(port_config_id_);
        }
    }

private:
    void fillPositionAndReply(StreamDescriptor::Reply* reply, int32_t fmq_bytes) {
        reply->status = 0;
        reply->fmqByteCount = fmq_bytes;
        const int64_t now_ns = monotonic_now_ns();
        // Frames still queued in the PCM have not been heard yet. Never report going backwards.
        const int64_t queued = playback_ ? playback_->queued_frames() : 0;
        presented_frames_ = std::max(presented_frames_, total_frames_ - queued);
        reply->observable.frames = presented_frames_;
        reply->observable.timeNs = now_ns;
        reply->hardware.frames = presented_frames_;
        reply->hardware.timeNs = now_ns;
        reply->latencyMs = playback_ && playback_->is_open() ? playback_->latency_ms() : 20;
        reply->xrunFrames = capture_ ? capture_->take_lost_frames() : 0;
        reply->state = aidl_state();
    }

    void apply(w737::StreamCommand command) {
        if (playback_) playback_->on_command(command);
        if (capture_) capture_->on_command(command);
        state_ = w737::next_stream_state(is_input_, state_, command);
    }

    StreamDescriptor::State aidl_state() const {
        switch (state_) {
            case w737::StreamState::kStandby: return StreamDescriptor::State::STANDBY;
            case w737::StreamState::kIdle: return StreamDescriptor::State::IDLE;
            case w737::StreamState::kActive: return StreamDescriptor::State::ACTIVE;
            case w737::StreamState::kPaused: return StreamDescriptor::State::PAUSED;
            case w737::StreamState::kDraining: return StreamDescriptor::State::DRAINING;
        }
        return StreamDescriptor::State::ERROR;
    }

    // Sends frames to the speaker. Whatever the device did not take is paced like a null sink.
    void playFrames(const int8_t* data, int64_t frames) {
        const int played =
                playback_ ? playback_->write(data, static_cast<int>(frames), stop_) : 0;
        paceFrames(frames - played);
    }

    void paceFrames(int64_t frames, int64_t max_us = 40'000) {
        if (frames <= 0) {
            return;
        }
        int64_t us = (frames * 1'000'000LL) / sample_rate_;
        us = std::clamp<int64_t>(us, 1000, max_us);
        int64_t waited = 0;
        while (waited < us && !stop_.load(std::memory_order_acquire)) {
            const int64_t chunk = std::min<int64_t>(4000, us - waited);
            std::this_thread::sleep_for(std::chrono::microseconds(chunk));
            waited += chunk;
        }
    }

    void loop() {
        std::vector<int8_t> scratch;
        while (!stop_.load(std::memory_order_acquire)) {
            StreamDescriptor::Command cmd{};
            if (!cmd_mq_.readBlocking(&cmd, 1, stop_)) {
                break;
            }
            StreamDescriptor::Reply reply{};
            int32_t fmq_bytes = 0;
            using Tag = StreamDescriptor::Command::Tag;
            switch (cmd.getTag()) {
                case Tag::halReservedExit:
                    return;
                case Tag::getStatus:
                    break;
                case Tag::start:
                    apply(w737::StreamCommand::kStart);
                    break;
                case Tag::burst: {
                    const int32_t requested = std::max<int32_t>(0, cmd.get<Tag::burst>());
                    if (is_input_) {
                        const size_t avail_w = data_mq_.availableToWriteBytes();
                        size_t to_write =
                                std::min(static_cast<size_t>(requested), avail_w);
                        to_write -= (to_write % static_cast<size_t>(frame_size_bytes_));
                        if (to_write > 0) {
                            if (scratch.size() < to_write) {
                                scratch.resize(to_write);
                            }
                            // Paced by the source, or by a timer if it has no data.
                            const int64_t frames = capture_->read(
                                    scratch.data(),
                                    static_cast<int>(to_write / static_cast<size_t>(frame_size_bytes_)),
                                    stop_);
                            to_write = static_cast<size_t>(frames * frame_size_bytes_);
                            if (data_mq_.write(scratch.data(), to_write)) {
                                data_mq_.wake(kFmqNotEmpty);
                                fmq_bytes = static_cast<int32_t>(to_write);
                                total_frames_ += frames;
                            }
                        }
                    } else {
                        const size_t avail_r = data_mq_.availableToReadBytes();
                        size_t to_read =
                                requested > 0 ? std::min(static_cast<size_t>(requested), avail_r)
                                              : avail_r;
                        to_read -= (to_read % static_cast<size_t>(frame_size_bytes_));
                        if (to_read > 0) {
                            if (scratch.size() < to_read) {
                                scratch.resize(to_read);
                            }
                            if (data_mq_.read(scratch.data(), to_read)) {
                                data_mq_.wake(kFmqNotFull);
                                fmq_bytes = static_cast<int32_t>(to_read);
                                const int64_t frames =
                                        static_cast<int64_t>(to_read / static_cast<size_t>(frame_size_bytes_));
                                total_frames_ += frames;
                                playFrames(scratch.data(), frames);
                            }
                        }
                    }
                    apply(w737::StreamCommand::kBurst);
                    break;
                }
                case Tag::drain:
                    if (!is_input_) {
                        const size_t avail_r = data_mq_.availableToReadBytes();
                        if (avail_r > 0) {
                            if (scratch.size() < avail_r) {
                                scratch.resize(avail_r);
                            }
                            if (data_mq_.read(scratch.data(), avail_r)) {
                                data_mq_.wake(kFmqNotFull);
                                const int64_t frames = static_cast<int64_t>(
                                        avail_r / static_cast<size_t>(frame_size_bytes_));
                                total_frames_ += frames;
                                if (playback_) playFrames(scratch.data(), frames);
                            }
                        }
                        if (playback_) {
                            paceFrames(playback_->begin_drain(), 100'000);
                            playback_->stop();
                        }
                    }
                    apply(w737::StreamCommand::kDrain);
                    break;
                case Tag::pause:
                    apply(w737::StreamCommand::kPause);
                    break;
                case Tag::flush: {
                    const size_t avail_r = data_mq_.availableToReadBytes();
                    if (avail_r > 0) {
                        if (scratch.size() < avail_r) {
                            scratch.resize(avail_r);
                        }
                        if (data_mq_.read(scratch.data(), avail_r)) {
                            data_mq_.wake(kFmqNotFull);
                        }
                    }
                    apply(w737::StreamCommand::kFlush);
                    break;
                }
                case Tag::standby:
                    apply(w737::StreamCommand::kStandby);
                    break;
            }
            fillPositionAndReply(&reply, fmq_bytes);
            if (!reply_mq_.writeBlocking(&reply, 1, stop_)) {
                break;
            }
        }
    }

    bool is_input_;
    int32_t sample_rate_;
    int32_t frame_size_bytes_;
    int64_t buffer_frames_;
    int32_t port_config_id_;
    std::function<void(int32_t)> on_close_;

    W737Fmq<StreamDescriptor::Command> cmd_mq_;
    W737Fmq<StreamDescriptor::Reply> reply_mq_;
    W737Fmq<int8_t> data_mq_;
    std::atomic<bool> stop_{false};
    std::thread worker_;
    w737::StreamState state_ = w737::StreamState::kStandby;
    int64_t total_frames_ = 0;
    int64_t presented_frames_ = 0;
    std::unique_ptr<w737::OutputPlayback> playback_;
    std::unique_ptr<w737::InputCapture> capture_;  // set for input streams
};

int64_t monotonic_now_ms() { return monotonic_now_ns() / 1'000'000; }

double read_number(const char* property, double fallback, double low, double high) {
    char value[PROP_VALUE_MAX] = {};
    return __system_property_get(property, value) > 0 ? std::clamp(std::atof(value), low, high) : fallback;
}

// Read when the PCM opens, so the sound of the speakers can be tuned without a new image. A ceiling of 0 turns the
// protection and the gain off.
w737::SpeakerLimits speaker_limits() {
    return {read_number("debug.w737.speaker_ceiling_db", w737::kSpeakerLimits.ceiling_db, -20.0, 0.0),
            read_number("debug.w737.speaker_highpass_hz", w737::kSpeakerLimits.high_pass_hz, 0.0, 400.0),
            read_number("debug.w737.speaker_gain_db", w737::kSpeakerLimits.gain_db, 0.0, 6.0)};
}

// The speakers and the headphones, with the PCM they use
class CardPlayback final : public w737::OutputPlayback {
public:
    explicit CardPlayback(std::shared_ptr<w737::CardMixer> mixer)
        : device_(std::move(mixer)), playback_(&device_, monotonic_now_ms, w737::log_audio, speaker_limits) {}

    int write(const int8_t* data, int frames, const std::atomic<bool>& stop) override {
        return playback_.write(data, frames, stop);
    }
    int begin_drain() override { return playback_.begin_drain(); }
    int queued_frames() override { return playback_.queued_frames(); }
    int latency_ms() override { return playback_.latency_ms(); }
    void stop() override { playback_.stop(); }
    void on_command(w737::StreamCommand command) override { playback_.on_command(command); }
    void close() override { playback_.close(); }
    bool is_open() const override { return playback_.is_open(); }

private:
    w737::TinyAlsaSpeaker device_;
    w737::SpeakerPlayback playback_;
};

class W737StreamOut final : public BnStreamOut {
public:
    W737StreamOut(std::shared_ptr<W737StreamWorker> worker,
                  std::shared_ptr<IStreamCommon> common)
        : worker_(std::move(worker)), common_(std::move(common)) {}

    ~W737StreamOut() override {
        if (worker_) {
            worker_->shutdown();
        }
    }

    ndk::ScopedAStatus getStreamCommon(std::shared_ptr<IStreamCommon>* _aidl_return) override {
        *_aidl_return = common_;
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus updateMetadata(const SourceMetadata&) override {
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus updateOffloadMetadata(const AudioOffloadMetadata&) override {
        return ndk::ScopedAStatus::ok();
    }

    // Stream volume is applied in software by AudioFlinger.
    ndk::ScopedAStatus getHwVolume(std::vector<float>*) override {
        return ndk::ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
    }

    ndk::ScopedAStatus setHwVolume(const std::vector<float>&) override {
        return ndk::ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
    }

    ndk::ScopedAStatus getAudioDescriptionMixLevel(float* _aidl_return) override {
        *_aidl_return = 0.0f;
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus setAudioDescriptionMixLevel(float) override {
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus getDualMonoMode(AudioDualMonoMode* _aidl_return) override {
        *_aidl_return = AudioDualMonoMode::OFF;
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus setDualMonoMode(AudioDualMonoMode) override {
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus getRecommendedLatencyModes(
            std::vector<AudioLatencyMode>* _aidl_return) override {
        _aidl_return->assign(1, AudioLatencyMode::FREE);
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus setLatencyMode(AudioLatencyMode) override {
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus getPlaybackRateParameters(AudioPlaybackRate* _aidl_return) override {
        AudioPlaybackRate rate{};
        rate.speed = 1.0f;
        rate.pitch = 1.0f;
        *_aidl_return = rate;
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus setPlaybackRateParameters(const AudioPlaybackRate&) override {
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus selectPresentation(int32_t, int32_t) override {
        return ndk::ScopedAStatus::ok();
    }

private:
    std::shared_ptr<W737StreamWorker> worker_;
    std::shared_ptr<IStreamCommon> common_;
};

class W737StreamIn final : public BnStreamIn {
public:
    W737StreamIn(std::shared_ptr<W737StreamWorker> worker,
                 std::shared_ptr<IStreamCommon> common)
        : worker_(std::move(worker)), common_(std::move(common)) {}

    ~W737StreamIn() override {
        if (worker_) {
            worker_->shutdown();
        }
    }

    ndk::ScopedAStatus getStreamCommon(std::shared_ptr<IStreamCommon>* _aidl_return) override {
        *_aidl_return = common_;
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus getActiveMicrophones(
            std::vector<MicrophoneDynamicInfo>* _aidl_return) override {
        _aidl_return->clear();
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus getMicrophoneDirection(
            IStreamIn::MicrophoneDirection* _aidl_return) override {
        *_aidl_return = IStreamIn::MicrophoneDirection::UNSPECIFIED;
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus setMicrophoneDirection(IStreamIn::MicrophoneDirection) override {
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus getMicrophoneFieldDimension(float* _aidl_return) override {
        *_aidl_return = 0.0f;
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus setMicrophoneFieldDimension(float) override {
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus updateMetadata(const SinkMetadata&) override {
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus getHwGain(std::vector<float>* _aidl_return) override {
        _aidl_return->assign(1, 1.0f);
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus setHwGain(const std::vector<float>&) override {
        return ndk::ScopedAStatus::ok();
    }

private:
    std::shared_ptr<W737StreamWorker> worker_;
    std::shared_ptr<IStreamCommon> common_;
};

AudioFormatDescription make_pcm16_format() {
    AudioFormatDescription fmt{};
    fmt.type = AudioFormatType::PCM;
    fmt.pcm = PcmType::INT_16_BIT;
    return fmt;
}

// The only format used on both PCMs. AudioFlinger resamples and downmixes for clients that record in
// mono or at another rate, so inputs must not offer anything else either.
AudioProfile make_pcm_profile() {
    AudioProfile prof{};
    prof.format = make_pcm16_format();
    prof.channelMasks.push_back(AudioChannelLayout::make<AudioChannelLayout::Tag::layoutMask>(
            AudioChannelLayout::LAYOUT_STEREO));
    prof.sampleRates = {w737::kPlaybackRate};
    return prof;
}

struct StreamRegistry {
    std::mutex mu;
    std::unordered_map<int32_t, std::weak_ptr<W737StreamWorker>> streams;
};

class W737Module : public BnModule {
public:
    W737Module()
        : card_mixer_(std::make_shared<w737::CardMixer>()),
          mic_(std::make_shared<w737::MicCapture>(std::make_unique<w737::TinyAlsaMic>(card_mixer_),
                                                  w737::log_audio)) {
        // Calls through a Bluetooth headset: a test, off by default (common/w737_sco.h)
        char value[PROP_VALUE_MAX] = {};
        if (__system_property_get("persist.vendor.w737.bt_call", value) > 0 && value[0] == '1') {
            const bool keep = __system_property_get("persist.vendor.w737.bt_call_keep", value) > 0 && value[0] == '1';
            sco_ = std::make_shared<w737::ScoRoute>(w737::log_audio, keep);
        }
        initTopology();
    }

    ndk::ScopedAStatus setModuleDebug(const ModuleDebug&) override {
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus getTelephony(std::shared_ptr<ITelephony>* _aidl_return) override {
        *_aidl_return = nullptr;
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus getBluetooth(std::shared_ptr<IBluetooth>* _aidl_return) override {
        *_aidl_return = nullptr;
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus getBluetoothA2dp(std::shared_ptr<IBluetoothA2dp>* _aidl_return) override {
        *_aidl_return = nullptr;
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus getBluetoothLe(std::shared_ptr<IBluetoothLe>* _aidl_return) override {
        *_aidl_return = nullptr;
        return ndk::ScopedAStatus::ok();
    }

    // Something was plugged into the 3.5 mm jack. Follows Module.cpp of the AOSP example HAL: the new
    // port is a copy of the template with its own ID, and gets a copy of the template's route.
    ndk::ScopedAStatus connectExternalDevice(const AudioPort& in_templateIdAndAdditionalData,
                                             AudioPort* _aidl_return) override {
        std::lock_guard<std::mutex> lk(mu_);
        const int32_t template_id = in_templateIdAndAdditionalData.id;
        const auto it = std::find_if(ports_.begin(), ports_.end(),
                                     [&](const AudioPort& p) { return p.id == template_id; });
        if (it == ports_.end() || !connected_ports_.can_connect(template_id) ||
            in_templateIdAndAdditionalData.ext.getTag() != AudioPortExt::Tag::device) {
            return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
        }
        AudioPort port = *it;
        port.id = next_id_++;
        port.ext.get<AudioPortExt::Tag::device>().device.address =
                in_templateIdAndAdditionalData.ext.get<AudioPortExt::Tag::device>().device.address;
        connected_ports_.connect(template_id, port.id);
        onConnectedLocked(&port);
        ports_.push_back(port);
        std::vector<AudioRoute> added;
        for (AudioRoute& route : routes_) {
            if (route.sinkPortId != template_id) {  // an input device is a source
                std::vector<int32_t>& sources = route.sourcePortIds;
                if (std::find(sources.begin(), sources.end(), template_id) != sources.end()) sources.push_back(port.id);
                continue;
            }
            added.push_back(route);
            added.back().sinkPortId = port.id;
        }
        routes_.insert(routes_.end(), added.begin(), added.end());
        w737::log_audio(port.name + " connected, port " + std::to_string(port.id));
        *_aidl_return = port;
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus disconnectExternalDevice(int32_t in_portId) override {
        std::lock_guard<std::mutex> lk(mu_);
        if (!connected_ports_.disconnect(in_portId)) {
            return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
        }
        // The framework releases patches and configs first. Drop any that are left, because nothing
        // could ever remove them afterwards.
        std::vector<int32_t> configs;
        for (const AudioPortConfig& c : port_configs_) {
            if (c.portId == in_portId) configs.push_back(c.id);
        }
        const auto is_config = [&](int32_t id) { return std::find(configs.begin(), configs.end(), id) != configs.end(); };
        const auto uses_port = [&](const AudioPatch& p) {
            return std::any_of(p.sinkPortConfigIds.begin(), p.sinkPortConfigIds.end(), is_config) ||
                   std::any_of(p.sourcePortConfigIds.begin(), p.sourcePortConfigIds.end(), is_config);
        };
        patches_.erase(std::remove_if(patches_.begin(), patches_.end(), uses_port), patches_.end());
        port_configs_.erase(std::remove_if(port_configs_.begin(), port_configs_.end(),
                                           [&](const AudioPortConfig& c) { return c.portId == in_portId; }),
                            port_configs_.end());
        routes_.erase(std::remove_if(routes_.begin(), routes_.end(),
                                     [&](const AudioRoute& r) { return r.sinkPortId == in_portId; }),
                      routes_.end());
        for (AudioRoute& r : routes_) {
            r.sourcePortIds.erase(std::remove(r.sourcePortIds.begin(), r.sourcePortIds.end(), in_portId),
                                  r.sourcePortIds.end());
        }
        ports_.erase(std::remove_if(ports_.begin(), ports_.end(),
                                    [&](const AudioPort& p) { return p.id == in_portId; }),
                     ports_.end());
        onDisconnectedLocked();
        // The output does not change here: the framework sends a new patch for whatever plays next.
        w737::log_audio("port " + std::to_string(in_portId) + " disconnected");
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus prepareToDisconnectExternalDevice(int32_t in_portId) override {
        std::lock_guard<std::mutex> lk(mu_);
        return connected_ports_.is_connected(in_portId)
                       ? ndk::ScopedAStatus::ok()
                       : ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
    }

    ndk::ScopedAStatus getAudioPatches(std::vector<AudioPatch>* _aidl_return) override {
        std::lock_guard<std::mutex> lk(mu_);
        *_aidl_return = patches_;
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus getAudioPort(int32_t in_portId, AudioPort* _aidl_return) override {
        std::lock_guard<std::mutex> lk(mu_);
        for (const auto& p : ports_) {
            if (p.id == in_portId) {
                *_aidl_return = p;
                return ndk::ScopedAStatus::ok();
            }
        }
        return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
    }

    ndk::ScopedAStatus getAudioPortConfigs(std::vector<AudioPortConfig>* _aidl_return) override {
        std::lock_guard<std::mutex> lk(mu_);
        *_aidl_return = port_configs_;
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus getAudioPorts(std::vector<AudioPort>* _aidl_return) override {
        std::lock_guard<std::mutex> lk(mu_);
        *_aidl_return = ports_;
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus getAudioRoutes(std::vector<AudioRoute>* _aidl_return) override {
        std::lock_guard<std::mutex> lk(mu_);
        *_aidl_return = routes_;
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus getAudioRoutesForAudioPort(int32_t in_portId,
                                                  std::vector<AudioRoute>* _aidl_return) override {
        std::lock_guard<std::mutex> lk(mu_);
        _aidl_return->clear();
        for (const auto& r : routes_) {
            if (r.sinkPortId == in_portId ||
                std::find(r.sourcePortIds.begin(), r.sourcePortIds.end(), in_portId) !=
                        r.sourcePortIds.end()) {
                _aidl_return->push_back(r);
            }
        }
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus setAudioPortConfig(const AudioPortConfig& in_requested,
                                          AudioPortConfig* out_suggested,
                                          bool* _aidl_return) override {
        std::lock_guard<std::mutex> lk(mu_);
        auto existing = port_configs_.end();
        if (in_requested.id != 0) {
            existing = std::find_if(port_configs_.begin(), port_configs_.end(),
                                    [&](const AudioPortConfig& c) { return c.id == in_requested.id; });
            if (existing == port_configs_.end()) {
                return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
            }
        }

        const int32_t port_id = existing != port_configs_.end() ? existing->portId : in_requested.portId;
        auto port_it = std::find_if(ports_.begin(), ports_.end(),
                                    [&](const AudioPort& p) { return p.id == port_id; });
        if (port_it == ports_.end()) {
            return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
        }

        const StreamFormat wanted = streamFormatLocked();
        const std::vector<int32_t> rates = ratesLocked(*port_it);
        AudioPortConfig base{};
        if (existing != port_configs_.end()) {
            base = *existing;
        } else {
            base.portId = port_it->id;
            base.sampleRate = Int{.value = rates.front()};
            base.channelMask = AudioChannelLayout::make<AudioChannelLayout::Tag::layoutMask>(
                    AudioChannelLayout::LAYOUT_STEREO);
            base.format = wanted.format;
            base.flags = port_it->flags;
            if (port_it->ext.getTag() == AudioPortExt::Tag::device) {
                AudioPortDeviceExt dext = port_it->ext.get<AudioPortExt::Tag::device>();
                dext.flags = 0;
                base.ext.set<AudioPortExt::Tag::device>(dext);
            } else {
                AudioPortMixExt mext{};
                mext.usecase.set<AudioPortMixExtUseCase::Tag::unspecified>(false);
                base.ext.set<AudioPortExt::Tag::mix>(mext);
            }
        }

        bool valid = true;
        bool full = true;
        if (in_requested.flags.has_value()) {
            if (*in_requested.flags != port_it->flags) {
                valid = false;
            }
        } else {
            full = false;
        }
        if (in_requested.format.has_value()) {
            if (in_requested.format->type == wanted.format.type &&
                in_requested.format->pcm == wanted.format.pcm) {
                base.format = in_requested.format;
            } else {
                valid = false;
            }
        } else {
            full = false;
        }
        if (in_requested.sampleRate.has_value()) {
            static_assert(w737::kPlaybackRate == w737::kCaptureRate);
            if (std::find(rates.begin(), rates.end(), in_requested.sampleRate->value) != rates.end()) {
                base.sampleRate = in_requested.sampleRate;
            } else {
                valid = false;
            }
        } else {
            full = false;
        }
        if (in_requested.channelMask.has_value()) {
            if (in_requested.channelMask->getTag() == AudioChannelLayout::Tag::layoutMask) {
                const int lm = in_requested.channelMask->get<AudioChannelLayout::Tag::layoutMask>();
                if (lm == AudioChannelLayout::LAYOUT_STEREO) {
                    base.channelMask = in_requested.channelMask;
                } else {
                    valid = false;
                }
            } else {
                valid = false;
            }
        } else {
            full = false;
        }
        if (in_requested.ext.getTag() != AudioPortExt::Tag::unspecified) {
            base.ext = in_requested.ext;
        }

        if (valid && full) {
            if (existing != port_configs_.end()) {
                *existing = base;
            } else {
                base.id = next_id_++;
                port_configs_.push_back(base);
            }
            *out_suggested = base;
            *_aidl_return = true;
        } else {
            *out_suggested = base;
            *_aidl_return = false;
        }
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus resetAudioPortConfig(int32_t in_portConfigId) override {
        std::lock_guard<std::mutex> lk(mu_);
        port_configs_.erase(
                std::remove_if(port_configs_.begin(), port_configs_.end(),
                               [&](const AudioPortConfig& c) { return c.id == in_portConfigId; }),
                port_configs_.end());
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus setAudioPatch(const AudioPatch& in_requested,
                                     AudioPatch* _aidl_return) override {
        std::lock_guard<std::mutex> lk(mu_);
        if (in_requested.sourcePortConfigIds.empty() || in_requested.sinkPortConfigIds.empty()) {
            return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
        }
        if (!patchAllowedLocked(in_requested)) {
            return ndk::ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
        }
        const StreamFormat format = patchFormatLocked(in_requested);
        AudioPatch patch = in_requested;
        if (patch.id != 0) {
            auto it = std::find_if(patches_.begin(), patches_.end(),
                                   [&](const AudioPatch& p) { return p.id == patch.id; });
            if (it == patches_.end()) {
                return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
            }
            if (patch.minimumStreamBufferSizeFrames <= 0) {
                patch.minimumStreamBufferSizeFrames = format.period_frames;
            }
            if (patch.latenciesMs.empty()) {
                patch.latenciesMs.assign(patch.sinkPortConfigIds.size(), format.latency_ms);
            }
            *it = patch;
            selectOutputLocked(patch);
            *_aidl_return = patch;
            return ndk::ScopedAStatus::ok();
        }
        patch.id = next_id_++;
        if (patch.minimumStreamBufferSizeFrames <= 0) {
            patch.minimumStreamBufferSizeFrames = format.period_frames;
        }
        if (patch.latenciesMs.empty()) {
            patch.latenciesMs.assign(patch.sinkPortConfigIds.size(), format.latency_ms);
        }
        patches_.push_back(patch);
        selectOutputLocked(patch);
        *_aidl_return = patch;
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus resetAudioPatch(int32_t in_patchId) override {
        std::lock_guard<std::mutex> lk(mu_);
        patches_.erase(std::remove_if(patches_.begin(), patches_.end(),
                                      [&](const AudioPatch& p) { return p.id == in_patchId; }),
                       patches_.end());
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus openInputStream(const IModule::OpenInputStreamArguments& in_args,
                                       IModule::OpenInputStreamReturn* _aidl_return) override {
        AudioPortConfig cfg{};
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (!findConfigLocked(in_args.portConfigId, &cfg)) {
                return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
            }
        }
        const int32_t sr = cfg.sampleRate.has_value() ? cfg.sampleRate->value : 48000;
        const int32_t frame_bytes = compute_channel_count(cfg.channelMask) * compute_pcm_bytes(cfg.format);
        if (sr != w737::kCaptureRate || frame_bytes != w737::kCaptureFrameBytes) {
            return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
        }
        std::unique_ptr<w737::InputCapture> capture = std::make_unique<w737::MicStream>(mic_);
        if (sco_) capture = std::make_unique<w737::ScoCapture>(std::move(capture), sco_);
        return startInput(in_args, sr, frame_bytes, std::move(capture), _aidl_return);
    }

    ndk::ScopedAStatus openOutputStream(const IModule::OpenOutputStreamArguments& in_args,
                                        IModule::OpenOutputStreamReturn* _aidl_return) override {
        AudioPortConfig cfg{};
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (!findConfigLocked(in_args.portConfigId, &cfg)) {
                return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
            }
        }
        const int32_t sr = cfg.sampleRate.has_value() ? cfg.sampleRate->value : 48000;
        const int32_t frame_bytes = compute_channel_count(cfg.channelMask) * compute_pcm_bytes(cfg.format);
        if (sr != w737::kPlaybackRate || frame_bytes != w737::kPlaybackFrameBytes) {
            return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
        }
        std::unique_ptr<w737::OutputPlayback> playback = std::make_unique<CardPlayback>(card_mixer_);
        if (sco_) playback = std::make_unique<w737::ScoPlayback>(std::move(playback), sco_);
        return startOutput(in_args, sr, frame_bytes, std::move(playback), _aidl_return);
    }

    ndk::ScopedAStatus getSupportedPlaybackRateFactors(
            IModule::SupportedPlaybackRateFactors* _aidl_return) override {
        _aidl_return->minSpeed = 1.0f;
        _aidl_return->maxSpeed = 1.0f;
        _aidl_return->minPitch = 1.0f;
        _aidl_return->maxPitch = 1.0f;
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus getMasterMute(bool* _aidl_return) override {
        std::lock_guard<std::mutex> lk(mu_);
        *_aidl_return = master_mute_;
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus setMasterMute(bool in_mute) override {
        std::lock_guard<std::mutex> lk(mu_);
        master_mute_ = in_mute;
        card_mixer_->set_master_mute(in_mute);
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus getMasterVolume(float* _aidl_return) override {
        std::lock_guard<std::mutex> lk(mu_);
        *_aidl_return = master_volume_;
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus setMasterVolume(float in_volume) override {
        std::lock_guard<std::mutex> lk(mu_);
        master_volume_ = std::clamp(in_volume, 0.0f, 1.0f);
        card_mixer_->set_master_volume(master_volume_);
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus getMicMute(bool* _aidl_return) override {
        std::lock_guard<std::mutex> lk(mu_);
        *_aidl_return = mic_mute_;
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus setMicMute(bool in_mute) override {
        std::lock_guard<std::mutex> lk(mu_);
        mic_mute_ = in_mute;
        mic_->set_mute(in_mute);
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus getMicrophones(std::vector<MicrophoneInfo>* _aidl_return) override {
        _aidl_return->clear();
        MicrophoneInfo mic{};
        mic.id = "builtin_mic";
        mic.device.type.type = AudioDeviceType::IN_MICROPHONE;
        mic.device.address.set<AudioDeviceAddress::Tag::id>("bottom");
        mic.location = MicrophoneInfo::Location::MAINBODY;
        mic.directionality = MicrophoneInfo::Directionality::OMNI;
        _aidl_return->push_back(std::move(mic));
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus updateAudioMode(AudioMode) override { return ndk::ScopedAStatus::ok(); }
    ndk::ScopedAStatus updateScreenRotation(IModule::ScreenRotation) override {
        return ndk::ScopedAStatus::ok();
    }
    ndk::ScopedAStatus updateScreenState(bool) override { return ndk::ScopedAStatus::ok(); }

    ndk::ScopedAStatus getSoundDose(std::shared_ptr<ISoundDose>* _aidl_return) override {
        *_aidl_return = nullptr;
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus generateHwAvSyncId(int32_t* _aidl_return) override {
        std::lock_guard<std::mutex> lk(mu_);
        *_aidl_return = next_id_++;
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus getVendorParameters(const std::vector<std::string>&,
                                           std::vector<VendorParameter>* _aidl_return) override {
        _aidl_return->clear();
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus setVendorParameters(const std::vector<VendorParameter>&, bool) override {
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus addDeviceEffect(int32_t, const std::shared_ptr<IEffect>&) override {
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus removeDeviceEffect(int32_t, const std::shared_ptr<IEffect>&) override {
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus getMmapPolicyInfos(AudioMMapPolicyType,
                                          std::vector<AudioMMapPolicyInfo>* _aidl_return) override {
        _aidl_return->clear();
        AudioMMapPolicyInfo info{};
        info.device.type.type = AudioDeviceType::OUT_SPEAKER;
        info.mmapPolicy = AudioMMapPolicy::NEVER;
        _aidl_return->push_back(std::move(info));
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus supportsVariableLatency(bool* _aidl_return) override {
        *_aidl_return = false;
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus getAAudioMixerBurstCount(int32_t* _aidl_return) override {
        *_aidl_return = IModule::DEFAULT_AAUDIO_MIXER_BURST_COUNT;
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus getAAudioHardwareBurstMinUsec(int32_t* _aidl_return) override {
        *_aidl_return = IModule::DEFAULT_AAUDIO_HARDWARE_BURST_MIN_DURATION_US;
        return ndk::ScopedAStatus::ok();
    }

protected:
    // For modules without the sound card; they fill in their own ports.
    struct NoCard {};
    explicit W737Module(NoCard) {}

    // The one format that streams of this module use at the moment
    struct StreamFormat {
        int32_t rate = w737::kPlaybackRate;
        AudioFormatDescription format = make_pcm16_format();
        int32_t period_frames = w737::kPlaybackPeriodFrames;
        int32_t latency_ms = 20;
    };
    virtual StreamFormat streamFormatLocked() const { return {}; }
    // The sample rates that a port takes; the first one is the default.
    virtual std::vector<int32_t> ratesLocked(const AudioPort&) const { return {streamFormatLocked().rate}; }
    virtual bool patchAllowedLocked(const AudioPatch&) const { return true; }
    // Period and delay of the streams of a patch
    virtual StreamFormat patchFormatLocked(const AudioPatch&) const { return streamFormatLocked(); }
    // The new port of a connected device, before anybody sees it
    virtual void onConnectedLocked(AudioPort*) {}
    virtual void onDisconnectedLocked() {}

    // Starts the worker of an output stream and makes its binder objects.
    ndk::ScopedAStatus startOutput(const IModule::OpenOutputStreamArguments& in_args, int32_t rate,
                                   int32_t frame_bytes, std::unique_ptr<w737::OutputPlayback> playback,
                                   IModule::OpenOutputStreamReturn* _aidl_return) {
        std::weak_ptr<StreamRegistry> weak_reg = stream_registry_;
        auto worker = std::make_shared<W737StreamWorker>(
                false, rate, frame_bytes, in_args.bufferSizeFrames, in_args.portConfigId,
                [weak_reg](int32_t pcid) {
                    if (auto reg = weak_reg.lock()) {
                        std::lock_guard<std::mutex> lk(reg->mu);
                        reg->streams.erase(pcid);
                    }
                },
                std::move(playback), nullptr);
        if (!worker->start(&_aidl_return->desc)) {
            return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_STATE);
        }
        auto common = ndk::SharedRefBase::make<W737StreamCommon>([worker]() { worker->shutdown(); });
        auto stream = ndk::SharedRefBase::make<W737StreamOut>(worker, common);
        {
            std::lock_guard<std::mutex> lk(stream_registry_->mu);
            stream_registry_->streams[in_args.portConfigId] = worker;
        }
        _aidl_return->stream = std::move(stream);
        return ndk::ScopedAStatus::ok();
    }

    // The same for an input stream
    ndk::ScopedAStatus startInput(const IModule::OpenInputStreamArguments& in_args, int32_t rate, int32_t frame_bytes,
                                  std::unique_ptr<w737::InputCapture> capture,
                                  IModule::OpenInputStreamReturn* _aidl_return) {
        std::weak_ptr<StreamRegistry> weak_reg = stream_registry_;
        auto worker = std::make_shared<W737StreamWorker>(
                true, rate, frame_bytes, in_args.bufferSizeFrames, in_args.portConfigId,
                [weak_reg](int32_t pcid) {
                    if (auto reg = weak_reg.lock()) {
                        std::lock_guard<std::mutex> lk(reg->mu);
                        reg->streams.erase(pcid);
                    }
                },
                nullptr, std::move(capture));
        if (!worker->start(&_aidl_return->desc)) {
            return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_STATE);
        }
        auto common = ndk::SharedRefBase::make<W737StreamCommon>([worker]() { worker->shutdown(); });
        auto stream = ndk::SharedRefBase::make<W737StreamIn>(worker, common);
        {
            std::lock_guard<std::mutex> lk(stream_registry_->mu);
            stream_registry_->streams[in_args.portConfigId] = worker;
        }
        _aidl_return->stream = std::move(stream);
        return ndk::ScopedAStatus::ok();
    }

    bool findConfigLocked(int32_t id, AudioPortConfig* out) const {
        for (const auto& c : port_configs_) {
            if (c.id == id) {
                *out = c;
                return true;
            }
        }
        return false;
    }

    // Follows the sinks of a playback patch. Patches of the microphone have no such sink.
    virtual void selectOutputLocked(const AudioPatch& patch) {
        if (sco_) {
            for (const auto& [ids, on_headset] : {std::pair{&patch.sinkPortConfigIds, &sco_->output},
                                                  std::pair{&patch.sourcePortConfigIds, &sco_->input}}) {
                for (const int32_t id : *ids) {
                    AudioPortConfig config{};
                    if (!findConfigLocked(id, &config)) continue;
                    const auto port = std::find_if(ports_.begin(), ports_.end(),
                                                   [&](const AudioPort& p) { return p.id == config.portId; });
                    if (port == ports_.end() || port->ext.getTag() != AudioPortExt::Tag::device) continue;
                    *on_headset = port->ext.get<AudioPortExt::Tag::device>().device.type.connection ==
                                  AudioDeviceDescription::CONNECTION_BT_SCO;
                }
            }
        }
        bool speaker = false;
        bool wired = false;
        for (const int32_t id : patch.sinkPortConfigIds) {
            AudioPortConfig config{};
            if (!findConfigLocked(id, &config)) continue;
            const auto port = std::find_if(ports_.begin(), ports_.end(),
                                           [&](const AudioPort& p) { return p.id == config.portId; });
            if (port == ports_.end() || port->ext.getTag() != AudioPortExt::Tag::device) continue;
            const AudioDeviceType type = port->ext.get<AudioPortExt::Tag::device>().device.type.type;
            if (port->ext.get<AudioPortExt::Tag::device>().device.type.connection ==
                AudioDeviceDescription::CONNECTION_BT_SCO) {
                continue;  // no sound path: the output stays as it is
            }
            speaker |= type == AudioDeviceType::OUT_SPEAKER;
            wired |= type == AudioDeviceType::OUT_HEADPHONE || type == AudioDeviceType::OUT_HEADSET;
        }
        if (const auto route = w737::choose_output(speaker, wired)) card_mixer_->select_output(*route);
    }

    void initTopology() {
        // Port 1: Speaker output device
        AudioPort speaker{};
        speaker.id = next_id_++;
        speaker.name = "Speaker";
        speaker.flags = AudioIoFlags::make<AudioIoFlags::Tag::output>(0);
        AudioPortDeviceExt spk_ext{};
        spk_ext.device.type.type = AudioDeviceType::OUT_SPEAKER;
        spk_ext.flags = 1 << AudioPortDeviceExt::FLAG_INDEX_DEFAULT_DEVICE;
        speaker.ext.set<AudioPortExt::Tag::device>(spk_ext);
        ports_.push_back(speaker);

        // Port 2: Built-In Mic input device
        AudioPort mic{};
        mic.id = next_id_++;
        mic.name = "Built-In Mic";
        mic.flags = AudioIoFlags::make<AudioIoFlags::Tag::input>(0);
        AudioPortDeviceExt mic_ext{};
        mic_ext.device.type.type = AudioDeviceType::IN_MICROPHONE;
        mic_ext.device.address.set<AudioDeviceAddress::Tag::id>("bottom");
        mic_ext.flags = 1 << AudioPortDeviceExt::FLAG_INDEX_DEFAULT_DEVICE;
        mic.ext.set<AudioPortExt::Tag::device>(mic_ext);
        ports_.push_back(mic);

        // Port 3: primary output mix port
        AudioPort prim_out{};
        prim_out.id = next_id_++;
        prim_out.name = "primary output";
        prim_out.profiles.push_back(make_pcm_profile());
        prim_out.flags = AudioIoFlags::make<AudioIoFlags::Tag::output>(
                1 << static_cast<int32_t>(AudioOutputFlags::PRIMARY));
        AudioPortMixExt out_mix{};
        out_mix.usecase.set<AudioPortMixExtUseCase::Tag::unspecified>(false);
        // The speaker PCM has a single subdevice.
        out_mix.maxOpenStreamCount = 1;
        out_mix.maxActiveStreamCount = 1;
        prim_out.ext.set<AudioPortExt::Tag::mix>(out_mix);
        ports_.push_back(prim_out);

        // Port 4: primary input mix port
        AudioPort prim_in{};
        prim_in.id = next_id_++;
        prim_in.name = "primary input";
        prim_in.profiles.push_back(make_pcm_profile());
        prim_in.flags = AudioIoFlags::make<AudioIoFlags::Tag::input>(0);
        AudioPortMixExt in_mix{};
        in_mix.usecase.set<AudioPortMixExtUseCase::Tag::unspecified>(false);
        // The capture PCM has a single subdevice too.
        in_mix.maxOpenStreamCount = 1;
        in_mix.maxActiveStreamCount = 1;
        prim_in.ext.set<AudioPortExt::Tag::mix>(in_mix);
        ports_.push_back(prim_in);

        // Routes
        AudioRoute route_out{};
        route_out.sourcePortIds = {prim_out.id};
        route_out.sinkPortId = speaker.id;
        routes_.push_back(route_out);

        // Ports 5 and 6: templates for the 3.5 mm jack. A headset still records with the built-in
        // microphones, so there is no input port for it.
        for (const auto& [name, type] : {std::pair{"Wired Headphones", AudioDeviceType::OUT_HEADPHONE},
                                         std::pair{"Wired Headset", AudioDeviceType::OUT_HEADSET}}) {
            AudioPort jack{};
            jack.id = next_id_++;
            jack.name = name;
            jack.flags = AudioIoFlags::make<AudioIoFlags::Tag::output>(0);
            AudioPortDeviceExt jack_ext{};
            jack_ext.device.type.type = type;
            jack_ext.device.type.connection = AudioDeviceDescription::CONNECTION_ANALOG;
            jack.ext.set<AudioPortExt::Tag::device>(jack_ext);
            ports_.push_back(jack);
            connected_ports_.add_template(jack.id);
            AudioRoute route{};
            route.sourcePortIds = {prim_out.id};
            route.sinkPortId = jack.id;
            routes_.push_back(route);
        }

        // Templates for the call channel (SCO) of Bluetooth headsets. There is no sound path for it, and HFP is turned
        // off (see w737-bluetooth.rc). The ports must exist all the same: the GSI's audio policy looks for "SCO", then
        // "SCO headset", then "SCO" again, and so on until audioserver has no stack left, if no module has them.
        for (const auto& [name, type] : {std::pair{"BT SCO", AudioDeviceType::OUT_DEVICE},
                                         std::pair{"BT SCO Headset", AudioDeviceType::OUT_HEADSET},
                                         std::pair{"BT SCO Car Kit", AudioDeviceType::OUT_CARKIT}}) {
            AudioPort sco{};
            sco.id = next_id_++;
            sco.name = name;
            sco.flags = AudioIoFlags::make<AudioIoFlags::Tag::output>(0);
            AudioPortDeviceExt sco_ext{};
            sco_ext.device.type.type = type;
            sco_ext.device.type.connection = AudioDeviceDescription::CONNECTION_BT_SCO;
            sco.ext.set<AudioPortExt::Tag::device>(sco_ext);
            ports_.push_back(sco);
            connected_ports_.add_template(sco.id);
            AudioRoute route{};
            route.sourcePortIds = {prim_out.id};
            route.sinkPortId = sco.id;
            routes_.push_back(route);
        }

        AudioRoute route_in{};
        route_in.sourcePortIds = {mic.id};
        if (sco_) {
            AudioPort headset{};
            headset.id = next_id_++;
            headset.name = "BT SCO Headset Mic";
            headset.flags = AudioIoFlags::make<AudioIoFlags::Tag::input>(0);
            AudioPortDeviceExt headset_ext{};
            headset_ext.device.type.type = AudioDeviceType::IN_HEADSET;
            headset_ext.device.type.connection = AudioDeviceDescription::CONNECTION_BT_SCO;
            headset.ext.set<AudioPortExt::Tag::device>(headset_ext);
            ports_.push_back(headset);
            connected_ports_.add_template(headset.id);
            route_in.sourcePortIds.push_back(headset.id);
        }
        route_in.sinkPortId = prim_in.id;
        routes_.push_back(route_in);

        // Initial device configs
        AudioPortConfig spk_cfg{};
        spk_cfg.id = next_id_++;
        spk_cfg.portId = speaker.id;
        spk_cfg.sampleRate = Int{.value = 48000};
        spk_cfg.channelMask = AudioChannelLayout::make<AudioChannelLayout::Tag::layoutMask>(
                AudioChannelLayout::LAYOUT_STEREO);
        spk_cfg.format = make_pcm16_format();
        spk_cfg.flags = speaker.flags;
        AudioPortDeviceExt spk_cfg_ext = spk_ext;
        spk_cfg_ext.flags = 0;
        spk_cfg.ext.set<AudioPortExt::Tag::device>(spk_cfg_ext);
        port_configs_.push_back(spk_cfg);

        AudioPortConfig mic_cfg{};
        mic_cfg.id = next_id_++;
        mic_cfg.portId = mic.id;
        mic_cfg.sampleRate = Int{.value = 48000};
        mic_cfg.channelMask = AudioChannelLayout::make<AudioChannelLayout::Tag::layoutMask>(
                AudioChannelLayout::LAYOUT_STEREO);
        mic_cfg.format = make_pcm16_format();
        mic_cfg.flags = mic.flags;
        AudioPortDeviceExt mic_cfg_ext = mic_ext;
        mic_cfg_ext.flags = 0;
        mic_cfg.ext.set<AudioPortExt::Tag::device>(mic_cfg_ext);
        port_configs_.push_back(mic_cfg);
    }

    std::mutex mu_;
    int32_t next_id_ = 1;
    bool master_mute_ = false;
    bool mic_mute_ = false;
    float master_volume_ = 1.0f;
    std::vector<AudioPort> ports_;
    std::vector<AudioRoute> routes_;
    w737::ConnectedPorts connected_ports_;
    std::vector<AudioPortConfig> port_configs_;
    std::vector<AudioPatch> patches_;
    std::shared_ptr<w737::CardMixer> card_mixer_;  // nullptr without the sound card
    std::shared_ptr<w737::MicCapture> mic_;
    std::shared_ptr<w737::ScoRoute> sco_;  // nullptr: no calls through a Bluetooth headset
    std::shared_ptr<StreamRegistry> stream_registry_ = std::make_shared<StreamRegistry>();
};

// What the modules without the sound card have in common
class W737SoftwareModule : public W737Module {
public:
    // The mixer of audioserver does these.
    ndk::ScopedAStatus getMasterMute(bool*) override { return unsupported(); }
    ndk::ScopedAStatus setMasterMute(bool) override { return unsupported(); }
    ndk::ScopedAStatus getMasterVolume(float*) override { return unsupported(); }
    ndk::ScopedAStatus setMasterVolume(float) override { return unsupported(); }
    ndk::ScopedAStatus getMicMute(bool*) override { return unsupported(); }
    ndk::ScopedAStatus setMicMute(bool) override { return unsupported(); }
    ndk::ScopedAStatus getMicrophones(std::vector<MicrophoneInfo>* _aidl_return) override {
        _aidl_return->clear();
        return ndk::ScopedAStatus::ok();
    }
    ndk::ScopedAStatus getMmapPolicyInfos(AudioMMapPolicyType,
                                          std::vector<AudioMMapPolicyInfo>* _aidl_return) override {
        _aidl_return->clear();
        return ndk::ScopedAStatus::ok();
    }

protected:
    W737SoftwareModule() : W737Module(NoCard{}) {}

    static ndk::ScopedAStatus unsupported() {
        return ndk::ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
    }
};

// The framework turns A2DP off while a call uses the headphones.
class W737BluetoothA2dp final : public BnBluetoothA2dp {
public:
    explicit W737BluetoothA2dp(std::shared_ptr<w737::BtSession> session) : session_(std::move(session)) {}

    ndk::ScopedAStatus isEnabled(bool* _aidl_return) override {
        *_aidl_return = session_->enabled();
        return ndk::ScopedAStatus::ok();
    }
    ndk::ScopedAStatus setEnabled(bool in_enabled) override {
        session_->set_enabled(in_enabled);
        return ndk::ScopedAStatus::ok();
    }
    ndk::ScopedAStatus supportsOffloadReconfiguration(bool* _aidl_return) override {
        *_aidl_return = false;
        return ndk::ScopedAStatus::ok();
    }
    ndk::ScopedAStatus reconfigureOffload(const std::vector<VendorParameter>&) override {
        return ndk::ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
    }

private:
    const std::shared_ptr<w737::BtSession> session_;
};

// The module "bluetooth": headphones and speakers over A2DP. The ports follow the AOSP example HAL. The format of a
// stream is the one that the Bluetooth stack chose for the codec, so it is known only while a device is connected.
class W737BluetoothModule final : public W737SoftwareModule {
public:
    explicit W737BluetoothModule(std::shared_ptr<w737::BtSession> session)
        : session_(std::move(session)),
          a2dp_(ndk::SharedRefBase::make<W737BluetoothA2dp>(session_)) {
        AIBinder_markVintfStability(a2dp_->asBinder().get());

        AudioPort mix{};
        mix.id = mix_port_id_ = next_id_++;
        mix.name = "a2dp output";
        mix.flags = AudioIoFlags::make<AudioIoFlags::Tag::output>(0);
        AudioPortMixExt mix_ext{};
        mix_ext.usecase.set<AudioPortMixExtUseCase::Tag::unspecified>(false);
        mix_ext.maxOpenStreamCount = 1;
        mix_ext.maxActiveStreamCount = 1;
        mix.ext.set<AudioPortExt::Tag::mix>(mix_ext);
        ports_.push_back(mix);  // without profiles, which means dynamic

        for (const auto& [name, type] : {std::pair{"BT A2DP Out", AudioDeviceType::OUT_DEVICE},
                                         std::pair{"BT A2DP Headphones", AudioDeviceType::OUT_HEADPHONE},
                                         std::pair{"BT A2DP Speaker", AudioDeviceType::OUT_SPEAKER}}) {
            AudioPort device{};
            device.id = next_id_++;
            device.name = name;
            device.flags = AudioIoFlags::make<AudioIoFlags::Tag::output>(0);
            AudioProfile profile = make_pcm_profile();
            profile.sampleRates = {44100, 48000, 88200, 96000};
            device.profiles.push_back(profile);
            AudioPortDeviceExt ext{};
            ext.device.type.type = type;
            ext.device.type.connection = AudioDeviceDescription::CONNECTION_BT_A2DP;
            device.ext.set<AudioPortExt::Tag::device>(ext);
            ports_.push_back(device);
            connected_ports_.add_template(device.id);
            AudioRoute route{};
            route.sourcePortIds = {mix_port_id_};
            route.sinkPortId = device.id;
            routes_.push_back(route);
        }
    }

    ndk::ScopedAStatus getBluetoothA2dp(std::shared_ptr<IBluetoothA2dp>* _aidl_return) override {
        *_aidl_return = a2dp_;
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus connectExternalDevice(const AudioPort& in_templateIdAndAdditionalData,
                                             AudioPort* _aidl_return) override {
        const auto config = session_->wait_config(kSessionWaitMs);
        if (!config.has_value()) {
            w737::log_audio("Bluetooth device refused: the stack has no session");
            return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_STATE);
        }
        {
            const std::lock_guard<std::mutex> lk(mu_);
            last_config_ = *config;
        }
        return W737Module::connectExternalDevice(in_templateIdAndAdditionalData, _aidl_return);
    }

    ndk::ScopedAStatus openInputStream(const IModule::OpenInputStreamArguments&,
                                       IModule::OpenInputStreamReturn*) override {
        return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
    }

    ndk::ScopedAStatus openOutputStream(const IModule::OpenOutputStreamArguments& in_args,
                                        IModule::OpenOutputStreamReturn* _aidl_return) override {
        AudioPortConfig cfg{};
        {
            const std::lock_guard<std::mutex> lk(mu_);
            if (!findConfigLocked(in_args.portConfigId, &cfg)) {
                return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
            }
        }
        const auto config = session_->config();
        if (!config.has_value()) return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_STATE);
        const int32_t rate = cfg.sampleRate.has_value() ? cfg.sampleRate->value : 0;
        const int32_t frame_bytes = compute_channel_count(cfg.channelMask) * compute_pcm_bytes(cfg.format);
        if (rate != config->rate || frame_bytes != config->stream_frame_bytes()) {
            w737::log_audio("Bluetooth stream refused: the codec uses " + config->text());
            return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
        }
        return startOutput(in_args, rate, frame_bytes,
                           std::make_unique<w737::BtPlayback>(session_, *config, w737::log_audio),
                           _aidl_return);
    }

private:
    static constexpr int kSessionWaitMs = 500;  // audioserver holds a lock meanwhile

    StreamFormat streamFormatLocked() const override {
        const w737::BtPcmConfig config = session_->config().value_or(last_config_);
        StreamFormat out;
        out.rate = config.rate;
        out.format.pcm = config.bits == 24   ? PcmType::INT_24_BIT
                         : config.bits == 32 ? PcmType::INT_32_BIT
                                             : PcmType::INT_16_BIT;
        out.period_frames = config.period_frames();
        out.latency_ms = config.queue_frames() * 1000 / config.rate + w737::BtPlayback::kAssumedDelayMs;
        return out;
    }

    void onConnectedLocked(AudioPort* port) override {
        const StreamFormat format = streamFormatLocked();
        AudioProfile profile = make_pcm_profile();
        profile.format = format.format;
        profile.sampleRates = {format.rate};
        port->profiles = {profile};
        setMixProfilesLocked({profile});
    }
    void onDisconnectedLocked() override { setMixProfilesLocked({}); }
    void setMixProfilesLocked(const std::vector<AudioProfile>& profiles) {
        for (AudioPort& port : ports_) {
            if (port.id == mix_port_id_) port.profiles = profiles;
        }
    }

    void selectOutputLocked(const AudioPatch&) override {}

    const std::shared_ptr<w737::BtSession> session_;
    const std::shared_ptr<W737BluetoothA2dp> a2dp_;
    int32_t mix_port_id_ = 0;
    w737::BtPcmConfig last_config_{44100, 2, 16};
};

// The module "r_submix": see w737_submix.h. The framework connects a pair of devices for every address, for example one
// for every app that records the sound of others.
class W737SubmixModule final : public W737SoftwareModule {
public:
    W737SubmixModule() {
        for (const bool input : {false, true}) {
            const AudioIoFlags flags = input ? AudioIoFlags::make<AudioIoFlags::Tag::input>(0)
                                             : AudioIoFlags::make<AudioIoFlags::Tag::output>(0);
            AudioPort device{};
            device.id = next_id_++;
            device.name = input ? "Remote Submix In" : "Remote Submix Out";
            device.flags = flags;
            AudioPortDeviceExt device_ext{};
            device_ext.device.type.type = input ? AudioDeviceType::IN_SUBMIX : AudioDeviceType::OUT_SUBMIX;
            device_ext.device.type.connection = AudioDeviceDescription::CONNECTION_VIRTUAL;
            device.ext.set<AudioPortExt::Tag::device>(device_ext);
            connected_ports_.add_shared_template(device.id);
            ports_.push_back(device);  // without profiles until it is connected

            AudioPort mix{};
            mix.id = next_id_++;
            mix.name = input ? "r_submix input" : "r_submix output";
            mix.flags = flags;
            mix.profiles = {make_profile({std::begin(w737::kSubmixRates), std::end(w737::kSubmixRates)})};
            AudioPortMixExt mix_ext{};
            mix_ext.usecase.set<AudioPortMixExtUseCase::Tag::unspecified>(false);
            mix_ext.maxOpenStreamCount = kMaxStreams;
            mix_ext.maxActiveStreamCount = kMaxStreams;
            mix.ext.set<AudioPortExt::Tag::mix>(mix_ext);
            ports_.push_back(mix);

            AudioRoute route{};
            route.sourcePortIds = {input ? device.id : mix.id};
            route.sinkPortId = input ? mix.id : device.id;
            routes_.push_back(route);
        }
    }

    ndk::ScopedAStatus connectExternalDevice(const AudioPort& in_templateIdAndAdditionalData,
                                             AudioPort* _aidl_return) override {
        {
            const std::lock_guard<std::mutex> lk(mu_);
            const std::string address = addressOf(in_templateIdAndAdditionalData);
            for (const AudioPort& port : ports_) {
                if (connected_ports_.is_connected(port.id) && port.flags == in_templateIdAndAdditionalData.flags &&
                    addressOf(port) == address) {
                    return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_STATE);
                }
            }
        }
        return W737Module::connectExternalDevice(in_templateIdAndAdditionalData, _aidl_return);
    }

    ndk::ScopedAStatus openInputStream(const IModule::OpenInputStreamArguments& in_args,
                                       IModule::OpenInputStreamReturn* _aidl_return) override {
        int32_t rate = 0;
        const auto binding = bind(in_args.portConfigId, &rate);
        if (binding == nullptr) return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
        return startInput(in_args, rate, w737::kSubmixFrameBytes,
                          std::make_unique<w737::SubmixCapture>(binding, rate, w737::log_audio), _aidl_return);
    }

    ndk::ScopedAStatus openOutputStream(const IModule::OpenOutputStreamArguments& in_args,
                                        IModule::OpenOutputStreamReturn* _aidl_return) override {
        int32_t rate = 0;
        const auto binding = bind(in_args.portConfigId, &rate);
        if (binding == nullptr) return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
        return startOutput(in_args, rate, w737::kSubmixFrameBytes,
                           std::make_unique<w737::SubmixPlayback>(binding, rate, w737::log_audio), _aidl_return);
    }

private:
    static constexpr int kMaxStreams = 10;

    static AudioProfile make_profile(std::vector<int32_t> rates) {
        AudioProfile profile = make_pcm_profile();
        profile.sampleRates = std::move(rates);
        return profile;
    }

    // The address that a device port got when it was connected, empty for a template or a mix port
    static std::string addressOf(const AudioPort& port) {
        if (port.ext.getTag() != AudioPortExt::Tag::device) return {};
        const AudioDeviceAddress& address = port.ext.get<AudioPortExt::Tag::device>().device.address;
        return address == AudioDeviceAddress{} ? std::string() : address.toString();
    }

    std::vector<int32_t> ratesLocked(const AudioPort& port) const override {
        const std::string address = addressOf(port);
        if (const int rate = address.empty() ? 0 : pipes_.rate(address); rate != 0) return {rate};
        return {std::begin(w737::kSubmixRates), std::end(w737::kSubmixRates)};
    }

    void onConnectedLocked(AudioPort* port) override { port->profiles = {make_profile(ratesLocked(*port))}; }

    int32_t rateLocked(int32_t config_id) const {
        AudioPortConfig config{};
        return findConfigLocked(config_id, &config) && config.sampleRate.has_value() ? config.sampleRate->value : 0;
    }

    // Nothing here converts sample rates.
    bool patchAllowedLocked(const AudioPatch& patch) const override {
        const int32_t rate = rateLocked(patch.sourcePortConfigIds.front());
        const auto same = [&](int32_t id) { return rateLocked(id) == rate; };
        return rate > 0 && std::all_of(patch.sourcePortConfigIds.begin(), patch.sourcePortConfigIds.end(), same) &&
               std::all_of(patch.sinkPortConfigIds.begin(), patch.sinkPortConfigIds.end(), same);
    }

    StreamFormat patchFormatLocked(const AudioPatch& patch) const override {
        StreamFormat out;
        out.rate = rateLocked(patch.sourcePortConfigIds.front());
        out.period_frames = w737::submix_period_frames(out.rate);
        out.latency_ms = w737::kSubmixLatencyMs;
        return out;
    }

    // The address of the device in a patch
    std::string patchAddressLocked(const AudioPatch& patch) const {
        for (const auto* ids : {&patch.sourcePortConfigIds, &patch.sinkPortConfigIds}) {
            for (const int32_t id : *ids) {
                AudioPortConfig config{};
                if (!findConfigLocked(id, &config)) continue;
                for (const AudioPort& port : ports_) {
                    if (port.id != config.portId) continue;
                    if (std::string address = addressOf(port); !address.empty()) return address;
                }
            }
        }
        return {};
    }

    // For a stream that opens. The framework makes the patch first. nullptr if the stream cannot be opened.
    std::shared_ptr<w737::SubmixBinding> bind(int32_t config_id, int32_t* rate) {
        const std::lock_guard<std::mutex> lk(mu_);
        *rate = rateLocked(config_id);
        if (*rate <= 0) return nullptr;
        std::shared_ptr<w737::SubmixPipe> pipe;
        for (const AudioPatch& patch : patches_) {
            if (!contains(patch, config_id)) continue;
            const std::string address = patchAddressLocked(patch);
            if (address.empty()) continue;
            pipe = pipes_.get(address, *rate);
            if (pipe == nullptr) {
                w737::log_audio("submix stream refused: the other end does not run at " + std::to_string(*rate));
                return nullptr;
            }
        }
        auto binding = std::make_shared<w737::SubmixBinding>(std::move(pipe));
        bindings_[config_id] = binding;
        return binding;
    }

    static bool contains(const AudioPatch& patch, int32_t config_id) {
        const auto in = [&](const std::vector<int32_t>& ids) {
            return std::find(ids.begin(), ids.end(), config_id) != ids.end();
        };
        return in(patch.sourcePortConfigIds) || in(patch.sinkPortConfigIds);
    }

    // A patch of an open stream leads it to another device.
    void selectOutputLocked(const AudioPatch& patch) override {
        const std::string address = patchAddressLocked(patch);
        for (auto it = bindings_.begin(); it != bindings_.end();) {
            const auto binding = it->second.lock();
            if (binding == nullptr) {
                it = bindings_.erase(it);
                continue;
            }
            if (!address.empty() && contains(patch, it->first)) {
                if (auto pipe = pipes_.get(address, rateLocked(it->first))) binding->set(std::move(pipe));
            }
            ++it;
        }
    }

    w737::SubmixPipes pipes_;
    std::unordered_map<int32_t, std::weak_ptr<w737::SubmixBinding>> bindings_;  // by the config of the mix port
};

template <typename T>
bool register_vintf_service(const std::shared_ptr<T>& impl, const char* fqname) {
    auto binder = impl->asBinder();
    AIBinder_markVintfStability(binder.get());
    const binder_status_t st = AServiceManager_addService(binder.get(), fqname);
    if (st != STATUS_OK) {
        std::cerr << "w737_audio_service: FAILED to register " << fqname << " status=" << st << "\n";
        return false;
    }
    std::cout << "w737_audio_service: registered " << fqname << "\n";
    return true;
}

}  // namespace

int main() {
    w737::log_logd_status();
    ABinderProcess_setThreadPoolMaxThreadCount(16);
    ABinderProcess_startThreadPool();

    auto config = ndk::SharedRefBase::make<W737Config>();
    auto module = ndk::SharedRefBase::make<W737Module>();
    auto effects = ndk::SharedRefBase::make<W737EffectFactory>();

    if (!register_vintf_service(config, "android.hardware.audio.core.IConfig/default") ||
        !register_vintf_service(module, "android.hardware.audio.core.IModule/default") ||
        !register_vintf_service(effects, "android.hardware.audio.effect.IFactory/default")) {
        return 1;
    }

    // Bluetooth. The speaker must work without it, so a failure is only logged.
    const auto session = std::make_shared<w737::BtSession>();
    auto bt_factory = ndk::SharedRefBase::make<w737::BtProviderFactory>(session);
    auto bt_module = ndk::SharedRefBase::make<W737BluetoothModule>(session);
    if (!register_vintf_service(bt_module, "android.hardware.audio.core.IModule/bluetooth") ||
        !register_vintf_service(bt_factory,
                                "android.hardware.bluetooth.audio.IBluetoothAudioProviderFactory/default")) {
        w737::log_audio("Bluetooth audio is not available: registration failed");
    }

    // The same goes for recording the sound of the device.
    auto submix_module = ndk::SharedRefBase::make<W737SubmixModule>();
    if (!register_vintf_service(submix_module, "android.hardware.audio.core.IModule/r_submix")) {
        w737::log_audio("the sound of the device cannot be recorded: registration failed");
    }

    ABinderProcess_joinThreadPool();
    return 0;
}
