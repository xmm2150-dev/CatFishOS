/*
 * icu_dispatch.S - ICU IRQ dispatcher for open_os, CODE semantics.
 *
 * Entry/exit skeleton adapted from the boot-stage dispatcher
 * (psi_ram.bin+0xE05C, identical in EBL/tag_0c), but the exit path
 * and priority/EOI handling follow the CODE application dispatcher
 * (part_3 VA 0x405BDC30, literal cluster 0xE0000484/0x6006BC74/
 * 0xE0000470/0xE0000480):
 *   - active source from +0x484; source 0 is the spurious case;
 *   - priority is the RAM table byte at entry+5 (CODE never reads
 *     the HW +0x488 register; PSI/EBL do - boot stages never
 *     exercise delivery, their exit path also pops the IRQ-mode
 *     entry frame after switching back to the interrupted mode,
 *     which reads the wrong stack with our per-mode stacks);
 *   - threshold (+0x470) = prio byte, saved/restored around call;
 *   - EOI is `*0xE0000480 = 1` on every exit (CODE tail), not the
 *     boot-stage `*0xF2800014 = 1` (kept omitted: unidentified
 *     block, suspected abort in the agent probe).
 * Our exit fix vs both: pop the saved CPSR on the SVC stack, then
 * switch to IRQ mode (CPSR_c = 0xD2, I+F masked) so the entry frame
 * pops come from the IRQ stack they were pushed on, and return via
 * `ldm {pc}^` which restores CPSR/PC from SPSR atomically.
 * Priority byte 0 with a nonzero source is treated as spurious:
 * the source is masked off in hardware before returning, so a
 * level line still asserted by the peripheral cannot re-enter
 * this dispatcher forever (stage-5 unmask hang diagnostic).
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
    cmp     r4, #0
    beq     .Licu_eoi               /* source 0: spurious, EOI only */
    cmp     r4, #127
    bhi     .Licu_prio0             /* out of table range: mask off only */
    ldr     r3, =icu_dbg_hits
    add     r3, r3, r4, lsl #2
    ldr     r0, [r3]
    add     r0, r0, #1
    str     r0, [r3]                /* icu_dbg_hits[src]++ (diagnostic) */
#if ICU_STAGE >= 6
    /* Full path below.  Only r0-r4 are used before the handler
     * push/pop block (like the stock dispatcher): r5-r11 are
     * callee-saved thread registers and must survive entry/exit.
     * r1 = src*8 offset, r2 = &table[src]. */
    ldr     r3, =icu_table
    mov     r1, r4, lsl #3          /* entry offset = src*8 */
    add     r2, r3, r1              /* r2 = &table[src] */
    ldrb    r0, [r2, #5]            /* prio byte from RAM table (CODE) */
    cmp     r0, #0
    beq     .Licu_prio0             /* prio 0: mask off, EOI, return */
    ldr     r3, =0xE0000470
    ldr     r1, [r3]                /* r1 = old threshold */
    stmfd   sp!, {r1}
    str     r0, [r3]                /* threshold = prio */
    ldrb    r1, [r2, #4]            /* registered flag */
    cmp     r1, #0
    beq     .Licu_skip_call
    ldr     r1, [r2]                /* handler */
    cmp     r1, #0
    beq     .Licu_skip_call
#if ICU_STAGE >= 7
    push    {r0, r1, r2, r3, r4, r5, r6, r7, r8, r9, sl, fp, ip, lr}
    mov     r0, r4                  /* arg: source number */
    blx     r1
    pop     {r0, r1, r2, r3, r4, r5, r6, r7, r8, r9, sl, fp, ip, lr}
#endif
.Licu_skip_call:
    ldmfd   sp!, {r2}
    ldr     r3, =0xE0000470
    str     r2, [r3]                /* restore threshold */
    /* Always mask the source off after the call here: the handler
     * does not mask itself (stage>=8 acks + advances the compare
     * deadline instead), and if that ack does not clear the level
     * the source would re-fire instantly on return and starve the
     * thread.  Main loop re-enables on tick (thread context). */
    b       .Licu_prio0
#else
    /* Minimal diagnostic path (stage < 6): no threshold write,
       no handler call - mask off + EOI + return only.  Stage 6
       adds the threshold segment; stage >= 7 adds the handler
       call.  Entry/exit are proven by the stage-5 minimal path. */
    b       .Licu_prio0
#endif
.Licu_prio0:
    /* Mask this source off in hardware so a still-asserted level
     * line cannot re-enter forever after the CPSR restore. */
    mov     r3, r4, lsr #5
    mov     r3, r3, lsl #2          /* word offset = (src >> 5) * 4 */
    ldr     r0, =0xE0000000
    add     r3, r3, r0              /* r3 = mask word address */
    mov     r2, r4
    and     r2, r2, #31             /* r2 = src & 31 */
    mov     r1, #1
    mov     r1, r1, lsl r2          /* r1 = 1 << (src & 31) */
    ldr     r0, [r3]
    bic     r0, r0, r1
    str     r0, [r3]                /* mask word &= ~(1 << (src & 31)) */
.Licu_eoi:
    ldr     r2, =0xE0000480
    mov     r3, #1
    str     r3, [r2]                /* EOI: *0xE0000480 = 1 (CODE tail) */
.Licu_out:
    ldmfd   sp!, {r2}               /* saved CPSR (SVC stack) */
    msr     CPSR_c, #0xD2           /* IRQ mode, I+F masked: SP = IRQ stack */
    pop     {r0, r1, r2, r3, r4, lr}
    msr     SPSR_fc, lr
    ldm     sp!, {pc}^
