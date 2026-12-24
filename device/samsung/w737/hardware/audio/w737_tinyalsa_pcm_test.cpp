// SPDX-License-Identifier: Apache-2.0
// Host test of the real TinyALSA pcm.c, as patched for the audio HAL, against a simulated kernel PCM.
// Built and run by tools/phase2a/build-vendor-components.sh.
//
// The simulation refuses the status/control mmap, as arm64 kernels do, so TinyALSA has to use
// SNDRV_PCM_IOCTL_SYNC_PTR. Without the APPL flag that call moves the kernel's pointer.

#include <cerrno>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <sound/asound.h>
#include <tinyalsa/pcm.h>

extern "C" {
#include "pcm_io.h"
int pcm_state(struct pcm* pcm);  // exported, but missing from the 2.0.0 header
}

namespace {

constexpr unsigned kPeriod = 960;
constexpr unsigned kBuffer = 4 * kPeriod;

int failures = 0;

void check(bool ok, const char* what) {
    if (!ok) {
        std::fprintf(stderr, "w737_tinyalsa_pcm_test: FAIL: %s\n", what);
        ++failures;
    }
}

// Follows sound/core/pcm_native.c and pcm_lib.c. Pointers never reach the boundary here.
struct Kernel {
    bool capture = true;
    int state = SNDRV_PCM_STATE_OPEN;
    unsigned long hw = 0, appl = 0, avail_min = 0, start_threshold = 0;
    int rewinds = 0, starts = 0;
    short poll_events = POLLIN;

