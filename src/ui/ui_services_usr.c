/*
 * ui_services_usr.c - USR32 client facade implementing ui_srv_* via SYS_UI_CTL.
 *
 * Linked solely into the isolated .user image (build/ui_usr.o).  Never calls
 * kernel functions or touches MMIO directly; all privileged operations go
 * through SWI syscalls (usys_ui_ctl / usys_ipc_* / usys_log_write).
 */
#include "syscall.h"
#include "ui_abi.h"
#include "ui_priv.h"

#include <stddef.h>

static uint16_t             *s_fb_va;
static struct ui_sys_stats   s_stats_cache;
static uint8_t               s_stats_in_frame;
static uint8_t               s_stats_valid;
static struct ui_build_info  s_build_info;
static uint8_t               s_build_info_loaded;
static struct ui_device_info s_dev_info;
static uint8_t               s_dev_info_loaded;

static int32_t ui_ctl(enum ui_ctl_op op, void *buf, uint32_t len) {
    return usys_ui_ctl((uint32_t)op, buf, len);
}

static size_t cstr_len(const char *s) {
    size_t n = 0U;
    if (s == NULL) {
        return 0U;
    }
    while (s[n] != '\0') {
        n++;
    }
    return n;
}

static void copy_cstr_cap(char *dst, size_t cap, const char *src) {
    size_t pos = 0U;
    ui_fmt_str(dst, cap, &pos, src);
}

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
    if (ui_ctl(UI_CTL_GET_STATS, &s_stats_cache, sizeof(s_stats_cache)) == SYSCALL_OK) {
        if (s_stats_in_frame) {
            s_stats_valid = 1U;
        }
        *out = s_stats_cache;
    } else {
        *out = (struct ui_sys_stats){ 0 };
    }
}

void ui_srv_get_status_bar(struct ui_status_snap *out) {
    if (out == NULL) {
        return;
    }
    if (ui_ctl(UI_CTL_GET_STATUS_BAR, out, sizeof(*out)) != SYSCALL_OK) {
        *out = (struct ui_status_snap){ 0 };
    }
}

void ui_srv_get_build_info(struct ui_build_info *out) {
    if (out == NULL) {
        return;
    }
    if (!s_build_info_loaded) {
        if (ui_ctl(UI_CTL_GET_BUILD_INFO, &s_build_info, sizeof(s_build_info)) == SYSCALL_OK) {
            s_build_info_loaded = 1U;
        } else {
            s_build_info = (struct ui_build_info){ 0 };
        }
    }
    *out = s_build_info;
}

