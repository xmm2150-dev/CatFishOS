/*
 * test_mmu.c - Host unit tests for CatFishOS ARMv5 MMU tables & user range checks.
 */
#include "mm.h"
#include "mmu.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>

extern void mmu_host_set_user_range(uintptr_t start, uintptr_t end);
extern void mmu_host_set_user_rw_ranges(uintptr_t d_start, uintptr_t d_end,
                                        uintptr_t b_start, uintptr_t b_end);

void klogf(const char *fmt, ...) { (void)fmt; }

static uint32_t s_l1[MMU_L1_ENTRIES];
static uint32_t s_l2_mb0[MMU_L2_ENTRIES];
static uint32_t s_l2_kern[MMU_KERNEL_WINDOW_MB * MMU_L2_ENTRIES];
static uint32_t s_l2_kstack[MMU_L2_ENTRIES];

int main(void) {
    mmu_host_set_user_range(0x60020000U, 0x60022000U);
    mmu_host_set_user_rw_ranges(0x60100000U, 0x60102000U,
                                0x60110000U, 0x60190000U);
    mmu_build_tables(s_l1, s_l2_mb0, s_l2_kern, s_l2_kstack);

    /* NULL guard 0x00000000..0x0007FFFF must stay unmapped */
    for (uint32_t p = 0U; p < 0x80U; p++) {
        assert(s_l2_mb0[p] == 0U);
    }
    /* SYSRAM 0x00080000..0x000BFFFF must be SVC-only uncached */
    for (uint32_t p = 0x80U; p < 0xC0U; p++) {
        assert(s_l2_mb0[p] == ((p << 12) | MMU_L2_SMALL_SVC_UNCACHED));
    }

    /* .user window AP=10 USR RO, kernel pages AP=01 SVC RW */
    assert((s_l2_kern[0] & 0xFFFU) == MMU_L2_SMALL_SVC_WB);
    assert((s_l2_kern[0x20] & 0xFFFU) == MMU_L2_SMALL_USR_RO_WB);
    assert((s_l2_kern[0x21] & 0xFFFU) == MMU_L2_SMALL_USR_RO_WB);
    assert((s_l2_kern[0x22] & 0xFFFU) == MMU_L2_SMALL_SVC_WB);

    /* .user.data/.user.bss stay AP=01 in default kernel tables */
    assert((s_l2_kern[MMU_L2_ENTRIES + 0x00] & 0xFFFU) == MMU_L2_SMALL_SVC_WB);
    assert((s_l2_kern[MMU_L2_ENTRIES + 0x10] & 0xFFFU) == MMU_L2_SMALL_SVC_WB);

    /* Heap WB cached SVC-only; DMA uncached SVC-only; MMIO uncached SVC-only */
    assert(s_l1[0x604U] == ((0x604U << 20) | MMU_SECT_SVC_WB));
    assert(s_l1[0x63EU] == ((0x63EU << 20) | MMU_SECT_SVC_UNCACHED));
    assert(s_l1[0xE00U] == ((0xE00U << 20) | MMU_SECT_SVC_UNCACHED));
    assert(s_l1[0xFFFU] == ((0xFFFU << 20) | MMU_SECT_SVC_UNCACHED));

    /* Guarded kstack starts completely unmapped */
    for (uint32_t p = 0U; p < MMU_L2_ENTRIES; p++) {
        assert(s_l2_kstack[p] == 0U);
    }

    /* Regular user pointer validation */
    assert(mmu_validate_user_range((const void *)(uintptr_t)MMU_USER_STACK_BASE_VA, 64U, 1) == 0);
    assert(mmu_validate_user_range((const void *)(uintptr_t)MMU_USER_STACK_GUARD_VA, 64U, 1) != 0);
    assert(mmu_validate_user_range((const void *)(uintptr_t)0x60020000U, 64U, 0) == 0);
    assert(mmu_validate_user_range((const void *)(uintptr_t)0x60020000U, 64U, 1) != 0);
    assert(mmu_validate_user_range((const void *)(uintptr_t)0x60100000U, 64U, 1) != 0);
    assert(mmu_validate_user_range((const void *)(uintptr_t)0xE0400000U, 4U, 0) != 0);
    assert(mmu_validate_user_range((const void *)(uintptr_t)0x20003FF0U, 32U, 1) != 0);

    /* UI user AS allows .user.data, .user.bss, expanded stack, and framebuffer */
    struct mmu_user_as ui_as;
    ui_as.user_va_end = MMU_UI_STACK_TOP_VA;
    ui_as.is_ui = 1U;
    ui_as.fb_va = 0x60500000U;
    ui_as.fb_end = 0x60526000U;
    assert(mmu_validate_user_range_as(&ui_as, (const void *)(uintptr_t)0x2000F000U, 64U, 1) == 0);
    assert(mmu_validate_user_range_as(&ui_as, (const void *)(uintptr_t)0x60100000U, 64U, 1) == 0);
    assert(mmu_validate_user_range_as(&ui_as, (const void *)(uintptr_t)0x60120000U, 64U, 1) == 0);
    assert(mmu_validate_user_range_as(&ui_as, (const void *)(uintptr_t)0x60500000U, 1024U, 1) == 0);
    assert(mmu_validate_user_range_as(&ui_as, (const void *)(uintptr_t)0x60526000U, 4U, 1) != 0);

    /* Unaligned framebuffer PA/size must be rejected by mmu_user_as_create_ui */
    static uint8_t test_heap[512U * 1024U] __attribute__((aligned(16384)));
    static uint8_t test_dma[4096U] __attribute__((aligned(4096)));
    mm_init_regions(test_heap, sizeof(test_heap), test_dma, sizeof(test_dma));
    struct mmu_user_as bad_as;
    assert(mmu_user_as_create_ui(&bad_as, (void *)(uintptr_t)0x60500020U, 0x26000U) != 0);
    assert(mmu_user_as_create_ui(&bad_as, (void *)(uintptr_t)0x60500000U, 0x25800U) != 0);

    /* Cross-1MiB framebuffer mapping uses 2 L2 tables and matches VIPT color bit 12. */
    struct mmu_user_as span_as;
    assert(mmu_user_as_create_ui(&span_as, (void *)(uintptr_t)0x605F0000U, 0x26000U) == 0);
    assert(span_as.l2_fb[0] != NULL && span_as.l2_fb[1] != NULL);
    assert((span_as.l2_fb[0][0xEFU] & 0xFFFU) == MMU_L2_SMALL_SVC_WB);
    assert((span_as.l2_fb[0][0xF0U] & 0xFFFU) == MMU_L2_SMALL_USR_RW_WB);
    assert((span_as.l2_fb[0][0xFFU] & 0xFFFU) == MMU_L2_SMALL_USR_RW_WB);
    assert((span_as.l2_fb[1][0x00U] & 0xFFFU) == MMU_L2_SMALL_USR_RW_WB);
    assert((span_as.l2_fb[1][0x15U] & 0xFFFU) == MMU_L2_SMALL_USR_RW_WB);
    assert((span_as.l2_fb[1][0x16U] & 0xFFFU) == MMU_L2_SMALL_SVC_WB);
    assert((((uintptr_t)span_as.backing ^ MMU_USER_STACK_BASE_VA) & 0x1000U) == 0U);
    mmu_user_as_destroy(&span_as);

    struct mmu_user_as reg_as;
    assert(mmu_user_as_create(&reg_as) == 0);
    assert((((uintptr_t)reg_as.backing ^ MMU_USER_STACK_BASE_VA) & 0x1000U) == 0U);
    mmu_user_as_destroy(&reg_as);

    printf("[PASS] test_mmu\n");
    return 0;
}
