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

    printf("[PASS] test_mm (heap=%zuB, dma=%zuB)\n",
           mm_total_bytes(), mm_dma_total_bytes());
    return 0;
}
