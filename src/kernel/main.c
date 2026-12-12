/*
 * main.c - open_os kernel entry (kmain), called from start.S after stacks/BSS.
 *
 * Inherited state from open_psi_ram (RAM_EXEC): SDRAM initialized,
 * D-cache off, MMU off, CPU in SVC32 with IRQ/FIQ masked, USB
 * soft-disconnected.
 *
 * Boot sequence:
 *   1. mm_init() + log_init()
 *   2. USB DWC2 cold-init & wait for host enumeration (log sink)
 *   3. icu_init() (VBAR + ICU global enable)
 *   4. time_init() (CAPCOM ch7 @ 100 Hz on ICU src 51 + 26 MHz poll timer)
 *   5. irq_enable()
 *   6. Driver init hooks -> idle WFI / USB-log loop
 */

#include "dwc2.h"
#include "icu.h"
#include "irq.h"
#include "lcd.h"
#include "log.h"
#include "mm.h"
#include "mmio.h"
#include "panic.h"
#include "time.h"

void kmain(void) {
    uint32_t cpsr_entry;
    __asm__ volatile ("mrs %0, CPSR" : "=r" (cpsr_entry));
    uint32_t sctlr_entry = cp15_read_c1();

    mm_init();
    log_init();

    /* usb_log_init() hard-fails on an unexpected GSNPSID or a GRSTCTL
     * timeout.  Back off between retries: a hot `while (init() != 0) {}`
     * hammers the DWC2/PHY/PMU blocks at full CPU speed with no time for
     * the core to settle, and floods the bus the host is resetting. */
    while (usb_log_init() != 0) {
        for (volatile uint32_t i = 0U; i < 2000000U; i++) {
        }
    }
    while (!usb_is_configured()) {
        usb_poll_ep0();
        log_flush_poll();
    }

    if (icu_init() != 0) {
        panic("icu_init failed\n");
    }
    if (time_init() != 0) {
        panic("time_init failed\n");
    }
    irq_enable();

    klog_info("[BOOT] open_os ready (vbar=%x, %uHz tick, heap=%u MiB)\n",
              (unsigned)cp15_read_vbar(),
              (unsigned)TIME_HZ,
              (unsigned)(mm_free_bytes() / (1024U * 1024U)));
    klog_dbg("[BOOT] entry cpsr=%x sctlr=%x cur_sctlr=%x heap=%uB\n",
             (unsigned)cpsr_entry, (unsigned)sctlr_entry,
             (unsigned)cp15_read_c1(), (unsigned)mm_total_bytes());

    /* LCD panel bring-up.  Stage 1 is a read-only probe (own log stage
     * markers, no MMIO writes): docs/LCD.md §10 step 1, run one stage at
     * a time per docs/BRINGUP.md because an access to an unclocked block
     * hangs the AHB with no recoverable timeout.  Panel init (lcd_init)
     * is wired in the next run, after this probe's log is reviewed. */
    if (lcd_bringup_probe() != LCD_OK) {
        klog_err("[LCD] probe failed, continuing without panel\n");
    }

    uint32_t last_hb_tick = 0U;
    for (;;) {
        log_service_or_wfi();

        if (OPEN_OS_DEBUG) {
            uint32_t now = time_ticks();
            if ((uint32_t)(now - last_hb_tick) >= (TIME_HZ * 5U)) {
                last_hb_tick = now;
                klog_dbg("[HB] up=%ums ticks=%u irq_hits=%u ep0_to=%u ep0_ovr=%u heap=%uB\n",
                         (unsigned)uptime_ms(),
                         (unsigned)now,
                         (unsigned)icu_dbg_hits[ICU_SRC_CAPCOM_CC0],
                         (unsigned)dwc2_ep0_timeouts(),
                         (unsigned)dwc2_ep0_overruns(),
                         (unsigned)mm_used_bytes());
            }
        }
    }
}
