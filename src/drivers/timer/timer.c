/*
 * timer.c - polling counter + CAPCOM timer0 primitives.
 * See timer.h for the register facts and their sources.
 */

#include "timer.h"
#include "mmio.h"

#define TIMER_POLL_CTRL    (TIMER0_BASE + 0x00U)
#define TIMER_POLL_FULL    (TIMER0_BASE + 0x20U)
#define TIMER_POLL_VIEW    (TIMER0_BASE + 0x24U)
#define TIMER_SYNC_STEPS   10000000U

int timer_poll_start(void) {
    uint32_t wait = TIMER_SYNC_STEPS;
    wr32(TIMER_POLL_CTRL, 0x100U);
    while ((rd32(TIMER_POLL_CTRL) & 2U) != 0U && --wait != 0U) {}
    return (wait == 0U) ? -1 : 0;
}

int timer_poll_stop(void) {
    uint32_t wait = TIMER_SYNC_STEPS;
    wr32(TIMER_POLL_CTRL, 3U);
    while ((rd32(TIMER_POLL_CTRL) & 2U) == 0U && --wait != 0U) {}
    return (wait == 0U) ? -1 : 0;
}

int timer_poll_sync(void) {
    if (rd32(TIMER_POLL_CTRL) != 0x100U) {
        if (timer_poll_start() != 0) {
            return -1;
        }
    }
    return timer_poll_stop();
}

uint32_t timer_poll_read_full(void) {
    return rd32(TIMER_POLL_FULL);
}

uint32_t timer_poll_read_view(void) {
    return rd32(TIMER_POLL_VIEW) >> 4;
}

/* CAPCOM register group used by CODE capcom_timer.c:
 *   0xE4000080 group base word (sub_401419B4 returns it)
 *   0xE4000084 IRQ-enable bits per channel (FUN_40141b10: |= 1<<chan),
 *              bit8 = master enable (sub_40141B00/sub_402092AA)
 *   0xE400008C ack (write 1<<chan, FUN_401419cc) / start (0x100 bit)
 *   0xE4000014/0x18 per-channel mode nibbles (sub_40141A5C: =4)
 *   0xE4000050+n*4 period/compare value (sub_40141B64)
 *   0xE4000010/0x04 global control, 0xE4000040/0x44 (sub_401419F8)
 * Period/clock (decoded, hardware-verified 2026-12-11, BRINGUP.md):
 * internal T0 mode with prescaler T0I=7 -> f_poll/64 = 406,250 Hz on the
 * 16-bit +0x40 counter, so ch7 deadline step 1625 (TIME_CAPCOM_DELTA) is
 * exact 250.000 Hz (4 ms/tick).
 * timer_poll_sync() is deliberately NOT called on the ram-boot path: the
 * agent already started/synced the 0xE4500000 counter (open_psi board.c
 * skips it under PSI_RAM) and stopping it would break udelay(), so
 * time_init() only re-arms it via timer_poll_start().  The sync helper
 * stays for the future standalone-boot path. */

#define CAPCOM_GRP80_BASE  (CAPCOM_BASE + 0x80U)
#define CAPCOM_IRQ_EN      (CAPCOM_GRP80_BASE + 0x04U)
#define CAPCOM_ACK_START   (CAPCOM_GRP80_BASE + 0x0CU)

void capcom_irq_enable(uint32_t chan, int on) {
    if (chan > 7U) {
        return;
    }
    uint32_t v = rd32(CAPCOM_IRQ_EN);
    if (on) {
        v |= (1U << chan);
    } else {
        v &= ~(1U << chan);
    }
    wr32(CAPCOM_IRQ_EN, v);
}

void capcom_ack(uint32_t chan) {
    if (chan > 7U) {
        return;
    }
    wr32(CAPCOM_ACK_START, 1U << chan);
}

uint32_t capcom_read_reg(uint32_t offset) {
    return rd32(CAPCOM_BASE + offset);
}

uint32_t capcom_timer0_start(void) {
    uint32_t v = rd32(CAPCOM_ACK_START);
    wr32(CAPCOM_ACK_START, (v & 0xFFFFFEFFU) | 0x100U);
    return rd32(CAPCOM_GRP80_BASE);
}

