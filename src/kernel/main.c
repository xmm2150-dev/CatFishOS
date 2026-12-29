/*
 * main.c - CatFishOS kernel entry (kmain), called from start.S after stacks/BSS.
 *
 * Inherited state from open_psi_ram (RAM_EXEC): SDRAM initialized,
 * D-cache off, MMU off, CPU in SVC32 with IRQ/FIQ masked, USB
 * soft-disconnected.
 *
 * Boot sequence:
 *   1. mm_init() + log_init() + ipc_init()
 *   2. USB DWC2 cold-init & bounded wait for host enumeration (log sink)
 *   3. icu_init() (ITCM 0xFFFF0000 high vectors + ICU global enable)
 *   4. mmu_init() (1:1 ARMv5 L1/L2 page tables + D-Cache + branch prediction)
 *   5. time_init() (CAPCOM ch7 @ 250 Hz on ICU src 51 + 26 MHz poll timer)
 *   6. irq_enable()
 *   7. Driver init & IPC port bindings -> ipc_run() event-driven dispatcher
 */

#if CATFISHOS_CONFIG_AUDIO
#include "audio.h"
#endif
#include "board_power.h"
#include "delay.h"
#include "dwc2.h"
#include "fbcon.h"
#if CATFISHOS_CONFIG_FMR
#include "fmr.h"
#endif
#if CATFISHOS_CONFIG_WIFI
#include "wifi.h"
#include "wifi_hw.h"
#include "net.h"
#include "wifi_svc.h"
#endif
#include "i2c.h"
#include "icu.h"
#include "ipc.h"
#include "irq.h"
#include "kpd.h"
#include "lcd.h"
#include "log.h"
#include "mm.h"
#include "mmio.h"
#include "mmu.h"
#include "onenand_ro.h"
#include "panic.h"
#include "pm.h"
#include "pmu.h"
#include "rtc.h"
#if CATFISHOS_CONFIG_SD
#include "sd.h"
#endif
#include "shell.h"
#include "syscall.h"
#include "thread.h"
#include "time.h"
#include "tsp.h"
#include "ui_abi.h"
#include "ui_host.h"

#include <stddef.h>

#define KERNEL_TIMER_COOKIE_HEARTBEAT 1U
#define KERNEL_TIMER_COOKIE_PMU       2U
#define KERNEL_TIMER_COOKIE_AUDIO     3U

struct usb_svc_state {
    int      ready;
    int      irq_registered;
    uint32_t retry_timer_id;
};

static uint32_t s_pmu_timer_id;
#if CATFISHOS_CONFIG_AUDIO
static uint32_t s_audio_timer_id;
#endif

static void on_input_event(const struct ipc_msg *msg, void *ctx) {
    (void)ctx;
    if (msg == NULL) {
        return;
    }
    if (pm_is_sleeping()) {
        if (msg->type == IPC_MSG_KEY_DOWN &&
            (msg->arg[0] == KPD_KEY_POWER || msg->arg[0] == KPD_KEY_HOME)) {
            pm_wake();
        }
        return;
    }
    if (msg->type == IPC_MSG_KEY_DOWN && msg->arg[0] == KPD_KEY_POWER) {
        pm_enter_sleep();
        return;
    }
    pm_note_activity();
    if (log_get_input_trace()) {
        if (msg->type == IPC_MSG_KEY_DOWN || msg->type == IPC_MSG_KEY_UP) {
            uint8_t key = (uint8_t)msg->arg[0];
            uint32_t pressed = msg->arg[1];
            uint32_t mask = msg->arg[2];
            uint32_t irq_hits = msg->arg[3];
            klogf("[KPD] %s %s (mask=%x irq=%u)\n",
                  (pressed != 0U) ? "DOWN" : "UP",
                  kpd_key_name(key),
                  (unsigned)mask,
                  (unsigned)irq_hits);
        } else if (msg->type == IPC_MSG_TOUCH_DOWN || msg->type == IPC_MSG_TOUCH_UP) {
            const char *ev = (msg->type == IPC_MSG_TOUCH_DOWN) ? "DOWN" : "UP";
            klogf("[TSP] %s x=%u y=%u st=%x irq=%u\n",
                  ev, (unsigned)msg->arg[0], (unsigned)msg->arg[1],
                  (unsigned)msg->arg[2], (unsigned)msg->arg[3]);
        } else if (msg->type == IPC_MSG_TOUCH_MOVE) {
            klog_dbg("[TSP] MOVE x=%u y=%u st=%x irq=%u\n",
                     (unsigned)msg->arg[0], (unsigned)msg->arg[1],
                     (unsigned)msg->arg[2], (unsigned)msg->arg[3]);
        } else if (msg->type == IPC_MSG_TOUCHKEY_DOWN || msg->type == IPC_MSG_TOUCHKEY_UP) {
            const char *ev = (msg->type == IPC_MSG_TOUCHKEY_DOWN) ? "DOWN" : "UP";
            klogf("[TKEY] %s %s (key=%u raw=%x irq=%u)\n",
                  ev, tsp_key_name((uint8_t)msg->arg[0]),
                  (unsigned)msg->arg[0], (unsigned)msg->arg[2],
                  (unsigned)msg->arg[3]);
        }
    }
    ui_host_handle_input(msg);
}

