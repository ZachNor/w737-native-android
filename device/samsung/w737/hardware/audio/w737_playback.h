// SPDX-License-Identifier: Apache-2.0
// Speaker playback logic, independent of AIDL and TinyALSA so it can be tested on the build host.
#pragma once

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cmath>
#include <cstdint>
#include <functional>
#include <string>
#include <utility>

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
inline constexpr int kPlaybackStartFrames = kPlaybackPeriodFrames * 2;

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
};

// Feeds one output stream into a PcmDevice. If the device fails, audio is dropped and the caller
// paces the stream itself, so audioserver keeps running; the device is retried after a delay.
class SpeakerPlayback {
public:
    using Clock = std::function<int64_t()>;  // monotonic milliseconds
    using Log = std::function<void(const std::string&)>;

    static constexpr int kWaitMs = 100;
    static constexpr int kStallLimitMs = 500;
    static constexpr int kMaxRecoveries = 3;
    static constexpr int64_t kRetryMs = 2000;

    SpeakerPlayback(PcmDevice* device, Clock clock, Log log)
        : device_(device), clock_(std::move(clock)), log_(std::move(log)) {}

    // Returns the number of frames that reached the device. The caller must pace the rest.
    int write(const int8_t* data, int frames, const std::atomic<bool>& stop) {
        if (!ensure_open()) return 0;
        int done = 0;
        int stalled_ms = 0;
        int recoveries = 0;
        while (done < frames && !stop.load(std::memory_order_acquire)) {
            const int n = device_->write(data + static_cast<size_t>(done) * kPlaybackFrameBytes,
                                         frames - done);
            if (n > 0) {
                done += std::min(n, frames - done);
                stalled_ms = 0;
                recoveries = 0;
                continue;
            }
            int error = n == 0 ? -EAGAIN : n;
            if (error == -EAGAIN) {
                const int ready = device_->wait(kWaitMs);
                if (ready > 0) {
                    // Counted until the next successful write, so this cannot spin forever.
                    if (++recoveries > kMaxRecoveries) return fail("no progress", -EIO, done);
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
            if (++recoveries > kMaxRecoveries) return fail("repeated underruns", error, done);
            const int prepared = device_->prepare();
            if (prepared < 0) return fail("prepare failed", prepared, done);
        }
        return done;
    }

    // Starts whatever is queued and returns how many frames are still to be played.
    int begin_drain() {
        if (!open_) return 0;
        const int queued = queued_frames();
        if (queued > 0) device_->start();
        return queued;
    }

    int queued_frames() {
        return open_ ? std::clamp(device_->queued_frames(), 0, kPlaybackBufferFrames) : 0;
    }

    void stop() {
        if (open_) device_->stop();
    }

    void close() {
        if (!open_) return;
        device_->stop();
        device_->close();
        open_ = false;
        if (xruns_ > 0) log_("speaker PCM closed after " + std::to_string(xruns_) + " underruns");
        xruns_ = 0;
    }

    bool is_open() const { return open_; }
    int xruns() const { return xruns_; }

private:
    bool ensure_open() {
        if (open_) return true;
        const int64_t now = clock_();
        if (now < retry_at_ms_) return false;
        std::string error;
        open_ = device_->open(&error);
        if (open_) {
            log_("speaker PCM open");
        } else {
            retry_at_ms_ = now + kRetryMs;
            log_("speaker PCM open failed: " + error);
        }
        return open_;
    }

    int fail(const char* what, int error, int done) {
        log_(std::string("speaker playback: ") + what + " (" + std::to_string(error) + ")");
        close();
        retry_at_ms_ = clock_() + kRetryMs;
        return done;
    }

    PcmDevice* device_;
    Clock clock_;
    Log log_;
    bool open_ = false;
    int xruns_ = 0;
    int64_t retry_at_ms_ = 0;
};

}  // namespace w737
