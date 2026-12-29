/*
 * ui_host.c - SVC32 host & SYS_UI_CTL backend for the isolated USR32 UI process.
 *
 * Owns privileged resources (LCD present/backlight, timers, kernel/driver state,
 * voice-recorder PCM heap buffers, and BC1 wallpaper assets in kernel .rodata).
 * Communicates with ui_srv exclusively via IPC events and SYS_UI_CTL with
 * copy_from_user() / copy_to_user() / mmu_validate_user_range_as().
 */
#include "ui_host.h"
#include "ui_abi.h"
#include "ui_wp_dec.h"

#if CATFISHOS_CONFIG_AUDIO
#include "audio.h"
#endif
#include "build_info.h"
#include "dwc2.h"
#if CATFISHOS_CONFIG_FMR
#include "fmr.h"
#endif
#include "icu.h"
#include "irq.h"
#include "kpd.h"
#include "lcd.h"
#include "log.h"
#include "mm.h"
#include "mmu.h"
#include "onenand_ro.h"
#include "pm.h"
#include "pmu.h"
#include "rtc.h"
#include "syscall.h"
#include "thread.h"
#include "time.h"
#include "tsp.h"
#if CATFISHOS_CONFIG_WIFI
#include "net.h"
#include "wifi.h"
#include "wifi_svc.h"
#endif

#include <stddef.h>

_Static_assert(UI_W == LCD_WIDTH && UI_H == LCD_HEIGHT,
               "UI dimensions must match LCD dimensions");
_Static_assert(UI_KEY_HOME == KPD_KEY_HOME && UI_KEY_POWER == KPD_KEY_POWER &&
               UI_KEY_VOL_UP == KPD_KEY_VOL_UP && UI_KEY_VOL_DN == KPD_KEY_VOL_DN,
               "UI_KEY_* must match KPD_KEY_*");
_Static_assert(UI_BEZEL_MENU == TSP_KEY_LEFT && UI_BEZEL_BACK == TSP_KEY_RIGHT,
               "UI_BEZEL_* must match TSP_KEY_*");
_Static_assert(UI_CHG_TA == PMU_CHG_TA, "UI_CHG_TA must match PMU_CHG_TA");
_Static_assert(sizeof(struct ui_bat_sample) == sizeof(struct pm_bat_sample),
               "ui_bat_sample and pm_bat_sample layout must match");
_Static_assert(offsetof(struct ui_bat_sample, uptime_s) == offsetof(struct pm_bat_sample, uptime_s) &&
               offsetof(struct ui_bat_sample, pct) == offsetof(struct pm_bat_sample, pct) &&
               offsetof(struct ui_bat_sample, flags) == offsetof(struct pm_bat_sample, flags),
               "ui_bat_sample offsets must match pm_bat_sample");
#if CATFISHOS_CONFIG_AUDIO
_Static_assert(AUDIO_ERR_TIMEOUT == -5 && AUDIO_ERR_NOMEM == -6,
               "ui_services_usr.c audio error codes must match audio.h");
#endif

#define UI_HOST_UID       1000U
#define UI_HOST_GID       1000U
#define UI_HOST_CAPS      (CAP_DEVICE_LCD | CAP_LOG_WRITE | CAP_IPC_INPUT | CAP_IPC_KERNEL)
#define UI_HOST_MAX_TMR   16U
#define UI_HOST_LOG_CHUNK 2048U

extern void ui_usr_entry(void *arg);

static volatile thread_id_t s_ui_tid;
static volatile ipc_port_t  s_ui_port = IPC_PORT_NONE;
static ipc_port_t           s_ui_timer_port = IPC_PORT_NONE;
static uint32_t             s_ui_timers[UI_HOST_MAX_TMR];
static uint8_t              s_ui_active;
static uint8_t              s_ui_theme = (uint8_t)UI_THEME_GINGERBREAD;
static uint8_t              s_ui_backlight = 100U;
static struct ui_device_info s_dev_info;
static uint8_t              s_dev_info_loaded;
static char                 s_log_tmp[UI_HOST_LOG_CHUNK];

static void copy_cstr_cap(char *dst, size_t cap, const char *src) {
    if (dst == NULL || cap == 0U) {
        return;
    }
    size_t i = 0U;
    if (src != NULL) {
        while (src[i] != '\0' && i + 1U < cap) {
            dst[i] = src[i];
            i++;
        }
    }
    dst[i] = '\0';
}

static void ensure_device_info(void) {
    if (s_dev_info_loaded) {
        return;
    }
    s_dev_info_loaded = 1U;
    struct onenand_device_info raw;
    (void)onenand_ro_read_device_info(&raw);
    s_dev_info.has_onenand_ids = raw.has_onenand_ids;
    s_dev_info.onenand_manuf_id = raw.onenand_manuf_id;
    s_dev_info.onenand_dev_id = raw.onenand_dev_id;
    copy_cstr_cap(s_dev_info.model, sizeof(s_dev_info.model), raw.model);
    copy_cstr_cap(s_dev_info.csc, sizeof(s_dev_info.csc), raw.csc);
    copy_cstr_cap(s_dev_info.mfg_date, sizeof(s_dev_info.mfg_date), raw.mfg_date);
    copy_cstr_cap(s_dev_info.stock_fw, sizeof(s_dev_info.stock_fw), raw.stock_fw);
    copy_cstr_cap(s_dev_info.flash_serial, sizeof(s_dev_info.flash_serial), raw.flash_serial);
    copy_cstr_cap(s_dev_info.nand_part, sizeof(s_dev_info.nand_part), raw.nand_part);
    copy_cstr_cap(s_dev_info.board_rev, sizeof(s_dev_info.board_rev), raw.board_rev);
    copy_cstr_cap(s_dev_info.product_code, sizeof(s_dev_info.product_code), raw.product_code);
    copy_cstr_cap(s_dev_info.serial_no, sizeof(s_dev_info.serial_no), raw.serial_no);
    copy_cstr_cap(s_dev_info.imei1, sizeof(s_dev_info.imei1), raw.imei1);
    copy_cstr_cap(s_dev_info.imei2, sizeof(s_dev_info.imei2), raw.imei2);
    copy_cstr_cap(s_dev_info.bb_hwid, sizeof(s_dev_info.bb_hwid), raw.bb_hwid);
    if (s_dev_info.model[0] == '\0') {
#ifdef CATFISHOS_DEVICE_NAME
        copy_cstr_cap(s_dev_info.model, sizeof(s_dev_info.model), CATFISHOS_DEVICE_NAME);
#else
        copy_cstr_cap(s_dev_info.model, sizeof(s_dev_info.model), "GT-S5222");
#endif
    }
}

/* ---------- Timer Tracking & Forwarding ---------- */

