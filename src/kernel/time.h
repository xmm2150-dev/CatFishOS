/*
 * time.h - kernel system tick (100 Hz CAPCOM ch7) and microsecond delays.
 */
#ifndef CATFISHOS_TIME_H
#define CATFISHOS_TIME_H

#include <stdint.h>

#define TIME_HZ           100U
#define TIME_TICK_MS      (1000U / TIME_HZ)
/* Hardware-verified against 26 MHz polling counter: poll/cap40 = 64.0000
 * -> 26,000,000 / 64 = 406,250 Hz -> delta 4063 = 99.988 Hz (~10 ms/tick). */
#define TIME_POLL_HZ      26000000U
#define TIME_CAPCOM_DELTA 4063U

/* Configure CAPCOM ch7 (100 Hz on ICU src 51) + 26 MHz polling timer.
 * Call after icu_init() and before irq_enable().  Returns 0 or -1. */
int time_init(void);

uint32_t time_ticks(void);
uint32_t uptime_ms(void);

/* Sleep for at least ms milliseconds (uses WFI when IRQs are unmasked
 * and USB log queue is empty; falls back to udelay if IRQs are masked).
 * Requires time_init(): the tick wait needs the CAPCOM ch7 IRQ running. */
void msleep(uint32_t ms);

/* Busy-wait for at least us microseconds using 26 MHz polling timer
 * (started by time_init()); returns early if the counter never moves. */
void udelay(uint32_t us);

#endif /* CATFISHOS_TIME_H */
