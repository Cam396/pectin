// 26B131 saved-state dispatch. The caller resumes at the saved PC,
// forwards the exception, or retries through the normal data fault path.
#include "lanes.h"
#include "scalar.h"
#include <stddef.h>
#include <stdint.h>
#include "a76.h"

typedef struct {
    uint32_t flavor;
    uint32_t count;
    uint64_t x[31];
    uint64_t sp;
    uint64_t pc;
    uint32_t cpsr;
    uint32_t pad;
    uint64_t far;
    uint32_t esr;
} __attribute__((packed)) arm_saved_state64_t;

/* XNU vma2 (26B131) phystokv @ 0xfffffe000a09e740 */
typedef uint64_t (*phystokv_fn_t)(uint64_t pa);
#define VMA2_PHYSTOKV_VA 0xfffffe000a09e740ULL

_Static_assert(offsetof(arm_saved_state64_t, pc) == 0x108, "instruction pointer");
_Static_assert(offsetof(arm_saved_state64_t, far) == 0x118, "fault address");
_Static_assert(offsetof(arm_saved_state64_t, esr) == 0x120, "exception syndrome");

#include "flagm.h" /* FEAT_FlagM / FEAT_FlagM2, emitted by Rosetta 2 */

// Register 31 is the stack pointer for addressing and zero for data.
static inline uint64_t get_reg(const arm_saved_state64_t *ss, unsigned r) {
    return r == 31 ? 0 : ss->x[r];
}
static inline uint64_t get_reg_sp(const arm_saved_state64_t *ss, unsigned r) {
    return r == 31 ? ss->sp : ss->x[r];
}
static inline void set_reg(arm_saved_state64_t *ss, unsigned r, uint64_t value) {
    if (r != 31) ss->x[r] = value;
}
static inline void set_reg_sp(arm_saved_state64_t *ss, unsigned r, uint64_t value) {
    if (r == 31) ss->sp = value;
    else ss->x[r] = value;
}

/* EL0 SIMD&FP state lives in XNU's saved context, not in the live registers.
 *
 * ss is the base of the thread's arm_context_t (sleh_synchronous's first argument):
 *   +0x000 arm_saved_state64 (flavor 0x15)       +0x130 arm_neon_saved_state64 header
 *   +0x140 q0..q31 (16 bytes each)               +0x340 fpsr   +0x344 fpcr
 * Verified in 26B131: the EL0 exception entry spills with "stp q0,q1,[x0,#320]" ..
 * "stp q30,q31,[x0,#800]", "str fpsr -> [x0,#832]", "str fpcr -> [x0,#836]"
 * (0xfffffe0009ece420) and the return-to-user path reloads every Q register from
 * the same slots (0xfffffe0009eceb24..eb60) before ERET. A result written to a live
 * V register here is therefore overwritten on the way out, so the emulated
 * instruction must read and write these slots. */
#define CTX_NEON_FLAVOR_OFF 0x130u
#define CTX_NEON_Q_OFF      0x140u
#define CTX_NEON_FPSR_OFF   0x340u
#define CTX_NEON_FPCR_OFF   0x344u
#define ARM_NEON_SAVED_STATE64 0x17u

#define FPSR_IOC (1u << 0)   /* invalid operation */
#define FPSR_IXC (1u << 4)   /* inexact */
#define FPSR_IDC (1u << 7)   /* input denormal (flushed to zero) */
#define FPCR_FZ  (1u << 24)

static inline volatile uint32_t *ctx_u32(arm_saved_state64_t *ss, uint32_t off) {
    return (volatile uint32_t *)((uint8_t *)ss + off);
}

/* 1 if the context carries a 64-bit NEON save area we can read and write. */
static inline int neon_state_ok(arm_saved_state64_t *ss) {
    return *ctx_u32(ss, CTX_NEON_FLAVOR_OFF) == ARM_NEON_SAVED_STATE64;
}

static inline void read_qreg(arm_saved_state64_t *ss, uint32_t r, uint64_t out[2]) {
    const volatile uint64_t *q =
        (const volatile uint64_t *)((uint8_t *)ss + CTX_NEON_Q_OFF + 16u * (r & 31u));
    out[0] = q[0];
    out[1] = q[1];
}

