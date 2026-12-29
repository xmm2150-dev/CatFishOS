/*
 * icu_dispatch.S - ICU IRQ dispatcher for CatFishOS, CODE semantics.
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

    .section .itcm.irq, "ax"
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
    ldr     r3, =icu_table
    mov     r1, r4, lsl #3          /* entry offset = src*8 */
    add     r2, r3, r1              /* r2 = &table[src] */
    ldrb    r0, [r2, #5]            /* prio byte from RAM table (CODE) */
    cmp     r0, #0
    beq     .Licu_prio0             /* prio 0: disable prio, EOI, return */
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
    push    {r0, r1, r2, r3, r4, r5, r6, r7, r8, r9, sl, fp, ip, lr}
    mov     r3, sp
    bic     sp, sp, #7              /* ensure 8-byte AAPCS SP_svc alignment for C ISR */
    push    {r2, r3}                /* preserve unaligned SP in r3; keep sp 8B-aligned */
    mov     r0, r4                  /* arg: source number */
    blx     r1
    pop     {r2, r3}
    mov     sp, r3
    pop     {r0, r1, r2, r3, r4, r5, r6, r7, r8, r9, sl, fp, ip, lr}
.Licu_skip_call:
    ldmfd   sp!, {r2}
    ldr     r3, =0xE0000470
    str     r2, [r3]                /* restore threshold */
    b       .Licu_eoi
.Licu_prio0:
    /* Spurious or prio==0 path: disable source by writing 0 to its
     * priority register (0xE0000050 + src*4, CODE sub_40187FF8) - never
     * write 0xE0000000..+0x14 (software IRQ trigger). HW prio regs cover
     * sources 1..112 (ICU_MAX_SRC = 0x70). */
    cmp     r4, #112
    bhi     .Licu_eoi
    ldr     r3, =0xE0000050
    mov     r0, #0
    str     r0, [r3, r4, lsl #2]
.Licu_eoi:
    ldr     r2, =0xE0000480
    mov     r3, #1
    str     r3, [r2]                /* EOI: *0xE0000480 = 1 (CODE tail) */
.Licu_out:
    ldmfd   sp!, {r2}               /* saved CPSR (SVC stack) */
    ldr     r0, =sched_need_resched
    ldr     r1, [r0]
    cmp     r1, #0
    bne     .Licu_preempt
    msr     CPSR_c, #0xD2           /* IRQ mode, I+F masked: SP = IRQ stack */
    pop     {r0, r1, r2, r3, r4, lr}
    msr     SPSR_fsxc, lr
    ldm     sp!, {pc}^
.Licu_preempt:
    sub     sp, sp, #4              /* reserve slot [17] for interrupted pc */
    stmfd   sp!, {r5-r12, lr}       /* save interrupted r5..r12, lr_svc ([8..16]) */
    sub     sp, sp, #32             /* reserve slots [0..7]: cpsr, sp_usr, lr_usr, r0..r4 */
    msr     CPSR_c, #0xD2           /* IRQ mode, I+F masked: pop entry frame */
    pop     {r5, r6, r7, r8, r9, r10} /* r5..r9 = r0..r4, r10 = SPSR_irq */
    pop     {r11}                   /* r11 = interrupted pc */
    msr     CPSR_c, #0xD3           /* SVC32 mode, I+F masked: SP = frame base */
    str     r10, [sp, #0]           /* slot [0] = CPSR */
    tst     r10, #0x0F              /* USR32 interrupted? save banked SP_usr/LR_usr */
    bne     1f
    add     r12, sp, #4
    stmia   r12, {sp, lr}^          /* slots [1..2] = sp_usr, lr_usr */
1:
    add     r12, sp, #12
    stmia   r12, {r5-r9}            /* slots [3..7] = r0..r4 */
    str     r11, [sp, #68]          /* slot [17] = pc */
    mov     r0, sp                  /* arg0 = interrupted saved_sp */
    bic     sp, sp, #7              /* ensure 8-byte AAPCS stack alignment */
    ldr     r1, =sched_preempt_from_irq
    blx     r1                      /* returns next_sp in r0 */
    mov     sp, r0
    ldr     r0, [sp], #4            /* slot [0] = next CPSR */
    msr     SPSR_fsxc, r0
    tst     r0, #0x0F
    bne     2f
    ldmia   sp, {sp, lr}^           /* restore banked SP_usr, LR_usr */
    nop                             /* ARMv6 LDM(2) hazard before banked sp */
2:
    add     sp, sp, #8
    ldmfd   sp!, {r0-r12, lr}       /* slots [3..16] = next r0..r12, lr_svc */
    ldmfd   sp!, {pc}^              /* slot [17] -> pc, SPSR_svc -> CPSR */
    .ltorg
