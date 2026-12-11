/*
 * log.h - kernel log: formatted lines into a ring buffer, flushed to the
 * USB bulk-IN log endpoint from the main loop (never from ISR context).
 */
#ifndef OPEN_OS_LOG_H
#define OPEN_OS_LOG_H

#include <stdint.h>

void log_init(void);

/* printf-lite: %s %d %i %u %x %X %c %% (no floats, no %p by design). */
void klogf(const char *fmt, ...);

/* Main-loop step: start/drain one USB IN transfer for buffered log data.
 * Call usb_poll_ep0() adjacency is internal (dwc2_bulk_in_done polls). */
void log_flush_poll(void);

/* Log lines dropped because the ring was full (diagnostic counter). */
uint32_t log_dropped_lines(void);

/* 1 while ring data is waiting or a bulk-IN transfer is in flight. */
int log_has_pending(void);

#endif /* OPEN_OS_LOG_H */
