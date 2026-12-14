/*
 * mmio.h - MMIO accessors, CP15 helpers and SoC base addresses.
 *
 * Rules (README.md): MMIO only through rd32/wr32/rd16/wr16 below; every
 * base address names the doc/register source it came from.  Exception vectors
 * live in ITCM 0xFFFF0000 with SCTLR.V=1 (matching stock CODE and open_psi).
 */
#ifndef CATFISHOS_MMIO_H
#define CATFISHOS_MMIO_H

#include <stdint.h>

#define SCU_BASE        0xE4900000U /* SCU: boot status/reset cause/PLL (board.c in open_psi) */
#define SDRAM_CTRL_BASE 0xE49010A0U /* SDRAM controller block (already init by agent) */
#define TIMER0_BASE     0xE4500000U /* polling counter; see timer.c */
#define EBU_BASE        0xE8000000U /* EBU/OneNAND window (register window, period 0x100) */
#define ICU_BASE        0xE0000000U /* interrupt controller; doc: docs/icu_0xE0000000.md */
#define CAPCOM_BASE     0xE4000000U /* CAPCOM timer/PWM block */
#define DWC2_BASE       0xE2200000U /* USB DWC2 OTG core */
#define USB_PHY_BASE    0xE4800000U /* USB PHY/wrapper glue; the CGU clock
                                     * array the LCD/DBI path uses lives at
                                     * USB_PHY_BASE+0x20 (docs/LCD.md §8 as
                                     * corrected 2026-12-12: vendor
                                     * sub_401ECEB8 writes
                                     * 0xE4800000+4*idx+0x20, see lcd.c) */
#define PMU_AFE_BASE    0xE4A00000U /* PMU/AFE block (USB PHY power/mux lives here) */
#define LCD_DBI_BASE    0xE1000000U /* MIPI DBI controller; docs/LCD.md §1/§4
                                     * (vendor sub_4017C5C8) */
#define KPD_BASE        0xE4200000U /* Keypad matrix controller; docs/KEYPAD.md
                                     * (vendor key.c 0x4008F128, ID +0x08=0x4600) */

static inline uint32_t rd32(uint32_t addr) {
    return *(volatile uint32_t *)(uintptr_t)addr;
}

static inline void wr32(uint32_t addr, uint32_t val) {
    *(volatile uint32_t *)(uintptr_t)addr = val;
}

static inline uint16_t rd16(uint32_t addr) {
    return *(volatile uint16_t *)(uintptr_t)addr;
}

static inline void wr16(uint32_t addr, uint16_t val) {
    *(volatile uint16_t *)(uintptr_t)addr = val;
}

static inline uint8_t rd8(uint32_t addr) {
    return *(volatile uint8_t *)(uintptr_t)addr;
}

static inline void wr8(uint32_t addr, uint8_t val) {
    *(volatile uint8_t *)(uintptr_t)addr = val;
}

/* Compiler barrier: keep MMIO accesses ordered relative to each other. */
static inline void mmio_barrier(void) {
    __asm__ volatile ("" ::: "memory");
}

/* ARMv6K Wait For Interrupt: halts core until an enabled IRQ/FIQ arrives. */
static inline void cpu_wfi(void) {
    __asm__ volatile ("wfi" ::: "memory");
}

static inline uint32_t cp15_read_c1(void) {
    uint32_t val;
    __asm__ volatile ("mrc p15, 0, %0, c1, c0, 0" : "=r" (val));
    return val;
}

static inline void cp15_write_c1(uint32_t val) {
    __asm__ volatile ("mcr p15, 0, %0, c1, c0, 0" : : "r" (val) : "memory");
}

/* Drain Write Buffer (ARMv6: c7,c10,4). Required before DMA kicks off;
 * DSB/ISB do not exist on ARMv6KZ and must never be emitted. */
static inline void cp15_drain_write_buffer(void) {
    uint32_t zero = 0U;
    __asm__ volatile ("mcr p15, 0, %0, c7, c10, 4" : : "r" (zero) : "memory");
}

static inline void cp15_inval_icache(void) {
    uint32_t zero = 0U;
    __asm__ volatile ("mcr p15, 0, %0, c7, c5, 0" : : "r" (zero) : "memory");
}

#define ITCM_VECTOR_BASE 0xFFFF0000U /* High exception vector table in ITCM (stock/PSI) */
#define ITCM_REGION_CFG  0xFFFF000DU /* Base 0xFFFF0000 | 4KB/enable (open_psi board.c) */

/* Flush Prefetch Buffer / IMB (ARMv6: c7,c5,4).  Used after CP15
 * system-register updates (SCTLR/TCM); ISB does not exist on ARMv6KZ. */
static inline void cp15_prefetch_flush(void) {
    uint32_t zero = 0U;
    __asm__ volatile ("mcr p15, 0, %0, c7, c5, 4" : : "r" (zero) : "memory");
}

static inline void cp15_write_tcm_sel(uint32_t val) {
    __asm__ volatile ("mcr p15, 0, %0, c9, c2, 0" : : "r" (val) : "memory");
}

static inline uint32_t cp15_read_itcm_region(void) {
    uint32_t val;
    __asm__ volatile ("mrc p15, 0, %0, c9, c1, 1" : "=r" (val));
    return val;
}

static inline void cp15_write_itcm_region(uint32_t val) {
    __asm__ volatile ("mcr p15, 0, %0, c9, c1, 1" : : "r" (val) : "memory");
}

#endif /* CATFISHOS_MMIO_H */
