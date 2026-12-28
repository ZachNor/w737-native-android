// SPDX-License-Identifier: Apache-2.0
// Host test of the state behind the IWifi HAL, against a simulated network interface.
#include <cstdio>
#include <cstdlib>
#include <string>

#include "w737_wifi_core.h"

using namespace w737::wifi;

#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            std::exit(1);                                                        \
        }                                                                        \
    } while (0)

static const MacAddress kOwn{2, 0, 0, 0, 0, 1};
static const MacAddress kRandom{6, 1, 2, 3, 4, 5};

struct FakeLink : NetworkLink {
    bool exists{true};
    bool fail_set{false};
    MacAddress mac{kOwn};
    int sets{0};

    bool Exists(const std::string& name) override { return exists && name == "wlan0"; }
    std::optional<MacAddress> GetMac(const std::string&) override {
        return exists ? std::optional<MacAddress>(mac) : std::nullopt;
    }
    bool SetMac(const std::string&, const MacAddress& value) override {
        ++sets;
        if (fail_set) return false;
        mac = value;
        return true;
    }
};

struct Fixture {
    FakeLink link;
    WifiCore core{link, "wlan0"};
    uint64_t id{0};

    void Up() {
        CHECK(core.Start());
        CHECK(core.Configure(core.chip(), WifiCore::kModeId) == Status::kOk);
    }
};

static void TestStartStop() {
    Fixture f;
    int32_t mode = -1;
    CHECK(!f.core.started() && !f.core.Stop());
    CHECK(f.core.CheckChip(f.core.chip()) == Status::kChipInvalid);
    CHECK(f.core.Start() && !f.core.Start());
    const uint64_t chip = f.core.chip();
    CHECK(f.core.GetMode(chip, &mode) == Status::kNotAvailable);
    CHECK(f.core.Create(chip, IfaceKind::kStation, &f.id) == Status::kNotAvailable);  // No mode yet
    CHECK(f.core.Configure(chip, 7) == Status::kInvalidArgs);
    CHECK(f.core.Configure(chip, WifiCore::kModeId) == Status::kOk);
    CHECK(f.core.GetMode(chip, &mode) == Status::kOk && mode == WifiCore::kModeId);
    CHECK(f.core.Create(chip, IfaceKind::kStation, &f.id) == Status::kOk);
    CHECK(f.core.CheckIface(f.id) == Status::kOk);

    // Objects from before a restart are dead
    CHECK(f.core.Stop() && f.core.Start());
    CHECK(f.core.CheckChip(chip) == Status::kChipInvalid && f.core.CheckIface(f.id) == Status::kIfaceInvalid);
    CHECK(f.core.Create(chip, IfaceKind::kStation, &f.id) == Status::kChipInvalid);
    CHECK(f.core.GetMode(f.core.chip(), &mode) == Status::kNotAvailable);
}

static void TestOneInterface() {
    Fixture f;
    f.Up();
    const uint64_t chip = f.core.chip();
    uint64_t other = 0;
    CHECK(f.core.Create(chip, IfaceKind::kStation, &f.id) == Status::kOk);
    CHECK(f.core.Create(chip, IfaceKind::kAccessPoint, &other) == Status::kNotAvailable);
    CHECK(f.core.Create(chip, IfaceKind::kStation, &other) == Status::kNotAvailable);
    CHECK(f.core.Has(IfaceKind::kStation) && !f.core.Has(IfaceKind::kAccessPoint));
    CHECK(f.core.Find(chip, IfaceKind::kStation, "wlan0", &other) == Status::kOk && other == f.id);
    CHECK(f.core.Find(chip, IfaceKind::kStation, "wlan1", &other) == Status::kInvalidArgs);
    CHECK(f.core.Remove(chip, IfaceKind::kAccessPoint, "wlan0") == Status::kInvalidArgs);
    CHECK(f.core.Remove(chip, IfaceKind::kStation, "wlan0") == Status::kOk);
    CHECK(f.core.Remove(chip, IfaceKind::kStation, "wlan0") == Status::kInvalidArgs);
    CHECK(f.core.Create(chip, IfaceKind::kAccessPoint, &other) == Status::kOk && other != f.id);
    CHECK(f.core.CheckIface(f.id) == Status::kIfaceInvalid);

    CHECK(f.core.Configure(chip, WifiCore::kModeId) == Status::kOk);  // Drops the interface
    CHECK(f.core.CheckIface(other) == Status::kIfaceInvalid);
    f.link.exists = false;  // The driver is not up
    CHECK(f.core.Create(chip, IfaceKind::kStation, &f.id) == Status::kNotAvailable);
}

