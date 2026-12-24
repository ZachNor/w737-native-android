// SPDX-License-Identifier: Apache-2.0
// Host test of the Bluetooth HAL against a simulated kernel, run by tools/phase2a/build-vendor-img.sh.
// Usage: w737_bluetooth_test [rounds]

#include "w737_h4.h"
#include "w737_hci_session.h"
#ifdef __linux__
#include "w737_hci_linux.h"

#include <dirent.h>
#endif

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <deque>

namespace {

using namespace w737;
using namespace std::chrono_literals;
using Bytes = std::vector<uint8_t>;

std::atomic<int> failures{0};

void check(bool ok, const char* what, int line) {
    if (ok) return;
    std::fprintf(stderr, "w737_bluetooth_test: FAIL: line %d: %s\n", line, what);
    ++failures;
}
#define CHECK(condition) check(condition, #condition, __LINE__)

template <typename F>
bool eventually(F condition) {
    const auto end = Clock::now() + 5s;
    while (!condition()) {
        if (Clock::now() > end) return false;
        std::this_thread::sleep_for(1ms);
    }
    return true;
}

// Least significant byte first
const BdAddr kOwn = {0x66, 0x55, 0x44, 0x33, 0x22, 0x02};
const BdAddr kDefault = {0x00, 0x07, 0x64, 0x21, 0x90, 0x39};

// ---------------------------------------------------------------------------------------------
// hci0 as Linux 6.12 behaves: mgmt.c, hci_sock.c, hci_sync.c

class FakeKernel : public HciKernel {
public:
    struct Queue {
        std::deque<Bytes> frames;
        bool interrupted = false, broken = false, truncate_next = false;
    };

    // Settings
    std::chrono::milliseconds setup_time{3};
    int control_error = 0;
    int bind_error = 0;            // for every open_user_channel()
    int set_address_status = 0;    // for every MGMT_OP_SET_PUBLIC_ADDRESS
    bool silent = false;           // management commands get no answer
    bool address_ignored = false;  // the controller keeps its default address
    bool send_blocks = false;

    std::mutex mu;
    std::condition_variable cv;

    // Device state
    bool present = false, in_setup = false, unconfigured = true, up = false, auto_off = false;
    bool config_stuck = false;
    BdAddr device_address = kDefault, public_address{};
    std::shared_ptr<Queue> user;

    // Observations
    int sockets = 0, max_user = 0, user_opens = 0, downs = 0, binds_while_up = 0;
    std::vector<Bytes> set_address_params, sent;
    std::vector<std::shared_ptr<Queue>> controls;

    ~FakeKernel() override { join_power_on(); }

    void appear(bool configured = false) {
        std::lock_guard<std::mutex> lock(mu);
        present = true;
        unconfigured = !configured;
        if (configured) device_address = public_address = kOwn;
        announce();
    }
    void disappear() {
        std::lock_guard<std::mutex> lock(mu);
        present = false;
        if (user) user->broken = true;
        cv.notify_all();
    }
    void deliver(Bytes frame) {
        std::lock_guard<std::mutex> lock(mu);
        if (user) user->frames.push_back(std::move(frame));
        cv.notify_all();
    }
    int open_sockets() {
        std::lock_guard<std::mutex> lock(mu);
        return sockets;
    }
    bool user_open() {
        std::lock_guard<std::mutex> lock(mu);
        return user != nullptr;
    }

    std::unique_ptr<HciSocket> open_control(int* error) override {
        std::lock_guard<std::mutex> lock(mu);
        if ((*error = control_error)) return nullptr;
        auto queue = std::make_shared<Queue>();
        controls.push_back(queue);
        ++sockets;
        return std::make_unique<Socket>(*this, queue, false);
    }

    std::unique_ptr<HciSocket> open_user_channel(uint16_t device, int* error) override {
        std::unique_lock<std::mutex> lock(mu);
        CHECK(device == 0);
        if (!present) *error = ENODEV;
        else if (in_setup || config_stuck || user) *error = EBUSY;
        else *error = 0;
        if (*error) return nullptr;
        if (up) ++binds_while_up;
        auto queue = std::make_shared<Queue>();
        user = queue;
        ++sockets;
        ++user_opens;
        up = true;
        auto_off = false;
        // The caller cannot be woken while the firmware loads.
        lock.unlock();
        std::this_thread::sleep_for(setup_time);
        lock.lock();
        if (bind_error) {
            *error = bind_error;
            user.reset();
            --sockets;
            up = false;
            announce();
            return nullptr;
        }
        return std::make_unique<Socket>(*this, queue, true);
    }

    int device_down(uint16_t device) override {
        std::lock_guard<std::mutex> lock(mu);
        CHECK(device == 0);
        if (!present) return ENODEV;
        if (user) return EBUSY;
        ++downs;
        up = auto_off = false;
        return 0;
    }

private:
    class Socket : public HciSocket {
    public:
        Socket(FakeKernel& kernel, std::shared_ptr<Queue> queue, bool is_user)
            : kernel_(kernel), queue_(std::move(queue)), is_user_(is_user) {}
        ~Socket() override {
            std::lock_guard<std::mutex> lock(kernel_.mu);
            --kernel_.sockets;
            if (is_user_) {
                kernel_.user.reset();
                kernel_.up = false;
                kernel_.announce();
            } else {
                for (auto it = kernel_.controls.begin(); it != kernel_.controls.end(); ++it) {
                    if (*it != queue_) continue;
                    kernel_.controls.erase(it);
                    break;
                }
            }
        }

