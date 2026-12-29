/*
 * mmio.h - MMIO accessors, CP15 helpers and SoC base addresses.
 *
 * Rules (README.md): MMIO only through rd32/wr32/rd16/wr16 below; every
 * base address names the doc/register source it came from.  Exception vectors
 * live in ITCM 0xFFFF0000 with SCTLR.V=1 (matching stock CODE and open_psi).
 */
#ifndef CATFISHOS_MMIO_H
#define CATFISHOS_MMIO_H

#include "arch_irq.h"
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
#define PCL_ARRAY_BASE  (USB_PHY_BASE + 0x20U) /* 0xE4800020 */
#define PCL_REG(slot)   (PCL_ARRAY_BASE + 4U * (uint32_t)(slot))
#define PMU_AFE_BASE    0xE4A00000U /* PMU/AFE block (USB PHY power/mux lives here) */
#define LCD_DBI_BASE    0xE1000000U /* MIPI DBI controller; docs/LCD.md §1/§4
                                     * (vendor sub_4017C5C8) */
#define KPD_BASE        0xE4200000U /* Keypad matrix controller; docs/KEYPAD.md
                                     * (vendor key.c 0x4008F128, ID +0x08=0x4600) */
#define RTC_BASE        0xE4300000U /* Real-Time Clock & OSC32K ctrl (CODE sub_401FC38C/FC000) */
#define USIF1_BASE      0xE1100000U /* /tyCo/0 (CODE sub_4023441C) */
#define USIF2_BASE      0xE1200000U /* /tyCo/1: AR6005G WiFi SPI 26 MHz (CODE sub_4005E3D4/4023441C) */
#define USIF3_BASE      0xE2100000U /* /tyCo/2: CSR8810 BT UART 115200 (CODE sub_4007B224/4023441C) */
#define SDMMC_BASE      0xE1400000U /* SDMMC1 SDHCI controller (CODE sub_401CDE50, ICU 96) */

#ifdef CATFISHOS_HOST_MMIO_HOOK
uint32_t host_mmio_rd32(uint32_t addr);
void     host_mmio_wr32(uint32_t addr, uint32_t val);

static inline uint32_t rd32(uint32_t addr) {
    return host_mmio_rd32(addr);
}

static inline void wr32(uint32_t addr, uint32_t val) {
    host_mmio_wr32(addr, val);
}
#else
static inline uint32_t rd32(uint32_t addr) {
    return *(volatile uint32_t *)(uintptr_t)addr;
}

static inline void wr32(uint32_t addr, uint32_t val) {
    *(volatile uint32_t *)(uintptr_t)addr = val;
}
#endif

#ifdef CATFISHOS_HOST_MMIO_HOOK_16
uint16_t host_mmio_rd16(uint32_t addr);
void     host_mmio_wr16(uint32_t addr, uint16_t val);

static inline uint16_t rd16(uint32_t addr) {
    return host_mmio_rd16(addr);
}

static inline void wr16(uint32_t addr, uint16_t val) {
    host_mmio_wr16(addr, val);
}
#else
static inline uint16_t rd16(uint32_t addr) {
    return *(volatile uint16_t *)(uintptr_t)addr;
}

static inline void wr16(uint32_t addr, uint16_t val) {
    *(volatile uint16_t *)(uintptr_t)addr = val;
}
#endif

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

/* IRQ-safe 32-bit MMIO read-modify-write helper for shared control registers. */
static inline uint32_t mmio_rmw32(uint32_t addr, uint32_t clear_mask, uint32_t set_mask) {
    uint32_t flags = irq_save();
    uint32_t v = (rd32(addr) & ~clear_mask) | set_mask;
    wr32(addr, v);
    mmio_barrier();
    irq_restore(flags);
    return v;
}

/* Infineon module CLC (Clock Control) common bits and helpers. */
#define SOC_CLC_DISR     (1U << 0)
#define SOC_CLC_DISS     (1U << 1)
#define SOC_CLC_RMC_MASK (0xFFU << 8)
#define SOC_CLC_RMC1     (1U << 8)
#define SOC_CLC_DISABLE  (SOC_CLC_DISR | SOC_CLC_DISS)

static inline int soc_clc_enable(uint32_t clc_addr, uint32_t val, uint32_t max_spins) {
    wr32(clc_addr, val);
    mmio_barrier();
    for (uint32_t i = 0U; i < max_spins; i++) {
        if ((rd32(clc_addr) & SOC_CLC_DISS) == 0U) {
            return 0;
        }
    }
    return -1;
}

static inline int soc_clc_disable(uint32_t clc_addr, uint32_t max_spins) {
    wr32(clc_addr, SOC_CLC_DISABLE);
    mmio_barrier();
    for (uint32_t i = 0U; i < max_spins; i++) {
        if ((rd32(clc_addr) & SOC_CLC_DISS) != 0U) {
            return 0;
        }
    }
    return -1;
}

