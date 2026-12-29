/*
 * mmu.c - ARM1176JZF-S MMU, AP isolation, stack guards, and per-task AS.
 *
 * Memory map (ARMv5 descriptors, SCTLR.XP=0):
 *   0x00000000..0x0007FFFF  unmapped (NULL-pointer / low-addr Data Abort guard)
 *   0x00080000..0x000BFFFF  SYSRAM, 4 KiB uncached SVC-only (AP=01)
 *   0x00400000..0x004FFFFF  Boot ROM, uncached SVC-only (AP=01)
 *   0x20000000..0x200FFFFF  per-task USR32 stack/private data window
 *   0x40000000..0x400FFFFF  EBU/OneNAND XIP window, uncached SVC-only (AP=01)
 *   0x60000000..0x603FFFFF  kernel SDRAM (AP=01) except .user (AP=10 USR RO);
 *                           UI AS maps .user.data/.user.bss 1:1 as AP=11
 *   0x60400000..0x63CFFFFF  kernel heap (57 MiB), Write-Back SVC-only (AP=01);
 *                           UI AS maps its framebuffer 1:1 as AP=11
 *   0x63D00000..0x63DFFFFF  guarded kernel thread stacks (4K guard + AP=01)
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
static uint32_t s_l2_mb0[MMU_L2_ENTRIES] __attribute__((aligned(1024)));
static uint32_t s_l2_kern[MMU_KERNEL_WINDOW_MB * MMU_L2_ENTRIES] __attribute__((aligned(1024)));
static uint32_t s_l2_kstack[MMU_L2_ENTRIES] __attribute__((aligned(1024)));

static uint8_t *s_ui_data_snapshot;
static uint32_t s_ui_data_snapshot_sz;

#ifdef CATFISHOS_HOST_TEST
static uintptr_t s_host_user_start;
static uintptr_t s_host_user_end;
static uintptr_t s_host_user_data_start;
static uintptr_t s_host_user_data_end;
static uintptr_t s_host_user_bss_start;
static uintptr_t s_host_user_bss_end;
void mmu_host_set_user_range(uintptr_t start, uintptr_t end) {
    s_host_user_start = start;
    s_host_user_end = end;
}
void mmu_host_set_user_rw_ranges(uintptr_t d_start, uintptr_t d_end,
                                 uintptr_t b_start, uintptr_t b_end) {
    s_host_user_data_start = d_start;
    s_host_user_data_end = d_end;
    s_host_user_bss_start = b_start;
    s_host_user_bss_end = b_end;
}
static inline uintptr_t user_sec_start(void)  { return s_host_user_start; }
static inline uintptr_t user_sec_end(void)    { return s_host_user_end; }
static inline uintptr_t user_data_start(void) { return s_host_user_data_start; }
static inline uintptr_t user_data_end(void)   { return s_host_user_data_end; }
static inline uintptr_t user_bss_start(void)  { return s_host_user_bss_start; }
static inline uintptr_t user_bss_end(void)    { return s_host_user_bss_end; }
#else
extern const uint8_t __user_start__[];
extern const uint8_t __user_end__[];
extern uint8_t __user_data_start__[];
extern uint8_t __user_data_end__[];
extern uint8_t __user_bss_start__[];
extern uint8_t __user_bss_end__[];
static inline uintptr_t user_sec_start(void)  { return (uintptr_t)__user_start__; }
static inline uintptr_t user_sec_end(void)    { return (uintptr_t)__user_end__; }
static inline uintptr_t user_data_start(void) { return (uintptr_t)__user_data_start__; }
static inline uintptr_t user_data_end(void)   { return (uintptr_t)__user_data_end__; }
static inline uintptr_t user_bss_start(void)  { return (uintptr_t)__user_bss_start__; }
static inline uintptr_t user_bss_end(void)    { return (uintptr_t)__user_bss_end__; }
#endif

static inline int pa_in_range(uint32_t pa, uintptr_t start, uintptr_t end) {
    return (start < end && (uintptr_t)pa >= start && (uintptr_t)pa < end);
}

void mmu_build_tables(uint32_t l1[MMU_L1_ENTRIES],
                      uint32_t l2_mb0[MMU_L2_ENTRIES],
                      uint32_t l2_kern[MMU_KERNEL_WINDOW_MB * MMU_L2_ENTRIES],
                      uint32_t l2_kstack[MMU_L2_ENTRIES]) {
    if (l1 == NULL || l2_mb0 == NULL || l2_kern == NULL || l2_kstack == NULL) {
        return;
    }

    for (uint32_t i = 0U; i < MMU_L1_ENTRIES; i++) {
        l1[i] = 0U;
    }
    for (uint32_t p = 0U; p < MMU_L2_ENTRIES; p++) {
        l2_mb0[p] = 0U;
        l2_kstack[p] = 0U;
    }
    for (uint32_t mb = 0U; mb < MMU_KERNEL_WINDOW_MB; mb++) {
        uint32_t *tbl = &l2_kern[mb * MMU_L2_ENTRIES];
        uint32_t base_pa = 0x60000000U + (mb << 20);
        for (uint32_t p = 0U; p < MMU_L2_ENTRIES; p++) {
            uint32_t pa = base_pa + (p << 12);
            if (pa_in_range(pa, user_sec_start(), user_sec_end())) {
                tbl[p] = pa | MMU_L2_SMALL_USR_RO_WB;
            } else {
                tbl[p] = pa | MMU_L2_SMALL_SVC_WB;
            }
        }
        l1[0x600U + mb] = ((uint32_t)(uintptr_t)tbl & ~0x3FFU) | MMU_L1_COARSE_DOM0;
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

    /* Kernel SDRAM heap 0x60400000..0x63CFFFFF (57 MiB): WB cached, SVC-only. */
    for (uint32_t mb = 0x600U + MMU_KERNEL_WINDOW_MB; mb < 0x63DU; mb++) {
        l1[mb] = (mb << 20) | MMU_SECT_SVC_WB;
    }

    /* Guarded kernel stack window 0x63D00000..0x63DFFFFF via L2 (starts unmapped). */
    l1[0x63DU] = ((uint32_t)(uintptr_t)l2_kstack & ~0x3FFU) | MMU_L1_COARSE_DOM0;

    /* Uncached DMA aperture (0x63E00000) + open_psi staging (0x63F00000), SVC-only. */
    l1[0x63EU] = (0x63EU << 20) | MMU_SECT_SVC_UNCACHED;
    l1[0x63FU] = (0x63FU << 20) | MMU_SECT_SVC_UNCACHED;

    /* SoC MMIO space 0xE0000000..0xE8FFFFFF, SVC-only. */
    for (uint32_t mb = 0xE00U; mb <= 0xE8FU; mb++) {
        l1[mb] = (mb << 20) | MMU_SECT_SVC_UNCACHED;
    }

    /* High exception vector range (ITCM 0xFFFF0000..0xFFFF0FFF), SVC-only. */
    l1[0xFFFU] = (0xFFFU << 20) | MMU_SECT_SVC_UNCACHED;
}

