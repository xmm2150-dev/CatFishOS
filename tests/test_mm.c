/*
 * test_mm.c - Host unit tests for CatFishOS coalescing allocator (mm.c).
 */
#include "mm.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static uint8_t g_heap[256U * 1024U] __attribute__((aligned(4096)));
static uint8_t g_dma[64U * 1024U]   __attribute__((aligned(4096)));

void klogf(const char *fmt, ...) {
    (void)fmt;
}

int main(void) {
    mm_init_regions(g_heap, sizeof(g_heap), g_dma, sizeof(g_dma));
    assert(mm_total_bytes() > 200U * 1024U);
    assert(mm_alloc_count() == 0U);
    assert(mm_used_bytes() == 0U);

    /* Basic alloc + zero + aligned alloc */
    void *a = kmalloc(100U);
    void *b = kmalloc_aligned(1024U, 1024U);
    void *c = kzalloc_aligned(512U, 64U);
    assert(a != NULL && b != NULL && c != NULL);
    assert(((uintptr_t)b & 1023U) == 0U);
    assert(((uintptr_t)c & 63U) == 0U);
    for (size_t i = 0U; i < 512U; i++) {
        assert(((const uint8_t *)c)[i] == 0U);
    }
    assert(mm_alloc_count() == 3U);

    /* krealloc grow and shrink */
    memset(a, 0xA5, 100U);
    void *a2 = krealloc(a, 4096U);
    assert(a2 != NULL);
    for (size_t i = 0U; i < 100U; i++) {
        assert(((const uint8_t *)a2)[i] == 0xA5U);
    }
    a2 = krealloc(a2, 32U);
    assert(a2 != NULL);
    for (size_t i = 0U; i < 32U; i++) {
        assert(((const uint8_t *)a2)[i] == 0xA5U);
    }

    /* kfree coalescing: after freeing all blocks, full heap must be contiguous */
    kfree(b);
    kfree(a2);
    kfree(c);
    assert(mm_alloc_count() == 0U);
    assert(mm_used_bytes() == 0U);
    assert(mm_free_bytes() == mm_total_bytes());

    void *big = kmalloc_aligned(mm_total_bytes() - 128U, 32U);
    assert(big != NULL);
    kfree(big);
    assert(mm_alloc_count() == 0U);

    /* DMA pool */
    void *d1 = kzalloc_dma(4096U, 64U);
    void *d2 = kmalloc_dma(2048U, 32U);
    assert(d1 != NULL && d2 != NULL);
    assert(((uintptr_t)d1 & 63U) == 0U);
    assert(mm_dma_used_bytes() > 0U);
    kfree_dma(d1);
    kfree_dma(d2);
    assert(mm_dma_used_bytes() == 0U);
    assert(mm_dma_free_bytes() == mm_dma_total_bytes());

    /* Exhaustive aligned/unaligned mm_copy & mm_zero with guard sentinels */
    static uint8_t src_buf[96] __attribute__((aligned(16)));
    static uint8_t dst_buf[96] __attribute__((aligned(16)));
    for (size_t i = 0U; i < sizeof(src_buf); i++) {
        src_buf[i] = (uint8_t)(0x31U + i * 7U);
    }
    for (size_t d_off = 0U; d_off < 4U; d_off++) {
        for (size_t s_off = 0U; s_off < 4U; s_off++) {
            for (size_t len = 0U; len <= 67U; len++) {
                memset(dst_buf, 0xCC, sizeof(dst_buf));
                mm_copy(dst_buf + 8U + d_off, src_buf + 8U + s_off, len);
                for (size_t i = 0U; i < 8U + d_off; i++) {
                    assert(dst_buf[i] == 0xCCU);
                }
                for (size_t i = 0U; i < len; i++) {
                    assert(dst_buf[8U + d_off + i] == src_buf[8U + s_off + i]);
                }
                for (size_t i = 8U + d_off + len; i < sizeof(dst_buf); i++) {
                    assert(dst_buf[i] == 0xCCU);
                }
                mm_zero(dst_buf + 8U + d_off, len);
                for (size_t i = 0U; i < 8U + d_off; i++) {
                    assert(dst_buf[i] == 0xCCU);
                }
                for (size_t i = 0U; i < len; i++) {
                    assert(dst_buf[8U + d_off + i] == 0U);
                }
                for (size_t i = 8U + d_off + len; i < sizeof(dst_buf); i++) {
                    assert(dst_buf[i] == 0xCCU);
                }
            }
        }
    }

    printf("[PASS] test_mm (heap=%zuB, dma=%zuB)\n",
           mm_total_bytes(), mm_dma_total_bytes());
    return 0;
}