static inline void write_qreg(arm_saved_state64_t *ss, uint32_t r, const uint64_t in[2]) {
    volatile uint64_t *q = (volatile uint64_t *)((uint8_t *)ss + CTX_NEON_Q_OFF + 16u * (r & 31u));
    q[0] = in[0];
    q[1] = in[1];
}

/* PAR_EL1 is not saved across an interrupt or a thread switch, so one between AT and MRS can leave
 * another translation's result here: a spurious SIGILL, or the wrong page. Mask IRQ and FIQ. */
#define AT_PAR(op, par, va) do { uint64_t _daif; __asm__ volatile( \
        "mrs %1, daif\nmsr daifset, #3\nat " op ", %2\nisb\nmrs %0, par_el1\nmsr daif, %1\n" \
        : "=&r"(par), "=&r"(_daif) : "r"((uint64_t)(va)) : "memory"); } while (0)

/* FEAT_FRINTTS, scalar, toward zero: FRINT32Z / FRINT64Z Sd,Sn and Dd,Dn. Out of range, NaN and
 * infinity give -2^(n-1). Integer arithmetic only; returns the result bits, *fl the FPSR flags. */
static inline uint64_t pectin_frint_z(uint64_t b, int dbl, int n, int fz, uint32_t *fl) {
    const int fb = dbl ? 52 : 23, bias = dbl ? 1023 : 127, top = dbl ? 0x7ff : 0xff;
    const uint64_t sbit = 1ULL << (dbl ? 63 : 31);
    const uint64_t frac = b & ((1ULL << fb) - 1ULL), sign = b & sbit;
    const int be = (int)((b >> fb) & (uint64_t)top), e = be - bias;
    const uint64_t least = sbit | ((uint64_t)(n - 1 + bias) << fb);
    *fl = 0u;
    if (be == 0) {                                   /* zero or denormal */
        if (frac != 0ULL) *fl = fz ? 0x80u : 0x10u;  /* IDC : IXC */
        return sign;
    }
    if (e < 0) { *fl = 0x10u; return sign; }
    if (be == top || e >= n - 1) {
        uint64_t cut = (e < fb) ? (b & ~((1ULL << (fb - e)) - 1ULL)) : b;
        if (be != top && cut == least) { if (cut != b) *fl = 0x10u; return least; }
        *fl = 0x01u; return least;                   /* IOC */
    }
    if (e >= fb) return b;
    uint64_t low = (1ULL << (fb - e)) - 1ULL;
    if (b & low) *fl = 0x10u;
    return b & ~low;
}

static inline uint64_t translate_el0_read(uint64_t va) {
    uint64_t par = 1;
    AT_PAR("s1e0r", par, va);
    if (par & 1ULL) return 0ULL;
    return (par & 0x0000fffffffff000ULL) | (va & 0xfffULL);
}

static inline uint64_t translate_el0_write(uint64_t va) {
    uint64_t par = 1;
    AT_PAR("s1e0w", par, va);
    if (par & 1ULL) return 0ULL;
    return (par & 0x0000fffffffff000ULL) | (va & 0xfffULL);
}

/* Execute-only EL0 pages (JSC's separated-W^X JIT heap is mapped --x, max_prot --x, because the
 * commpage reports no APRR/SPRR on the Pi): AT S1E0R fails there, yet the CPU just fetched the
 * trapping instruction from it. AT S1E1R ignores PAN and XNU keeps EL1 read access on user
 * execute-only PTEs, so translate with the EL1 read check instead. */
static inline uint64_t translate_el0_fetch(uint64_t va) {
    uint64_t pa = translate_el0_read(va);
    if (pa != 0ULL) return pa;
    uint64_t par = 1;
    AT_PAR("s1e1r", par, va);
    if (par & 1ULL) return 0ULL;
    return (par & 0x0000fffffffff000ULL) | (va & 0xfffULL);
}

