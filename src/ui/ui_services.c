/*
 * ui_services.c - System service facade (ui_srv_*) isolating apps from drivers/kernel.
 */
#include "ui_priv.h"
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
#include "kpd.h"
#include "lcd.h"
#include "log.h"
#include "mm.h"
#include "onenand_ro.h"
#include "pm.h"
#include "pmu.h"
#include "rtc.h"
#include "thread.h"
#include "time.h"
#include "tsp.h"
#if !defined(CATFISHOS_HOST_TEST) && CATFISHOS_CONFIG_WIFI
#include "net.h"
#include "wifi.h"
#include "wifi_svc.h"
#endif

#ifdef CATFISHOS_HOST_TEST
#include <stdlib.h>
#define UI_HEAP_ALLOC(n) malloc(n)
#define UI_HEAP_FREE(p)  free(p)
#else
#define UI_HEAP_ALLOC(n) kmalloc(n)
#define UI_HEAP_FREE(p)  kfree(p)
#endif

_Static_assert(UI_CHG_TA == PMU_CHG_TA, "UI_CHG_TA must match PMU_CHG_TA");
_Static_assert(sizeof(struct ui_bat_sample) == sizeof(struct pm_bat_sample),
               "ui_bat_sample and pm_bat_sample layout must match for zero-copy");
_Static_assert(offsetof(struct ui_bat_sample, uptime_s) == offsetof(struct pm_bat_sample, uptime_s) &&
               offsetof(struct ui_bat_sample, pct) == offsetof(struct pm_bat_sample, pct) &&
               offsetof(struct ui_bat_sample, flags) == offsetof(struct pm_bat_sample, flags),
               "ui_bat_sample field offsets must match pm_bat_sample");

#ifdef CATFISHOS_HOST_TEST
static uint32_t s_host_auto_dim_ms = 20000U;
static uint32_t s_host_auto_sleep_ms = 30000U;
#endif

static struct ui_sys_stats s_stats_cache;
static uint8_t s_stats_in_frame;
static uint8_t s_stats_valid;

void ui_srv_stats_begin_frame(void) {
    s_stats_in_frame = 1U;
    s_stats_valid = 0U;
}

void ui_srv_stats_end_frame(void) {
    s_stats_in_frame = 0U;
    s_stats_valid = 0U;
}

void ui_srv_stats_invalidate(void) {
    s_stats_valid = 0U;
}

void ui_srv_get_stats(struct ui_sys_stats *out) {
    if (out == NULL) {
        return;
    }
    if (s_stats_in_frame && s_stats_valid) {
        *out = s_stats_cache;
        return;
    }
    struct ui_sys_stats *dst = &s_stats_cache;
    struct tsp_state tst;
    struct ipc_stats ist;
    struct pmu_state pst;
    struct thread_info th[THREAD_MAX];
    tsp_get_state(&tst);
    ipc_get_stats(&ist);
    pmu_get_state(&pst);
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
#ifndef CATFISHOS_HOST_TEST
    struct pm_stats pmst;
    pm_get_stats(&pmst);
    dst->deep_idle = pmst.deep_idle;
    dst->auto_dim_ms = pmst.auto_dim_ms;
    dst->auto_sleep_ms = pmst.auto_sleep_ms;
    dst->sleep_count = pmst.sleep_count;
    dst->total_sleep_ms = pmst.total_sleep_ms;
    dst->dvfs_sched = (time_get_dvfs_mode() != CPU_DVFS_OFF) ? 1U : 0U;
#else
    dst->deep_idle = 0U;
    dst->auto_dim_ms = s_host_auto_dim_ms;
    dst->auto_sleep_ms = s_host_auto_sleep_ms;
    dst->sleep_count = 0U;
    dst->total_sleep_ms = 0U;
    dst->dvfs_sched = (time_get_dvfs_mode() != CPU_DVFS_OFF) ? 1U : 0U;
#endif
    if (s_stats_in_frame) {
        s_stats_valid = 1U;
    }
    *out = *dst;
}

void ui_srv_set_dvfs_sched(int on) {
    time_set_dvfs_mode(on ? CPU_DVFS_SCHED : CPU_DVFS_OFF);
    ui_srv_stats_invalidate();
    ui_request_render();
}

void ui_srv_open_settings_page(int page_id) {
    ui_settings_jump(page_id);
}

uint32_t ui_srv_get_bat_history(struct ui_bat_sample *out, uint32_t max,
                                struct ui_bat_hist_meta *meta) {
    struct pm_bat_hist_meta pmeta;
    uint32_t cap = (out != NULL && max > 0U)
                 ? ((max < UI_BAT_HIST_MAX) ? max : UI_BAT_HIST_MAX)
                 : 0U;
    uint32_t n = pm_get_battery_history((cap > 0U) ? (struct pm_bat_sample *)(void *)out : NULL,
                                        cap, &pmeta);
    if (meta != NULL) {
        meta->span_start_s = pmeta.span_start_s;
        meta->span_end_s = pmeta.span_end_s;
        meta->session_s = pmeta.session_s;
        meta->count = pmeta.count;
        meta->charging_now = pmeta.charging_now;
    }
    return n;
}

