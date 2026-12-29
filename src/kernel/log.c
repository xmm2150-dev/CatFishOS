/*
 * log.c - ring-buffer log drained over USB bulk IN (EP1).
 *
 * Producers (incl. any future ISR) only append bytes here; the actual
 * USB transfer is driven from the main loop via log_flush_poll(), so no
 * formatting or USB work ever happens in interrupt context.
 */

#include "log.h"
#include "dwc2.h"
#include "fbcon.h"
#include "irq.h"
#include "mm.h"
#include "mmio.h"
#include "thread.h"
#include "time.h"

#include <stdarg.h>
#include <stddef.h>

#define LOG_RING_BYTES   8192U
#define LOG_RING_MASK    (LOG_RING_BYTES - 1U)
#define LOG_DMA_BYTES    512U

static uint8_t s_ring[LOG_RING_BYTES];
static uint32_t s_head;
static uint32_t s_tail;
static uint32_t s_fb_tail;
static uint32_t s_dropped_bytes;
static uint8_t  s_ring_wrapped;

static uint8_t s_dma_buf_fallback[LOG_DMA_BYTES] __attribute__((aligned(32)));
static uint8_t *s_dma_buf = s_dma_buf_fallback;
static uint32_t s_dma_end;
static uint32_t s_dma_tx_gen;
static int s_dma_busy;
static uint32_t s_busy_polls;
static uint32_t s_busy_start_ms;
static uint8_t s_usb_tx_stalled;
static uint32_t s_usb_probe_ms;
static uint32_t s_usb_rx_pkts_seen;
static uint8_t s_log_level;
static uint8_t s_input_trace;

/* With MMU/D-Cache enabled (dc=1), 200k loop polls finish in ~10ms, causing
 * false EP1 IN aborts before the host completes multi-packet reads. Bound by
 * real 250 Hz uptime_ms() when IRQs are running, with a large poll cap fallback. */
#define LOG_BUSY_TIMEOUT_MS 1000U
#define LOG_BUSY_POLL_LIMIT 2000000U
#define LOG_SYNC_TIMEOUT_MS 150U
#define LOG_STALL_PROBE_MS  500U

void log_init(void) {
    s_head = 0U;
    s_tail = 0U;
    s_fb_tail = 0U;
    s_dropped_bytes = 0U;
    s_ring_wrapped = 0U;
    s_dma_end = 0U;
    s_dma_busy = 0;
    s_busy_polls = 0U;
    s_busy_start_ms = 0U;
    s_usb_tx_stalled = 0U;
    s_usb_probe_ms = 0U;
    s_usb_rx_pkts_seen = 0U;
    s_log_level = CATFISHOS_DEBUG ? (uint8_t)LOG_LEVEL_DBG : (uint8_t)LOG_LEVEL_INFO;
    s_input_trace = 0U;
#ifndef CATFISHOS_HOST_TEST
    if (s_dma_buf == s_dma_buf_fallback) {
        uint8_t *unc = (uint8_t *)kmalloc_dma(LOG_DMA_BYTES, 32U);
        if (unc != NULL) {
            s_dma_buf = unc;
        }
    }
#endif
}

void log_set_level(enum log_level lvl) {
    if ((uint32_t)lvl <= (uint32_t)LOG_LEVEL_DBG) {
        s_log_level = (uint8_t)lvl;
    }
}

enum log_level log_get_level(void) {
    return (enum log_level)s_log_level;
}

void log_set_input_trace(int on) {
    s_input_trace = on ? 1U : 0U;
}

int log_get_input_trace(void) {
    return s_input_trace ? 1 : 0;
}

uint32_t log_dropped_lines(void) {
    return s_dropped_bytes;
}

uint32_t log_write_seq(void) {
    return s_head;
}

static void ring_copy_out(void *dst, uint32_t start, uint32_t len) {
    uint32_t off = start & LOG_RING_MASK;
    uint32_t first = LOG_RING_BYTES - off;
    if (first >= len) {
        mm_copy(dst, &s_ring[off], len);
    } else {
        mm_copy(dst, &s_ring[off], first);
        mm_copy((uint8_t *)dst + first, &s_ring[0], len - first);
    }
}

uint32_t log_copy_tail(char *dst, uint32_t cap) {
    if (dst == NULL || cap == 0U) {
        return 0U;
    }
    uint32_t flags = irq_save();
    uint32_t total = (s_ring_wrapped != 0U || s_head >= LOG_RING_BYTES) ? LOG_RING_BYTES : s_head;
    uint32_t want = (total < (cap - 1U)) ? total : (cap - 1U);
    if (want == 0U) {
        dst[0] = '\0';
        irq_restore(flags);
        return 0U;
    }
    ring_copy_out(dst, s_head - want, want);
    dst[want] = '\0';
    irq_restore(flags);
    return want;
}

