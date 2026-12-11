/*
 * start.S - _start for the open_os RAM-boot payload (SDRAM 0x60000000).
 *
 * Entered via a plain BL from the open_psi agent (RAM_EXEC): CPU is in
 * SVC mode, D-cache off, MMU off, high vectors (ITCM) already installed
 * by the agent.  We only (re)own the stack pointers, zero .bss and call
 * kmain().  Exception vectors stay the agent's ITCM stubs; the IRQ slot
 * is replaced later by icu_install_vector() (see icu.c).
 */

    .section .text.boot, "ax"
    .global _start
_start:
    b       reset_handler

reset_handler:
    msr     cpsr_c, #0xD1           /* FIQ */
    ldr     sp, =_stack_fiq_top
    msr     cpsr_c, #0xD2           /* IRQ */
    ldr     sp, =_stack_irq_top
    msr     cpsr_c, #0xD7           /* ABT */
    ldr     sp, =_stack_abt_top
    msr     cpsr_c, #0xDB           /* UND */
    ldr     sp, =_stack_und_top
    msr     cpsr_c, #0xD3           /* SVC32, mask IRQ+FIQ */
    ldr     sp, =_stack_svc_top
    bic     sp, sp, #7

    /* Zero .bss (word loop; __bss_end__ is 4-aligned by the linker) */
    ldr     r0, =__bss_start__
    ldr     r1, =__bss_end__
    mov     r2, #0
.L_bss_loop:
    cmp     r0, r1
    bcs     .L_bss_done
    str     r2, [r0], #4
    b       .L_bss_loop
.L_bss_done:

    bl      kmain

.L_halt:
    b       .L_halt
