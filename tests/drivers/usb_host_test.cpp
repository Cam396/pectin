#include "bulk_storage.hpp"
#include "enumeration.hpp"

#include <cassert>
#include <cstdio>
#include <cstring>

using namespace pectin::usb_stor;
using namespace pectin::usb_stor::bot;

static void commands() {
    constexpr auto small = blocks(false, false, 0x11223344, 0x100);
    constexpr auto wide = blocks(true, false, 0x1020304050607080, 0x23456789);
    const uint8_t read10[] = {0x28, 0, 0x11, 0x22, 0x33, 0x44, 0, 1, 0, 0};
    const uint8_t write16[] = {0x8a, 0, 16, 32, 48, 64, 80, 96, 112, 128, 0x23, 0x45, 0x67, 0x89, 0, 0};
    assert(small.length == sizeof read10 && !memcmp(read10, small.bytes, small.length));
    assert(wide.length == sizeof write16 && !memcmp(write16, wide.bytes, wide.length));
    static_assert(blocks(true, false, UINT32_MAX, 512).bytes[0] == 0x2a);
    static_assert(blocks(false, false, UINT64_C(1) << 32, 1).bytes[0] == 0x88);
    static_assert(blocks(false, true, 1, 1).length == 16);
    static_assert(capacity16.bytes[13] == 32 && capacity16.bytes[1] == 16);
}

// In-memory endpoint with a programmable failure on each transfer.
struct Disk {
    uint8_t request[31]{};
    uint8_t response[13] = {'U','S','B','S', 4,3,2,1};
    unsigned calls = 0, command_stalls = 0, data_stalls = 0, status_stalls = 0;
    unsigned clears_in = 0, clears_out = 0;
    unsigned data_bytes = 36, status_bytes = 13;
    bool data_in = true;

    static bool transfer(const BulkDeviceConfig &port, bool input, void *p, uint32_t size, uint32_t *done) noexcept {
        auto &d = *static_cast<Disk *>(port.transport_ctx);
        if (++d.calls == 1) {
            assert(!input && size == sizeof d.request);
            memcpy(d.request, p, size);
            *done = size;
            return !d.command_stalls;
        }
        if (d.calls == 2 && d.request[8]) {
            assert(input == d.data_in && size == d.request[8]);
            *done = d.data_bytes;
            return !d.data_stalls;
        }
        assert(input && size == sizeof d.response);
        if (d.status_stalls) {
            --d.status_stalls;
            return false;
        }
        memcpy(p, d.response, d.status_bytes);
        *done = d.status_bytes;
        return true;
    }

    static bool clear(const BulkDeviceConfig &port, bool input) noexcept {
        auto &d = *static_cast<Disk *>(port.transport_ctx);
        ++(input ? d.clears_in : d.clears_out);
        return true;
    }

    Failure run(Command c = inquiry, unsigned bytes = 36) {
        BulkDeviceConfig cfg{};
        cfg.transport_ctx = this;
        cfg.bulk_xfer = transfer;
        cfg.recover_stall = clear;
        uint8_t buf[36]{};
        return Transport(cfg).execute(0x01020304, c, data_in, bytes ? buf : nullptr, bytes).failure;
    }
};

static void transactions() {
    Disk d;
    assert(d.run() == Failure::none);
    const uint8_t wanted[31] = {'U','S','B','C',4,3,2,1,36,0,0,0,128,0,6,0x12,0,0,0,36};
    assert(!memcmp(wanted, d.request, 31) && d.calls == 3);
    d = {};
    d.data_in = false;
    assert(d.run(flush, 0) == Failure::none && d.calls == 2 && d.request[12] == 0);
    d = {};
    d.command_stalls = 1;
    assert(d.run() == Failure::command && d.calls == 1 && d.clears_out == 1);
    d = {};
    d.data_stalls = 1;
    d.data_in = false;
    assert(d.run(blocks(true, false, 0, 1)) == Failure::data && d.calls == 3 && d.clears_out == 1);
    d = {};
    d.data_bytes = 12;
    d.response[8] = 24;
    assert(d.run() == Failure::none);
    d = {};
    d.data_bytes = 12;
    assert(d.run(blocks(false, false, 0, 1)) == Failure::short_data && d.calls == 3);
    d = {};
    d.response[8] = 1;
    assert(d.run(blocks(false, true, 1, 1)) == Failure::residue);
    d = {};
    d.status_stalls = 1;
    assert(d.run() == Failure::none && d.calls == 4 && d.clears_in == 1);
    d = {};
    d.status_stalls = 2;
    assert(d.run() == Failure::status && d.calls == 4 && d.clears_in == 1);
    for (unsigned i = 0; i < 8; ++i) {
        d = {};
        d.response[i] ^= 1;
        assert(d.run() == Failure::invalid_status);
    }
    for (unsigned n = 0; n < 13; ++n) {
        d = {};
        d.status_bytes = n;
        assert(d.run() == Failure::invalid_status);
    }
    d = {};
    d.response[12] = 1;
    assert(d.run() == Failure::device);
    d = {};
    assert(d.run(Command{}) == Failure::command && !d.calls);
    assert(d.run(Command{17,{}}) == Failure::command && !d.calls);
}

