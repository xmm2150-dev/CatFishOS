/*
 * mmu.h - ARM1176JZF-S MMU, L1 D-Cache, and branch prediction setup.
 *
 * Uses strict ARMv5-compatible L1 Section / Coarse Page descriptors
 * (SCTLR.XP=0, bit 4=1, no TEX/nG/Shared/ASID per AGENTS.md §1).
 */
#ifndef CATFISHOS_MMU_H
#define CATFISHOS_MMU_H

#include <stdint.h>

#define MMU_L1_ENTRIES        4096U
#define MMU_L2_ENTRIES        256U

/* 1 MiB non-cacheable DMA aperture between heap end (0x63E00000) and
 * open_psi OFLS staging (0x63F00000). */
#define MMU_DMA_UNCACHED_BASE 0x63E00000U
#define MMU_DMA_UNCACHED_SIZE 0x00100000U

/* ARMv5 L1/L2 descriptor flags (AP=11 RW, Domain 0, bit4=1). */
#define MMU_SECT_UNCACHED     0x00000C12U /* C=0, B=0 (MMIO / DMA / ROM) */
#define MMU_SECT_WB_CACHE     0x00000C1EU /* C=1, B=1 (Write-Back SDRAM) */
#define MMU_L1_COARSE_DOM0    0x00000011U /* L2 pointer | bit4=1 | 01 */
#define MMU_L2_SMALL_UNCACHED 0x00000FF2U /* AP0..3=11, C=0, B=0, 4KB */

/* Populate 1:1 L1 table and L2 page table for section 0 (0x00000000..0x000FFFFF).
 * Exported for host verification under ASan/UBSan. */
void mmu_build_tables(uint32_t l1[MMU_L1_ENTRIES],
                      uint32_t l2_mb0[MMU_L2_ENTRIES]);

/* Build translation tables, invalidate TLB/caches, configure TTBR0/DACR,
 * and enable MMU (SCTLR.M), D-Cache (SCTLR.C), and Branch Prediction (SCTLR.Z).
 * Must run in SVC32 with IRQs masked after icu_install_vector().
 * Returns 0 on success, -1 if M or C failed to enable. */
int mmu_init(void);

int mmu_is_enabled(void);
int mmu_dcache_enabled(void);
uint32_t mmu_ttbr0(void);
uint32_t mmu_ctr(void);
uint32_t mmu_l1_entry(uint32_t va);

#endif /* CATFISHOS_MMU_H */