static void on_pm_resched_pmu(uint32_t interval_ms) {
    if (s_pmu_timer_id != 0U) {
        (void)ipc_timer_cancel(s_pmu_timer_id);
        s_pmu_timer_id = 0U;
    }
    if (interval_ms > 0U && ipc_is_initialized()) {
        (void)ipc_timer_add(IPC_PORT_KERNEL, interval_ms, 1,
                            KERNEL_TIMER_COOKIE_PMU, &s_pmu_timer_id);
    }
}

static int tsp_bus_init(void) {
    return i2c_init(I2C_BUS_TSP);
}
static int tsp_bus_probe(uint8_t addr7) {
    return i2c_probe(I2C_BUS_TSP, addr7);
}
static int tsp_bus_write(uint8_t addr7, const uint8_t *buf, uint32_t len) {
    return i2c_write(I2C_BUS_TSP, addr7, buf, len);
}
static int tsp_bus_read(uint8_t addr7, uint8_t *buf, uint32_t len) {
    return i2c_read(I2C_BUS_TSP, addr7, buf, len);
}
static int pmu_bus_write(uint8_t addr7, const uint8_t *buf, uint32_t len) {
    return i2c_write(I2C_BUS_PMU, addr7, buf, len);
}
static int pmu_bus_write_read(uint8_t addr7, const uint8_t *tx, uint32_t tx_len,
                              uint8_t *rx, uint32_t rx_len) {
    return i2c_write_read(I2C_BUS_PMU, addr7, tx, tx_len, rx, rx_len);
}

static void lcd_wait_dcc_irq(volatile const int *done_flag) {
    if (!irq_enabled()) {
        return;
    }
    uint32_t start_ms = uptime_ms();
    while (*done_flag == 0) {
        if (!lcd_is_busy() && (uint32_t)(uptime_ms() - start_ms) > 0U) {
            return;
        }
        if ((uint32_t)(uptime_ms() - start_ms) >= 100U) {
            return;
        }
        uint32_t flags = irq_save();
        if (*done_flag == 0) {
            time_cpu_idle_wfi();
        }
        irq_restore(flags);
    }
}

#if CATFISHOS_CONFIG_SD
static void sd_wait_irq(volatile const uint32_t *status, uint32_t mask,
                        uint32_t timeout_ms) {
    if (!irq_enabled()) {
        return;
    }
    uint32_t start_ms = uptime_ms();
    while ((*status & mask) == 0U) {
        if ((uint32_t)(uptime_ms() - start_ms) >= timeout_ms) {
            return;
        }
        uint32_t flags = irq_save();
        if ((*status & mask) == 0U) {
            time_cpu_idle_wfi();
        }
        irq_restore(flags);
    }
}
#endif

static const struct tsp_ops s_tsp_ops = {
    .tsp_bus_init   = tsp_bus_init,
    .tsp_probe      = tsp_bus_probe,
    .tsp_write      = tsp_bus_write,
    .tsp_read       = tsp_bus_read,
    .pmu_write      = pmu_bus_write,
    .pmu_write_read = pmu_bus_write_read,
    .delay_ms       = msleep
};

