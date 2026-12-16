#pragma once
#include <stdint.h>

// GIC-400 register banks, in 32-bit words. Local interrupts use the
// banked first 32 bits. Peripheral interrupts are shared by all CPUs.
enum {
    Group = 0x80 / 4, Enable = 0x100 / 4, Pending = 0x200 / 4,
    Priority = 0x400 / 4, Targets = 0x800 / 4, SendPending = 0xf20,
    PriorityMask = 1, BinaryPoint = 2, Acknowledge = 3, Complete = 4, Peek = 6,
    VirtualTimer = 27, LastNormal = 1019, IdMask = 1023
};

typedef volatile uint32_t *RegisterBank;

static inline void gic_shared(RegisterBank bank, uint32_t lines) {
    if (!bank) return;
    if (lines > IdMask + 1u) lines = IdMask + 1u;
    for (uint32_t line = 32; line < lines; line += 32)
        bank[Group + line / 32] = UINT32_MAX;
    for (uint32_t line = 32; line < lines; line += 4) {
        bank[Priority + line / 4] = 0;
        bank[Targets + line / 4] = 0x01010101; // CPU 0 until the driver sets affinity
    }
    bank[0] = 3;
}

static inline void gic_local(RegisterBank distributor, RegisterBank cpu) {
    if (distributor) {
        distributor[Group] = UINT32_MAX;
        for (unsigned i = Priority; i != Priority + 8; ++i) distributor[i] = 0;
        distributor[Enable] = (1u << VirtualTimer) | 0xffff;
    }
    if (cpu) {
        cpu[BinaryPoint] = 3;
        cpu[PriorityMask] = 255;
        cpu[0] = 7;
    }
}

enum irq_owner { Spurious, Clock, Early, Redeliver };

// A pending virtual timer can be overtaken by a higher priority interrupt.
// Only the token read during acknowledgment determines what was claimed.
static inline int claim_locally(int attached, uint32_t hint) {
    return !attached || (hint & IdMask) == VirtualTimer;
}

static inline enum irq_owner owner_of(int attached, uint32_t token) {
    unsigned id = token & IdMask;
    if (id > LastNormal) return Spurious;
    if (id == VirtualTimer) return Clock;
    return attached ? Redeliver : Early;
}

static inline void gic_redeliver(RegisterBank bank, uint32_t token) {
    unsigned id = token & IdMask;
    if (id < 16) {
        // SGIs also encode the originating CPU.
        volatile uint8_t *bytes = (volatile uint8_t *)bank;
        bytes[SendPending + id] = 1u << ((token >> 10) & 7);
    } else {
        bank[Pending + id / 32] = 1u << (id % 32);
    }
}