static void cancel_all_ui_timers(void) {
    for (uint32_t i = 0U; i < UI_HOST_MAX_TMR; i++) {
        uint32_t id = s_ui_timers[i];
        if (id != 0U) {
            s_ui_timers[i] = 0U;
            (void)ipc_timer_cancel(id);
        }
    }
}

static void track_ui_timer(uint32_t id) {
    if (id == 0U) {
        return;
    }
    for (uint32_t i = 0U; i < UI_HOST_MAX_TMR; i++) {
        if (s_ui_timers[i] == 0U) {
            s_ui_timers[i] = id;
            return;
        }
    }
}

static void untrack_ui_timer(uint32_t id) {
    for (uint32_t i = 0U; i < UI_HOST_MAX_TMR; i++) {
        if (s_ui_timers[i] == id) {
            s_ui_timers[i] = 0U;
        }
    }
}

static void post_ui_msg(const struct ipc_msg *msg) {
    uint32_t flags = irq_save();
    ipc_port_t dst = s_ui_port;
    irq_restore(flags);
    if (dst != IPC_PORT_NONE && msg != NULL) {
        (void)ipc_send(dst, msg);
    }
}

static void on_ui_timer_event(const struct ipc_msg *msg, void *ctx) {
    (void)ctx;
    if (msg == NULL || msg->type != IPC_MSG_TIMER_ALARM) {
        return;
    }
    post_ui_msg(msg);
}

/* ---------- Kernel-Resident Audio Recorder PCM Service ---------- */

#if CATFISHOS_CONFIG_AUDIO
static uint8_t q15_to_pct(uint16_t v) {
    uint32_t pct = ((uint32_t)v * 100U + 16384U) >> 15;
    return (uint8_t)((pct > 100U) ? 100U : pct);
}

struct rec_clip {
    int16_t *pcm;
    uint32_t samples;
    uint8_t  mic;
};

static struct rec_clip s_rec_clips[UI_REC_MAX_CLIPS];
static uint8_t         s_rec_count;
static uint8_t         s_rec_active;
static uint8_t         s_rec_playing;
static uint8_t         s_rec_mic = 1U;
static int16_t        *s_rec_buf;
static uint32_t        s_rec_pos;
static uint8_t         s_play_idx;
static uint32_t        s_play_pos;
static uint32_t        s_rec_last_render_ms;

static void rec_free_slot(uint32_t idx) {
    if (idx >= UI_REC_MAX_CLIPS) {
        return;
    }
    if (s_rec_clips[idx].pcm != NULL) {
        kfree(s_rec_clips[idx].pcm);
        s_rec_clips[idx].pcm = NULL;
    }
    s_rec_clips[idx].samples = 0U;
    s_rec_clips[idx].mic = 0U;
}

static void rec_stop(void) {
    if (s_rec_active) {
        s_rec_active = 0U;
        (void)audio_pcm_rx_stop();
        if (s_rec_buf != NULL && s_rec_pos >= 800U && s_rec_count < UI_REC_MAX_CLIPS) {
            s_rec_clips[s_rec_count].pcm = s_rec_buf;
            s_rec_clips[s_rec_count].samples = s_rec_pos;
            s_rec_clips[s_rec_count].mic = s_rec_mic;
            s_rec_count++;
        } else if (s_rec_buf != NULL) {
            kfree(s_rec_buf);
        }
        s_rec_buf = NULL;
        s_rec_pos = 0U;
    }
    if (s_rec_playing) {
        s_rec_playing = 0U;
        (void)audio_pcm_tx_stop();
    }
}

static void rec_clear_all(void) {
    rec_stop();
    for (uint32_t i = 0U; i < UI_REC_MAX_CLIPS; i++) {
        rec_free_slot(i);
    }
    s_rec_count = 0U;
}

static int rec_start(uint8_t mic) {
    rec_stop();
    if (s_rec_count >= UI_REC_MAX_CLIPS) {
        return -1;
    }
    int16_t *buf = (int16_t *)kmalloc((size_t)UI_REC_MAX_SAMPLES * sizeof(int16_t));
    if (buf == NULL) {
        return AUDIO_ERR_NOMEM;
    }
    uint8_t m = (mic == 2U) ? 2U : 1U;
    int rc = audio_pcm_rx_start((enum audio_mic)m);
    if (rc != AUDIO_OK) {
        kfree(buf);
        return rc;
    }
    s_rec_buf = buf;
    s_rec_pos = 0U;
    s_rec_mic = m;
    s_rec_active = 1U;
    s_rec_last_render_ms = uptime_ms();
    return 0;
}

static int rec_play(uint32_t idx) {
    rec_stop();
    if (idx >= s_rec_count || s_rec_clips[idx].pcm == NULL || s_rec_clips[idx].samples == 0U) {
        return -1;
    }
    s_play_idx = (uint8_t)idx;
    s_play_pos = 0U;
    uint32_t chunk = (s_rec_clips[idx].samples > 1024U) ? 1024U : s_rec_clips[idx].samples;
    (void)audio_pcm_tx_write(s_rec_clips[idx].pcm, chunk);
    s_play_pos = chunk;
    int rc = audio_pcm_tx_start();
    if (rc != AUDIO_OK) {
        s_play_pos = 0U;
        return rc;
    }
    s_rec_playing = 1U;
    s_rec_last_render_ms = uptime_ms();
    return 0;
}

static void rec_delete(uint32_t idx) {
    if (idx >= s_rec_count) {
        return;
    }
    if (s_rec_playing && s_play_idx == (uint8_t)idx) {
        rec_stop();
    }
    rec_free_slot(idx);
    for (uint32_t j = idx; j + 1U < s_rec_count; j++) {
        s_rec_clips[j] = s_rec_clips[j + 1U];
    }
    s_rec_clips[s_rec_count - 1U].pcm = NULL;
    s_rec_clips[s_rec_count - 1U].samples = 0U;
    s_rec_clips[s_rec_count - 1U].mic = 0U;
    s_rec_count--;
}

static int rec_pump(void) {
    int flags = 0;
    uint32_t now = uptime_ms();
    if (s_rec_active && s_rec_buf != NULL) {
        uint32_t rem = UI_REC_MAX_SAMPLES - s_rec_pos;
        if (rem > 0U) {
            uint32_t n = audio_pcm_rx_read(s_rec_buf + s_rec_pos, (rem > 1024U) ? 1024U : rem);
            s_rec_pos += n;
        }
        if (s_rec_pos >= UI_REC_MAX_SAMPLES) {
            rec_stop();
            flags |= 2;
        } else {
            flags |= 1;
            if ((uint32_t)(now - s_rec_last_render_ms) >= 250U) {
                s_rec_last_render_ms = now;
                flags |= 2;
            }
        }
    } else if (s_rec_playing) {
        if (s_play_idx >= s_rec_count || s_rec_clips[s_play_idx].pcm == NULL) {
            rec_stop();
            return 2;
        }
        uint32_t len = s_rec_clips[s_play_idx].samples;
        if (s_play_pos < len) {
            uint32_t rem = len - s_play_pos;
            uint32_t wrote = audio_pcm_tx_write(s_rec_clips[s_play_idx].pcm + s_play_pos,
                                                (rem > 1024U) ? 1024U : rem);
            s_play_pos += wrote;
            flags |= 1;
        } else {
            struct audio_state ast;
            audio_get_state(&ast);
            if (!ast.pcm_tx_active || ast.tx_buffered == 0U) {
                rec_stop();
                return 2;
            }
            flags |= 1;
        }
        if ((uint32_t)(now - s_rec_last_render_ms) >= 250U) {
            s_rec_last_render_ms = now;
            flags |= 2;
        }
    }
    return flags;
}
#endif /* CATFISHOS_CONFIG_AUDIO */