static const struct pmu_ops s_pmu_ops = {
    .i2c_write       = pmu_bus_write,
    .i2c_write_read  = pmu_bus_write_read,
    .battery_present = pmu_battery_present,
    .delay_ms        = msleep
};

#if CATFISHOS_CONFIG_AUDIO
static void audio_sync_timer(void) {
    struct audio_state st;
    audio_get_state(&st);
    int need_timer = (st.tone_active || st.pcm_tx_active || st.pcm_rx_active ||
                      st.loopback);
    if (need_timer && s_audio_timer_id == 0U) {
        int trc = ipc_timer_add(IPC_PORT_AUDIO, TIME_TICK_MS, 1,
                                KERNEL_TIMER_COOKIE_AUDIO, &s_audio_timer_id);
        if (trc != IPC_OK) {
            klogf("[AUDIO] ipc_timer_add failed rc=%d\n", trc);
        }
    } else if (!need_timer && s_audio_timer_id != 0U) {
        (void)ipc_timer_cancel(s_audio_timer_id);
        s_audio_timer_id = 0U;
    }
}

static void on_audio_driver_evt(uint32_t evt, uint32_t arg) {
    struct ipc_msg msg = {
        .type = IPC_MSG_IRQ_EVENT,
        .src  = IPC_PORT_AUDIO,
        .dst  = IPC_PORT_AUDIO,
        .arg  = { evt, arg, 0U, 0U }
    };
    if (evt == AUDIO_EVT_SYNC) {
        int want = (arg != 0U);
        if ((want && s_audio_timer_id == 0U) || (!want && s_audio_timer_id != 0U)) {
            (void)ipc_send(IPC_PORT_AUDIO, &msg);
        }
        return;
    }
    (void)ipc_send_from_isr(IPC_PORT_AUDIO, &msg);
}

static void audio_log_cb(const char *tag, uint32_t a, uint32_t b, uint32_t c) {
    klogf("[AUDIO] %s %x %x %x\n", tag, (unsigned)a, (unsigned)b, (unsigned)c);
}

static const struct audio_ops s_audio_ops = {
    .msleep   = msleep,
    .udelay   = udelay,
    .on_event = on_audio_driver_evt,
    .log      = audio_log_cb,
    .alloc    = kmalloc,
    .free     = kfree
};

static void on_audio_event(const struct ipc_msg *msg, void *ctx) {
    (void)ctx;
    if (msg == NULL) {
        return;
    }
    if (msg->type == IPC_MSG_IRQ_EVENT) {
        audio_handle_event(msg->arg[0]);
        audio_sync_timer();
    } else if (msg->type == IPC_MSG_TIMER_ALARM &&
               msg->arg[1] == KERNEL_TIMER_COOKIE_AUDIO) {
        audio_tick(TIME_TICK_MS);
        audio_sync_timer();
    }
}
#endif /* CATFISHOS_CONFIG_AUDIO */

#if CATFISHOS_CONFIG_FMR
static int fmr_audio_cb(int on, int speaker) {
#if CATFISHOS_CONFIG_AUDIO
    if (on) {
        (void)audio_set_route(speaker ? AUDIO_ROUTE_SPK : AUDIO_ROUTE_HS);
    }
    return audio_set_fm_bypass(on);
#else
    (void)on;
    (void)speaker;
    return 0;
#endif
}

static int fmr_dsp_w4_cb(uint16_t w4) {
#if CATFISHOS_CONFIG_AUDIO
    return audio_set_fm_cmd23_w4(w4);
#else
    (void)w4;
    return 0;
#endif
}

static const struct fmr_ops s_fmr_ops = {
    .msleep        = msleep,
    .udelay        = udelay,
    .set_audio_fm  = fmr_audio_cb,
    .set_dsp_w4    = fmr_dsp_w4_cb,
    .set_dvfs_hold = time_dvfs_hold
};
#endif /* CATFISHOS_CONFIG_FMR */

