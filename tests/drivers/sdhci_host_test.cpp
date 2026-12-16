#include "transfer.hpp"
#include "bus.hpp"
#include "command.hpp"
#include <cstring>
#include <cassert>
#include <cstdio>

using namespace pectin::sdhci;

struct Card {
    bus::Capabilities caps{31, 15};
    unsigned switched = 0, clocks = 0, tuning = 0, checks = 0;
    bool time = true, tuned = true, readable = true, selectable = true;
    bus::Capabilities capabilities() { return caps; }
    bool time_left(const char *) { return time; }
    bool select(bus::Mode m, unsigned limit) {
        assert(limit == (m == bus::high_speed ? 0 : caps.limit()));
        switched = switched * 10 + m;
        return selectable;
    }
    void control(bus::Mode m) { assert(switched % 10 == m); }
    void high_speed() {}
    bool clock(unsigned mhz) { ++clocks; return mhz > 0 && mhz <= 200; }
    bool verify() { ++checks; return readable; }
    bool tune_and_verify(bus::Mode, unsigned) { ++tuning; return tuned && verify(); }
};

static void speeds() {
    for (unsigned i = 0; i != 256; ++i) {
        Card c;
        c.caps = {uint8_t(i), uint8_t(i)};
        assert(c.caps.limit() == (i & 8 ? 3 : i & 4 ? 2 : i & 2 ? 1 : 0));
        auto r = bus::negotiate(c, true, 200);
        assert(r.mhz == (i & 8 ? 200 : i & 4 ? 100 : 50));
        assert(c.switched == (i & 8 ? 3 : i & 4 ? 2 : i & 16 ? 4 : 1));
    }
    static_assert(bus::host_control(0xffff, bus::sdr104) == 0xfffb);
    static_assert(bus::host_control(0xffff, bus::sdr50) == 0xff7a);
    Card c;
    c.tuned = false;
    assert(!strcmp(bus::negotiate(c, true, 200).name, "UHS-DDR50"));
    assert(c.switched == 324 && c.tuning == 2 && c.checks == 1 && c.clocks == 5);
    c = {};
    c.readable = false;
    assert(!strcmp(bus::negotiate(c, true, 200).name, "UHS-SDR25"));
    assert(c.switched == 3241 && c.tuning == 2 && c.checks == 3 && c.clocks == 6);
    c = {};
    c.time = false;
    assert(!bus::negotiate(c, true, 100).mhz && !c.switched);
    c.selectable = false;
    assert(bus::negotiate(c, false, 200).mhz == 25 && c.switched == 1);
    c = {};
    assert(bus::negotiate(c, true, 24).mhz == 24 && !c.switched);
    assert(bus::negotiate(c, false, 42).mhz == 42 && c.switched == 1);
}

static void clock_control() {
    static_assert(internal_clock(200000000, 0) == 0);
    static_assert(internal_clock(200000000, 200000000) == 1);
    static_assert(internal_clock(200000000, 400000) == 0xfa01);
    static_assert(internal_clock(250000000, 400000) == 0x3941);
    static_assert(internal_clock(250000000, 1) == 0xffc1);
    constexpr uint32_t base = 250000000;
    for (unsigned hz = 125000; hz < base; hz += 173) {
        const auto reg = internal_clock(base, hz);
        const auto div = (reg >> 8) | ((reg & 0xc0) << 2);
        assert(2ULL * div * hz >= base);
        assert(2ULL * (div - 1) * hz < base);
    }
}

static void capacities() {
    uint32_t words[4]{};
    const CardData card{words};
    // Assemble the 120-bit host response one bit at a time in card order.
    auto field = [&](unsigned bit, unsigned width, uint32_t value) {
        for (unsigned i = 0; i < width; i++) {
            const unsigned pos = bit + i - 8;
            const auto mask = 1u << (pos % 32);
            auto &w = words[pos / 32];
            w = ((value >> i) & 1) ? w | mask : w & ~mask;
        }
    };
    field(80, 4, 9);
    field(47, 3, 5);
    for (unsigned size = 0; size < 4096; ++size) {
        field(62, 12, size);
        assert(card.capacity() == 512ULL * 128 * (size + 1));
    }
    field(126, 2, 1);
    field(48, 22, 65535);
    assert(card.version() == 1 && card.capacity() == (32ULL << 30));
    field(48, 22, 0x3fffff);
    assert(card.capacity() == (2ULL << 40));
}