static void ring_putc(char c) {
    /* True circular overwrite: never freeze s_head when USB is detached so
     * fbcon, app_console, and log_copy_tail always retain the latest logs. */
    if ((uint32_t)(s_head - s_tail) >= LOG_RING_BYTES) {
        s_tail++;
        s_dropped_bytes++;
    }
    s_ring[s_head & LOG_RING_MASK] = (uint8_t)c;
    s_head++;
    if (s_head == LOG_RING_BYTES) {
        s_ring_wrapped = 1U;
    }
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
    if (base == 16U) {
        char base_a = upper ? 'A' : 'a';
        while (v != 0U) {
            uint32_t digit = v & 0xFU;
            tmp[n++] = (char)((digit < 10U) ? ('0' + digit) : (base_a + (digit - 10U)));
            v >>= 4;
        }
    } else {
        while (v != 0U) {
            uint32_t digit = v % base;
            tmp[n++] = (char)((digit < 10U) ? ('0' + digit)
                                           : ((upper ? 'A' : 'a') + (digit - 10U)));
            v /= base;
        }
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

void kvlogf(const char *fmt, va_list ap) {
    uint32_t flags = irq_save();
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
    irq_restore(flags);
}

void klogf(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    kvlogf(fmt, ap);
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

static void log_drain_fbcon(void) {
    if (!fbcon_is_ready()) {
        return;
    }
    char chunk[128];
    int rendered = 0;

    for (;;) {
        uint32_t flags = irq_save();
        uint32_t avail = s_head - s_fb_tail;
        if (avail > LOG_RING_BYTES) {
            s_fb_tail = s_head - LOG_RING_BYTES;
            avail = LOG_RING_BYTES;
        }
        if (avail == 0U) {
            irq_restore(flags);
            break;
        }
        uint32_t n = (avail < (uint32_t)sizeof(chunk)) ? avail : (uint32_t)sizeof(chunk);
        ring_copy_out(chunk, s_fb_tail, n);
        s_fb_tail += n;
        irq_restore(flags);

        for (uint32_t i = 0U; i < n; i++) {
            fbcon_putc(chunk[i]);
        }
        rendered = 1;
    }

    if (rendered) {
        (void)fbcon_flush();
    }
}

static void log_abort_and_stall_usb_locked(void) {
    dwc2_bulk_in_abort();
    uint32_t flags = irq_save();
    if ((int32_t)(s_head - s_tail) > 0) {
        s_dropped_bytes += (uint32_t)(s_head - s_tail);
        s_tail = s_head;
    }
    s_dma_end = 0U;
    s_dma_busy = 0;
    s_busy_polls = 0U;
    s_usb_tx_stalled = 1U;
    s_usb_probe_ms = uptime_ms();
    s_usb_rx_pkts_seen = dwc2_rx_packets();
    irq_restore(flags);
}

int log_has_pending(void) {
    uint32_t flags = irq_save();
    int pending = (s_dma_busy ||
                   (!s_usb_tx_stalled && usb_is_configured() && s_head != s_tail) ||
                   (fbcon_is_ready() && s_head != s_fb_tail)) ? 1 : 0;
    irq_restore(flags);
    return pending;
}

static void log_flush_poll_usb_locked(void);

void log_flush_sync(uint32_t max_polls) {
    uint32_t t0_ms = uptime_ms();
    int use_ms = irq_enabled();
    for (uint32_t i = 0U; i < max_polls && log_has_pending(); i++) {
        /* Drain fbcon outside sched_preempt_disable() so LCD WFI stays preemptible. */
        log_drain_fbcon();
        sched_preempt_disable();
        log_flush_poll_usb_locked();
        if (dwc2_irq_is_enabled()) {
            /* Do NOT call dwc2_irq_service_complete() in a tight poll loop:
             * 32 polls finish in ~5 us at 208 MHz and falsely trip the DWC2
             * IRQ storm guard, wiping live DIEPINT_XFERCOMPL and masking
             * IEPINT/OEPINT while EP1 IN DMA is still shifting on Full-Speed. */
            usb_poll_ep0();
            (void)dwc2_poll_rx();
        }
        sched_preempt_enable();
        if (s_usb_tx_stalled != 0U && !(fbcon_is_ready() && s_head != s_fb_tail)) {
            break;
        }
        if (use_ms && (uint32_t)(uptime_ms() - t0_ms) >= LOG_SYNC_TIMEOUT_MS) {
            sched_preempt_disable();
            if (s_dma_busy) {
                log_abort_and_stall_usb_locked();
            } else if (usb_is_configured()) {
                uint32_t flags = irq_save();
                s_usb_tx_stalled = 1U;
                s_usb_probe_ms = uptime_ms();
                s_usb_rx_pkts_seen = dwc2_rx_packets();
                irq_restore(flags);
            }
            sched_preempt_enable();
            break;
        }
    }
}

void log_service_or_wfi(void) {
    uint32_t flags = irq_save();
    if (log_has_pending()) {
        irq_restore(flags);
        log_flush_poll();
        usb_poll_ep0();
        return;
    }
    usb_poll_ep0();
    if (!log_has_pending()) {
        cpu_wfi();
    }
    irq_restore(flags);
}

static void log_flush_poll_usb_locked(void) {

    if (s_dma_busy) {
        if (!usb_is_configured() || dwc2_tx_reset_gen() != s_dma_tx_gen) {
            /* USB reset / cable detach / EP1 halt-clear mid-transfer: drop stale
             * DMA busy state cleanly and keep unsent ring bytes queued. */
            if (!usb_is_configured()) {
                dwc2_bulk_in_abort();
            }
            uint32_t flags = irq_save();
            s_dma_busy = 0;
            s_dma_end = 0U;
            s_busy_polls = 0U;
            s_usb_tx_stalled = 0U;
            irq_restore(flags);
            return;
        }
        if (dwc2_bulk_in_done()) {
            uint32_t flags = irq_save();
            if ((int32_t)(s_dma_end - s_tail) > 0) {
                s_tail = s_dma_end;
            }
            s_dma_end = 0U;
            s_dma_busy = 0;
            s_busy_polls = 0U;
            s_usb_tx_stalled = 0U;
            irq_restore(flags);
        } else {
            int timed_out = irq_enabled()
                ? ((uint32_t)(uptime_ms() - s_busy_start_ms) >= LOG_BUSY_TIMEOUT_MS)
                : (++s_busy_polls > LOG_BUSY_POLL_LIMIT);
            if (timed_out) {
                /* No host reader draining EP1 IN: abort cleanly and enter stall-probe
                 * mode WITHOUT calling klogf (self-feeding the ring wedges boot). */
                log_abort_and_stall_usb_locked();
            }
        }
        return;
    }

    uint32_t flags = irq_save();
    if (!usb_is_configured()) {
        s_usb_tx_stalled = 0U;
        irq_restore(flags);
        return;
    }
    if (s_head == s_tail) {
        irq_restore(flags);
        return;
    }
    if (s_usb_tx_stalled != 0U) {
        uint32_t rx_pkts = dwc2_rx_packets();
        int probe = (rx_pkts != s_usb_rx_pkts_seen) ||
                    (irq_enabled() && (uint32_t)(uptime_ms() - s_usb_probe_ms) >= LOG_STALL_PROBE_MS);
        if (!probe) {
            /* Keep s_ring/s_fb_tail intact for console; drop only stale USB stream. */
            s_dropped_bytes += (uint32_t)(s_head - s_tail);
            s_tail = s_head;
            irq_restore(flags);
            return;
        }
        s_usb_probe_ms = uptime_ms();
        s_usb_rx_pkts_seen = rx_pkts;
    }

    uint32_t avail = s_head - s_tail;
    uint32_t n = (avail < LOG_DMA_BYTES) ? avail : LOG_DMA_BYTES;
    ring_copy_out(s_dma_buf, s_tail, n);
    s_dma_end = s_tail + n;
    irq_restore(flags);

    uint32_t tx_gen = dwc2_tx_reset_gen();
    if (dwc2_bulk_in_start(s_dma_buf, n) == 0) {
        flags = irq_save();
        s_dma_tx_gen = tx_gen;
        s_dma_busy = 1;
        s_busy_polls = 0U;
        s_busy_start_ms = uptime_ms();
        irq_restore(flags);
    } else {
        s_dma_end = 0U;
    }
}

void log_flush_poll(void) {
    log_drain_fbcon();
    sched_preempt_disable();
    log_flush_poll_usb_locked();
    sched_preempt_enable();
}

int log_ipc_idle_step(void *ctx) {
    (void)ctx;
    log_drain_fbcon();
    sched_preempt_disable();
    log_flush_poll_usb_locked();
    int more;
    if (dwc2_irq_is_enabled()) {
        /* If an earlier USB IRQ dropped its IPC wake on a full queue and left
         * GLBLINTR masked, recover here so USB does not stay wedged forever. */
        int recovered = dwc2_irq_recover_if_needed();
        /* EP0, EP2 OUT, and EP1 IN completion are driven by ICU_SRC_USB (9);
         * return 0 while DMA is in flight or stalled so idle/ipc_run sleeps in WFI. */
        uint32_t flags = irq_save();
        more = (recovered ||
                (fbcon_is_ready() && s_head != s_fb_tail) ||
                (!s_dma_busy && !s_usb_tx_stalled && usb_is_configured() && s_head != s_tail)) ? 1 : 0;
        irq_restore(flags);
        if (dwc2_rx_available() > 0U) {
            more = 1;
        }
    } else {
        usb_poll_ep0();
        (void)dwc2_poll_rx();
        more = log_has_pending() || (dwc2_rx_available() > 0U);
    }
    sched_preempt_enable();
    return more;
}
