#pragma once
#include <stdint.h>

// Integer-only emulation. The exception handler has no live SIMD state.
enum lane_op { Unsupported, XorThree, BitClearXor, RotateXor, XorRotate };

static inline enum lane_op vector_op(uint32_t word) {
    switch (word >> 21) {
    case 0xce000000u >> 21: return word & 0x8000 ? Unsupported : XorThree;
    case 0xce200000u >> 21: return word & 0x8000 ? Unsupported : BitClearXor;
    case 0xce600000u >> 21: return (word & 0xfc00) == 0x8c00 ? RotateXor : Unsupported;
    case 0xce800000u >> 21: return XorRotate;
    default: return Unsupported;
    }
}

static inline uint64_t lane_result(enum lane_op op, uint64_t n, uint64_t m,
                                   uint64_t a, unsigned rotate) {
    switch (op) {
    case XorThree: return n ^ a ^ m;
    case BitClearXor: return (m & ~a) ^ n;
    case RotateXor: return ((m >> 63) | (m << 1)) ^ n;
    case XorRotate: {
        const uint64_t pair = n ^ m;
        return (pair >> rotate) | (pair << ((0u - rotate) & 63));
    }
    default: __builtin_unreachable();
    }
}
