/*
 * mm.h - simple SDRAM physical allocator and freestanding memory helpers.
 *
 * Manages [__heap_start__, __heap_end__] (0x60100000..0x63E00000, 61 MiB)
 * with D-cache off, making aligned allocations directly DMA-ready for
 * framebuffers and peripheral descriptors.  Persistent allocations only
 * (no kfree() yet).
 */
#ifndef CATFISHOS_MM_H
#define CATFISHOS_MM_H

#include <stddef.h>
#include <stdint.h>

void mm_init(void);

void *kmalloc(size_t size);
void *kmalloc_aligned(size_t size, size_t align);
void *kzalloc_aligned(size_t size, size_t align);

size_t mm_used_bytes(void);
size_t mm_free_bytes(void);
size_t mm_total_bytes(void);

void mm_zero(void *dst, size_t len);
void mm_copy(void *dst, const void *src, size_t len);

#endif /* CATFISHOS_MM_H */
