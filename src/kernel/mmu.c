/*
 * mmu.c - ARM1176JZF-S MMU, AP isolation, stack guards, and per-task AS.
 *
 * Memory map (strict ARMv5 descriptors per AGENTS.md §1, SCTLR.XP=0):
 *   0x00000000..0x0007FFFF  unmapped (NULL-pointer / low-addr Data Abort guard)
 *   0x00080000..0x000BFFFF  SYSRAM, 4 KiB uncached SVC-only (AP=01)
 *   0x00400000..0x004FFFFF  Boot ROM, uncached SVC-only (AP=01)
 *   0x20000000..0x20003FFF  per-task USR32 window (4K guard + 8K stack + 4K data)
 *   0x40000000..0x400FFFFF  EBU/OneNAND XIP window, uncached SVC-only (AP=01)
 *   0x60000000..0x600FFFFF  kernel SDRAM (AP=01) except .user (AP=10 USR RO)
 *   0x60100000..0x63CFFFFF  kernel heap (60 MiB), Write-Back SVC-only (AP=01)
 *   0x63D00000..0x63DFFFFF  guarded kernel thread stacks (4K unmapped guard + AP=01)
 *   0x63E00000..0x63EFFFFF  1 MiB uncached DMA aperture, SVC-only (AP=01)
 *   0x63F00000..0x63FFFFFF  open_psi OFLS staging, SVC-only (AP=01)
 *   0xE0000000..0xE8FFFFFF  SoC MMIO peripherals, uncached SVC-only (AP=01)
 *   0xFFF00000..0xFFFFFFFF  High vectors / ITCM backing range, SVC-only (AP=01)
 */

#include "mmu.h"
#include "irq.h"
#include "mm.h"
#include "mmio.h"

#include <stddef.h>

#ifndef CATFISHOS_HOST_TEST
static uint32_t s_l1_table[MMU_L1_ENTRIES] __attribute__((aligned(16384), section(".mmu_l1")));
#else
static uint32_t s_l1_table[MMU_L1_ENTRIES] __attribute__((aligned(16384)));
#endif
static uint32_t s_l2_mb0[MMU_L2_ENTRIES]   __attribute__((aligned(1024)));
static uint32_t s_l2_mb600[MMU_L2_ENTRIES] __attribute__((aligned(1024)));
static uint32_t s_l2_kstack[MMU_L2_ENTRIES] __attribute__((aligned(1024)));

#ifdef CATFISHOS_HOST_TEST
static uintptr_t s_host_user_start;
static uintptr_t s_host_user_end;
void mmu_host_set_user_range(uintptr_t start, uintptr_t end) {
    s_host_user_start = start;
    s_host_user_end = end;
}
static inline uintptr_t user_sec_start(void) { return s_host_user_start; }
static inline uintptr_t user_sec_end(void)   { return s_host_user_end; }
#else
extern const uint8_t __user_start__[];
extern const uint8_t __user_end__[];
static inline uintptr_t user_sec_start(void) { return (uintptr_t)__user_start__; }
static inline uintptr_t user_sec_end(void)   { return (uintptr_t)__user_end__; }
#endif

