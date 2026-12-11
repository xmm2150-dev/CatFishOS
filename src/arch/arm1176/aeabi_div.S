/*
 * aeabi_div.S - RTABI unsigned division helpers (no libgcc in this tree).
 *
 * These MUST follow the AEABI register convention, not plain C:
 *   __aeabi_uidivmod: r0=numerator, r1=denominator -> r0=quot, r1=rem
 *   __aeabi_uidiv:    r0=numerator, r1=denominator -> r0=quot
 *   __aeabi_umod:     r0=numerator, r1=denominator -> r0=rem
 * A C definition returning struct aeabi_divmod gets a hidden result
 * pointer in r0 under AAPCS instead (8-byte struct): callers compiled
 * by GCC pass numerator in r0 and expect quot/rem in r0/r1, so the
 * C version read garbage denominator and stored the result through
 * the numerator value as a pointer - Data Abort on the first %x/%u
 * before USB init (root cause of the Binary B no-connect incident,
 * see docs/BRINGUP.md).  Denominator 0 returns quot=rem=0, matching
 * the previous C implementation's observable behaviour.
 */

    .section .text.aeabi, "ax"
    .global __aeabi_uidivmod
    .global __aeabi_uidiv
    .global __aeabi_umod
    .align 2

/* Only caller-saved registers (r0-r3, ip) are used: r4-r11 must be
 * preserved for callers such as ring_put_u32, which keeps its base
 * and value in r6/fp across the call.  Clobbering r4-r7 here caused
 * an infinite loop in ring_put_u32 (base became 0) - caught by the
 * pullup-first test at the BOOT klogf point (docs/BRINGUP.md). */
__aeabi_uidivmod:
    cmp     r1, #0
    moveq   r0, #0
    moveq   r1, #0
    bxeq    lr
    mov     r2, #0              /* r2 = quot */
    mov     r3, #0              /* r3 = rem */
    mov     ip, #1
    mov     ip, ip, lsl #31     /* ip = bit mask, 0x80000000 .. 1 */
.Laeabi_loop:
    mov     r3, r3, lsl #1
    orr     r3, r3, r0, lsr #31 /* rem = (rem << 1) | top numerator bit */
    mov     r0, r0, lsl #1      /* shift numerator copy */
    cmp     r3, r1
    blo     .Laeabi_next        /* rem < den (unsigned): no subtract */
    sub     r3, r3, r1
    orr     r2, r2, ip          /* quot |= mask */
.Laeabi_next:
    movs    ip, ip, lsr #1
    bne     .Laeabi_loop
    mov     r0, r2              /* quot */
    mov     r1, r3              /* rem */
    bx      lr

__aeabi_uidiv:
    b       __aeabi_uidivmod    /* quot already in r0 */

__aeabi_umod:
    stmfd   sp!, {lr}
    bl      __aeabi_uidivmod
    mov     r0, r1              /* rem */
    ldmfd   sp!, {pc}