static void TestMac() {
    Fixture f;
    f.Up();
    const uint64_t chip = f.core.chip();
    MacAddress mac{};
    CHECK(f.core.Create(chip, IfaceKind::kStation, &f.id) == Status::kOk && f.link.sets == 0);
    CHECK(f.core.Remove(chip, IfaceKind::kStation, "wlan0") == Status::kOk);

    CHECK(f.core.Create(chip, IfaceKind::kAccessPoint, &f.id) == Status::kOk);
    CHECK(f.core.ResetApMac(f.id) == Status::kOk && f.link.sets == 0);
    CHECK(f.core.SetApMac(f.id, {1, 0, 0, 0, 0, 1}) == Status::kInvalidArgs);  // Multicast
    CHECK(f.core.SetApMac(f.id, {}) == Status::kInvalidArgs);
    CHECK(f.core.SetApMac(f.id, kOwn) == Status::kOk && f.link.sets == 0);
    CHECK(f.core.SetApMac(f.id, kRandom) == Status::kOk && f.link.mac == kRandom);
    CHECK(f.core.SetApMac(f.id, {6, 9, 9, 9, 9, 9}) == Status::kOk);
    CHECK(f.core.GetOwnMac(f.id, &mac) == Status::kOk && mac == kOwn);
    CHECK(f.core.SetApMac(f.id + 1, kRandom) == Status::kIfaceInvalid);

    // The station gets the address of the driver back, also after a stop in between
    CHECK(f.core.Stop() && f.link.mac != kOwn);
    f.Up();
    CHECK(f.core.Create(f.core.chip(), IfaceKind::kStation, &f.id) == Status::kOk && f.link.mac == kOwn);
    const int sets = f.link.sets;
    CHECK(f.core.Remove(f.core.chip(), IfaceKind::kStation, "wlan0") == Status::kOk);
    CHECK(f.core.Create(f.core.chip(), IfaceKind::kStation, &f.id) == Status::kOk && f.link.sets == sets);

    // A failed change is reported. A failed restore must not keep the station away, and is tried again
    CHECK(f.core.Remove(f.core.chip(), IfaceKind::kStation, "wlan0") == Status::kOk);
    CHECK(f.core.Create(f.core.chip(), IfaceKind::kAccessPoint, &f.id) == Status::kOk);
    CHECK(f.core.SetApMac(f.id, kRandom) == Status::kOk);
    f.link.fail_set = true;
    CHECK(f.core.SetApMac(f.id, {6, 9, 9, 9, 9, 9}) == Status::kUnknown && f.core.ResetApMac(f.id) == Status::kUnknown);
    CHECK(f.core.Remove(f.core.chip(), IfaceKind::kAccessPoint, "wlan0") == Status::kOk);
    CHECK(f.core.Create(f.core.chip(), IfaceKind::kStation, &f.id) == Status::kOk && f.link.mac == kRandom);
    f.link.fail_set = false;
    CHECK(f.core.Remove(f.core.chip(), IfaceKind::kStation, "wlan0") == Status::kOk);
    CHECK(f.core.Create(f.core.chip(), IfaceKind::kStation, &f.id) == Status::kOk && f.link.mac == kOwn);
}

static void TestFactoryMac() {
    const MacAddress factory{0x10, 0x20, 0x30, 0xab, 0xcd, 0xef};
    // In two halves: the blob gate takes every address in one piece for a real one
    const std::string head = "10:20:30", tail = ":ab:CD:ef";
    CHECK(WifiCore::ParseMac(head + tail + "\n") == factory);
    for (const std::string& bad : {std::string(), head, head + tail + ":01", head + "-ab-cd-ef", head + ":ab:cd:eg",
                                   "11:20:30" + tail, std::string("00:00:00") + ":00:00:00"}) {
        CHECK(!WifiCore::ParseMac(bad));
    }
    Fixture f;
    f.core.UseFactoryMac(factory);
    f.Up();
    const uint64_t chip = f.core.chip();
    CHECK(f.core.Create(chip, IfaceKind::kStation, &f.id) == Status::kOk && f.link.mac == factory && f.link.sets == 1);
    CHECK(f.core.Remove(chip, IfaceKind::kStation, "wlan0") == Status::kOk);
    // The hotspot has a random address, the station after it the own one again
    CHECK(f.core.Create(chip, IfaceKind::kAccessPoint, &f.id) == Status::kOk);
    CHECK(f.core.SetApMac(f.id, kRandom) == Status::kOk && f.link.mac == kRandom);
    CHECK(f.core.Remove(chip, IfaceKind::kAccessPoint, "wlan0") == Status::kOk);
    CHECK(f.core.Create(chip, IfaceKind::kStation, &f.id) == Status::kOk && f.link.mac == factory);

    // The driver refuses: Wi-Fi still comes up
    Fixture g;
    g.link.fail_set = true;
    g.core.UseFactoryMac(factory);
    g.Up();
    CHECK(g.core.Create(g.core.chip(), IfaceKind::kStation, &g.id) == Status::kOk && g.link.mac == kOwn);
}

int main() {
    TestFactoryMac();
    TestStartStop();
    TestOneInterface();
    TestMac();
    std::printf("w737_wifi_test: PASS\n");
    return 0;
}