int mmu_init(void) {
    mmu_build_tables(s_l1_table, s_l2_mb0, s_l2_kern, s_l2_kstack);
    cp15_drain_write_buffer();

    cp15_write_ttbcr(0U);
    cp15_write_ttbr0((uint32_t)(uintptr_t)s_l1_table);
    cp15_write_dacr(0x00000001U);

    cp15_inval_tlb();
    cp15_inval_icache();
    cp15_inval_dcache_all();
    cp15_inval_btac();
    cp15_drain_write_buffer();
    cp15_prefetch_flush();

    cp15_write_actlr(cp15_read_actlr() | 0x7U);

    uint32_t sctlr = cp15_read_c1();
    sctlr &= ~((1U << 23) | (1U << 9) | (1U << 8));
    sctlr |= (1U << 0) | (1U << 2) | (1U << 11) | (1U << 12);
    cp15_write_c1(sctlr);
    cp15_prefetch_flush();

    return (mmu_is_enabled() && mmu_dcache_enabled()) ? 0 : -1;
}

int mmu_ui_snapshot_data(void) {
    uintptr_t d_start = user_data_start();
    uintptr_t d_end = user_data_end();
    if (d_start >= d_end) {
        return 0;
    }
    uint32_t sz = (uint32_t)(d_end - d_start);
    if (s_ui_data_snapshot != NULL) {
        return 0;
    }
    s_ui_data_snapshot = (uint8_t *)kmalloc(sz);
    if (s_ui_data_snapshot == NULL) {
        return -1;
    }
    s_ui_data_snapshot_sz = sz;
    mm_copy(s_ui_data_snapshot, (const void *)d_start, sz);
    return 0;
}

