#include "frame.h"

static void check(TrapFrame *frame, unsigned slot) {
    if (frame->spsr != 0x3c9 || (uintptr_t)frame % 16) return;
    for (unsigned i = 0; i < 31; ++i) {
        if (frame->x[i] != i + 100) return;
        frame->x[i] = i + slot;
    }
    frame->elr += 4;
}

void el2_handle_sync(TrapFrame *frame) { check(frame, 8); }
void el2_handle_irq(TrapFrame *frame) { check(frame, 9); }
