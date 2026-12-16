/*
 * log.h - kernel log: formatted lines into a ring buffer, flushed to the
 * USB bulk-IN log endpoint from thread context (never from ISR context).
 */
#ifndef CATFISHOS_LOG_H
#define CATFISHOS_LOG_H

#include <stdarg.h>
#include <stdint.h>

#ifndef CATFISHOS_DEBUG
#define CATFISHOS_DEBUG 0
#endif

enum log_level {
    LOG_LEVEL_ERR  = 0,
    LOG_LEVEL_INFO = 1,
    LOG_LEVEL_DBG  = 2
};

void log_init(void);
void log_set_level(enum log_level lvl);
enum log_level log_get_level(void);
void log_set_input_trace(int on);
int  log_get_input_trace(void);

/* printf-lite: %s %d %i %u %x %X %c %% (no floats, no %p by design). */
void klogf(const char *fmt, ...);
void kvlogf(const char *fmt, va_list ap);

/* Level-filtered logging helpers:
 *   klog_err  - errors
 *   klog_info - normal boot & driver status
 *   klog_dbg  - verbose bring-up / trace diagnostics */
#ifdef CATFISHOS_HOST_TEST
#define klog_err(...)  klogf(__VA_ARGS__)
#define klog_info(...) klogf(__VA_ARGS__)
#define klog_dbg(...)  do { if (CATFISHOS_DEBUG) { klogf(__VA_ARGS__); } } while (0)
#else
#define klog_err(...)  do { if (log_get_level() >= LOG_LEVEL_ERR)  { klogf(__VA_ARGS__); } } while (0)
#define klog_info(...) do { if (log_get_level() >= LOG_LEVEL_INFO) { klogf(__VA_ARGS__); } } while (0)
#define klog_dbg(...)  do { if (log_get_level() >= LOG_LEVEL_DBG)  { klogf(__VA_ARGS__); } } while (0)
#endif

/* Main-loop step: start/drain one USB IN transfer for buffered log data. */
void log_flush_poll(void);

/* Best-effort synchronous drain (boot milestones, panic, exception halt). */
void log_flush_sync(uint32_t max_polls);

/* Service one USB-log/EP0 step, or sleep via WFI until the next IRQ
 * when the log ring is empty.  Caller must ensure CPU IRQs are unmasked. */
void log_service_or_wfi(void);

/* IPC idle hook for ipc_run() (returns non-zero while log/USB DMA still has
 * work to drain; 0 when WFI-safe). */
int log_ipc_idle_step(void *ctx);

/* Log bytes dropped because the ring was full or USB endpoint wedged. */
uint32_t log_dropped_lines(void);

/* 1 while ring data is waiting or a bulk-IN transfer is in flight. */
int log_has_pending(void);

/* Read-only copy of the most recent bytes in the log ring (NUL-terminated).
 * Does not advance USB or fbcon ring tails. Returns number of bytes copied. */
uint32_t log_copy_tail(char *dst, uint32_t cap);

/* Monotonic byte sequence counter (s_head) for live log-viewer polling. */
uint32_t log_write_seq(void);

#endif /* CATFISHOS_LOG_H */
