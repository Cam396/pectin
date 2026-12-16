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

int main() {
    using namespace pectin::usb;
    static_assert(Interface{8,6,0x50}.storage() && !Interface{8,6,0x62}.storage());
    static_assert(Interface{3,1,1}.hid() && !Interface{14,1,0}.hid());
    static_assert(Port{0x203}.connected() && Port{0x203}.enabled());
    static_assert(Port{0x203}.speed_id(3) == 2 && Port{0x403}.speed_id(3) == 3);
    static_assert(Port{3}.speed_id(3) == 1 && Port{3}.speed_id(4) == 4);
    commands();
    transactions();
    puts("PASS USB enumeration, SCSI commands, bulk transport and stall recovery");
}