void ui_srv_set_auto_dim_ms(uint32_t ms) {
#ifndef CATFISHOS_HOST_TEST
    pm_set_auto_dim_ms(ms);
#else
    if (s_host_auto_sleep_ms > 0U && ms >= s_host_auto_sleep_ms) {
        ms = 0U;
    }
    s_host_auto_dim_ms = ms;
#endif
    ui_srv_stats_invalidate();
}

void ui_srv_set_auto_sleep_ms(uint32_t ms) {
#ifndef CATFISHOS_HOST_TEST
    pm_set_auto_sleep_ms(ms);
#else
    s_host_auto_sleep_ms = ms;
    if (ms > 0U && s_host_auto_dim_ms >= ms) {
        s_host_auto_dim_ms = (ms >= 10000U) ? (ms - 5000U) : (ms / 2U);
    }
#endif
    ui_srv_stats_invalidate();
}

void ui_srv_set_charging(int enable) {
    (void)pmu_set_user_charge(enable);
    ui_srv_stats_invalidate();
    ui_request_render();
}

static void copy_cstr_cap(char *dst, size_t cap, const char *src);

void ui_srv_get_build_info(struct ui_build_info *out) {
    if (out == NULL) {
        return;
    }
    const struct catfish_build_info *bi = catfish_get_build_info();
    copy_cstr_cap(out->build_type, sizeof(out->build_type), bi->build_type);
    copy_cstr_cap(out->build_datetime, sizeof(out->build_datetime), bi->build_datetime);
    copy_cstr_cap(out->compiler, sizeof(out->compiler), bi->compiler);
    copy_cstr_cap(out->opt_flags, sizeof(out->opt_flags), bi->opt_flags);
}

void ui_srv_get_status_bar(struct ui_status_snap *out) {
    if (out == NULL) {
        return;
    }
    uint32_t hh = 0U, mm = 0U, ss = 0U;
    rtc_get_hms(&hh, &mm, &ss);
    struct pmu_state pst;
    pmu_get_state(&pst);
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
    out->reserved = 0U;
#if !defined(CATFISHOS_HOST_TEST) && CATFISHOS_CONFIG_WIFI
    struct ui_wifi_stats wst;
    ui_srv_wifi_get(&wst);
    out->wifi_link_state = wst.link_state;
    out->wifi_rssi_dbm = wst.rssi_dbm;
    out->wifi_ip = wst.ip;
#elif defined(CATFISHOS_HOST_TEST)
    struct ui_wifi_stats wst;
    ui_srv_wifi_get(&wst);
    out->wifi_link_state = wst.link_state;
    out->wifi_rssi_dbm = wst.rssi_dbm;
    out->wifi_ip = wst.ip;
#else
    out->wifi_link_state = 0U;
    out->wifi_rssi_dbm = 0;
    out->wifi_ip = 0U;
#endif
}

static ipc_port_t s_host_timer_port = IPC_PORT_NONE;

uint16_t *ui_srv_fb_ptr(void) {
    return lcd_framebuffer();
}

void ui_srv_present(uint16_t y0, uint16_t y1, int has_dirty) {
    if (has_dirty && y0 < y1) {
        lcd_mark_dirty(y0, y1);
    }
    (void)lcd_present();
}

void ui_srv_hw_set_backlight(uint8_t pct) {
    (void)lcd_set_backlight(pct);
}

void ui_srv_sync_state(int active, enum ui_theme_id theme, uint8_t backlight) {
    (void)active;
    (void)theme;
    (void)backlight;
}

void ui_srv_sleep_display(void) {
#ifndef CATFISHOS_HOST_TEST
    pm_enter_sleep();
#else
    ui_on_pm_sleep();
    tsp_irq_enable(0);
    (void)lcd_set_backlight(0U);
    (void)lcd_display_on(0);
    (void)lcd_sleep(1);
#endif
}

void ui_srv_wake_display(void) {
#ifndef CATFISHOS_HOST_TEST
    pm_wake();
#else
    uint8_t bl = 100U;
    (void)lcd_sleep(0);
    (void)lcd_display_on(1);
    tsp_irq_enable(1);
    ui_on_pm_wake(&bl);
    (void)lcd_set_backlight(bl);
#endif
}

int ui_srv_timer_add(uint32_t period_ms, int periodic, uint32_t cookie, uint32_t *out_id) {
    if (s_host_timer_port == IPC_PORT_NONE) {
        return -1;
    }
    return ipc_timer_add(s_host_timer_port, period_ms, periodic, cookie, out_id);
}

void ui_srv_timer_cancel(uint32_t id) {
    if (id != 0U) {
        (void)ipc_timer_cancel(id);
    }
}

void ui_srv_log(const char *msg) {
    if (msg != NULL) {
        klogf("%s", msg);
    }
}

uint32_t ui_srv_wp_count(void) {
    return ui_wp_dec_count();
}

