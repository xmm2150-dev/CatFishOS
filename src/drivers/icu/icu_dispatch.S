/*
 * icu_dispatch.S - stock-style ICU IRQ dispatcher for open_os.
 *
 * Adapted from open_psi/src/icu_probe_asm.S (itself a faithful copy of
 * the boot-stage dispatcher at psi_ram.bin+0xE05C): save regs/SPSR,
 * switch to SVC keeping the interrupted I/F/T bits, read active source
 * (+0x484) and its priority (+0x488), raise the threshold (+0x470) to
 * min(prio+1,15) around the handler call, restore the threshold,
 * re-mask IRQ in the interrupted mode, restore CPSR/SPSR, return.
 *
 * Difference vs stock: handler comes from our icu_table[src] (8-byte
 * entries {handler, registered, prio, reserved}) instead of a direct
 * call.  The stock EOI store (write 1 to *0xF2800014) is deliberately
 * NOT emitted: on this product that store was suspected of aborting
 * (open_psi icu_probe note) and the target block is unidentified -
 * threshold restore + source ack in the handler is our EOI for now.
 * TODO(hw): probe 0xF2800014 read/write on hardware before re-adding.
 */

    .section .text.irq, "ax"
    .global icu_dispatcher
    .align 3
icu_dispatcher:
    sub     lr, lr, #4
    stmfd   sp!, {lr}
    mrs     lr, SPSR
    push    {r0, r1, r2, r3, r4, lr}
    mrs     r0, CPSR
    mov     r2, r0
    and     r0, r0, #0xE0
    orr     r0, r0, #0x13           /* SVC32, keep interrupted I/F/T */
    msr     CPSR_c, r0
    stmfd   sp!, {r2}               /* saved CPSR */
    ldr     r3, =0xE0000484
    ldr     r4, [r3]
    and     r4, r4, #0xFF           /* r4 = active source number */
    ldr     r3, =0xE0000488
    ldr     r0, [r3]                /* r0 = active priority */
    tst     r0, r0
    beq     .Licu_out               /* prio 0: spurious, skip handler */
    ldr     r3, =0xE0000470
    ldr     r2, [r3]                /* r2 = old threshold */
    stmfd   sp!, {r2}
    cmp     r0, #15
    addne   r0, r0, #1
    str     r0, [r3]                /* threshold = min(prio+1, 15) */
    ldr     r3, =icu_table
    mov     r5, r4, lsl #3          /* entry = table + src*8 */
    add     r6, r3, r5              /* r6 = &table[src] */
    ldrb    r1, [r6, #4]            /* registered flag */
    cmp     r1, #0
    beq     .Licu_skip_call
    ldr     r0, [r6]                /* handler */
    push    {r0, r1, r2, r3, r4, r5, r6, r7, r8, r9, sl, fp, ip, lr}
    mov     r0, r4                  /* arg: source number */
    blx     r0
    pop     {r0, r1, r2, r3, r4, r5, r6, r7, r8, r9, sl, fp, ip, lr}
.Licu_skip_call:
    ldmfd   sp!, {r2}
    ldr     r3, =0xE0000470
    str     r2, [r3]                /* restore threshold */
.Licu_out:
    ldmfd   sp!, {r2}               /* saved CPSR */
    orr     r2, r2, #0x80
    msr     CPSR_c, r2              /* mask IRQ in interrupted mode */
    pop     {r0, r1, r2, r3, r4, lr}
    msr     SPSR_fc, lr
    ldm     sp!, {pc}^
