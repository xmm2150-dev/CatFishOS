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
#include "mmio.h"
#include "timer.h"

static volatile uint32_t s_timer0_ticks;

/* Give queued log lines time to leave over USB before the next stage:
 * bulk-IN completion is polled, so a few bare flush calls right after
 * klogf() would not move anything. */
static void flush_lines(void) {
    /* NOTE: do not call usb_poll_ep0() before log_flush_poll() here.
     * open_psi usb.c documents (verified on hardware) that polling EP0
     * first can disrupt a just-started bulk transfer when its
     * ENUMDONE/USBRST handling reconfigures FIFOs; dwc2_bulk_in_done()
     * already polls EP0 after the DIEPINT check.  A hardware run wedged
     * exactly between two log lines through this path - see BRINGUP. */
    for (uint32_t i = 0U; i < 200000U && log_has_pending(); i++) {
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
    uint32_t cpsr_at_entry;
    __asm__ volatile ("mrs %0, CPSR" : "=r" (cpsr_at_entry));
    uint32_t sctlr_at_entry = cp15_read_c1();

    log_init();
    klogf("[BOOT] open_os kmain cpsr=%x sctlr=%x\n",
          (unsigned)cpsr_at_entry, (unsigned)sctlr_at_entry);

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

    /* Bring-up isolation (BRINGUP.md): one MMIO action between log
     * lines, flushed before the next, so the last line seen on the
     * host names the exact access that hangs - if any does. */
    klogf("[ICU] reading status regs...\n");
    flush_lines();
    {
        uint32_t st = icu_read_status();
        uint32_t act = icu_active_source();
        klogf("[ICU] status474=%x active=%u\n", (unsigned)st, (unsigned)act);
    }
    flush_lines();

    klogf("[ICU] table-register src=%u (RAM only)...\n", ICU_SRC_CAPCOM_TIMER0);
    flush_lines();
    if (icu_table_register(ICU_SRC_CAPCOM_TIMER0, on_capcom_timer0, 5U) != 0) {
        klogf("[ICU] table-register failed\n");
    } else {
        klogf("[ICU] table registered\n");
    }
    flush_lines();

    klogf("[ICU] writing prio reg...\n");
    flush_lines();
    icu_write_priority(ICU_SRC_CAPCOM_TIMER0);
    klogf("[ICU] prio written\n");
    flush_lines();

    klogf("[ICU] enabling mask bit...\n");
    flush_lines();
    (void)icu_enable(ICU_SRC_CAPCOM_TIMER0);
    klogf("[ICU] mask enabled\n");
    flush_lines();

    klogf("[ICU] waiting ready status (+0x474 bits31:30)...\n");
    flush_lines();
    {
        uint32_t st = 0U;
        int rc = icu_wait_ready(10000000U, &st);
        klogf("[ICU] ready rc=%d reg=%x\n", rc, (unsigned)st);
    }
    flush_lines();

    icu_global_enable(1);
    icu_cpu_irq_unmask(1);
    klogf("[ICU] global on, CPU IRQ unmasked (CAPCOM start deferred)\n");
    flush_lines();

    uint32_t last_tick = 0U;
    uint32_t iter = 0U;
    int capcom_started = 0;
    for (;;) {
        /* DIEPINT (inside log_flush_poll) before EP0 poll - same
         * ordering rule as flush_lines() above. */
        log_flush_poll();
        usb_poll_ep0();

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
