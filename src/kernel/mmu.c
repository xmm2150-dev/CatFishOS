/*
 * mmu.c - ARM1176JZF-S 1:1 MMU + D-Cache + Branch Prediction initialization.
 *
 * Memory map (strict ARMv5 descriptors per AGENTS.md §1, SCTLR.XP=0):
 *   0x00000000..0x0007FFFF  unmapped (NULL-pointer / low-addr Data Abort guard)
 *   0x00080000..0x000BFFFF  SYSRAM, 4 KiB uncached RW pages (probe/read-only)
 *   0x00400000..0x004FFFFF  Boot ROM, uncached section
 *   0x40000000..0x400FFFFF  EBU/OneNAND XIP window, uncached section
 *   0x60000000..0x63DFFFFF  SDRAM (kernel, stacks, 61 MiB heap), Write-Back 0xC1E
 *   0x63E00000..0x63EFFFFF  1 MiB uncached DMA aperture, 0xC12
 *   0x63F00000..0x63FFFFFF  open_psi OFLS staging window, uncached 0xC12
 *   0xE0000000..0xE8FFFFFF  SoC MMIO peripherals, uncached 0xC12
 *   0xFFF00000..0xFFFFFFFF  High vectors / ITCM backing range, uncached 0xC12
 *   All other 1 MiB slots  unmapped (0x00000000 -> Translation Fault)
 */

#include "mmu.h"
#include "mmio.h"

#include <stddef.h>

static uint32_t s_l1_table[MMU_L1_ENTRIES] __attribute__((aligned(16384)));
static uint32_t s_l2_mb0[MMU_L2_ENTRIES] __attribute__((aligned(1024)));

void mmu_build_tables(uint32_t l1[MMU_L1_ENTRIES],
                      uint32_t l2_mb0[MMU_L2_ENTRIES]) {
    if (l1 == NULL || l2_mb0 == NULL) {
        return;
    }

    for (uint32_t i = 0U; i < MMU_L1_ENTRIES; i++) {
        l1[i] = 0U;
    }
    for (uint32_t p = 0U; p < MMU_L2_ENTRIES; p++) {
        l2_mb0[p] = 0U;
    }

    /* Section 0 (0x00000000..0x000FFFFF): keep 0x00000000..0x0007FFFF unmapped
     * as a hardware NULL-pointer guard; map SYSRAM 0x00080000..0x000BFFFF. */
    for (uint32_t p = 0x80U; p < 0xC0U; p++) {
        l2_mb0[p] = (p << 12) | MMU_L2_SMALL_UNCACHED;
    }
    l1[0x000U] = ((uint32_t)(uintptr_t)l2_mb0 & ~0x3FFU) | MMU_L1_COARSE_DOM0;

    /* Boot ROM (0x00400000) & EBU XIP window (0x40000000). */
    l1[0x004U] = (0x004U << 20) | MMU_SECT_UNCACHED;
    l1[0x400U] = (0x400U << 20) | MMU_SECT_UNCACHED;

    /* Main SDRAM 0x60000000..0x63DFFFFF (62 MiB): Write-Back cached. */
    for (uint32_t mb = 0x600U; mb < 0x63EU; mb++) {
        l1[mb] = (mb << 20) | MMU_SECT_WB_CACHE;
    }

    /* Uncached DMA aperture (0x63E00000) + open_psi staging (0x63F00000). */
    l1[0x63EU] = (0x63EU << 20) | MMU_SECT_UNCACHED;
    l1[0x63FU] = (0x63FU << 20) | MMU_SECT_UNCACHED;

    /* SoC MMIO space 0xE0000000..0xE8FFFFFF (docs/mmio_page_map.md). */
    for (uint32_t mb = 0xE00U; mb <= 0xE8FU; mb++) {
        l1[mb] = (mb << 20) | MMU_SECT_UNCACHED;
    }

    /* High exception vector range (ITCM 0xFFFF0000..0xFFFF0FFF). */
    l1[0xFFFU] = (0xFFFU << 20) | MMU_SECT_UNCACHED;
}

int mmu_init(void) {
    mmu_build_tables(s_l1_table, s_l2_mb0);
    cp15_drain_write_buffer();

    cp15_write_ttbcr(0U);
    cp15_write_ttbr0((uint32_t)(uintptr_t)s_l1_table);
    /* Domain 0 = Client (01b -> enforce AP bits); domains 1..15 = No Access. */
    cp15_write_dacr(0x00000001U);

    cp15_inval_tlb();
    cp15_inval_icache();
    cp15_inval_dcache_all();
    cp15_inval_btac();
    cp15_drain_write_buffer();
    cp15_prefetch_flush();

    /* Match stock CODE 0x40049180: enable return stack + dynamic/static BP. */
    cp15_write_actlr(cp15_read_actlr() | 0x7U);

    /* Enable M (bit 0), C (bit 2), Z (bit 11), I (bit 12); force XP=0 (bit 23)
     * so ARMv5 subpage/section descriptors (bit 4=1) remain active. */
    uint32_t sctlr = cp15_read_c1();
    sctlr &= ~(1U << 23);
    sctlr |= (1U << 0) | (1U << 2) | (1U << 11) | (1U << 12);
    cp15_write_c1(sctlr);
    cp15_prefetch_flush();

    return (mmu_is_enabled() && mmu_dcache_enabled()) ? 0 : -1;
}

int mmu_is_enabled(void) {
    return ((cp15_read_c1() & (1U << 0)) != 0U) ? 1 : 0;
}

int mmu_dcache_enabled(void) {
    return ((cp15_read_c1() & (1U << 2)) != 0U) ? 1 : 0;
}

uint32_t mmu_ttbr0(void) {
    return cp15_read_ttbr0();
}

uint32_t mmu_ctr(void) {
    return cp15_read_ctr();
}

uint32_t mmu_l1_entry(uint32_t va) {
    return s_l1_table[va >> 20];
}
