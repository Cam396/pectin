#include "a76.h"
#include "gic.h"
#include "lanes.h"
#include "power.h"
#include "sampling.h"
#include "scalar.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static void interrupts(void) {
    uint32_t bank[1024], cpu[8] = {0};
    gic_local(NULL, NULL);
    gic_shared(NULL, 64);
    for (unsigned count = 32; count <= 1024; count += 32) {
        memset(bank, 0x55, sizeof bank);
        gic_shared(bank, count);
        assert(bank[0] == 3 && bank[Group] == 0x55555555);
        for (unsigned line = 32; line < 1024; ++line) {
            assert(bank[Group + line/32] == (line < count ? UINT32_MAX : 0x55555555));
            assert(bank[Priority + line/4] == (line < count ? 0 : 0x55555555));
            assert(bank[Targets + line/4] == (line < count ? 0x01010101 : 0x55555555));
        }
    }
    gic_shared(bank, UINT32_MAX);
    assert(bank[Enable] == 0x55555555 && bank[Targets + 256] == 0x55555555);
    gic_local(bank, cpu);
    assert(bank[Group] == UINT32_MAX && bank[Enable] == 0x800ffff);
    assert(cpu[0] == 7 && cpu[PriorityMask] == 255 && cpu[BinaryPoint] == 3);
    assert(claim_locally(0, 40) && owner_of(0, 40) == Early);
    assert(!claim_locally(1, 40) && claim_locally(1, 27));
    assert(owner_of(1, 27) == Clock && owner_of(0, 27) == Clock);
    for (unsigned i = 1020; i <= 1023; ++i) assert(owner_of(1, i) == Spurious);
    // Timer observed, but another source won the acknowledge race.
    for (unsigned i = 0; i <= 1019; ++i) {
        if (i == 27) continue;
        uint32_t token = i | ((i % 8) << 10);
        assert(owner_of(1, token) == Redeliver);
        gic_redeliver(bank, token);
        if (i < 16) assert(((uint8_t *)bank)[SendPending+i] == (1u << (i%8)));
        else assert(bank[Pending + i/32] == (1u << (i%32)));
    }
}

static void firmware(void) {
    assert(power_request(0x84000000, 0, 4, 4).value == 0x10001);
    for (unsigned i = 0; i != 256; ++i) {
        struct power_call c = power_request(CPU_ON64, i | 0x100, 4, 3);
        if (i == 1 || i == 2) assert(c.action == Wake && c.value == i);
        else assert(c.action == Reply && c.value == (uint64_t)-2);
    }
    assert(power_request(CPU_ON64, 3, 4, 4).action == Wake);
    assert(wake_result(-4) == 0 && wake_result(-3) == (uint64_t)-3 && !wake_result(0));
    const uint64_t ids[] = {CPU_ON64, SYSTEM_RESET, SYSTEM_OFF, 0x84000003, 0x84000012};
    for (unsigned i = 0; i < 5; ++i) {
        struct power_call f = power_request(0x8400000a, ids[i], 4, 4);
        assert(f.action == Reply && f.value == (i < 3 ? 0 : UINT64_MAX));
        if (i) assert(power_request(ids[i], 0, 4, 4).action == (i < 3 ? PowerDown : Unknown));
    }
    uint16_t cnt = 0;
    for (unsigned i = 1; i < 100000; ++i)
        assert(should_report(&cnt) == (i <= 256 && !(i & (i-1))));
    assert(cnt == 256);
}

static void instructions(void) {
    assert(vector_op(0xce000000) == XorThree && vector_op(0xce008000) == Unsupported);
    assert(vector_op(0xce200000) == BitClearXor && vector_op(0xce608c00) == RotateXor);
    assert(vector_op(0xce608800) == Unsupported && vector_op(0xce80fc00) == XorRotate);
    assert(lane_result(XorThree, 5, 6, 9, 0) == 10);
    assert(lane_result(BitClearXor, 5, 6, 3, 0) == 1);
    assert(lane_result(RotateXor, 5, 1ULL << 63, 0, 0) == 4);
    uint64_t expected = 0x123456789abcdef0ULL;
    for (unsigned i = 0; i != 64; ++i) {
        assert(lane_result(XorRotate, 0x123456789abcdef1ULL, 1, 0, i) == expected);
        expected = (expected >> 1) | (expected << 63);
    }
    assert(a76_instruction(0xd50342df, application) == 0xd50342df);
    assert(a76_instruction(0xd50342df, kernel_image) == 0xd50342df);
    assert(a76_instruction(0xd53be0c3, application) == 0xd53be043);
    assert(a76_instruction(0xd53be0c3, kernel_image) == 0xd53be0c3);
    assert(a76_instruction(0xd508801f, application) == 0xd508801f);
    assert(a76_instruction(0xd508801f, kernel_image) == 0xd508831f);
}

// Two deliberately discontiguous translations with the first at the higher address.
struct pages {
    _Alignas(8) uint8_t second[4096], first[4096];
    int fail;
};

static int resolve(void *opaque, uint64_t address, int store, volatile uint8_t **out) {
    struct pages *p = opaque;
    assert(address < 8192);
    if (address >= 4096 && p->fail) return store ? 2 : 1;
    *out = address >= 4096 ? p->second + (address - 4096) : p->first + address;
    return 0;
}

static void scalars(void) {
    struct pages p;
    for (unsigned width = 1; width <= 8; width *= 2) {
        for (unsigned addr = 4080; addr < 4104; ++addr) {
            memset(&p, 0, sizeof p);
            uint64_t value = 0x9876543210abcdefULL, got = 0;
            if (addr < 4096 && addr + width > 4096) {
                p.fail = 1;
                assert(scalar_access(&p, resolve, addr, width, 1, &value) == 2);
                assert(scalar_access(&p, resolve, addr, width, 0, &got) == 1);
                for (unsigned j = addr; j < 4096; ++j) assert(!p.first[j]);
                p.fail = 0;
            }
            assert(!scalar_access(&p, resolve, addr, width, 1, &value));
            uint64_t expected = 0;
            memcpy(&expected, &value, width);
            assert(!scalar_access(&p, resolve, addr, width, 0, &got));
            assert(got == expected);
            for (unsigned i = 0; i < width; ++i) {
                volatile uint8_t *byte;
                assert(!resolve(&p, addr+i, 0, &byte));
                assert(*byte == (uint8_t)(value >> (8*i)));
            }
        }
    }
    assert(extend_load(0x80, 1, 2) == (uint64_t)-128);
    assert(extend_load(0x8001, 2, 3) == 0xffff8001);
    assert(extend_load(0xffffffff, 4, 2) == UINT64_MAX);
    assert(extend_load(0xffffffff, 4, 1) == 0xffffffff);
}

int main(void) {
    scalars();
    interrupts();
    firmware();
    instructions();
    puts("PASS CPU services, IRQ ownership and instruction semantics");
}