int ui_srv_wp_info(uint32_t idx, char name[32], char short_name[16],
                   char license[32], uint16_t *out_swatch) {
    struct ui_wp_meta m;
    if (ui_wp_dec_meta(idx, &m) != 0) {
        return -1;
    }
    copy_cstr_cap(name, 32U, m.name);
    copy_cstr_cap(short_name, 16U, m.short_name);
    copy_cstr_cap(license, 32U, m.license);
    if (out_swatch != NULL) {
        *out_swatch = m.swatch;
    }
    return 0;
}

void ui_srv_wp_decode(uint32_t idx, uint16_t *dst_fb, int16_t dst_w, int16_t dst_h,
                      int16_t dx, int16_t dy, int16_t dw, int16_t dh,
                      int16_t cx0, int16_t cy0, int16_t cx1, int16_t cy1) {
    ui_wp_dec_blit(dst_fb, dst_w, dst_h, dx, dy, dw, dh, cx0, cy0, cx1, cy1, idx);
}

static void on_host_ui_timer(const struct ipc_msg *msg, void *ctx) {
    (void)ctx;
    ui_handle_timer(msg);
}

void ui_srv_host_bind_timer(ipc_port_t port) {
    s_host_timer_port = port;
    if (port != IPC_PORT_NONE) {
        (void)ipc_port_bind(port, on_host_ui_timer, NULL);
    }
}

static struct ui_device_info s_dev_info;
static uint8_t s_dev_info_loaded;

