/*
 * ctx_switch.S - Cooperative SVC32 context switch for CatFishOS (ARM1176JZF-S).
 *
 * Saved register frame (16 words = 64 bytes, 8-byte aligned on SVC stack),
 * identical to the IRQ preemption frame built in icu_dispatch.S:
 *   [sp +  0] CPSR
 *   [sp +  4] r0
 *   ...
 *   [sp + 52] r12
 *   [sp + 56] lr
 *   [sp + 60] pc
 */

    .section .text.ctx_switch, "ax"
    .global ctx_switch
    .align 3
/* void ctx_switch(uint32_t **old_sp, uint32_t *new_sp, uint32_t saved_cpsr); */
ctx_switch:
    sub     sp, sp, #4              /* slot [15] = caller return pc */
    str     lr, [sp, #0]
    stmfd   sp!, {r0-r12, lr}       /* slots [1..14] = r0..r12, lr */
    str     r2, [sp, #-4]!          /* slot [0] = saved_cpsr */
    str     sp, [r0]                /* *old_sp = frame base */
    mov     sp, r1                  /* switch to next thread frame */
    ldr     r0, [sp], #4            /* pop CPSR */
    msr     SPSR_fc, r0
    ldmfd   sp!, {r0-r12, lr}       /* restore r0..r12, lr */
    ldmfd   sp!, {pc}^              /* restore pc and CPSR atomically */
