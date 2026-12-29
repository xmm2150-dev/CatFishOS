/*
 * ctx_switch.S - Cooperative SVC32 context switch for CatFishOS (ARM1176JZF-S).
 *
 * Saved register frame (18 words = 72 bytes, 8-byte aligned on SVC stack),
 * identical to the IRQ preemption frame built in icu_dispatch.S:
 *   (see full 18-word layout below)
 */

    .section .text.ctx_switch, "ax"
    .global ctx_switch
    .align 3
/*
 * Unified 18-word (72-byte) frame shared with .Licu_preempt & exc_swi:
 *   [0]      saved CPSR (0x10 = USR32, 0x13 = SVC32)
 *   [1]      SP_usr     (restored via {sp, lr}^ when (cpsr & 0x0F) == 0)
 *   [2]      LR_usr
 *   [3..15]  r0..r12
 *   [16]     LR_svc
 *   [17]     PC
 *
 * void ctx_switch(uint32_t **old_sp, uint32_t *new_sp, uint32_t saved_cpsr);
 */
ctx_switch:
    sub     sp, sp, #4              /* slot [17] = caller return pc */
    str     lr, [sp, #0]
    stmfd   sp!, {r0-r12, lr}       /* slots [3..16] = r0..r12, lr_svc */
    sub     sp, sp, #8              /* slots [1..2] = sp_usr, lr_usr (unused in SVC) */
    str     r2, [sp, #-4]!          /* slot [0] = saved_cpsr */
    str     sp, [r0]                /* *old_sp = frame base */
    mov     sp, r1                  /* switch to next thread frame */
    ldr     r0, [sp], #4            /* pop [0] CPSR */
    msr     SPSR_fsxc, r0
    tst     r0, #0x0F
    bne     1f
    ldmia   sp, {sp, lr}^           /* restore banked SP_usr, LR_usr */
    nop                             /* ARMv6 LDM(2) hazard before banked sp */
1:
    add     sp, sp, #8
    ldmfd   sp!, {r0-r12, lr}       /* restore [3..16] */
    ldmfd   sp!, {pc}^              /* restore [17] pc and CPSR atomically */
