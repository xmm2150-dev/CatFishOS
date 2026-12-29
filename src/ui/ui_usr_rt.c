/*
 * ui_usr_rt.c - Freestanding memory helpers linked inside the USR32 .user image.
 *
 * Localized by objcopy after ld -r so these symbols never collide with kernel
 * mm.c while keeping every branch inside [__user_start__, __user_end__).
 */
#include <stddef.h>
#include <stdint.h>

#if defined(__clang__)
#define USR_NO_BUILTIN __attribute__((no_builtin("memcpy", "memmove", "memset")))
#elif defined(__GNUC__)
#define USR_NO_BUILTIN __attribute__((optimize("no-tree-loop-distribute-patterns")))
#else
#define USR_NO_BUILTIN
#endif

USR_NO_BUILTIN void *memcpy(void *dst, const void *src, size_t n) {
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    if ((((uintptr_t)d | (uintptr_t)s) & 3U) == 0U) {
        uint32_t *d32 = (uint32_t *)dst;
        const uint32_t *s32 = (const uint32_t *)src;
        while (n >= 4U) {
            *d32++ = *s32++;
            n -= 4U;
        }
        d = (uint8_t *)d32;
        s = (const uint8_t *)s32;
    }
    while (n > 0U) {
        *d++ = *s++;
        n--;
    }
    return dst;
}

USR_NO_BUILTIN void *memmove(void *dst, const void *src, size_t n) {
    uintptr_t da = (uintptr_t)dst;
    uintptr_t sa = (uintptr_t)src;
    if (da == sa || n == 0U) {
        return dst;
    }
    if (da < sa || da - sa >= n) {
        return memcpy(dst, src, n);
    }
    uint8_t *d = (uint8_t *)dst + n;
    const uint8_t *s = (const uint8_t *)src + n;
    while (n > 0U) {
        *--d = *--s;
        n--;
    }
    return dst;
}

USR_NO_BUILTIN void *memset(void *dst, int c, size_t n) {
    uint8_t b = (uint8_t)c;
    uint8_t *d = (uint8_t *)dst;
    if ((((uintptr_t)d) & 3U) == 0U && n >= 4U) {
        uint32_t w = (uint32_t)b;
        w |= w << 8;
        w |= w << 16;
        uint32_t *d32 = (uint32_t *)dst;
        while (n >= 4U) {
            *d32++ = w;
            n -= 4U;
        }
        d = (uint8_t *)d32;
    }
    while (n > 0U) {
        *d++ = b;
        n--;
    }
    return dst;
}

void __aeabi_memcpy(void *dst, const void *src, size_t n) {
    (void)memcpy(dst, src, n);
}

void __aeabi_memcpy4(void *dst, const void *src, size_t n) {
    (void)memcpy(dst, src, n);
}

void __aeabi_memcpy8(void *dst, const void *src, size_t n) {
    (void)memcpy(dst, src, n);
}

void __aeabi_memmove(void *dst, const void *src, size_t n) {
    (void)memmove(dst, src, n);
}

void __aeabi_memmove4(void *dst, const void *src, size_t n) {
    (void)memmove(dst, src, n);
}

void __aeabi_memmove8(void *dst, const void *src, size_t n) {
    (void)memmove(dst, src, n);
}

void __aeabi_memset(void *dst, size_t n, int c) {
    (void)memset(dst, c, n);
}

void __aeabi_memset4(void *dst, size_t n, int c) {
    (void)memset(dst, c, n);
}

void __aeabi_memset8(void *dst, size_t n, int c) {
    (void)memset(dst, c, n);
}

void __aeabi_memclr(void *dst, size_t n) {
    (void)memset(dst, 0, n);
}

void __aeabi_memclr4(void *dst, size_t n) {
    (void)memset(dst, 0, n);
}

void __aeabi_memclr8(void *dst, size_t n) {
    (void)memset(dst, 0, n);
}
