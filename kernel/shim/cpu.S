#include "frame.h"

// Firmware supplies an affinity, PSCI supplies a logical CPU in x0.
// Both enter the same stack and vector setup. Only the initial primary
// may clear the shared zero-initialized storage.
.section .cpu_entry, "ax"
.global _start, el2_secondary_trampoline, enter_el1_kernel
_start:
    mrs     x0, mpidr_el1
    uxtb    w0, w0
    mov     x4, x0
    b       .Lattach
el2_secondary_trampoline:
    mov     x4, #1
.Lattach:
    adr     x1, __stack_top
    sub     x1, x1, x0, lsl #14
    mov     sp, x1
    adr     x1, el2_vectors
    msr     vbar_el2, x1
    isb
    cbnz    x4, .Lsecondary
    adr     x1, __zero_limit
    adr     x2, __zero_base
    cmp     x1, x2
    b.eq    .Lprimary
.Lclear:
    stp     xzr, xzr, [x1, #-16]!
    cmp     x1, x2
    b.hi    .Lclear
.Lprimary:
    mov     x0, x5
    bl      el2_main
    b       .Lpark
.Lsecondary:
    bl      el2_secondary_main
.Lpark:
    wfe
    b       .Lpark

// Hand the caller's context to EL1h with the four DAIF masks set.
enter_el1_kernel:
    msr     elr_el2, x0
    mov     x0, x1
    mov     x1, #(0xf << 6 | 5)
    msr     spsr_el2, x1
    mov     x1, #0
    mov     x2, #0
    mov     x3, #0
    isb
    eret

// One enumeration defines both directions of the general-register transfer.
.macro pairs op
    .irp first,0,2,4,6,8,10,12,14,16,18,20,22,24,26,28
        transfer \op, \first, %(\first + 1)
    .endr
.endm
.altmacro
.macro transfer op, low, high
    \op x\low, x\high, [sp, #(\low * 8)]
.endm

// Save the caller inside the vector slot and share the return path.
// The assembler rejects an entry that crosses its 128-byte boundary.
.macro dispatch callback
    sub     sp, sp, #FRAME_SIZE
    pairs   stp
    str     x30, [sp, #(30 * 8)]
    mrs     x1, elr_el2
    mrs     x2, spsr_el2
    stp     x1, x2, [sp, #FRAME_PC]
    mov     x0, sp
    bl      \callback
.endm

.section .cpu_vectors, "ax"
.global el2_vectors
el2_vectors:
.macro slot number, handler=none
    .org    (\number * 128)
    .ifc \handler,none
        b   .Lfatal
    .else
        dispatch \handler
        b   .Lresume
    .endif
.endm
.irp index,0,1,2,3,4,5,6,7
    slot \index
.endr
slot 8, el2_handle_sync
slot 9, el2_handle_irq
.irp index,10,11,12,13,14,15
    slot \index
.endr
.org 2048

.text
.Lfatal:
    dispatch el2_handle_unhandled
    b       .Lpark
.Lresume:
    ldp     x1, x2, [sp, #FRAME_PC]
    msr     elr_el2, x1
    msr     spsr_el2, x2
    ldr     x30, [sp, #(30 * 8)]
    pairs   ldp
    add     sp, sp, #FRAME_SIZE
    eret
