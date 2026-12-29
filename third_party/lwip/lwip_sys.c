/*
 * lwip_sys.c - Freestanding clock, PRNG, and weak libc shims for lwIP.
 */
#include "lwip/sys.h"

#include <stddef.h>
#include <stdint.h>

static uint32_t s_lwip_now_ms;
static uint32_t s_lwip_rng = 0x43415456U;

void catfish_lwip_set_now(uint32_t now_ms) {
    s_lwip_now_ms = now_ms;
    if (s_lwip_rng == 0U) {
        s_lwip_rng = 0x43415456U ^ now_ms;
    }
}

void catfish_lwip_seed_rand(uint32_t seed) {
    s_lwip_rng ^= seed;
    if (s_lwip_rng == 0U) {
        s_lwip_rng = 0x9E3779B9U;
    }
}

u32_t sys_now(void) {
    return (u32_t)s_lwip_now_ms;
}

uint32_t catfish_lwip_rand(void) {
    uint32_t x = s_lwip_rng ^ (s_lwip_now_ms * 2654435761U);
    if (x == 0U) {
        x = 0xA5A55A5AU;
    }
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    s_lwip_rng = x;
    return x;
}

#ifndef CATFISHOS_HOST_TEST
__attribute__((weak))
int memcmp(const void *a, const void *b, size_t n) {
    const unsigned char *pa = (const unsigned char *)a;
    const unsigned char *pb = (const unsigned char *)b;
    for (size_t i = 0U; i < n; i++) {
        if (pa[i] != pb[i]) {
            return (int)pa[i] - (int)pb[i];
        }
    }
    return 0;
}

__attribute__((weak))
size_t strlen(const char *s) {
    size_t n = 0U;
    while (s[n] != '\0') {
        n++;
    }
    return n;
}

__attribute__((weak))
int strcmp(const char *a, const char *b) {
    size_t i = 0U;
    while (a[i] != '\0' && a[i] == b[i]) {
        i++;
    }
    return (int)(unsigned char)a[i] - (int)(unsigned char)b[i];
}

__attribute__((weak))
int strncmp(const char *a, const char *b, size_t n) {
    for (size_t i = 0U; i < n; i++) {
        unsigned char ca = (unsigned char)a[i];
        unsigned char cb = (unsigned char)b[i];
        if (ca != cb) {
            return (int)ca - (int)cb;
        }
        if (ca == 0U) {
            return 0;
        }
    }
    return 0;
}

__attribute__((weak))
char *strchr(const char *s, int c) {
    unsigned char ch = (unsigned char)c;
    while (*s != '\0') {
        if ((unsigned char)*s == ch) {
            return (char *)s;
        }
        s++;
    }
    return (ch == 0U) ? (char *)s : NULL;
}

__attribute__((weak))
char *strstr(const char *haystack, const char *needle) {
    if (needle[0] == '\0') {
        return (char *)haystack;
    }
    for (size_t i = 0U; haystack[i] != '\0'; i++) {
        size_t j = 0U;
        while (needle[j] != '\0' && haystack[i + j] == needle[j]) {
            j++;
        }
        if (needle[j] == '\0') {
            return (char *)(haystack + i);
        }
    }
    return NULL;
}

__attribute__((weak))
char *strncpy(char *dst, const char *src, size_t n) {
    size_t i = 0U;
    while (i < n && src[i] != '\0') {
        dst[i] = src[i];
        i++;
    }
    while (i < n) {
        dst[i++] = '\0';
    }
    return dst;
}

__attribute__((weak))
int atoi(const char *s) {
    int neg = 0;
    int val = 0;
    while (*s == ' ' || *s == '\t' || *s == '\n' || *s == '\r') {
        s++;
    }
    if (*s == '-') {
        neg = 1;
        s++;
    } else if (*s == '+') {
        s++;
    }
    while (*s >= '0' && *s <= '9') {
        val = val * 10 + (*s - '0');
        s++;
    }
    return neg ? -val : val;
}
#endif
