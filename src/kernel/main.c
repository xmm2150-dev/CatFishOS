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

/* ICU bring-up gate (Makefile ICU_STAGE, default 4 = full sequence):
 *   0 = vector install only (status reads + table register skipped)
 *   1 = + status reads + RAM table register, stop before prio write
 *   2 = + priority register write
 *   3 = + mask bit write
 *   4 = + ready-wait, global enable (no CPU unmask yet)
 *   5 = + CPU IRQ unmask (minimal dispatcher: counter+maskoff+EOI)
 *   6 = + threshold segment in dispatcher (no handler call yet)
 *   7 = + handler call (no CAPCOM ack, no CAPCOM start yet)
 *   8 = + CAPCOM ack in handler and CAPCOM start (full chain)
 * One stage per hardware run (BRINGUP.md method): the last log line
 * seen names the first MMIO step that never returns.  Stages below 4
 * keep CPU IRQ masked and never touch CAPCOM, so a stage-1 run that
 * reaches the [LOOP] heartbeat exonerates table+flush and indicts
 * the priority-register write (prime suspect: ICU unclocked in the
 * ram-boot context, see BRINGUP "CGU" note). */
#ifndef ICU_STAGE
#define ICU_STAGE 8
#endif

/* Pullup-first diagnostic point (Makefile PULLUP_TEST, default 0=off):
 * 1 = pull D+ up and spin at kmain entry, before any logging;
 * 2 = pull D+ up and spin after the BOOT klogf, before usb_log_init;
 * 3 = pull D+ up and spin after log_init, before BOOT klogf;
 * 4 = pull D+ up and spin after CPSR/SCTLR reads, before log_init. */
#ifndef PULLUP_TEST
#define PULLUP_TEST 0
#endif

/* CAPCOM channel-7 compare delta in counter units (stage >= 8).
 * CODE c0t0 is hw channel 7 (not 0) and the register at
 * 0xE4000050+4*7 is an absolute deadline; the extended counter
 * runs at 4096 Hz by CODE's own conversions.  Delta 41 gives
 * ~99.9 Hz hardware tick; the handler advances the deadline by
 * delta each tick (capcom_channel7_service).  Earlier writes to
 * 0xE4000050 (wrong channel) had no effect on rate - see
 * docs/BRINGUP.md CAPCOM section. */
#ifndef CAPCOM_TICK_DELTA
#define CAPCOM_TICK_DELTA 41U
#endif

extern uint32_t vector_table[];
static volatile uint32_t s_timer0_ticks;
/* System ticks: one per CAPCOM channel-7 IRQ at stage >= 8
 * (hardware period via compare deadline); at lower stages the
 * handler only runs from stage 7 and ticks 1:1 as diagnostic. */
static volatile uint32_t s_system_ticks;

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

#if ICU_STAGE >= 1
static void on_capcom_timer0(uint32_t src) {
    (void)src;
    s_timer0_ticks++;
    s_system_ticks++;
#if ICU_STAGE >= 8
    /* Ack channel 7 and advance its absolute compare deadline.
     * The mask stays on: ack + future deadline clear the level,
     * so no storm and no re-enable dance in the main loop. */
    capcom_channel7_service(CAPCOM_TICK_DELTA);
#else
    /* Stage 7 diagnostic: no CAPCOM ack/advance; the dispatcher
     * masks the source off after this call (see icu_dispatch.S). */
#endif
}
#endif /* ICU_STAGE >= 1 */