/* ---------- Snapshot Helpers ---------- */

static void fill_status_bar(struct ui_status_snap *out) {
    uint32_t hh = 0U, mm = 0U, ss = 0U;
    rtc_get_hms(&hh, &mm, &ss);
    struct pmu_state pst;
    pmu_get_state(&pst);
    mm_zero(out, sizeof(*out));
    out->hh = (uint8_t)hh;
    out->mm = (uint8_t)mm;
    out->ss = (uint8_t)ss;
    out->usb_cfg = usb_is_configured() ? 1U : 0U;
    out->bat_ok = pmu_battery_present() ? 1U : 0U;
    out->bat_valid = pst.vbat_valid;
    out->bat_pct = pst.battery_pct;
    out->charging = pst.charging;
    out->charge_full = pst.charge_full;
    out->charger_type = pst.charger_type;
    out->bat_mv = pst.vbat_mv;
#if CATFISHOS_CONFIG_WIFI
    struct wifi_state wst;
    struct net_state nst;
    wifi_get_state(&wst);
    net_get_state(&nst);
    out->wifi_link_state = wst.link_state;
    out->wifi_rssi_dbm = wst.conn_rssi_dbm;
    out->wifi_ip = nst.ip;
#endif
}

static void fill_sys_stats(struct ui_sys_stats *dst) {
    struct tsp_state tst;
    struct ipc_stats ist;
    struct pmu_state pst;
    struct pm_stats pmst;
    struct thread_info th[THREAD_MAX];
    mm_zero(dst, sizeof(*dst));
    tsp_get_state(&tst);
    ipc_get_stats(&ist);
    pmu_get_state(&pst);
    pm_get_stats(&pmst);
    uint32_t nth = thread_list(th, THREAD_MAX);
    uint32_t total_sw = 0U;
    for (uint32_t i = 0U; i < nth; i++) {
        total_sw += th[i].switches;
    }
    int dma_on = 0;
    lcd_get_dma_stats(&dst->lcd_dma_irqs, &dst->lcd_dma_wfis, &dma_on);
    dst->mm_free_bytes = (uint32_t)mm_free_bytes();
    dst->mm_total_bytes = (uint32_t)mm_total_bytes();
    dst->mm_used_bytes = (uint32_t)mm_used_bytes();
    dst->mm_allocs = mm_alloc_count();
    dst->dma_free_bytes = (uint32_t)mm_dma_free_bytes();
    dst->dma_total_bytes = (uint32_t)mm_dma_total_bytes();
    dst->dma_used_bytes = (uint32_t)mm_dma_used_bytes();
    dst->uptime_ms = uptime_ms();
    dst->ipc_sent = ist.sent;
    dst->ipc_dropped = ist.dropped;
    dst->ipc_timers = ist.timers_fired;
    dst->wfi_idle = ist.wfi_sleeps;
    dst->irq_total = icu_total_irqs();
    dst->ctx_switches = total_sw;
    dst->cpu_mhz = (uint16_t)((time_cpu_khz() + 500U) / 1000U);
    dst->cpu_load_pct = time_cpu_load_pct();
    dst->lcd_dma_on = dma_on ? 1U : 0U;
    dst->dwc2_irqs = dwc2_irq_count();
    dst->tsp_irq_hits = tst.irq_hits;
    dst->tsp_samples = tst.samples;
    dst->kpd_irq_hits = kpd_irq_count();
    dst->tsp_x = (int16_t)tst.x;
    dst->tsp_y = (int16_t)tst.y;
    dst->tsp_fw_ver = (uint8_t)tst.fw_ver;
    dst->tsp_present = tst.present ? 1U : 0U;
    dst->battery_ok = pmu_battery_present() ? 1U : 0U;
    dst->battery_mv = pst.vbat_mv;
    dst->battery_pct = pst.battery_pct;
    dst->battery_valid = pst.vbat_valid;
    dst->charging = pst.charging;
    dst->charge_full = pst.charge_full;
    dst->charger_type = pst.charger_type;
    dst->pmu_present = pst.present;
    dst->chg_user_off = pst.user_disabled;
    dst->usb_cfg = usb_is_configured() ? 1U : 0U;
    dst->dwc2_irq_on = dwc2_irq_is_enabled() ? 1U : 0U;
    dst->deep_idle = pmst.deep_idle;
    dst->auto_dim_ms = pmst.auto_dim_ms;
    dst->auto_sleep_ms = pmst.auto_sleep_ms;
    dst->sleep_count = pmst.sleep_count;
    dst->total_sleep_ms = pmst.total_sleep_ms;
    dst->dvfs_sched = (time_get_dvfs_mode() != CPU_DVFS_OFF) ? 1U : 0U;
}

/* ---------- SYS_UI_CTL Dispatcher ---------- */

static int ctl_get_u32(uint32_t user_ptr, uint32_t user_len, uint32_t *out) {
    struct ui_abi_u32 req;
    if (user_len != sizeof(req) ||
        copy_from_user(&req, (const void *)(uintptr_t)user_ptr, sizeof(req)) != SYSCALL_OK) {
        return SYSCALL_EFAULT;
    }
    *out = req.val;
    return SYSCALL_OK;
}

static int ctl_put_u32(uint32_t user_ptr, uint32_t user_len, uint32_t val) {
    struct ui_abi_u32 req = { .val = val };
    if (user_len != sizeof(req)) {
        return SYSCALL_EINVAL;
    }
    return copy_to_user((void *)(uintptr_t)user_ptr, &req, sizeof(req));
}