void mmu_ui_reset_rw(void) {
    uintptr_t d_start = user_data_start();
    uintptr_t d_end = user_data_end();
    uintptr_t b_start = user_bss_start();
    uintptr_t b_end = user_bss_end();
    if (s_ui_data_snapshot != NULL && d_start < d_end &&
        s_ui_data_snapshot_sz == (uint32_t)(d_end - d_start)) {
        mm_copy((void *)d_start, s_ui_data_snapshot, s_ui_data_snapshot_sz);
        dcache_clean_range((const void *)d_start, s_ui_data_snapshot_sz);
    }
    if (b_start < b_end) {
        uint32_t bsz = (uint32_t)(b_end - b_start);
        mm_zero((void *)b_start, bsz);
        dcache_clean_range((const void *)b_start, bsz);
    }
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
        cp15_inval_btac();
        cp15_prefetch_flush();
    }
}

uint32_t mmu_kstack_map(uint32_t slot, uint32_t pages) {
    if (slot >= 32U || pages == 0U || pages > MMU_KSTACK_MAX_PAGES) {
        return 0U;
    }
    uint32_t base_idx = slot * (MMU_KSTACK_MAX_PAGES + 1U);
    uint32_t guard_va = MMU_KSTACK_BASE + (base_idx << 12);
    s_l2_kstack[base_idx] = 0U;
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
    uint32_t bsz = MMU_USER_PAGES * 4096U;
    as->l1 = (uint32_t *)kmalloc_aligned(MMU_L1_ENTRIES * sizeof(uint32_t), 16384U);
    as->l2 = (uint32_t *)kzalloc_aligned(MMU_L2_ENTRIES * sizeof(uint32_t), 1024U);
    /* Map 0x20001000.. (VA bit 12 = 1): shift +4096 from an 8 KiB-aligned
     * allocation so PA[12] == VA[12] == 1 (matches ARM1176 32 KiB VIPT color). */
    as->backing_alloc = (uint8_t *)kzalloc_aligned(bsz + 4096U, 8192U);
    as->backing = (as->backing_alloc != NULL) ? (as->backing_alloc + 4096U) : NULL;
    if (as->l1 == NULL || as->l2 == NULL || as->backing == NULL) {
        mmu_user_as_destroy(as);
        return -1;
    }

    mm_copy(as->l1, s_l1_table, sizeof(s_l1_table));
    for (uint32_t p = 0U; p < MMU_USER_PAGES; p++) {
        uint32_t pa = (uint32_t)(uintptr_t)(as->backing + (p << 12));
        as->l2[p + 1U] = pa | MMU_L2_SMALL_USR_RW_WB;
    }
    as->l1[MMU_USER_VA_BASE >> 20] =
        ((uint32_t)(uintptr_t)as->l2 & ~0x3FFU) | MMU_L1_COARSE_DOM0;
    as->backing_sz = bsz;
    as->user_va_end = MMU_USER_VA_END;
    as->ttbr0_pa = (uint32_t)(uintptr_t)as->l1;

    dcache_flush_range(as->backing, bsz);
    dcache_clean_range(as->l2, MMU_L2_ENTRIES * sizeof(uint32_t));
    dcache_clean_range(as->l1, MMU_L1_ENTRIES * sizeof(uint32_t));
    return 0;
}

