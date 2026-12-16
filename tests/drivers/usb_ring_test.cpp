#include "endpoint.hpp"
#include <initializer_list>
#include <cassert>
#include <cstdio>

using namespace pectin::xhci;

struct Trace {
    unsigned reads = 0, writes = 0;
    void store() { ++writes; }
    void load() { ++reads; }
};

static constexpr uint64_t base = 0x1000080000ull;

static void events() {
    Trb slots[ring_size]{};
    uint8_t cycle = 1;
    uint32_t next = 0;
    Trb result{};
    for (unsigned n = 0; n < 4096; ++n) {
        const auto i = n % 64;
        const auto bit = 1u ^ (n / 64 % 2);
        assert(next == i && cycle == bit);
        Trace trace;
        assert(!ring::consume<Trace &>(slots, next, cycle, result, trace));
        assert(next == i && cycle == bit && trace.reads == 1);
        slots[i].p0 = n;
        slots[i].p1 = ~n;
        slots[i].status = n + 4;
        slots[i].ctrl = 0x8000 | bit;
        assert(ring::consume<Trace &>(slots, next, cycle, result, trace));
        assert(trace.reads == 3 && result.p0 == n && result.p1 == ~n);
        assert(result.status == n + 4 && result.ctrl == (0x8000 | bit));
    }
}

static void bulk() {
    Trb slots[ring_size]{};
    uint8_t cycle = 1;
    uint32_t next = 0;
    ring::Writer<Trace> queue{slots, base, next, cycle, {}};
    ring::Bulk transfer;
    // Visit every possible starting offset. Variable descriptor counts
    // force early Links at different positions on successive laps.
    for (uint32_t off = 0; off < 65536; ++off) {
        const uint64_t dma = 0x10ffff0000ull + off;
        for (auto size : {0u, 1u, 65536u - off, 65537u - off, 8192u, 262144u, 524288u - off}) {
            const unsigned packet = 64u << (off % 5);
            const auto prior = next;
            const auto bit = cycle;
            queue.order.writes = 0;
            assert(transfer.submit(queue, dma, size, packet));
            const bool wrap = prior + transfer.count >= 64;
            assert(cycle == (bit ^ wrap));
            if (wrap) {
                auto &jump = slots[prior];
                assert(jump.p0 == uint32_t(base) && jump.p1 == base >> 32);
                assert(!jump.status && jump.ctrl == (0x1802u | bit));
                for (auto j = prior + 1; j < 64; ++j) {
                    const auto &s = slots[j];
                    assert(!s.p0 && !s.p1 && !s.status && s.ctrl == bit);
                }
            }
            assert(queue.order.writes == 2 * transfer.count + wrap);
            uint32_t sent = 0;
            unsigned index = 0;
            do {
                unsigned i = (wrap ? 0 : prior) + index;
                auto &entry = slots[i];
                auto address = dma + sent;
                unsigned n = 65536 - (address & 65535);
                if (size - sent < n) n = size - sent;
                auto remaining = size - sent - n;
                auto packets = (remaining + packet - 1) / packet;
                assert(i < 63 && transfer.addresses[index] == base + 16 * i);
                assert(entry.p0 == uint32_t(address) && entry.p1 == address >> 32);
                assert(entry.status == (n | ((packets < 31 ? packets : 31) << 17)));
                assert(entry.ctrl == ((remaining ? 0x414u : 0x424u) | cycle));
                assert(transfer.completed(index, n + 1) == sent);
                sent += n;
                assert(transfer.completed(index, n / 2) == sent - n / 2);
                ++index;
            } while (sent < size);
            assert(index == transfer.count && next == (wrap ? 0 : prior) + index);
            const auto stores = queue.order.writes;
            assert(!transfer.submit(queue, dma, 524289 - off, packet));
            assert(!transfer.submit(queue, dma, size, 0));
            assert(queue.order.writes == stores);
        }
    }
}

static void recovery() {
    using State = EndpointState;
    for (unsigned phase = 0; phase <= 7; ++phase) {
        for (unsigned fail : {0, 14, 15, 16}) {
            for (unsigned index = 0; index < ring_size; ++index) {
                Endpoint pipe{5, 3, base, index, uint8_t(index & 1)};
                unsigned commands = 0;
                auto result = pipe.discard([&] { return State(phase); }, [&](ring::Descriptor cmd) {
                    const unsigned type = (cmd.flags >> 10) & 63;
                    assert(cmd.flags == (0x05030000u | type << 10) && !cmd.length);
                    const auto address = cmd.low | uint64_t(cmd.high) << 32;
                    if (type == 16) {
                        assert(address == base + 16 * index + (index & 1));
                    } else {
                        assert(!address && !commands && (type == 14 || type == 15));
                    }
                    commands = 100 * commands + type;
                    return type != fail;
                });
                unsigned expected = 0;
                if (phase == 1) expected = fail == 15 ? 15 : 1516;
                if (phase == 2) expected = fail == 14 ? 14 : 1416;
                if (phase == 3 || phase == 4) expected = 16;
                assert(commands == expected);
                assert(result.toggleReset == (phase == 2 && fail != 14));
                assert(result.positioned == (commands % 100 == 16 && fail != 16));
            }
        }
    }
    Endpoint pipe{1, 1, base, 0, 1};
    unsigned samples = 0, trace = 0;
    auto race = pipe.discard([&] { return ++samples == 1 ? State::Running : State::Halted; },
                             [&](ring::Descriptor cmd) {
        unsigned type = (cmd.flags >> 10) & 63;
        trace = trace * 100 + type;
        return type != 15;
    });
    assert(samples == 2 && trace == 151416 && race.positioned && race.toggleReset);
    pipe.next = ring_size;
    auto invalid = pipe.discard([] { assert(false); return State::Disabled; },
                                [](auto) { assert(false); return true; });
    assert(!invalid.positioned && !invalid.toggleReset);
}

int main() {
    recovery();
    constexpr ring::Control in{0x80, 6, 0x0100, 0x23, 18}, out{0, 9, 1, 0, 0};
    static_assert(in.begin().low == 0x01000680 && in.begin().high == 0x00120023);
    static_assert(in.begin().flags == 0x30840 && in.payload(base).flags == 0x10c04);
    static_assert(in.finish().flags == 0x1020 && out.finish().flags == 0x11020);
    static_assert(out.begin().flags == 0x840 && out.begin().length == 8);
    constexpr ring::Control dataOut{0x21, 9, 1, 0, 2};
    static_assert(dataOut.begin().flags == 0x20840 && dataOut.payload(base).flags == 0xc00);
    events();
    bulk();
    puts("PASS xHCI recovery, control stages, 4096 events and 458752 bulk transfers across 64 KiB boundaries");
}