void mmu_build_tables(uint32_t l1[MMU_L1_ENTRIES],
                      uint32_t l2_mb0[MMU_L2_ENTRIES],
                      uint32_t l2_mb600[MMU_L2_ENTRIES],
                      uint32_t l2_kstack[MMU_L2_ENTRIES]) {
    if (l1 == NULL || l2_mb0 == NULL || l2_mb600 == NULL || l2_kstack == NULL) {
        return;
    }

    for (uint32_t i = 0U; i < MMU_L1_ENTRIES; i++) {
        l1[i] = 0U;
    }
    for (uint32_t p = 0U; p < MMU_L2_ENTRIES; p++) {
        l2_mb0[p] = 0U;
        l2_kstack[p] = 0U;
        uint32_t pa = 0x60000000U + (p << 12);
        if (pa >= user_sec_start() && pa < user_sec_end()) {
            l2_mb600[p] = pa | MMU_L2_SMALL_USR_RO_WB;
        } else {
            l2_mb600[p] = pa | MMU_L2_SMALL_SVC_WB;
        }
    }

    /* Section 0 (0x00000000..0x000FFFFF): keep 0x00000000..0x0007FFFF unmapped
     * as a NULL guard; map SYSRAM 0x00080000..0x000BFFFF SVC-only. */
    for (uint32_t p = 0x80U; p < 0xC0U; p++) {
        l2_mb0[p] = (p << 12) | MMU_L2_SMALL_SVC_UNCACHED;
    }
    l1[0x000U] = ((uint32_t)(uintptr_t)l2_mb0 & ~0x3FFU) | MMU_L1_COARSE_DOM0;

    /* Boot ROM (0x00400000) & EBU XIP window (0x40000000), SVC-only. */
    l1[0x004U] = (0x004U << 20) | MMU_SECT_SVC_UNCACHED;
    l1[0x400U] = (0x400U << 20) | MMU_SECT_SVC_UNCACHED;

    /* Kernel image 0x60000000..0x600FFFFF via L2 (kernel AP=01, .user AP=10). */
    l1[0x600U] = ((uint32_t)(uintptr_t)l2_mb600 & ~0x3FFU) | MMU_L1_COARSE_DOM0;

    /* Kernel SDRAM heap 0x60100000..0x63CFFFFF (60 MiB): WB cached, SVC-only. */
    for (uint32_t mb = 0x601U; mb < 0x63DU; mb++) {
        l1[mb] = (mb << 20) | MMU_SECT_SVC_WB;
    }

    /* Guarded kernel stack window 0x63D00000..0x63DFFFFF via L2 (starts unmapped). */
    l1[0x63DU] = ((uint32_t)(uintptr_t)l2_kstack & ~0x3FFU) | MMU_L1_COARSE_DOM0;

    /* Uncached DMA aperture (0x63E00000) + open_psi staging (0x63F00000), SVC-only. */
    l1[0x63EU] = (0x63EU << 20) | MMU_SECT_SVC_UNCACHED;
    l1[0x63FU] = (0x63FU << 20) | MMU_SECT_SVC_UNCACHED;

    /* SoC MMIO space 0xE0000000..0xE8FFFFFF (docs/mmio_page_map.md), SVC-only. */
    for (uint32_t mb = 0xE00U; mb <= 0xE8FU; mb++) {
        l1[mb] = (mb << 20) | MMU_SECT_SVC_UNCACHED;
    }

    /* High exception vector range (ITCM 0xFFFF0000..0xFFFF0FFF), SVC-only. */
    l1[0xFFFU] = (0xFFFU << 20) | MMU_SECT_SVC_UNCACHED;
}

int mmu_init(void) {
    mmu_build_tables(s_l1_table, s_l2_mb0, s_l2_mb600, s_l2_kstack);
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
     * and S/R=0 (bits 8/9) so AP=00 faults and ARMv5 descriptors remain active. */
    uint32_t sctlr = cp15_read_c1();
    sctlr &= ~((1U << 23) | (1U << 9) | (1U << 8));
    sctlr |= (1U << 0) | (1U << 2) | (1U << 11) | (1U << 12);
    cp15_write_c1(sctlr);
    cp15_prefetch_flush();

    return (mmu_is_enabled() && mmu_dcache_enabled()) ? 0 : -1;
}

uint32_t mmu_kernel_ttbr0(void) {
    return (uint32_t)(uintptr_t)s_l1_table;
}

void mmu_switch_as(uint32_t ttbr0_pa) {
    if (ttbr0_pa == 0U) {
        ttbr0_pa = (uint32_t)(uintptr_t)s_l1_table;
    }
    if (cp15_read_ttbr0() != ttbr0_pa) {
        cp15_drain_write_buffer();
        cp15_write_ttbr0(ttbr0_pa);
        cp15_inval_tlb();
        cp15_prefetch_flush();
    }
}

uint32_t mmu_kstack_map(uint32_t slot, uint32_t pages) {
    if (slot >= 32U || pages == 0U || pages > MMU_KSTACK_MAX_PAGES) {
        return 0U;
    }
    uint32_t base_idx = slot * (MMU_KSTACK_MAX_PAGES + 1U);
    uint32_t guard_va = MMU_KSTACK_BASE + (base_idx << 12);
    s_l2_kstack[base_idx] = 0U; /* keep page 0 unmapped as guard page */
    for (uint32_t i = 1U; i <= MMU_KSTACK_MAX_PAGES; i++) {
        uint32_t va = guard_va + (i << 12);
        s_l2_kstack[base_idx + i] = (i <= pages) ? (va | MMU_L2_SMALL_SVC_WB) : 0U;
    }
    dcache_clean_range(&s_l2_kstack[base_idx],
                       (MMU_KSTACK_MAX_PAGES + 1U) * sizeof(uint32_t));
    cp15_inval_tlb();
    cp15_prefetch_flush();
    return guard_va + 4096U;
}

