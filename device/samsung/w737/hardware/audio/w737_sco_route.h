// SPDX-License-Identifier: Apache-2.0
// Sends the primary output and input of the audio HAL to a Bluetooth headset during a call (see common/w737_sco.h).
// While the framework has not chosen the headset, both classes only pass everything on.
#pragma once

#include "../common/w737_sco_socket.h"
#include "w737_capture.h"
#include "w737_playback.h"

#include <atomic>
#include <memory>
#include <utility>

namespace w737 {

struct ScoRoute {
    ScoRoute(ScoClient::Log log, bool keep) : client(std::move(log), keep) {}
    std::atomic<bool> output{false}, input{false};  // the headset is the sink or the source of a patch
    ScoClient client;
};

class ScoPlayback final : public OutputPlayback {
public:
    ScoPlayback(std::unique_ptr<OutputPlayback> card, std::shared_ptr<ScoRoute> route)
        : card_(std::move(card)), route_(std::move(route)) {}
    ~ScoPlayback() override { close(); }

    int write(const int8_t* data, int frames, const std::atomic<bool>& stop) override {
        if (!route_->output) {
            leave();
            return card_->write(data, frames, stop);
        }
        if (!on_) {
            card_->close();
            route_->client.use();
            on_ = true;
        }
        pcm_.resize(static_cast<size_t>(frames) * 2);
        std::memcpy(pcm_.data(), data, pcm_.size() * 2);
        route_->client.write(pcm_.data(), static_cast<size_t>(frames));
        return 0;  // the stream worker keeps the time of what the card did not take
    }
    int begin_drain() override { return on_ ? 0 : card_->begin_drain(); }
    int queued_frames() override { return on_ ? 0 : card_->queued_frames(); }
    int latency_ms() override { return on_ ? 60 : card_->latency_ms(); }
    void stop() override {
        if (!on_) card_->stop();
    }
    void on_command(StreamCommand command) override {
        if (on_ && command == StreamCommand::kStandby) leave();
        card_->on_command(command);
    }
    void close() override {
        leave();
        card_->close();
    }
    bool is_open() const override { return on_ || card_->is_open(); }

private:
    void leave() {
        if (on_) route_->client.release();
        on_ = false;
    }
    const std::unique_ptr<OutputPlayback> card_;
    const std::shared_ptr<ScoRoute> route_;
    std::vector<int16_t> pcm_;
    bool on_{false};
};

class ScoCapture final : public InputCapture {
public:
    ScoCapture(std::unique_ptr<InputCapture> mic, std::shared_ptr<ScoRoute> route)
        : mic_(std::move(mic)), route_(std::move(route)) {}
    ~ScoCapture() override { close(); }

    void on_command(StreamCommand command) override {
        if (command == StreamCommand::kFlush || command == StreamCommand::kDrain || command == StreamCommand::kStandby) {
            leave();
        }
        // With the headset the microphones of the tablet stay off
        if (command != StreamCommand::kStart || !route_->input) mic_->on_command(command);
    }
    int read(void* out, int frames, const std::atomic<bool>& stop) override {
        if (!route_->input) {
            if (on_) {
                leave();
                mic_->on_command(StreamCommand::kStart);
            }
            return mic_->read(out, frames, stop);
        }
        if (!on_) {
            mic_->close();
            route_->client.use();
            on_ = true;
        }
        route_->client.read(static_cast<int16_t*>(out), static_cast<size_t>(frames), stop);
        return frames;
    }
    int take_lost_frames() override { return on_ ? 0 : mic_->take_lost_frames(); }
    void close() override {
        leave();
        mic_->close();
    }

private:
    void leave() {
        if (on_) route_->client.release();
        on_ = false;
    }
    const std::unique_ptr<InputCapture> mic_;
    const std::shared_ptr<ScoRoute> route_;
    bool on_{false};
};

}  // namespace w737
