/*
 * timer.h - timers: polling counter 0xE4500000 + CAPCOM timer0.
 *
 * Polling counter facts (docs/icu_0xE0000000.md "Таймер 0xE4500000"):
 * start = write 0x100 to +0x00, wait ctrl bit1 == 0; stop = write 0x3,
 * wait bit1 == 1; count view at +0x24 (>>4) and full at +0x20.
 * CAPCOM facts (CODE capcom_timer.c cluster 0x40141xxx):
 * channel regs at 0xE4000050+n*4, IRQ-enable bits at +0x84
 * (base 0xE4000080 group), ack = write (1<<chan) to +0x8C, start =
 * set 0x100 at +0x8C (sub_401419B4).  Period programming registers are
 * NOT yet decoded - see TODO in timer.c.
 */
#ifndef OPEN_OS_TIMER_H
#define OPEN_OS_TIMER_H

#include <stdint.h>

/* Polling counter bring-up sync (same sequence as open_psi board.c).
 * Returns 0 on success, -1 on timeout.  Leaves the counter stopped. */
int timer_poll_sync(void);

/* Start/stop the polling counter (ctrl word +0x00: 0x100 / 0x3). */
int timer_poll_start(void);
int timer_poll_stop(void);

/* Full counter value (+0x20) and view (+0x24 >> 4). Frequency is the
 * ~26 MHz APB-ish clock noted in docs - do not convert to time units
 * until calibrated on hardware (TODO). */
uint32_t timer_poll_read_full(void);
uint32_t timer_poll_read_view(void);

/* CAPCOM channel helpers. chan is 0..7. */
void capcom_irq_enable(uint32_t chan, int on);
void capcom_ack(uint32_t chan);

/* Start CAPCOM timer0/channel0 exactly like CODE sub_401419B4
 * (set 0x100 in 0xE400008C, return 0xE4000080 group base word).
 * NOTE: channel period/config registers are still undecoded, so a
 * started channel may not produce periodic IRQs yet (see timer.c). */
uint32_t capcom_timer0_start(void);

#endif /* OPEN_OS_TIMER_H */
