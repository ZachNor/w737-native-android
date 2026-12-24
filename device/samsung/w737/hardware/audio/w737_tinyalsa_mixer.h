// SPDX-License-Identifier: Apache-2.0
// Logging and the TinyALSA mixer shared by playback and capture.
#pragma once

#include "w737_capture.h"
#include "w737_mixer_paths.h"
#include "w737_output_route.h"
#include "w737_playback.h"

#include <android/log.h>
#include <tinyalsa/mixer.h>

#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <charconv>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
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

// Owns the mixer of the sound card for both the speaker and the microphone. Their streams run on
// different threads and TinyALSA mixer handles are not thread-safe, so every access holds mu_. No PCM
// call is ever made under mu_: a PCM close that hangs in the kernel must not block the other stream.
//
// The framework selects the output with select_output(). The mixer changes later, when the stream
// thread has closed the PCM and opens it again.
class CardMixer final : private MixerAccess {
public:
    void select_output(OutputRoute route) {
        if (requested_.exchange(route) != route) log_audio(std::string("output: ") + route_name(route));
    }
    OutputRoute selected_output() const { return requested_; }

    // Switches to this output and returns the card number, or -1 with *error set. The playback PCM must
    // be closed, and must stay closed after a failure.
    int route_output(OutputRoute route, std::string* error) {
        std::lock_guard<std::mutex> lock(mu_);
        std::string xml;
        if (!open_card(error) || !read_paths(&xml, error)) return -1;
        if (output_.active() == route) return card_;
        int unity_raw = -1;
        if (!find_unity(xml, route, &unity_raw, error)) return -1;
        if (!output_.select(route, *this, xml, error)) return -1;
        unity_raw_ = applied_raw_ = unity_raw;  // written by the path
        log_audio(std::string(route_name(route)) + " route applied on card " + std::to_string(card_));
        apply_volume_locked();
        log_gains_locked("after routing");
        return card_;
    }

    int route_mic(std::string* error) {
        std::lock_guard<std::mutex> lock(mu_);
        if (mic_routed_) return card_;
        std::string xml;
        if (!open_card(error) || !read_paths(&xml, error)) return -1;
        if (!apply_mixer_path(*this, xml, "builtin-mic", error)) return -1;
        mic_routed_ = true;
        log_audio("builtin-mic route applied on card " + std::to_string(card_));
        return card_;
    }

    std::string mic_gains() {
        std::lock_guard<std::mutex> lock(mu_);
        return describe_mic_gains([this](const char* name, int* raw) { return get(name, raw); });
    }

    // Logs the gains the driver reports. They can come from its register cache.
    void log_output_gains(const char* when) {
        std::lock_guard<std::mutex> lock(mu_);
        log_gains_locked(when);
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
    static constexpr const char* kSpeakerVolumes[] = {"RX7 Digital Volume", "RX8 Digital Volume"};
    static constexpr const char* kHeadphoneVolumes[] = {"RX1 Digital Volume", "RX2 Digital Volume"};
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

    static const auto& volume_controls(OutputRoute route) {
        return route == OutputRoute::kHeadphones ? kHeadphoneVolumes : kSpeakerVolumes;
    }

    static bool read_paths(std::string* xml, std::string* error) {
        std::ifstream file(kPathsFile);
        xml->assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
        if (xml->empty()) *error = std::string(kPathsFile) + " is not readable";
        return !xml->empty();
    }

    // The digital volume set by the path is the loudest that set_master_volume() may use.
    bool find_unity(const std::string& xml, OutputRoute route, int* raw, std::string* error) {
        std::vector<MixerSetting> settings;
        if (!parse_mixer_path(xml, route_name(route), &settings, error)) return false;
        for (const MixerSetting& setting : settings) {
            if (setting.control == volume_controls(route)[0] && resolve(setting, raw)) return true;
        }
        *error = std::string(route_name(route)) + " path does not set " + volume_controls(route)[0];
        return false;
    }

    bool resolve(const MixerSetting& setting, int* value) override {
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

    bool exists(const std::string& control) override {
        return mixer_get_ctl_by_name(mixer_.get(), control.c_str()) != nullptr;
    }

    bool set(const std::string& control, int value) override {
        mixer_ctl* ctl = mixer_get_ctl_by_name(mixer_.get(), control.c_str());
        if (ctl == nullptr) return false;
        for (unsigned i = 0; i < mixer_ctl_get_num_values(ctl); ++i) {
            if (mixer_ctl_set_value(ctl, i, value) < 0) return false;
        }
        return true;
    }

    bool get(const std::string& control, int* raw) override {
        mixer_ctl* ctl = mixer_ ? mixer_get_ctl_by_name(mixer_.get(), control.c_str()) : nullptr;
        if (ctl == nullptr) return false;
        *raw = mixer_ctl_get_value(ctl, 0);
        return *raw >= 0;
    }

    void log_gains_locked(const char* when) {
        const auto read = [this](const char* name, int* raw) { return get(name, raw); };
        const OutputRoute route = output_.active();
        if (route == OutputRoute::kNone) return;
        log_audio(std::string(route_name(route)) + " gains " + when + ": " +
                  (route == OutputRoute::kSpeaker ? describe_gains(kSpeakerGainControls, read)
                                                  : describe_gains(kHeadphoneGainControls, read)));
    }

    void apply_volume_locked() {
        if (output_.active() == OutputRoute::kNone) return;
        const int raw = master_volume_to_raw(volume_, mute_, unity_raw_);
        if (raw == applied_raw_) return;
        bool ok = true;
        for (const char* name : volume_controls(output_.active())) ok = set(name, raw) && ok;
        applied_raw_ = ok ? raw : -1;
        if (!ok) log_audio("setting the digital volume failed");
    }

    std::mutex mu_;
    std::unique_ptr<mixer, MixerCloser> mixer_;
    int card_ = -1;
    std::atomic<OutputRoute> requested_{OutputRoute::kSpeaker};
    RouteSwitcher output_;
    bool mic_routed_ = false;
    int unity_raw_ = -1;
    int applied_raw_ = -1;
    float volume_ = 1.0f;
    bool mute_ = false;
};

}  // namespace w737
