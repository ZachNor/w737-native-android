// SPDX-License-Identifier: Apache-2.0
// Playback logic for the speakers and the headphones, independent of AIDL and TinyALSA so it can be
// tested on the build host.
#pragma once

#include "w737_speaker_protector.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace w737 {

// hw:Book2,0 (MultiMedia1 -> SLIMBUS_0_RX), as used for the speakers by the UCM profile on Debian.
// q6asm-dai accepts S16_LE at 48 kHz only, with periods in steps of 480 frames.
inline constexpr unsigned kSpeakerPcmDevice = 0;
inline constexpr int kPlaybackRate = 48000;
inline constexpr int kPlaybackChannels = 2;
inline constexpr int kPlaybackFrameBytes = kPlaybackChannels * 2;
inline constexpr int kPlaybackPeriodFrames = 960;
inline constexpr int kPlaybackPeriodCount = 4;
inline constexpr int kPlaybackBufferFrames = kPlaybackPeriodFrames * kPlaybackPeriodCount;
// Start only with a full buffer. The DSP takes two periods at once when it starts, so starting with
// two leaves nothing queued and underruns immediately.
inline constexpr int kPlaybackStartFrames = kPlaybackBufferFrames;

// The states and commands of the AIDL StreamDescriptor that this HAL uses.
enum class StreamState { kStandby, kIdle, kActive, kPaused, kDraining };
enum class StreamCommand { kStart, kBurst, kDrain, kPause, kFlush, kStandby };

inline StreamState next_stream_state(bool is_input, StreamState state, StreamCommand command) {
    switch (command) {
        case StreamCommand::kStart:
            if (state == StreamState::kStandby) return StreamState::kIdle;
            if (state == StreamState::kPaused || state == StreamState::kDraining) {
                return StreamState::kActive;
            }
            return state;
        case StreamCommand::kBurst:
            if (state == StreamState::kIdle || state == StreamState::kPaused) {
                return StreamState::kActive;
            }
            return state == StreamState::kDraining ? StreamState::kIdle : state;
        case StreamCommand::kDrain:
            return is_input ? StreamState::kStandby : StreamState::kIdle;
        case StreamCommand::kPause:
            return StreamState::kPaused;
        case StreamCommand::kFlush:
            // An output must report IDLE: only then does the framework send standby, which closes the
            // PCM. An input goes straight to STANDBY.
            return is_input ? StreamState::kStandby : StreamState::kIdle;
        case StreamCommand::kStandby:
            return StreamState::kStandby;
    }
    return state;
}

// Gain controls, with the raw value that means 0 dB and the step size (0 = report the raw value only).
struct GainControl {
    const char* name;
    int zero_raw;
    double db_per_step;
};
inline constexpr GainControl kSpeakerGainControls[] = {
        {"RX7 Digital Volume", 84, 1.0},     {"RX8 Digital Volume", 84, 1.0},
        {"RX7 Mix Digital Volume", 84, 1.0}, {"RX8 Mix Digital Volume", 84, 1.0},
        {"SpkrLeft PA Volume", 0, 1.5},      {"SpkrRight PA Volume", 0, 1.5},
};
// While a compander (COMP1/2) is on, it controls the headphone amplifier and the driver ignores
// HPHL/HPHR Volume. The dB scale the driver gives for those two is not plausible, so none is printed.
inline constexpr GainControl kHeadphoneGainControls[] = {
        {"RX1 Digital Volume", 84, 1.0}, {"RX2 Digital Volume", 84, 1.0},
        {"HPHL Volume", 0, 0.0},         {"HPHR Volume", 0, 0.0},
        {"COMP1 Switch", 0, 0.0},        {"COMP2 Switch", 0, 0.0},
};

// Describes the gains returned by read(name, &raw), e.g. "RX7 Digital Volume=84 (+0.0 dB), ...".
template <size_t N>
std::string describe_gains(const GainControl (&controls)[N],
                           const std::function<bool(const char*, int*)>& read) {
    std::string out;
    for (const GainControl& control : controls) {
        if (!out.empty()) out += ", ";
        out += control.name;
        int raw = 0;
        if (!read(control.name, &raw)) {
            out += "=unreadable";
            continue;
        }
        char text[48];
        if (control.db_per_step == 0.0) {
            std::snprintf(text, sizeof(text), "=%d", raw);
        } else {
            std::snprintf(text, sizeof(text), "=%d (%+.1f dB)", raw,
                          (raw - control.zero_raw) * control.db_per_step);
        }
        out += text;
    }
    return out;
}

// Level of a 16-bit sample peak in dBFS, -96 for silence.
inline int peak_dbfs(int peak) {
    if (peak <= 0) return -96;
    return static_cast<int>(std::lround(20.0 * std::log10(peak / 32768.0)));
}

// Maps a linear master volume to "RX7/RX8 Digital Volume" (1 dB steps, 0 = -84 dB). Never goes above
// unity_raw, the level set by the mixer path.
inline int master_volume_to_raw(float volume, bool mute, int unity_raw) {
    if (mute || !(volume > 0.0f)) return 0;
    if (volume >= 1.0f) return unity_raw;
    const int steps = static_cast<int>(std::lround(20.0f * std::log10(volume)));
    return std::clamp(unity_raw + steps, 0, unity_raw);
}