static void readiness() {
    using State = Readiness::State;
    Readiness probe{};
    // Fixed-format reply captured from the 152d:0562 bridge during boot.
    uint8_t bytes[18] = {0x70, 0, 2, 0, 0, 0, 0, 10, 0, 0, 0, 0, 4, 1};
    Result check{.failure = Failure::device, .status = 1};
    Result response{.transferred = 18};
    unsigned tests = 0, senses = 0;
    auto execute = [&](const Command &cmd, void *data, uint32_t size) {
        if (cmd.bytes[0] == ready.bytes[0]) {
            assert(!data && !size);
            ++tests;
            return check;
        }
        assert(cmd.bytes[0] == sense.bytes[0] && size == sizeof bytes);
        ++senses;
        memcpy(data, bytes, size);
        return response;
    };
    uint64_t now = 123;
    for (unsigned i = 0; i < 6; ++i) {
        assert(probe.poll(now, execute) == State::pending);
        assert(!probe.due(now + 249999) && probe.due(now + 250000));
        assert(probe.poll(now + 249999, execute) == State::pending);
        now += 250000;
    }
    check = {};
    assert(probe.poll(now, execute) == State::ready && !probe.next_us);
    assert(tests == 7 && senses == 6);
    probe = {};
    assert(probe.poll(now, execute) == State::ready && !probe.next_us);
    assert(tests == 8 && senses == 6);

    check = {.failure = Failure::device, .status = 1};
    probe = {};
    assert(probe.poll(now, execute) == State::pending);
    assert(probe.poll(now + Readiness::timeout_us, execute) == State::failed);
    assert(tests == 9 && senses == 7 && !probe.next_us);
    // Interleaving a second LUN must not extend the first one's deadline.
    probe = {};
    Readiness other{};
    assert(probe.poll(now, execute) == State::pending);
    assert(other.poll(now + 1000000, execute) == State::pending);
    assert(probe.poll(now + Readiness::timeout_us - 1, execute) == State::pending);
    assert(probe.next_us == now + Readiness::timeout_us);
    assert(probe.poll(now + Readiness::timeout_us, execute) == State::failed);
    check = {};
    assert(other.poll(now + Readiness::timeout_us, execute) == State::ready);
    check = {.failure = Failure::device, .status = 1};
    auto rejected = [&] {
        probe = {};
        assert(probe.poll(now, execute) == State::failed && !probe.next_us);
    };
    bytes[13] = 2; // An initialization command is required.
    rejected();
    bytes[13] = 1;
    response.failure = Failure::invalid_status;
    rejected();
    response.failure = Failure::none;
    bytes[7] = 5;
    rejected();
    bytes[7] = 10;
    response.transferred = 13;
    rejected();
    response.transferred = 18;
    response.residue = 5;
    rejected();
    response.residue = 0;
    bytes[0] = 0xf0; // VALID refers to the information field in fixed format.
    probe = {};
    assert(probe.poll(now, execute) == State::pending);
    bytes[0] = 0x71; // Deferred error
    rejected();
    bytes[0] = 0x72;
    bytes[1] = 2;
    bytes[2] = 4;
    bytes[3] = 1;
    response.transferred = 8;
    probe = {};
    assert(probe.poll(now, execute) == State::pending);
    bytes[0] = 0x73;
    rejected();
    bytes[0] = 0x72;
    bytes[1] = 6; // UNIT ATTENTION
    probe = {};
    for (unsigned i = 0; i < 5; ++i) {
        assert(probe.poll(now, execute) == State::pending);
        now += 50000;
    }
    assert(probe.poll(now, execute) == State::failed && !probe.next_us);
    const auto before = senses;
    check.status = 2;
    rejected();
    check.failure = Failure::invalid_status;
    rejected();
    assert(senses == before);
}

int main() {
    using namespace pectin::usb;
    static_assert(Interface{8,6,0x50}.storage() && !Interface{8,6,0x62}.storage());
    static_assert(Interface{3,1,1}.hid() && !Interface{14,1,0}.hid());
    static_assert(Port{0x203}.connected() && Port{0x203}.enabled());
    static_assert(Port{0x203}.speed_id(3) == 2 && Port{0x403}.speed_id(3) == 3);
    static_assert(Port{3}.speed_id(3) == 1 && Port{3}.speed_id(4) == 4);
    commands();
    transactions();
    readiness();
    puts("PASS USB enumeration, SCSI commands, readiness, bulk transport and stall recovery");
}
