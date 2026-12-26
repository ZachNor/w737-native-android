// SPDX-License-Identifier: Apache-2.0
// Host test of the Venus decoder and encoder cores and their Codec2 components, run by build-vendor-img.sh under
// ASan+UBSan and TSan. The checks are in the selftest headers, which the service also runs on the tablet (--self-test).

#include <cstdio>
#include <string>
#include <thread>
#include <vector>

#include "w737_c2_selftest.h"
#include "w737_codec2_selftest.h"
#include "w737_encoder_probe.h"
#include "w737_encoder_selftest.h"

int main() {
    const auto print = [](const std::string& line) {
        std::puts(line.c_str());
        std::fflush(stdout);
    };
    w737::codec2::selftest::RunAll(print);

    // Sessions in several threads share nothing.
    std::vector<std::thread> threads;
    for (int i = 0; i < 4; ++i) {
        threads.emplace_back([] { w737::codec2::selftest::TestProbe([](const std::string&) {}); });
    }
    for (std::thread& t : threads) t.join();

    w737::codec2::selftest::RunCodec2(print);
    w737::codec2::selftest::RunEncoder(print);
    std::puts("w737_codec2_test: PASS");
    return 0;
}