static inline uint64_t call_phystokv(uint64_t pa) {
    phystokv_fn_t fn = (phystokv_fn_t)VMA2_PHYSTOKV_VA;
    return fn(pa);
}

/* Shim return codes understood by the sleh_synchronous hook trampoline. */
#define SHIM_HANDLED 0    /* state updated; return to EL0 */
#define SHIM_UNHANDLED 1  /* continue normal EC=0 dispatch (SIGILL) */
#define SHIM_DATA_ABORT 2 /* ss->esr/ss->far now describe an EL0 data abort; dispatch it */

/* AT S1E0R / S1E0W probe. Returns raw PAR_EL1 (bit 0 set = translation failed). */
static inline uint64_t at_el0(uint64_t va, int write) {
    uint64_t par = 1;
    if (write) {
        AT_PAR("s1e0w", par, va);
    } else {
        AT_PAR("s1e0r", par, va);
    }
    return par;
}

/* Turn a failed EL0 access into the data abort the hardware would have raised, so XNU's
 * normal user-abort path runs vm_fault (demand paging, COW) or delivers SIGSEGV/SIGBUS.
 * After a successful fault the instruction re-executes, traps again and is emulated. */
static int raise_el0_dabt(arm_saved_state64_t *ss, uint64_t va, uint64_t par, uint32_t wnr) {
    uint32_t fsc = (uint32_t)((par >> 1) & 0x3fu); /* PAR_EL1.FST == ESR DFSC encoding */
    ss->far = va;
    ss->esr = (0x24u << 26) | (1u << 25) | ((wnr & 1u) << 6) | fsc; /* EC=DABT_EL0, IL=1 */
    return SHIM_DATA_ABORT;
}

static int user_byte(void *context, uint64_t address, int store, volatile uint8_t **result) {
    uint64_t mapping = at_el0(address, store);
    if (mapping & 1) return raise_el0_dabt(context, address, mapping, store);
    uint64_t physical = (mapping & 0x0000fffffffff000ULL) | (address & 4095);
    *result = (volatile uint8_t *)call_phystokv(physical);
    return *result ? SHIM_HANDLED : SHIM_UNHANDLED;
}

static void flush_code_page(uint64_t kva_page, uint64_t uva_page) {
    /* Clean D-cache by VA to PoU for the kernel alias, invalidate I-cache for the user VA */
    for (uint64_t off = 0; off < 0x4000ULL; off += 64ULL) {
        uint64_t ka = kva_page + off;
        __asm__ volatile("dc cvau, %0" :: "r"(ka) : "memory");
    }
    __asm__ volatile("dsb ish" ::: "memory");
    /* Invalidate I-cache globally (PoU, inner shareable) so every core & alias sees new insns */
    __asm__ volatile("ic ialluis\ndsb ish\nisb" ::: "memory");
    (void)uva_page;
}

/*
 * x86_64 (Rosetta 2) threads all run on one CPU.
 *
 * Rosetta's translated code assumes the x86 memory model (TSO), which Apple cores provide in
 * hardware and the A76 does not: on four cores a translated message-passing litmus test sees
 * forbidden orderings. Threads that never run at the same time cannot observe each other's
 * reordering, so every translated thread is bound to the same CPU. Translated code traps here
 * within microseconds of starting (CFINV/RMIF follow nearly every flag-setting x86 instruction),
 * so the first trap binds the thread; native threads only pay one load.
 *
 * thread_bind() binds the current thread; AST_URGENT|AST_PREEMPT makes ast_taken_user block it
 * on the way back to EL0, and thread_select/thread_setrun then put it on the bound CPU before it
 * runs another x86 instruction. (AST_PREEMPT alone goes through csw_check, which would keep it
 * here.) Offsets and addresses are vma2 26B131: thread_bind, cpu_to_processor,
 * thread->bound_processor, the translated flag tested by the EL0 vectors, machine.CpuDatap,
 * cpu_data.cpu_pending_ast and the packed CPU number.
 */
