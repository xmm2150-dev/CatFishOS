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
 *   0xE4000080 + 0x00 block base word (sub_401419B4 returns it)
 *   0xE4000084 IRQ-enable bits per channel (FUN_40141b10: |= 1<<chan)
 *   0xE400008C ack (write 1<<chan, FUN_401419cc) / start (0x100 bit)
 * Channel period/config registers are NOT decoded yet.
 * TODO(capcom): decode channel config block (regs at +0x50+n*4 and the
 * +0x80 group) from CODE FUN_4014183C/sub_4014174C before relying on
 * periodic timer IRQs; until then capcom_timer0_start() only sets the
 * start bit exactly like stock sub_401419B4 does. */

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

uint32_t capcom_timer0_start(void) {
    uint32_t v = rd32(CAPCOM_ACK_START);
    wr32(CAPCOM_ACK_START, (v & 0xFFFFFEFFU) | 0x100U);
    return rd32(CAPCOM_GRP80_BASE);
}