static int32_t ctl_get_threads(uint32_t user_ptr, uint32_t user_len) {
    static struct ui_abi_threads resp;
    if (user_len != sizeof(resp) ||
        copy_from_user(&resp, (const void *)(uintptr_t)user_ptr, sizeof(resp)) != SYSCALL_OK) {
        return SYSCALL_EFAULT;
    }
    uint32_t max = (resp.max_entries < UI_THREAD_MAX_SNAP) ? resp.max_entries : UI_THREAD_MAX_SNAP;
    struct thread_info th[THREAD_MAX];
    uint32_t n = thread_list(th, THREAD_MAX);
    if (n > max) {
        n = max;
    }
    resp.count = n;
    for (uint32_t i = 0U; i < n; i++) {
        resp.items[i].id = th[i].id;
        resp.items[i].switches = th[i].switches;
        resp.items[i].mode = th[i].is_user ? 0U : 1U;
        resp.items[i].state = (th[i].state == THREAD_RUNNING) ? 1U
                            : ((th[i].state == THREAD_READY) ? 0U : 2U);
        resp.items[i].prio = th[i].prio;
        copy_cstr_cap(resp.items[i].name, sizeof(resp.items[i].name), th[i].name);
    }
    return copy_to_user((void *)(uintptr_t)user_ptr, &resp, sizeof(resp));
}

static int32_t ctl_get_bat_history(uint32_t user_ptr, uint32_t user_len) {
    static struct ui_abi_bat_hist resp;
    if (user_len != sizeof(resp) ||
        copy_from_user(&resp, (const void *)(uintptr_t)user_ptr, sizeof(resp)) != SYSCALL_OK) {
        return SYSCALL_EFAULT;
    }
    uint32_t cap = (resp.max_entries < UI_BAT_HIST_MAX) ? resp.max_entries : UI_BAT_HIST_MAX;
    struct pm_bat_hist_meta pmeta;
    uint32_t n = pm_get_battery_history((cap > 0U) ? (struct pm_bat_sample *)(void *)resp.items : NULL,
                                        cap, &pmeta);
    resp.count = n;
    resp.meta.span_start_s = pmeta.span_start_s;
    resp.meta.span_end_s = pmeta.span_end_s;
    resp.meta.session_s = pmeta.session_s;
    resp.meta.count = pmeta.count;
    resp.meta.charging_now = pmeta.charging_now;
    return copy_to_user((void *)(uintptr_t)user_ptr, &resp, sizeof(resp));
}

static int32_t ctl_get_stats(uint32_t user_ptr, uint32_t user_len) {
    static struct ui_sys_stats st;
    if (user_len != sizeof(st)) {
        return SYSCALL_EINVAL;
    }
    fill_sys_stats(&st);
    return copy_to_user((void *)(uintptr_t)user_ptr, &st, sizeof(st));
}