static void on_usb_event(const struct ipc_msg *msg, void *ctx) {
    struct usb_svc_state *st = (struct usb_svc_state *)ctx;
    if (msg == NULL || st == NULL) {
        return;
    }
    if (msg->type == IPC_MSG_IRQ_EVENT) {
        usb_poll_ep0();
        (void)dwc2_poll_rx();
        log_flush_poll();
        dwc2_irq_service_complete();
    } else if (msg->type == IPC_MSG_TIMER_ALARM && !st->ready) {
        if (usb_log_init() == 0) {
            st->ready = 1;
            if (st->irq_registered) {
                dwc2_irq_enable(1);
            }
            if (st->retry_timer_id != 0U) {
                (void)ipc_timer_cancel(st->retry_timer_id);
                st->retry_timer_id = 0U;
            }
            struct ipc_msg ready_msg = {
                .type = IPC_MSG_USB_READY,
                .src = IPC_PORT_USB,
                .dst = IPC_PORT_KERNEL
            };
            (void)ipc_send(IPC_PORT_KERNEL, &ready_msg);
        }
    }
}

static void on_kernel_event(const struct ipc_msg *msg, void *ctx) {
    (void)ctx;
    if (msg == NULL) {
        return;
    }
    if (msg->type == IPC_MSG_TIMER_ALARM &&
        msg->arg[1] == KERNEL_TIMER_COOKIE_HEARTBEAT) {
        struct ipc_stats st;
        ipc_get_stats(&st);
        klog_dbg("[HB] up=%ums ticks=%u irq_hits=%u ep0_to=%u ep0_ovr=%u ipc=%u/%u wfi=%u heap=%uB\n",
                 (unsigned)uptime_ms(),
                 (unsigned)time_ticks(),
                 (unsigned)icu_dbg_hits[ICU_SRC_CAPCOM_CC0],
                 (unsigned)dwc2_ep0_timeouts(),
                 (unsigned)dwc2_ep0_overruns(),
                 (unsigned)st.sent,
                 (unsigned)st.dispatched,
                 (unsigned)st.wfi_sleeps,
                 (unsigned)mm_used_bytes());
    } else if (msg->type == IPC_MSG_TIMER_ALARM &&
               msg->arg[1] == KERNEL_TIMER_COOKIE_PMU) {
        pmu_poll();
        struct pmu_state pst;
        pmu_get_state(&pst);
        pm_record_battery_sample(uptime_ms(), pst.battery_pct, pst.vbat_valid, pst.charging);
    } else if (msg->type == IPC_MSG_TIMER_ALARM &&
               msg->arg[1] == PM_TIMER_COOKIE_IDLE) {
        pm_handle_timer(msg);
    } else if (msg->type == UI_MSG_HOST_DIED) {
        klog_err("[UI] USR32 ui_srv died (tid=%u), restarting...\n",
                 (unsigned)msg->arg[0]);
        (void)ui_host_restart();
    }
}

static void boot_usb_early(struct usb_svc_state *usb_state) {
    /* usb_log_init() hard-fails on an unexpected GSNPSID or a GRSTCTL
     * timeout.  Give a bounded window for host re-enumeration when tethered,
     * but never wedge boot if no USB host is attached (standalone/battery
     * boot must still bring up ICU, timer, LCD console and keypad). */
    usb_state->ready = 0;
    usb_state->irq_registered = 0;
    usb_state->retry_timer_id = 0U;
    for (uint32_t attempt = 0U; attempt < 3U; attempt++) {
        if (usb_log_init() == 0) {
            usb_state->ready = 1;
            break;
        }
        for (volatile uint32_t i = 0U; i < 200000U; i++) {
        }
    }
    if (usb_state->ready) {
        /* Pre-time_init()/pre-IRQ wait so early boot logs work before ICU/timer. */
        for (uint32_t wait = 0U; wait < 350000U && !usb_is_configured(); wait++) {
            usb_poll_ep0();
            log_flush_poll();
        }
    }
}

