// SPDX-License-Identifier: Apache-2.0
// Host test of the Venus decoder core, run by build-vendor-img.sh under ASan+UBSan and TSan.
// The checks are in w737_codec2_selftest.h, which the service also runs on the tablet (--self-test).

#include <cstdio>
#include <thread>
#include <vector>

#include "w737_codec2_selftest.h"

int main() {
    w737::codec2::selftest::RunAll([](const std::string& line) { std::puts(line.c_str()); });

    // Sessions in several threads share nothing.
    std::vector<std::thread> threads;
    for (int i = 0; i < 4; ++i) {
        threads.emplace_back([] { w737::codec2::selftest::TestProbe([](const std::string&) {}); });
    }
    for (std::thread& t : threads) t.join();

    std::puts("w737_codec2_test: PASS");
    return 0;
}
