// 26B131 interrupt controller bindings. XNU fills the global register
// addresses before it publishes a controller object.
#include "gic.h"
#include <stddef.h>

typedef struct {
    uint8_t reserved[168];
    uint32_t lines;
    uint8_t gap[36];
    RegisterBank distributor, cpu;
} Controller;
_Static_assert(offsetof(Controller, distributor) == 208, "distributor address");
_Static_assert(offsetof(Controller, cpu) == 216, "CPU interface address");

#define VMA2_GICD_VA_PTR 0xfffffe000ac7d8f8ULL
#define VMA2_GICC_VA_PTR 0xfffffe000ac7d900ULL

static inline void hvc_crumb(uint64_t id, uint64_t a0, uint64_t a1) {
    register uint64_t x0 __asm__("x0") = 0x77770003ULL;
    register uint64_t x1 __asm__("x1") = id;
    register uint64_t x2 __asm__("x2") = a0;
    register uint64_t x3 __asm__("x3") = a1;
    __asm__ volatile("hvc #0" : "+r"(x0) : "r"(x1), "r"(x2), "r"(x3) : "memory");
}

static inline int has_gicv3_sysregs(void) {
    uint64_t pfr0 = 0;
    __asm__ volatile("mrs %0, id_aa64pfr0_el1" : "=r"(pfr0));
    return (((pfr0 >> 24) & 0xfULL) != 0ULL);
}

static inline RegisterBank distributor(void) {
    return *(RegisterBank volatile *)VMA2_GICD_VA_PTR;
}
static inline RegisterBank interface(void) {
    return *(RegisterBank volatile *)VMA2_GICC_VA_PTR;
}
static inline void commit(void) {
    __asm__ volatile("dsb sy\nisb" ::: "memory");
}

void gic_configure_shared(volatile Controller *controller) {
    const unsigned lines = controller->lines;
    RegisterBank bank = controller->distributor;
    if (!bank) return;
    gic_shared(bank, lines);
    commit();
}

void gic_configure_banked(volatile Controller *controller) {
    RegisterBank bank = controller->distributor;
    RegisterBank cpu = controller->cpu;
    gic_local(bank, cpu);
    commit();
}

int pectin_gicv2_pe_fiq_init(void) {
    if (has_gicv3_sysregs()) return 0;
    RegisterBank bank = distributor();
    RegisterBank cpu = interface();
    if (bank && cpu) {
        bank[0] = 3;
        gic_local(bank, cpu);
        commit();
        hvc_crumb(0x6100, (uint64_t)bank[0] << 32 | bank[Enable],
                  (uint64_t)cpu[0] << 32 | cpu[PriorityMask]);
    }
    return 1;
}

uint64_t pectin_gic_read_iar0(void) {
    if (!has_gicv3_sysregs()) {
        RegisterBank cpu = interface();
        return cpu ? cpu[Acknowledge] : IdMask;
    }
    uint64_t token;
    __asm__ volatile("mrs %0, S3_0_C12_C8_0" : "=r"(token));
    return token;
}

static void complete(RegisterBank cpu, uint32_t token) {
    if (!cpu) return;
    cpu[Complete] = token;
    commit();
}

void pectin_gic_write_eoir0(uint64_t token) {
    if (!has_gicv3_sysregs()) complete(interface(), token);
    else __asm__ volatile("msr S3_0_C12_C8_1, %0\nisb" :: "r"(token));
}

#define VMA2_RTCLOCK_INTR  0xfffffe000a0b17e4ULL
#define VMA2_G_INT_CTRL    0xfffffe000ac7d8d0ULL

static void signal_clock(uint32_t iar) {
    uint64_t tpidr = 0;
    __asm__ volatile("mrs %0, tpidr_el1" : "=r"(tpidr));
    uint64_t cpu_data = *(volatile uint64_t *)(tpidr + 408);
    if (cpu_data) {
        *(volatile uint32_t *)(cpu_data + 112) = 0xffffffffu;
    }
    if (cpu_data && *(volatile uint64_t *)(cpu_data + 560) == 0ULL) {
        uint64_t mp = 0;
        __asm__ volatile("mrs %0, mpidr_el1" : "=r"(mp));
        hvc_crumb(0x6300ULL, mp, iar);
    }
    ((void (*)(void))VMA2_RTCLOCK_INTR)();
}

uint64_t pectin_gicv2_sleh_irq_hook(void) {
    const uint64_t controller = *(volatile uint64_t *)VMA2_G_INT_CTRL;
    if (has_gicv3_sysregs()) return controller;
    register uint64_t ack __asm__("x0") = 0x77770007;
    __asm__ volatile("hvc #0" : "+r"(ack) :: "memory");

    RegisterBank cpu = interface();
    if (!cpu) return controller;
    unsigned hint = cpu[Peek] & IdMask;
    if (!claim_locally(controller != 0, hint)) return controller;
    if (hint != VirtualTimer) hvc_crumb(0x6200, hint, cpu[0]);

    uint32_t token = cpu[Acknowledge];
    enum irq_owner owner = owner_of(controller != 0, token);
    if (owner == Spurious) return 0;
    if (owner == Clock) signal_clock(token);
    complete(cpu, token);
    if (owner != Redeliver) return 0;

    RegisterBank bank = distributor();
    if (bank) {
        gic_redeliver(bank, token);
        commit();
    } else {
        hvc_crumb(0x6400, token, 0);
    }
    return controller;
}