        Result send(const Bytes& frame, Clock::time_point deadline) override {
            std::unique_lock<std::mutex> lock(kernel_.mu);
            const bool woken = kernel_.cv.wait_until(lock, limit(deadline), [&] {
                return queue_->interrupted || queue_->broken || !is_user_ || !kernel_.send_blocks;
            });
            if (queue_->interrupted) return Result::kInterrupted;
            if (!woken) return Result::kTimeout;
            if (queue_->broken) return Result::kError;
            if (is_user_) {
                CHECK(frame.size() >= 4 && frame.size() <= kMaxSendFrame);
                kernel_.sent.push_back(frame);
            } else if (!kernel_.silent) {
                kernel_.handle_command(*queue_, frame);
            }
            return Result::kOk;
        }

        Result receive(Bytes* frame, Clock::time_point deadline) override {
            std::unique_lock<std::mutex> lock(kernel_.mu);
            const bool woken = kernel_.cv.wait_until(lock, limit(deadline), [&] {
                return queue_->interrupted || queue_->broken || !queue_->frames.empty();
            });
            if (queue_->interrupted) return Result::kInterrupted;
            if (!woken) return Result::kTimeout;
            if (queue_->broken) return Result::kError;
            *frame = std::move(queue_->frames.front());
            queue_->frames.pop_front();
            if (queue_->truncate_next) {
                queue_->truncate_next = false;
                return Result::kTruncated;
            }
            return Result::kOk;
        }

        void interrupt() override {
            std::lock_guard<std::mutex> lock(kernel_.mu);
            queue_->interrupted = true;
            kernel_.cv.notify_all();
        }

    private:
        static Clock::time_point limit(Clock::time_point deadline) {
            return std::min(deadline, Clock::now() + 1h);
        }
        FakeKernel& kernel_;
        const std::shared_ptr<Queue> queue_;
        const bool is_user_;
    };

    static Bytes event(uint16_t code, uint16_t index, Bytes data) {
        return Mgmt::encode(code, index, data);
    }

    // mgmt_index_added()
    void announce() {
        if (present) {
            for (auto& queue : controls) {
                queue->frames.push_back(event(unconfigured ? 0x001D : 0x0004, 0, {}));
            }
        }
        cv.notify_all();
    }

    void reply(Queue& queue, uint16_t opcode, uint16_t index, int status, const Bytes& data) {
        Bytes body = {uint8_t(opcode & 0xFF), uint8_t(opcode >> 8), uint8_t(status)};
        body.insert(body.end(), data.begin(), data.end());
        // Unrelated events arrive in between: New Settings, and a reply for another controller.
        queue.frames.push_back(event(0x0006, 0, {0, 0, 0, 0}));
        queue.frames.push_back(event(0x0001, 7, {uint8_t(opcode & 0xFF), uint8_t(opcode >> 8), 0x0B}));
        queue.frames.push_back(event(status ? 0x0002 : 0x0001, index, body));
        cv.notify_all();
    }

    void handle_command(Queue& queue, const Bytes& f) {
        CHECK(f.size() >= 6 && f.size() == 6u + (f[4] | f[5] << 8));
        const uint16_t opcode = uint16_t(f[0] | f[1] << 8), index = uint16_t(f[2] | f[3] << 8);
        const bool visible = present && !in_setup && !config_stuck && !user;
        if (opcode == Mgmt::kReadIndexList || opcode == Mgmt::kReadUnconfIndexList) {
            CHECK(index == Mgmt::kNoIndex);
            const bool listed = visible && unconfigured == (opcode == Mgmt::kReadUnconfIndexList);
            reply(queue, opcode, index, 0, listed ? Bytes{2, 0, 5, 0, 0, 0} : Bytes{1, 0, 5, 0});
            return;
        }
        CHECK(index == 0);
        if (!visible || (unconfigured && opcode == Mgmt::kReadInfo)) {
            reply(queue, opcode, index, Mgmt::kInvalidIndex, {});
        } else if (opcode == Mgmt::kReadInfo) {
            Bytes info(280);
            std::copy(device_address.begin(), device_address.end(), info.begin());
            reply(queue, opcode, index, 0, info);
        } else if (opcode == Mgmt::kSetPublicAddress) {
            set_public_address(queue, Bytes(f.begin() + 6, f.end()));
        } else {
            CHECK(!"unexpected management command");
        }
    }

    void set_public_address(Queue& queue, const Bytes& params) {
        CHECK(params.size() == 6);
        set_address_params.push_back(params);
        if (set_address_status || (up && !auto_off)) {
            reply(queue, Mgmt::kSetPublicAddress, 0, set_address_status ? set_address_status : 0x0B, {});
            return;
        }
        reply(queue, Mgmt::kSetPublicAddress, 0, 0, {0, 0, 0, 0});
        if (std::equal(params.begin(), params.end(), public_address.begin())) return;
        std::copy(params.begin(), params.end(), public_address.begin());
        unconfigured = false;
        // hci_power_on() returns early for a device that is still up and leaves HCI_CONFIG set.
        if (up && auto_off) {
            config_stuck = true;
            return;
        }
        in_setup = true;
        join_power_on();
        power_on_ = std::thread([this] {
            std::this_thread::sleep_for(setup_time);
            std::lock_guard<std::mutex> lock(mu);
            in_setup = false;
            up = auto_off = true;
            if (!address_ignored) device_address = public_address;
            announce();
        });
    }