int mmu_user_as_create_ui(struct mmu_user_as *as, void *fb_pa, uint32_t fb_bytes) {
    if (as == NULL) {
        return -1;
    }
    mm_zero(as, sizeof(*as));
    uint32_t bsz = MMU_UI_STACK_SIZE;
    uint32_t l2k_bytes = MMU_KERNEL_WINDOW_MB * MMU_L2_ENTRIES * sizeof(uint32_t);
    as->l1 = (uint32_t *)kmalloc_aligned(MMU_L1_ENTRIES * sizeof(uint32_t), 16384U);
    as->l2 = (uint32_t *)kzalloc_aligned(MMU_L2_ENTRIES * sizeof(uint32_t), 1024U);
    as->l2_kern = (uint32_t *)kmalloc_aligned(l2k_bytes, 1024U);
    /* Shift +4096 from 8 KiB-aligned base so PA[12] == VA[12] == 1 for
     * 0x20001000..0x20010FFF (ARM1176 32 KiB VIPT D-cache color match). */
    as->backing_alloc = (uint8_t *)kzalloc_aligned(bsz + 4096U, 8192U);
    as->backing = (as->backing_alloc != NULL) ? (as->backing_alloc + 4096U) : NULL;
    if (as->l1 == NULL || as->l2 == NULL || as->l2_kern == NULL || as->backing == NULL) {
        mmu_user_as_destroy(as);
        return -1;
    }

    mm_copy(as->l1, s_l1_table, sizeof(s_l1_table));
    mm_copy(as->l2_kern, s_l2_kern, l2k_bytes);

    /* Expose .user.data and .user.bss 1:1 (VA==PA, zero VIPT aliasing) as USR RW. */
    for (uint32_t mb = 0U; mb < MMU_KERNEL_WINDOW_MB; mb++) {
        uint32_t *tbl = &as->l2_kern[mb * MMU_L2_ENTRIES];
        uint32_t base_pa = 0x60000000U + (mb << 20);
        for (uint32_t p = 0U; p < MMU_L2_ENTRIES; p++) {
            uint32_t pa = base_pa + (p << 12);
            if (pa_in_range(pa, user_data_start(), user_data_end()) ||
                pa_in_range(pa, user_bss_start(), user_bss_end())) {
                tbl[p] = pa | MMU_L2_SMALL_USR_RW_WB;
            }
        }
        as->l1[0x600U + mb] = ((uint32_t)(uintptr_t)tbl & ~0x3FFU) | MMU_L1_COARSE_DOM0;
    }

    /* Map guarded 64 KiB USR32 stack at 0x20001000..0x20010FFF. */
    for (uint32_t p = 0U; p < MMU_UI_STACK_PAGES; p++) {
        uint32_t pa = (uint32_t)(uintptr_t)(as->backing + (p << 12));
        as->l2[p + 1U] = pa | MMU_L2_SMALL_USR_RW_WB;
    }
    as->l1[MMU_USER_VA_BASE >> 20] =
        ((uint32_t)(uintptr_t)as->l2 & ~0x3FFU) | MMU_L1_COARSE_DOM0;

    /* Map the LCD framebuffer 1:1 (VA==PA, AP=11) with 4 KiB page granularity
     * so adjacent kernel heap allocations stay AP=01 SVC-only. */
    if (fb_pa != NULL && fb_bytes > 0U) {
        if (((uintptr_t)fb_pa & 0xFFFU) != 0U || (fb_bytes & 0xFFFU) != 0U ||
            (uintptr_t)fb_pa > UINTPTR_MAX - (uintptr_t)fb_bytes) {
            mmu_user_as_destroy(as);
            return -1;
        }
        uintptr_t fb_start = (uintptr_t)fb_pa;
        uintptr_t fb_end = fb_start + (uintptr_t)fb_bytes;
        uint32_t mb_start = (uint32_t)(fb_start >> 20);
        uint32_t mb_end = (uint32_t)((fb_end - 1U) >> 20);
        if (mb_end < mb_start || (mb_end - mb_start) > 1U ||
            mb_start < 0x600U + MMU_KERNEL_WINDOW_MB || mb_end >= 0x63DU) {
            mmu_user_as_destroy(as);
            return -1;
        }
        uint32_t num_mb = (mb_end - mb_start) + 1U;
        for (uint32_t s = 0U; s < num_mb; s++) {
            uint32_t *tbl = (uint32_t *)kzalloc_aligned(MMU_L2_ENTRIES * sizeof(uint32_t), 1024U);
            if (tbl == NULL) {
                mmu_user_as_destroy(as);
                return -1;
            }
            as->l2_fb[s] = tbl;
            uint32_t mb = mb_start + s;
            uint32_t mb_base = mb << 20;
            for (uint32_t p = 0U; p < MMU_L2_ENTRIES; p++) {
                uint32_t pa = mb_base + (p << 12);
                if (pa >= fb_start && pa < fb_end) {
                    tbl[p] = pa | MMU_L2_SMALL_USR_RW_WB;
                } else {
                    tbl[p] = pa | MMU_L2_SMALL_SVC_WB;
                }
            }
            as->l1[mb] = ((uint32_t)(uintptr_t)tbl & ~0x3FFU) | MMU_L1_COARSE_DOM0;
            dcache_clean_range(tbl, MMU_L2_ENTRIES * sizeof(uint32_t));
        }
        as->fb_va = (uint32_t)fb_start;
        as->fb_end = (uint32_t)fb_end;
    }

    as->backing_sz = bsz;
    as->user_va_end = MMU_UI_STACK_TOP_VA;
    as->is_ui = 1U;
    as->ttbr0_pa = (uint32_t)(uintptr_t)as->l1;

    dcache_flush_range(as->backing, bsz);
    dcache_clean_range(as->l2_kern, l2k_bytes);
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
            dcache_flush_range((const void *)(uintptr_t)MMU_USER_STACK_BASE_VA,
                               as->backing_sz);
            mmu_switch_as((cur_ttbr0 == as->ttbr0_pa) ? k_ttbr0 : cur_ttbr0);
        }
        dcache_flush_range(as->backing, as->backing_sz);
    } else if (as->ttbr0_pa != 0U && cur_ttbr0 == as->ttbr0_pa) {
        mmu_switch_as(k_ttbr0);
    }
    irq_restore(flags);
    kfree(as->backing_alloc);
    kfree(as->l2_fb[0]);
    kfree(as->l2_fb[1]);
    kfree(as->l2_kern);
    kfree(as->l2);
    kfree(as->l1);
    mm_zero(as, sizeof(*as));
}

