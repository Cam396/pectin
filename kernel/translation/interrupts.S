// Interrupt ABI for the 26B131 kernel. The linker resolves the continuations
// against the platform addresses supplied by the release build.
.section .irq_routes, "ax"
.global platform_fiq, platform_ack, platform_finish, platform_irq

platform_fiq:
    bl  pectin_gicv2_pe_fiq_init
    cbnz w0, 1f
    mrs x8, mpidr_el1
    b   fiq_resume
1:  b   fiq_done

// The FIQ path carries the interrupt token in x20 across the two calls.
platform_ack:
    str x30, [sp, #-16]!
    bl  pectin_gic_read_iar0
    mov x20, x0
    b   2f
platform_finish:
    str x30, [sp, #-16]!
    mov x0, x20
    bl  pectin_gic_write_eoir0
2:  ldr x30, [sp], #16
    ret

platform_irq:
    bl  pectin_gicv2_sleh_irq_hook
    cbnz x0, 3f
    b   irq_done
3:  b   irq_dispatch

// Ten fixed slots in sleh_synchronous. x19 is the faulting context.
// On a synthesized data abort, XNU consumes the updated ESR and FAR.
.section .dispatch, "ax"
    mov x0, x19
    mov w1, w20
    bl  pectin_arm64e_el1_shim
    cbz w0, resume_user
    cmp w0, #2
    b.ne dispatch_fault
    ldr w20, [x19, #0x120]
    ldr x21, [x19, #0x118]
    b dispatch_fault
    nop
