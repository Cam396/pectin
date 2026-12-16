#pragma once
#include <stdint.h>

// Fixed-width instruction compatibility for the Cortex-A76.
// The opcode policy is adapted from the credited 26B131 port. Neither
// execution context implements pointer authentication on this CPU.
enum instruction_space { application, kernel_image };

// A rule describes the encoding bits to compare and the operands that
// survive unchanged. Keep the two execution spaces separate at dispatch.
struct encoding {
    uint32_t mask, match, output, operands;
};

#define A76_GROUP(group) \
    for (unsigned i = 0; i < sizeof(group) / sizeof(group[0]); ++i) { \
        const struct encoding rule = group[i]; \
        if ((w & rule.mask) == rule.match) return rule.output | (w & rule.operands); \
    }

static inline uint32_t a76_instruction(uint32_t w, enum instruction_space space) {
    // All four call patterns preserve Rn. The link bit distinguishes call
    // from jump. The key selector is immaterial to the legacy CPU policy.
    static const struct encoding branch[] = {
        {0xfffffbff, 0xd65f0bff, 0xd65f03c0, 0},
        {0xffdff81f, 0xd61f081f, 0xd61f0000, 0x2003e0},
        {0xffdff800, 0xd71f0800, 0xd61f0000, 0x2003e0},
    };
    static const struct encoding system[] = {
        {0xffffffff, 0xd50330ff, 0xd5033fdf, 0},
        // DIT and TCO immediate only. SSBS immediate and DAIF stay native.
        {0xfffff0ff, 0xd503405f, 0xd503201f, 0},
        {0xfffff0ff, 0xd503409f, 0xd503201f, 0},
        // Register forms of DIT, SSBS and TCO.
        {0xffffffe0, 0xd51b42a0, 0xd503201f, 0},
        {0xffffffc0, 0xd51b42c0, 0xd503201f, 0},
        {0xffffffe0, 0xd53b42a0, 0xaa1f03e0, 31},
        {0xffffffc0, 0xd53b42c0, 0xaa1f03e0, 31},
    };

    switch (w >> 24) {
    case 0xd5:
        A76_GROUP(system)
        if (space == application) {
            unsigned reg = w & ~31u;
            if (reg == 0xd53be0c0 || reg == 0xd53be0a0) return w & ~0x80u;
        } else if (w >> 12 == 0xd5088) {
            unsigned scope = (w >> 8) & 15u;
            if (scope != 3 && scope != 7) return 0xd508831f;
        }
        break;
    case 0xd6:
        if (space == kernel_image && (w & ~0x400u) == 0xd69f0bff) return 0xd69f03e0;
        // fall through
    case 0xd7:
        A76_GROUP(branch)
        break;
    case 0xda:
        if ((w & 0xffffc000) == 0xdac10000 || (w & 0xfffff800) == 0xdac14000)
            return 0xd503201f;
        break;
    case 0x9a:
        if ((w & 0xffe0fc00) == 0x9ac03000) return 0xaa1f03e0 | (w & 31u);
        break;
    }
    return w;
}
#undef A76_GROUP
