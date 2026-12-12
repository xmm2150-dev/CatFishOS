/*
 * mm.c - SDRAM bump allocator and memory copy/zero helpers.
 */

#include "mm.h"
#include "irq.h"

extern uint8_t __heap_start__[];
extern uint8_t __heap_end__[];

static uintptr_t s_heap_cur;
static uintptr_t s_heap_end;

void mm_init(void) {
    s_heap_cur = (uintptr_t)__heap_start__;
    s_heap_end = (uintptr_t)__heap_end__;
}

void *kmalloc_aligned(size_t size, size_t align) {
    if (size == 0U) {
        return NULL;
    }
    if (align == 0U) {
        align = 8U;
    }
    /* Power-of-two alignment required. */
    if ((align & (align - 1U)) != 0U) {
        return NULL;
    }

    uint32_t flags = irq_save();
    uintptr_t mask = (uintptr_t)(align - 1U);
    if (s_heap_cur > UINTPTR_MAX - mask) {
        irq_restore(flags);
        return NULL;
    }
    uintptr_t aligned = (s_heap_cur + mask) & ~mask;
    if (size > (size_t)(s_heap_end - aligned) || aligned > s_heap_end) {
        irq_restore(flags);
        return NULL;
    }
    s_heap_cur = aligned + (uintptr_t)size;
    irq_restore(flags);
    return (void *)aligned;
}

void *kmalloc(size_t size) {
    return kmalloc_aligned(size, 8U);
}

void *kzalloc_aligned(size_t size, size_t align) {
    void *p = kmalloc_aligned(size, align);
    if (p != NULL) {
        mm_zero(p, size);
    }
    return p;
}

size_t mm_used_bytes(void) {
    return (size_t)(s_heap_cur - (uintptr_t)__heap_start__);
}

size_t mm_free_bytes(void) {
    return (size_t)(s_heap_end - s_heap_cur);
}

size_t mm_total_bytes(void) {
    return (size_t)(s_heap_end - (uintptr_t)__heap_start__);
}

void mm_zero(void *dst, size_t len) {
    uint8_t *d = (uint8_t *)dst;
    while (len != 0U && (((uintptr_t)d) & 3U) != 0U) {
        *d++ = 0U;
        len--;
    }
    uint32_t *dw = (uint32_t *)d;
    while (len >= 4U) {
        *dw++ = 0U;
        len -= 4U;
    }
    d = (uint8_t *)dw;
    while (len != 0U) {
        *d++ = 0U;
        len--;
    }
}

void mm_copy(void *dst, const void *src, size_t len) {
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    while (len != 0U) {
        *d++ = *s++;
        len--;
    }
}
