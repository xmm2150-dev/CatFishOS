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

/* 1 MiB MMU-guarded kernel thread stack window (16 slots x 32 KiB: page 0
 * unmapped guard, pages 1..7 SVC32 RW), followed by the 1 MiB uncached DMA
 * aperture (0x63E00000) and open_psi staging (0x63F00000). */
#define MMU_KSTACK_BASE       0x63D00000U
#define MMU_KSTACK_STRIDE     0x00008000U /* 8 pages = 32 KiB per slot */
#define MMU_KSTACK_MAX_PAGES  7U
#define MMU_DMA_UNCACHED_BASE 0x63E00000U
#define MMU_DMA_UNCACHED_SIZE 0x00100000U

/* Per-task isolated USR32 virtual address window (L1 slot 0x200). */
#define MMU_USER_VA_BASE        0x20000000U
#define MMU_USER_STACK_GUARD_VA 0x20000000U /* 4 KiB unmapped stack guard */
#define MMU_USER_STACK_BASE_VA  0x20001000U /* 8 KiB USR32 stack */
#define MMU_USER_STACK_TOP_VA   0x20003000U
#define MMU_USER_DATA_VA        0x20003000U /* 4 KiB private user data */
#define MMU_USER_DATA_SIZE      4096U
#define MMU_USER_VA_END         0x20004000U
#define MMU_USER_PAGES          3U

/* ARMv5 L1/L2 descriptor flags (SCTLR.XP=0, Domain 0 Client, bit4=1).
 * AP=01: SVC RW / USR No Access; AP=10: SVC RW / USR RO; AP=11: SVC RW / USR RW. */
#define MMU_SECT_SVC_UNCACHED     0x00000412U /* AP=01, C=0, B=0 (MMIO/DMA/ROM) */
#define MMU_SECT_SVC_WB           0x0000041EU /* AP=01, C=1, B=1 (Kernel SDRAM) */
#define MMU_L1_COARSE_DOM0        0x00000011U /* L2 pointer | bit4=1 | 01 */
#define MMU_L2_SMALL_SVC_UNCACHED 0x00000552U /* AP0..3=01, C=0, B=0, 4KB */
#define MMU_L2_SMALL_SVC_WB       0x0000055EU /* AP0..3=01, C=1, B=1, 4KB */
#define MMU_L2_SMALL_USR_RO_WB    0x00000AAEU /* AP0..3=10, C=1, B=1, 4KB */
#define MMU_L2_SMALL_USR_RW_WB    0x00000FFEU /* AP0..3=11, C=1, B=1, 4KB */

struct mmu_user_as {
    uint32_t *l1;
    uint32_t *l2;
    uint8_t  *backing;
    uint32_t  ttbr0_pa;
};

/* Populate 1:1 L1 table and L2 page tables for section 0 (NULL guard + SYSRAM),
 * section 0x600 (kernel vs shared .user RO), and section 0x63D (guarded kstacks).
 * Exported for host verification under ASan/UBSan. */
void mmu_build_tables(uint32_t l1[MMU_L1_ENTRIES],
                      uint32_t l2_mb0[MMU_L2_ENTRIES],
                      uint32_t l2_mb600[MMU_L2_ENTRIES],
                      uint32_t l2_kstack[MMU_L2_ENTRIES]);

/* Build translation tables, invalidate TLB/caches, configure TTBR0/DACR,
 * and enable MMU (SCTLR.M), D-Cache (SCTLR.C), and Branch Prediction (SCTLR.Z).
 * Must run in SVC32 with IRQs masked after icu_install_vector().
 * Returns 0 on success, -1 if M or C failed to enable. */
int mmu_init(void);

uint32_t mmu_kernel_ttbr0(void);
void mmu_switch_as(uint32_t ttbr0_pa);
uint32_t mmu_kstack_map(uint32_t slot, uint32_t pages);
void mmu_kstack_unmap(uint32_t slot);
int mmu_user_as_create(struct mmu_user_as *as);
void mmu_user_as_destroy(struct mmu_user_as *as);
int mmu_validate_user_range(const void *ptr, uint32_t len, int write);

int mmu_is_enabled(void);
int mmu_dcache_enabled(void);
uint32_t mmu_ttbr0(void);
uint32_t mmu_ctr(void);
uint32_t mmu_l1_entry(uint32_t va);

#endif /* CATFISHOS_MMU_H */
