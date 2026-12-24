// SPDX-License-Identifier: Apache-2.0
// TinyALSA implementation of the playback PCM, which feeds the speakers or the headphones.
#pragma once

#include "w737_playback.h"
#include "w737_tinyalsa_mixer.h"

#include <tinyalsa/pcm.h>

#include <cerrno>
#include <memory>
#include <string>
#include <utility>

namespace w737 {

class TinyAlsaSpeaker final : public PcmDevice {
public:
    explicit TinyAlsaSpeaker(std::shared_ptr<CardMixer> mixer) : mixer_(std::move(mixer)) {}
    ~TinyAlsaSpeaker() override { close(); }

    bool open(std::string* error) override {
        // The codec needs its SLIMbus channels assigned before the PCM is configured.
        route_ = mixer_->selected_output();
        gains_logged_ = false;
        const int card = mixer_->route_output(route_, error);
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
            mixer_->log_output_gains("after playback");
        }
        if (pcm_ != nullptr) pcm_close(pcm_);
        pcm_ = nullptr;
    }

    const char* name() override { return route_name(route_); }

    bool take_route_change() override {
        return std::exchange(route_, mixer_->selected_output()) != route_;
    }

private:
    static int negative_errno() { return errno != 0 ? -errno : -EIO; }

    std::shared_ptr<CardMixer> mixer_;
    pcm* pcm_ = nullptr;
    OutputRoute route_ = OutputRoute::kSpeaker;
    bool gains_logged_ = false;
};

}  // namespace w737