#define VMA2_THREAD_BIND_VA 0xfffffe0009f5fa5cULL
#define VMA2_CPU_TO_PROCESSOR_VA 0xfffffe000a09b8d8ULL
#define VMA2_THREAD_TRANSLATED_OFF 0x120u
#define VMA2_THREAD_BOUND_PROCESSOR_OFF 0x270u
#define VMA2_THREAD_CPU_NUMBER_OFF 0x190u
#define VMA2_THREAD_CPUDATAP_OFF 0x198u
#define VMA2_CPU_PENDING_AST_OFF 0x4cu
#define VMA2_AST_PREEMPT_URGENT 0x5u
#define TRANSLATED_CPU 3 /* highest CPU present at or below this one; CPU 0 takes most interrupts */

typedef uint64_t (*thread_bind_fn_t)(uint64_t processor);
typedef uint64_t (*cpu_to_processor_fn_t)(int cpu);

static void bind_translated_thread(void) {
    uint64_t th;
    __asm__ volatile("mrs %0, tpidr_el1" : "=r"(th));
    if ((*(const volatile uint64_t *)(th + VMA2_THREAD_TRANSLATED_OFF) & 1ULL) == 0ULL) return;
    if (*(const volatile uint64_t *)(th + VMA2_THREAD_BOUND_PROCESSOR_OFF) != 0ULL) return;

    uint64_t proc = 0;
    int cpu = TRANSLATED_CPU;
    for (; cpu >= 0; cpu--) {
        proc = ((cpu_to_processor_fn_t)VMA2_CPU_TO_PROCESSOR_VA)(cpu);
        if (proc != 0ULL) break;
    }
    if (proc == 0ULL) return;
    (void)((thread_bind_fn_t)VMA2_THREAD_BIND_VA)(proc);

    uint64_t daif;
    __asm__ volatile("mrs %0, daif\nmsr daifset, #2" : "=r"(daif)::"memory");
    if ((int)*(const volatile uint16_t *)(th + VMA2_THREAD_CPU_NUMBER_OFF) != cpu) {
        uint64_t cdp = *(const volatile uint64_t *)(th + VMA2_THREAD_CPUDATAP_OFF);
        *(volatile uint32_t *)(cdp + VMA2_CPU_PENDING_AST_OFF) |= VMA2_AST_PREEMPT_URGENT;
    }
    __asm__ volatile("msr daif, %0" ::"r"(daif) : "memory");
}