// Errors are returned as negative errno values.
class PcmDevice {
public:
    virtual ~PcmDevice() = default;
    virtual bool open(std::string* error) = 0;               // routes the mixer and opens the PCM
    virtual int write(const void* data, int frames) = 0;     // frames taken; -EAGAIN if full
    virtual int wait(int timeout_ms) = 0;                    // >0 writable, 0 timeout
    virtual int prepare() = 0;                               // recover from an underrun
    virtual void start() = 0;                                // start below the start threshold
    virtual int queued_frames() = 0;                         // written but not yet played
    virtual void stop() = 0;                                 // drop queued audio
    virtual void close() = 0;
    virtual const char* name() { return "speaker"; }         // the output last opened, for the log
    // Whether another output was selected since the last open() or the last call.
    virtual bool take_route_change() { return false; }
};

// Where an output stream goes. Called by the thread of the stream only.
class OutputPlayback {
public:
    virtual ~OutputPlayback() = default;
    // Returns the number of frames that were taken. The caller must pace the rest.
    virtual int write(const int8_t* data, int frames, const std::atomic<bool>& stop) = 0;
    virtual int begin_drain() = 0;    // frames that still have to leave this device
    virtual int queued_frames() = 0;  // taken, but not heard yet
    virtual int latency_ms() = 0;
    virtual void stop() = 0;
    // Side effects of the commands other than bursts and drains
    virtual void on_command(StreamCommand command) = 0;
    virtual void close() = 0;
    virtual bool is_open() const = 0;
};

// For the speakers. The amplifier adds 12 dB to the ceiling. -3 dBFS and 120 Hz were clean, but thin and too quiet.
// Chosen by ear at full volume: without gain a little quiet, +6 dB distorts slightly.
inline constexpr SpeakerLimits kSpeakerLimits{-1.0, 65.0, 3.0};

// Feeds one output stream into a PcmDevice. If the device fails, audio is dropped and the caller
// paces the stream itself, so audioserver keeps running.
//
// Every PCM restart reconfigures the SLIMbus port while the amplifiers are on, which is a loud pop at
// any volume. So a second underrun within kXrunWindowMs, or any other failure, closes the PCM and
// keeps it silent for a time that doubles with each further failure.
class SpeakerPlayback final : public OutputPlayback {
public:
    using Clock = std::function<int64_t()>;  // monotonic milliseconds
    using Log = std::function<void(const std::string&)>;

    static constexpr int kWaitMs = 100;
    static constexpr int kStallLimitMs = 500;
    static constexpr int kMaxEmptyWakeups = 3;
    static constexpr int64_t kXrunWindowMs = 10'000;
    static constexpr int64_t kMinMuteMs = 10'000;
    static constexpr int64_t kMaxMuteMs = 160'000;
    static constexpr int64_t kStableMs = 60'000;  // playing this long resets the mute time

    // limits is asked each time the speakers open; without it nothing is limited.
    SpeakerPlayback(PcmDevice* device, Clock clock, Log log, std::function<SpeakerLimits()> limits = {})
        : device_(device), clock_(std::move(clock)), log_(std::move(log)), limits_(std::move(limits)) {}

    // Returns the number of frames that reached the device. The caller must pace the rest.
    int write(const int8_t* data, int frames, const std::atomic<bool>& stop) override {
        if (device_->take_route_change()) {
            // Never change the mixer under a running PCM: close it, and open() then switches.
            close();
            muted_until_ms_ = 0;  // that was the other output
        }
        if (!ensure_open()) return 0;
        if (protector_.active() && frames > 0) {
            const size_t samples = static_cast<size_t>(frames) * kPlaybackChannels;
            limited_.resize(samples);
            std::memcpy(limited_.data(), data, samples * sizeof(int16_t));
            protector_.process(limited_.data(), frames);
            data = reinterpret_cast<const int8_t*>(limited_.data());
        }
        int done = 0;
        int stalled_ms = 0;
        int empty_wakeups = 0;
        while (done < frames && !stop.load(std::memory_order_acquire)) {
            const int n = device_->write(data + static_cast<size_t>(done) * kPlaybackFrameBytes,
                                         frames - done);
            if (n > 0) {
                const int taken = std::min(n, frames - done);
                update_peak(data + static_cast<size_t>(done) * kPlaybackFrameBytes, taken);
                done += taken;
                written_ += taken;
                stalled_ms = 0;
                empty_wakeups = 0;
                continue;
            }
            int error = n == 0 ? -EAGAIN : n;
            if (error == -EAGAIN) {
                const int ready = device_->wait(kWaitMs);
                if (ready > 0) {
                    // Counted until the next successful write, so this cannot spin forever.
                    if (++empty_wakeups > kMaxEmptyWakeups) return fail("no progress", -EIO, done);
                    continue;
                }
                if (ready == 0) {
                    stalled_ms += kWaitMs;
                    if (stalled_ms >= kStallLimitMs) return fail("DSP stalled", -ETIMEDOUT, done);
                    continue;
                }
                error = ready;
            }
            if (error == -EINTR) continue;
            if (error != -EPIPE && error != -ESTRPIPE) return fail("write failed", error, done);
            ++xruns_;
            const int64_t now = clock_();
            const bool repeated = last_xrun_ms_ >= 0 && now - last_xrun_ms_ < kXrunWindowMs;
            last_xrun_ms_ = now;
            if (repeated) return fail("repeated underruns", error, done);
            log_(name() + " underrun, refilling");
            // Only prepares the PCM: it starts again once kPlaybackStartFrames are queued.
            const int prepared = device_->prepare();
            if (prepared < 0) return fail("prepare failed", prepared, done);
        }
        return done;
    }

