/*
 * exc_handlers.S - ITCM high-vector table template and diagnostic handlers.
 *
 * icu_install_vector() copies the .itcm image (this 64-byte vector table
 * followed directly by icu_dispatcher in .itcm.irq) from SDRAM LMA to ITCM
 * VMA 0xFFFF0000 and sets SCTLR.V=1, matching stock CODE and open_psi
 * (docs/icu_0xE0000000.md §9).  IRQ vector +0x18 jumps straight into ITCM
 * icu_dispatcher without leaving TCM until calling the registered C handler.
 *
 * Each fault handler records kind/SPSR/raw LR (and DFAR/IFAR where
 * applicable) then calls exc_report() in C, which logs best-effort
 * and spins forever.  Returning via retry (the agent stub's
 * `subs pc, lr, #8` on every slot) re-executes the faulting
 * instruction forever - that is what turned every early bug into
 * a silent hang with no log line (see docs/BRINGUP.md).
 */

    .section .vectors, "ax"
    .global vector_table
    .align 5
vector_table:
    ldr     pc, [pc, #24]       /* +0x00 Reset */
    ldr     pc, [pc, #24]       /* +0x04 Undefined Instruction */
    ldr     pc, [pc, #24]       /* +0x08 Supervisor Call (SWI) */
    ldr     pc, [pc, #24]       /* +0x0C Prefetch Abort */
    ldr     pc, [pc, #24]       /* +0x10 Data Abort */
    nop                         /* +0x14 Reserved */
    ldr     pc, [pc, #24]       /* +0x18 IRQ */
    ldr     pc, [pc, #24]       /* +0x1C FIQ */
    .word   _start              /* +0x20 */
    .word   exc_undefined       /* +0x24 */
    .word   exc_swi             /* +0x28 */
    .word   exc_pabort          /* +0x2C */
    .word   exc_dabort          /* +0x30 */
    .word   0                   /* +0x34 */
    .word   icu_dispatcher      /* +0x38 (VMA in ITCM 0xFFFF0040+) */
    .word   exc_fiq             /* +0x3C */

    .section .text.exc, "ax"
    .global exc_undefined
    .global exc_swi
    .global exc_pabort
    .global exc_dabort
    .global exc_fiq
    .global exc_user_trampoline
    .align 3

exc_undefined:
    /* kind=1; LR_und = undefined instruction address + 4 */
    mrs     r1, SPSR
    mov     r2, lr
    mov     r3, #0
    mov     r0, #1
    b       exc_report
    .align 3
exc_pabort:
    /* kind=2; IFAR (CP15 c6,c0,2 on ARM1176JZF-S) = faulting instruction address */
    mrs     r1, SPSR
    mov     r2, lr
    mrc     p15, 0, r3, c6, c0, 2
    mov     r0, #2
    b       exc_report
    .align 3
exc_dabort:
    /* kind=3; DFAR (CP15 c6,c0,0) = faulting data address */
    mrs     r1, SPSR
    mov     r2, lr
    mrc     p15, 0, r3, c6, c0, 0
    mov     r0, #3
    b       exc_report

    .section .text.exc, "ax"
    .align 3
exc_swi:
    /* User-mode SWI enters syscall_trap() on the 18-word frame; non-USR32 SWI
     * stays a fatal exception (kind=4). */
    sub     sp, sp, #8              /* reserve [16]=lr_svc, [17]=pc */
    stmfd   sp!, {r0-r12}           /* save [3..15] */
    mrs     r0, SPSR
    and     r1, r0, #0x1F
    cmp     r1, #0x10
    bne     .Lswi_nonuser
    str     lr, [sp, #52]           /* [16] lr_svc */
    str     lr, [sp, #56]           /* [17] pc */
    sub     sp, sp, #12             /* [0]=cpsr, [1]=sp_usr, [2]=lr_usr */
    str     r0, [sp, #0]
    add     r1, sp, #4
    stmia   r1, {sp, lr}^
    tst     r0, #0x80               /* unmask IRQ if caller had I=0 */
    bne     1f
    mrs     r1, CPSR
    bic     r1, r1, #0x80
    msr     CPSR_c, r1
1:
    mov     r0, sp
    mov     r4, sp                  /* preserve unaligned 18-word frame pointer */
    bic     sp, sp, #7
    bl      syscall_trap
    mov     sp, r4
    mrs     r1, CPSR                /* mask IRQ before touching SPSR/stack */
    orr     r1, r1, #0x80
    msr     CPSR_c, r1
    ldr     r0, [sp], #4            /* pop [0] cpsr */
    msr     SPSR_fsxc, r0
    ldmia   sp, {sp, lr}^           /* restore [1..2] sp_usr, lr_usr */
    nop                             /* ARMv6 LDM(2) hazard before banked sp */
    add     sp, sp, #8
    ldmfd   sp!, {r0-r12, lr}       /* restore [3..16] */
    ldmfd   sp!, {pc}^              /* return to USR32 */

.Lswi_nonuser:
    ldmfd   sp!, {r0-r12}
    add     sp, sp, #8
    mrs     r1, SPSR
    mov     r2, lr
    mov     r3, #0
    mov     r0, #4
    b       exc_report

    /*
     * void exc_user_trampoline(uint32_t kstack_top, const void *fault_ctx,
     *                          void (*handler)(const void *fault_ctx)) __attribute__((noreturn));
     * Resets ABT32/UND32 exception stacks, moves to SVC32 on kstack_top with
     * IRQs masked, copies *fault_ctx (24 B) onto SP_svc, and jumps to handler().
     */
    .align 3
exc_user_trampoline:
    mov     r4, r0                  /* kstack_top */
    mov     r5, r1                  /* fault_ctx ptr (may sit on ABT/UND stack) */
    mov     r6, r2                  /* handler */
    ldmia   r5, {r7-r12}            /* 6-word icu_fault_ctx buffered in regs */
    msr     CPSR_c, #0xD7           /* ABT32, I+F masked */
    ldr     sp, =_stack_abt_top
    msr     CPSR_c, #0xDB           /* UND32, I+F masked */
    ldr     sp, =_stack_und_top
    msr     CPSR_c, #0xD3           /* SVC32, I+F masked */
    mov     sp, r4
    bic     sp, sp, #7
    stmfd   sp!, {r7-r12}           /* local copy on thread's own kernel stack */
    mov     r0, sp
    bx      r6
    .ltorg

    .align 3
exc_fiq:
    /* kind=5; LR_fiq = return address + 4 */
    mrs     r1, SPSR
    mov     r2, lr
    mov     r3, #0
    mov     r0, #5
    b       exc_report