static void copy_cstr_cap(char *dst, size_t cap, const char *src) {
    size_t pos = 0U;
    ui_fmt_str(dst, cap, &pos, src);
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

void ui_srv_get_device_info(struct ui_device_info *out) {
    if (out == NULL) {
        return;
    }
    ensure_device_info();
    *out = s_dev_info;
}

const char *ui_srv_device_model(void) {
    ensure_device_info();
    return s_dev_info.model;
}

uint32_t ui_srv_get_threads(struct ui_thread_snap *out, uint32_t max) {
    if (out == NULL || max == 0U) {
        return 0U;
    }
    struct thread_info th[THREAD_MAX];
    uint32_t n = thread_list(th, THREAD_MAX);
    if (n > max) {
        n = max;
    }
    for (uint32_t i = 0U; i < n; i++) {
        out[i].id = th[i].id;
        out[i].switches = th[i].switches;
        out[i].mode = th[i].is_user ? 0U : 1U;
        out[i].state = (th[i].state == THREAD_RUNNING) ? 1U
                     : ((th[i].state == THREAD_READY) ? 0U : 2U);
        out[i].prio = th[i].prio;
        for (size_t k = 0U; k < 15U; k++) {
            out[i].name[k] = th[i].name[k];
            if (th[i].name[k] == '\0') {
                break;
            }
        }
        out[i].name[15] = '\0';
    }
    return n;
}

void ui_srv_get_hms(uint32_t *hh, uint32_t *mm, uint32_t *ss, uint32_t *sub) {
    uint32_t h = 0U, m = 0U, s = 0U;
    rtc_get_hms(&h, &m, &s);
    if (hh != NULL) {
        *hh = h;
    }
    if (mm != NULL) {
        *mm = m;
    }
    if (ss != NULL) {
        *ss = s;
    }
    if (sub != NULL) {
        *sub = rtc_subsec();
    }
}

void ui_srv_get_datetime(uint16_t *year, uint8_t *month, uint8_t *day, uint8_t *wday,
                         uint8_t *hh, uint8_t *mm, uint8_t *ss) {
    rtc_get_datetime(year, month, day, wday, hh, mm, ss);
}

int ui_srv_set_datetime(uint16_t year, uint8_t month, uint8_t day,
                        uint8_t hh, uint8_t mm, uint8_t ss) {
    int rc = rtc_set_datetime(year, month, day, hh, mm, ss);
    if (rc == 0) {
        ui_invalidate_status_clock();
        ui_request_render();
    }
    return rc;
}

uint8_t ui_srv_days_in_month(uint16_t year, uint8_t month) {
    return rtc_days_in_month(year, month);
}

void ui_srv_fmt_date(char *dst, size_t cap, uint16_t year, uint8_t month,
                     uint8_t day, uint8_t wday) {
    static const char *const k_wday[7] = { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" };
    static const char *const k_mon[12] = {
        "Jan", "Feb", "Mar", "Apr", "May", "Jun",
        "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"
    };
    if (dst == NULL || cap == 0U) {
        return;
    }
    size_t pos = 0U;
    ui_fmt_str(dst, cap, &pos, k_wday[(wday < 7U) ? wday : 0U]);
    ui_fmt_str(dst, cap, &pos, ", ");
    ui_fmt_str(dst, cap, &pos, k_mon[(month >= 1U && month <= 12U) ? (month - 1U) : 0U]);
    ui_fmt_ch(dst, cap, &pos, ' ');
    ui_fmt_u32(dst, cap, &pos, day);
    ui_fmt_str(dst, cap, &pos, ", ");
    ui_fmt_u32(dst, cap, &pos, year);
}

uint32_t ui_srv_uptime_ms(void) {
    return uptime_ms();
}

uint32_t ui_srv_log_seq(void) {
    return log_write_seq();
}

size_t ui_srv_log_tail(char *dst, size_t cap, uint32_t *out_seq) {
    uint32_t n = log_copy_tail(dst, (uint32_t)cap);
    if (out_seq != NULL) {
        *out_seq = log_write_seq();
    }
    return (size_t)n;
}

#if CATFISHOS_CONFIG_AUDIO
static uint8_t q15_to_pct(uint16_t v) {
    uint32_t pct = ((uint32_t)v * 100U + 16384U) >> 15;
    return (uint8_t)((pct > 100U) ? 100U : pct);
}

void ui_srv_audio_get(struct ui_audio_stats *out) {
    if (out == NULL) {
        return;
    }
    struct audio_state st;
    audio_get_state(&st);
    out->dsp_booted = st.dsp_booted;
    out->fw_loaded = st.fw_loaded;
    out->route = st.route;
    out->mic = st.mic;
    out->volume = st.volume;
    out->mic_gain = st.mic_gain;
    out->muted = st.muted;
    out->tone_active = st.tone_active;
    out->pcm_tx_active = st.pcm_tx_active;
    out->pcm_rx_active = st.pcm_rx_active;
    out->loopback = st.loopback;
    out->mic_peak_pct = q15_to_pct(st.mic_peak_q15);
    out->mic_rms_pct = q15_to_pct(st.mic_rms_q15);
    out->dsp_ver = st.dsp_ver;
    out->dsp_irqs = st.dsp_irqs;
}

int ui_srv_audio_set_route(uint8_t route) {
    return audio_set_route((enum audio_route)route);
}

int ui_srv_audio_set_volume(uint8_t pct) {
    return audio_set_volume(pct);
}

int ui_srv_audio_set_mute(int mute) {
    return audio_set_mute(mute);
}

int ui_srv_audio_beep(void) {
    int rc = audio_play_chime(AUDIO_CHIME_BEEP);
    if (rc != AUDIO_OK && rc != AUDIO_ERR_STATE &&
        rc != AUDIO_ERR_TIMEOUT && rc != AUDIO_ERR_NOMEM) {
        rc = audio_tone_start(880U, 0U, 200U, 80U);
    }
    return rc;
}

int ui_srv_audio_mic_toggle(uint8_t mic) {
    if (mic == 0U) {
        return audio_pcm_rx_stop();
    }
    return audio_pcm_rx_start((enum audio_mic)mic);
}

int ui_srv_audio_set_loopback(int enable) {
    return audio_set_loopback(enable);
}

const char *ui_srv_audio_err_str(int rc) {
    switch (rc) {
    case AUDIO_ERR_TIMEOUT: return "DSP timeout";
    case AUDIO_ERR_NOMEM:   return "Audio OOM";
    default:                return "DSP not booted";
    }
}

/* ---------- RAM-backed Voice Recorder Service ---------- */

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

static void rec_free_slot(uint32_t idx) {
    if (idx >= UI_REC_MAX_CLIPS) {
        return;
    }
    if (s_rec_clips[idx].pcm != NULL) {
        UI_HEAP_FREE(s_rec_clips[idx].pcm);
        s_rec_clips[idx].pcm = NULL;
    }
    s_rec_clips[idx].samples = 0U;
    s_rec_clips[idx].mic = 0U;
}

void ui_srv_rec_get_state(struct ui_rec_state *out) {
    if (out == NULL) {
        return;
    }
    uint32_t total = 0U;
    for (uint32_t i = 0U; i < s_rec_count; i++) {
        total += s_rec_clips[i].samples * (uint32_t)sizeof(int16_t);
    }
    out->recording = s_rec_active;
    out->playing = s_rec_playing;
    out->mic = s_rec_mic;
    out->clip_count = s_rec_count;
    out->cur_samples = s_rec_active ? s_rec_pos : 0U;
    out->play_pos = s_rec_playing ? s_play_pos : 0U;
    out->play_len = (s_rec_playing && s_play_idx < s_rec_count)
                  ? s_rec_clips[s_play_idx].samples : 0U;
    out->total_bytes = total;
}

int ui_srv_rec_get_clip(uint32_t idx, struct ui_rec_clip_info *out) {
    if (out == NULL || idx >= s_rec_count) {
        return -1;
    }
    out->samples = s_rec_clips[idx].samples;
    out->sec = (out->samples + UI_REC_RATE_HZ / 2U) / UI_REC_RATE_HZ;
    out->mic = s_rec_clips[idx].mic;
    return 0;
}

static uint32_t s_rec_last_render_ms;

int ui_srv_rec_start(uint8_t mic) {
    ui_srv_rec_stop();
    if (s_rec_count >= UI_REC_MAX_CLIPS) {
        return -1;
    }
    int16_t *buf = (int16_t *)UI_HEAP_ALLOC((size_t)UI_REC_MAX_SAMPLES * sizeof(int16_t));
    if (buf == NULL) {
        return AUDIO_ERR_NOMEM;
    }
    uint8_t m = (mic == 2U) ? 2U : 1U;
    int rc = audio_pcm_rx_start((enum audio_mic)m);
    if (rc != AUDIO_OK) {
        UI_HEAP_FREE(buf);
        return rc;
    }
    s_rec_buf = buf;
    s_rec_pos = 0U;
    s_rec_mic = m;
    s_rec_active = 1U;
    s_rec_last_render_ms = uptime_ms();
    ui_request_anim();
    return 0;
}

void ui_srv_rec_stop(void) {
    if (s_rec_active) {
        s_rec_active = 0U;
        (void)audio_pcm_rx_stop();
        if (s_rec_buf != NULL && s_rec_pos >= 800U && s_rec_count < UI_REC_MAX_CLIPS) {
            s_rec_clips[s_rec_count].pcm = s_rec_buf;
            s_rec_clips[s_rec_count].samples = s_rec_pos;
            s_rec_clips[s_rec_count].mic = s_rec_mic;
            s_rec_count++;
        } else if (s_rec_buf != NULL) {
            UI_HEAP_FREE(s_rec_buf);
        }
        s_rec_buf = NULL;
        s_rec_pos = 0U;
    }
    if (s_rec_playing) {
        s_rec_playing = 0U;
        (void)audio_pcm_tx_stop();
    }
}

int ui_srv_rec_play(uint32_t idx) {
    ui_srv_rec_stop();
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
    ui_request_anim();
    return 0;
}

void ui_srv_rec_delete(uint32_t idx) {
    if (idx >= s_rec_count) {
        return;
    }
    if (s_rec_playing && s_play_idx == (uint8_t)idx) {
        ui_srv_rec_stop();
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

void ui_srv_rec_clear_all(void) {
    ui_srv_rec_stop();
    for (uint32_t i = 0U; i < UI_REC_MAX_CLIPS; i++) {
        rec_free_slot(i);
    }
    s_rec_count = 0U;
}

void ui_srv_rec_pump(void) {
    uint32_t now = uptime_ms();
    if (s_rec_active && s_rec_buf != NULL) {
        uint32_t rem = UI_REC_MAX_SAMPLES - s_rec_pos;
        if (rem > 0U) {
            uint32_t n = audio_pcm_rx_read(s_rec_buf + s_rec_pos, (rem > 1024U) ? 1024U : rem);
            s_rec_pos += n;
        }
        if (s_rec_pos >= UI_REC_MAX_SAMPLES) {
            ui_srv_rec_stop();
            ui_request_render();
        } else {
            ui_request_anim();
            /* Throttle LCD redraws to 4 Hz so 12 ms GRA DMA never starves 200 Hz DSP audio. */
            if ((uint32_t)(now - s_rec_last_render_ms) >= 250U) {
                s_rec_last_render_ms = now;
                ui_request_render();
            }
        }
    } else if (s_rec_playing) {
        if (s_play_idx >= s_rec_count || s_rec_clips[s_play_idx].pcm == NULL) {
            ui_srv_rec_stop();
            ui_request_render();
            return;
        }
        uint32_t len = s_rec_clips[s_play_idx].samples;
        if (s_play_pos < len) {
            uint32_t rem = len - s_play_pos;
            uint32_t wrote = audio_pcm_tx_write(s_rec_clips[s_play_idx].pcm + s_play_pos,
                                                (rem > 1024U) ? 1024U : rem);
            s_play_pos += wrote;
            ui_request_anim();
        } else {
            struct audio_state ast;
            audio_get_state(&ast);
            if (!ast.pcm_tx_active || ast.tx_buffered == 0U) {
                ui_srv_rec_stop();
                ui_request_render();
                return;
            }
            ui_request_anim();
        }
        if ((uint32_t)(now - s_rec_last_render_ms) >= 250U) {
            s_rec_last_render_ms = now;
            ui_request_render();
        }
    }
}

#else
void ui_srv_audio_get(struct ui_audio_stats *out) {
    if (out == NULL) {
        return;
    }
    *out = (struct ui_audio_stats){ 0 };
}
int ui_srv_audio_set_route(uint8_t route) { (void)route; return -1; }
int ui_srv_audio_set_volume(uint8_t pct) { (void)pct; return -1; }
int ui_srv_audio_set_mute(int mute) { (void)mute; return -1; }
int ui_srv_audio_beep(void) { return -1; }
int ui_srv_audio_mic_toggle(uint8_t mic) { (void)mic; return -1; }
int ui_srv_audio_set_loopback(int enable) { (void)enable; return -1; }
const char *ui_srv_audio_err_str(int rc) { (void)rc; return "Audio disabled"; }
void ui_srv_rec_get_state(struct ui_rec_state *out) {
    if (out == NULL) {
        return;
    }
    *out = (struct ui_rec_state){ 0 };
}
int ui_srv_rec_get_clip(uint32_t idx, struct ui_rec_clip_info *out) {
    (void)idx; (void)out; return -1;
}
int ui_srv_rec_start(uint8_t mic) { (void)mic; return -1; }
void ui_srv_rec_stop(void) {}
int ui_srv_rec_play(uint32_t idx) { (void)idx; return -1; }
void ui_srv_rec_delete(uint32_t idx) { (void)idx; }
void ui_srv_rec_clear_all(void) {}
void ui_srv_rec_pump(void) {}
#endif /* CATFISHOS_CONFIG_AUDIO */

/* ---------- On-die FM Radio Service ---------- */

#if CATFISHOS_CONFIG_FMR
void ui_srv_fmr_get(struct ui_fmr_stats *out) {
    if (out == NULL) {
        return;
    }
    struct fmr_state st;
    fmr_get_state(&st);
    out->hw_present = st.hw_present;
    out->powered = st.powered;
    out->muted = st.muted;
    out->speaker = st.speaker;
    out->band = st.band;
    out->hw_tuned = st.hw_tuned;
    out->rssi = st.rssi;
    out->freq_10khz = st.freq_10khz;
    out->raw_id = st.raw_2fa8;
}

int ui_srv_fmr_set_power(int on) {
    return fmr_set_power(on);
}

int ui_srv_fmr_set_freq(uint32_t freq_10khz) {
    return fmr_set_freq(freq_10khz);
}

int ui_srv_fmr_seek(int dir) {
    return fmr_seek(dir);
}

int ui_srv_fmr_set_mute(int mute) {
    return fmr_set_mute(mute);
}

int ui_srv_fmr_set_speaker(int spk) {
    return fmr_set_speaker(spk);
}

int ui_srv_fmr_set_band(uint8_t band) {
    return fmr_set_band(band);
}
#else
void ui_srv_fmr_get(struct ui_fmr_stats *out) {
    if (out == NULL) {
        return;
    }
    *out = (struct ui_fmr_stats){ 0 };
}
int ui_srv_fmr_set_power(int on) { (void)on; return -1; }
int ui_srv_fmr_set_freq(uint32_t freq_10khz) { (void)freq_10khz; return -1; }
int ui_srv_fmr_seek(int dir) { (void)dir; return -1; }
int ui_srv_fmr_set_mute(int mute) { (void)mute; return -1; }
int ui_srv_fmr_set_speaker(int spk) { (void)spk; return -1; }
int ui_srv_fmr_set_band(uint8_t band) { (void)band; return -1; }
#endif /* CATFISHOS_CONFIG_FMR */

/* ---------- AR6005G Wi-Fi & IPv4 Network Service ---------- */

static void ui_fmt_ip_u8(uint8_t v, char *buf, size_t cap, size_t *pos) {
    char tmp[4];
    size_t n = 0U;
    if (v == 0U) {
        tmp[n++] = '0';
    } else {
        while (v > 0U && n < 3U) {
            tmp[n++] = (char)('0' + (v % 10U));
            v = (uint8_t)(v / 10U);
        }
    }
    while (n > 0U && *pos + 1U < cap) {
        buf[(*pos)++] = tmp[--n];
    }
}

void ui_srv_fmt_ip4(uint32_t ip, char *buf, size_t cap) {
    if (buf == NULL || cap == 0U) {
        return;
    }
    size_t pos = 0U;
    for (int i = 3; i >= 0; i--) {
        ui_fmt_ip_u8((uint8_t)((ip >> (i * 8)) & 0xFFU), buf, cap, &pos);
        if (i > 0 && pos + 1U < cap) {
            buf[pos++] = '.';
        }
    }
    buf[pos] = '\0';
}

#if !defined(CATFISHOS_HOST_TEST) && CATFISHOS_CONFIG_WIFI
void ui_srv_wifi_get(struct ui_wifi_stats *out) {
    if (out == NULL) {
        return;
    }
    struct wifi_state wst;
    struct net_state nst;
    wifi_get_state(&wst);
    net_get_state(&nst);
    out->link_state = wst.link_state;
    out->busy = wifi_svc_is_busy() ? 1U : 0U;
    out->scanning = wst.scanning;
    out->assoc_ok = wst.assoc_ok;
    out->eapol_state = wst.eapol_state;
    out->dhcp_state = nst.dhcp_state;
    out->ping_ok = nst.last_ping_ok;
    for (uint32_t i = 0U; i < 6U; i++) {
        out->mac[i] = wst.mac_addr[i];
    }
    out->freq_mhz = wst.conn_freq_mhz;
    out->rssi_dbm = wst.conn_rssi_dbm;
    out->bss_count = wst.bss_count;
    out->ip = nst.ip;
    out->mask = nst.mask;
    out->gw = nst.gw;
    out->dns = nst.dns;
    out->rx_pkts = nst.rx_ip;
    out->tx_pkts = nst.tx_ip;
    out->ping_rtt_ms = nst.last_ping_rtt_ms;
    for (uint32_t i = 0U; i < 32U; i++) {
        out->ssid[i] = wst.conn_ssid[i];
        if (wst.conn_ssid[i] == '\0') {
            break;
        }
    }
    out->ssid[32] = '\0';
}

uint32_t ui_srv_wifi_get_bss(struct ui_wifi_bss *out, uint32_t max_entries) {
    if (out == NULL || max_entries == 0U) {
        return 0U;
    }
    static struct wifi_bss raw[WIFI_MAX_BSS];
    uint32_t n = wifi_get_bss_list(raw, WIFI_MAX_BSS);
    if (n > max_entries) {
        n = max_entries;
    }
    for (uint32_t i = 0U; i < n; i++) {
        for (uint32_t k = 0U; k < 32U; k++) {
            out[i].ssid[k] = raw[i].ssid[k];
            if (raw[i].ssid[k] == '\0') {
                break;
            }
        }
        out[i].ssid[32] = '\0';
        for (uint32_t k = 0U; k < 6U; k++) {
            out[i].bssid[k] = raw[i].bssid[k];
        }
        out[i].freq_mhz = raw[i].freq_mhz;
        out[i].rssi_dbm = raw[i].rssi_dbm;
        out[i].sec_flags = raw[i].sec_flags;
        out[i].saved = wifi_svc_has_saved_cred(raw[i].ssid) ? 1U : 0U;
    }
    return n;
}

uint32_t ui_srv_wifi_get_saved(struct ui_wifi_saved *out, uint32_t max_entries) {
    if (out == NULL || max_entries == 0U) {
        return 0U;
    }
    char ssids[4][33];
    uint8_t has_pass[4];
    uint32_t cap = (max_entries < 4U) ? max_entries : 4U;
    uint32_t n = wifi_svc_get_saved(ssids, has_pass, cap);
    for (uint32_t i = 0U; i < n; i++) {
        for (uint32_t k = 0U; k < 32U; k++) {
            out[i].ssid[k] = ssids[i][k];
            if (ssids[i][k] == '\0') {
                break;
            }
        }
        out[i].ssid[32] = '\0';
        out[i].has_pass = has_pass[i];
    }
    return n;
}

int ui_srv_wifi_forget(const char *ssid) {
    return wifi_svc_forget_cred(ssid);
}

int ui_srv_wifi_dhcp_renew(void) {
    return wifi_svc_dhcp();
}

int ui_srv_wifi_set_power(int on) {
    return on ? wifi_svc_boot(0U) : wifi_svc_off();
}

int ui_srv_wifi_scan(void) {
    return wifi_svc_scan(NULL);
}

int ui_srv_wifi_connect(const char *ssid, const char *passphrase) {
    return wifi_svc_connect(ssid, passphrase);
}

int ui_srv_wifi_disconnect(void) {
    return wifi_svc_disconnect();
}

int ui_srv_wifi_ping_gw(void) {
    struct net_state nst;
    net_get_state(&nst);
    if (nst.gw == 0U) {
        return -1;
    }
    char sgw[16];
    net_fmt_ip4(nst.gw, sgw, sizeof(sgw));
    return wifi_svc_ping(sgw, 1U);
}
#elif !defined(CATFISHOS_HOST_TEST)
void ui_srv_wifi_get(struct ui_wifi_stats *out) {
    if (out == NULL) {
        return;
    }
    *out = (struct ui_wifi_stats){ 0 };
}
uint32_t ui_srv_wifi_get_bss(struct ui_wifi_bss *out, uint32_t max_entries) {
    (void)out; (void)max_entries; return 0U;
}
uint32_t ui_srv_wifi_get_saved(struct ui_wifi_saved *out, uint32_t max_entries) {
    (void)out; (void)max_entries; return 0U;
}
int ui_srv_wifi_forget(const char *ssid) { (void)ssid; return -1; }
int ui_srv_wifi_dhcp_renew(void) { return -1; }
int ui_srv_wifi_set_power(int on) { (void)on; return -1; }
int ui_srv_wifi_scan(void) { return -1; }
int ui_srv_wifi_connect(const char *ssid, const char *passphrase) {
    (void)ssid; (void)passphrase; return -1;
}
int ui_srv_wifi_disconnect(void) { return -1; }
int ui_srv_wifi_ping_gw(void) { return -1; }
#else
static struct ui_wifi_stats s_host_wifi;
static struct ui_wifi_saved s_host_saved[4];
static struct ui_wifi_bss   s_host_bss[2] = {
    { "TP-Link_Guest_1A60", { 0xBE, 0x07, 0x1D, 0xBC, 0x1A, 0x5F }, 2422U, -58,
      UI_WIFI_SEC_WPA2 | UI_WIFI_SEC_WPA3, 0U },
    { "OpenLab",            { 0x02, 0x16, 0x78, 0x24, 0x0F, 0x38 }, 2447U, -72,
      0U, 0U }
};

static int host_str_eq(const char *a, const char *b) {
    size_t i = 0U;
    while (a[i] != '\0' && b[i] != '\0') {
        if (a[i] != b[i]) return 0;
        i++;
    }
    return (a[i] == b[i]) ? 1 : 0;
}

void ui_srv_wifi_get(struct ui_wifi_stats *out) {
    if (out != NULL) {
        *out = s_host_wifi;
    }
}

uint32_t ui_srv_wifi_get_bss(struct ui_wifi_bss *out, uint32_t max_entries) {
    if (out == NULL || max_entries == 0U || s_host_wifi.link_state < 4U) {
        return 0U;
    }
    uint32_t n = (max_entries < 2U) ? max_entries : 2U;
    for (uint32_t i = 0U; i < n; i++) {
        out[i] = s_host_bss[i];
        out[i].saved = 0U;
        for (uint32_t s = 0U; s < 4U; s++) {
            if (s_host_saved[s].ssid[0] != '\0' &&
                s_host_saved[s].has_pass &&
                host_str_eq(s_host_saved[s].ssid, out[i].ssid)) {
                out[i].saved = 1U;
                break;
            }
        }
    }
    return n;
}

uint32_t ui_srv_wifi_get_saved(struct ui_wifi_saved *out, uint32_t max_entries) {
    if (out == NULL || max_entries == 0U) {
        return 0U;
    }
    uint32_t n = 0U;
    for (uint32_t i = 0U; i < 4U && n < max_entries; i++) {
        if (s_host_saved[i].ssid[0] != '\0') {
            out[n++] = s_host_saved[i];
        }
    }
    return n;
}

int ui_srv_wifi_forget(const char *ssid) {
    if (ssid == NULL || ssid[0] == '\0') {
        return -1;
    }
    for (uint32_t i = 0U; i < 4U; i++) {
        if (s_host_saved[i].ssid[0] != '\0' && host_str_eq(s_host_saved[i].ssid, ssid)) {
            s_host_saved[i].ssid[0] = '\0';
            s_host_saved[i].has_pass = 0U;
            return 0;
        }
    }
    return -1;
}

int ui_srv_wifi_dhcp_renew(void) {
    if (s_host_wifi.link_state != 7U) {
        return -1;
    }
    s_host_wifi.ip = 0xC0A80064U;
    s_host_wifi.mask = 0xFFFFFF00U;
    s_host_wifi.gw = 0xC0A80001U;
    s_host_wifi.dns = 0xC0A80001U;
    s_host_wifi.dhcp_state = 3U;
    return 0;
}

int ui_srv_wifi_set_power(int on) {
    if (on) {
        s_host_wifi.link_state = 4U;
        s_host_wifi.bss_count = 2U;
        s_host_wifi.mac[0] = 0x00U; s_host_wifi.mac[1] = 0x03U; s_host_wifi.mac[2] = 0x7FU;
        s_host_wifi.mac[3] = 0x05U; s_host_wifi.mac[4] = 0xC0U; s_host_wifi.mac[5] = 0x06U;
    } else {
        s_host_wifi.link_state = 0U;
        s_host_wifi.bss_count = 0U;
        s_host_wifi.ip = 0U;
        s_host_wifi.gw = 0U;
        s_host_wifi.dhcp_state = 0U;
        s_host_wifi.ssid[0] = '\0';
    }
    return 0;
}

int ui_srv_wifi_scan(void) {
    if (s_host_wifi.link_state < 4U) {
        return -1;
    }
    s_host_wifi.bss_count = 2U;
    return 0;
}

int ui_srv_wifi_connect(const char *ssid, const char *passphrase) {
    if (ssid == NULL || ssid[0] == '\0' || s_host_wifi.link_state < 4U) {
        return -1;
    }
    if (passphrase != NULL) {
        size_t n = 0U;
        while (passphrase[n] != '\0') {
            n++;
        }
        if (n < 8U) {
            return -1;
        }
    }
    size_t i = 0U;
    while (ssid[i] != '\0' && i < 32U) {
        s_host_wifi.ssid[i] = ssid[i];
        i++;
    }
    s_host_wifi.ssid[i] = '\0';
    int slot = -1;
    for (int s = 0; s < 4; s++) {
        if (s_host_saved[s].ssid[0] != '\0' && host_str_eq(s_host_saved[s].ssid, ssid)) {
            slot = s;
            break;
        }
        if (s_host_saved[s].ssid[0] == '\0' && slot < 0) {
            slot = s;
        }
    }
    if (slot >= 0) {
        for (size_t k = 0U; k <= i; k++) {
            s_host_saved[slot].ssid[k] = s_host_wifi.ssid[k];
        }
        s_host_saved[slot].has_pass = (passphrase != NULL) ? 1U : 0U;
    }
    s_host_wifi.link_state = 7U;
    s_host_wifi.assoc_ok = 1U;
    s_host_wifi.eapol_state = 3U;
    s_host_wifi.freq_mhz = 2422U;
    s_host_wifi.rssi_dbm = -58;
    s_host_wifi.ip = 0xC0A80064U;
    s_host_wifi.mask = 0xFFFFFF00U;
    s_host_wifi.gw = 0xC0A80001U;
    s_host_wifi.dns = 0xC0A80001U;
    s_host_wifi.dhcp_state = 3U;
    return 0;
}

int ui_srv_wifi_disconnect(void) {
    s_host_wifi.link_state = 4U;
    s_host_wifi.ip = 0U;
    s_host_wifi.gw = 0U;
    s_host_wifi.dhcp_state = 0U;
    s_host_wifi.ssid[0] = '\0';
    return 0;
}

int ui_srv_wifi_ping_gw(void) {
    if (s_host_wifi.gw == 0U) {
        return -1;
    }
    s_host_wifi.ping_ok = 1U;
    s_host_wifi.ping_rtt_ms = 12U;
    return 0;
}
#endif