int32_t ui_host_ctl(uint32_t op, uint32_t user_ptr, uint32_t user_len) {
    const struct mmu_user_as *as = thread_current_user_as();
    if (as == NULL || !as->is_ui || !cred_has(thread_current_cred(), CAP_DEVICE_LCD)) {
        return SYSCALL_EPERM;
    }
    thread_id_t tid = thread_current_id();

    switch (op) {
    case UI_CTL_INIT: {
        struct ui_abi_init req;
        if (user_len != sizeof(req) ||
            copy_from_user(&req, (const void *)(uintptr_t)user_ptr, sizeof(req)) != SYSCALL_OK) {
            return SYSCALL_EFAULT;
        }
        if (req.port == IPC_PORT_NONE || !ipc_port_is_owner(req.port, tid)) {
            return SYSCALL_EPERM;
        }
        uint16_t *fb = lcd_framebuffer();
        if (fb == NULL) {
            return -1;
        }
        uint32_t flags = irq_save();
        s_ui_port = req.port;
        irq_restore(flags);
        req.fb_va = (uint32_t)(uintptr_t)fb;
        req.fb_bytes = LCD_FB_ALLOC_BYTES;
        req.theme = s_ui_theme;
        return copy_to_user((void *)(uintptr_t)user_ptr, &req, sizeof(req));
    }
    case UI_CTL_PRESENT: {
        struct ui_abi_present req;
        if (user_len != sizeof(req) ||
            copy_from_user(&req, (const void *)(uintptr_t)user_ptr, sizeof(req)) != SYSCALL_OK) {
            return SYSCALL_EFAULT;
        }
        if (req.has_dirty && req.y0 < req.y1) {
            uint16_t y1 = (req.y1 > LCD_HEIGHT) ? LCD_HEIGHT : req.y1;
            if (req.y0 < y1) {
                lcd_mark_dirty(req.y0, y1);
            }
        }
        return lcd_present();
    }
    case UI_CTL_SET_BACKLIGHT: {
        uint32_t pct = 100U;
        int rc = ctl_get_u32(user_ptr, user_len, &pct);
        if (rc != SYSCALL_OK) {
            return rc;
        }
        if (pct > 100U) {
            pct = 100U;
        }
        return lcd_set_backlight((uint8_t)pct);
    }
    case UI_CTL_GET_STATUS_BAR: {
        struct ui_status_snap sb;
        if (user_len != sizeof(sb)) {
            return SYSCALL_EINVAL;
        }
        fill_status_bar(&sb);
        return copy_to_user((void *)(uintptr_t)user_ptr, &sb, sizeof(sb));
    }
    case UI_CTL_GET_STATS:
        return ctl_get_stats(user_ptr, user_len);
    case UI_CTL_GET_BUILD_INFO: {
        struct ui_build_info out;
        if (user_len != sizeof(out)) {
            return SYSCALL_EINVAL;
        }
        const struct catfish_build_info *bi = catfish_get_build_info();
        copy_cstr_cap(out.build_type, sizeof(out.build_type), bi->build_type);
        copy_cstr_cap(out.build_datetime, sizeof(out.build_datetime), bi->build_datetime);
        copy_cstr_cap(out.compiler, sizeof(out.compiler), bi->compiler);
        copy_cstr_cap(out.opt_flags, sizeof(out.opt_flags), bi->opt_flags);
        return copy_to_user((void *)(uintptr_t)user_ptr, &out, sizeof(out));
    }
    case UI_CTL_GET_DEVICE_INFO:
        if (user_len != sizeof(s_dev_info)) {
            return SYSCALL_EINVAL;
        }
        ensure_device_info();
        return copy_to_user((void *)(uintptr_t)user_ptr, &s_dev_info, sizeof(s_dev_info));
    case UI_CTL_GET_THREADS:
        return ctl_get_threads(user_ptr, user_len);
    case UI_CTL_GET_BAT_HISTORY:
        return ctl_get_bat_history(user_ptr, user_len);
    case UI_CTL_GET_DATETIME: {
        struct ui_abi_datetime dt;
        if (user_len != sizeof(dt)) {
            return SYSCALL_EINVAL;
        }
        mm_zero(&dt, sizeof(dt));
        rtc_get_datetime(&dt.year, &dt.month, &dt.day, &dt.wday, &dt.hh, &dt.mm, &dt.ss);
        dt.sub = rtc_subsec();
        return copy_to_user((void *)(uintptr_t)user_ptr, &dt, sizeof(dt));
    }
    case UI_CTL_SET_DATETIME: {
        struct ui_abi_datetime dt;
        if (user_len != sizeof(dt) ||
            copy_from_user(&dt, (const void *)(uintptr_t)user_ptr, sizeof(dt)) != SYSCALL_OK) {
            return SYSCALL_EFAULT;
        }
        return rtc_set_datetime(dt.year, dt.month, dt.day, dt.hh, dt.mm, dt.ss);
    }
    case UI_CTL_DAYS_IN_MONTH: {
        struct ui_abi_dim_req req;
        if (user_len != sizeof(req) ||
            copy_from_user(&req, (const void *)(uintptr_t)user_ptr, sizeof(req)) != SYSCALL_OK) {
            return SYSCALL_EFAULT;
        }
        req.days = rtc_days_in_month(req.year, req.month);
        return copy_to_user((void *)(uintptr_t)user_ptr, &req, sizeof(req));
    }
    case UI_CTL_UPTIME_MS:
        return ctl_put_u32(user_ptr, user_len, uptime_ms());
    case UI_CTL_LOG_SEQ:
        return ctl_put_u32(user_ptr, user_len, log_write_seq());
    case UI_CTL_LOG_TAIL: {
        struct ui_abi_log_tail req;
        if (user_len != sizeof(req) ||
            copy_from_user(&req, (const void *)(uintptr_t)user_ptr, sizeof(req)) != SYSCALL_OK) {
            return SYSCALL_EFAULT;
        }
        uint32_t cap = (req.cap < UI_HOST_LOG_CHUNK) ? req.cap : UI_HOST_LOG_CHUNK;
        if (cap == 0U ||
            mmu_validate_user_range_as(as, (void *)(uintptr_t)req.user_dst, cap, 1) != 0) {
            return SYSCALL_EFAULT;
        }
        uint32_t n = log_copy_tail(s_log_tmp, cap);
        req.seq = log_write_seq();
        req.len = n;
        if (n + 1U <= cap) {
            s_log_tmp[n] = '\0';
            if (copy_to_user((void *)(uintptr_t)req.user_dst, s_log_tmp, n + 1U) != SYSCALL_OK) {
                return SYSCALL_EFAULT;
            }
        }
        return copy_to_user((void *)(uintptr_t)user_ptr, &req, sizeof(req));
    }
    case UI_CTL_SET_CHARGING: {
        uint32_t en = 0U;
        int rc = ctl_get_u32(user_ptr, user_len, &en);
        return (rc == SYSCALL_OK) ? pmu_set_user_charge(en ? 1 : 0) : rc;
    }
    case UI_CTL_SET_AUTO_DIM_MS: {
        uint32_t ms = 0U;
        int rc = ctl_get_u32(user_ptr, user_len, &ms);
        if (rc == SYSCALL_OK) {
            pm_set_auto_dim_ms(ms);
        }
        return rc;
    }
    case UI_CTL_SET_AUTO_SLEEP_MS: {
        uint32_t ms = 0U;
        int rc = ctl_get_u32(user_ptr, user_len, &ms);
        if (rc == SYSCALL_OK) {
            pm_set_auto_sleep_ms(ms);
        }
        return rc;
    }
    case UI_CTL_SET_DVFS_SCHED: {
        uint32_t en = 0U;
        int rc = ctl_get_u32(user_ptr, user_len, &en);
        if (rc == SYSCALL_OK) {
            time_set_dvfs_mode(en ? CPU_DVFS_SCHED : CPU_DVFS_OFF);
        }
        return rc;
    }
    case UI_CTL_SLEEP_DISPLAY:
        pm_enter_sleep();
        return SYSCALL_OK;
    case UI_CTL_WAKE_DISPLAY:
        pm_wake();
        return SYSCALL_OK;
    case UI_CTL_SYNC_STATE: {
        struct ui_abi_sync_state req;
        if (user_len != sizeof(req) ||
            copy_from_user(&req, (const void *)(uintptr_t)user_ptr, sizeof(req)) != SYSCALL_OK) {
            return SYSCALL_EFAULT;
        }
        s_ui_active = req.active ? 1U : 0U;
        if (req.theme < (uint8_t)UI_THEME_COUNT) {
            s_ui_theme = req.theme;
        }
        if (req.backlight >= 20U && req.backlight <= 100U) {
            s_ui_backlight = req.backlight;
        }
        return SYSCALL_OK;
    }
    case UI_CTL_TIMER_ADD: {
        struct ui_abi_timer req;
        if (user_len != sizeof(req) ||
            copy_from_user(&req, (const void *)(uintptr_t)user_ptr, sizeof(req)) != SYSCALL_OK) {
            return SYSCALL_EFAULT;
        }
        if (s_ui_timer_port == IPC_PORT_NONE || req.period_ms == 0U) {
            return SYSCALL_EINVAL;
        }
        uint32_t id = 0U;
        int rc = ipc_timer_add(s_ui_timer_port, req.period_ms, req.periodic ? 1 : 0,
                               req.cookie, &id);
        if (rc == IPC_OK) {
            track_ui_timer(id);
            req.id = id;
            return copy_to_user((void *)(uintptr_t)user_ptr, &req, sizeof(req));
        }
        return rc;
    }
    case UI_CTL_TIMER_CANCEL: {
        uint32_t id = 0U;
        int rc = ctl_get_u32(user_ptr, user_len, &id);
        if (rc == SYSCALL_OK && id != 0U) {
            untrack_ui_timer(id);
            (void)ipc_timer_cancel(id);
        }
        return rc;
    }
    case UI_CTL_WP_COUNT:
        return ctl_put_u32(user_ptr, user_len, ui_wp_dec_count());
    case UI_CTL_WP_INFO: {
        struct ui_abi_wp_info req;
        if (user_len != sizeof(req) ||
            copy_from_user(&req, (const void *)(uintptr_t)user_ptr, sizeof(req)) != SYSCALL_OK) {
            return SYSCALL_EFAULT;
        }
        struct ui_wp_meta m;
        if (ui_wp_dec_meta(req.idx, &m) != 0) {
            return -1;
        }
        req.swatch = m.swatch;
        req.reserved = 0U;
        copy_cstr_cap(req.name, sizeof(req.name), m.name);
        copy_cstr_cap(req.short_name, sizeof(req.short_name), m.short_name);
        copy_cstr_cap(req.license, sizeof(req.license), m.license);
        return copy_to_user((void *)(uintptr_t)user_ptr, &req, sizeof(req));
    }
    case UI_CTL_WP_DECODE: {
        struct ui_abi_wp_decode req;
        if (user_len != sizeof(req) ||
            copy_from_user(&req, (const void *)(uintptr_t)user_ptr, sizeof(req)) != SYSCALL_OK) {
            return SYSCALL_EFAULT;
        }
        if (req.dst_w == 0U || req.dst_h == 0U ||
            req.dst_w > LCD_WIDTH || req.dst_h > LCD_HEIGHT) {
            return SYSCALL_EINVAL;
        }
        uint32_t bytes = (uint32_t)req.dst_w * (uint32_t)req.dst_h * 2U;
        if (mmu_validate_user_range_as(as, (void *)(uintptr_t)req.dst_va, bytes, 1) != 0) {
            return SYSCALL_EFAULT;
        }
        ui_wp_dec_blit((uint16_t *)(uintptr_t)req.dst_va,
                       (int16_t)req.dst_w, (int16_t)req.dst_h,
                       req.dx, req.dy, req.dw, req.dh,
                       req.cx0, req.cy0, req.cx1, req.cy1, req.idx);
        return SYSCALL_OK;
    }
#if CATFISHOS_CONFIG_AUDIO
    case UI_CTL_AUDIO_GET: {
        struct ui_audio_stats out;
        struct audio_state st;
        if (user_len != sizeof(out)) {
            return SYSCALL_EINVAL;
        }
        mm_zero(&out, sizeof(out));
        audio_get_state(&st);
        out.dsp_booted = st.dsp_booted;
        out.fw_loaded = st.fw_loaded;
        out.route = st.route;
        out.mic = st.mic;
        out.volume = st.volume;
        out.mic_gain = st.mic_gain;
        out.muted = st.muted;
        out.tone_active = st.tone_active;
        out.pcm_tx_active = st.pcm_tx_active;
        out.pcm_rx_active = st.pcm_rx_active;
        out.loopback = st.loopback;
        out.mic_peak_pct = q15_to_pct(st.mic_peak_q15);
        out.mic_rms_pct = q15_to_pct(st.mic_rms_q15);
        out.dsp_ver = st.dsp_ver;
        out.dsp_irqs = st.dsp_irqs;
        return copy_to_user((void *)(uintptr_t)user_ptr, &out, sizeof(out));
    }
    case UI_CTL_AUDIO_SET_ROUTE: {
        uint32_t v = 0U;
        int rc = ctl_get_u32(user_ptr, user_len, &v);
        return (rc == SYSCALL_OK) ? audio_set_route((enum audio_route)v) : rc;
    }
    case UI_CTL_AUDIO_SET_VOLUME: {
        uint32_t v = 0U;
        int rc = ctl_get_u32(user_ptr, user_len, &v);
        return (rc == SYSCALL_OK) ? audio_set_volume((uint8_t)v) : rc;
    }
    case UI_CTL_AUDIO_SET_MUTE: {
        uint32_t v = 0U;
        int rc = ctl_get_u32(user_ptr, user_len, &v);
        return (rc == SYSCALL_OK) ? audio_set_mute(v ? 1 : 0) : rc;
    }
    case UI_CTL_AUDIO_BEEP: {
        int rc = audio_play_chime(AUDIO_CHIME_BEEP);
        if (rc != AUDIO_OK && rc != AUDIO_ERR_STATE &&
            rc != AUDIO_ERR_TIMEOUT && rc != AUDIO_ERR_NOMEM) {
            rc = audio_tone_start(880U, 0U, 200U, 80U);
        }
        return rc;
    }
    case UI_CTL_AUDIO_MIC_TOGGLE: {
        uint32_t v = 0U;
        int rc = ctl_get_u32(user_ptr, user_len, &v);
        if (rc != SYSCALL_OK) {
            return rc;
        }
        return (v == 0U) ? audio_pcm_rx_stop() : audio_pcm_rx_start((enum audio_mic)v);
    }
    case UI_CTL_AUDIO_SET_LOOPBACK: {
        uint32_t v = 0U;
        int rc = ctl_get_u32(user_ptr, user_len, &v);
        return (rc == SYSCALL_OK) ? audio_set_loopback(v ? 1 : 0) : rc;
    }
    case UI_CTL_REC_GET_STATE: {
        struct ui_rec_state out;
        if (user_len != sizeof(out)) {
            return SYSCALL_EINVAL;
        }
        uint32_t total = 0U;
        for (uint32_t i = 0U; i < s_rec_count; i++) {
            total += s_rec_clips[i].samples * (uint32_t)sizeof(int16_t);
        }
        out.recording = s_rec_active;
        out.playing = s_rec_playing;
        out.mic = s_rec_mic;
        out.clip_count = s_rec_count;
        out.cur_samples = s_rec_active ? s_rec_pos : 0U;
        out.play_pos = s_rec_playing ? s_play_pos : 0U;
        out.play_len = (s_rec_playing && s_play_idx < s_rec_count)
                     ? s_rec_clips[s_play_idx].samples : 0U;
        out.total_bytes = total;
        return copy_to_user((void *)(uintptr_t)user_ptr, &out, sizeof(out));
    }
    case UI_CTL_REC_GET_CLIP: {
        struct ui_abi_rec_clip req;
        if (user_len != sizeof(req) ||
            copy_from_user(&req, (const void *)(uintptr_t)user_ptr, sizeof(req)) != SYSCALL_OK) {
            return SYSCALL_EFAULT;
        }
        if (req.idx >= s_rec_count) {
            return -1;
        }
        req.info.samples = s_rec_clips[req.idx].samples;
        req.info.sec = (req.info.samples + UI_REC_RATE_HZ / 2U) / UI_REC_RATE_HZ;
        req.info.mic = s_rec_clips[req.idx].mic;
        return copy_to_user((void *)(uintptr_t)user_ptr, &req, sizeof(req));
    }
    case UI_CTL_REC_START: {
        uint32_t v = 1U;
        int rc = ctl_get_u32(user_ptr, user_len, &v);
        return (rc == SYSCALL_OK) ? rec_start((uint8_t)v) : rc;
    }
    case UI_CTL_REC_STOP:
        rec_stop();
        return SYSCALL_OK;
    case UI_CTL_REC_PLAY: {
        uint32_t v = 0U;
        int rc = ctl_get_u32(user_ptr, user_len, &v);
        return (rc == SYSCALL_OK) ? rec_play(v) : rc;
    }
    case UI_CTL_REC_DELETE: {
        uint32_t v = 0U;
        int rc = ctl_get_u32(user_ptr, user_len, &v);
        if (rc == SYSCALL_OK) {
            rec_delete(v);
        }
        return rc;
    }
    case UI_CTL_REC_CLEAR_ALL:
        rec_clear_all();
        return SYSCALL_OK;
    case UI_CTL_REC_PUMP:
        return rec_pump();
#endif /* CATFISHOS_CONFIG_AUDIO */
#if CATFISHOS_CONFIG_FMR
    case UI_CTL_FMR_GET: {
        struct ui_fmr_stats out;
        struct fmr_state st;
        if (user_len != sizeof(out)) {
            return SYSCALL_EINVAL;
        }
        mm_zero(&out, sizeof(out));
        fmr_get_state(&st);
        out.hw_present = st.hw_present;
        out.powered = st.powered;
        out.muted = st.muted;
        out.speaker = st.speaker;
        out.band = st.band;
        out.hw_tuned = st.hw_tuned;
        out.rssi = st.rssi;
        out.freq_10khz = st.freq_10khz;
        out.raw_id = st.raw_2fa8;
        return copy_to_user((void *)(uintptr_t)user_ptr, &out, sizeof(out));
    }
    case UI_CTL_FMR_SET_POWER: {
        uint32_t v = 0U;
        int rc = ctl_get_u32(user_ptr, user_len, &v);
        return (rc == SYSCALL_OK) ? fmr_set_power(v ? 1 : 0) : rc;
    }
    case UI_CTL_FMR_SET_FREQ: {
        uint32_t v = 0U;
        int rc = ctl_get_u32(user_ptr, user_len, &v);
        return (rc == SYSCALL_OK) ? fmr_set_freq(v) : rc;
    }
    case UI_CTL_FMR_SEEK: {
        struct ui_abi_i32 req;
        if (user_len != sizeof(req) ||
            copy_from_user(&req, (const void *)(uintptr_t)user_ptr, sizeof(req)) != SYSCALL_OK) {
            return SYSCALL_EFAULT;
        }
        return fmr_seek((int)req.val);
    }
    case UI_CTL_FMR_SET_MUTE: {
        uint32_t v = 0U;
        int rc = ctl_get_u32(user_ptr, user_len, &v);
        return (rc == SYSCALL_OK) ? fmr_set_mute(v ? 1 : 0) : rc;
    }
    case UI_CTL_FMR_SET_SPEAKER: {
        uint32_t v = 0U;
        int rc = ctl_get_u32(user_ptr, user_len, &v);
        return (rc == SYSCALL_OK) ? fmr_set_speaker(v ? 1 : 0) : rc;
    }
    case UI_CTL_FMR_SET_BAND: {
        uint32_t v = 0U;
        int rc = ctl_get_u32(user_ptr, user_len, &v);
        return (rc == SYSCALL_OK) ? fmr_set_band((uint8_t)v) : rc;
    }
#endif /* CATFISHOS_CONFIG_FMR */
#if CATFISHOS_CONFIG_WIFI
    case UI_CTL_WIFI_GET: {
        struct ui_wifi_stats out;
        struct wifi_state wst;
        struct net_state nst;
        if (user_len != sizeof(out)) {
            return SYSCALL_EINVAL;
        }
        mm_zero(&out, sizeof(out));
        wifi_get_state(&wst);
        net_get_state(&nst);
        out.link_state = wst.link_state;
        out.busy = wifi_svc_is_busy() ? 1U : 0U;
        out.scanning = wst.scanning;
        out.assoc_ok = wst.assoc_ok;
        out.eapol_state = wst.eapol_state;
        out.dhcp_state = nst.dhcp_state;
        out.ping_ok = nst.last_ping_ok;
        for (uint32_t i = 0U; i < 6U; i++) {
            out.mac[i] = wst.mac_addr[i];
        }
        out.freq_mhz = wst.conn_freq_mhz;
        out.rssi_dbm = wst.conn_rssi_dbm;
        out.bss_count = wst.bss_count;
        out.ip = nst.ip;
        out.mask = nst.mask;
        out.gw = nst.gw;
        out.dns = nst.dns;
        out.rx_pkts = nst.rx_ip;
        out.tx_pkts = nst.tx_ip;
        out.ping_rtt_ms = nst.last_ping_rtt_ms;
        copy_cstr_cap(out.ssid, sizeof(out.ssid), wst.conn_ssid);
        return copy_to_user((void *)(uintptr_t)user_ptr, &out, sizeof(out));
    }
    case UI_CTL_WIFI_GET_BSS: {
        static struct ui_abi_wifi_bss resp;
        static struct wifi_bss raw[WIFI_MAX_BSS];
        if (user_len != sizeof(resp) ||
            copy_from_user(&resp, (const void *)(uintptr_t)user_ptr, sizeof(resp)) != SYSCALL_OK) {
            return SYSCALL_EFAULT;
        }
        uint32_t max = (resp.max_entries < UI_WIFI_MAX_BSS) ? resp.max_entries : UI_WIFI_MAX_BSS;
        uint32_t n = wifi_get_bss_list(raw, WIFI_MAX_BSS);
        if (n > max) {
            n = max;
        }
        resp.count = n;
        for (uint32_t i = 0U; i < n; i++) {
            copy_cstr_cap(resp.items[i].ssid, sizeof(resp.items[i].ssid), raw[i].ssid);
            for (uint32_t k = 0U; k < 6U; k++) {
                resp.items[i].bssid[k] = raw[i].bssid[k];
            }
            resp.items[i].freq_mhz = raw[i].freq_mhz;
            resp.items[i].rssi_dbm = raw[i].rssi_dbm;
            resp.items[i].sec_flags = raw[i].sec_flags;
            resp.items[i].saved = wifi_svc_has_saved_cred(raw[i].ssid) ? 1U : 0U;
        }
        return copy_to_user((void *)(uintptr_t)user_ptr, &resp, sizeof(resp));
    }
    case UI_CTL_WIFI_GET_SAVED: {
        struct ui_abi_wifi_saved resp;
        if (user_len != sizeof(resp) ||
            copy_from_user(&resp, (const void *)(uintptr_t)user_ptr, sizeof(resp)) != SYSCALL_OK) {
            return SYSCALL_EFAULT;
        }
        char ssids[4][33];
        uint8_t has_pass[4];
        uint32_t cap = (resp.max_entries < 4U) ? resp.max_entries : 4U;
        uint32_t n = wifi_svc_get_saved(ssids, has_pass, cap);
        resp.count = n;
        for (uint32_t i = 0U; i < n; i++) {
            copy_cstr_cap(resp.items[i].ssid, sizeof(resp.items[i].ssid), ssids[i]);
            resp.items[i].has_pass = has_pass[i];
        }
        return copy_to_user((void *)(uintptr_t)user_ptr, &resp, sizeof(resp));
    }
    case UI_CTL_WIFI_FORGET: {
        struct ui_abi_wifi_cred req;
        if (user_len != sizeof(req) ||
            copy_from_user(&req, (const void *)(uintptr_t)user_ptr, sizeof(req)) != SYSCALL_OK) {
            return SYSCALL_EFAULT;
        }
        req.ssid[32] = '\0';
        return wifi_svc_forget_cred(req.ssid);
    }
    case UI_CTL_WIFI_SET_POWER: {
        uint32_t v = 0U;
        int rc = ctl_get_u32(user_ptr, user_len, &v);
        return (rc == SYSCALL_OK) ? (v ? wifi_svc_boot(0U) : wifi_svc_off()) : rc;
    }
    case UI_CTL_WIFI_SCAN:
        return wifi_svc_scan(NULL);
    case UI_CTL_WIFI_CONNECT: {
        struct ui_abi_wifi_cred req;
        if (user_len != sizeof(req) ||
            copy_from_user(&req, (const void *)(uintptr_t)user_ptr, sizeof(req)) != SYSCALL_OK) {
            return SYSCALL_EFAULT;
        }
        req.ssid[32] = '\0';
        req.passphrase[64] = '\0';
        return wifi_svc_connect(req.ssid, req.has_pass ? req.passphrase : NULL);
    }
    case UI_CTL_WIFI_DISCONNECT:
        return wifi_svc_disconnect();
    case UI_CTL_WIFI_DHCP_RENEW:
        return wifi_svc_dhcp();
    case UI_CTL_WIFI_PING_GW: {
        struct net_state nst;
        net_get_state(&nst);
        if (nst.gw == 0U) {
            return -1;
        }
        char sgw[16];
        net_fmt_ip4(nst.gw, sgw, sizeof(sgw));
        return wifi_svc_ping(sgw, 1U);
    }
#endif /* CATFISHOS_CONFIG_WIFI */
    default:
        return SYSCALL_ENOSYS;
    }
}