int mmu_validate_user_range_as(const struct mmu_user_as *as,
                               const void *ptr, uint32_t len, int write) {
    if (ptr == NULL || len == 0U) {
        return -1;
    }
    uintptr_t start = (uintptr_t)ptr;
    if (start > UINTPTR_MAX - (uintptr_t)len) {
        return -1;
    }
    uintptr_t end = start + (uintptr_t)len;
    uintptr_t stack_end = (as != NULL && as->user_va_end != 0U)
                          ? (uintptr_t)as->user_va_end
                          : (uintptr_t)MMU_USER_VA_END;
    if (start >= MMU_USER_STACK_BASE_VA && end <= stack_end) {
        return 0;
    }
    if (!write && user_sec_start() < user_sec_end() &&
        start >= user_sec_start() && end <= user_sec_end()) {
        return 0;
    }
    if (as != NULL && as->is_ui != 0U) {
        if (user_data_start() < user_data_end() &&
            start >= user_data_start() && end <= user_data_end()) {
            return 0;
        }
        if (user_bss_start() < user_bss_end() &&
            start >= user_bss_start() && end <= user_bss_end()) {
            return 0;
        }
        if (as->fb_va < as->fb_end &&
            start >= as->fb_va && end <= as->fb_end) {
            return 0;
        }
    }
    return -1;
}

int mmu_validate_user_range(const void *ptr, uint32_t len, int write) {
    return mmu_validate_user_range_as(NULL, ptr, len, write);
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
