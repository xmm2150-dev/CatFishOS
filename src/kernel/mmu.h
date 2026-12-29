/*
 * mmu.h - ARM1176JZF-S MMU, L1 D-Cache, and branch prediction setup.
 *
 * Uses strict ARMv5-compatible L1 Section / Coarse Page descriptors
 * (SCTLR.XP=0, bit 4=1, no TEX/nG/Shared/ASID).
 */
#ifndef CATFISHOS_MMU_H
#define CATFISHOS_MMU_H

#include <stdint.h>

#define MMU_L1_ENTRIES        4096U
#define MMU_L2_ENTRIES        256U
#define MMU_KERNEL_WINDOW_MB  4U /* 0x60000000..0x603FFFFF mapped via L2 */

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
#define MMU_USER_STACK_BASE_VA  0x20001000U /* 8 KiB default USR32 stack */
#define MMU_USER_STACK_TOP_VA   0x20003000U
#define MMU_USER_DATA_VA        0x20003000U /* 4 KiB private user data */
#define MMU_USER_DATA_SIZE      4096U
#define MMU_USER_VA_END         0x20004000U
#define MMU_USER_PAGES          3U

/* Expanded USR32 stack window for the CM13 UI display server (same L1 slot). */
#define MMU_UI_STACK_GUARD_VA   0x20000000U /* 4 KiB unmapped stack guard */
#define MMU_UI_STACK_BASE_VA    0x20001000U /* 64 KiB USR32 UI stack */
#define MMU_UI_STACK_PAGES      16U
#define MMU_UI_STACK_SIZE       (MMU_UI_STACK_PAGES * 4096U)
#define MMU_UI_STACK_TOP_VA     (MMU_UI_STACK_BASE_VA + MMU_UI_STACK_SIZE)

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
    uint32_t *l2;          /* L2 for 0x20000000..0x200FFFFF */
    uint32_t *l2_kern;     /* Optional private copy of 4 kernel L2 tables (UI AS) */
    uint32_t *l2_fb[2];    /* Optional L2 table(s) for 1:1 mapped UI framebuffer */
    uint8_t  *backing_alloc; /* Raw allocation pointer (for kfree) */
    uint8_t  *backing;     /* VIPT-aligned backing for 0x20001000.. */
    uint32_t  backing_sz;
    uint32_t  user_va_end; /* End of 0x20001000.. RW region */
    uint32_t  fb_va;       /* 1:1 VA==PA framebuffer start (0 if none) */
    uint32_t  fb_end;      /* 1:1 VA==PA framebuffer end (page-aligned) */
    uint32_t  is_ui;       /* 1 if .user.data/.user.bss are mapped AP=11 */
    uint32_t  ttbr0_pa;
};

/* Populate 1:1 L1 table and L2 page tables for section 0 (NULL guard + SYSRAM),
 * kernel SDRAM 0x60000000..0x603FFFFF (kernel vs shared .user RO), and
 * section 0x63D (guarded kstacks). Exported for host tests. */
void mmu_build_tables(uint32_t l1[MMU_L1_ENTRIES],
                      uint32_t l2_mb0[MMU_L2_ENTRIES],
                      uint32_t l2_kern[MMU_KERNEL_WINDOW_MB * MMU_L2_ENTRIES],
                      uint32_t l2_kstack[MMU_L2_ENTRIES]);

int mmu_init(void);

uint32_t mmu_kernel_ttbr0(void);
void mmu_switch_as(uint32_t ttbr0_pa);
uint32_t mmu_kstack_map(uint32_t slot, uint32_t pages);
void mmu_kstack_unmap(uint32_t slot);
int mmu_user_as_create(struct mmu_user_as *as);
int mmu_user_as_create_ui(struct mmu_user_as *as, void *fb_pa, uint32_t fb_bytes);
void mmu_user_as_destroy(struct mmu_user_as *as);
int mmu_ui_snapshot_data(void);
void mmu_ui_reset_rw(void);
int mmu_validate_user_range(const void *ptr, uint32_t len, int write);
int mmu_validate_user_range_as(const struct mmu_user_as *as,
                               const void *ptr, uint32_t len, int write);

int mmu_is_enabled(void);
int mmu_dcache_enabled(void);
uint32_t mmu_ttbr0(void);
uint32_t mmu_ctr(void);
uint32_t mmu_l1_entry(uint32_t va);

#endif /* CATFISHOS_MMU_H */
