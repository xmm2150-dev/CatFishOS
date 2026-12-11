/*
 * log.c - ring-buffer log drained over USB bulk IN (EP1).
 *
 * Producers (incl. any future ISR) only append bytes here; the actual
 * USB transfer is driven from the main loop via log_flush_poll(), so no
 * formatting or USB work ever happens in interrupt context.
 */

#include "log.h"
#include "dwc2.h"

#include <stdarg.h>
#include <stddef.h>

/* No libc in this tree (README rule): hand-rolled copy, no memcpy call. */
static void copy_bytes(uint8_t *dst, const uint8_t *src, uint32_t n) {
    for (uint32_t i = 0U; i < n; i++) {
        dst[i] = src[i];
    }
}

#define LOG_RING_BYTES   16384U
#define LOG_DMA_BYTES    512U
#define LOG_LINE_MAX     192U

static uint8_t s_ring[LOG_RING_BYTES];
static uint32_t s_head;
static uint32_t s_tail;
static uint32_t s_dropped_bytes;

static uint8_t s_dma_buf[LOG_DMA_BYTES] __attribute__((aligned(4)));
static uint32_t s_dma_len;
static int s_dma_busy;
static uint32_t s_busy_polls;

/* A bulk-IN transfer that never completes must not wedge the log (and,
 * through flush loops, the boot path) forever: after this many polls
 * the chunk is dropped and the endpoint is force-reset to idle. */
#define LOG_BUSY_POLL_LIMIT 200000U

void log_init(void) {
    s_head = 0U;
    s_tail = 0U;
    s_dropped_bytes = 0U;
    s_dma_len = 0U;
    s_dma_busy = 0;
    s_busy_polls = 0U;
}

uint32_t log_dropped_lines(void) {
    return s_dropped_bytes;
}

static uint32_t ring_free(void) {
    return LOG_RING_BYTES - (s_head - s_tail);
}

static void ring_putc(char c) {
    if (ring_free() <= 1U) {
        s_dropped_bytes++;
        return;
    }
    s_ring[s_head % LOG_RING_BYTES] = (uint8_t)c;
    s_head++;
}

static void ring_puts(const char *s) {
    while (*s != '\0') {
        ring_putc(*s);
        s++;
    }
}

static void ring_put_u32(uint32_t v, unsigned base, int upper) {
    char tmp[12];
    uint32_t n = 0U;
    if (v == 0U) {
        ring_putc('0');
        return;
    }
    while (v != 0U) {
        uint32_t digit = v % base;
        tmp[n] = (char)((digit < 10U) ? ('0' + digit)
                                     : ((upper ? 'A' : 'a') + (digit - 10U)));
        n++;
        v /= base;
    }
    while (n != 0U) {
        n--;
        ring_putc(tmp[n]);
    }
}

static void ring_put_i32(int32_t v) {
    if (v < 0) {
        ring_putc('-');
        /* careful with INT32_MIN: negate via unsigned arithmetic */
        ring_put_u32(0U - (uint32_t)v, 10U, 0);
    } else {
        ring_put_u32((uint32_t)v, 10U, 0);
    }
}

void klogf(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    for (const char *p = fmt; *p != '\0'; p++) {
        if (*p != '%') {
            ring_putc(*p);
            continue;
        }
        p++;
        if (*p == '\0') {
            break;
        }
        switch (*p) {
            case 's': {
                const char *s = va_arg(ap, const char *);
                ring_puts((s != NULL) ? s : "(null)");
                break;
            }
            case 'd':
            case 'i':
                ring_put_i32(va_arg(ap, int));
                break;
            case 'u':
                ring_put_u32(va_arg(ap, unsigned int), 10U, 0);
                break;
            case 'x':
                ring_put_u32(va_arg(ap, unsigned int), 16U, 0);
                break;
            case 'X':
                ring_put_u32(va_arg(ap, unsigned int), 16U, 1);
                break;
            case 'c':
                ring_putc((char)va_arg(ap, int));
                break;
            case '%':
                ring_putc('%');
                break;
            default:
                ring_putc('%');
                ring_putc(*p);
                break;
        }
    }
    va_end(ap);
}

/* AEABI unsigned division helpers live in src/arch/arm1176/aeabi_div.S:
 * they must use the RTABI register convention (r0=num, r1=den ->
 * r0=quot, r1=rem).  A C definition returning struct aeabi_divmod
 * silently gets a hidden result pointer in r0 under AAPCS and
 * corrupts/aborts on the first %x/%u - see aeabi_div.S header and
 * docs/BRINGUP.md (Binary B no-connect root cause).  Do not
 * reintroduce C definitions of __aeabi_uidivmod/__aeabi_uidiv/
 * __aeabi_umod here. */

int log_has_pending(void) {
    return (s_dma_busy || s_head != s_tail) ? 1 : 0;
}

void log_flush_poll(void) {
    if (s_dma_busy) {
        if (dwc2_bulk_in_done()) {
            s_tail += s_dma_len;
            s_dma_len = 0U;
            s_dma_busy = 0;
            s_busy_polls = 0U;
        } else if (++s_busy_polls > LOG_BUSY_POLL_LIMIT) {
            /* Wedged transfer: drop this chunk, reset the endpoint,
             * keep logging subsequent lines instead of stalling. */
            uint32_t dropped_len = s_dma_len;
            dwc2_bulk_in_abort();
            s_dropped_bytes += s_dma_len;
            s_tail += s_dma_len;
            s_dma_len = 0U;
            s_dma_busy = 0;
            s_busy_polls = 0U;
            klogf("[LOG] wedged chunk dropped len=%u total_dropped=%u\n",
                  (unsigned)dropped_len, (unsigned)s_dropped_bytes);
        }
        return;
    }
    if (!usb_is_configured() || s_head == s_tail) {
        return;
    }

    uint32_t avail = s_head - s_tail;
    uint32_t n = (avail < LOG_DMA_BYTES) ? avail : LOG_DMA_BYTES;
    uint32_t off = s_tail % LOG_RING_BYTES;
    uint32_t first = LOG_RING_BYTES - off;
    if (first >= n) {
        copy_bytes(s_dma_buf, &s_ring[off], n);
    } else {
        copy_bytes(s_dma_buf, &s_ring[off], first);
        copy_bytes(&s_dma_buf[first], &s_ring[0], n - first);
    }
    s_dma_len = n;
    if (dwc2_bulk_in_start(s_dma_buf, n) == 0) {
        s_dma_busy = 1;
    } else {
        s_dma_len = 0U;
    }
}
