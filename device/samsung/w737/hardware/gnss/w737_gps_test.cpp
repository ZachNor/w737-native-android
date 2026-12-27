// SPDX-License-Identifier: Apache-2.0
// Host test of w737_gps_format.h
#include "w737_gps_format.h"

#include <cstdio>

using namespace w737;

static int failures = 0;
#define CHECK(cond) \
    do { \
        if (!(cond)) { \
            std::printf("FAIL line %d: %s\n", __LINE__, #cond); \
            ++failures; \
        } \
    } while (0)

int main() {
    QmiMessage start(3, 0x22);
    start.tlv(0x01, uint8_t{1}).tlv(0x10, uint32_t{1});
    CHECK((start.bytes() == Bytes{0, 3, 0, 0x22, 0, 11, 0, 1, 1, 0, 1, 0x10, 4, 0, 1, 0, 0, 0}));
    // The answers of the real modem on 2026-12-27: engine lock 4 = all sessions
    const Bytes lock{4, 0, 0, 0x3b, 0, 14, 0, 1, 4, 0, 0, 0, 0, 0, 0x10, 4, 0, 4, 0, 0, 0};
    QmiReply r;
    uint32_t v = 0;
    CHECK(r.parse(lock.data(), lock.size()) && r.type == 4 && r.message == 0x3b && r.get(0x10, &v) && v == 4);
    CHECK(!r.get(0x11, &v));
    for (size_t n = 0; n < lock.size(); ++n) CHECK(r.parse(lock.data(), n) == (n == 7 || n == 14));  // whole TLVs only
    NmeaSummary s;
    s.line("$GPGSV,2,1,05,02,45,120,33,05,30,200,,12,60,010,41,25,10,310,18*7A");
    s.line("$GPGSV,2,2,05,29,05,050,*4F\r\n");
    s.line("$GLGSV,1,1,01,70,40,100,25*55");
    CHECK(s.seen() == 6 && s.heard() == 4 && s.best() == 41 && !s.fix());
    s.line("$GPGGA,120000.00,0000.000,N,00000.000,E,1,05,1.2,10.0,M,,M,,*5E");
    CHECK(s.fix() && s.used() == 5);
    s.line("$GPGSV,1,1,01,02,45,120,30*4B");  // a new round replaces the old one
    CHECK(s.seen() == 2 && s.best() == 30);
    s.line("");
    s.line("$GP");
    s.line("$GPGSV");
    s.line("$GPGGA,,,,,,0,00,,,M,,M,,*66");
    CHECK(!s.fix());
    std::printf("w737_gps_test: %s (%d failures)\n", failures ? "FAIL" : "PASS", failures);
    return failures ? 1 : 0;
}