void mmu_kstack_unmap(uint32_t slot) {
    if (slot >= 32U) {
        return;
    }
    uint32_t base_idx = slot * (MMU_KSTACK_MAX_PAGES + 1U);
    uint32_t guard_va = MMU_KSTACK_BASE + (base_idx << 12);
    for (uint32_t i = 0U; i <= MMU_KSTACK_MAX_PAGES; i++) {
        if (i > 0U && s_l2_kstack[base_idx + i] != 0U) {
            dcache_flush_range((const void *)(uintptr_t)(guard_va + (i << 12)),
                               4096U);
        }
        s_l2_kstack[base_idx + i] = 0U;
    }
    dcache_clean_range(&s_l2_kstack[base_idx],
                       (MMU_KSTACK_MAX_PAGES + 1U) * sizeof(uint32_t));
    cp15_inval_tlb();
    cp15_prefetch_flush();
}

int mmu_user_as_create(struct mmu_user_as *as) {
    if (as == NULL) {
        return -1;
    }
    mm_zero(as, sizeof(*as));
    as->l1 = (uint32_t *)kmalloc_aligned(MMU_L1_ENTRIES * sizeof(uint32_t), 16384U);
    as->l2 = (uint32_t *)kzalloc_aligned(MMU_L2_ENTRIES * sizeof(uint32_t), 1024U);
    as->backing = (uint8_t *)kzalloc_aligned(MMU_USER_PAGES * 4096U, 4096U);
    if (as->l1 == NULL || as->l2 == NULL || as->backing == NULL) {
        mmu_user_as_destroy(as);
        return -1;
    }

    mm_copy(as->l1, s_l1_table, sizeof(s_l1_table));
    /* l2[0] remains 0 (unmapped stack guard page at MMU_USER_STACK_GUARD_VA). */
    for (uint32_t p = 0U; p < MMU_USER_PAGES; p++) {
        uint32_t pa = (uint32_t)(uintptr_t)(as->backing + (p << 12));
        as->l2[p + 1U] = pa | MMU_L2_SMALL_USR_RW_WB;
    }
    as->l1[MMU_USER_VA_BASE >> 20] =
        ((uint32_t)(uintptr_t)as->l2 & ~0x3FFU) | MMU_L1_COARSE_DOM0;
    as->ttbr0_pa = (uint32_t)(uintptr_t)as->l1;

    dcache_flush_range(as->backing, MMU_USER_PAGES * 4096U);
    dcache_clean_range(as->l2, MMU_L2_ENTRIES * sizeof(uint32_t));
    dcache_clean_range(as->l1, MMU_L1_ENTRIES * sizeof(uint32_t));
    return 0;
}

void mmu_user_as_destroy(struct mmu_user_as *as) {
    if (as == NULL) {
        return;
    }
    uint32_t flags = irq_save();
    uint32_t cur_ttbr0 = cp15_read_ttbr0();
    uint32_t k_ttbr0 = mmu_kernel_ttbr0();
    if (as->backing != NULL) {
        if (as->ttbr0_pa != 0U && k_ttbr0 != 0U) {
            if (cur_ttbr0 != as->ttbr0_pa) {
                mmu_switch_as(as->ttbr0_pa);
            }
            /* Flush by user VA while as->ttbr0_pa is mapped to avoid VIPT
             * D-Cache aliasing between 0x20001000..0x20003FFF and 0x601xxxxx. */
            dcache_flush_range((const void *)(uintptr_t)MMU_USER_STACK_BASE_VA,
                               MMU_USER_PAGES * 4096U);
            mmu_switch_as((cur_ttbr0 == as->ttbr0_pa) ? k_ttbr0 : cur_ttbr0);
        }
        dcache_flush_range(as->backing, MMU_USER_PAGES * 4096U);
    } else if (as->ttbr0_pa != 0U && cur_ttbr0 == as->ttbr0_pa) {
        mmu_switch_as(k_ttbr0);
    }
    irq_restore(flags);
    kfree(as->backing);
    kfree(as->l2);
    kfree(as->l1);
    mm_zero(as, sizeof(*as));
}

int mmu_validate_user_range(const void *ptr, uint32_t len, int write) {
    if (ptr == NULL || len == 0U) {
        return -1;
    }
    uintptr_t start = (uintptr_t)ptr;
    if (start > UINTPTR_MAX - (uintptr_t)len) {
        return -1;
    }
    uintptr_t end = start + (uintptr_t)len;
    if (start >= MMU_USER_STACK_BASE_VA && end <= MMU_USER_VA_END) {
        return 0;
    }
    if (!write && user_sec_start() < user_sec_end() &&
        start >= user_sec_start() && end <= user_sec_end()) {
        return 0;
    }
    return -1;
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