static void boot_core_platform(struct usb_svc_state *usb_state,
                               uint32_t cpsr_entry, uint32_t sctlr_entry) {
    if (icu_init() != 0) {
        panic("icu_init failed\n");
    }
    if (mmu_init() != 0) {
        panic("mmu_init failed\n");
    }
    if (time_init() != 0) {
        panic("time_init failed\n");
    }
    platform_delay_set_hooks(udelay, msleep);
    dwc2_set_uptime_hook(uptime_ms);
    irq_enable();
    sched_start();
    syscall_init();

    (void)ipc_port_bind(IPC_PORT_USB, on_usb_event, usb_state);
    dwc2_set_event_port(IPC_PORT_USB);
    if (icu_register(ICU_SRC_USB, usb_irq_handler, 6U) == 0) {
        usb_state->irq_registered = 1;
        if (usb_state->ready) {
            dwc2_irq_enable(1);
        }
    } else {
        klog_err("[USB] icu9 register failed (polled fallback)\n");
    }

    uint32_t vec_base = ((cp15_read_c1() & (1U << 13)) != 0U) ? ITCM_VECTOR_BASE : 0U;
    uint32_t cpu_khz = time_cpu_khz();
    uint32_t cpu_mhz = (cpu_khz + 500U) / 1000U;
    uint32_t scu_mhz = (time_scu_cpu_khz() + 500U) / 1000U;
    klog_info("[BOOT] core up (vec=%x, mmu=%u, dc=%u, cpu=%uMHz, %uHz tick, usb_irq=%u, heap=%u MiB)\n",
              (unsigned)vec_base,
              (unsigned)mmu_is_enabled(),
              (unsigned)mmu_dcache_enabled(),
              (unsigned)cpu_mhz,
              (unsigned)TIME_HZ,
              (unsigned)dwc2_irq_is_enabled(),
              (unsigned)(mm_free_bytes() / (1024U * 1024U)));
    klog_dbg("[BOOT] entry cpsr=%x sctlr=%x cur_sctlr=%x heap=%uB cpu=%ukHz pll=%uMHz\n",
             (unsigned)cpsr_entry, (unsigned)sctlr_entry,
             (unsigned)cp15_read_c1(), (unsigned)mm_total_bytes(),
             (unsigned)cpu_khz, (unsigned)scu_mhz);
    log_flush_sync(2000000U);
}

static void boot_display(void) {
    /* LCD panel bring-up: wire battery guard + SDRAM framebuffer before lcd_init(). */
    lcd_set_battery_check_hook(pmu_battery_present);
    lcd_set_dma_wait_hook(lcd_wait_dcc_irq);
    uint16_t *lcd_fb = (uint16_t *)kmalloc_aligned(LCD_FB_ALLOC_BYTES, 4096U);
    if (lcd_fb != NULL) {
        lcd_attach_framebuffer(lcd_fb);
        klog_dbg("[LCD] fb attached @%x (%uB)\n",
                 (unsigned)(uintptr_t)lcd_fb, (unsigned)LCD_FRAMEBUFFER_BYTES);
    } else {
        klog_err("[LCD] fb alloc failed, continuing with line-buffered DMA\n");
    }
    if (lcd_init() == LCD_OK) {
        if (icu_register(ICU_SRC_DCC_FRM, lcd_dcc_frm_irq_handler, 6U) == 0) {
            lcd_irq_enable(1);
        } else {
            klog_err("[LCD] icu99 register failed (polled DMA fallback)\n");
        }
    } else {
        klog_err("[LCD] panel bring-up incomplete (see step above)\n");
    }
    log_flush_sync(200000U);
}

