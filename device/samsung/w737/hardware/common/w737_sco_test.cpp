// SPDX-License-Identifier: Apache-2.0
// Host test of w737_sco.h and w737_sco_socket.h.
#include "w737_sco_socket.h"

#include <cstdio>

using namespace w737;

static int failures = 0;
#define CHECK(cond)                                             \
    do {                                                        \
        if (!(cond)) {                                          \
            std::printf("FAIL line %d: %s\n", __LINE__, #cond); \
            ++failures;                                         \
        }                                                       \
    } while (0)

// As Android sends it: sound to the PCM pins (data path 1)
static std::vector<uint8_t> setup(bool accept, uint8_t air) {
    const size_t head = accept ? 6 : 2;
    std::vector<uint8_t> c(3 + head + 57, 0xEE);
    c[0] = accept ? 0x3E : 0x3D;
    c[1] = 0x04;
    c[2] = static_cast<uint8_t>(head + 57);
    c[3 + head + 8] = air;
    c[3 + head + 48] = c[3 + head + 49] = 1;
    return c;
}

static void test_command() {
    for (const bool accept : {false, true}) {
        for (const uint8_t air : {uint8_t{2}, uint8_t{5}}) {
            ScoTap tap;
            auto c = setup(accept, air);
            const auto before = c;
            tap.on_command(&c);
            const size_t p = accept ? 9 : 5;  // behind the address or the handle
            const uint32_t bandwidth = air == 5 ? 32000 : 16000;
            CHECK(c.size() == before.size() && c[p + 48] == 0 && c[p + 49] == 0);
            CHECK((c[p + 22] | c[p + 23] << 8) == static_cast<int>(bandwidth) && c[p + 24] == 0);
            CHECK(c[p + 30] == 4 && c[p + 35] == 4 && c[p + 40] == 16 && c[p + 42] == 16 && c[p + 44] == 2);
            CHECK(std::vector<uint8_t>(c.begin(), c.begin() + static_cast<long>(p) + 22) ==
                  std::vector<uint8_t>(before.begin(), before.begin() + static_cast<long>(p) + 22));
            CHECK(c[p + 52] == 0xEE && c.back() == 0xEE);  // latency, packet types and retransmission stay
        }
    }
    ScoTap tap;
    std::vector<uint8_t> other{0x03, 0x0C, 0x00}, cut{0x3D, 0x04, 59, 1, 2}, empty;
    const auto o = other, k = cut;
    tap.on_command(&other);
    tap.on_command(&cut);
    tap.on_command(&empty);
    CHECK(other == o && cut == k);
}

static std::vector<uint8_t> opened(int handle) {
    std::vector<uint8_t> e(19);
    e[0] = 0x2C;
    e[1] = 17;
    e[3] = static_cast<uint8_t>(handle);
    e[4] = static_cast<uint8_t>(handle >> 8);
    return e;
}

static void test_call() {
    ScoTap tap;
    std::vector<int> rates;
    std::vector<int16_t> heard;
    tap.connect([&](int r) { rates.push_back(r); },
                [&](const int16_t* s, size_t n) { heard.insert(heard.end(), s, s + n); }, nullptr);
    auto c = setup(false, 5);
    tap.on_command(&c);
    std::vector<uint8_t> reply, packet{0x81, 0x00, 4, 1, 0, 2, 0};
    CHECK(!tap.on_packet(packet, &reply) && reply.empty());  // no call yet
    const int16_t early = 7;
    tap.speak(&early, 1);
    tap.on_event(opened(0x181));
    packet[1] = 0x01;
    CHECK(tap.rate() == 16000 && rates == std::vector<int>{16000});
    const int16_t voice[3] = {100, -200, 300};
    tap.speak(voice, 3);
    CHECK(tap.on_packet(packet, &reply) && heard == (std::vector<int16_t>{1, 2}));
    CHECK(reply == (std::vector<uint8_t>{0x81, 0x01, 4, 100, 0, 0x38, 0xFF}));
    packet[1] = 0x21;  // "no data received"
    CHECK(tap.on_packet(packet, &reply) && heard == (std::vector<int16_t>{1, 2, 0, 0}));
    CHECK(reply == (std::vector<uint8_t>{0x81, 0x01, 4, 0x2C, 1, 0, 0}));
    packet[0] = 0x80;
    CHECK(!tap.on_packet(packet, &reply));  // another handle
    tap.on_event({0x05, 4, 0, 0x80, 0x01, 0x13});
    CHECK(tap.rate() == 16000);
    tap.on_event({0x05, 4, 0, 0x81, 0x01, 0x13});
    CHECK(tap.rate() == 0 && rates == (std::vector<int>{16000, 0}));
    tap.on_event({0x2C});  // damaged

    // The numbers of a call and the kept sound
    ScoNumbers numbers;
    int16_t last = 0;
    const int16_t loud[5] = {32767, -32768, 32767, 0, 100};
    numbers.sound(loud, 5, &last);
    CHECK(numbers.top == 3 && numbers.jumps == 2 && numbers.peak == 32768 && last == 100);
    std::vector<int16_t> kept;
    tap.keep([&](const std::vector<int16_t>& s) { kept = s; });
    tap.on_event(opened(0x181));
    tap.on_packet({0x81, 0x11, 4, 1, 0, 2, 0}, &reply);
    tap.on_sent(5000);
    tap.on_event({0x05, 4, 0, 0x81, 0x01, 0x13});
    CHECK(kept == (std::vector<int16_t>{1, 2}));
    CHECK(!tap.on_packet({}, &reply));
}

static void test_rate_step() {
    for (const int factor : {3, 6}) {
        RateStep up(factor), down(factor);
        std::vector<int16_t> low, high, back;
        const double turn = 2 * 3.14159265358979 * 500 * factor / 48000;  // 500 Hz
        for (int i = 0; i < 4000; ++i) low.push_back(static_cast<int16_t>(std::lround(10000 * std::sin(turn * i))));
        up.up(low.data(), low.size(), &high);
        CHECK(high.size() == low.size() * static_cast<size_t>(factor) * 2);
        down.down(high.data(), high.size() / 2, &back);
        CHECK(back.size() == low.size());
        double peak = 0;
        for (size_t i = 1000; i < back.size(); ++i) peak = std::max(peak, std::fabs(static_cast<double>(back[i])));
        CHECK(peak > 9500 && peak < 10500);
        // 7 kHz must not come back as a low tone at 8 kHz, nor 12 kHz at 16 kHz
        RateStep alias(factor);
        std::vector<int16_t> tone, folded;
        const double fast = 2 * 3.14159265358979 * (factor == 6 ? 7000 : 12000) / 48000;
        for (int i = 0; i < 9600; ++i) {
            const auto s = static_cast<int16_t>(std::lround(10000 * std::sin(fast * i)));
            tone.push_back(s);
            tone.push_back(s);
        }
        alias.down(tone.data(), tone.size() / 2, &folded);
        peak = 0;
        for (size_t i = 100; i < folded.size(); ++i) peak = std::max(peak, std::fabs(static_cast<double>(folded[i])));
        CHECK(peak < 200);
    }
}

static void test_socket() {
    static ScoTap tap;
    static ScoServer server(tap, ::getuid());
    CHECK(server.start());
    tap.connect([](int r) { server.rate(r); }, [](const int16_t* s, size_t n) { server.sound(s, n); }, nullptr);
    ScoClient client([](const std::string&) {});
    client.use();
    auto c = setup(false, 2);
    tap.on_command(&c);
    tap.on_event(opened(5));
    const std::atomic<bool> stop{false};
    std::vector<int16_t> out(960), in(960, 3000);
    std::vector<uint8_t> packet(3 + 120), reply;
    packet[0] = 5;
    packet[2] = 120;
    for (size_t i = 3; i < packet.size(); i += 2) packet[i + 1] = 0x10;  // 4096
    int heard = 0, spoken = 0;
    for (int i = 0; i < 200 && (heard == 0 || spoken == 0); ++i) {
        CHECK(tap.on_packet(packet, &reply));
        client.write(in.data(), 480);
        client.read(out.data(), 480, stop);
        for (const int16_t s : out) heard += s > 3000;
        for (size_t k = 3; k + 1 < reply.size(); k += 2) spoken += static_cast<int16_t>(reply[k] | reply[k + 1] << 8) > 2000;
    }
    CHECK(heard > 0 && spoken > 0);
    tap.end();
    client.release();
}

int main() {
    test_command();
    test_call();
    test_rate_step();
    test_socket();
    std::printf("w737_sco_test: %s (%d failures)\n", failures ? "FAIL" : "PASS", failures);
    return failures ? 1 : 0;
}
