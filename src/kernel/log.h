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

void log_init(void);

/* printf-lite: %s %d %i %u %x %X %c %% (no floats, no %p by design). */
void klogf(const char *fmt, ...);
void kvlogf(const char *fmt, va_list ap);

/* Level-filtered logging helpers:
 *   klog_err  - errors (always enabled)
 *   klog_info - normal boot & driver status (always enabled)
 *   klog_dbg  - verbose bring-up / trace diagnostics (DEBUG=1 only) */
#define klog_err(...)  klogf(__VA_ARGS__)
#define klog_info(...) klogf(__VA_ARGS__)
#define klog_dbg(...)  do { if (CATFISHOS_DEBUG) { klogf(__VA_ARGS__); } } while (0)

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

#endif /* CATFISHOS_LOG_H */