static void ensure_device_info(void) {
    if (s_dev_info_loaded) {
        return;
    }
    if (ui_ctl(UI_CTL_GET_DEVICE_INFO, &s_dev_info, sizeof(s_dev_info)) == SYSCALL_OK) {
        s_dev_info_loaded = 1U;
    } else {
        s_dev_info = (struct ui_device_info){ 0 };
        copy_cstr_cap(s_dev_info.model, sizeof(s_dev_info.model), "GT-S5222");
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

void ui_srv_set_dvfs_sched(int on) {
    struct ui_abi_u32 req = { .val = on ? 1U : 0U };
    (void)ui_ctl(UI_CTL_SET_DVFS_SCHED, &req, sizeof(req));
    ui_srv_stats_invalidate();
    ui_request_render();
}

void ui_srv_open_settings_page(int page_id) {
    ui_settings_jump(page_id);
}

uint32_t ui_srv_get_bat_history(struct ui_bat_sample *out, uint32_t max,
                                struct ui_bat_hist_meta *meta) {
    static struct ui_abi_bat_hist req;
    req.max_entries = (max < UI_BAT_HIST_MAX) ? max : UI_BAT_HIST_MAX;
    req.count = 0U;
    if (ui_ctl(UI_CTL_GET_BAT_HISTORY, &req, sizeof(req)) != SYSCALL_OK) {
        if (meta != NULL) {
            *meta = (struct ui_bat_hist_meta){ 0 };
        }
        return 0U;
    }
    uint32_t n = (req.count < max) ? req.count : max;
    if (out != NULL && n > 0U) {
        for (uint32_t i = 0U; i < n; i++) {
            out[i] = req.items[i];
        }
    }
    if (meta != NULL) {
        *meta = req.meta;
    }
    return n;
}

void ui_srv_set_auto_dim_ms(uint32_t ms) {
    struct ui_abi_u32 req = { .val = ms };
    (void)ui_ctl(UI_CTL_SET_AUTO_DIM_MS, &req, sizeof(req));
    ui_srv_stats_invalidate();
}

void ui_srv_set_auto_sleep_ms(uint32_t ms) {
    struct ui_abi_u32 req = { .val = ms };
    (void)ui_ctl(UI_CTL_SET_AUTO_SLEEP_MS, &req, sizeof(req));
    ui_srv_stats_invalidate();
}

void ui_srv_set_charging(int enable) {
    struct ui_abi_u32 req = { .val = enable ? 1U : 0U };
    (void)ui_ctl(UI_CTL_SET_CHARGING, &req, sizeof(req));
    ui_srv_stats_invalidate();
    ui_request_render();
}

uint32_t ui_srv_get_threads(struct ui_thread_snap *out, uint32_t max) {
    if (out == NULL || max == 0U) {
        return 0U;
    }
    struct ui_abi_threads req;
    req.max_entries = (max < UI_THREAD_MAX_SNAP) ? max : UI_THREAD_MAX_SNAP;
    req.count = 0U;
    if (ui_ctl(UI_CTL_GET_THREADS, &req, sizeof(req)) != SYSCALL_OK) {
        return 0U;
    }
    uint32_t n = (req.count < max) ? req.count : max;
    for (uint32_t i = 0U; i < n; i++) {
        out[i] = req.items[i];
    }
    return n;
}

void ui_srv_get_hms(uint32_t *hh, uint32_t *mm, uint32_t *ss, uint32_t *sub) {
    struct ui_abi_datetime dt = { 0 };
    (void)ui_ctl(UI_CTL_GET_DATETIME, &dt, sizeof(dt));
    if (hh != NULL) {
        *hh = dt.hh;
    }
    if (mm != NULL) {
        *mm = dt.mm;
    }
    if (ss != NULL) {
        *ss = dt.ss;
    }
    if (sub != NULL) {
        *sub = dt.sub;
    }
}

void ui_srv_get_datetime(uint16_t *year, uint8_t *month, uint8_t *day, uint8_t *wday,
                         uint8_t *hh, uint8_t *mm, uint8_t *ss) {
    struct ui_abi_datetime dt = { 0 };
    (void)ui_ctl(UI_CTL_GET_DATETIME, &dt, sizeof(dt));
    if (year != NULL) {
        *year = dt.year;
    }
    if (month != NULL) {
        *month = dt.month;
    }
    if (day != NULL) {
        *day = dt.day;
    }
    if (wday != NULL) {
        *wday = dt.wday;
    }
    if (hh != NULL) {
        *hh = dt.hh;
    }
    if (mm != NULL) {
        *mm = dt.mm;
    }
    if (ss != NULL) {
        *ss = dt.ss;
    }
}

int ui_srv_set_datetime(uint16_t year, uint8_t month, uint8_t day,
                        uint8_t hh, uint8_t mm, uint8_t ss) {
    struct ui_abi_datetime dt = {
        .year = year, .month = month, .day = day,
        .hh = hh, .mm = mm, .ss = ss
    };
    int rc = ui_ctl(UI_CTL_SET_DATETIME, &dt, sizeof(dt));
    if (rc == 0) {
        ui_invalidate_status_clock();
        ui_request_render();
    }
    return rc;
}

uint8_t ui_srv_days_in_month(uint16_t year, uint8_t month) {
    struct ui_abi_dim_req req = { .year = year, .month = month, .days = 30U };
    (void)ui_ctl(UI_CTL_DAYS_IN_MONTH, &req, sizeof(req));
    return req.days;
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
    struct ui_abi_u32 req = { 0 };
    (void)ui_ctl(UI_CTL_UPTIME_MS, &req, sizeof(req));
    return req.val;
}

uint32_t ui_srv_log_seq(void) {
    struct ui_abi_u32 req = { 0 };
    (void)ui_ctl(UI_CTL_LOG_SEQ, &req, sizeof(req));
    return req.val;
}

size_t ui_srv_log_tail(char *dst, size_t cap, uint32_t *out_seq) {
    if (dst == NULL || cap == 0U) {
        return 0U;
    }
    struct ui_abi_log_tail req = {
        .user_dst = (uint32_t)(uintptr_t)dst,
        .cap = (uint32_t)cap,
        .seq = 0U,
        .len = 0U
    };
    if (ui_ctl(UI_CTL_LOG_TAIL, &req, sizeof(req)) != SYSCALL_OK) {
        dst[0] = '\0';
        return 0U;
    }
    if (out_seq != NULL) {
        *out_seq = req.seq;
    }
    return (size_t)req.len;
}

uint16_t *ui_srv_fb_ptr(void) {
    return s_fb_va;
}

void ui_srv_present(uint16_t y0, uint16_t y1, int has_dirty) {
    struct ui_abi_present req = {
        .y0 = y0,
        .y1 = y1,
        .has_dirty = has_dirty ? 1U : 0U
    };
    (void)ui_ctl(UI_CTL_PRESENT, &req, sizeof(req));
}

void ui_srv_hw_set_backlight(uint8_t pct) {
    struct ui_abi_u32 req = { .val = pct };
    (void)ui_ctl(UI_CTL_SET_BACKLIGHT, &req, sizeof(req));
}

void ui_srv_sync_state(int active, enum ui_theme_id theme, uint8_t backlight) {
    struct ui_abi_sync_state req = {
        .active = active ? 1U : 0U,
        .theme = (uint8_t)theme,
        .backlight = backlight
    };
    (void)ui_ctl(UI_CTL_SYNC_STATE, &req, sizeof(req));
}

void ui_srv_sleep_display(void) {
    (void)ui_ctl(UI_CTL_SLEEP_DISPLAY, NULL, 0U);
}

void ui_srv_wake_display(void) {
    (void)ui_ctl(UI_CTL_WAKE_DISPLAY, NULL, 0U);
}

int ui_srv_timer_add(uint32_t period_ms, int periodic, uint32_t cookie, uint32_t *out_id) {
    struct ui_abi_timer req = {
        .period_ms = period_ms,
        .cookie = cookie,
        .id = 0U,
        .periodic = periodic ? 1U : 0U
    };
    int rc = ui_ctl(UI_CTL_TIMER_ADD, &req, sizeof(req));
    if (rc == 0 && out_id != NULL) {
        *out_id = req.id;
    }
    return rc;
}

void ui_srv_timer_cancel(uint32_t id) {
    if (id == 0U) {
        return;
    }
    struct ui_abi_u32 req = { .val = id };
    (void)ui_ctl(UI_CTL_TIMER_CANCEL, &req, sizeof(req));
}

void ui_srv_log(const char *msg) {
    if (msg == NULL) {
        return;
    }
    size_t len = cstr_len(msg);
    if (len > 128U) {
        len = 128U;
    }
    if (len > 0U) {
        (void)usys_log_write(msg, (uint32_t)len);
    }
}

uint32_t ui_srv_wp_count(void) {
    struct ui_abi_u32 req = { 0 };
    if (ui_ctl(UI_CTL_WP_COUNT, &req, sizeof(req)) != SYSCALL_OK) {
        return 0U;
    }
    return req.val;
}

int ui_srv_wp_info(uint32_t idx, char name[32], char short_name[16],
                   char license[32], uint16_t *out_swatch) {
    struct ui_abi_wp_info req = { .idx = idx };
    if (ui_ctl(UI_CTL_WP_INFO, &req, sizeof(req)) != SYSCALL_OK) {
        return -1;
    }
    if (name != NULL) {
        copy_cstr_cap(name, 32U, req.name);
    }
    if (short_name != NULL) {
        copy_cstr_cap(short_name, 16U, req.short_name);
    }
    if (license != NULL) {
        copy_cstr_cap(license, 32U, req.license);
    }
    if (out_swatch != NULL) {
        *out_swatch = req.swatch;
    }
    return 0;
}

void ui_srv_wp_decode(uint32_t idx, uint16_t *dst_fb, int16_t dst_w, int16_t dst_h,
                      int16_t dx, int16_t dy, int16_t dw, int16_t dh,
                      int16_t cx0, int16_t cy0, int16_t cx1, int16_t cy1) {
    if (dst_fb == NULL || dst_w <= 0 || dst_h <= 0 || dw <= 0 || dh <= 0) {
        return;
    }
    struct ui_abi_wp_decode req = {
        .idx = idx,
        .dst_va = (uint32_t)(uintptr_t)dst_fb,
        .dst_w = (uint16_t)dst_w,
        .dst_h = (uint16_t)dst_h,
        .dx = dx,
        .dy = dy,
        .dw = dw,
        .dh = dh,
        .cx0 = cx0,
        .cy0 = cy0,
        .cx1 = cx1,
        .cy1 = cy1
    };
    (void)ui_ctl(UI_CTL_WP_DECODE, &req, sizeof(req));
}

/* ---------- Audio & Voice Recorder ---------- */

void ui_srv_audio_get(struct ui_audio_stats *out) {
    if (out == NULL) {
        return;
    }
    if (ui_ctl(UI_CTL_AUDIO_GET, out, sizeof(*out)) != SYSCALL_OK) {
        *out = (struct ui_audio_stats){ 0 };
    }
}

int ui_srv_audio_set_route(uint8_t route) {
    struct ui_abi_u32 req = { .val = route };
    return ui_ctl(UI_CTL_AUDIO_SET_ROUTE, &req, sizeof(req));
}

int ui_srv_audio_set_volume(uint8_t pct) {
    struct ui_abi_u32 req = { .val = pct };
    return ui_ctl(UI_CTL_AUDIO_SET_VOLUME, &req, sizeof(req));
}

int ui_srv_audio_set_mute(int mute) {
    struct ui_abi_u32 req = { .val = mute ? 1U : 0U };
    return ui_ctl(UI_CTL_AUDIO_SET_MUTE, &req, sizeof(req));
}

int ui_srv_audio_beep(void) {
    return ui_ctl(UI_CTL_AUDIO_BEEP, NULL, 0U);
}

int ui_srv_audio_mic_toggle(uint8_t mic) {
    struct ui_abi_u32 req = { .val = mic };
    return ui_ctl(UI_CTL_AUDIO_MIC_TOGGLE, &req, sizeof(req));
}

int ui_srv_audio_set_loopback(int enable) {
    struct ui_abi_u32 req = { .val = enable ? 1U : 0U };
    return ui_ctl(UI_CTL_AUDIO_SET_LOOPBACK, &req, sizeof(req));
}

const char *ui_srv_audio_err_str(int rc) {
    if (rc == -5) {
        return "DSP timeout";
    }
    if (rc == -6) {
        return "Audio OOM";
    }
    return "DSP not booted";
}

void ui_srv_rec_get_state(struct ui_rec_state *out) {
    if (out == NULL) {
        return;
    }
    if (ui_ctl(UI_CTL_REC_GET_STATE, out, sizeof(*out)) != SYSCALL_OK) {
        *out = (struct ui_rec_state){ 0 };
    }
}

int ui_srv_rec_get_clip(uint32_t idx, struct ui_rec_clip_info *out) {
    if (out == NULL) {
        return -1;
    }
    struct ui_abi_rec_clip req = { .idx = idx };
    int rc = ui_ctl(UI_CTL_REC_GET_CLIP, &req, sizeof(req));
    if (rc == 0) {
        *out = req.info;
    }
    return rc;
}

int ui_srv_rec_start(uint8_t mic) {
    struct ui_abi_u32 req = { .val = mic };
    int rc = ui_ctl(UI_CTL_REC_START, &req, sizeof(req));
    if (rc == 0) {
        ui_request_anim();
    }
    return rc;
}

void ui_srv_rec_stop(void) {
    (void)ui_ctl(UI_CTL_REC_STOP, NULL, 0U);
}

int ui_srv_rec_play(uint32_t idx) {
    struct ui_abi_u32 req = { .val = idx };
    int rc = ui_ctl(UI_CTL_REC_PLAY, &req, sizeof(req));
    if (rc == 0) {
        ui_request_anim();
    }
    return rc;
}

void ui_srv_rec_delete(uint32_t idx) {
    struct ui_abi_u32 req = { .val = idx };
    (void)ui_ctl(UI_CTL_REC_DELETE, &req, sizeof(req));
}

void ui_srv_rec_clear_all(void) {
    (void)ui_ctl(UI_CTL_REC_CLEAR_ALL, NULL, 0U);
}

void ui_srv_rec_pump(void) {
    int rc = ui_ctl(UI_CTL_REC_PUMP, NULL, 0U);
    if (rc > 0) {
        if ((rc & 1) != 0) {
            ui_request_anim();
        }
        if ((rc & 2) != 0) {
            ui_request_render();
        }
    }
}

/* ---------- FM Radio ---------- */

void ui_srv_fmr_get(struct ui_fmr_stats *out) {
    if (out == NULL) {
        return;
    }
    if (ui_ctl(UI_CTL_FMR_GET, out, sizeof(*out)) != SYSCALL_OK) {
        *out = (struct ui_fmr_stats){ 0 };
    }
}

int ui_srv_fmr_set_power(int on) {
    struct ui_abi_u32 req = { .val = on ? 1U : 0U };
    return ui_ctl(UI_CTL_FMR_SET_POWER, &req, sizeof(req));
}

int ui_srv_fmr_set_freq(uint32_t freq_10khz) {
    struct ui_abi_u32 req = { .val = freq_10khz };
    return ui_ctl(UI_CTL_FMR_SET_FREQ, &req, sizeof(req));
}

int ui_srv_fmr_seek(int dir) {
    struct ui_abi_i32 req = { .val = (int32_t)dir };
    return ui_ctl(UI_CTL_FMR_SEEK, &req, sizeof(req));
}

int ui_srv_fmr_set_mute(int mute) {
    struct ui_abi_u32 req = { .val = mute ? 1U : 0U };
    return ui_ctl(UI_CTL_FMR_SET_MUTE, &req, sizeof(req));
}

int ui_srv_fmr_set_speaker(int spk) {
    struct ui_abi_u32 req = { .val = spk ? 1U : 0U };
    return ui_ctl(UI_CTL_FMR_SET_SPEAKER, &req, sizeof(req));
}

int ui_srv_fmr_set_band(uint8_t band) {
    struct ui_abi_u32 req = { .val = band };
    return ui_ctl(UI_CTL_FMR_SET_BAND, &req, sizeof(req));
}

/* ---------- Wi-Fi & IPv4 ---------- */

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

void ui_srv_wifi_get(struct ui_wifi_stats *out) {
    if (out == NULL) {
        return;
    }
    if (ui_ctl(UI_CTL_WIFI_GET, out, sizeof(*out)) != SYSCALL_OK) {
        *out = (struct ui_wifi_stats){ 0 };
    }
}

uint32_t ui_srv_wifi_get_bss(struct ui_wifi_bss *out, uint32_t max_entries) {
    if (out == NULL || max_entries == 0U) {
        return 0U;
    }
    static struct ui_abi_wifi_bss req;
    req.max_entries = (max_entries < UI_WIFI_MAX_BSS) ? max_entries : UI_WIFI_MAX_BSS;
    req.count = 0U;
    if (ui_ctl(UI_CTL_WIFI_GET_BSS, &req, sizeof(req)) != SYSCALL_OK) {
        return 0U;
    }
    uint32_t n = (req.count < max_entries) ? req.count : max_entries;
    for (uint32_t i = 0U; i < n; i++) {
        out[i] = req.items[i];
    }
    return n;
}

uint32_t ui_srv_wifi_get_saved(struct ui_wifi_saved *out, uint32_t max_entries) {
    if (out == NULL || max_entries == 0U) {
        return 0U;
    }
    struct ui_abi_wifi_saved req;
    req.max_entries = (max_entries < UI_WIFI_MAX_SAVED_ABI) ? max_entries : UI_WIFI_MAX_SAVED_ABI;
    req.count = 0U;
    if (ui_ctl(UI_CTL_WIFI_GET_SAVED, &req, sizeof(req)) != SYSCALL_OK) {
        return 0U;
    }
    uint32_t n = (req.count < max_entries) ? req.count : max_entries;
    for (uint32_t i = 0U; i < n; i++) {
        out[i] = req.items[i];
    }
    return n;
}

int ui_srv_wifi_forget(const char *ssid) {
    struct ui_abi_wifi_cred req = { 0 };
    copy_cstr_cap(req.ssid, sizeof(req.ssid), ssid);
    return ui_ctl(UI_CTL_WIFI_FORGET, &req, sizeof(req));
}

int ui_srv_wifi_set_power(int on) {
    struct ui_abi_u32 req = { .val = on ? 1U : 0U };
    return ui_ctl(UI_CTL_WIFI_SET_POWER, &req, sizeof(req));
}

int ui_srv_wifi_scan(void) {
    return ui_ctl(UI_CTL_WIFI_SCAN, NULL, 0U);
}

int ui_srv_wifi_connect(const char *ssid, const char *passphrase) {
    struct ui_abi_wifi_cred req = { 0 };
    copy_cstr_cap(req.ssid, sizeof(req.ssid), ssid);
    if (passphrase != NULL) {
        copy_cstr_cap(req.passphrase, sizeof(req.passphrase), passphrase);
        req.has_pass = 1U;
    }
    return ui_ctl(UI_CTL_WIFI_CONNECT, &req, sizeof(req));
}

int ui_srv_wifi_disconnect(void) {
    return ui_ctl(UI_CTL_WIFI_DISCONNECT, NULL, 0U);
}

int ui_srv_wifi_dhcp_renew(void) {
    return ui_ctl(UI_CTL_WIFI_DHCP_RENEW, NULL, 0U);
}

int ui_srv_wifi_ping_gw(void) {
    return ui_ctl(UI_CTL_WIFI_PING_GW, NULL, 0U);
}

/* ---------- Isolated USR32 UI Thread Entrypoint ---------- */

void ui_usr_entry(void *arg) {
    (void)arg;
    ipc_port_t port = IPC_PORT_NONE;
    if (usys_ipc_alloc("ui", 2U, &port) != IPC_OK || port == IPC_PORT_NONE) {
        usys_exit(-1);
    }
    struct ui_abi_init init_req = {
        .port = port
    };
    if (ui_ctl(UI_CTL_INIT, &init_req, sizeof(init_req)) != SYSCALL_OK ||
        init_req.fb_va == 0U) {
        usys_exit(-2);
    }
    s_fb_va = (uint16_t *)(uintptr_t)init_req.fb_va;
    if (init_req.theme < (uint8_t)UI_THEME_COUNT) {
        ui_set_theme((enum ui_theme_id)init_req.theme);
    }
    if (ui_init() != 0) {
        usys_exit(-3);
    }

    struct ipc_msg msg;
    for (;;) {
        if (usys_ipc_recv(port, &msg, 0xFFFFFFFFU) != IPC_OK) {
            continue;
        }
        switch (msg.type) {
        case IPC_MSG_KEY_DOWN:
        case IPC_MSG_KEY_UP:
        case IPC_MSG_TOUCH_DOWN:
        case IPC_MSG_TOUCH_MOVE:
        case IPC_MSG_TOUCH_UP:
        case IPC_MSG_TOUCHKEY_DOWN:
        case IPC_MSG_TOUCHKEY_UP:
            ui_handle_input(&msg);
            break;
        case IPC_MSG_TIMER_ALARM:
            ui_handle_timer(&msg);
            break;
        case UI_MSG_PM_DIM: {
            uint8_t bl = 0U;
            ui_on_pm_dim(&bl);
            ui_srv_hw_set_backlight(bl);
            break;
        }
        case UI_MSG_PM_UNDIM: {
            uint8_t bl = 0U;
            ui_on_pm_undim(&bl);
            ui_srv_hw_set_backlight(bl);
            break;
        }
        case UI_MSG_PM_SLEEP:
            ui_on_pm_sleep();
            break;
        case UI_MSG_PM_WAKE: {
            uint8_t bl = 0U;
            ui_on_pm_wake(&bl);
            ui_srv_hw_set_backlight(bl);
            break;
        }
        case UI_MSG_SET_ENABLED:
            ui_set_enabled((int)msg.arg[0]);
            break;
        case UI_MSG_SET_THEME:
            ui_set_theme((enum ui_theme_id)msg.arg[0]);
            break;
        case UI_MSG_CRASH_TEST: {
            volatile uint32_t *bad = (volatile uint32_t *)0U;
            *bad = 0xDEADU;
            break;
        }
        default:
            break;
        }
    }
}
