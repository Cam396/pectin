#pragma once

// AArch64 call boundaries require a 16-byte aligned SP.
#define FRAME_PC     (31 * 8)
#define FRAME_PSTATE (FRAME_PC + 8)
#define FRAME_SIZE   ((FRAME_PSTATE + 8 + 15) & ~15)

#ifndef __ASSEMBLER__
#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint64_t x[31];
    uint64_t elr;
    uint64_t spsr;
} TrapFrame;

_Static_assert(offsetof(TrapFrame, elr) == FRAME_PC, "saved PC");
_Static_assert(offsetof(TrapFrame, spsr) == FRAME_PSTATE, "saved processor state");
_Static_assert((sizeof(TrapFrame) + 15) / 16 * 16 == FRAME_SIZE, "stack allocation");
#endif