    // Starts whatever is queued and returns how many frames are still to be played.
    int begin_drain() override {
        if (!open_) return 0;
        const int queued = queued_frames();
        if (queued > 0) device_->start();
        return queued;
    }

    int latency_ms() override { return kPlaybackBufferFrames * 1000 / kPlaybackRate; }

    int queued_frames() override {
        return open_ ? std::clamp(device_->queued_frames(), 0, kPlaybackBufferFrames) : 0;
    }

    void stop() override {
        if (open_) device_->stop();
    }

    // Applies the side effect of a command on the PCM. Bursts and drains go through write() and
    // begin_drain().
    void on_command(StreamCommand command) override {
        if (command == StreamCommand::kPause || command == StreamCommand::kFlush) stop();
        if (command == StreamCommand::kStandby) close();
    }

    void close() override {
        if (!open_) return;
        device_->stop();
        device_->close();
        open_ = false;
        // The peak shows whether the software volume really attenuated the samples.
        log_(name() + " PCM closed: " + std::to_string(written_) + " frames, peak " +
             std::to_string(peak_dbfs(peak_)) + " dBFS, " + std::to_string(xruns_) + " underruns");
        if (protector_.active()) {
            char text[200];
            std::snprintf(text, sizeof(text),
                          " protection: gain %+.1f dB, ceiling %.1f dBFS, high-pass %.0f Hz, active %lld of %lld ms, "
                          "down to %.1f dB, %lld samples came in at full scale",
                          protector_.limits().gain_db, protector_.limits().ceiling_db,
                          protector_.limits().high_pass_hz,
                          static_cast<long long>(protector_.limited_ms()),
                          static_cast<long long>(protector_.total_ms()), protector_.deepest_db(),
                          static_cast<long long>(protector_.full_scale_samples()));
            log_(name() + text);
        }
        xruns_ = 0;
    }

    bool is_open() const override { return open_; }
    int xruns() const { return xruns_; }
    int peak() const { return peak_; }

private:
    std::string name() { return device_->name(); }

    bool ensure_open() {
        if (open_) return true;
        const int64_t now = clock_();
        if (now < muted_until_ms_) return false;
        std::string error;
        open_ = device_->open(&error);
        if (open_) {
            opened_at_ms_ = now;
            written_ = 0;
            peak_ = 0;
            protector_.reset(limits_ && name() == "speaker" ? limits_() : SpeakerLimits{});
            log_(name() + " PCM open: period " + std::to_string(kPlaybackPeriodFrames) + ", buffer " +
                 std::to_string(kPlaybackBufferFrames) + ", start at " +
                 std::to_string(kPlaybackStartFrames) + " frames");
        } else {
            log_(name() + " PCM open failed: " + error);
            mute(now);
        }
        return open_;
    }

    int fail(const char* what, int error, int done) {
        log_(name() + " playback: " + what + " (" + std::to_string(error) + ")");
        const int64_t now = clock_();
        if (now - opened_at_ms_ >= kStableMs) mute_ms_ = kMinMuteMs;
        close();
        mute(now);
        return done;
    }

    void mute(int64_t now) {
        muted_until_ms_ = now + mute_ms_;
        log_(name() + " muted for " + std::to_string(mute_ms_ / 1000) + " s");
        mute_ms_ = std::min(mute_ms_ * 2, kMaxMuteMs);
    }

    void update_peak(const int8_t* data, int frames) {
        for (int i = 0; i < frames * kPlaybackChannels; ++i) {
            int16_t sample;
            std::memcpy(&sample, data + static_cast<size_t>(i) * sizeof(sample), sizeof(sample));
            peak_ = std::max(peak_, std::abs(static_cast<int>(sample)));
        }
    }

    PcmDevice* device_;
    Clock clock_;
    Log log_;
    std::function<SpeakerLimits()> limits_;
    SpeakerProtector protector_;
    std::vector<int16_t> limited_;
    bool open_ = false;
    int xruns_ = 0;
    int peak_ = 0;
    int64_t written_ = 0;
    int64_t opened_at_ms_ = 0;
    int64_t last_xrun_ms_ = -1;
    int64_t muted_until_ms_ = 0;
    int64_t mute_ms_ = kMinMuteMs;
};

}  // namespace w737