void kmain(void) {
#if PULLUP_TEST == 1
    /* Diagnostic (BRINGUP.md A/B incident): pull D+ up and spin.
     * Host descriptor errors in dmesg prove kmain entry was reached;
     * silence means death in start.S/BSS/entry before this point. */
    wr32(DWC2_BASE + 0x804U, rd32(DWC2_BASE + 0x804U) & ~2U);
    for (;;) {}
#endif
    uint32_t cpsr_at_entry;
    __asm__ volatile ("mrs %0, CPSR" : "=r" (cpsr_at_entry));
    uint32_t sctlr_at_entry = cp15_read_c1();

#if PULLUP_TEST == 4
    /* Diagnostic point 4: after CPSR/SCTLR reads, before log_init. */
    wr32(DWC2_BASE + 0x804U, rd32(DWC2_BASE + 0x804U) & ~2U);
    for (;;) {}
#endif
    log_init();
#if PULLUP_TEST == 3
    /* Diagnostic point 3: after log_init, before BOOT klogf. */
    wr32(DWC2_BASE + 0x804U, rd32(DWC2_BASE + 0x804U) & ~2U);
    for (;;) {}
#endif
    klogf("[BOOT] open_os kmain cpsr=%x sctlr=%x\n",
          (unsigned)cpsr_at_entry, (unsigned)sctlr_at_entry);

#if PULLUP_TEST == 2
    /* Diagnostic point 2: after BOOT klogf (%x formatting), before
     * usb_log_init.  Connect event here but not at point 1 would
     * indict the entry path; silence here indicts BOOT formatting. */
    wr32(DWC2_BASE + 0x804U, rd32(DWC2_BASE + 0x804U) & ~2U);
    for (;;) {}
#endif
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
    klogf("[VBAR] vector_table=%x vbar=%x sctlr=%x\n",
          (unsigned)(uintptr_t)vector_table,
          (unsigned)cp15_read_vbar(),
          (unsigned)cp15_read_c1());
    flush_lines();

    /* Bring-up isolation (BRINGUP.md): one MMIO action between log
     * lines, flushed before the next, so the last line seen on the
     * host names the exact access that hangs - if any does. */
#if ICU_STAGE >= 1
    klogf("[ICU] reading status regs...\n");
    flush_lines();
    {
        uint32_t st = icu_read_status();
        uint32_t act = icu_active_source();
        uint32_t ap = icu_read_active_priority();
        klogf("[ICU] status474=%x active=%u actprio=%x raw484=%x\n",
              (unsigned)st, (unsigned)act, (unsigned)ap,
              (unsigned)icu_read_active_source_raw());
    }
    flush_lines();
    /* Mask words as left by ROM/agent, before we touch any of them:
     * nonzero words here mean other sources are armed and could
     * fire the moment stage >=5 unmasks the CPU. */
    klogf("[ICU] mask words at reset=%x %x %x %x %x %x\n",
          (unsigned)icu_read_mask_reg(0U),
          (unsigned)icu_read_mask_reg(1U),
          (unsigned)icu_read_mask_reg(2U),
          (unsigned)icu_read_mask_reg(3U),
          (unsigned)icu_read_mask_reg(4U),
          (unsigned)icu_read_mask_reg(5U));
    flush_lines();

    klogf("[ICU] table-register src=%u (RAM only)...\n", ICU_SRC_CAPCOM_TIMER0);
    flush_lines();
    if (icu_table_register(ICU_SRC_CAPCOM_TIMER0, on_capcom_timer0, 5U) != 0) {
        klogf("[ICU] table-register failed\n");
    } else {
        klogf("[ICU] table registered\n");
    }
    flush_lines();
#endif /* ICU_STAGE >= 1 */

#if ICU_STAGE >= 2
    klogf("[ICU] writing prio reg...\n");
    flush_lines();
    icu_write_priority(ICU_SRC_CAPCOM_TIMER0);
    klogf("[ICU] prio written, reading back...\n");
    flush_lines();
    klogf("[ICU] prio readback=%x expect=5\n",
          (unsigned)icu_read_priority(ICU_SRC_CAPCOM_TIMER0));
    flush_lines();
#endif /* ICU_STAGE >= 2 */

#if ICU_STAGE >= 3
    klogf("[ICU] enabling mask bit...\n");
    flush_lines();
    (void)icu_enable(ICU_SRC_CAPCOM_TIMER0);
    klogf("[ICU] mask enabled, reading back...\n");
    flush_lines();
    klogf("[ICU] mask word+4 readback=%x expect bit17 set\n",
          (unsigned)icu_read_mask_word(ICU_SRC_CAPCOM_TIMER0));
    flush_lines();
#endif /* ICU_STAGE >= 3 */

#if ICU_STAGE >= 4
    /* Pre-global snapshot: when does raw +0x484 become nonzero
     * (31 observed pre-unmask in the stage-7 snapshot run)? */
    klogf("[ICU] pre-global srcraw=%x actprio=%x thr=%x glob=%x\n",
          (unsigned)icu_read_active_source_raw(),
          (unsigned)icu_read_active_priority(),
          (unsigned)icu_read_threshold(),
          (unsigned)icu_read_global());
    flush_lines();
    klogf("[ICU] waiting ready status (+0x474 bits1:0)...\n");
    flush_lines();
    {
        uint32_t st = 0U;
        int rc = icu_wait_ready(10000000U, &st);
        klogf("[ICU] ready rc=%d reg=%x\n", rc, (unsigned)st);
    }
    flush_lines();

    icu_global_enable(1);
    klogf("[ICU] global enable written, reading back...\n");
    flush_lines();
    klogf("[ICU] global readback=%x (vendor never reads it back)\n",
          (unsigned)icu_read_global());
    flush_lines();
#endif /* ICU_STAGE >= 4 */

#if ICU_STAGE >= 5
    /* Pre-unmask snapshot: dump every register the first IRQ could
     * touch, flushed before CPSR.I is cleared.  If the hang moves
     * to the CAPCOM line, CAPCOM reads themselves abort (block
     * unclocked); if all snapshot lines appear, the pending state
     * at unmask instant is known exactly. */
    klogf("[ICU] pre-unmask srcraw=%x actprio=%x thr=%x glob=%x\n",
          (unsigned)icu_read_active_source_raw(),
          (unsigned)icu_read_active_priority(),
          (unsigned)icu_read_threshold(),
          (unsigned)icu_read_global());
    flush_lines();
    klogf("[ICU] table49 handler=%x prio=%x\n",
          (unsigned)icu_table_handler(ICU_SRC_CAPCOM_TIMER0),
          (unsigned)icu_table_prio(ICU_SRC_CAPCOM_TIMER0));
    flush_lines();
    klogf("[CAPCOM] pre regs 80=%x 84=%x 8c=%x\n",
          (unsigned)capcom_read_reg(0x80U),
          (unsigned)capcom_read_reg(0x84U),
          (unsigned)capcom_read_reg(0x8CU));
    flush_lines();
#if ICU_STAGE >= 8
    /* CAPCOM module clock + hardware init + channel-7 mode (CODE sequences
     * in timer.c), still with CPU IRQs masked; channel 7 compare start is
     * deferred to the main loop.  Polling counter is started only to
     * timestamp [TICK] lines for calibration. */
    int clc_rc = capcom_clc_enable();
    capcom_hw_init();
    capcom_channel7_configure();
    (void)timer_poll_start();
    klogf("[CAPCOM] clc_rc=%d clc=%x scu10b4=%x ch7 delta=%u\n",
          clc_rc,
          (unsigned)capcom_read_reg(0x00U),
          (unsigned)rd32(0xE49010B4U),
          (unsigned)CAPCOM_TICK_DELTA);
    flush_lines();
    klogf("[CAPCOM] post regs 80=%x 84=%x 88=%x 8c=%x 6c=%x 40=%x\n",
          (unsigned)capcom_read_reg(0x80U),
          (unsigned)capcom_read_reg(0x84U),
          (unsigned)capcom_read_reg(0x88U),
          (unsigned)capcom_read_reg(0x8CU),
          (unsigned)capcom_read_reg(0x6CU),
          (unsigned)capcom_read_reg(0x40U));
    flush_lines();
#endif
    icu_cpu_irq_unmask(1);
    klogf("[ICU] global on, CPU IRQ unmasked (CAPCOM start deferred)\n");
    flush_lines();
#endif /* ICU_STAGE >= 5 */

    uint32_t last_tick = 0U;
    uint32_t last_logged_sys = 0U;
    uint32_t iter = 0U;
    int capcom_started = 0;
#if ICU_STAGE < 8
    capcom_started = 1; /* stage gate: never touch CAPCOM below stage 8 */
    klogf("[ICU] stage %d: heartbeat loop, higher ICU steps gated off\n",
          ICU_STAGE);
    flush_lines();
#endif
    for (;;) {
        /* DIEPINT (inside log_flush_poll) before EP0 poll - same
         * ordering rule as flush_lines() above. */
        log_flush_poll();
        usb_poll_ep0();

        if (!capcom_started) {
            /* One-shot, from thread context and only after the loop is
             * proven alive. */
            capcom_started = 1;
            klogf("[CAPCOM] starting ch7 (compare + irq enable)...\n");
            flush_lines();
            capcom_channel7_start(CAPCOM_TICK_DELTA);
            klogf("[CAPCOM] started 84=%x 6c=%x 40=%x\n",
                  (unsigned)capcom_read_reg(0x84U),
                  (unsigned)capcom_read_reg(0x6CU),
                  (unsigned)capcom_read_reg(0x40U));
            flush_lines();
        }

        uint32_t tick = s_timer0_ticks;
        if (tick != last_tick) {
            last_tick = tick;
            /* Re-arm only from thread context (see on_capcom_timer0).
             * Printing is throttled to every 100 system ticks
             * (~1 s at the calibrated divider) so the log stays
             * copyable; re-arm still happens every raw tick.  The
             * poll= timestamp calibrates the raw tick rate. */
            {
                uint32_t sys = s_system_ticks;
                if ((sys - last_logged_sys) >= 100U) {
                    last_logged_sys = sys;
                    klogf("[TICK] sys=%u raw=%u poll=%x\n", (unsigned)sys,
                          (unsigned)tick,
                          (unsigned)timer_poll_read_full());
                }
            }
            (void)icu_enable(ICU_SRC_CAPCOM_TIMER0);
        }

        /* Liveness heartbeat: proves the main loop (and EP0 polling)
         * is alive even when no timer ticks arrive. */
        iter++;
        if ((iter % 5000000U) == 0U) {
            klogf("[LOOP] iter=%u ticks=%u sys=%u cfg=%u\n", (unsigned)iter,
                  (unsigned)tick, (unsigned)s_system_ticks,
                  (unsigned)usb_is_configured());
        }
    }
}
