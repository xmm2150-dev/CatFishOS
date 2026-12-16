/*
 * test_mmu.c - Host unit tests for CatFishOS ARMv5 MMU tables & user range checks.
 */
#include "mmu.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>

extern void mmu_host_set_user_range(uintptr_t start, uintptr_t end);

void klogf(const char *fmt, ...) { (void)fmt; }

static uint32_t s_l1[MMU_L1_ENTRIES];
static uint32_t s_l2_mb0[MMU_L2_ENTRIES];
static uint32_t s_l2_mb600[MMU_L2_ENTRIES];
static uint32_t s_l2_kstack[MMU_L2_ENTRIES];

int main(void) {
    mmu_host_set_user_range(0x60020000U, 0x60022000U);
    mmu_build_tables(s_l1, s_l2_mb0, s_l2_mb600, s_l2_kstack);

    /* NULL guard 0x00000000..0x0007FFFF must stay unmapped */
    for (uint32_t p = 0U; p < 0x80U; p++) {
        assert(s_l2_mb0[p] == 0U);
    }
    /* SYSRAM 0x00080000..0x000BFFFF must be SVC-only uncached */
    for (uint32_t p = 0x80U; p < 0xC0U; p++) {
        assert(s_l2_mb0[p] == ((p << 12) | MMU_L2_SMALL_SVC_UNCACHED));
    }

    /* .user window AP=10 USR RO, kernel pages AP=01 SVC RW */
    assert((s_l2_mb600[0] & 0xFFFU) == MMU_L2_SMALL_SVC_WB);
    assert((s_l2_mb600[0x20] & 0xFFFU) == MMU_L2_SMALL_USR_RO_WB);
    assert((s_l2_mb600[0x21] & 0xFFFU) == MMU_L2_SMALL_USR_RO_WB);
    assert((s_l2_mb600[0x22] & 0xFFFU) == MMU_L2_SMALL_SVC_WB);

    /* Heap WB cached SVC-only; DMA uncached SVC-only; MMIO uncached SVC-only */
    assert(s_l1[0x601U] == ((0x601U << 20) | MMU_SECT_SVC_WB));
    assert(s_l1[0x63EU] == ((0x63EU << 20) | MMU_SECT_SVC_UNCACHED));
    assert(s_l1[0xE00U] == ((0xE00U << 20) | MMU_SECT_SVC_UNCACHED));
    assert(s_l1[0xFFFU] == ((0xFFFU << 20) | MMU_SECT_SVC_UNCACHED));

    /* Guarded kstack starts completely unmapped */
    for (uint32_t p = 0U; p < MMU_L2_ENTRIES; p++) {
        assert(s_l2_kstack[p] == 0U);
    }

    /* User pointer validation */
    assert(mmu_validate_user_range((const void *)(uintptr_t)MMU_USER_STACK_BASE_VA, 64U, 1) == 0);
    assert(mmu_validate_user_range((const void *)(uintptr_t)MMU_USER_STACK_GUARD_VA, 64U, 1) != 0);
    assert(mmu_validate_user_range((const void *)(uintptr_t)0x60020000U, 64U, 0) == 0);
    assert(mmu_validate_user_range((const void *)(uintptr_t)0x60020000U, 64U, 1) != 0);
    assert(mmu_validate_user_range((const void *)(uintptr_t)0xE0400000U, 4U, 0) != 0);
    assert(mmu_validate_user_range((const void *)(uintptr_t)0x20003FF0U, 32U, 1) != 0);

    printf("[PASS] test_mmu\n");
    return 0;
}
