// QEMU virt test for the production entry, using a local return context.
// Enter each slot with known values and verify the C handler's edits.
.global el2_main, el2_secondary_main
.global el2_handle_sync, el2_handle_irq, el2_handle_unhandled
.global test_entry
.bss
.balign 16
marker: .skip 16
.text
test_entry:
    adr x0, marker
    str x0, [x0]
    b _start
el2_main:
    adr x0, marker
    ldr x1, [x0]
    cbnz x1, fail
    str x0, [x0]
    mov x0, #3
    b el2_secondary_trampoline
el2_secondary_main:
    cmp x0, #3
    b.ne fail
    adr x0, marker
    ldr x1, [x0]
    cmp x0, x1
    b.ne fail
    adr x0, __stack_top
    sub x0, x0, #(3 * 16384)
    cmp sp, x0
    b.ne fail
    mrs x0, vbar_el2
    adr x1, el2_vectors
    cmp x0, x1
    b.ne fail

.macro exercise index
    adr x0, 1f
    msr elr_el2, x0
    mov x0, #0x3c9
    msr spsr_el2, x0
    .irp n,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30
        mov x\n, #(\n + 100)
    .endr
    b el2_vectors + (128 * \index)
1:  b fail
    .irp n,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30
        cmp x\n, #(\n + \index)
        b.ne fail
    .endr
.endm
    exercise 8
    exercise 9
    adr x0, marker
    mov x1, #42
    str x1, [x0]
    b el2_vectors + 128 * 15
el2_handle_unhandled:
    adr x0, marker
    ldr x1, [x0]
    cmp x1, #42
    b.ne fail
    adr x0, ok
    b print
fail:
    adr x0, bad
print:
    mov x1, #0x9000000
1:  ldrb w2, [x0], #1
    cbz w2, 2f
    str w2, [x1]
    b 1b
2:  wfe
    b 2b
ok: .asciz "PASS CPU entry and frame\n"
bad: .asciz "FAIL CPU entry and frame\n"
