/*
 * mm.c - First-fit coalescing allocator for main SDRAM heap and DMA aperture.
 *
 * Supports arbitrary power-of-two alignments in kmalloc_aligned() /
 * kmalloc_dma() by splitting any alignment gap into a preceding FREE block,
 * so the block header always sits immediately before the returned pointer at
 * (uintptr_t)ptr - sizeof(struct mm_block).  kfree() merges adjacent FREE
 * neighbors in O(1) via physical prev/next links.
 */

#include "mm.h"
#include "irq.h"
#include "log.h"
#include "mmio.h"
#include "mmu.h"

#define MM_MAGIC_FREE  0x46524545U /* "FREE" */
#define MM_MAGIC_USED  0x55534544U /* "USED" */
#define MM_MIN_ALIGN   16U
#define MM_MIN_SPLIT   (sizeof(struct mm_block) + MM_MIN_ALIGN)

struct mm_block {
    uint32_t         magic;
    uint32_t         size; /* total bytes including this header */
    struct mm_block *prev;
    struct mm_block *next;
} __attribute__((aligned(16)));

_Static_assert((sizeof(struct mm_block) % MM_MIN_ALIGN) == 0U,
               "mm_block header must preserve 16-byte payload alignment");

struct mm_arena {
    uintptr_t        start;
    uintptr_t        end;
    struct mm_block *head;
    size_t           total_bytes;
    size_t           used_bytes;
    uint32_t         alloc_count;
};

#ifndef CATFISHOS_HOST_TEST
extern uint8_t __heap_start__[];
extern uint8_t __heap_end__[];
#endif

static struct mm_arena s_heap;
static struct mm_arena s_dma;

static void arena_setup(struct mm_arena *a, uintptr_t base, size_t bytes) {
    uintptr_t aligned_base = (base + (MM_MIN_ALIGN - 1U)) & ~(uintptr_t)(MM_MIN_ALIGN - 1U);
    size_t trim = (size_t)(aligned_base - base);
    if (bytes <= trim + sizeof(struct mm_block) + MM_MIN_ALIGN) {
        a->start = 0U;
        a->end = 0U;
        a->head = NULL;
        a->total_bytes = 0U;
        a->used_bytes = 0U;
        a->alloc_count = 0U;
        return;
    }
    size_t usable = (bytes - trim) & ~(size_t)(MM_MIN_ALIGN - 1U);
    struct mm_block *root = (struct mm_block *)aligned_base;
    root->magic = MM_MAGIC_FREE;
    root->size = (uint32_t)usable;
    root->prev = NULL;
    root->next = NULL;

    a->start = aligned_base;
    a->end = aligned_base + usable;
    a->head = root;
    a->total_bytes = usable;
    a->used_bytes = 0U;
    a->alloc_count = 0U;
}

static size_t align_up_16(size_t n) {
    if (n > SIZE_MAX - (MM_MIN_ALIGN - 1U)) {
        return 0U;
    }
    return (n + (MM_MIN_ALIGN - 1U)) & ~(size_t)(MM_MIN_ALIGN - 1U);
}