    // Only called when no power-on is running (in_setup is false) or at the end.
    void join_power_on() {
        if (power_on_.joinable()) power_on_.join();
    }

    std::thread power_on_;
};

class FakeClient : public HciClient {
public:
    void initialization_complete(InitStatus status) override {
        std::function<void()> hook;
        {
            std::lock_guard<std::mutex> lock(mu);
            results.push_back(status);
            hook = on_complete;
        }
        if (hook) hook();
    }
    void packet_received(PacketType type, const Bytes& packet) override {
        std::function<void()> hook;
        {
            std::lock_guard<std::mutex> lock(mu);
            packets.emplace_back(type, packet);
            hook = on_packet;
        }
        if (hook) hook();
    }
    bool is_alive() override { return alive; }
    bool link_death(std::function<void()> callback) override {
        std::lock_guard<std::mutex> lock(mu);
        if (!alive) return false;
        on_death = std::move(callback);
        ++links;
        return true;
    }
    void unlink_death() override {
        std::lock_guard<std::mutex> lock(mu);
        on_death = nullptr;
        ++unlinks;
    }

    // Like binder: the obituary comes on another thread.
    void die() {
        std::function<void()> callback;
        {
            std::lock_guard<std::mutex> lock(mu);
            alive = false;
            callback = on_death;
        }
        if (callback) std::thread(callback).join();
    }
    size_t result_count() {
        std::lock_guard<std::mutex> lock(mu);
        return results.size();
    }
    bool finished(InitStatus status) {
        if (!eventually([&] { return result_count() > 0; })) return false;
        std::lock_guard<std::mutex> lock(mu);
        return results.size() == 1 && results[0] == status;
    }
    size_t packet_count() {
        std::lock_guard<std::mutex> lock(mu);
        return packets.size();
    }

    std::mutex mu;
    std::atomic<bool> alive{true};
    std::vector<InitStatus> results;
    std::vector<std::pair<PacketType, Bytes>> packets;
    std::function<void()> on_death, on_complete, on_packet;
    int links = 0, unlinks = 0;
};

struct Log {
    std::mutex mu;
    std::string text;
    LogFn sink() {
        return [this](bool, const std::string& message) {
            std::lock_guard<std::mutex> lock(mu);
            text += message + "\n";
        };
    }
};

struct Fixture {
    FakeKernel kernel;
    Log log;
    SessionConfig config;
    std::unique_ptr<HciController> hal;