    void set_appl(unsigned long value) {
        if (value < appl) ++rewinds;
        appl = value;
    }
    // Time passes: the DSP records or plays this many frames.
    void advance(unsigned frames) {
        if (state != SNDRV_PCM_STATE_RUNNING) return;
        hw += frames;
        if (capture ? hw - appl >= kBuffer : hw >= appl) state = SNDRV_PCM_STATE_XRUN;
    }
    void start() {
        ++starts;
        state = SNDRV_PCM_STATE_RUNNING;
    }
    int fail(int error) {
        errno = error;
        return -1;
    }
    int transfer(snd_xferi* x) {
        if (state == SNDRV_PCM_STATE_XRUN) return fail(EPIPE);
        if (capture && state == SNDRV_PCM_STATE_PREPARED && x->frames >= start_threshold) start();
        const unsigned long avail = capture ? hw - appl : hw + kBuffer - appl;
        if (avail == 0) return fail(EAGAIN);
        const unsigned long frames = x->frames < avail ? x->frames : avail;
        // Every frame carries its position, so a repeated frame shows.
        if (capture) {
            for (unsigned long i = 0; i < frames; ++i) {
                static_cast<uint32_t*>(x->buf)[i] = static_cast<uint32_t>(appl + i);
            }
        }
        appl += frames;
        x->result = static_cast<snd_pcm_sframes_t>(frames);
        if (!capture && state == SNDRV_PCM_STATE_PREPARED && appl - hw >= start_threshold) start();
        return 0;
    }
    int sync(snd_pcm_sync_ptr* s) {
        if (s->flags & SNDRV_PCM_SYNC_PTR_APPL) {
            s->c.control.appl_ptr = appl;
        } else {
            set_appl(s->c.control.appl_ptr);
        }
        if (s->flags & SNDRV_PCM_SYNC_PTR_AVAIL_MIN) {
            s->c.control.avail_min = avail_min;
        } else {
            avail_min = s->c.control.avail_min;
        }
        s->s.status.state = static_cast<snd_pcm_state_t>(state);
        s->s.status.hw_ptr = hw;
        return 0;
    }
};

Kernel kernel;

int fake_open(unsigned, unsigned, unsigned flags, void** data, snd_node*) {
    kernel = Kernel{};
    kernel.capture = (flags & PCM_IN) != 0;
    *data = &kernel;
    return 1000;  // never used as a real descriptor: every call goes through hw_ops
}

void fake_close(void*) {}

int fake_ioctl(void*, unsigned request, ...) {
    va_list args;
    va_start(args, request);
    void* arg = va_arg(args, void*);
    va_end(args);
    switch (request) {
        case static_cast<unsigned>(SNDRV_PCM_IOCTL_INFO):
            std::memset(arg, 0, sizeof(snd_pcm_info));
            return 0;
        case static_cast<unsigned>(SNDRV_PCM_IOCTL_SW_PARAMS): {
            auto* sw = static_cast<snd_pcm_sw_params*>(arg);
            kernel.avail_min = sw->avail_min;
            kernel.start_threshold = sw->start_threshold;
            sw->boundary = 1UL << 30;
            return 0;
        }
        case static_cast<unsigned>(SNDRV_PCM_IOCTL_HW_PARAMS):
            kernel.state = SNDRV_PCM_STATE_SETUP;
            return 0;
        case static_cast<unsigned>(SNDRV_PCM_IOCTL_TTSTAMP):
            return 0;
        case static_cast<unsigned>(SNDRV_PCM_IOCTL_PREPARE):
            kernel.state = SNDRV_PCM_STATE_PREPARED;
            kernel.appl = kernel.hw;  // as snd_pcm_do_reset()
            return 0;
        case static_cast<unsigned>(SNDRV_PCM_IOCTL_START):
            kernel.start();
            return 0;
        case static_cast<unsigned>(SNDRV_PCM_IOCTL_SYNC_PTR):
            return kernel.sync(static_cast<snd_pcm_sync_ptr*>(arg));
        case static_cast<unsigned>(SNDRV_PCM_IOCTL_READI_FRAMES):
        case static_cast<unsigned>(SNDRV_PCM_IOCTL_WRITEI_FRAMES):
            return kernel.transfer(static_cast<snd_xferi*>(arg));
        default:
            check(false, "unexpected ioctl");
            return kernel.fail(ENOTTY);
    }
}

void* fake_mmap(void*, void*, size_t, int, int, off_t) {
    errno = ENXIO;
    return MAP_FAILED;
}

int fake_munmap(void*, void*, size_t) { return 0; }

int fake_poll(void*, pollfd* pfd, nfds_t, int) {
    pfd->revents = kernel.poll_events;
    return 1;
}

// Same settings as TinyAlsaMic and TinyAlsaSpeaker.
pcm* open_pcm(unsigned direction, unsigned start_threshold) {
    pcm_config config{};
    config.channels = 2;
    config.rate = 48000;
    config.period_size = kPeriod;
    config.period_count = 4;
    config.format = PCM_FORMAT_S16_LE;
    config.start_threshold = start_threshold;
    config.stop_threshold = kBuffer;
    pcm* p = pcm_open(0, 1, direction | PCM_NONBLOCK | PCM_NORESTART | PCM_MONOTONIC, &config);
    check(pcm_is_ready(p), "pcm_open");
    check(pcm_prepare(p) == 0, "pcm_prepare");
    return p;
}

void test_capture() {
    pcm* p = open_pcm(PCM_IN, 1);
    check(pcm_start(p) == 0 && kernel.starts == 1, "pcm_start");
    uint32_t data[kPeriod];
    unsigned long expected = 0;
    for (int i = 0; i < 1000; ++i) {
        kernel.advance(kPeriod);
        check(pcm_wait(p, 20) == 1, "pcm_wait");
        if (pcm_readi(p, data, kPeriod) != static_cast<int>(kPeriod) || data[0] != expected ||
            data[kPeriod - 1] != expected + kPeriod - 1) {
            check(false, "each read continues where the last one ended");
            break;
        }
        expected += kPeriod;
        errno = 0;
        const int again = pcm_readi(p, data, kPeriod);
        if (again >= 0 || errno != EAGAIN) {
            check(false, "an empty PCM reports EAGAIN, not old data");
            break;
        }
        check(pcm_state(p) == PCM_STATE_RUNNING && kernel.appl == expected,
              "pcm_state leaves the read position alone");
    }
    check(kernel.avail_min == kPeriod, "avail_min is kept");

    // An overrun noticed by poll(): pcm_wait() asks for the state too.
    kernel.advance(kBuffer);
    kernel.poll_events = POLLIN | POLLERR;
    check(pcm_wait(p, 20) == -EPIPE && kernel.appl == expected, "pcm_wait reports the overrun");
    kernel.poll_events = POLLIN;
    check(pcm_readi(p, data, kPeriod) < 0 && errno == EPIPE, "pcm_readi reports the overrun");
    check(pcm_prepare(p) == 0 && pcm_start(p) == 0, "restart");
    expected = kernel.hw;
    kernel.advance(kPeriod);
    check(pcm_readi(p, data, kPeriod) == static_cast<int>(kPeriod) && data[0] == expected,
          "capture continues after the restart");
    check(kernel.rewinds == 0, "capture never moves the kernel's pointer back");
    pcm_close(p);
}

void test_playback() {
    pcm* p = open_pcm(PCM_OUT, 2 * kPeriod);
    const uint32_t data[kPeriod] = {};
    for (unsigned i = 1; i <= 3; ++i) {
        check(pcm_writei(p, data, kPeriod) == static_cast<int>(kPeriod), "pcm_writei");
        check(kernel.appl == i * kPeriod, "writes are queued one after the other");
    }
    check(kernel.starts == 1, "playback starts at the threshold");
    check(pcm_state(p) == PCM_STATE_RUNNING && kernel.appl == 3 * kPeriod,
          "pcm_state leaves the write position alone");
    pcm_close(p);

    // Below the start threshold the HAL asks for the queued frames, then starts by hand.
    p = open_pcm(PCM_OUT, 2 * kPeriod);
    check(pcm_writei(p, data, kPeriod) == static_cast<int>(kPeriod), "short write");
    unsigned avail = 0;
    timespec stamp{};
    check(pcm_get_htimestamp(p, &avail, &stamp) == 0 && avail == kBuffer - kPeriod, "queued frames");
    check(pcm_start(p) == 0 && kernel.starts == 1 && kernel.appl == kPeriod, "a short sound is kept");
    check(kernel.rewinds == 0, "playback never moves the kernel's pointer back");
    pcm_close(p);
}

}  // namespace

// Replaces pcm_hw.c.
extern "C" const pcm_ops hw_ops = {fake_open, fake_close, fake_ioctl, fake_mmap, fake_munmap, fake_poll};

int main() {
    test_capture();
    test_playback();
    if (failures != 0) return 1;
    std::printf("w737_tinyalsa_pcm_test: OK\n");
    return 0;
}
