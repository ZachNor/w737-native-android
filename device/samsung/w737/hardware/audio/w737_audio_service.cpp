// SPDX-License-Identifier: Apache-2.0
// Native Android 16 AIDL Audio HAL V3 Service for Samsung Galaxy Book2 (SM-W737PZ).
// Registers android.hardware.audio.core.IConfig/default, IModule/default, and
// android.hardware.audio.effect.IFactory/default with memfd-backed FMQ streams so
// audioserver, AudioFlinger, and AudioService start cleanly without HIDL.

#include "w737_playback.h"
#include "w737_tinyalsa_speaker.h"
#include "w737_volume_groups.h"

#include <aidl/android/hardware/audio/common/AudioOffloadMetadata.h>
#include <aidl/android/hardware/audio/common/SinkMetadata.h>
#include <aidl/android/hardware/audio/common/SourceMetadata.h>
#include <aidl/android/hardware/audio/core/AudioPatch.h>
#include <aidl/android/hardware/audio/core/AudioRoute.h>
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
#include <aidl/android/hardware/common/fmq/GrantorDescriptor.h>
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

#include <fcntl.h>
#include <linux/futex.h>
#include <linux/memfd.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <functional>
#include <iostream>
#include <limits>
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
using ::aidl::android::hardware::common::fmq::GrantorDescriptor;
using ::aidl::android::hardware::common::fmq::MQDescriptor;
using ::aidl::android::hardware::common::fmq::SynchronizedReadWrite;
using ::aidl::android::media::audio::common::AudioChannelLayout;
using ::aidl::android::media::audio::common::AudioDevice;
using ::aidl::android::media::audio::common::AudioDeviceAddress;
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

constexpr uint32_t kFmqSynchronizedReadWrite = 0x01;
constexpr uint32_t kFmqNotFull = 0x01;
constexpr uint32_t kFmqNotEmpty = 0x02;

int64_t monotonic_now_ns() {
    struct timespec ts{};
    ::clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<int64_t>(ts.tv_sec) * 1'000'000'000LL + static_cast<int64_t>(ts.tv_nsec);
}

// Self-contained shared-memory FMQ matching AOSP libfmq MessageQueueBase + EventFlag wire protocol.
template <typename T>
class W737Fmq {
public:
    W737Fmq() = default;
    ~W737Fmq() { reset(); }

    W737Fmq(const W737Fmq&) = delete;
    W737Fmq& operator=(const W737Fmq&) = delete;

