/*
 * arch_irq.h - CPU IRQ mask/unmask primitives (CPSR.I).
 *
 * Lives in platform/ so both platform helpers (e.g. mmio_rmw32) and kernel/
 * share a single definition without layering inversions.
 */
#ifndef CATFISHOS_ARCH_IRQ_H
#define CATFISHOS_ARCH_IRQ_H

#include <stdint.h>

#ifdef CATFISHOS_HOST_TEST
static inline uint32_t irq_save(void) { return 0U; }
static inline void irq_restore(uint32_t cpsr) { (void)cpsr; }
static inline void irq_disable(void) {}
static inline void irq_fiq_disable(void) {}
static inline void irq_enable(void) {}
static inline int irq_enabled(void) { return 1; }
#else
static inline uint32_t irq_save(void) {
    uint32_t orig;
    uint32_t masked;
    /* Save the original CPSR in `orig` and write the IRQ-masked copy in
     * `masked`: modifying a single register would return I=1 and let
     * irq_restore() permanently disable all interrupts. */
    __asm__ volatile (
        "mrs %0, CPSR\n\t"
        "orr %1, %0, #0x80\n\t"
        "msr CPSR_c, %1\n\t"
        : "=&r" (orig), "=&r" (masked)
        :
        : "memory");
    return orig;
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

static inline void irq_fiq_disable(void) {
    uint32_t cpsr;
    __asm__ volatile (
        "mrs %0, CPSR\n\t"
        "orr %0, %0, #0xC0\n\t"
        "msr CPSR_c, %0\n\t"
        : "=&r" (cpsr)
        :
        : "memory");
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
#endif

#endif /* CATFISHOS_ARCH_IRQ_H */
