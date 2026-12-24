// SPDX-License-Identifier: Apache-2.0
// TinyALSA implementation of the built-in microphone PCM.
#pragma once

#include "w737_capture.h"
#include "w737_tinyalsa_mixer.h"

#include <tinyalsa/pcm.h>

#include <cerrno>
#include <memory>
#include <string>
#include <utility>

namespace w737 {

class TinyAlsaMic final : public CapturePcm {
public:
    explicit TinyAlsaMic(std::shared_ptr<CardMixer> mixer) : mixer_(std::move(mixer)) {}
    ~TinyAlsaMic() override { close(); }

    bool open(std::string* error) override {
        // The codec needs its SLIMbus channels assigned before the PCM is configured.
        const int card = mixer_->route_mic(error);
        if (card < 0) return false;
        pcm_config config{};
        config.channels = kCaptureChannels;
        config.rate = kCaptureRate;
        config.period_size = kCapturePeriodFrames;
        config.period_count = kCapturePeriodCount;
        config.format = PCM_FORMAT_S16_LE;
        config.start_threshold = 1;
        config.stop_threshold = kCaptureBufferFrames;
        pcm_ = pcm_open(static_cast<unsigned>(card), kMicPcmDevice,
                        PCM_IN | PCM_NONBLOCK | PCM_NORESTART | PCM_MONOTONIC, &config);
        if (!pcm_is_ready(pcm_) || restart() < 0) {
            *error = pcm_get_error(pcm_);
            close();
            return false;
        }
        return true;
    }

    int read(void* data, int frames) override {
        const int n = pcm_readi(pcm_, data, static_cast<unsigned>(frames));
        return n >= 0 ? n : negative_errno();
    }

    int wait(int timeout_ms) override { return pcm_wait(pcm_, timeout_ms); }

    int restart() override {
        if (pcm_prepare(pcm_) != 0 || pcm_start(pcm_) != 0) return negative_errno();
        return 0;
    }

    std::string gains() override { return mixer_->mic_gains(); }

    void close() override {
        if (pcm_ != nullptr) pcm_close(pcm_);
        pcm_ = nullptr;
    }

private:
    static int negative_errno() { return errno != 0 ? -errno : -EIO; }

    std::shared_ptr<CardMixer> mixer_;
    pcm* pcm_ = nullptr;
};

}  // namespace w737