    bool init(size_t num_elements) {
        reset();
        if (num_elements == 0) {
            return false;
        }
        const size_t ring_bytes = num_elements * sizeof(T);
        const size_t ev_offset = (16U + ring_bytes + 7U) & ~size_t{7};
        const size_t total_min = ev_offset + sizeof(uint32_t);
        const size_t page_sz = static_cast<size_t>(::sysconf(_SC_PAGESIZE));
        const size_t map_bytes = ((total_min + page_sz - 1U) / page_sz) * page_sz;

        int fd = ::memfd_create("w737_audio_fmq", MFD_CLOEXEC);
        if (fd < 0) {
            return false;
        }
        if (::ftruncate(fd, static_cast<off_t>(map_bytes)) != 0) {
            ::close(fd);
            return false;
        }
        void* base = ::mmap(nullptr, map_bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        if (base == MAP_FAILED) {
            ::close(fd);
            return false;
        }
        std::memset(base, 0, map_bytes);

        fd_ = fd;
        base_ = static_cast<uint8_t*>(base);
        map_bytes_ = map_bytes;
        ring_bytes_ = ring_bytes;
        ev_offset_ = ev_offset;

        read_ptr_ = reinterpret_cast<std::atomic<uint64_t>*>(base_ + 0);
        write_ptr_ = reinterpret_cast<std::atomic<uint64_t>*>(base_ + 8);
        ring_ = base_ + 16;
        ev_flag_ = reinterpret_cast<std::atomic<uint32_t>*>(base_ + ev_offset_);
        return true;
    }

    void reset() {
        if (base_ != nullptr) {
            ::munmap(base_, map_bytes_);
            base_ = nullptr;
        }
        if (fd_ >= 0) {
            ::close(fd_);
            fd_ = -1;
        }
        map_bytes_ = 0;
        ring_bytes_ = 0;
        ev_offset_ = 0;
        read_ptr_ = nullptr;
        write_ptr_ = nullptr;
        ring_ = nullptr;
        ev_flag_ = nullptr;
    }

    bool fillDescriptor(MQDescriptor<T, SynchronizedReadWrite>* desc) const {
        if (fd_ < 0 || desc == nullptr) {
            return false;
        }
        int dup_fd = ::fcntl(fd_, F_DUPFD_CLOEXEC, 0);
        if (dup_fd < 0) {
            return false;
        }
        desc->grantors.clear();
        desc->grantors.push_back(GrantorDescriptor{.fdIndex = 0, .offset = 0, .extent = 8});
        desc->grantors.push_back(GrantorDescriptor{.fdIndex = 0, .offset = 8, .extent = 8});
        desc->grantors.push_back(GrantorDescriptor{
                .fdIndex = 0, .offset = 16, .extent = static_cast<int64_t>(ring_bytes_)});
        desc->grantors.push_back(GrantorDescriptor{
                .fdIndex = 0, .offset = static_cast<int32_t>(ev_offset_), .extent = 4});
        desc->handle.fds.clear();
        desc->handle.fds.emplace_back(dup_fd);
        desc->handle.ints.clear();
        desc->quantum = static_cast<int32_t>(sizeof(T));
        desc->flags = static_cast<int32_t>(kFmqSynchronizedReadWrite);
        return true;
    }

    size_t availableToReadBytes() const {
        if (!read_ptr_ || !write_ptr_) {
            return 0;
        }
        const uint64_t wp = write_ptr_->load(std::memory_order_acquire);
        const uint64_t rp = read_ptr_->load(std::memory_order_acquire);
        if (wp < rp || (wp - rp) > ring_bytes_) {
            return 0;
        }
        return static_cast<size_t>(wp - rp);
    }

    size_t availableToWriteBytes() const {
        if (!read_ptr_ || !write_ptr_) {
            return 0;
        }
        const uint64_t wp = write_ptr_->load(std::memory_order_acquire);
        const uint64_t rp = read_ptr_->load(std::memory_order_acquire);
        if (wp < rp || (wp - rp) > ring_bytes_) {
            return 0;
        }
        return ring_bytes_ - static_cast<size_t>(wp - rp);
    }

    bool read(T* out, size_t count) {
        if (!read_ptr_ || !write_ptr_ || !ring_) {
            return false;
        }
        const size_t nbytes = count * sizeof(T);
        if (nbytes == 0) {
            return true;
        }
        const uint64_t wp = write_ptr_->load(std::memory_order_acquire);
        const uint64_t rp = read_ptr_->load(std::memory_order_relaxed);
        if (wp < rp || (wp - rp) < nbytes || (rp % sizeof(T)) != 0 || (wp % sizeof(T)) != 0) {
            return false;
        }
        const size_t off = static_cast<size_t>(rp % ring_bytes_);
        const size_t first = std::min(nbytes, ring_bytes_ - off);
        uint8_t* dst = reinterpret_cast<uint8_t*>(out);
        std::memcpy(dst, ring_ + off, first);
        if (first < nbytes) {
            std::memcpy(dst + first, ring_, nbytes - first);
        }
        read_ptr_->store(rp + nbytes, std::memory_order_release);
        return true;
    }

    bool write(const T* data, size_t count) {
        if (!read_ptr_ || !write_ptr_ || !ring_) {
            return false;
        }
        const size_t nbytes = count * sizeof(T);
        if (nbytes == 0) {
            return true;
        }
        const uint64_t rp = read_ptr_->load(std::memory_order_acquire);
        const uint64_t wp = write_ptr_->load(std::memory_order_relaxed);
        if (wp < rp || (ring_bytes_ - (wp - rp)) < nbytes || (rp % sizeof(T)) != 0 ||
            (wp % sizeof(T)) != 0) {
            return false;
        }
        const size_t off = static_cast<size_t>(wp % ring_bytes_);
        const size_t first = std::min(nbytes, ring_bytes_ - off);
        const uint8_t* src = reinterpret_cast<const uint8_t*>(data);
        std::memcpy(ring_ + off, src, first);
        if (first < nbytes) {
            std::memcpy(ring_, src + first, nbytes - first);
        }
        write_ptr_->store(wp + nbytes, std::memory_order_release);
        return true;
    }

    void wake(uint32_t bitmask) {
        if (!ev_flag_ || bitmask == 0) {
            return;
        }
        const uint32_t old = ev_flag_->fetch_or(bitmask, std::memory_order_seq_cst);
        if ((~old & bitmask) != 0) {
            ::syscall(__NR_futex, ev_flag_, FUTEX_WAKE_BITSET, std::numeric_limits<int>::max(),
                      nullptr, nullptr, bitmask);
        }
    }

    bool readBlocking(T* out, size_t count, const std::atomic<bool>& stop) {
        if (read(out, count)) {
            wake(kFmqNotFull);
            return true;
        }
        while (!stop.load(std::memory_order_seq_cst)) {
            if (!ev_flag_) {
                return false;
            }
            const uint32_t old = ev_flag_->fetch_and(~kFmqNotEmpty, std::memory_order_seq_cst);
            if ((old & kFmqNotEmpty) != 0) {
                if (read(out, count)) {
                    wake(kFmqNotFull);
                    return true;
                }
                continue;
            }
            if (stop.load(std::memory_order_seq_cst)) {
                return false;
            }
            if (read(out, count)) {
                wake(kFmqNotFull);
                return true;
            }
            struct timespec ts{};
            ::clock_gettime(CLOCK_MONOTONIC, &ts);
            ts.tv_nsec += 500'000'000L;
            if (ts.tv_nsec >= 1'000'000'000L) {
                ts.tv_sec += 1;
                ts.tv_nsec -= 1'000'000'000L;
            }
            const uint32_t expected = old & ~kFmqNotEmpty;
            ::syscall(__NR_futex, ev_flag_, FUTEX_WAIT_BITSET, expected, &ts, nullptr, kFmqNotEmpty);
        }
        return false;
    }

    bool writeBlocking(const T* data, size_t count, const std::atomic<bool>& stop) {
        if (write(data, count)) {
            wake(kFmqNotEmpty);
            return true;
        }
        while (!stop.load(std::memory_order_seq_cst)) {
            if (!ev_flag_) {
                return false;
            }
            const uint32_t old = ev_flag_->fetch_and(~kFmqNotFull, std::memory_order_seq_cst);
            if ((old & kFmqNotFull) != 0) {
                if (write(data, count)) {
                    wake(kFmqNotEmpty);
                    return true;
                }
                continue;
            }
            if (stop.load(std::memory_order_seq_cst)) {
                return false;
            }
            if (write(data, count)) {
                wake(kFmqNotEmpty);
                return true;
            }
            struct timespec ts{};
            ::clock_gettime(CLOCK_MONOTONIC, &ts);
            ts.tv_nsec += 500'000'000L;
            if (ts.tv_nsec >= 1'000'000'000L) {
                ts.tv_sec += 1;
                ts.tv_nsec -= 1'000'000'000L;
            }
            const uint32_t expected = old & ~kFmqNotFull;
            ::syscall(__NR_futex, ev_flag_, FUTEX_WAIT_BITSET, expected, &ts, nullptr, kFmqNotFull);
        }
        return false;
    }

private:
    int fd_ = -1;
    uint8_t* base_ = nullptr;
    size_t map_bytes_ = 0;
    size_t ring_bytes_ = 0;
    size_t ev_offset_ = 0;
    std::atomic<uint64_t>* read_ptr_ = nullptr;
    std::atomic<uint64_t>* write_ptr_ = nullptr;
    uint8_t* ring_ = nullptr;
    std::atomic<uint32_t>* ev_flag_ = nullptr;
};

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
                     std::unique_ptr<w737::PcmDevice> speaker = nullptr)
        : is_input_(is_input),
          sample_rate_(sample_rate > 0 ? sample_rate : 48000),
          frame_size_bytes_(frame_size_bytes > 0 ? frame_size_bytes : 4),
          buffer_frames_(buffer_frames > 0 ? buffer_frames : 960),
          port_config_id_(port_config_id),
          on_close_(std::move(on_close)),
          speaker_(std::move(speaker)) {
        if (speaker_) {
            playback_ = std::make_unique<w737::SpeakerPlayback>(
                    speaker_.get(), [] { return monotonic_now_ns() / 1'000'000; }, w737::log_audio);
        }
    }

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
        reply->latencyMs = playback_ && playback_->is_open()
                                   ? w737::kPlaybackBufferFrames * 1000 / w737::kPlaybackRate
                                   : 20;
        reply->xrunFrames = 0;
        reply->state = state_;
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
                    if (state_ == StreamDescriptor::State::STANDBY) {
                        state_ = StreamDescriptor::State::IDLE;
                    } else if (state_ == StreamDescriptor::State::PAUSED) {
                        state_ = StreamDescriptor::State::ACTIVE;
                    } else if (state_ == StreamDescriptor::State::DRAINING) {
                        state_ = StreamDescriptor::State::ACTIVE;
                    }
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
                                scratch.assign(to_write, 0);
                            } else {
                                std::fill_n(scratch.begin(), to_write, 0);
                            }
                            if (data_mq_.write(scratch.data(), to_write)) {
                                data_mq_.wake(kFmqNotEmpty);
                                fmq_bytes = static_cast<int32_t>(to_write);
                                const int64_t frames =
                                        static_cast<int64_t>(to_write / static_cast<size_t>(frame_size_bytes_));
                                total_frames_ += frames;
                                paceFrames(frames);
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
                    if (state_ == StreamDescriptor::State::IDLE ||
                        state_ == StreamDescriptor::State::PAUSED) {
                        state_ = StreamDescriptor::State::ACTIVE;
                    } else if (state_ == StreamDescriptor::State::DRAINING) {
                        state_ = StreamDescriptor::State::IDLE;
                    }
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
                    state_ = is_input_ ? StreamDescriptor::State::STANDBY
                                       : StreamDescriptor::State::IDLE;
                    break;
                case Tag::pause:
                    if (playback_) playback_->stop();
                    state_ = StreamDescriptor::State::PAUSED;
                    break;
                case Tag::flush: {
                    if (playback_) playback_->stop();
                    const size_t avail_r = data_mq_.availableToReadBytes();
                    if (avail_r > 0) {
                        if (scratch.size() < avail_r) {
                            scratch.resize(avail_r);
                        }
                        if (data_mq_.read(scratch.data(), avail_r)) {
                            data_mq_.wake(kFmqNotFull);
                        }
                    }
                    state_ = StreamDescriptor::State::STANDBY;
                    break;
                }
                case Tag::standby:
                    if (playback_) playback_->close();
                    state_ = StreamDescriptor::State::STANDBY;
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
    StreamDescriptor::State state_ = StreamDescriptor::State::STANDBY;
    int64_t total_frames_ = 0;
    int64_t presented_frames_ = 0;
    std::unique_ptr<w737::PcmDevice> speaker_;
    std::unique_ptr<w737::SpeakerPlayback> playback_;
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

AudioProfile make_pcm16_profile() {
    AudioProfile prof{};
    prof.format = make_pcm16_format();
    prof.channelMasks.push_back(
            AudioChannelLayout::make<AudioChannelLayout::Tag::layoutMask>(
                    AudioChannelLayout::LAYOUT_MONO));
    prof.channelMasks.push_back(
            AudioChannelLayout::make<AudioChannelLayout::Tag::layoutMask>(
                    AudioChannelLayout::LAYOUT_STEREO));
    prof.sampleRates = {8000, 11025, 16000, 32000, 44100, 48000};
    return prof;
}

// The only format q6asm-dai accepts that the speaker route has been verified with.
AudioProfile make_speaker_profile() {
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

class W737Module final : public BnModule {
public:
    W737Module() { initTopology(); }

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

    ndk::ScopedAStatus connectExternalDevice(const AudioPort&, AudioPort* _aidl_return) override {
        *_aidl_return = AudioPort{};
        return ndk::ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
    }

    ndk::ScopedAStatus disconnectExternalDevice(int32_t) override {
        return ndk::ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
    }

    ndk::ScopedAStatus prepareToDisconnectExternalDevice(int32_t) override {
        return ndk::ScopedAStatus::ok();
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

        AudioPortConfig base{};
        if (existing != port_configs_.end()) {
            base = *existing;
        } else {
            base.portId = port_it->id;
            base.sampleRate = Int{.value = 48000};
            const bool is_in = port_it->flags.getTag() == AudioIoFlags::Tag::input;
            base.channelMask = AudioChannelLayout::make<AudioChannelLayout::Tag::layoutMask>(
                    is_in ? static_cast<int32_t>(AudioChannelLayout::LAYOUT_MONO)
                          : static_cast<int32_t>(AudioChannelLayout::LAYOUT_STEREO));
            base.format = make_pcm16_format();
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

        const bool is_output = port_it->flags.getTag() == AudioIoFlags::Tag::output;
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
            if (in_requested.format->type == AudioFormatType::PCM &&
                in_requested.format->pcm == PcmType::INT_16_BIT) {
                base.format = in_requested.format;
            } else {
                valid = false;
            }
        } else {
            full = false;
        }
        if (in_requested.sampleRate.has_value()) {
            const int sr = in_requested.sampleRate->value;
            if (sr == w737::kPlaybackRate ||
                (!is_output && (sr == 8000 || sr == 11025 || sr == 16000 || sr == 32000 || sr == 44100))) {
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
                if (lm == AudioChannelLayout::LAYOUT_STEREO ||
                    (!is_output && lm == AudioChannelLayout::LAYOUT_MONO)) {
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
        AudioPatch patch = in_requested;
        if (patch.id != 0) {
            auto it = std::find_if(patches_.begin(), patches_.end(),
                                   [&](const AudioPatch& p) { return p.id == patch.id; });
            if (it == patches_.end()) {
                return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
            }
            if (patch.minimumStreamBufferSizeFrames <= 0) {
                patch.minimumStreamBufferSizeFrames = 960;
            }
            if (patch.latenciesMs.empty()) {
                patch.latenciesMs.assign(patch.sinkPortConfigIds.size(), 20);
            }
            *it = patch;
            *_aidl_return = patch;
            return ndk::ScopedAStatus::ok();
        }
        patch.id = next_id_++;
        if (patch.minimumStreamBufferSizeFrames <= 0) {
            patch.minimumStreamBufferSizeFrames = 960;
        }
        if (patch.latenciesMs.empty()) {
            patch.latenciesMs.assign(patch.sinkPortConfigIds.size(), 20);
        }
        patches_.push_back(patch);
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
        std::weak_ptr<StreamRegistry> weak_reg = stream_registry_;
        auto worker = std::make_shared<W737StreamWorker>(
                true, sr, frame_bytes, in_args.bufferSizeFrames, in_args.portConfigId,
                [weak_reg](int32_t pcid) {
                    if (auto reg = weak_reg.lock()) {
                        std::lock_guard<std::mutex> lk(reg->mu);
                        reg->streams.erase(pcid);
                    }
                });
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
        std::weak_ptr<StreamRegistry> weak_reg = stream_registry_;
        auto worker = std::make_shared<W737StreamWorker>(
                false, sr, frame_bytes, in_args.bufferSizeFrames, in_args.portConfigId,
                [weak_reg](int32_t pcid) {
                    if (auto reg = weak_reg.lock()) {
                        std::lock_guard<std::mutex> lk(reg->mu);
                        reg->streams.erase(pcid);
                    }
                },
                std::make_unique<w737::TinyAlsaSpeaker>(speaker_mixer_));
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
        speaker_mixer_->set_master_mute(in_mute);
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
        speaker_mixer_->set_master_volume(master_volume_);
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

private:
    bool findConfigLocked(int32_t id, AudioPortConfig* out) const {
        for (const auto& c : port_configs_) {
            if (c.id == id) {
                *out = c;
                return true;
            }
        }
        return false;
    }

    void initTopology() {
        const AudioProfile std_pcm = make_pcm16_profile();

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
        prim_out.profiles.push_back(make_speaker_profile());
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
        prim_in.profiles.push_back(std_pcm);
        prim_in.flags = AudioIoFlags::make<AudioIoFlags::Tag::input>(0);
        AudioPortMixExt in_mix{};
        in_mix.usecase.set<AudioPortMixExtUseCase::Tag::unspecified>(false);
        in_mix.maxOpenStreamCount = 2;
        in_mix.maxActiveStreamCount = 2;
        prim_in.ext.set<AudioPortExt::Tag::mix>(in_mix);
        ports_.push_back(prim_in);

        // Routes
        AudioRoute route_out{};
        route_out.sourcePortIds = {prim_out.id};
        route_out.sinkPortId = speaker.id;
        routes_.push_back(route_out);

        AudioRoute route_in{};
        route_in.sourcePortIds = {mic.id};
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
                AudioChannelLayout::LAYOUT_MONO);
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
    std::vector<AudioPortConfig> port_configs_;
    std::vector<AudioPatch> patches_;
    std::shared_ptr<w737::SpeakerMixer> speaker_mixer_ = std::make_shared<w737::SpeakerMixer>();
    std::shared_ptr<StreamRegistry> stream_registry_ = std::make_shared<StreamRegistry>();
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

    ABinderProcess_joinThreadPool();
    return 0;
}