static void *arena_alloc(struct mm_arena *a, size_t size, size_t align) {
    if (a->head == NULL || size == 0U) {
        return NULL;
    }
    if (align == 0U) {
        align = MM_MIN_ALIGN;
    }
    if ((align & (align - 1U)) != 0U) {
        return NULL;
    }
    if (align < MM_MIN_ALIGN) {
        align = MM_MIN_ALIGN;
    }

    size_t req = align_up_16(size);
    if (req == 0U || req > UINT32_MAX - sizeof(struct mm_block)) {
        return NULL;
    }

    uintptr_t mask = (uintptr_t)(align - 1U);
    uint32_t flags = irq_save();

    for (struct mm_block *b = a->head; b != NULL; b = b->next) {
        if (b->magic != MM_MAGIC_FREE) {
            if (b->magic != MM_MAGIC_USED) {
                irq_restore(flags);
                klog_err("[MM] corrupt block header at %x\n", (unsigned)(uintptr_t)b);
                return NULL;
            }
            continue;
        }

        uintptr_t b_addr = (uintptr_t)b;
        uintptr_t min_pay = b_addr + sizeof(struct mm_block);
        if (min_pay > UINTPTR_MAX - mask) {
            continue;
        }
        uintptr_t pay = (min_pay + mask) & ~mask;
        if (pay != min_pay && (pay - min_pay) < sizeof(struct mm_block)) {
            /* Ensure any alignment prefix is large enough for a valid FREE header. */
            if (min_pay > UINTPTR_MAX - sizeof(struct mm_block) - mask) {
                continue;
            }
            pay = (min_pay + sizeof(struct mm_block) + mask) & ~mask;
        }

        size_t hdr_offset = (size_t)(pay - b_addr);
        if (hdr_offset > b->size || req > (size_t)b->size - hdr_offset) {
            continue;
        }

        if (pay > min_pay) {
            uint32_t prefix_sz = (uint32_t)((pay - sizeof(struct mm_block)) - b_addr);
            struct mm_block *aligned_blk = (struct mm_block *)(b_addr + prefix_sz);
            aligned_blk->magic = MM_MAGIC_FREE;
            aligned_blk->size = b->size - prefix_sz;
            aligned_blk->prev = b;
            aligned_blk->next = b->next;
            if (b->next != NULL) {
                b->next->prev = aligned_blk;
            }
            b->size = prefix_sz;
            b->next = aligned_blk;
            b = aligned_blk;
        }

        uint32_t used_sz = (uint32_t)(sizeof(struct mm_block) + req);
        if (b->size >= used_sz + MM_MIN_SPLIT) {
            struct mm_block *tail = (struct mm_block *)((uintptr_t)b + used_sz);
            tail->magic = MM_MAGIC_FREE;
            tail->size = b->size - used_sz;
            tail->prev = b;
            tail->next = b->next;
            if (b->next != NULL) {
                b->next->prev = tail;
            }
            b->size = used_sz;
            b->next = tail;
        }

        b->magic = MM_MAGIC_USED;
        a->used_bytes += b->size;
        a->alloc_count++;
        irq_restore(flags);
        return (void *)((uintptr_t)b + sizeof(struct mm_block));
    }

    irq_restore(flags);
    return NULL;
}

static int arena_contains(const struct mm_arena *a, const void *ptr) {
    uintptr_t p = (uintptr_t)ptr;
    return (a->head != NULL &&
            p >= a->start + sizeof(struct mm_block) &&
            p < a->end) ? 1 : 0;
}

static int arena_free(struct mm_arena *a, void *ptr) {
    if (ptr == NULL) {
        return 0;
    }
    uintptr_t p = (uintptr_t)ptr;
    if (!arena_contains(a, ptr) || (p & (MM_MIN_ALIGN - 1U)) != 0U) {
        return -1;
    }

    uint32_t flags = irq_save();
    struct mm_block *b = (struct mm_block *)(p - sizeof(struct mm_block));
    if (b->magic != MM_MAGIC_USED || b->size < sizeof(struct mm_block) ||
        (b->size & (MM_MIN_ALIGN - 1U)) != 0U ||
        (uintptr_t)b + b->size > a->end ||
        (b->next != NULL && ((uintptr_t)b->next < a->start || (uintptr_t)b->next >= a->end ||
                             b->next->prev != b)) ||
        (b->prev != NULL && ((uintptr_t)b->prev < a->start || (uintptr_t)b->prev >= a->end ||
                             b->prev->next != b))) {
        irq_restore(flags);
        klog_err("[MM] invalid/double kfree at %x\n", (unsigned)p);
        return -1;
    }

    b->magic = MM_MAGIC_FREE;
    a->used_bytes -= b->size;
    a->alloc_count--;

    /* Coalesce with next physical block if free. */
    if (b->next != NULL && b->next->magic == MM_MAGIC_FREE) {
        struct mm_block *nxt = b->next;
        b->size += nxt->size;
        b->next = nxt->next;
        if (nxt->next != NULL) {
            nxt->next->prev = b;
        }
        nxt->magic = 0U;
    }

    /* Coalesce with previous physical block if free. */
    if (b->prev != NULL && b->prev->magic == MM_MAGIC_FREE) {
        struct mm_block *prv = b->prev;
        prv->size += b->size;
        prv->next = b->next;
        if (b->next != NULL) {
            b->next->prev = prv;
        }
        b->magic = 0U;
    }

    irq_restore(flags);
    return 0;
}

#ifdef CATFISHOS_HOST_TEST
void mm_init_regions(void *heap_base, size_t heap_bytes,
                     void *dma_base, size_t dma_bytes) {
    arena_setup(&s_heap, (uintptr_t)heap_base, heap_bytes);
    arena_setup(&s_dma, (uintptr_t)dma_base, dma_bytes);
}
#endif

void mm_init(void) {
#ifndef CATFISHOS_HOST_TEST
    arena_setup(&s_heap, (uintptr_t)__heap_start__,
                (size_t)(__heap_end__ - __heap_start__));
    arena_setup(&s_dma, (uintptr_t)MMU_DMA_UNCACHED_BASE,
                (size_t)MMU_DMA_UNCACHED_SIZE);
#endif
}