    HciController& start() {
        hal = std::make_unique<HciController>(kernel, kOwn, log.sink(), config);
        return *hal;
    }
    std::shared_ptr<FakeClient> connect() {
        auto client = std::make_shared<FakeClient>();
        hal->initialize(client);
        return client;
    }
    ~Fixture() {
        hal.reset();
        CHECK(kernel.open_sockets() == 0);
        CHECK(kernel.binds_while_up == 0);
        CHECK(!kernel.config_stuck);
        // No address may reach the log.
        CHECK(log.text.find("02:22") == std::string::npos && log.text.find("39:90") == std::string::npos);
    }
};

// ---------------------------------------------------------------------------------------------
// Address

struct FakeStore : BdAddrStore {
    Read result = Read::kOk;
    std::string text;
    bool writable = true;
    int writes = 0;
    Read read(std::string* out) override {
        *out = text;
        return result;
    }
    bool write(const std::string& t) override {
        ++writes;
        if (writable) {
            text = t;
            result = Read::kOk;
        }
        return writable;
    }
};

// Text form without a literal address, which the repository's secret scan would report.
std::string text_of(std::initializer_list<int> msb_first) {
    std::string out;
    char part[4];
    for (int b : msb_first) {
        std::snprintf(part, sizeof(part), out.empty() ? "%02X" : ":%02X", static_cast<unsigned>(b));
        out += part;
    }
    return out;
}

void test_address() {
    const std::string own = text_of({0x02, 0x22, 0x33, 0x44, 0x55, 0x66});
    CHECK(parse_bdaddr(own + "\n") == kOwn);  // least significant byte first
    CHECK(format_bdaddr(kOwn) == own);
    CHECK(parse_bdaddr(format_bdaddr(kDefault)) == kDefault);
    for (const std::string& bad : {std::string(), std::string(" \n"), own.substr(1), own + ":77", own + "7",
                                   "0x" + own, own.substr(0, 16) + "G", own.substr(0, 14) + "-66"}) {
        CHECK(!parse_bdaddr(bad));
    }

    CHECK(is_valid_bdaddr(kOwn));
    CHECK(is_valid_bdaddr({0x66, 0x55, 0x44, 0x33, 0x22, 0x00}));   // a manufacturer's address
    CHECK(!is_valid_bdaddr({0, 0, 0, 0, 0, 0}));
    CHECK(!is_valid_bdaddr({0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF}));
    CHECK(!is_valid_bdaddr(kDefault));
    CHECK(!is_valid_bdaddr({1, 2, 3, 0x21, 0x90, 0x39}));
    CHECK(!is_valid_bdaddr({0x66, 0x55, 0x44, 0x33, 0x22, 0x01}));  // multicast
    CHECK(!is_valid_bdaddr({0x33, 0x8B, 0x9E, 0x33, 0x22, 0x02}));  // reserved inquiry code
    CHECK(is_valid_bdaddr({0x40, 0x8B, 0x9E, 0x33, 0x22, 0x02}));

    // The first draw is a reserved address and must be thrown away.
    int draws = 0;
    const RandomFn scripted = [&](uint8_t* data, size_t size) {
        const Bytes reserved = {0x00, 0x8B, 0x9E, 0x33, 0x22, 0xFF}, good = {1, 2, 3, 4, 5, 0xFF};
        CHECK(size == 6);
        std::copy_n((draws++ ? good : reserved).begin(), size, data);
    };
    CHECK((generate_bdaddr(scripted) == BdAddr{1, 2, 3, 4, 5, 0xFE}));
    CHECK(draws == 2);
    uint32_t state = 1;
    const RandomFn noise = [&](uint8_t* data, size_t size) {
        for (size_t i = 0; i < size; ++i) data[i] = static_cast<uint8_t>((state = state * 69069 + 1) >> 24);
    };
    for (int i = 0; i < 10000; ++i) {
        const BdAddr a = generate_bdaddr(noise);
        if ((a[5] & 0x03) != 0x02 || !is_valid_bdaddr(a)) CHECK(!"bad generated address");
    }

    FakeStore good;
    good.text = own + "\n";
    CHECK(choose_bdaddr(good, noise).address == kOwn && good.writes == 0);
    for (const std::string& bad :
         {text_of({0, 0, 0, 0, 0, 0}), format_bdaddr(kDefault), text_of({1, 2, 3, 4, 5, 6}), std::string("junk")}) {
        FakeStore store;
        store.text = bad;
        const BdAddr a = choose_bdaddr(store, noise).address;
        CHECK(is_valid_bdaddr(a) && store.writes == 1);
        CHECK(choose_bdaddr(store, noise).address == a && store.writes == 1);  // stable afterwards
    }
    FakeStore missing;
    missing.result = BdAddrStore::Read::kMissing;
    const BdAddr first = choose_bdaddr(missing, noise).address;
    CHECK(choose_bdaddr(missing, noise).address == first && missing.writes == 1);
    FakeStore unreadable;
    unreadable.result = BdAddrStore::Read::kError;
    CHECK(is_valid_bdaddr(choose_bdaddr(unreadable, noise).address) && unreadable.writes == 0);
    FakeStore read_only;
    read_only.result = BdAddrStore::Read::kMissing;
    read_only.writable = false;
    CHECK(is_valid_bdaddr(choose_bdaddr(read_only, noise).address));
}

// ---------------------------------------------------------------------------------------------
// Framing

void test_framing() {
    using T = PacketType;
    const std::vector<std::pair<T, Bytes>> good = {
            {T::kCommand, {0x03, 0x0C, 0x00}},      {T::kCommand, {0x01, 0x10, 0x02, 9, 9}},
            {T::kAcl, {0x01, 0x20, 0x02, 0x00, 7, 7}}, {T::kSco, {0x01, 0x00, 0x01, 5}},
            {T::kIso, {0x01, 0x00, 0x02, 0x40, 1, 2}},  // the top two bits are not part of the length
    };
    for (const auto& [type, packet] : good) {
        Bytes expected = packet;
        expected.insert(expected.begin(), static_cast<uint8_t>(type));
        CHECK(make_frame(type, packet) == expected);
        for (int change : {-1, 1}) {
            Bytes bad = packet;
            bad.resize(packet.size() + static_cast<size_t>(change));
            CHECK(make_frame(type, bad).empty());
        }
        CHECK(make_frame(type, {}).empty());
    }
    CHECK(make_frame(T::kEvent, {0x0E, 0x00}).empty());  // only the controller sends events

    Bytes acl(4 + kMaxAclData);
    acl[2] = kMaxAclData & 0xFF;
    acl[3] = kMaxAclData >> 8;
    CHECK(make_frame(T::kAcl, acl).size() == kMaxSendFrame);
    acl.push_back(0);
    acl[2] = 0x00;
    acl[3] = 0x04;
    CHECK(make_frame(T::kAcl, acl).empty());

    T type{};
    Bytes packet;
    CHECK(split_frame({0x04, 0x13, 0x01, 0xAA}, &type, &packet) && type == T::kEvent);
    CHECK((packet == Bytes{0x13, 0x01, 0xAA}));
    for (const Bytes& bad : {Bytes{}, Bytes{0x04}, Bytes{0x04, 0x13}, Bytes{0x04, 0x13, 0x02, 0xAA},
                             Bytes{0x02, 0x01, 0x20, 0xFF, 0xFF, 1}, Bytes{0x01, 0x03, 0x0C, 0x00},
                             Bytes{0x05, 1, 0, 3, 0, 1}, Bytes{0x03, 1, 0}, Bytes{0x09, 1, 2, 3}, Bytes{0x00}}) {
        CHECK(!split_frame(bad, &type, &packet));
    }

    // Read Buffer Size reporting 1024 bytes of ACL data
    Bytes event = {0x0E, 0x0B, 1, 0x05, 0x10, 0x00, 0x00, 0x04, 0xFF, 7, 0, 8, 0};
    clamp_acl_length(&event);
    CHECK((event == Bytes{0x0E, 0x0B, 1, 0x05, 0x10, 0x00, 0xFF, 0x03, 0xFF, 7, 0, 8, 0}));
    for (Bytes same : {Bytes{0x0E, 7, 1, 0x02, 0x20, 0x00, 0xFB, 0x00, 8}, Bytes{0x0E, 4, 1, 0x05, 0x10, 0x01},
                       Bytes{0x0E, 6, 1, 0x03, 0x0C, 0x00, 0xFF, 0xFF}, Bytes{0x0E}, Bytes{}}) {
        const Bytes before = same;
        clamp_acl_length(&same);
        CHECK(same == before);
    }
}

// ---------------------------------------------------------------------------------------------
// Setup of hci0

const Bytes kOwnBytes(kOwn.begin(), kOwn.end());

void test_unconfigured() {
    Fixture f;
    f.kernel.appear();
    f.start();
    const auto client = f.connect();
    CHECK(client->finished(InitStatus::kSuccess));
    // Least significant byte first on the wire
    CHECK((f.kernel.set_address_params == std::vector<Bytes>{{0x66, 0x55, 0x44, 0x33, 0x22, 0x02}}));
    CHECK(f.kernel.user_open());
    CHECK(f.kernel.device_address == kOwn);
    f.hal->close();
    CHECK(f.kernel.open_sockets() == 0);
    CHECK(client->unlinks == 1);
}

void test_already_configured() {
    {
        Fixture f;
        f.kernel.appear(true);
        f.kernel.up = f.kernel.auto_off = true;
        f.start();
        CHECK(f.connect()->finished(InitStatus::kSuccess));
        CHECK(f.kernel.set_address_params.empty());
        CHECK(f.kernel.downs >= 1);
    }
    {
        // Configured with another address, and still up after its setup
        Fixture f;
        f.kernel.appear(true);
        f.kernel.device_address = f.kernel.public_address = {1, 2, 3, 4, 5, 2};
        f.kernel.up = f.kernel.auto_off = true;
        f.start();
        CHECK(f.connect()->finished(InitStatus::kSuccess));
        CHECK(f.kernel.set_address_params == std::vector<Bytes>{kOwnBytes});
        CHECK(f.kernel.device_address == kOwn);
    }
}

void test_late_or_missing() {
    {
        Fixture f;
        f.start();
        const auto client = f.connect();
        std::this_thread::sleep_for(20ms);
        CHECK(client->result_count() == 0);
        f.kernel.appear();
        CHECK(client->finished(InitStatus::kSuccess));
    }
    {
        Fixture f;
        f.config.init_timeout = 200ms;
        f.start();
        const auto client = f.connect();
        CHECK(client->result_count() == 0);  // initialize() does not wait
        CHECK(client->finished(InitStatus::kHardwareError));
        CHECK(eventually([&] { return f.kernel.open_sockets() == 0; }));
        // hci0 comes later: the next attempt works.
        f.kernel.appear();
        f.hal->close();
        f.config.init_timeout = 8000ms;
        f.start();
        CHECK(f.connect()->finished(InitStatus::kSuccess));
    }
    {
        // Warm-up is waiting for hci0 when the client connects.
        Fixture f;
        f.start().warm_up();
        CHECK(eventually([&] { return f.kernel.open_sockets() == 1; }));
        const auto client = f.connect();
        f.kernel.appear();
        CHECK(client->finished(InitStatus::kSuccess));
    }
}

void test_warm_up() {
    Fixture f;
    f.kernel.appear();
    f.start().warm_up();
    CHECK(eventually([&] {
        std::lock_guard<std::mutex> lock(f.kernel.mu);
        return f.kernel.sockets == 0 && f.kernel.downs == 2;
    }));
    CHECK(f.kernel.set_address_params == std::vector<Bytes>{kOwnBytes});
    CHECK(f.kernel.user_opens == 0);
    CHECK(f.connect()->finished(InitStatus::kSuccess));
    CHECK(f.kernel.set_address_params.size() == 1);
    // A client that interrupts the address change continues it.
    Fixture g;
    g.kernel.setup_time = 30ms;
    g.kernel.appear();
    g.start().warm_up();
    CHECK(eventually([&] {
        std::lock_guard<std::mutex> lock(g.kernel.mu);
        return g.kernel.in_setup;
    }));
    CHECK(g.connect()->finished(InitStatus::kSuccess));
    CHECK(g.kernel.set_address_params.size() == 1);
}

void test_setup_failures() {
    struct Case {
        std::function<void(FakeKernel&)> prepare;
        InitStatus expected;
    };
    const Case cases[] = {
            {[](FakeKernel& k) { k.control_error = EPERM; }, InitStatus::kNoInterface},
            {[](FakeKernel& k) { k.bind_error = EIO; }, InitStatus::kHardwareError},
            {[](FakeKernel& k) { k.set_address_status = 0x0C; }, InitStatus::kHardwareError},
            {[](FakeKernel& k) { k.silent = true; }, InitStatus::kHardwareError},
    };
    for (const Case& c : cases) {
        Fixture f;
        f.config.init_timeout = 500ms;
        c.prepare(f.kernel);
        f.kernel.appear();
        f.start();
        const auto client = f.connect();
        CHECK(client->finished(c.expected));
        CHECK(eventually([&] { return f.kernel.open_sockets() == 0; }));
        // A failed attempt does not count as a client.
        {
            std::lock_guard<std::mutex> lock(f.kernel.mu);
            f.kernel.control_error = f.kernel.bind_error = f.kernel.set_address_status = 0;
            f.kernel.silent = false;
        }
        CHECK(f.connect()->finished(InitStatus::kSuccess));
    }
    {
        // The kernel blocks beyond the deadline: the client is told in time, the socket is closed
        // afterwards, and the next client waits for that.
        Fixture f;
        f.config.init_timeout = 300ms;
        f.kernel.appear(true);
        f.kernel.setup_time = 800ms;
        f.start();
        CHECK(f.connect()->finished(InitStatus::kHardwareError));
        CHECK(f.kernel.user_open());
        CHECK(eventually([&] { return f.kernel.open_sockets() == 0; }));
        f.kernel.setup_time = 3ms;
        CHECK(f.connect()->finished(InitStatus::kSuccess));
        CHECK(f.kernel.user_opens == 2);
    }
    {
        Fixture f;
        f.kernel.address_ignored = true;
        f.kernel.appear();
        f.start();
        CHECK(f.connect()->finished(InitStatus::kSuccess));
        CHECK(f.log.text.find("does not report the address") != std::string::npos);
    }
}

// ---------------------------------------------------------------------------------------------
// Running

void test_packets() {
    using T = PacketType;
    Fixture f;
    f.kernel.appear(true);
    f.start();
    CHECK(f.hal->send(T::kCommand, {0x03, 0x0C, 0x00}) == HciSession::SendResult::kNotReady);
    const auto client = f.connect();
    CHECK(client->finished(InitStatus::kSuccess));

    const std::vector<std::pair<T, Bytes>> out = {{T::kCommand, {0x03, 0x0C, 0x00}},
                                                  {T::kAcl, {0x01, 0x20, 0x01, 0x00, 7}},
                                                  {T::kSco, {0x01, 0x00, 0x01, 5}},
                                                  {T::kIso, {0x01, 0x00, 0x01, 0x00, 6}}};
    for (const auto& [type, packet] : out) CHECK(f.hal->send(type, packet) == HciSession::SendResult::kOk);
    CHECK(f.hal->send(T::kAcl, {0x01, 0x20, 0x09, 0x00, 7}) == HciSession::SendResult::kBadPacket);
    CHECK((f.kernel.sent == std::vector<Bytes>{{1, 0x03, 0x0C, 0x00},
                                               {2, 0x01, 0x20, 0x01, 0x00, 7},
                                               {3, 0x01, 0x00, 0x01, 5},
                                               {5, 0x01, 0x00, 0x01, 0x00, 6}}));

    f.kernel.deliver({4, 0x13, 0x01, 0xAA});
    f.kernel.deliver({2, 0x01, 0x20, 0x05, 0x00, 7});  // damaged: dropped
    f.kernel.deliver({0x77, 1, 2, 3});                 // unknown type: dropped
    f.kernel.deliver({2, 0x01, 0x20, 0x01, 0x00, 7});
    f.kernel.deliver({3, 0x01, 0x00, 0x01, 5});
    f.kernel.deliver({5, 0x01, 0x00, 0x01, 0x00, 6});
    f.kernel.deliver({4, 0x0E, 0x0B, 1, 0x05, 0x10, 0x00, 0x00, 0x04, 0xFF, 7, 0, 8, 0});
    CHECK(eventually([&] { return client->packet_count() == 5; }));
    const std::vector<std::pair<T, Bytes>> expected = {
            {T::kEvent, {0x13, 0x01, 0xAA}},
            {T::kAcl, {0x01, 0x20, 0x01, 0x00, 7}},
            {T::kSco, {0x01, 0x00, 0x01, 5}},
            {T::kIso, {0x01, 0x00, 0x01, 0x00, 6}},
            {T::kEvent, {0x0E, 0x0B, 1, 0x05, 0x10, 0x00, 0xFF, 0x03, 0xFF, 7, 0, 8, 0}}};
    CHECK(client->packets == expected);

    {
        std::lock_guard<std::mutex> lock(f.kernel.mu);
        f.kernel.user->truncate_next = true;
    }
    f.kernel.deliver({4, 0x13, 0x01, 0xAA});
    f.kernel.deliver({4, 0x13, 0x01, 0xBB});
    CHECK(eventually([&] { return client->packet_count() == 6; }));
    CHECK((client->packets.back().second == Bytes{0x13, 0x01, 0xBB}));

    // hci0 disappears: Android gets a Hardware Error event, once, and the socket is closed.
    f.kernel.disappear();
    CHECK(eventually([&] { return client->packet_count() == 7; }));
    CHECK((client->packets.back() == std::pair<T, Bytes>{T::kEvent, {0x10, 0x01, 0x00}}));
    CHECK(eventually([&] { return f.kernel.open_sockets() == 0; }));
    CHECK(f.hal->send(T::kCommand, {0x03, 0x0C, 0x00}) == HciSession::SendResult::kNotReady);
}

void test_on_off_cycles() {
    Fixture f;
    f.kernel.setup_time = 1ms;
    f.kernel.appear();
    f.start().warm_up();
    for (int i = 0; i < 20; ++i) {
        const auto client = f.connect();
        // Every third time without waiting for the initialization
        if (i % 3 != 0) CHECK(client->finished(InitStatus::kSuccess));
        f.hal->close();
        CHECK(f.kernel.open_sockets() == 0);
        const size_t results = client->result_count();
        CHECK(results <= 1 && client->unlinks == 1);
        f.hal->close();  // harmless
    }
    CHECK(f.kernel.set_address_params.size() == 1);
}

void test_second_client() {
    Fixture f;
    f.kernel.appear(true);
    f.start();
    const auto first = f.connect();
    CHECK(first->finished(InitStatus::kSuccess));
    CHECK(f.connect()->finished(InitStatus::kAlreadyInitialized));
    CHECK(f.kernel.user_open());
    // The first client crashed, but its death notification is late.
    first->alive = false;
    const auto third = f.connect();
    CHECK(third->finished(InitStatus::kSuccess));
    first->die();
    CHECK(third->result_count() == 1 && f.kernel.user_open());
    CHECK(f.hal->send(PacketType::kCommand, {0x03, 0x0C, 0x00}) == HciSession::SendResult::kOk);
}

void test_client_death() {
    {
        Fixture f;
        f.kernel.appear(true);
        f.start();
        for (int i = 0; i < 5; ++i) {
            const auto client = f.connect();
            CHECK(client->finished(InitStatus::kSuccess));
            client->die();
            CHECK(f.kernel.open_sockets() == 0);  // closed when the death handler returns
        }
    }
    {
        // During the wait for hci0
        Fixture f;
        f.start();
        const auto client = f.connect();
        CHECK(eventually([&] { return f.kernel.open_sockets() == 1; }));
        client->die();
        CHECK(f.kernel.open_sockets() == 0 && client->result_count() == 0);
        f.kernel.appear();
        CHECK(f.connect()->finished(InitStatus::kSuccess));
    }
    {
        // While the kernel is blocked in bind(); a new client must not wait in initialize().
        Fixture f;
        f.kernel.appear(true);
        f.kernel.setup_time = 300ms;
        f.start();
        const auto client = f.connect();
        CHECK(eventually([&] { return f.kernel.user_open(); }));
        std::thread death([&] { client->die(); });
        CHECK(eventually([&] { return !client->alive; }));
        const auto next = f.connect();
        CHECK(f.kernel.user_open() && next->result_count() == 0);
        CHECK(next->finished(InitStatus::kSuccess));
        death.join();
        CHECK(client->result_count() == 0);
        CHECK(f.kernel.open_sockets() == 1);
    }
    {
        // Before the HAL can watch it, with warm-up still running
        Fixture f;
        f.start().warm_up();
        CHECK(eventually([&] { return f.kernel.open_sockets() == 1; }));
        auto dead = std::make_shared<FakeClient>();
        dead->alive = false;
        f.hal->initialize(dead);
        CHECK(dead->result_count() == 0);
        CHECK(f.kernel.open_sockets() == 0);
    }
    {
        // While a send is stuck
        Fixture f;
        f.kernel.appear(true);
        f.kernel.send_blocks = true;
        f.start();
        const auto client = f.connect();
        CHECK(client->finished(InitStatus::kSuccess));
        std::thread sender([&] {
            const auto result = f.hal->send(PacketType::kCommand, {0x03, 0x0C, 0x00});
            CHECK(result != HciSession::SendResult::kOk);
        });
        std::this_thread::sleep_for(10ms);
        const auto begin = Clock::now();
        client->die();
        CHECK(Clock::now() - begin < 1s);
        CHECK(f.kernel.open_sockets() == 0);
        sender.join();
    }
}

// Binder can run a nested call on the thread that is calling the client.
void test_close_inside_callback() {
    {
        Fixture f;
        f.kernel.appear(true);
        f.start();
        auto client = std::make_shared<FakeClient>();
        client->on_complete = [&] { f.hal->close(); };
        f.hal->initialize(client);
        CHECK(client->finished(InitStatus::kSuccess));
        CHECK(eventually([&] { return f.kernel.open_sockets() == 0; }));
    }
    {
        Fixture f;
        f.kernel.appear(true);
        f.start();
        auto client = std::make_shared<FakeClient>();
        client->on_packet = [&] { f.hal->close(); };
        f.hal->initialize(client);
        CHECK(client->finished(InitStatus::kSuccess));
        f.kernel.deliver({4, 0x13, 0x01, 0xAA});
        CHECK(eventually([&] { return f.kernel.open_sockets() == 0; }));
        CHECK(f.connect()->finished(InitStatus::kSuccess));
    }
    {
        // At the same time as a close() on another thread
        Fixture f;
        f.kernel.appear(true);
        f.start();
        auto client = std::make_shared<FakeClient>();
        std::thread other;
        client->on_packet = [&] {
            other = std::thread([&] { f.hal->close(); });
            std::this_thread::sleep_for(20ms);
            f.hal->close();
        };
        f.hal->initialize(client);
        CHECK(client->finished(InitStatus::kSuccess));
        f.kernel.deliver({4, 0x13, 0x01, 0xAA});
        CHECK(eventually([&] { return f.kernel.open_sockets() == 0; }));
        other.join();
    }
    {
        // Retry from inside the failure report
        Fixture f;
        f.kernel.control_error = EPERM;
        f.kernel.appear(true);
        f.start();
        auto client = std::make_shared<FakeClient>();
        const auto retry = std::make_shared<FakeClient>();
        client->on_complete = [&] {
            {
                std::lock_guard<std::mutex> lock(f.kernel.mu);
                f.kernel.control_error = 0;
            }
            f.hal->initialize(retry);
        };
        f.hal->initialize(client);
        CHECK(retry->finished(InitStatus::kSuccess));
    }
}

// ---------------------------------------------------------------------------------------------
// Real sockets and files, without Bluetooth

#ifdef __linux__
int open_fds() {
    int count = 0;
    DIR* dir = ::opendir("/proc/self/fd");
    while (dir && ::readdir(dir)) ++count;
    if (dir) ::closedir(dir);
    return count;
}

void test_linux_socket() {
    using Result = HciSocket::Result;
    const int before = open_fds();
    for (int i = 0; i < 20; ++i) {
        int fds[2];
        CHECK(::socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, fds) == 0);
        auto a = std::make_unique<LinuxHciSocket>(fds[0]);
        auto b = std::make_unique<LinuxHciSocket>(fds[1]);
        CHECK(a->valid() && b->valid());
        Bytes frame;
        CHECK(b->receive(&frame, Clock::now() + 5ms) == Result::kTimeout);
        CHECK(a->send({1, 2, 3, 4}, kNoDeadline) == Result::kOk);
        CHECK(a->send(Bytes(LinuxHciSocket::kMaxReceiveFrame + 1), kNoDeadline) == Result::kOk);
        CHECK(a->send({5, 6}, kNoDeadline) == Result::kOk);
        CHECK(b->receive(&frame, kNoDeadline) == Result::kOk && (frame == Bytes{1, 2, 3, 4}));
        CHECK(b->receive(&frame, kNoDeadline) == Result::kTruncated);
        CHECK(b->receive(&frame, kNoDeadline) == Result::kOk && (frame == Bytes{5, 6}));
        if (i % 2) {
            // Full buffer: send() gives up at the deadline.
            Result result = Result::kOk;
            while (result == Result::kOk) result = a->send(Bytes(1000), Clock::now() + 5ms);
            CHECK(result == Result::kTimeout);
            std::thread waker([&] {
                std::this_thread::sleep_for(5ms);
                a->interrupt();
            });
            CHECK(a->send(Bytes(1000), kNoDeadline) == Result::kInterrupted);
            waker.join();
        } else {
            std::thread waker([&] {
                std::this_thread::sleep_for(5ms);
                b->interrupt();
            });
            CHECK(b->receive(&frame, kNoDeadline) == Result::kInterrupted);
            CHECK(b->receive(&frame, kNoDeadline) == Result::kInterrupted);  // stays interrupted
            waker.join();
            b.reset();
            CHECK(a->receive(&frame, kNoDeadline) == Result::kError);
            CHECK(a->send({1, 2, 3, 4}, kNoDeadline) == Result::kError);
        }
    }
    // Without a Bluetooth device or permission, every call fails and leaks nothing.
    LinuxHciKernel kernel;
    int error = 0;
    CHECK(!kernel.open_user_channel(0x7FFF, &error) && error != 0);
    CHECK(kernel.device_down(0x7FFF) != 0);
    CHECK(open_fds() == before);
}

