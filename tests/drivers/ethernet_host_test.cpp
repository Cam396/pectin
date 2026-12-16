#include "packets.hpp"
#include "queue_memory.hpp"
#include <cassert>
#include <cstdio>

using namespace pectin::eth::gem;

static void rings() {
    using R = Ring<512>;
    Descriptor ring[512]{};
    for (unsigned head = 0; head < 512; head++) {
        for (unsigned tail = 0; tail < 512; tail++) {
            assert(R::available(head, tail) == 511 - ((512 + head - tail) % 512));
        }
        ring[head].low = 1;
        ring[head].status = 123;
        int fences = 0;
        R::receive(ring, head, 0x1033221100, [&] {
            assert(ring[head].high == 0x10 && !ring[head].status);
            assert(ring[head].low == (fences ? (head == 511 ? 0x33221102u : 0x33221100u) : 1u));
            ++fences;
        });
        assert(fences == 2);
    }
    const Fragment fragments[] = {{0x1033221100, 100}, {0x1122334400, 200}, {0x1200000000, 300}};
    ring[510].status = R::idle(510);
    unsigned fences = 0;
    const auto next = R::transmit(ring, 510, fragments, 3, [&] {
        assert(ring[510].high == 0x10 && ring[510].low == 0x33221100);
        assert(ring[510].status == (fences ? 100u : 0x80000000u));
        assert(ring[511].status == (0x40000000u | 200u));
        assert(ring[0].status == (0x8000u | 300u));
        ++fences;
    });
    assert(fences == 2 && next == 1);
    assert(R::transmit(ring, 511, fragments, 1, [] {}) == 0);
    assert(ring[511].status == 0x40008064);
    assert(Received{0xc040}.complete() && Received{0xc040}.bytes() == 64);
    assert(!Received{0x8040}.complete() && !Received{0x4040}.complete());
}

struct Phy {
    unsigned reads = 0, writes = 0, delays = 0;
    uint32_t last = 0;
    int stuck = -1;
    uint32_t rd32(unsigned reg) {
        if (reg == 0x34) return 0xabcd1234;
        assert(reg == 8);
        ++reads;
        return int(writes) == stuck || (reads & 1) ? 0 : 4;
    }
    void wr32(unsigned reg, uint32_t value) {
        assert(reg == 0x34);
        ++writes;
        last = value;
    }
};

static void link() {
    Phy phy;
    auto delay = [&](unsigned us) { assert(us == 2); ++phy.delays; };
    assert(access(phy, delay, Operation::read, 1, 25) == 0x1234);
    assert(phy.last == 0x60e60000 && phy.delays == 2);
    assert(access(phy, delay, Operation::write, 0, 1, 0x4321) == 0);
    assert(phy.last == 0x50064321);
    phy = {};
    phy.stuck = 0;
    assert(access(phy, delay, Operation::read, 1, 1) < 0 && !phy.writes && phy.delays == 10000);
    phy = {};
    phy.stuck = 1;
    assert(access(phy, delay, Operation::write, 1, 1) < 0 && phy.writes == 1 && phy.delays == 10001);
    const Mode previous{100, false};
    assert(negotiated(-1, previous).mbps == 100 && !negotiated(0xffff, previous).full);
    assert(negotiated(2 << 8, previous).mbps == 10 && negotiated(2 << 8, previous).full);
    assert(negotiated(3 << 8, previous).mbps == 100 && !negotiated(3 << 8, previous).full);
    assert(negotiated(7 << 8, previous).mbps == 1000 && negotiated(7 << 8, previous).full);
    assert(configuration({1000, true}, false) == 0x01d6a542);
    assert(configuration({100, false}, true) == 0x01d6a151);
}

struct Sink {
    unsigned reads = 0, delivered = 0, dropped = 0, errors = 0;
    void acquire() { ++reads; }
    bool deliver(unsigned slot, unsigned length, Checksum status) {
        assert(length >= 14 && length <= 2046);
        if (slot == 2) return false;
        assert(slot == 6 || slot == 1);
        assert(status.flags == (slot == 6 ? 0x300u : 0xf00u));
        assert(status.sum == (slot == 6 ? 0u : 0xffffu));
        ++delivered;
        return true;
    }
    void recycle(unsigned, bool complete) {
        if (complete) ++dropped;
        else ++errors;
    }
};

static void receive_packets() {
    Descriptor slots[8]{};
    for (unsigned i = 0; i < 8; ++i) {
        slots[i].low = rx_owned;
        slots[i].status = 0xc000 | 64;
    }
    slots[3].low = 0;
    slots[5].status = 0x4000 | 30;
    slots[6].status = 0xc000 | 14 | (1 << 22);
    slots[7].status = 0xc000 | 2047;
    slots[0].status = 0xc000 | 13;
    slots[1].status = 0xc000 | 2046 | (2 << 22);
    Sink sink;
    unsigned cursor = 5;
    assert(drain<8>(slots, cursor, 2, 2046, sink) == 2 && cursor == 7);
    assert(drain<8>(slots, cursor, 8, 2046, sink) == 4 && cursor == 3);
    assert(sink.reads == 8 && sink.delivered == 2 && sink.dropped == 3 && sink.errors == 1);
    static_assert(checksum(0).flags == 0 && checksum(3 << 22).sum == 65535);
}