void *kmalloc_aligned(size_t size, size_t align) {
    return arena_alloc(&s_heap, size, align);
}

void *kmalloc(size_t size) {
    return arena_alloc(&s_heap, size, MM_MIN_ALIGN);
}

void *kzalloc_aligned(size_t size, size_t align) {
    void *p = kmalloc_aligned(size, align);
    if (p != NULL) {
        mm_zero(p, size);
    }
    return p;
}

void kfree(void *ptr) {
    if (ptr == NULL) {
        return;
    }
    if (arena_contains(&s_heap, ptr)) {
        (void)arena_free(&s_heap, ptr);
    } else if (arena_contains(&s_dma, ptr)) {
        (void)arena_free(&s_dma, ptr);
    } else {
        klog_err("[MM] kfree outside arenas: %x\n", (unsigned)(uintptr_t)ptr);
    }
}

void *krealloc(void *ptr, size_t new_size) {
    if (ptr == NULL) {
        return kmalloc(new_size);
    }
    if (new_size == 0U) {
        kfree(ptr);
        return NULL;
    }

    struct mm_arena *a = arena_contains(&s_heap, ptr) ? &s_heap :
                         arena_contains(&s_dma, ptr) ? &s_dma : NULL;
    if (a == NULL || ((uintptr_t)ptr & (MM_MIN_ALIGN - 1U)) != 0U) {
        return NULL;
    }

    uint32_t flags = irq_save();
    struct mm_block *b = (struct mm_block *)((uintptr_t)ptr - sizeof(struct mm_block));
    if (b->magic != MM_MAGIC_USED || b->size < sizeof(struct mm_block) ||
        (b->size & (MM_MIN_ALIGN - 1U)) != 0U ||
        (uintptr_t)b + b->size > a->end) {
        irq_restore(flags);
        return NULL;
    }
    size_t old_cap = (size_t)b->size - sizeof(struct mm_block);
    irq_restore(flags);

    if (new_size <= old_cap) {
        return ptr;
    }

    void *np = (a == &s_dma) ? kmalloc_dma(new_size, DCACHE_LINE_BYTES) : kmalloc(new_size);
    if (np == NULL) {
        return NULL;
    }
    mm_copy(np, ptr, old_cap);
    (void)arena_free(a, ptr);
    return np;
}

void *kmalloc_dma(size_t size, size_t align) {
    if (align < DCACHE_LINE_BYTES) {
        align = DCACHE_LINE_BYTES;
    }
    return arena_alloc(&s_dma, size, align);
}

void *kzalloc_dma(size_t size, size_t align) {
    void *p = kmalloc_dma(size, align);
    if (p != NULL) {
        mm_zero(p, size);
    }
    return p;
}

void kfree_dma(void *ptr) {
    if (ptr != NULL) {
        (void)arena_free(&s_dma, ptr);
    }
}

size_t mm_used_bytes(void) {
    return s_heap.used_bytes;
}

size_t mm_free_bytes(void) {
    return s_heap.total_bytes - s_heap.used_bytes;
}

size_t mm_total_bytes(void) {
    return s_heap.total_bytes;
}

uint32_t mm_alloc_count(void) {
    return s_heap.alloc_count;
}

size_t mm_dma_used_bytes(void) {
    return s_dma.used_bytes;
}

size_t mm_dma_free_bytes(void) {
    return s_dma.total_bytes - s_dma.used_bytes;
}

size_t mm_dma_total_bytes(void) {
    return s_dma.total_bytes;
}

#if defined(__clang__)
#define MM_NO_BUILTIN __attribute__((no_builtin("memset", "memcpy", "memmove")))
#else
#define MM_NO_BUILTIN
#pragma GCC push_options
#pragma GCC optimize("no-tree-loop-distribute-patterns")
#endif
#ifndef CATFISHOS_HOST_TEST
#define USER_MEM_TEXT __attribute__((section(".user.text.mem"), used, noinline))
#else
#define USER_MEM_TEXT
#endif

static USER_MEM_TEXT MM_NO_BUILTIN void mm_fill_bytes(void *dst, uint8_t v, size_t len) {
    uint8_t *d = (uint8_t *)dst;
    while (len != 0U && (((uintptr_t)d) & 3U) != 0U) {
        *d++ = v;
        len--;
    }
    if (len >= 4U) {
        uint32_t w = (uint32_t)v * 0x01010101U;
        uint32_t *dw = (uint32_t *)d;
        while (len >= 16U) {
            dw[0] = w;
            dw[1] = w;
            dw[2] = w;
            dw[3] = w;
            dw += 4;
            len -= 16U;
        }
        while (len >= 4U) {
            *dw++ = w;
            len -= 4U;
        }
        d = (uint8_t *)dw;
    }
    while (len != 0U) {
        *d++ = v;
        len--;
    }
}

