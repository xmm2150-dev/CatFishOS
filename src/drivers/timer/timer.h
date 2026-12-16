/*
 * timer.h - timers: polling counter 0xE4500000 + CAPCOM timer0.
 *
 * Polling counter facts (docs/icu_0xE0000000.md "Таймер 0xE4500000"):
 * start = write 0x100 to +0x00, wait ctrl bit1 == 0; stop = write 0x3,
 * wait bit1 == 1; count view at +0x24 (>>4) and full at +0x20.
 * CAPCOM facts (CODE capcom_timer.c cluster 0x40141xxx):
 * channel regs at 0xE4000050+n*4, IRQ-enable bits at +0x84
 * (base 0xE4000080 group), ack = write (1<<chan) to +0x8C, start =
 * set 0x100 at +0x8C (sub_401419B4).  Period/clock is decoded AND
 * hardware-verified (2026-12-11, docs/BRINGUP.md): internal T0 mode with
 * prescaler T0I=7 gives f_poll/64 = 406,250 Hz on the 16-bit +0x40
 * counter; the ch7 deadline step is TIME_CAPCOM_DELTA (kernel/time.h).
 */
#ifndef CATFISHOS_TIMER_H
#define CATFISHOS_TIMER_H

#include <stdint.h>

/* Polling counter bring-up sync (same sequence as open_psi board.c).
 * Returns 0 on success, -1 on timeout.  Leaves the counter stopped. */
int timer_poll_sync(void);

/* Start/stop the polling counter (ctrl word +0x00: 0x100 / 0x3). */
int timer_poll_start(void);
int timer_poll_stop(void);

/* Full counter value (+0x20) and view (+0x24 >> 4).  The counter runs at
 * 26 MHz (TIME_POLL_HZ in kernel/time.h; hardware-verified against the
 * CAPCOM +0x40 ratio of exactly 64:1), so full counts convert directly
 * to microseconds at 26 counts/us. */
uint32_t timer_poll_read_full(void);
uint32_t timer_poll_read_view(void);

/* CAPCOM channel helpers. chan is 0..7. */
void capcom_irq_enable(uint32_t chan, int on);
void capcom_ack(uint32_t chan);
/* Raw CAPCOM register read (offset from CAPCOM_BASE 0xE4000000) for
 * bring-up snapshots: +0x80 group base, +0x84 IRQ enable, +0x8C
 * ack/start.  A hang on these reads means the block is unclocked. */
uint32_t capcom_read_reg(uint32_t offset);

/* Start CAPCOM timer0/channel0 exactly like CODE sub_401419B4
 * (set 0x100 in 0xE400008C, return 0xE4000080 group base word). */
uint32_t capcom_timer0_start(void);

/* CAPCOM module clock enable via CAPCOM_CLC (0xE4000000 = 0x100). */
int capcom_clc_enable(void);

/* CAPCOM block hardware init: clear +0x84[8:0], put Timer T0 in internal
 * timer mode (T0M=0, PISEL +0x04 bit4=0, T0I=7 prescaler = f_poll/64
 * ≈ 406.25 kHz, verified on hardware), clear +0x40/+0x44, start T0R. */
void capcom_hw_init(void);

/* Channel-7 setup (mode nibble 4 in +0x18[15:12], ack +0x8C = 0x1FF). */
void capcom_channel7_configure(void);

/* Arm and unmask channel-7 compare IRQ for delta ticks from now (+0x40). */
void capcom_channel7_start(uint32_t delta);

/* Periodic service from the timer IRQ handler: ack channel 7 and
 * advance the compare deadline by delta (snapping to now + delta if
 * a deadline was already passed).  Counter runs at f_poll/64 ≈ 406.25 kHz
 * in internal timer mode (T0M=0, T0I=7, hardware-verified). */
void capcom_channel7_service(uint32_t delta);

/* Re-arm channel-7 compare deadline to now + delta (must be called with IRQs masked). */
void capcom_channel7_rearm(uint32_t delta);

#endif /* CATFISHOS_TIMER_H */
