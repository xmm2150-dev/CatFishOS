/*
 * mm.h - SDRAM physical heap (with kfree/coalescing) and uncached DMA pool.
 *
 * Main heap: [__heap_start__, __heap_end__] (0x60100000..0x63D00000, 60 MiB,
 * Write-Back cached 0xC1E once mmu_init() runs).
 * DMA pool:  [MMU_DMA_UNCACHED_BASE, +1 MiB) (0x63E00000..0x63EFFFFF,
 * non-cacheable 0xC12), suitable for zero-maintenance DMA descriptors and
 * buffers (LCD DBI DMA, USB, etc.).
 */
#ifndef CATFISHOS_MM_H
#define CATFISHOS_MM_H

#include <stddef.h>
#include <stdint.h>

void mm_init(void);

#ifdef CATFISHOS_HOST_TEST
/* Bind custom backing regions when running allocator tests on the host. */
void mm_init_regions(void *heap_base, size_t heap_bytes,
                     void *dma_base, size_t dma_bytes);
#endif

void *kmalloc(size_t size);
void *kmalloc_aligned(size_t size, size_t align);
void *kzalloc_aligned(size_t size, size_t align);
void *krealloc(void *ptr, size_t new_size);
void  kfree(void *ptr);

/* Non-cacheable DMA pool allocations (0x63E00000..0x63EFFFFF, align >= 32). */
void *kmalloc_dma(size_t size, size_t align);
void *kzalloc_dma(size_t size, size_t align);
void  kfree_dma(void *ptr);

size_t mm_used_bytes(void);
size_t mm_free_bytes(void);
size_t mm_total_bytes(void);
uint32_t mm_alloc_count(void);

size_t mm_dma_used_bytes(void);
size_t mm_dma_free_bytes(void);
size_t mm_dma_total_bytes(void);

void mm_zero(void *dst, size_t len);
void mm_copy(void *dst, const void *src, size_t len);

#endif /* CATFISHOS_MM_H */