#if CATFISHOS_CONFIG_AUDIO
static void boot_audio(void) {
    int aud_bind_rc = ipc_port_bind(IPC_PORT_AUDIO, on_audio_event, NULL);
    if (aud_bind_rc != IPC_OK) {
        klogf("[AUDIO] ipc_port_bind failed rc=%d\n", aud_bind_rc);
    }
    audio_set_ops(&s_audio_ops);
    int aud_rc = audio_init();
    struct audio_state ast;
    audio_get_state(&ast);
    if (aud_rc == AUDIO_OK) {
        static const uint32_t k_dsp_irqs[4] = {
            ICU_SRC_DSP_INT2, ICU_SRC_DSP_INT3, ICU_SRC_DSP_INT6, ICU_SRC_DSP_INT7
        };
        for (uint32_t i = 0U; i < 4U; i++) {
            if (icu_register(k_dsp_irqs[i], audio_dsp_irq_handler, 6U) == 0) {
                (void)icu_enable(k_dsp_irqs[i]);
            }
        }
        klog_info("[AUDIO] TeakLite DSP booted rev=%x id=%x ver=%x fw=%uB (%u secs)\n",
                  (unsigned)ast.chip_rev, (unsigned)ast.dsp_id,
                  (unsigned)ast.dsp_ver, (unsigned)ast.fw_bytes,
                  (unsigned)ast.fw_sections);
    } else {
        klog_info("[AUDIO] DSP init failed (rc=%d stage=%u detail=%x id=%x stat=%x probe=%x; run 'audio dbg')\n",
                  aud_rc, (unsigned)ast.fail_stage, (unsigned)ast.fail_detail,
                  (unsigned)ast.dsp_id, (unsigned)ast.last_d2a_stat,
                  (unsigned)ast.fail_ram_probe);
    }
}
#endif /* CATFISHOS_CONFIG_AUDIO */

static void boot_peripherals(void) {
    (void)ipc_port_bind(IPC_PORT_INPUT, on_input_event, NULL);
    (void)ipc_port_bind(IPC_PORT_KERNEL, on_kernel_event, NULL);
    shell_init();
    klog_info("[SHELL] ipc port %u ready (type 'help' via usb -i)\n",
              (unsigned)IPC_PORT_SHELL);

    (void)rtc_init();
    if (kpd_init() == KPD_OK) {
        if (icu_register(ICU_SRC_KPD, kpd_irq_handler, 6U) == 0) {
            kpd_irq_enable(1);
        } else {
            klog_err("[KPD] icu71 register failed\n");
        }
    } else {
        klog_err("[KPD] init failed\n");
    }

    i2c_set_lock_hooks(sched_preempt_disable, sched_preempt_enable);
    (void)i2c_init(I2C_BUS_TSP);
    (void)i2c_init(I2C_BUS_PMU);
    /* Register PMU shared GPO arbiter before tsp_init() so BOARD_GPO_USER_TSP
     * is refcounted and Wi-Fi/BT power-off cannot cut VTOUCH_2.9V. */
    pmu_set_ops(&s_pmu_ops);
    board_power_set_gpo_handler(pmu_gpo_rail_set);
    int pmu_rc = pmu_init();
    if (pmu_rc == PMU_OK) {
        struct pmu_state pst;
        pmu_get_state(&pst);
        klog_info("[PMU] MAX8985 id=%x chg=%s(%u) vbat=%umV (%u%%) bat=%u\n",
                  (unsigned)pst.dev_id,
                  pmu_chg_name(pst.charger_type),
                  (unsigned)pst.charging,
                  (unsigned)pst.vbat_mv,
                  (unsigned)pst.battery_pct,
                  (unsigned)pst.battery_ok);
    } else {
        klog_err("[PMU] init failed (%d)\n", pmu_rc);
    }
    tsp_set_ops(&s_tsp_ops);
    if (tsp_init() == TSP_OK) {
        if (icu_register(ICU_SRC_EINT9, tsp_irq_handler, 6U) == 0) {
            tsp_irq_enable(1);
        } else {
            klog_err("[TSP] icu30 register failed\n");
        }
    }
#if CATFISHOS_CONFIG_AUDIO
    boot_audio();
#endif
#if CATFISHOS_CONFIG_FMR
    fmr_set_ops(&s_fmr_ops);
    int fmr_rc = fmr_init();
    {
        struct fmr_state fst;
        fmr_get_state(&fst);
        if (fmr_rc == FMR_OK && fst.hw_present) {
            klog_info("[FMR] present id=%x 2f92=%x 2f9e=%x 2fa0=%x\n",
                      (unsigned)fst.raw_2fa8,
                      (unsigned)fst.raw_2f92,
                      (unsigned)fst.raw_2f9e,
                      (unsigned)fst.raw_2fa0);
        } else {
            klog_info("[FMR] unprobed/absent rc=%d present=%u id=%x\n",
                      fmr_rc, (unsigned)fst.hw_present, (unsigned)fst.raw_2fa8);
        }
    }
#endif
#if CATFISHOS_CONFIG_WIFI
    int wifi_rc = wifi_init(wifi_ar6k_get_ops());
    net_init();
    {
        struct wifi_usif_probe wp;
        int wprc = wifi_probe_usif(&wp);
        if (wifi_rc == WIFI_OK && wprc == WIFI_OK && wp.bus_ok) {
            klog_info("[WIFI] USIF2=%x ok clc_stat=%x clc=%x (powered=0)\n",
                      (unsigned)WIFI_USIF_BASE,
                      (unsigned)wp.id,
                      (unsigned)wp.clc);
        } else {
            klog_err("[WIFI] USIF2 probe failed init_rc=%d probe_rc=%d ok=%u clc_stat=%x clc=%x\n",
                     wifi_rc, wprc, (unsigned)wp.bus_ok,
                     (unsigned)wp.id, (unsigned)wp.clc);
        }
    }
    if (wifi_svc_init() != WIFI_SVC_OK) {
        klog_err("[WIFI] wifi_svc_init failed (sync shell fallback)\n");
    }
#endif
#if CATFISHOS_CONFIG_SD
    sd_set_irq_wait(sd_wait_irq);
    if (icu_register(ICU_SRC_SDMMC, sd_irq_handler, 6U) == 0) {
        (void)icu_enable(ICU_SRC_SDMMC);
    } else {
        klog_err("[SD] icu96 register failed\n");
    }
#endif
    if (lcd_framebuffer() != NULL && ui_host_init() != 0) {
        if (fbcon_init(FBCON_COLOR_WHITE, FBCON_COLOR_BLACK) == 0) {
            klog_info("[FBCON] 30x40 console active\n");
        }
    }
    log_flush_sync(200000U);
}

