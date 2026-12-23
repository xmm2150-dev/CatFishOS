/*
 * ui_services.c - System service facade (ui_srv_*) isolating apps from drivers/kernel.
 */
#include "ui_priv.h"

#include "audio.h"
#include "build_info.h"
#include "dwc2.h"
#include "icu.h"
#include "kpd.h"
#include "lcd.h"
#include "log.h"
#include "mm.h"
#include "pm.h"
#include "pmu.h"
#include "rtc.h"
#include "thread.h"
#include "time.h"
#include "tsp.h"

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

void ui_srv_get_stats(struct ui_sys_stats *out) {
    if (out == NULL) {
        return;
    }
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
    lcd_get_dma_stats(&out->lcd_dma_irqs, &out->lcd_dma_wfis, &dma_on);
    out->mm_free_bytes = (uint32_t)mm_free_bytes();
    out->mm_total_bytes = (uint32_t)mm_total_bytes();
    out->mm_used_bytes = (uint32_t)mm_used_bytes();
    out->mm_allocs = mm_alloc_count();
    out->dma_free_bytes = (uint32_t)mm_dma_free_bytes();
    out->dma_total_bytes = (uint32_t)mm_dma_total_bytes();
    out->dma_used_bytes = (uint32_t)mm_dma_used_bytes();
    out->uptime_ms = uptime_ms();
    out->ipc_sent = ist.sent;
    out->ipc_dropped = ist.dropped;
    out->ipc_timers = ist.timers_fired;
    out->wfi_idle = ist.wfi_sleeps;
    out->irq_total = icu_total_irqs();
    out->ctx_switches = total_sw;
    out->cpu_mhz = (uint16_t)((time_cpu_khz() + 500U) / 1000U);
    out->cpu_load_pct = time_cpu_load_pct();
    out->lcd_dma_on = dma_on ? 1U : 0U;
    out->dwc2_irqs = dwc2_irq_count();
    out->tsp_irq_hits = tst.irq_hits;
    out->tsp_samples = tst.samples;
    out->kpd_irq_hits = kpd_irq_count();
    out->tsp_x = (int16_t)tst.x;
    out->tsp_y = (int16_t)tst.y;
    out->tsp_fw_ver = (uint8_t)tst.fw_ver;
    out->tsp_present = tst.present ? 1U : 0U;
    out->battery_ok = pmu_battery_present() ? 1U : 0U;
    out->battery_mv = pst.vbat_mv;
    out->battery_pct = pst.battery_pct;
    out->battery_valid = pst.vbat_valid;
    out->charging = pst.charging;
    out->charge_full = pst.charge_full;
    out->charger_type = pst.charger_type;
    out->pmu_present = pst.present;
    out->chg_user_off = pst.user_disabled;
    out->usb_cfg = usb_is_configured() ? 1U : 0U;
    out->dwc2_irq_on = dwc2_irq_is_enabled() ? 1U : 0U;
#ifndef CATFISHOS_HOST_TEST
    struct pm_stats pmst;
    pm_get_stats(&pmst);
    out->deep_idle = pmst.deep_idle;
    out->auto_dim_ms = pmst.auto_dim_ms;
    out->auto_sleep_ms = pmst.auto_sleep_ms;
    out->sleep_count = pmst.sleep_count;
    out->total_sleep_ms = pmst.total_sleep_ms;
    out->dvfs_sched = (time_get_dvfs_mode() != CPU_DVFS_OFF) ? 1U : 0U;
#else
    out->deep_idle = 0U;
    out->auto_dim_ms = s_host_auto_dim_ms;
    out->auto_sleep_ms = s_host_auto_sleep_ms;
    out->sleep_count = 0U;
    out->total_sleep_ms = 0U;
    out->dvfs_sched = (time_get_dvfs_mode() != CPU_DVFS_OFF) ? 1U : 0U;
#endif
}

void ui_srv_set_dvfs_sched(int on) {
    time_set_dvfs_mode(on ? CPU_DVFS_SCHED : CPU_DVFS_OFF);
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
}

void ui_srv_set_charging(int enable) {
    (void)pmu_set_user_charge(enable);
    ui_request_render();
}

void ui_srv_get_build_info(struct ui_build_info *out) {
    if (out == NULL) {
        return;
    }
    const struct catfish_build_info *bi = catfish_get_build_info();
    out->build_type = bi->build_type;
    out->build_datetime = bi->build_datetime;
    out->compiler = bi->compiler;
    out->opt_flags = bi->opt_flags;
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
    if (rc != AUDIO_OK) {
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