#define ITCM_VECTOR_BASE 0xFFFF0000U /* High exception vector table in ITCM (enabled by Boot ROM/PSI) */
#define DCACHE_LINE_BYTES 32U

#ifndef CATFISHOS_HOST_TEST
/* ARMv6KZ (ARM1176JZF-S) Wait For Interrupt: CP15 c7,c0,4 (0xEE070F90).
 * The ARMv6K `wfi` hint (0xE320F003) executes as a NOP on ARM1176JZF-S;
 * stock CODE exclusively uses `mcr p15, 0, r0, c7, c0, 4`. */
static inline void cpu_wfi(void) {
    uint32_t zero = 0U;
    __asm__ volatile (
        "mcr p15, 0, %0, c7, c10, 4\n"
        "mcr p15, 0, %0, c7, c0, 4\n"
        "nop\n"
        "nop\n"
        "nop\n"
        : : "r" (zero) : "memory");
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

/* Flush Prefetch Buffer / IMB (ARMv6: c7,c5,4).  Used after SCTLR.V
 * update; ISB does not exist on ARMv6KZ. */
static inline void cp15_prefetch_flush(void) {
    uint32_t zero = 0U;
    __asm__ volatile ("mcr p15, 0, %0, c7, c5, 4" : : "r" (zero) : "memory");
}

static inline uint32_t cp15_read_ctr(void) {
    uint32_t val;
    __asm__ volatile ("mrc p15, 0, %0, c0, c0, 1" : "=r" (val));
    return val;
}

static inline uint32_t cp15_read_actlr(void) {
    uint32_t val;
    __asm__ volatile ("mrc p15, 0, %0, c1, c0, 1" : "=r" (val));
    return val;
}

static inline void cp15_write_actlr(uint32_t val) {
    __asm__ volatile ("mcr p15, 0, %0, c1, c0, 1" : : "r" (val) : "memory");
}

static inline uint32_t cp15_read_ttbr0(void) {
    uint32_t val;
    __asm__ volatile ("mrc p15, 0, %0, c2, c0, 0" : "=r" (val));
    return val;
}

static inline void cp15_write_ttbr0(uint32_t val) {
    __asm__ volatile ("mcr p15, 0, %0, c2, c0, 0" : : "r" (val) : "memory");
}

static inline void cp15_write_ttbcr(uint32_t val) {
    __asm__ volatile ("mcr p15, 0, %0, c2, c0, 2" : : "r" (val) : "memory");
}

static inline uint32_t cp15_read_dacr(void) {
    uint32_t val;
    __asm__ volatile ("mrc p15, 0, %0, c3, c0, 0" : "=r" (val));
    return val;
}

static inline void cp15_write_dacr(uint32_t val) {
    __asm__ volatile ("mcr p15, 0, %0, c3, c0, 0" : : "r" (val) : "memory");
}

static inline uint32_t cp15_read_dfsr(void) {
    uint32_t val;
    __asm__ volatile ("mrc p15, 0, %0, c5, c0, 0" : "=r" (val));
    return val;
}

static inline uint32_t cp15_read_ifsr(void) {
    uint32_t val;
    __asm__ volatile ("mrc p15, 0, %0, c5, c0, 1" : "=r" (val));
    return val;
}

static inline void cp15_inval_tlb(void) {
    uint32_t zero = 0U;
    __asm__ volatile ("mcr p15, 0, %0, c8, c7, 0" : : "r" (zero) : "memory");
}

static inline void cp15_inval_btac(void) {
    uint32_t zero = 0U;
    __asm__ volatile ("mcr p15, 0, %0, c7, c5, 6" : : "r" (zero) : "memory");
}

/* Only valid while D-Cache is OFF (SCTLR.C == 0). */
static inline void cp15_inval_dcache_all(void) {
    uint32_t zero = 0U;
    __asm__ volatile ("mcr p15, 0, %0, c7, c6, 0" : : "r" (zero) : "memory");
}

static inline void dcache_clean_range(const void *addr, uint32_t len) {
    if (addr == 0 || len == 0U || (cp15_read_c1() & (1U << 2)) == 0U) {
        mmio_barrier();
        return;
    }
    uintptr_t start = (uintptr_t)addr & ~(uintptr_t)(DCACHE_LINE_BYTES - 1U);
    if ((uintptr_t)addr > UINTPTR_MAX - (uintptr_t)len ||
        (uintptr_t)addr + (uintptr_t)len > UINTPTR_MAX - (DCACHE_LINE_BYTES - 1U)) {
        mmio_barrier();
        return;
    }
    uintptr_t end = ((uintptr_t)addr + (uintptr_t)len + (DCACHE_LINE_BYTES - 1U)) &
                    ~(uintptr_t)(DCACHE_LINE_BYTES - 1U);
    for (uintptr_t p = start; p < end; p += DCACHE_LINE_BYTES) {
        __asm__ volatile ("mcr p15, 0, %0, c7, c10, 1" : : "r" ((uint32_t)p) : "memory");
    }
    cp15_drain_write_buffer();
}

static inline void dcache_inval_range(void *addr, uint32_t len) {
    if (addr == 0 || len == 0U || (cp15_read_c1() & (1U << 2)) == 0U) {
        mmio_barrier();
        return;
    }
    uintptr_t start = (uintptr_t)addr;
    if (start > UINTPTR_MAX - (uintptr_t)len ||
        start + (uintptr_t)len > UINTPTR_MAX - (DCACHE_LINE_BYTES - 1U)) {
        mmio_barrier();
        return;
    }
    uintptr_t end = start + (uintptr_t)len;
    uintptr_t ls = start & ~(uintptr_t)(DCACHE_LINE_BYTES - 1U);
    uintptr_t le = (end + (DCACHE_LINE_BYTES - 1U)) & ~(uintptr_t)(DCACHE_LINE_BYTES - 1U);

    if ((start & (DCACHE_LINE_BYTES - 1U)) != 0U) {
        __asm__ volatile ("mcr p15, 0, %0, c7, c14, 1" : : "r" ((uint32_t)ls) : "memory");
        ls += DCACHE_LINE_BYTES;
    }
    if ((end & (DCACHE_LINE_BYTES - 1U)) != 0U && le > ls) {
        le -= DCACHE_LINE_BYTES;
        __asm__ volatile ("mcr p15, 0, %0, c7, c14, 1" : : "r" ((uint32_t)le) : "memory");
    }
    for (uintptr_t p = ls; p < le; p += DCACHE_LINE_BYTES) {
        __asm__ volatile ("mcr p15, 0, %0, c7, c6, 1" : : "r" ((uint32_t)p) : "memory");
    }
    cp15_drain_write_buffer();
}

static inline void dcache_flush_range(const void *addr, uint32_t len) {
    if (addr == 0 || len == 0U || (cp15_read_c1() & (1U << 2)) == 0U) {
        mmio_barrier();
        return;
    }
    uintptr_t start = (uintptr_t)addr & ~(uintptr_t)(DCACHE_LINE_BYTES - 1U);
    if ((uintptr_t)addr > UINTPTR_MAX - (uintptr_t)len ||
        (uintptr_t)addr + (uintptr_t)len > UINTPTR_MAX - (DCACHE_LINE_BYTES - 1U)) {
        mmio_barrier();
        return;
    }
    uintptr_t end = ((uintptr_t)addr + (uintptr_t)len + (DCACHE_LINE_BYTES - 1U)) &
                    ~(uintptr_t)(DCACHE_LINE_BYTES - 1U);
    for (uintptr_t p = start; p < end; p += DCACHE_LINE_BYTES) {
        __asm__ volatile ("mcr p15, 0, %0, c7, c14, 1" : : "r" ((uint32_t)p) : "memory");
    }
    cp15_drain_write_buffer();
}
#else
static inline void cpu_wfi(void) {}
static inline uint32_t cp15_read_c1(void) { return 0x0045797DU; }
static inline void cp15_write_c1(uint32_t val) { (void)val; }
static inline void cp15_drain_write_buffer(void) {}
static inline void cp15_inval_icache(void) {}
static inline void cp15_prefetch_flush(void) {}
static inline uint32_t cp15_read_ctr(void) { return 0U; }
static inline uint32_t cp15_read_actlr(void) { return 0U; }
static inline void cp15_write_actlr(uint32_t val) { (void)val; }
static inline uint32_t cp15_read_ttbr0(void) { return 0U; }
static inline void cp15_write_ttbr0(uint32_t val) { (void)val; }
static inline void cp15_write_ttbcr(uint32_t val) { (void)val; }
static inline uint32_t cp15_read_dacr(void) { return 0U; }
static inline void cp15_write_dacr(uint32_t val) { (void)val; }
static inline void cp15_inval_tlb(void) {}
static inline void cp15_inval_btac(void) {}
static inline void cp15_inval_dcache_all(void) {}
static inline void dcache_clean_range(const void *addr, uint32_t len) { (void)addr; (void)len; }
static inline void dcache_inval_range(void *addr, uint32_t len) { (void)addr; (void)len; }
static inline void dcache_flush_range(const void *addr, uint32_t len) { (void)addr; (void)len; }
#endif

#endif /* CATFISHOS_MMIO_H */