static void boot_power_and_timers(struct usb_svc_state *usb_state) {
    if (!usb_state->ready) {
        (void)ipc_timer_add(IPC_PORT_USB, 5000U, 1, 0U, &usb_state->retry_timer_id);
    }
    (void)ipc_timer_add(IPC_PORT_KERNEL, PM_PMU_ACTIVE_MS, 1,
                        KERNEL_TIMER_COOKIE_PMU, &s_pmu_timer_id);
    pm_init();
    struct pmu_state pst;
    pmu_get_state(&pst);
    pm_record_battery_sample(uptime_ms(), pst.battery_pct, pst.vbat_valid, pst.charging);
    static const struct pm_hooks pm_hooks = {
        .on_display_dim   = ui_host_on_pm_dim,
        .on_display_undim = ui_host_on_pm_undim,
        .on_display_sleep = ui_host_on_pm_sleep,
        .on_display_wake  = ui_host_on_pm_wake,
        .on_pmu_resched   = on_pm_resched_pmu
    };
    pm_set_hooks(&pm_hooks);
    if (CATFISHOS_DEBUG) {
        (void)ipc_timer_add(IPC_PORT_KERNEL, 5000U, 1,
                            KERNEL_TIMER_COOKIE_HEARTBEAT, NULL);
    }
}

void kmain(void) {
    uint32_t cpsr_entry;
    __asm__ volatile ("mrs %0, CPSR" : "=r" (cpsr_entry));
    uint32_t sctlr_entry = cp15_read_c1();

    mm_init();
    log_init();
    ipc_init();
    sched_init();
    ipc_set_idle_hook(log_ipc_idle_step, NULL);

    static struct usb_svc_state usb_state;
    boot_usb_early(&usb_state);
    boot_core_platform(&usb_state, cpsr_entry, sctlr_entry);
    boot_display();
    boot_peripherals();
    boot_power_and_timers(&usb_state);

#if CATFISHOS_CONFIG_AUDIO
    /* Start boot chime only after ui_init()/pm_init() so IPC immediately paces
     * 5 ms INT6 PCM TX frames instead of bursting queued frames into DSP. */
    struct audio_state ast;
    audio_get_state(&ast);
    if (ast.dsp_booted) {
        (void)audio_play_chime(AUDIO_CHIME_BOOT);
        audio_sync_timer();
    }
#endif

    klog_info("[BOOT] CatFishOS ready\n");
    ipc_run();
}