static USER_MEM_TEXT MM_NO_BUILTIN void mm_copy_fwd(void *dst, const void *src, size_t len) {
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    if (len >= 4U && ((((uintptr_t)d) ^ ((uintptr_t)s)) & 3U) == 0U) {
        while (len != 0U && (((uintptr_t)d) & 3U) != 0U) {
            *d++ = *s++;
            len--;
        }
        uint32_t *dw = (uint32_t *)d;
        const uint32_t *sw = (const uint32_t *)s;
        while (len >= 16U) {
            dw[0] = sw[0];
            dw[1] = sw[1];
            dw[2] = sw[2];
            dw[3] = sw[3];
            dw += 4;
            sw += 4;
            len -= 16U;
        }
        while (len >= 4U) {
            *dw++ = *sw++;
            len -= 4U;
        }
        d = (uint8_t *)dw;
        s = (const uint8_t *)sw;
    }
    while (len != 0U) {
        *d++ = *s++;
        len--;
    }
}

void mm_zero(void *dst, size_t len) {
    mm_fill_bytes(dst, 0U, len);
}

void mm_copy(void *dst, const void *src, size_t len) {
    mm_copy_fwd(dst, src, len);
}

#ifndef CATFISHOS_HOST_TEST
USER_MEM_TEXT MM_NO_BUILTIN void *memset(void *dst, int c, size_t len) {
    mm_fill_bytes(dst, (uint8_t)c, len);
    return dst;
}

USER_MEM_TEXT MM_NO_BUILTIN void *memcpy(void *dst, const void *src, size_t len) {
    mm_copy_fwd(dst, src, len);
    return dst;
}

USER_MEM_TEXT MM_NO_BUILTIN void *memmove(void *dst, const void *src, size_t len) {
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    if (d == s || len == 0U) {
        return dst;
    }
    if ((uintptr_t)d < (uintptr_t)s || ((uintptr_t)d - (uintptr_t)s) >= len) {
        mm_copy_fwd(dst, src, len);
    } else {
        d += len;
        s += len;
        if (len >= 4U && ((((uintptr_t)d) ^ ((uintptr_t)s)) & 3U) == 0U) {
            while (len != 0U && (((uintptr_t)d) & 3U) != 0U) {
                *--d = *--s;
                len--;
            }
            uint32_t *dw = (uint32_t *)d;
            const uint32_t *sw = (const uint32_t *)s;
            while (len >= 4U) {
                *--dw = *--sw;
                len -= 4U;
            }
            d = (uint8_t *)dw;
            s = (const uint8_t *)sw;
        }
        while (len != 0U) {
            *--d = *--s;
            len--;
        }
    }
    return dst;
}

#if defined(__clang__)
/* AEABI memory/unaligned shims emitted by Clang/LLVM under arm-none-eabi.
 * Placed in .user.text.mem so USR32 code can call them safely. */
USER_MEM_TEXT void __aeabi_memcpy(void *dst, const void *src, size_t n) {
    mm_copy_fwd(dst, src, n);
}
USER_MEM_TEXT void __aeabi_memcpy4(void *dst, const void *src, size_t n) {
    mm_copy_fwd(dst, src, n);
}
USER_MEM_TEXT void __aeabi_memcpy8(void *dst, const void *src, size_t n) {
    mm_copy_fwd(dst, src, n);
}
USER_MEM_TEXT void __aeabi_memclr4(void *dst, size_t n) {
    mm_fill_bytes(dst, 0U, n);
}
USER_MEM_TEXT void __aeabi_memclr8(void *dst, size_t n) {
    mm_fill_bytes(dst, 0U, n);
}
USER_MEM_TEXT uint32_t __aeabi_uread4(const void *src) {
    uint32_t v;
    mm_copy_fwd(&v, src, 4U);
    return v;
}
USER_MEM_TEXT uint32_t __aeabi_uwrite4(uint32_t val, void *dst) {
    mm_copy_fwd(dst, &val, 4U);
    return val;
}
USER_MEM_TEXT uint64_t __aeabi_uread8(const void *src) {
    uint64_t v;
    mm_copy_fwd(&v, src, 8U);
    return v;
}
USER_MEM_TEXT uint64_t __aeabi_uwrite8(uint64_t val, void *dst) {
    mm_copy_fwd(dst, &val, 8U);
    return val;
}
#endif
#endif
#if !defined(__clang__)
#pragma GCC pop_options
#endif