/* ---------- Lifecycle & Kernel Hooks ---------- */

static int spawn_ui_thread(void) {
    uint16_t *fb = lcd_framebuffer();
    if (fb == NULL) {
        return -1;
    }
    thread_id_t tid = THREAD_INVALID_ID;
    int rc = thread_create_ui_user("ui_srv", ui_usr_entry, NULL,
                                   THREAD_PRIO_NORMAL,
                                   UI_HOST_UID, UI_HOST_GID, UI_HOST_CAPS,
                                   fb, LCD_FB_ALLOC_BYTES, &tid);
    if (rc != 0) {
        klog_err("[UI] thread_create_ui_user failed rc=%d\n", rc);
        return -1;
    }
    s_ui_tid = tid;
    klog_info("[UI] spawned USR32 ui_srv tid=%u (fb=%x, %u B)\n",
              (unsigned)tid, (unsigned)(uintptr_t)fb, (unsigned)LCD_FB_ALLOC_BYTES);
    return 0;
}

int ui_host_init(void) {
    if (lcd_framebuffer() == NULL) {
        return -1;
    }
    if (s_ui_tid != THREAD_INVALID_ID && thread_is_alive(s_ui_tid)) {
        return 0;
    }
    if (s_ui_timer_port == IPC_PORT_NONE) {
        if (ipc_port_alloc("ui_tmr", &s_ui_timer_port) != IPC_OK ||
            ipc_port_bind(s_ui_timer_port, on_ui_timer_event, NULL) != IPC_OK) {
            klog_err("[UI] timer port alloc/bind failed\n");
            return -1;
        }
    }
    if (mmu_ui_snapshot_data() != 0) {
        klog_err("[UI] mmu_ui_snapshot_data failed\n");
        return -1;
    }
    return spawn_ui_thread();
}