void test_linux_store() {
    char directory[] = "/tmp/w737-bdaddr.XXXXXX";
    CHECK(::mkdtemp(directory) != nullptr);
    const std::string path = std::string(directory) + "/bdaddr";
    FileBdAddrStore store(directory);
    std::string text;
    CHECK(store.read(&text) == BdAddrStore::Read::kMissing);
    CHECK(store.write(format_bdaddr(kOwn) + "\n"));
    CHECK(store.read(&text) == BdAddrStore::Read::kOk && parse_bdaddr(text) == kOwn);
    struct stat st {};
    CHECK(::stat(path.c_str(), &st) == 0 && (st.st_mode & 0777) == 0600);
    CHECK(::access((path + ".tmp").c_str(), F_OK) != 0);
    CHECK(::unlink(path.c_str()) == 0);
    CHECK(::mkdir(path.c_str(), 0700) == 0);  // a file that cannot be read
    CHECK(store.read(&text) == BdAddrStore::Read::kError);
    CHECK(::rmdir(path.c_str()) == 0 && ::rmdir(directory) == 0);
    CHECK(!store.write("x"));
}
#endif

}  // namespace

int main(int argc, char** argv) {
    const int rounds = argc > 1 ? std::atoi(argv[1]) : 1;
    test_address();
    test_framing();
#ifdef __linux__
    test_linux_socket();
    test_linux_store();
#endif
    for (int i = 0; i < rounds; ++i) {
        // Independent of each other, so they run at the same time.
        std::vector<std::thread> threads;
        for (void (*test)() : {test_unconfigured, test_already_configured, test_late_or_missing, test_warm_up,
                               test_setup_failures, test_packets, test_on_off_cycles, test_second_client,
                               test_client_death, test_close_inside_callback}) {
            threads.emplace_back(test);
        }
        for (std::thread& t : threads) t.join();
    }
    if (failures) {
        std::fprintf(stderr, "w737_bluetooth_test: %d check(s) FAILED\n", failures.load());
        return 1;
    }
    std::printf("w737_bluetooth_test: OK (%d round(s))\n", rounds);
    return 0;
}
