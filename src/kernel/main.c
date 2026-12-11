/*
 * main.c - open_os entry (kmain), called from start.S after stacks/BSS.
 *
 * Inherited state from the open_psi agent (RAM_EXEC): SDRAM initialized,
 * D-cache off, MMU off, high ITCM vectors installed with stubs, USB
 * soft-disconnected.  This file only adds: USB log transport, ICU with
 * CAPCOM timer0 (src 49) - then the main loop.  Polling-counter sync is
 * intentionally not called on this path (see note in kmain).
 *
 * Deliberately no WFI yet: until the CAPCOM period config is decoded we
 * cannot guarantee timer IRQs arrive, and WFI would sleep through USB
 * polling (DWC2 interrupts are masked off; EP0 is polled).  Spin loop
 * is correct for bring-up; revisit with TODO(capcom) in timer.c.
 */

#include "dwc2.h"
#include "icu.h"
#include "log.h"
#include "timer.h"

static volatile uint32_t s_timer0_ticks;

/* Give queued log lines time to leave over USB before the next stage:
 * bulk-IN completion is polled, so a few bare flush calls right after
 * klogf() would not move anything. */
static void flush_lines(void) {
    for (uint32_t i = 0U; i < 200000U; i++) {
        usb_poll_ep0();
        log_flush_poll();
    }
}

static void on_capcom_timer0(uint32_t src) {
    (void)src;
    s_timer0_ticks++;
    capcom_ack(0U);
    /* Mask after every hit: if the ack does not actually drop the CAPCOM
     * line (period/ack registers are not fully decoded yet), a level
     * source would re-fire forever and starve the EP0 polling loop
     * (observed on hardware: enumeration died seconds after connect).
     * The main loop re-enables the source after logging the tick, which
     * bounds any storm to main-loop speed. */
    icu_disable(ICU_SRC_CAPCOM_TIMER0);
}

void kmain(void) {
    log_init();
    klogf("[BOOT] open_os kmain, log ring ready\n");

    while (usb_log_init() != 0) {
        /* Core/PHY not responding: retry the cold init.  The log line
         * below only reaches the host once enumeration succeeds. */
    }
    klogf("[USB] dwc2 cold init done (058b:0041, EP1 IN log)\n");

    /* Service EP0 until the host has enumerated/configured us, before
     * anything that can spin (timer sync below does bounded MMIO
     * polling): enumeration is driven entirely by SETUP packets that
     * only move when we poll.  If no host is present this waits - plug
     * the cable and enumeration proceeds. */
    while (!usb_is_configured()) {
        usb_poll_ep0();
        log_flush_poll();
    }
    klogf("[USB] host configured\n");
    flush_lines();

    /* NOTE: timer_poll_sync() is deliberately NOT called here.  In the
     * RAM-boot path the open_psi agent skips it too (#ifndef PSI_RAM in
     * board.c: Boot ROM/agent bring-up already ran), and a first
     * hardware run hung somewhere after the USB lines - sync's bounded
     * MMIO spins are the prime suspect.  The polling counter sync stays
     * available in timer.c for a future standalone boot. */
    klogf("[TIMER] poll sync skipped (ram-boot path)\n");
    flush_lines();

    icu_install_vector();
    klogf("[ICU] high-vector IRQ slot installed\n");
    flush_lines();
    if (icu_register(ICU_SRC_CAPCOM_TIMER0, on_capcom_timer0, 5U) != 0) {
        klogf("[ICU] register src %u failed\n", ICU_SRC_CAPCOM_TIMER0);
    } else {
        klogf("[ICU] registered src=%u prio=5\n", ICU_SRC_CAPCOM_TIMER0);
    }
    flush_lines();
    (void)icu_enable(ICU_SRC_CAPCOM_TIMER0);
    klogf("[ICU] source enabled in mask\n");
    flush_lines();
    icu_global_enable(1);
    icu_cpu_irq_unmask(1);
    klogf("[ICU] global on, CPU IRQ unmasked (CAPCOM start deferred)\n");
    flush_lines();

    uint32_t last_tick = 0U;
    uint32_t iter = 0U;
    int capcom_started = 0;
    for (;;) {
        usb_poll_ep0();
        log_flush_poll();

        if (!capcom_started) {
            /* One-shot, from thread context and only after the loop is
             * proven alive: a first hardware run hung between vector
             * install and the "armed" line, with the CAPCOM start
             * writes as prime suspect (block may be unclocked in the
             * ram-boot context - the agent never inits CAPCOM).  The
             * pre-log tells us exactly if the hang is in these writes. */
            capcom_started = 1;
            klogf("[CAPCOM] starting ch0 (start bit + irq enable)...\n");
            flush_lines();
            (void)capcom_timer0_start();
            capcom_irq_enable(0U, 1);
            klogf("[CAPCOM] start bit set\n");
            flush_lines();
        }

        uint32_t tick = s_timer0_ticks;
        if (tick != last_tick) {
            last_tick = tick;
            klogf("[TICK] capcom0 hits=%u\n", tick);
            /* Re-arm only from thread context (see on_capcom_timer0). */
            (void)icu_enable(ICU_SRC_CAPCOM_TIMER0);
        }

        /* Liveness heartbeat: proves the main loop (and EP0 polling)
         * is alive even when no timer ticks arrive. */
        iter++;
        if ((iter % 5000000U) == 0U) {
            klogf("[LOOP] iter=%u ticks=%u cfg=%u\n", (unsigned)iter,
                  (unsigned)tick, (unsigned)usb_is_configured());
        }
    }
}
