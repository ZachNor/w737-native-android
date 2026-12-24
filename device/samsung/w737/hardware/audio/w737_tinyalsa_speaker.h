// SPDX-License-Identifier: Apache-2.0
// TinyALSA implementation of the speaker mixer route and PCM device.
#pragma once

#include "w737_mixer_paths.h"
#include "w737_playback.h"

#include <android/log.h>
#include <tinyalsa/mixer.h>
#include <tinyalsa/pcm.h>

#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <cerrno>
#include <charconv>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace w737 {

// Logs to logcat, and to the kernel log through stderr (stdio_to_kmsg in init.w737.rc), because on
// 20b4fad nothing this service logged ever reached logd.
inline void log_audio(const std::string& message) {
    __android_log_write(ANDROID_LOG_INFO, "w737_audio", message.c_str());
    std::fprintf(stderr, "w737_audio: %s\n", message.c_str());
}

// __android_log_write() reports success even if logd cannot be reached, so check the socket directly.
inline void log_logd_status() {
    const int fd = ::socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    int error = fd < 0 ? errno : 0;
    if (fd >= 0) {
        sockaddr_un address{};
        address.sun_family = AF_UNIX;
        std::strcpy(address.sun_path, "/dev/socket/logdw");
        if (::connect(fd, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0) {
            error = errno;
        }
        ::close(fd);
    }
    log_audio(std::string("service started, logd socket: ") + (error == 0 ? "ok" : strerror(error)));
}

// Owns the mixer. Nothing is written until the first playback, and then only if every control of the
// "speaker" path exists and accepts its value.
class SpeakerMixer {
public:
    // Applies the route once and returns the card number, or -1 with *error set.
    int route(std::string* error) {
        std::lock_guard<std::mutex> lock(mu_);
        if (routed_) return card_;
        if (!open_card(error)) return -1;

        std::ifstream file(kPathsFile);
        const std::string xml((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
        std::vector<MixerSetting> settings;
        if (!parse_mixer_path(xml, "speaker", &settings, error)) {
            *error = std::string(kPathsFile) + ": " + *error;
            return -1;
        }
        std::vector<int> values(settings.size());
        for (size_t i = 0; i < settings.size(); ++i) {
            if (!resolve(settings[i], &values[i])) {
                *error = "mixer control '" + settings[i].control + "' missing or rejects '" +
                         settings[i].value + "'";
                return -1;
            }
            if (settings[i].control == kVolumeControls[0]) unity_raw_ = values[i];
        }
        if (unity_raw_ < 0) {
            *error = std::string("speaker path does not set ") + kVolumeControls[0];
            return -1;
        }
        for (size_t i = 0; i < settings.size(); ++i) {
            if (!set(settings[i].control.c_str(), values[i])) {
                *error = "writing mixer control '" + settings[i].control + "' failed: " + strerror(errno);
                return -1;
            }
        }
        routed_ = true;
        apply_volume_locked();
        log_audio("speaker route applied on card " + std::to_string(card_) + " (" +
                  std::to_string(settings.size()) + " controls)");
        log_gains_locked("after routing");
        return card_;
    }

    // Logs the gains the driver reports. They can come from its register cache.
    void log_gains(const char* when) {
        std::lock_guard<std::mutex> lock(mu_);
        if (routed_) log_gains_locked(when);
    }

    void set_master_volume(float volume) {
        std::lock_guard<std::mutex> lock(mu_);
        volume_ = volume;
        apply_volume_locked();
    }

    void set_master_mute(bool mute) {
        std::lock_guard<std::mutex> lock(mu_);
        mute_ = mute;
        apply_volume_locked();
    }

private:
    static constexpr const char* kCardName = "Book2";
    static constexpr const char* kPathsFile = "/vendor/etc/mixer_paths_w737.xml";
    static constexpr const char* kVolumeControls[] = {"RX7 Digital Volume", "RX8 Digital Volume"};
    static constexpr unsigned kMaxCards = 8;

    struct MixerCloser {
        void operator()(mixer* m) const { mixer_close(m); }
    };

    bool open_card(std::string* error) {
        if (mixer_) return true;
        for (unsigned card = 0; card < kMaxCards; ++card) {
            std::unique_ptr<mixer, MixerCloser> candidate(mixer_open(card));
            if (candidate && std::strcmp(mixer_get_name(candidate.get()), kCardName) == 0) {
                mixer_ = std::move(candidate);
                card_ = static_cast<int>(card);
                return true;
            }
        }
        *error = std::string("sound card ") + kCardName + " not found";
        return false;
    }

    bool resolve(const MixerSetting& setting, int* value) {
        mixer_ctl* ctl = mixer_get_ctl_by_name(mixer_.get(), setting.control.c_str());
        if (ctl == nullptr || mixer_ctl_get_num_values(ctl) == 0) return false;
        const mixer_ctl_type type = mixer_ctl_get_type(ctl);
        if (type == MIXER_CTL_TYPE_ENUM) {
            for (unsigned i = 0; i < mixer_ctl_get_num_enums(ctl); ++i) {
                const char* name = mixer_ctl_get_enum_string(ctl, i);
                if (name != nullptr && setting.value == name) {
                    *value = static_cast<int>(i);
                    return true;
                }
            }
            return false;
        }
        const char* end = setting.value.data() + setting.value.size();
        const auto parsed = std::from_chars(setting.value.data(), end, *value);
        if (parsed.ec != std::errc() || parsed.ptr != end) return false;
        if (type == MIXER_CTL_TYPE_BOOL) return *value == 0 || *value == 1;
        return type == MIXER_CTL_TYPE_INT && *value >= mixer_ctl_get_range_min(ctl) &&
               *value <= mixer_ctl_get_range_max(ctl);
    }

    bool set(const char* name, int value) {
        mixer_ctl* ctl = mixer_get_ctl_by_name(mixer_.get(), name);
        if (ctl == nullptr) return false;
        for (unsigned i = 0; i < mixer_ctl_get_num_values(ctl); ++i) {
            if (mixer_ctl_set_value(ctl, i, value) < 0) return false;
        }
        return true;
    }

    void log_gains_locked(const char* when) {
        const auto read = [this](const char* name, int* raw) {
            mixer_ctl* ctl = mixer_get_ctl_by_name(mixer_.get(), name);
            if (ctl == nullptr) return false;
            *raw = mixer_ctl_get_value(ctl, 0);
            return *raw >= 0;
        };
        log_audio(std::string("gains ") + when + ": " + describe_speaker_gains(read));
    }

    void apply_volume_locked() {
        if (!routed_) return;
        const int raw = master_volume_to_raw(volume_, mute_, unity_raw_);
        if (raw == applied_raw_) return;
        bool ok = true;
        for (const char* name : kVolumeControls) ok = set(name, raw) && ok;
        applied_raw_ = ok ? raw : -1;
        if (!ok) log_audio("setting the speaker digital volume failed");
    }

    std::mutex mu_;
    std::unique_ptr<mixer, MixerCloser> mixer_;
    int card_ = -1;
    bool routed_ = false;
    int unity_raw_ = -1;
    int applied_raw_ = -1;
    float volume_ = 1.0f;
    bool mute_ = false;
};

class TinyAlsaSpeaker final : public PcmDevice {
public:
    explicit TinyAlsaSpeaker(std::shared_ptr<SpeakerMixer> mixer) : mixer_(std::move(mixer)) {}
    ~TinyAlsaSpeaker() override { close(); }

    bool open(std::string* error) override {
        // The codec needs its SLIMbus channels assigned before the PCM is configured.
        const int card = mixer_->route(error);
        if (card < 0) return false;
        pcm_config config{};
        config.channels = kPlaybackChannels;
        config.rate = kPlaybackRate;
        config.period_size = kPlaybackPeriodFrames;
        config.period_count = kPlaybackPeriodCount;
        config.format = PCM_FORMAT_S16_LE;
        config.start_threshold = kPlaybackStartFrames;
        config.stop_threshold = kPlaybackBufferFrames;
        pcm_ = pcm_open(static_cast<unsigned>(card), kSpeakerPcmDevice,
                        PCM_OUT | PCM_NONBLOCK | PCM_NORESTART | PCM_MONOTONIC, &config);
        if (!pcm_is_ready(pcm_)) {
            *error = pcm_get_error(pcm_);
            close();
            return false;
        }
        const int prepared = prepare();
        if (prepared < 0) {
            *error = pcm_get_error(pcm_);
            close();
            return false;
        }
        return true;
    }

    int write(const void* data, int frames) override {
        const int n = pcm_writei(pcm_, data, static_cast<unsigned>(frames));
        return n >= 0 ? n : negative_errno();
    }

    int wait(int timeout_ms) override { return pcm_wait(pcm_, timeout_ms); }

    int prepare() override { return pcm_prepare(pcm_) == 0 ? 0 : negative_errno(); }

    void start() override { pcm_start(pcm_); }

    int queued_frames() override {
        unsigned available = 0;
        timespec stamp{};
        if (pcm_get_htimestamp(pcm_, &available, &stamp) != 0) return 0;
        return static_cast<int>(pcm_get_buffer_size(pcm_)) - static_cast<int>(available);
    }

    void stop() override { pcm_stop(pcm_); }

    void close() override {
        // The amplifier driver rewrites its gain on power-up, so read it again once, while still on.
        if (pcm_ != nullptr && pcm_is_ready(pcm_) && !gains_logged_) {
            gains_logged_ = true;
            mixer_->log_gains("after playback");
        }
        if (pcm_ != nullptr) pcm_close(pcm_);
        pcm_ = nullptr;
    }

private:
    static int negative_errno() { return errno != 0 ? -errno : -EIO; }

    std::shared_ptr<SpeakerMixer> mixer_;
    pcm* pcm_ = nullptr;
    bool gains_logged_ = false;
};

}  // namespace w737
