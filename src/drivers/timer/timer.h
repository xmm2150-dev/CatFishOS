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
/* Raw CAPCOM register read (offset from CAPCOM_BASE 0xE4000000) for
 * bring-up snapshots: +0x80 group base, +0x84 IRQ enable, +0x8C
 * ack/start.  A hang on these reads means the block is unclocked. */
uint32_t capcom_read_reg(uint32_t offset);

/* Start CAPCOM timer0/channel0 exactly like CODE sub_401419B4
 * (set 0x100 in 0xE400008C, return 0xE4000080 group base word). */
uint32_t capcom_timer0_start(void);

/* Enable CAPCOM module clock via CAPCOM_CLC (0xE4000000 = 0x100) and
 * wait for status bits [15:8] != 0 (CODE sub_40130414 / sub_40209288).
 * Returns 0 on success, -1 on timeout. */
int capcom_clc_enable(void);

/* CAPCOM block hardware init, copied from CODE sub_401419F8:
 * clear IRQ-enable field +0x84[8:0] (sub_402092AA(base,0)), set
 * +0x10 bit3, +0x04 bit4, +0x10 bits[2:0]=001, clear low halves of
 * +0x40/+0x44, set +0x10 bit6.  Call with CPU IRQs masked after
 * capcom_clc_enable(). */
void capcom_hw_init(void);

/* Channel-7 periodic setup (CODE c0t0 is hw channel 7, not 0 -
 * descriptor +3 from PCL pin 80 -> ext 37 -> mapped 7): mode
 * nibble = 4 in +0x18 (sub_40141A5C), clear channel-7 IRQ enable and
 * pending ack bits (+0x8C = 0x1FF).  Leaves channel-7 IRQ masked until
 * capcom_channel7_start(). */
void capcom_channel7_configure(void);

/* Arm and unmask channel-7 compare IRQ for delta ticks from now
 * (+0x40 & 0xFFFF): writes compare deadline (+0x6C), acks 1<<7 in
 * +0x8C, and enables bit 7 in +0x84 (without master overflow bit 8). */
void capcom_channel7_start(uint32_t delta);

/* Periodic service from the timer IRQ handler: ack channel 7 and
 * advance the compare deadline by delta (snapping to now + delta if
 * a deadline was already passed).  Counter is 16-bit free-running at
 * 4096 Hz by CODE's tick conversions (extender sub_40130278). */
void capcom_channel7_service(uint32_t delta);

#endif /* OPEN_OS_TIMER_H */