struct Part {
    unsigned length;
    uint64_t address;
    Part *next;
};

struct Mapping {
    unsigned maps = 0;
    Part *next(Part *p) { return p->next; }
    unsigned length(Part *p) { return p->length; }
    uint64_t map(Part *p, unsigned n) {
        assert(p->length == n);
        ++maps;
        return p->address;
    }
};

static void send() {
    Part tail{300, 0x1000, nullptr}, middle{0, 0, &tail}, head{20, 0x3000, &middle};
    Mapping mapping;
    Outgoing<2> frame{};
    assert(frame.gather(&head, mapping, 2, true) && !frame.linear && frame.count == 2);
    assert(frame.parts[0].address == 0x3000 && frame.parts[1].bytes == 300 && mapping.maps == 2);
    assert(!Outgoing<2>{}.gather(&head, mapping, 1, false));
    assert(!Outgoing<1>{}.gather(&head, mapping, 1, true));
    frame = {};
    tail.address = 0;
    assert(frame.gather(&head, mapping, 1, false) && frame.linear && frame.count == 1);
    assert(!Outgoing<2>{}.gather(&head, mapping, 0, false));
    assert(!Outgoing<2>{}.gather(&head, mapping, 1, true));
    assert(!Outgoing<2>{}.gather(static_cast<Part *>(nullptr), mapping, 1, false));

    struct Meta { Part *mbuf; unsigned desc_count; bool uses_tx_lin; };
    Meta records[8]{};
    Descriptor ring[8]{};
    records[7] = {&head, 3, false};
    records[2] = {&tail, 1, true};
    unsigned cursor = 7, freed = 0;
    bool busy = true;
    auto release = [&](Part *p) { assert(p == (freed ? &tail : &head)); ++freed; };
    assert(!retire<8>(ring, records, cursor, 3, busy, release));
    ring[7].status = tx_owned;
    assert(retire<8>(ring, records, cursor, 3, busy, release) == 1);
    assert(freed == 1 && cursor == 2 && busy && !records[7].mbuf);
    assert(ring[7].status == (tx_owned | tx_wrap) && ring[0].status == tx_owned);
    ring[2].status = tx_owned;
    assert(retire<8>(ring, records, cursor, 3, busy, release) == 1);
    assert(freed == 2 && cursor == 3 && !busy);
}

struct Memory {
    unsigned fail, requests = 0, mappings = 0;
    unsigned allocate() { return ++requests == fail ? 0 : requests; }
    void *prepare(unsigned id, uint64_t &address, bool uncached) {
        assert(id && id <= 4 && requests == 4 && uncached == (id != 4));
        address = 0x10000ull * id;
        return ++mappings + 4 == fail ? nullptr : this;
    }
};

struct Registers {
    struct Write { unsigned offset, data; };
    Write records[25];
    unsigned count = 0, checked = 0;
    void wr32(unsigned offset, unsigned data) {
        assert(count < 25);
        records[count++] = {offset, data};
    }
    void expect(unsigned offset, unsigned value) {
        assert(checked < count && records[checked].offset == offset && records[checked].data == value);
        ++checked;
    }
};

static void queues() {
    for (unsigned fail = 0; fail <= 8; ++fail) {
        Memory memory{fail};
        void *mapped[4]{};
        unsigned owners[4]{};
        uint64_t addresses[4]{};
        assert(allocate_pages(memory, owners, mapped, addresses) == !fail);
        assert(memory.requests == 4 && memory.mappings == (fail && fail <= 4 ? 0 : 4));
    }
    for (unsigned flags = 0; flags < 256; ++flags) {
        Registers regs{};
        program_queues(regs, 0x1180010000ull, 0x12f0040000ull, 0x1400060000ull, flags);
        regs.expect(0x18, 0x80010000);
        regs.expect(0x4d4, 17);
        regs.expect(0x1c, 0xf0040000);
        regs.expect(0x4c8, 18);
        for (unsigned id = 1; id <= 7; ++id) {
            if (!(flags & (1u << id))) continue;
            regs.expect(0x47c + id * 4, 0x60000);
            regs.expect(0x43c + id * 4, 0x60010);
            regs.expect(0x61c + id * 4, ~0u);
        }
        assert(regs.checked == regs.count);
    }
}

int main() {
    queues();
    receive_packets();
    send();
    rings();
    link();
    puts("PASS GEM queue configuration, packet delivery, fragment publication, RX and TX wrap, link modes and MDIO timeouts");
}