int ui_host_restart(void) {
    uint32_t flags = irq_save();
    thread_id_t old_tid = s_ui_tid;
    s_ui_port = IPC_PORT_NONE;
    s_ui_active = 0U;
    s_ui_tid = THREAD_INVALID_ID;
    irq_restore(flags);

    cancel_all_ui_timers();
#if CATFISHOS_CONFIG_AUDIO
    rec_stop();
#endif
    if (old_tid != THREAD_INVALID_ID) {
        (void)thread_kill(old_tid);
        (void)thread_reap();
        if (thread_is_alive(old_tid)) {
            klog_err("[UI] restart aborted: old tid=%u still alive\n", (unsigned)old_tid);
            return -1;
        }
    }
    mmu_ui_reset_rw();
    return spawn_ui_thread();
}

void ui_host_on_user_fault(thread_id_t tid) {
    uint32_t flags = irq_save();
    int is_ui = (tid != THREAD_INVALID_ID && tid == s_ui_tid);
    if (is_ui) {
        s_ui_port = IPC_PORT_NONE;
        s_ui_active = 0U;
    }
    irq_restore(flags);
    if (is_ui && ipc_is_initialized()) {
        struct ipc_msg m = {
            .type = UI_MSG_HOST_DIED,
            .src = IPC_PORT_NONE,
            .dst = IPC_PORT_KERNEL,
            .arg = { tid, 0U, 0U, 0U }
        };
        (void)ipc_send(IPC_PORT_KERNEL, &m);
    }
}

