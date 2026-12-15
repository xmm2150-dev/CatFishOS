/*
 * time.c - kernel system tick (CAPCOM ch7 @ 100 Hz) + udelay/msleep.
 */

#include "time.h"
#include "icu.h"
#include "ipc.h"
#include "irq.h"
#include "log.h"
#include "thread.h"
#include "timer.h"

static volatile uint32_t s_ticks;

/* A 26 MHz counter sampled in a tight loop must change within a few
 * iterations; this many identical samples means it is not ticking. */
#define UDELAY_STALL_SAMPLES 1000000U

static void on_system_tick(uint32_t src) {
    (void)src;
    s_ticks++;
    capcom_channel7_service(TIME_CAPCOM_DELTA);
    ipc_on_tick_from_isr(s_ticks);
    sched_on_tick_from_isr(s_ticks);
}

int time_init(void) {
    s_ticks = 0U;

    if (icu_table_register(ICU_SRC_CAPCOM_CC0, on_system_tick, 5U) != 0) {
        return -1;
    }
    if (capcom_clc_enable() != 0) {
        return -1;
    }
    capcom_hw_init();
    capcom_channel7_configure();
    if (timer_poll_start() != 0) {
        return -1;
    }
    if (icu_enable(ICU_SRC_CAPCOM_CC0) != 0) {
        return -1;
    }
    capcom_channel7_start(TIME_CAPCOM_DELTA);
    return 0;
}

uint32_t time_ticks(void) {
    return s_ticks;
}

uint32_t uptime_ms(void) {
    return s_ticks * TIME_TICK_MS;
}

void udelay(uint32_t us) {
    while (us > 0U) {
        uint32_t chunk = (us > 1000000U) ? 1000000U : us;
        uint32_t wait_counts = chunk * (TIME_POLL_HZ / 1000000U);
        uint32_t start = timer_poll_read_full();
        uint32_t prev = start;
        uint32_t stall = 0U;
        for (;;) {
            uint32_t now = timer_poll_read_full();
            if ((uint32_t)(now - start) >= wait_counts) {
                break;
            }
            if (now == prev) {
                /* Counter frozen (clock gated, or timer_poll_start()
                 * never ran): return instead of spinning forever.  The
                 * delay may then be short, but a wedged CPU is worse -
                 * see the hardware-hang history in docs/BRINGUP.md. */
                if (++stall >= UDELAY_STALL_SAMPLES) {
                    break;
                }
            } else {
                prev = now;
                stall = 0U;
            }
        }
        us -= chunk;
    }
}

void msleep(uint32_t ms) {
    if (ms == 0U) {
        return;
    }
    if (!irq_enabled()) {
        while (ms > 0U) {
            uint32_t chunk = (ms > 1000U) ? 1000U : ms;
            udelay(chunk * 1000U);
            ms -= chunk;
        }
        return;
    }

    if (sched_is_running()) {
        thread_sleep_ms(ms);
        return;
    }

    uint32_t wait_ticks = (ms + TIME_TICK_MS - 1U) / TIME_TICK_MS;
    uint32_t start = s_ticks;
    while ((uint32_t)(s_ticks - start) < wait_ticks) {
        if (ipc_is_initialized()) {
            ipc_step_or_wfi();
        } else {
            log_service_or_wfi();
        }
    }
}
