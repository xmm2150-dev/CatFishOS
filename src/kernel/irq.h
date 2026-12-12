/*
 * irq.h - CPU IRQ mask/unmask primitives (CPSR.I).
 */
#ifndef CATFISHOS_IRQ_H
#define CATFISHOS_IRQ_H

#include <stdint.h>

static inline uint32_t irq_save(void) {
    uint32_t cpsr;
    /* Write the mask through the output operand itself: a hard-coded
     * scratch register here (was r12) can collide with the operand GCC
     * picks for %0, and listing a live output in the clobber list is
     * undefined.  "=&r" also keeps the pre-mask CPSR for irq_restore. */
    __asm__ volatile (
        "mrs %0, CPSR\n\t"
        "orr %0, %0, #0x80\n\t"
        "msr CPSR_c, %0\n\t"
        : "=&r" (cpsr)
        :
        : "memory");
    return cpsr;
}

static inline void irq_restore(uint32_t cpsr) {
    __asm__ volatile (
        "msr CPSR_c, %0\n\t"
        :
        : "r" (cpsr)
        : "memory");
}

static inline void irq_disable(void) {
    (void)irq_save();
}

static inline void irq_enable(void) {
    uint32_t cpsr;
    __asm__ volatile (
        "mrs %0, CPSR\n\t"
        "bic %0, %0, #0x80\n\t"
        "msr CPSR_c, %0\n\t"
        : "=&r" (cpsr)
        :
        : "memory");
}

static inline int irq_enabled(void) {
    uint32_t cpsr;
    __asm__ volatile ("mrs %0, CPSR" : "=r" (cpsr));
    return (cpsr & 0x80U) == 0U;
}

#endif /* CATFISHOS_IRQ_H */