__attribute__((section(".text.entry")))
int pectin_arm64e_el1_shim(arm_saved_state64_t *ss, uint32_t esr) {
    (void)esr;
    /* Only handle 64-bit EL0 (flavor == 0x15 / ARM_SAVED_STATE64 and CPSR.M[3:0] == 0) */
    if (ss->flavor != 0x15u) return 1;
    if ((ss->cpsr & 0xfu) != 0u) return 1;

    uint64_t pc = ss->pc;
    if ((pc & 3ULL) != 0ULL) return 1;

    bind_translated_thread();

    /* The CPU has just fetched this instruction, so a failed lookup is passing. Accept an address
     * only when two lookups in a row agree; bounded, so a real fault still ends in SIGILL. */
    uint64_t pa = translate_el0_fetch(pc);
    for (uint32_t i = 0; i < 4096u; ++i) {
        uint64_t again = translate_el0_fetch(pc);
        if (pa != 0ULL && pa == again) break;
        pa = again;
    }
    if (pa == 0ULL) return 1;

    uint64_t kva = call_phystokv(pa);
    if (kva == 0ULL) return 1;

    uint32_t w = *(volatile uint32_t *)kva;
    const uint32_t repl = a76_instruction(w, application);

    /* === TIER 1: 1-to-1 in-place rewrite of the entire 16 KiB code page === */
    if (repl != w) {
        /* Verify kernel direct map is writable before modifying */
        uint64_t kva_page = kva & ~0x3fffULL;
        uint64_t par_w = 1;
        AT_PAR("s1e1w", par_w, kva_page);
        if ((par_w & 1ULL) == 0ULL) {
            volatile uint32_t *p = (volatile uint32_t *)kva_page;
            uint32_t cnt = 0;
            for (uint32_t i = 0; i < 4096u; ++i) {
                uint32_t iw = p[i];
                const uint32_t ir = a76_instruction(iw, application);
                if (ir != iw) {
                    p[i] = ir;
                    cnt++;
                }
            }
            flush_code_page(kva_page, pc & ~0x3fffULL);
            /* Optional boot trace of first few translated EL0 pages (capped in EL2) */
            register uint64_t r0 __asm__("x0") = 0x77770002ULL;
            register uint64_t r1 __asm__("x1") = pc;
            register uint64_t r2 __asm__("x2") = (uint64_t)w;
            register uint64_t r3 __asm__("x3") = (uint64_t)cnt;
            __asm__ volatile("hvc #0" : "+r"(r0) : "r"(r1), "r"(r2), "r"(r3));
            /* Re-execute PC directly as native ARMv8.2-A! */
            return 0;
        }
        /* Fallback if somehow read-only in direct map: emulate single instruction */
        if (w == 0xd65f0bffu || w == 0xd65f0fffu) {
            ss->pc = ss->x[30];
            return 0;
        }
        if ((w & 0xfffffc1fu) == 0xd63f081fu || (w & 0xfffffc1fu) == 0xd63f0c1fu ||
            (w & 0xfffffc00u) == 0xd73f0800u || (w & 0xfffffc00u) == 0xd73f0c00u) {
            uint32_t rn = (w >> 5) & 31u;
            uint64_t tgt = get_reg(ss, rn);
            ss->x[30] = pc + 4ULL;
            ss->pc = tgt;
            return 0;
        }
        if ((w & 0xfffffc1fu) == 0xd61f081fu || (w & 0xfffffc1fu) == 0xd61f0c1fu ||
            (w & 0xfffffc00u) == 0xd71f0800u || (w & 0xfffffc00u) == 0xd71f0c00u) {
            uint32_t rn = (w >> 5) & 31u;
            ss->pc = get_reg(ss, rn);
            return 0;
        }
        if ((w & 0xffe0fc00u) == 0x9ac03000u) {
            set_reg(ss, w & 31u, 0ULL);
        }
        ss->pc = pc + 4ULL;
        return 0;
    }

    /* === TIER 3: Non-1:1 ARMv8.3/8.4 instructions === */

    /* 1. LDRAA / LDRAB: 1111_1000_0M1S_iiii_iiii_iW10_nnnn_tttt
     *    mask = 0xff200400, match = 0xf8200400. Pointer authentication is not checked
     *    (Cortex-A76 has no FEAT_PAuth); the PAC field is stripped and the load is done. */
    if ((w & 0xff200400u) == 0xf8200400u) {
        uint32_t rt = w & 31u;
        uint32_t rn = (w >> 5) & 31u;
        uint32_t wb = (w >> 11) & 1u;
        uint32_t imm9 = (w >> 12) & 0x1ffu;
        uint32_t sbit = (w >> 22) & 1u;
        int64_t simm = (int64_t)((sbit << 9) | imm9);
        if (sbit) simm |= ~0x3ffLL;
        uint64_t base = get_reg_sp(ss, rn);
        /* Strip PAC signature bits from user pointer (bit 55 == 0 -> 48-bit VA) */
        if ((base & (1ULL << 55)) == 0ULL) base &= 0x0000ffffffffffffULL;
        uint64_t addr = base + (uint64_t)(simm * 8LL);
        uint64_t val = 0;
        int rc = scalar_access(ss, user_byte, addr, 8, 0, &val);
        if (rc != 0) return rc;
        set_reg(ss, rt, val);
        if (wb) set_reg_sp(ss, rn, addr);
        ss->pc = pc + 4ULL;
        return SHIM_HANDLED;
    }

    /* 1b. FEAT_JSCVT: FJCVTZS Wd, Dn (0x1e7e0000 mask 0xfffffc00).
     *    Wd = low 32 bits of the value truncated toward zero (0 for NaN/Inf/|x| >= 2^84);
     *    NZCV = 0Z00 with Z set only when the conversion is exact and fits in int32
     *    (no fraction, no overflow, not -0.0, not NaN/Inf). */
    if ((w & 0xfffffc00u) == 0x1e7e0000u) {
        if (!neon_state_ok(ss)) return SHIM_UNHANDLED;
        uint32_t rd = w & 31u;
        uint32_t rn = (w >> 5) & 31u;
        uint64_t qv[2];
        read_qreg(ss, rn, qv);
        uint64_t bits = qv[0];
        uint32_t sign = (uint32_t)(bits >> 63);
        int32_t exp = (int32_t)((bits >> 52) & 0x7ffu) - 1023;
        uint64_t frac = bits & 0x000fffffffffffffULL;
        uint32_t res = 0u;
        uint32_t zflag = 0u;
        uint32_t fpexc = 0u; /* cumulative FPSR flags, as FPToFixedJS() raises them */
        if (exp == 1024 || exp >= 84) {
            res = 0u; /* NaN/Inf, or every integer bit below 2^32 is zero */
            fpexc = FPSR_IOC;
        } else if (exp < 0) {
            res = 0u;
            zflag = (bits == 0ULL) ? 1u : 0u; /* +0.0 exact; -0.0 and |x| < 1 are not */
            if (exp == -1023 && frac != 0ULL && (*ctx_u32(ss, CTX_NEON_FPCR_OFF) & FPCR_FZ)) {
                fpexc = FPSR_IDC;  /* denormal flushed to zero: exact, but Z stays 0 */
            } else if ((bits << 1) != 0ULL) {
                fpexc = FPSR_IXC;  /* non-zero magnitude below 1 truncates to 0 */
            }
        } else {
            uint64_t mant = (1ULL << 52) | frac;
            /* Only the low 32 bits of the magnitude matter for Wd; a uint64 shift keeps them. */
            uint64_t mag = (exp >= 52) ? (mant << (exp - 52)) : (mant >> (52 - exp));
            int has_frac = (exp < 52) && ((mant & ((1ULL << (52 - exp)) - 1ULL)) != 0ULL);
            res = sign ? (uint32_t)(0u - (uint32_t)mag) : (uint32_t)mag;
            /* In int32 range iff |x| < 2^31, or x == -2^31 exactly. */
            int in_range = (exp < 31) || (exp == 31 && sign && frac == 0ULL);
            zflag = (!has_frac && in_range) ? 1u : 0u;
            fpexc = !in_range ? FPSR_IOC : (has_frac ? FPSR_IXC : 0u);
        }
        /* FP exception traps are not implemented on Cortex-A76 (FPCR trap enables are
         * RAZ/WI), so raising an exception only means setting its cumulative flag. */
        if (fpexc != 0u) *ctx_u32(ss, CTX_NEON_FPSR_OFF) |= fpexc;
        set_reg(ss, rd, (uint64_t)res);
        ss->cpsr = (ss->cpsr & ~0xf0000000u) | (zflag ? 0x40000000u : 0u);
        ss->pc = pc + 4ULL;
        return SHIM_HANDLED;
    }

    /* 1c. FEAT_FRINTTS: FRINT32Z / FRINT64Z, scalar single and double (JavaScriptCore's JIT). */
    if ((w & 0xffbefc00u) == 0x1e284000u) {
        if (!neon_state_ok(ss)) return SHIM_UNHANDLED;
        int dbl = (int)((w >> 22) & 1u), n = (w & 0x10000u) ? 64 : 32;
        uint64_t qv[2];
        uint32_t fl = 0u;
        read_qreg(ss, (w >> 5) & 31u, qv);
        qv[0] = pectin_frint_z(dbl ? qv[0] : (qv[0] & 0xffffffffULL), dbl, n,
                              (*ctx_u32(ss, CTX_NEON_FPCR_OFF) & FPCR_FZ) != 0u, &fl);
        qv[1] = 0ULL;
        write_qreg(ss, w & 31u, qv);
        if (fl != 0u) *ctx_u32(ss, CTX_NEON_FPSR_OFF) |= fl;
        ss->pc = pc + 4ULL;
        return SHIM_HANDLED;
    }

    /* 1d. FEAT_FlagM / FEAT_FlagM2: CFINV RMIF SETF8 SETF16 AXFLAG XAFLAG (Rosetta 2). */
    if (flagm_emulate(ss, w)) return SHIM_HANDLED;

    /* 1e. Apple's AFPCR_EL0 (S3_6_C15_C2_5), which translated x86_64 code reads and writes to
     * follow MXCSR. The A76 has no such register, so the EL0 access is an undefined instruction
     * (perl under arch -x86_64 died with SIGILL on the read). Read 0 and ignore writes, as EL2
     * already does for the kernel's own accesses (HCR_EL2.TIDCP). */
    if ((w & 0xffffffe0u) == 0xd53ef2a0u || (w & 0xffffffe0u) == 0xd51ef2a0u) {
        if (w & (1u << 21)) set_reg(ss, w & 31u, 0ULL);
        ss->pc = pc + 4ULL;
        return SHIM_HANDLED;
    }

    // Unscaled RCpc load/store. opc=0 stores, 1 zero extends and
    // 2/3 sign extend into X/W respectively. Invalid widths stay with XNU.
    if ((w & 0x3f200c00u) == 0x19000000u) {
        unsigned operation = (w >> 22) & 3;
        unsigned width = 1u << (w >> 30);
        if ((operation == 3 && width >= 4) || (operation == 2 && width == 8))
            return SHIM_UNHANDLED;
        int offset = (int)(((w >> 12) & 511) ^ 256) - 256;
        uint64_t effective = get_reg_sp(ss, (w >> 5) & 31) + offset;
        unsigned reg = w & 31;
        uint64_t value = operation ? 0 : get_reg(ss, reg);
        if (!operation) __asm__ volatile("dmb ish" ::: "memory");
        int status = scalar_access(ss, user_byte, effective, width, !operation, &value);
        if (status) return status;
        __asm__ volatile("dmb ish" ::: "memory");
        if (operation) set_reg(ss, reg, extend_load(value, width, operation));
        ss->pc += 4;
        return SHIM_HANDLED;
    }

    const enum lane_op op = vector_op(w);
    if (op != Unsupported) {
        if (!neon_state_ok(ss)) return SHIM_UNHANDLED;
        // Snapshot all operands before writing either half of an aliased Q register.
        uint64_t n[2], m[2], a[2] = {0}, result[2];
        read_qreg(ss, (w >> 5) & 31, n);
        read_qreg(ss, (w >> 16) & 31, m);
        if (op == XorThree || op == BitClearXor) read_qreg(ss, (w >> 10) & 31, a);
        for (unsigned i = 0; i != 2; ++i)
            result[i] = lane_result(op, n[i], m[i], a[i], (w >> 10) & 63);
        write_qreg(ss, w & 31, result);
        ss->pc += 4;
        return SHIM_HANDLED;
    }

    /* SMP race guard: another core may have just finished Tier-1 page rewriting
     * between this core's instruction fetch (which trapped on PAC/BTI/ECV) and
     * our load of *kva here. If *kva is now a rewritten ARMv8.2 instruction,
     * invalidate I-cache and cleanly retry ss->pc instead of raising SIGILL! */
    if (w == 0xd503201fu || w == 0xd65f03c0u || w == 0xd5033fdfu ||
        (w & 0xfffffc1fu) == 0xd63f0000u || (w & 0xfffffc1fu) == 0xd61f0000u ||
        (w & 0xffffffe0u) == 0xaa1f03e0u || (w & 0xffffffe0u) == 0xd53be040u ||
        (w & 0xffffffe0u) == 0xd53be020u) {
        __asm__ volatile("ic ialluis\ndsb ish\nisb" ::: "memory");
        return 0;
    }

    /* Report unhandled opcodes to the EL2 sampler before normal SIGILL */
    {
        register uint64_t r0 __asm__("x0") = 0x77770001ULL;
        register uint64_t r1 __asm__("x1") = pc;
        register uint64_t r2 __asm__("x2") = (uint64_t)w;
        register uint64_t r3 __asm__("x3") = pa;
        __asm__ volatile("hvc #0" : "+r"(r0) : "r"(r1), "r"(r2), "r"(r3));
    }
    return 1;
}