void ui_host_handle_input(const struct ipc_msg *msg) {
    post_ui_msg(msg);
}

void ui_host_set_enabled(int on) {
    s_ui_active = on ? 1U : 0U;
    struct ipc_msg m = {
        .type = UI_MSG_SET_ENABLED,
        .arg = { on ? 1U : 0U, 0U, 0U, 0U }
    };
    post_ui_msg(&m);
}

int ui_host_is_active(void) {
    return (int)s_ui_active;
}

void ui_host_set_theme(enum ui_theme_id theme) {
    if ((uint32_t)theme >= (uint32_t)UI_THEME_COUNT) {
        return;
    }
    s_ui_theme = (uint8_t)theme;
    struct ipc_msg m = {
        .type = UI_MSG_SET_THEME,
        .arg = { (uint32_t)theme, 0U, 0U, 0U }
    };
    post_ui_msg(&m);
}

enum ui_theme_id ui_host_get_theme(void) {
    return (enum ui_theme_id)s_ui_theme;
}

int ui_host_crash_test(void) {
    if (s_ui_port == IPC_PORT_NONE) {
        return -1;
    }
    struct ipc_msg m = { .type = UI_MSG_CRASH_TEST };
    return ipc_send(s_ui_port, &m);
}

void ui_host_on_pm_dim(uint8_t *out_bl_pct) {
    uint8_t dim_bl = (s_ui_backlight < 10U) ? s_ui_backlight : 10U;
    if (out_bl_pct != NULL) {
        *out_bl_pct = dim_bl;
    }
    struct ipc_msg m = { .type = UI_MSG_PM_DIM };
    post_ui_msg(&m);
}

void ui_host_on_pm_undim(uint8_t *out_bl_pct) {
    if (out_bl_pct != NULL) {
        *out_bl_pct = s_ui_backlight;
    }
    struct ipc_msg m = { .type = UI_MSG_PM_UNDIM };
    post_ui_msg(&m);
}

void ui_host_on_pm_sleep(void) {
    struct ipc_msg m = { .type = UI_MSG_PM_SLEEP };
    post_ui_msg(&m);
}

void ui_host_on_pm_wake(uint8_t *out_bl_pct) {
    if (out_bl_pct != NULL) {
        *out_bl_pct = s_ui_backlight;
    }
    struct ipc_msg m = { .type = UI_MSG_PM_WAKE };
    post_ui_msg(&m);
}
