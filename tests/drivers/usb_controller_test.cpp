#include "controller.hpp"
#include <cassert>
#include <cstdio>

using namespace pectin::xhci;
namespace {
struct Registers {
    uint32_t data[0x10000 / 4]{};
    unsigned writes{}, calls{};
    uint32_t log[64]{};
    uint32_t rd32(uint32_t offset) {
        ++calls;
        return at(offset);
    }
    void wr32(uint32_t offset, uint32_t value) {
        assert(writes < 64);
        log[writes++] = offset;
        at(offset) = value;
    }
    uint32_t &at(uint32_t offset) {
        assert(offset < sizeof data && !(offset & 3));
        return data[offset / 4];
    }
};

void probe() {
    Registers io;
    for (unsigned length = 0; length < 256; ++length) {
        io.data[0] = 0x01100000 | length;
        io.calls = 0;
        const auto cap = host::probe(io, 16);
        assert(cap.valid() == (length >= 32 && length <= 128));
        if (!cap.valid()) assert(io.calls == 1);
    }
    io.data[0] = 0xffff0040;
    assert(!host::probe(io, 16).valid());
    io.data[0] = 0x40;
    assert(!host::probe(io, 16).valid());
    io.data[0] = 0x1100040;
    for (unsigned i = 0; i < 1024; ++i) {
        io.data[2] = ((i & 31u) << 27) | ((i >> 5) << 21) | 0x1fffff;
        io.data[4] = i;
        io.data[5] = 0x1237;
        io.data[6] = 0x567f;
        const auto cap = host::probe(io, 16);
        assert(cap.scratch == i && cap.doorbell == 0x1234 && cap.runtime == 0x5660);
        assert(cap.stride == (i & 4 ? 64 : 32));
    }
}

struct Publish {
    Registers &io;
    host::Segment &segment;
    void store() {
        assert(io.writes == 5 && segment.count == ring_size && !segment.reserved);
        assert(segment.low == 0xc000 && segment.high == 16);
    }
};

void exercise(uint32_t family) {
    Registers io;
    io.data[0] = 0x1100040;
    io.data[1] = 0x14000020;
    io.data[6] = 0x81f;
    io.at(0xc120) = family << 16;
    io.at(0xc110) = io.at(0xc100) = io.at(0xc104) = ~0u;
    const auto caps = host::probe(io, 16);
    assert(caps.slots == 16 && caps.ports == 20);
    if (family) {
        assert(io.writes == 3 && io.at(0xc110) == 0xffffdfff);
        assert(io.at(0xc100) == 0xffffff0e && io.at(0xc104) == 0xfffff8ff);
    } else assert(!io.writes);

    unsigned elapsed = 0;
    auto delay = [&](unsigned us) { elapsed += us; };
    host::Controller<Registers, decltype(delay)> controller{io, caps, delay};
    controller.restart();
    assert(elapsed == 520000 && io.at(0x40) == 2);
    io.writes = 0;
    host::Segment segment{};
    controller.bind({0x1000004000, 0x1000008000, 0x100000c000, 0x1000010000},
                    segment, Publish{io, segment});
    const unsigned order[] = {0x78,0x70,0x74,0x58,0x5c,0x828,0x838,0x83c,0x830,0x834,0x824,0x820};
    assert(io.writes == sizeof order / sizeof order[0]);
    for (unsigned i = 0; i < io.writes; ++i) assert(io.log[i] == order[i]);
    assert(io.at(0x58) == 0x8001 && io.at(0x5c) == 16 && io.at(0x830) == 0x10000);
    assert(io.at(0x838) == 0xc000 && io.at(0x824) == 500 && io.at(0x820) == 2);

    io.at(0x44) = 1;
    io.at(0x440) = 1 | (1 << 17);
    io.at(0x450) = 0x201;
    io.at(0x540) = 1;
    assert(controller.start(16) == 3 && controller.stopped());
    assert(io.at(0x40) == 5 && elapsed == 530000);
    assert(io.at(0x440) == 0x200 && io.at(0x450) == 0x201 && io.at(0x540) == 1);
}
}

int main() {
    probe();
    exercise(0);
    exercise(0x5533);
    exercise(0x3331);
    puts("PASS DWC3, xHCI capability fields, bounded waits, ring publication and port power");
}
