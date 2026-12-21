#pragma once
#include <stdint.h>

// FEAT_FlagM (ARMv8.4) and FEAT_FlagM2 (ARMv8.5) for EL0 on the Cortex-A76 (ARMv8.2-A).
// Rosetta 2's translated code uses CFINV, RMIF, SETF8 and SETF16 for x86 carry, shift and
// 8/16-bit flags, and AXFLAG and XAFLAG for ucomisd and comiss. The A76 has neither extension,
// so each one arrives in the EL1 shim as an undefined instruction. They have no
// single-instruction ARMv8.2 replacement and trap on every execution.
//
//   CFINV                   0xd500401f
//   RMIF Xn, #imm6, #mask   (w & 0xffe07c10) == 0xba000400
//   SETF8 Wn                (w & 0xfffffc1f) == 0x3a00080d
//   SETF16 Wn               (w & 0xfffffc1f) == 0x3a00480d
//   AXFLAG                  0xd500405f
//   XAFLAG                  0xd500403f
//
// Only NZCV (cpsr[31:28]) and the PC change. Register 31 reads as XZR/WZR, not SP.
// Include after arm_saved_state64_t is defined. Returns 1 if emulated, 0 if w is none of these
// (the state is then untouched).
//
// From Project Malum (Cam396/ProjectMalum 6dcaea52, malum-xlate/flagm_emulate.h). There it was
// checked against the Arm ARM pseudocode for all 16 NZCV inputs, every SETF8/SETF16 value and
// every RMIF imm6 and mask, and against an M1 running the real instructions (2,711,936 cases,
// 0 mismatches).

static inline uint64_t flagm_get_reg(const arm_saved_state64_t *ss, uint32_t r) {
    return r == 31u ? 0ULL : ss->x[r];
}

static inline int flagm_emulate(arm_saved_state64_t *ss, uint32_t w) {
    uint32_t new_nzcv;

    if (w == 0xd500401fu) {
        /* CFINV: C = NOT C; N, Z, V unchanged. */
        ss->cpsr ^= (1u << 29);
        ss->pc += 4ULL;
        return 1;
    }

    if (w == 0xd500405fu) {
        /* AXFLAG, Arm FP flags to the external (x86) form:
         *   Z' = Z OR V, C' = C AND NOT V, N' = 0, V' = 0. */
        const uint32_t old_z = (ss->cpsr >> 30) & 1u;
        const uint32_t old_c = (ss->cpsr >> 29) & 1u;
        const uint32_t old_v = (ss->cpsr >> 28) & 1u;
        const uint32_t z = (old_z | old_v) & 1u;
        const uint32_t c = (old_c & ~old_v) & 1u;
        new_nzcv = (z << 2) | (c << 1);
        ss->cpsr = (ss->cpsr & ~0xf0000000u) | (new_nzcv << 28);
        ss->pc += 4ULL;
        return 1;
    }

    if (w == 0xd500403fu) {
        /* XAFLAG, external (x86) FP flags to the Arm form, from the old Z and C:
         *   N' = NOT C AND NOT Z, Z' = Z AND C, C' = C OR Z, V' = NOT C AND Z. */
        const uint32_t old_z = (ss->cpsr >> 30) & 1u;
        const uint32_t old_c = (ss->cpsr >> 29) & 1u;
        const uint32_t n = (~old_c & ~old_z) & 1u;
        const uint32_t z = (old_z & old_c) & 1u;
        const uint32_t c = (old_c | old_z) & 1u;
        const uint32_t v = (~old_c & old_z) & 1u;
        new_nzcv = (n << 3) | (z << 2) | (c << 1) | v;
        ss->cpsr = (ss->cpsr & ~0xf0000000u) | (new_nzcv << 28);
        ss->pc += 4ULL;
        return 1;
    }

    if ((w & 0xffe07c10u) == 0xba000400u) {
        /* RMIF Xn, #imm6, #mask: tmp = ROR(Xn, imm6)<3:0>; NZCV<k> = tmp<k> where mask<k> is set
         * (3 = N, 2 = Z, 1 = C, 0 = V). sf == 0 and o2 == 1 are UNDEFINED and do not match. */
        const uint32_t imm6 = (w >> 15) & 0x3fu;
        const uint32_t rn = (w >> 5) & 0x1fu;
        const uint32_t mask = w & 0xfu;
        const uint64_t xn = flagm_get_reg(ss, rn);
        const uint64_t rot = imm6 ? ((xn >> imm6) | (xn << (64u - imm6))) : xn;
        const uint32_t tmp = (uint32_t)rot & 0xfu;
        const uint32_t old_nzcv = (ss->cpsr >> 28) & 0xfu;
        new_nzcv = (old_nzcv & ~mask) | (tmp & mask);
        ss->cpsr = (ss->cpsr & ~0xf0000000u) | (new_nzcv << 28);
        ss->pc += 4ULL;
        return 1;
    }

    if ((w & 0xfffffc1fu) == 0x3a00080du) {
        /* SETF8 Wn: N = Wn<7>, Z = (Wn<7:0> == 0), C unchanged, V = Wn<8> EOR Wn<7>. */
        const uint32_t rn = (w >> 5) & 0x1fu;
        const uint32_t wn = (uint32_t)flagm_get_reg(ss, rn);
        const uint32_t n = (wn >> 7) & 1u;
        const uint32_t z = ((wn & 0xffu) == 0u) ? 1u : 0u;
        const uint32_t c = (ss->cpsr >> 29) & 1u;
        const uint32_t v = ((wn >> 8) ^ n) & 1u;
        new_nzcv = (n << 3) | (z << 2) | (c << 1) | v;
        ss->cpsr = (ss->cpsr & ~0xf0000000u) | (new_nzcv << 28);
        ss->pc += 4ULL;
        return 1;
    }

    if ((w & 0xfffffc1fu) == 0x3a00480du) {
        /* SETF16 Wn: N = Wn<15>, Z = (Wn<15:0> == 0), C unchanged, V = Wn<16> EOR Wn<15>. */
        const uint32_t rn = (w >> 5) & 0x1fu;
        const uint32_t wn = (uint32_t)flagm_get_reg(ss, rn);
        const uint32_t n = (wn >> 15) & 1u;
        const uint32_t z = ((wn & 0xffffu) == 0u) ? 1u : 0u;
        const uint32_t c = (ss->cpsr >> 29) & 1u;
        const uint32_t v = ((wn >> 16) ^ n) & 1u;
        new_nzcv = (n << 3) | (z << 2) | (c << 1) | v;
        ss->cpsr = (ss->cpsr & ~0xf0000000u) | (new_nzcv << 28);
        ss->pc += 4ULL;
        return 1;
    }

    return 0;
}