/* CAPCOM_GRP80_BASE is 0xE4000080; register offsets from CAPCOM_BASE. */
int capcom_clc_enable(void) {
    /* CODE sub_40130414(0xE4000000, 0) -> sub_40209288:
     * write 0x100 to CAPCOM_CLC (+0x00), poll bits [15:8] != 0
     * up to 0x2710 iterations. */
    wr32(CAPCOM_BASE + 0x00U, 0x100U);
    for (uint32_t i = 0U; i < 0x2710U; i++) {
        if (((rd32(CAPCOM_BASE + 0x00U) >> 8) & 0xFFU) != 0U) {
            return 0;
        }
    }
    return -1;
}

void capcom_hw_init(void) {
    /* Stop and mask CAPCOM0 IRQs (+0x84[8:0] = 0), then configure Timer T0
     * in internal timer mode (T0M = +0x10 bit3 = 0, PISEL +0x04 bit4 = 0,
     * prescaler T0I = +0x10[2:0] = 7, per CODE sub_40138BDC; sub_401419F8's
     * T0M=1/|0x10 waits on external PCL pin 0x50 and kept T0 at 0). */
    wr32(CAPCOM_BASE + 0x84U, rd32(CAPCOM_BASE + 0x84U) & ~0x1FFU);
    wr32(CAPCOM_BASE + 0x10U, rd32(CAPCOM_BASE + 0x10U) & ~(0x40U | 8U));
    wr32(CAPCOM_BASE + 0x04U, rd32(CAPCOM_BASE + 0x04U) & ~0x10U);
    wr32(CAPCOM_BASE + 0x10U, (rd32(CAPCOM_BASE + 0x10U) & ~7U) | 7U);
    wr32(CAPCOM_BASE + 0x44U, rd32(CAPCOM_BASE + 0x44U) & 0xFFFF0000U);
    wr32(CAPCOM_BASE + 0x40U, rd32(CAPCOM_BASE + 0x40U) & 0xFFFF0000U);
    wr32(CAPCOM_BASE + 0x10U, (rd32(CAPCOM_BASE + 0x10U) & ~0x40U) | 0x40U);
}

void capcom_channel7_configure(void) {
    /* sub_40141AD0: clear channel-7 IRQ enable bit while configuring. */
    capcom_irq_enable(7U, 0);
    /* sub_40141A5C: mode nibble for hw channel 7 = 4, in +0x18[15:12]. */
    wr32(CAPCOM_BASE + 0x18U,
         (rd32(CAPCOM_BASE + 0x18U) & ~(0xFU << 12)) | (4U << 12));
    /* Clear all pending channel/overflow flags before arming. */
    wr32(CAPCOM_BASE + 0x8CU, 0x1FFU);
}

void capcom_channel7_start(uint32_t delta) {
    /* Seed compare deadline at 0xE400006C from live 16-bit counter +0x40,
     * ack channel 7 (1<<7 in +0x8C), and enable only bit 7 in +0x84
     * (bit 8 is timer overflow IRQ enable in CODE sub_401416CC). */
    uint32_t now = rd32(CAPCOM_BASE + 0x40U) & 0xFFFFU;
    wr32(CAPCOM_BASE + 0x6CU, (now + delta) & 0xFFFFU);
    wr32(CAPCOM_BASE + 0x8CU, 1U << 7);
    capcom_irq_enable(7U, 1);
}

void capcom_channel7_service(uint32_t delta) {
    /* Ack channel 7 (and overflow bit 8 if somehow set), then advance
     * the absolute 16-bit compare deadline; snap forward if now is
     * already at or past next so a missed tick never wraps ~16 s. */
    wr32(CAPCOM_BASE + 0x8CU, (1U << 7) | (1U << 8));
    uint32_t now = rd32(CAPCOM_BASE + 0x40U) & 0xFFFFU;
    uint32_t next = (rd32(CAPCOM_BASE + 0x6CU) + delta) & 0xFFFFU;
    if (((now - next) & 0xFFFFU) < 0x8000U) {
        next = (now + delta) & 0xFFFFU;
    }
    wr32(CAPCOM_BASE + 0x6CU, next);
}

void capcom_channel7_rearm(uint32_t delta) {
    uint32_t now = rd32(CAPCOM_BASE + 0x40U) & 0xFFFFU;
    wr32(CAPCOM_BASE + 0x6CU, (now + delta) & 0xFFFFU);
    wr32(CAPCOM_BASE + 0x8CU, 1U << 7);
}