static void descriptors() {
    const Segment segments[] = {{0xffff8000, 131072}, {0, 0}, {0x112233445500, 8192}};
    Descriptor out[4]{};
    assert(describe(out, 4, segments, 3, 131584) == 3);
    assert(out[0].control == 0x21 && out[0].low == 0xffff8000 && !out[0].high);
    assert(out[1].control == 0x21 && out[1].low == 0x8000 && out[1].high == 1);
    assert(out[2].control == 0x02000023 && out[2].low == 0x33445500 && out[2].high == 0x1122);
    assert(!out[3].control);
    assert(describe(out, 1, segments, 3, 65536) == 1 && out[0].control == 0x23);
    assert(!describe(out, 1, segments, 3, 65537));
    assert(!describe(out, 4, segments, 3, 140000));
    assert(!describe(out, 4, segments, 3, 0));
}

struct CardProtocol {
    unsigned stop, result;
    unsigned polls{}, writes{}, resets{}, inhibits{}, reads{}, received{}, expired{};
    unsigned mask{}, last{}, request{};
    void wr32(unsigned offset, unsigned value) {
        ++writes;
        switch (offset) {
            case 4: assert(value == 0x17040 || value == 0x17008); break;
            case 8: assert(value == 0x1234); break;
            case 12: request = value; break;
            case 0x30: last = value; break;
            default: assert(false);
        }
    }
    unsigned rd32(unsigned offset) {
        assert(offset == 0x10 + 4*reads);
        return ++reads;
    }
    bool available(unsigned flags) {
        if (inhibits++) assert(flags == 2);
        else mask = flags;
        return stop != 0;
    }
    void recover() { ++resets; }
    void inhibited(unsigned) { assert(!stop); }
    void busy_expired(unsigned) { ++expired; }
    unsigned poll(unsigned event, uint64_t usec, unsigned spins) {
        ++polls;
        if (event == 1) {
            assert(spins == (request & 16 ? 0u : 256u));
            assert(usec == (request >> 24 ? 100000u : 10000u));
        } else {
            assert(!spins);
            const auto time = event == 32 ? 1000000u : request & 16 ? 100000u : 500000u;
            assert(usec == time);
        }
        return polls == stop ? result : event | 0x40;
    }
    void receive(uint8_t *data, unsigned count) {
        assert(data && (count == 64 || count == 8));
        received += count;
    }
};

static void card_commands() {
    for (unsigned index = 0; index < 64; ++index) {
        for (unsigned flags = 0; flags < 32; ++flags) {
            for (unsigned i = 0; i < 8; ++i) {
                unsigned stop = i / 2;
                CardProtocol card{stop, i & 1 ? 0x8003u : 0u};
                uint32_t reply[4]{};
                bool busy = (flags & 3) == 3;
                bool success = command::execute(card, card, {index,0x1234,flags}, reply, nullptr);
                assert(card.mask == (busy && index != 12 ? 3u : 1u));
                assert(success == (stop > (busy ? 2u : 1u)));
                if (stop) assert(card.request == ((index << 24) | (flags << 16)));
                else assert(!card.writes);
                assert(card.resets == (stop && !success));
                assert(card.expired == (busy && i == 4));
                assert(card.reads == (success ? 4u : 0u));
                assert(reply[3] == card.reads);
                if (card.resets && card.result) assert(card.last == card.result);
            }
        }
    }
    for (unsigned bytes = 8; bytes <= 64; bytes *= 8) {
        for (unsigned i = 0; i < 10; ++i) {
            unsigned stop = i / 2;
            CardProtocol card{stop, i & 1 ? 0x8023u : 0u};
            uint8_t data[64]{};
            assert(command::execute(card, card, command::read(6,0x1234,bytes), nullptr, data) == (stop > 3));
            assert(card.mask == 3 && card.received == (stop > 2 ? bytes : 0));
            assert(card.resets == (stop > 0 && stop <= 3));
            if (stop) assert(card.request == 0x063a0010);
        }
    }
}

int main() {
    const auto single = transfer(9, 1, true, false, Transport::adma_counted);
    assert(single.command == 0x113a0011 && single.argument == 4608 && !single.auto_count);
    const auto write = transfer(5, 1, false, true, Transport::pio);
    assert(write.command == 0x183a0000 && write.argument == 5);
    const auto read = transfer(8, 1024, true, true, Transport::adma_counted);
    assert(read.command == 0x123a003b && read.size_count == 0x04007200 && read.auto_count == 1024);
    assert(transfer(3, 2, false, false, Transport::adma).command == 0x193a0027);
    assert(transfer(3, 2, true, false, Transport::pio).command == 0x123a0036);
    card_commands();
    descriptors();
    capacities();
    speeds();
    clock_control();
    puts("PASS SDHCI command phases, capacity, bus selection, clock, ADMA2 descriptors and block commands");
}
