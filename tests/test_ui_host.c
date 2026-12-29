/*
 * test_ui_host.c - Host UI compositor test suite & PPM screenshot generator.
 */
#include "ui.h"
#include "ui_priv.h"
#include "ui_shade.h"
#include "audio.h"
#include "dwc2.h"
#include "fmr.h"
#include "ipc.h"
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

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------- Minimal Host Stubs for Kernel & Drivers ---------- */

static uint16_t g_fb[LCD_WIDTH * LCD_HEIGHT];
static uint32_t g_now_ms = 1000U;
static uint8_t  g_bl_hw = 100U;
static uint32_t g_bl_calls;
static uint32_t g_present_calls;
static int      g_lcd_sleeping;
static int      g_lcd_on = 1;

struct sim_timer {
    int           used;
    ipc_port_t    port;
    uint32_t      period_ms;
    uint32_t      next_ms;
    int           periodic;
    uint32_t      cookie;
    uint32_t      id;
};

static struct sim_timer g_timers[16];
static ipc_handler_t    g_timer_cb;
static void            *g_timer_ctx;
static uint32_t         g_next_tid = 1U;

uint16_t *lcd_framebuffer(void) { return g_fb; }
void lcd_mark_dirty(uint16_t y0, uint16_t y1) { (void)y0; (void)y1; }
int lcd_present(void) { g_present_calls++; return 0; }
int pmu_battery_present(void) { return 1; }
int lcd_set_backlight(uint8_t pct) { g_bl_hw = pct; g_bl_calls++; return 0; }
int lcd_sleep(int enter) { g_lcd_sleeping = enter; return 0; }
int lcd_display_on(int on) { g_lcd_on = on; return 0; }
void lcd_get_dma_stats(uint32_t *irq_cnt, uint32_t *wfi_cnt, int *irq_enabled) {
    if (irq_cnt) *irq_cnt = 42U;
    if (wfi_cnt) *wfi_cnt = 42U;
    if (irq_enabled) *irq_enabled = 1;
}

static uint8_t  g_usb_cfg = 1U;
static uint16_t g_rtc_yr = 2026U;
static uint8_t  g_rtc_mo = 12U;
static uint8_t  g_rtc_dy = 16U;
static uint8_t  g_rtc_hh = 14U;
static uint8_t  g_rtc_mm = 35U;
static uint8_t  g_rtc_ss = 0U;

int usb_is_configured(void) { return (int)g_usb_cfg; }
int dwc2_irq_is_enabled(void) { return 1; }
uint32_t dwc2_irq_count(void) { return 88U; }
uint32_t kpd_irq_count(void) { return 4U; }
uint32_t icu_total_irqs(void) { return 512U; }
static enum cpu_dvfs_mode g_dvfs_mode = CPU_DVFS_SCHED;
static struct pm_bat_sample g_host_bat_hist[8];
static uint32_t             g_host_bat_cnt;
static int                  g_tsp_irq_en = 1;
static uint8_t              g_pmu_user_off = 0U;

uint8_t  time_cpu_load_pct(void) { return 14U; }
uint32_t time_cpu_khz(void) { return (g_dvfs_mode != CPU_DVFS_OFF) ? 208000U : 208000U; }
enum cpu_dvfs_mode time_get_dvfs_mode(void) { return g_dvfs_mode; }
void time_set_dvfs_mode(enum cpu_dvfs_mode mode) { g_dvfs_mode = mode; }

uint32_t pm_get_battery_history(struct pm_bat_sample *out, uint32_t max,
                                struct pm_bat_hist_meta *meta) {
    if (g_host_bat_cnt == 0U) {
        g_host_bat_hist[0] = (struct pm_bat_sample){ 0U,     100U, PM_BAT_F_VALID | PM_BAT_F_SCREEN_ON | PM_BAT_F_CPU_FAST };
        g_host_bat_hist[1] = (struct pm_bat_sample){ 3600U,   90U, PM_BAT_F_VALID | PM_BAT_F_CPU_FAST };
        g_host_bat_hist[2] = (struct pm_bat_sample){ 7200U,   65U, PM_BAT_F_VALID | PM_BAT_F_SCREEN_ON };
        g_host_bat_hist[3] = (struct pm_bat_sample){ 10800U,  18U, PM_BAT_F_VALID | PM_BAT_F_SCREEN_ON };
        g_host_bat_hist[4] = (struct pm_bat_sample){ 12600U,   8U, PM_BAT_F_VALID | PM_BAT_F_CHARGING | PM_BAT_F_SCREEN_ON };
        g_host_bat_hist[5] = (struct pm_bat_sample){ 14400U,  78U, PM_BAT_F_VALID | PM_BAT_F_CHARGING | PM_BAT_F_SCREEN_ON | PM_BAT_F_CPU_FAST };
        g_host_bat_cnt = 6U;
    }
    uint32_t n = (g_host_bat_cnt < max) ? g_host_bat_cnt : max;
    if (out != NULL) {
        for (uint32_t i = 0U; i < n; i++) {
            out[i] = g_host_bat_hist[i];
        }
    }
    if (meta != NULL) {
        meta->span_start_s = 0U;
        meta->span_end_s = 14400U;
        meta->session_s = 1800U;
        meta->count = (uint16_t)g_host_bat_cnt;
        meta->charging_now = g_pmu_user_off ? 0U : 1U;
    }
    return n;
}
uint32_t rtc_subsec(void) { return 0x4000U; }
void rtc_get_hms(uint32_t *hh, uint32_t *mm, uint32_t *ss) {
    if (hh) *hh = g_rtc_hh;
    if (mm) *mm = g_rtc_mm;
    if (ss) *ss = (uint32_t)((g_rtc_ss + (g_now_ms / 1000U)) % 60U);
}
uint8_t rtc_days_in_month(uint16_t year, uint8_t month) {
    static const uint8_t k_dim[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    if (month < 1U || month > 12U) return 30U;
    uint8_t d = k_dim[month - 1U];
    if (month == 2U && ((year % 4U) == 0U && ((year % 100U) != 0U || (year % 400U) == 0U))) d = 29U;
    return d;
}
void rtc_get_datetime(uint16_t *year, uint8_t *month, uint8_t *day, uint8_t *wday,
                      uint8_t *hh, uint8_t *mm, uint8_t *ss) {
    if (year)  *year = g_rtc_yr;
    if (month) *month = g_rtc_mo;
    if (day)   *day = g_rtc_dy;
    if (wday)  *wday = 3U;
    if (hh)    *hh = g_rtc_hh;
    if (mm)    *mm = g_rtc_mm;
    if (ss)    *ss = (uint8_t)((g_rtc_ss + (g_now_ms / 1000U)) % 60U);
}
int rtc_set_datetime(uint16_t year, uint8_t month, uint8_t day,
                     uint8_t hh, uint8_t mm, uint8_t ss) {
    g_rtc_yr = year; g_rtc_mo = month; g_rtc_dy = day;
    g_rtc_hh = hh; g_rtc_mm = mm; g_rtc_ss = ss;
    return 0;
}
uint32_t uptime_ms(void) { return g_now_ms; }

void *kmalloc_aligned(size_t size, size_t align) {
    (void)align;
    return malloc(size);
}
size_t mm_free_bytes(void) { return 60U * 1024U * 1024U; }
size_t mm_total_bytes(void) { return 62U * 1024U * 1024U; }
size_t mm_used_bytes(void) { return 2U * 1024U * 1024U; }
uint32_t mm_alloc_count(void) { return 12U; }
size_t mm_dma_free_bytes(void) { return 900U * 1024U; }
size_t mm_dma_total_bytes(void) { return 1024U * 1024U; }
size_t mm_dma_used_bytes(void) { return 124U * 1024U; }

void tsp_irq_enable(int on) { g_tsp_irq_en = on ? 1 : 0; }

void pmu_get_state(struct pmu_state *out) {
    memset(out, 0, sizeof(*out));
    out->present = 1U;
    out->dev_id = 0x88U;
    out->chip_id = 0x88U;
    out->battery_ok = 1U;
    out->charger_type = (uint8_t)PMU_CHG_USB;
    out->charging = g_pmu_user_off ? 0U : 1U;
    out->user_disabled = g_pmu_user_off;
    out->vbat_valid = 1U;
    out->vbat_mv = 3920U;
    out->battery_pct = 78U;
}

int pmu_set_user_charge(int enable) {
    g_pmu_user_off = enable ? 0U : 1U;
    return PMU_OK;
}

void tsp_get_state(struct tsp_state *out) {
    memset(out, 0, sizeof(*out));
    out->present = 1U;
    out->powered = 1U;
    out->x = 120U;
    out->y = 160U;
    out->samples = 77U;
}

uint32_t thread_list(struct thread_info *out, uint32_t max_entries) {
    if (out == NULL || max_entries < 2U) return 0U;
    memset(out, 0, sizeof(*out) * 2U);
    out[0].id = 1U; out[0].state = THREAD_RUNNING; out[0].prio = 1U;
    snprintf(out[0].name, sizeof(out[0].name), "main");
    out[0].switches = 123U;
    out[1].id = 2U; out[1].state = THREAD_READY; out[1].prio = 3U; out[1].is_user = 1U;
    snprintf(out[1].name, sizeof(out[1].name), "usr_app");
    out[1].switches = 17U;
    return 2U;
}

const char *thread_state_name(uint8_t state) {
    switch (state) {
    case THREAD_RUNNING: return "RUN";
    case THREAD_READY:   return "RDY";
    default:             return "BLK";
    }
}

void ipc_get_stats(struct ipc_stats *out) {
    memset(out, 0, sizeof(*out));
    out->sent = 321U;
    out->dispatched = 320U;
    out->wfi_sleeps = 190U;
}

static struct audio_state g_aud = {
    .dsp_booted = 1U,
    .fw_loaded = 1U,
    .route = AUDIO_ROUTE_SPK,
    .mic = AUDIO_MIC_MAIN,
    .volume = 75U,
    .mic_gain = 70U,
    .dsp_ver = 0x3728U,
    .dsp_irqs = 4U
};
static uint32_t g_aud_chimes;

void audio_get_state(struct audio_state *out) {
    if (out != NULL) *out = g_aud;
}
int audio_set_route(enum audio_route route) { g_aud.route = (uint8_t)route; return AUDIO_OK; }
int audio_set_volume(uint8_t pct) { g_aud.volume = (pct > 100U) ? 100U : pct; return AUDIO_OK; }
int audio_set_mute(int mute) { g_aud.muted = mute ? 1U : 0U; return AUDIO_OK; }
int audio_play_chime(enum audio_chime_id id) { (void)id; g_aud_chimes++; return AUDIO_OK; }
int audio_tone_start(uint16_t f, uint16_t f2, uint16_t ms, uint8_t amp) {
    (void)f; (void)f2; (void)ms; (void)amp; g_aud_chimes++; return AUDIO_OK;
}
int audio_pcm_rx_start(enum audio_mic m) {
    g_aud.mic = (uint8_t)m; g_aud.pcm_rx_active = 1U;
    g_aud.mic_rms_q15 = 6554U; g_aud.mic_peak_q15 = 16384U;
    return AUDIO_OK;
}
int audio_pcm_rx_stop(void) { g_aud.pcm_rx_active = 0U; g_aud.loopback = 0U; return AUDIO_OK; }
static uint32_t g_aud_rx_reads;
uint32_t audio_pcm_rx_read(int16_t *out, uint32_t max_samples) {
    if (out == NULL || !g_aud.pcm_rx_active || g_aud_rx_reads >= 6U) {
        return 0U;
    }
    uint32_t n = (max_samples < 160U) ? max_samples : 160U;
    for (uint32_t i = 0U; i < n; i++) {
        out[i] = (int16_t)((i & 1U) ? 4096 : -4096);
    }
    g_aud_rx_reads++;
    return n;
}
int audio_pcm_tx_start(void) { g_aud.pcm_tx_active = 1U; return AUDIO_OK; }
int audio_pcm_tx_stop(void) { g_aud.pcm_tx_active = 0U; g_aud.tx_buffered = 0U; return AUDIO_OK; }
uint32_t audio_pcm_tx_write(const int16_t *samples, uint32_t count) {
    (void)samples;
    g_aud.tx_buffered += count;
    return count;
}
int audio_set_loopback(int en) {
    g_aud.loopback = en ? 1U : 0U;
    if (en) g_aud.pcm_rx_active = 1U;
    return AUDIO_OK;
}

int ipc_port_alloc(const char *name, ipc_port_t *out_port) {
    (void)name;
    *out_port = 10U;
    return IPC_OK;
}
int ipc_port_bind(ipc_port_t port, ipc_handler_t handler, void *ctx) {
    (void)port;
    g_timer_cb = handler;
    g_timer_ctx = ctx;
    return IPC_OK;
}
int ipc_timer_add(ipc_port_t dst, uint32_t delay_ms, int periodic,
                  uint32_t cookie, uint32_t *out_id) {
    for (size_t i = 0U; i < 16U; i++) {
        if (!g_timers[i].used) {
            g_timers[i].used = 1;
            g_timers[i].port = dst;
            g_timers[i].period_ms = delay_ms;
            g_timers[i].next_ms = g_now_ms + delay_ms;
            g_timers[i].periodic = periodic;
            g_timers[i].cookie = cookie;
            g_timers[i].id = g_next_tid++;
            if (out_id) *out_id = g_timers[i].id;
            return IPC_OK;
        }
    }
    return IPC_ERR_FULL;
}
int ipc_timer_cancel(uint32_t timer_id) {
    for (size_t i = 0U; i < 16U; i++) {
        if (g_timers[i].used && g_timers[i].id == timer_id) {
            g_timers[i].used = 0;
            return IPC_OK;
        }
    }
    return IPC_OK;
}

static uint32_t g_log_seq = 1U;

uint32_t log_write_seq(void) { return g_log_seq; }

uint32_t log_copy_tail(char *dst, uint32_t cap) {
    static const char sample1[] =
        "[BOOT] CatFishOS ready (vec=ffff0000, mmu=1, dc=1)\n"
        "[LCD] GRA RGB565 DMA 240x320 (83 FPS, ICU 99)\n"
        "[RTC] ready (osc32k 32.768 kHz)\n"
        "[KPD] ICU 71 ready (4 buttons)\n"
        "[TSP] fw=9 EINT9/ICU 30 + bezel 0xA0\n"
        "[UI] Modular Gingerbread/Holo compositor active\n";
    static const char sample2[] =
        "[BOOT] CatFishOS ready (vec=ffff0000, mmu=1, dc=1)\n"
        "[LCD] GRA RGB565 DMA 240x320 (83 FPS, ICU 99)\n"
        "[RTC] ready (osc32k 32.768 kHz)\n"
        "[KPD] ICU 71 ready (4 buttons)\n"
        "[TSP] fw=9 EINT9/ICU 30 + bezel 0xA0\n"
        "[UI] Modular Gingerbread/Holo compositor active\n"
        "[USB] cable disconnected (SUSP)\n";
    const char *s = (g_log_seq > 1U) ? sample2 : sample1;
    uint32_t len = (uint32_t)strlen(s);
    if (len >= cap) len = cap - 1U;
    memcpy(dst, s, len);
    dst[len] = '\0';
    return len;
}

void klogf(const char *fmt, ...) { (void)fmt; }

/* ---------- Test Helpers ---------- */

static void step_time(uint32_t delta_ms) {
    uint32_t target = g_now_ms + delta_ms;
    while (g_now_ms < target) {
        g_now_ms += 4U;
        for (size_t i = 0U; i < 16U; i++) {
            if (g_timers[i].used && (int32_t)(g_now_ms - g_timers[i].next_ms) >= 0) {
                struct ipc_msg m;
                memset(&m, 0, sizeof(m));
                m.type = IPC_MSG_TIMER_ALARM;
                m.arg[0] = g_timers[i].id;
                m.arg[1] = g_timers[i].cookie;
                if (g_timers[i].periodic) {
                    g_timers[i].next_ms += g_timers[i].period_ms;
                } else {
                    g_timers[i].used = 0;
                }
                if (g_timer_cb != NULL) {
                    g_timer_cb(&m, g_timer_ctx);
                }
            }
        }
    }
}

static void send_touch(uint32_t type, int16_t x, int16_t y) {
    struct ipc_msg m;
    memset(&m, 0, sizeof(m));
    m.type = type;
    m.arg[0] = (uint32_t)(uint16_t)x;
    m.arg[1] = (uint32_t)(uint16_t)y;
    ui_handle_input(&m);
}

static void tap(int16_t x, int16_t y) {
    send_touch(IPC_MSG_TOUCH_DOWN, x, y);
    send_touch(IPC_MSG_TOUCH_UP, x, y);
}

static void send_key(uint32_t type, uint32_t key) {
    struct ipc_msg m;
    memset(&m, 0, sizeof(m));
    m.type = type;
    m.arg[0] = key;
    ui_handle_input(&m);
}

static void save_ppm(const char *path) {
    FILE *f = fopen(path, "wb");
    assert(f != NULL);
    fprintf(f, "P6\n%u %u\n255\n", LCD_WIDTH, LCD_HEIGHT);
    uint32_t non_black = 0U;
    for (uint32_t i = 0U; i < LCD_WIDTH * LCD_HEIGHT; i++) {
        uint16_t c = g_fb[i];
        if (c != 0U) non_black++;
        uint8_t r = (uint8_t)(((c >> 11) & 0x1FU) * 255U / 31U);
        uint8_t g = (uint8_t)(((c >> 5) & 0x3FU) * 255U / 63U);
        uint8_t b = (uint8_t)((c & 0x1FU) * 255U / 31U);
        fputc(r, f);
        fputc(g, f);
        fputc(b, f);
    }
    fclose(f);
    assert(non_black > 5000U);
}

static int active_anim_timer_exists(void) {
    for (size_t i = 0U; i < 16U; i++) {
        if (g_timers[i].used && g_timers[i].cookie == 0x55490002U) {
            return 1;
        }
    }
    return 0;
}

int main(void) {
    extern void ui_srv_host_bind_timer(ipc_port_t port);
    ui_srv_host_bind_timer(IPC_PORT_INPUT);
    assert(ui_init() == 0);
    assert(ui_is_active() == 1);
    save_ppm("build/ui_home_gb.ppm");

    ui_set_theme(UI_THEME_HOLO);
    save_ppm("build/ui_home_holo.ppm");

    extern int ui_home_is_on_p0(void);

    /* 0. Symmetric Home Page 0 <-> Page 1 50px swipe */
    assert(ui_home_is_on_p0() == 1);
    send_touch(IPC_MSG_TOUCH_DOWN, 180, 140);
    send_touch(IPC_MSG_TOUCH_MOVE, 130, 140);
    send_touch(IPC_MSG_TOUCH_UP, 130, 140); /* -50 px */
    step_time(260U);
    assert(ui_home_is_on_p0() == 0);
    send_touch(IPC_MSG_TOUCH_DOWN, 60, 140);
    send_touch(IPC_MSG_TOUCH_MOVE, 110, 140);
    send_touch(IPC_MSG_TOUCH_UP, 110, 140); /* +50 px back to Page 0 */
    step_time(260U);
    assert(ui_home_is_on_p0() == 1);

    /* 1. Back-stack + AOSP Hierarchical Settings:
     * Home -> Drawer -> Settings (main) -> Display -> Back -> Settings (main) -> Back -> Drawer */
    tap(120, 296); /* center dock All Apps */
    step_time(220U);
    save_ppm("build/ui_drawer.ppm");

    tap(44, 118); /* first app in drawer: Settings */
    step_time(220U);
    save_ppm("build/ui_settings.ppm");

    /* Open Display sub-screen (row 1 below Wi-Fi: y=58+22+44+22=146) */
    tap(100, 146);
    step_time(220U);
    save_ppm("build/ui_settings_display.ppm");

    /* Short-press HOME steps back 1 level (Display -> Settings main) with animation */
    send_key(IPC_MSG_KEY_DOWN, KPD_KEY_HOME);
    step_time(40U);
    send_key(IPC_MSG_KEY_UP, KPD_KEY_HOME);
    assert(active_anim_timer_exists() == 1);
    step_time(220U);
    send_key(IPC_MSG_KEY_DOWN, KPD_KEY_VOL_DN); /* scroll SET_MAIN */
    step_time(40U);
    send_key(IPC_MSG_KEY_DOWN, KPD_KEY_VOL_UP); /* scroll back up */
    step_time(40U);

    send_key(IPC_MSG_KEY_DOWN, KPD_KEY_HOME); /* Short HOME: Back -> Drawer */
    step_time(40U);
    send_key(IPC_MSG_KEY_UP, KPD_KEY_HOME);
    step_time(220U);
    /* Verify we returned to Drawer (tapping Calc in Drawer opens Calc, not Home) */
    tap(120, 202); /* row 1 col 1 = Calc */
    step_time(220U);

    /* 2. Calculator: 12 + 34 = 46 */
    tap(36, 240); /* 1 */
    tap(92, 240); /* 2 */
    tap(204, 288); /* + */
    tap(148, 240); /* 3 */
    tap(36, 192); /* 4 */
    tap(148, 288); /* = */
    save_ppm("build/ui_calc.ppm");

    send_key(IPC_MSG_KEY_DOWN, KPD_KEY_HOME); /* Back -> Drawer */
    step_time(40U);
    send_key(IPC_MSG_KEY_UP, KPD_KEY_HOME);
    step_time(220U);
    send_key(IPC_MSG_KEY_DOWN, KPD_KEY_HOME); /* Back -> Home */
    step_time(40U);
    send_key(IPC_MSG_KEY_UP, KPD_KEY_HOME);
    step_time(220U);
    assert(active_anim_timer_exists() == 0);

    /* 3. Two-stage responsive Notification + Quick Settings Shade */
    uint16_t saved_sb[LCD_WIDTH * UI_STATUSBAR_H];
    memcpy(saved_sb, g_fb, sizeof(saved_sb));
    uint32_t bl_before = g_bl_calls;
    send_touch(IPC_MSG_TOUCH_DOWN, 120, 10);
    send_touch(IPC_MSG_TOUCH_MOVE, 120, 50); /* effortless 40 px pull opens Stage 1 */
    assert(memcmp(saved_sb, g_fb, sizeof(saved_sb)) == 0);
    send_touch(IPC_MSG_TOUCH_UP, 120, 50);
    step_time(240U);
    assert(ui_shade_is_open() == 1);
    assert(memcmp(saved_sb, g_fb, sizeof(saved_sb)) == 0);
    save_ppm("build/ui_shade_notif.ppm");

    tap(217, 38); /* Header toggle switches Stage 1 Notifications -> Stage 2 Quick Settings */
    step_time(40U);
    assert(memcmp(saved_sb, g_fb, sizeof(saved_sb)) == 0);
    save_ppm("build/ui_shade.ppm");

    /* Drag brightness slider smoothly while AOSP 4.2 Quick Settings shade is open */
    send_touch(IPC_MSG_TOUCH_DOWN, 190, 284);
    step_time(60U);
    send_touch(IPC_MSG_TOUCH_MOVE, 60, 284);
    step_time(60U);
    send_touch(IPC_MSG_TOUCH_MOVE, 130, 284);
    send_touch(IPC_MSG_TOUCH_UP, 130, 284);
    assert(g_bl_calls > bl_before);
    assert(g_bl_hw >= 20U && g_bl_hw <= 100U);

    /* Drag QS shade through partial heights & close: status bar must stay intact */
    send_touch(IPC_MSG_TOUCH_DOWN, 120, 305);
    send_touch(IPC_MSG_TOUCH_MOVE, 120, 150);
    assert(memcmp(saved_sb, g_fb, sizeof(saved_sb)) == 0);
    send_touch(IPC_MSG_TOUCH_MOVE, 120, 90);
    assert(memcmp(saved_sb, g_fb, sizeof(saved_sb)) == 0);
    send_touch(IPC_MSG_TOUCH_UP, 120, 90);
    step_time(240U);
    assert(ui_shade_is_open() == 0);
    assert(memcmp(saved_sb, g_fb, sizeof(saved_sb)) == 0);

    /* 4. Volume panel & toast fade-out timer lifecycle + 0 FPS idle return */
    send_key(IPC_MSG_KEY_DOWN, KPD_KEY_VOL_DN);
    step_time(40U);
    save_ppm("build/ui_volume_panel.ppm");
    step_time(2400U); /* volume panel auto-dismisses after 2200ms */

    ui_show_toast("Toast check");
    step_time(160U); /* slide-in finishes, anim timer turns off during static hold */
    assert(active_anim_timer_exists() == 0);
    step_time(1800U); /* fade-out timer fires at 1600ms, animates fade, then clears & stops */
    assert(active_anim_timer_exists() == 0);

    /* 5. SysMon, Console, Clock, Touch Test */
    tap(24, 296); /* dock slot 0: SysMon */
    step_time(220U);
    save_ppm("build/ui_sysmon.ppm");

    send_key(IPC_MSG_TOUCHKEY_DOWN, TSP_KEY_RIGHT);
    step_time(220U);
    tap(72, 296); /* dock slot 1: Console */
    step_time(220U);
    uint32_t pres_before = g_present_calls;
    g_log_seq++;
    step_time(1050U);
    assert(g_present_calls > pres_before);
    save_ppm("build/ui_console.ppm");

    /* 6. HOME long-press -> Recent Apps (AOSP ICS stackFromBottom + RAM resume + swipe reset) */
    /* Enter Settings -> Display so we verify RAM state survives Recents */
    ui_push_screen(UI_SCR_SETTINGS);
    step_time(220U);
    tap(100, 146); /* Display (row 1 below Wi-Fi) */
    step_time(220U);

    /* Open Recents via long-press HOME while Display sub-page is active */
    send_key(IPC_MSG_KEY_DOWN, KPD_KEY_HOME);
    step_time(550U);
    send_key(IPC_MSG_KEY_UP, KPD_KEY_HOME);
    step_time(220U);
    uint32_t rec_cnt = ui_recent_count();
    assert(rec_cnt >= 3U);
    assert(ui_recent_get(0) == UI_SCR_SETTINGS);
    assert(ui_recent_thumb(0) != NULL);
    save_ppm("build/ui_recents.ppm");

    /* Resume most-recent app (bottom-most card in stackFromBottom at y=264) */
    ui_set_backlight_live(100U, 1);
    tap(150, 264);
    step_time(220U);
    /* Must still be on Display sub-page: tapping Brightness slider lowers backlight to 20% */
    tap(12, 184);
    assert(g_bl_hw == 20U);
    ui_set_backlight_live(100U, 1);

    /* Re-open Recents and swipe most-recent Settings card (y=264) left by 80px to dismiss */
    send_key(IPC_MSG_KEY_DOWN, KPD_KEY_HOME);
    step_time(550U);
    send_key(IPC_MSG_KEY_UP, KPD_KEY_HOME);
    step_time(220U);
    send_touch(IPC_MSG_TOUCH_DOWN, 160, 264);
    send_touch(IPC_MSG_TOUCH_MOVE, 70, 264);
    send_touch(IPC_MSG_TOUCH_UP, 70, 264);
    step_time(40U);
    assert(ui_recent_count() == rec_cnt - 1U);

    /* Dismissing from Recents called on_reset(): opening Settings now starts at SET_MAIN */
    ui_push_screen(UI_SCR_SETTINGS);
    step_time(220U);
    tap(12, 184); /* Not on Display slider -> backlight stays 100 */
    assert(g_bl_hw == 100U);

    /* 7. Clock + Stopwatch */
    ui_push_screen(UI_SCR_CLOCK);
    step_time(220U);
    tap(180, 72); /* STOPWATCH tab */
    step_time(220U);
    tap(64, 186); /* START */
    step_time(320U);
    tap(176, 186); /* LAP */
    tap(64, 186); /* STOP */
    step_time(40U);
    save_ppm("build/ui_clock.ppm");

    /* 8. Touch Test */
    ui_push_screen(UI_SCR_TOUCH);
    step_time(220U);
    send_touch(IPC_MSG_TOUCH_DOWN, 40, 120);
    send_touch(IPC_MSG_TOUCH_MOVE, 180, 220);
    send_touch(IPC_MSG_TOUCH_MOVE, 60, 260);
    send_touch(IPC_MSG_TOUCH_UP, 60, 260);
    save_ppm("build/ui_touch.ppm");

    /* 9. Power sleep -> wake -> Lockscreen slide-to-unlock */
    send_key(IPC_MSG_KEY_DOWN, KPD_KEY_POWER);
    assert(g_lcd_sleeping == 1 && g_lcd_on == 0 && g_tsp_irq_en == 0);
    send_key(IPC_MSG_KEY_DOWN, KPD_KEY_POWER);
    assert(g_lcd_sleeping == 0 && g_lcd_on == 1 && g_tsp_irq_en == 1);
    save_ppm("build/ui_lock.ppm");

    /* Early release springs back, full drag unlocks */
    send_touch(IPC_MSG_TOUCH_DOWN, 40, 265);
    send_touch(IPC_MSG_TOUCH_MOVE, 90, 265);
    send_touch(IPC_MSG_TOUCH_UP, 90, 265);
    step_time(200U);

    send_touch(IPC_MSG_TOUCH_DOWN, 40, 265);
    send_touch(IPC_MSG_TOUCH_MOVE, 190, 265);
    send_touch(IPC_MSG_TOUCH_UP, 190, 265);
    step_time(240U);
    assert(active_anim_timer_exists() == 0);

    /* Verify Settings -> Battery toggle and live PMU/CPU/IRQ stats propagation */
    struct ui_sys_stats pmu_st;
    ui_srv_get_stats(&pmu_st);
    assert(pmu_st.battery_valid == 1U && pmu_st.battery_mv == 3920U &&
           pmu_st.battery_pct == 78U && pmu_st.charging == 1U);
    assert(pmu_st.cpu_mhz == 208U && pmu_st.cpu_load_pct == 14U &&
           pmu_st.irq_total == 512U && pmu_st.lcd_dma_irqs == 42U &&
           pmu_st.ctx_switches == 140U);
    ui_settings_jump(2); /* SET_BATTERY */
    step_time(220U);
    save_ppm("build/ui_battery.ppm");
    tap(120, 235); /* Row 1: USB Charging toggle (y0=172 + 1*42 + 21) */
    step_time(40U);
    ui_srv_get_stats(&pmu_st);
    assert(pmu_st.chg_user_off == 1U && pmu_st.charging == 0U);
    tap(120, 235); /* Re-enable USB Charging */
    step_time(40U);
    ui_srv_get_stats(&pmu_st);
    assert(pmu_st.chg_user_off == 0U && pmu_st.charging == 1U);

    /* Verify Settings -> About -> Open Source Licenses, Build Info & End-Call full close */
    struct ui_build_info bi;
    ui_srv_get_build_info(&bi);
    assert(bi.build_type[0] != '\0' && bi.build_datetime[0] != '\0' &&
           bi.compiler[0] != '\0' && bi.opt_flags[0] != '\0');
    ui_settings_jump(7); /* SET_ABOUT */
    step_time(220U);
    save_ppm("build/ui_about_ids.ppm");
    /* Scroll down to bottom (row 15..19, max_scroll = 20*46 - 262 = 658) */
    for (int s = 0; s < 5; s++) {
        send_touch(IPC_MSG_TOUCH_DOWN, 120, 260);
        send_touch(IPC_MSG_TOUCH_MOVE, 120, 80);
        send_touch(IPC_MSG_TOUCH_MOVE, 120, 80);
        send_touch(IPC_MSG_TOUCH_UP, 120, 80);
        step_time(40U);
    }
    step_time(400U); /* Let overscroll glow settle before snapshotting */
    save_ppm("build/ui_about_build.ppm");
    /* Verify About -> Licenses preserves scroll position across open & Back */
    uint16_t about_mid_snap[LCD_WIDTH * LCD_HEIGHT];
    memcpy(about_mid_snap, g_fb, sizeof(about_mid_snap));
    /* Row 15 (Open Source Licenses) at scroll_y=658 -> y=58+690-658=90..136 */
    tap(120, 112);
    step_time(220U);
    save_ppm("build/ui_licenses.ppm");
    tap(120, 260); /* Row 4: Photos -> Photo Licenses */
    step_time(220U);
    save_ppm("build/ui_photo_licenses.ppm");

    send_key(IPC_MSG_KEY_DOWN, KPD_KEY_HOME); /* Short HOME: Back to SET_LICENSES */
    step_time(40U);
    send_key(IPC_MSG_KEY_UP, KPD_KEY_HOME);
    step_time(220U);
    send_key(IPC_MSG_KEY_DOWN, KPD_KEY_HOME); /* Short HOME: Back to SET_ABOUT */
    step_time(40U);
    send_key(IPC_MSG_KEY_UP, KPD_KEY_HOME);
    step_time(220U);

    /* Confirm SET_ABOUT stayed scrolled at the exact same position */
    assert(memcmp(about_mid_snap, g_fb, sizeof(about_mid_snap)) == 0);
    tap(120, 112); /* Re-enter SET_LICENSES from preserved scrolled position */
    step_time(220U);
    send_key(IPC_MSG_TOUCHKEY_DOWN, TSP_KEY_RIGHT); /* End Call -> full close to Home */
    step_time(240U);
    assert(active_anim_timer_exists() == 0);
    ui_push_screen(UI_SCR_SETTINGS); /* Closed via End Call -> starts back at SET_MAIN */
    step_time(220U);

    /* 10. Regression tests for UI fixes:
     * (a) ActionBar top edge (y=24) must NOT be stolen by shade */
    tap(18, 24);
    step_time(220U);
    assert(ui_shade_is_open() == 0);

    /* (b) Drawer full APPS tab (x=50, y=38) goes Back, and top-right Drawer header has no Settings sun */
    tap(120, 296); /* Home -> Drawer */
    step_time(220U);
    tap(220, 38); /* Dead zone (sun icon removed) stays in Drawer */
    step_time(40U);
    tap(44, 118); /* Tap Settings app icon directly in Drawer grid -> opens Settings */
    step_time(220U);
    tap(16, 38); /* Back (Settings -> Drawer) */
    step_time(220U);
    tap(50, 38); /* Full APPS tab Back (Drawer -> Home) */
    step_time(220U);

    /* (c) Home Page 1 shortcut hit-test (grid row 3 col 0: x=36, y=222) launches SysMon */
    send_touch(IPC_MSG_TOUCH_DOWN, 180, 140);
    send_touch(IPC_MSG_TOUCH_MOVE, 130, 140);
    send_touch(IPC_MSG_TOUCH_UP, 130, 140);
    step_time(260U);
    assert(ui_home_is_on_p0() == 0);
    tap(36, 222); /* SysMon shortcut on Page 1 */
    step_time(220U);
    send_key(IPC_MSG_TOUCHKEY_DOWN, TSP_KEY_RIGHT);
    step_time(220U);

    /* (d) Clock Stopwatch runs at <= 10 FPS (not 62.5 FPS) */
    ui_push_screen(UI_SCR_CLOCK);
    step_time(220U);
    tap(180, 72); /* STOPWATCH tab */
    step_time(220U);
    uint32_t sw_pres0 = g_present_calls;
    tap(64, 186); /* START */
    step_time(500U);
    uint32_t sw_pres_delta = g_present_calls - sw_pres0;
    assert(sw_pres_delta >= 4U && sw_pres_delta <= 8U);
    tap(64, 186); /* STOP */
    send_key(IPC_MSG_TOUCHKEY_DOWN, TSP_KEY_RIGHT);
    step_time(220U);

    /* (e) Calculator overflow safety & digit recovery after Err */
    ui_push_screen(UI_SCR_CALC);
    step_time(220U);
    for (int i = 0; i < 8; i++) {
        tap(148, 144); /* 9 */
    }
    tap(204, 192); /* * */
    for (int i = 0; i < 8; i++) {
        tap(148, 144); /* 9 */
    }
    tap(148, 288); /* = -> Err without UBSan overflow */
    tap(36, 144); /* 7 -> recovers from Err */
    send_key(IPC_MSG_TOUCHKEY_DOWN, TSP_KEY_RIGHT);
    step_time(220U);

    /* (f) ui_settings_jump while already in Settings closes open shade */
    ui_push_screen(UI_SCR_SETTINGS);
    step_time(220U);
    send_touch(IPC_MSG_TOUCH_DOWN, 120, 10);
    send_touch(IPC_MSG_TOUCH_MOVE, 120, 50);
    send_touch(IPC_MSG_TOUCH_UP, 120, 50);
    step_time(240U);
    assert(ui_shade_is_open() == 1);
    ui_settings_jump(1); /* SET_DISPLAY */
    assert(ui_shade_is_open() == 0);

    /* (g) Settings -> Display Screen Dim Timeout (row 3) & Sleep Timeout (row 4) + clamp */
    ui_srv_get_stats(&pmu_st);
    assert(pmu_st.auto_dim_ms == 20000U && pmu_st.auto_sleep_ms == 30000U);
    tap(120, 219); /* Row 3: Screen Dim Timeout (20s -> OFF -> ...; note 30s skipped when sleep=30s) */
    step_time(40U);
    ui_srv_get_stats(&pmu_st);
    assert(pmu_st.auto_dim_ms == 0U);
    tap(120, 219); /* OFF -> 10s */
    tap(120, 219); /* 10s -> 15s */
    tap(120, 219); /* 15s -> 20s */
    ui_srv_get_stats(&pmu_st);
    assert(pmu_st.auto_dim_ms == 20000U);
    tap(120, 265); /* Row 4: Screen Sleep Timeout 30s -> 60s -> OFF -> 15s */
    tap(120, 265);
    tap(120, 265);
    ui_srv_get_stats(&pmu_st);
    assert(pmu_st.auto_sleep_ms == 15000U && pmu_st.auto_dim_ms == 10000U);

    /* (h) ui_on_pm_dim / ui_on_pm_undim preserves configured slider level */
    uint8_t dim_bl = 0U, undim_bl = 0U;
    ui_on_pm_dim(&dim_bl);
    assert(dim_bl == 10U && ui_get_backlight() == 100U);
    ui_on_pm_undim(&undim_bl);
    assert(undim_bl == 100U && ui_get_backlight() == 100U);

    /* (i) Quick Settings 2x4 tiles: former top-right tile no longer opens Settings; tile 1 cycles BL */
    send_touch(IPC_MSG_TOUCH_DOWN, 120, 10);
    send_touch(IPC_MSG_TOUCH_MOVE, 120, 50);
    send_touch(IPC_MSG_TOUCH_UP, 120, 50);
    step_time(240U);
    tap(217, 38); /* Keep clock-row Quick Settings toggle working */
    step_time(40U);
    ui_set_backlight_live(40U, 1);
    tap(180, 85); /* Tile 1 (col 1, row 0) = Brightness cycle 40 -> 70 */
    assert(ui_get_backlight() == 70U);
    ui_set_backlight_live(100U, 1);

    /* (j) Shade translucent on Home (not opaque), opaque inside apps */
    assert(ui_shade_is_open() == 1);
    assert(ui_shade_is_opaque(1) == 0);
    assert(ui_shade_is_opaque(0) == 1);
    ui_shade_close(0);

    /* (k) Manifest-driven app registry & bundled widgets */
    assert(ui_app_count() == 8U);
    const struct ui_app_manifest *m_calc = ui_app_find_by_id("org.catfishos.calc");
    const struct ui_app_manifest *m_clk  = ui_app_find_by_id("org.catfishos.clock");
    assert(m_calc != NULL && m_calc->widget_count == 1U);
    assert(m_clk  != NULL && m_clk->widget_count == 2U);
    assert(ui_app_find_by_id("org.catfishos.missing") == NULL);

    /* (l) Home Launcher: remove Page 0 Search bar, add 3rd screen, add Quick Calc widget, resize it */
    ui_go_home();
    step_time(240U);
    ui_go_home(); /* Second Home press on Home resets to Page 0 */
    step_time(240U);
    assert(ui_home_is_on_p0() == 1);

    /* Long-press Search Bar (x=120, y=54) and drag onto top Remove bar (y=30) */
    send_touch(IPC_MSG_TOUCH_DOWN, 120, 54);
    step_time(480U);
    send_touch(IPC_MSG_TOUCH_MOVE, 120, 30);
    send_touch(IPC_MSG_TOUCH_UP, 120, 30);
    step_time(40U);

    /* Open Customize Home -> Screens -> + ADD -> close back -> Add Widget -> Quick Calc */
    tap(218, 258); /* '+' button above dock */
    step_time(40U);
    tap(120, 198); /* Row 2: Screens (+ / -) (y=98 + 2*40 + 20) */
    step_time(40U);
    tap(190, 52);  /* + ADD screen -> Page 3 */
    step_time(40U);
    send_key(IPC_MSG_TOUCHKEY_DOWN, TSP_KEY_RIGHT); /* Back to HMODE_MENU */
    step_time(40U);
    tap(120, 158); /* Row 1: Add Widget (y=98 + 1*40 + 20) */
    step_time(40U);
    tap(120, 275); /* Widget slot 4 (Search/ClockA/ClockD/SysStatus/PowerCtrl -> NEXT/QuickCalc) */
    step_time(40U);

    /* Select newly placed item on Page 3 by long-pressing (64, 54) and tapping DONE */
    send_touch(IPC_MSG_TOUCH_DOWN, 64, 54);
    step_time(480U);
    send_touch(IPC_MSG_TOUCH_UP, 64, 54); /* Enters HMODE_EDIT_ITEM */
    step_time(40U);
    tap(200, 30); /* DONE */
    step_time(40U);
    ui_go_home();
    step_time(260U);

    /* (m) Photo Wallpaper Picker live preview & commit */
    assert(ui_srv_wallpaper_count() >= 2U);
    ui_srv_open_wallpaper_picker();
    step_time(220U);
    tap(73, 285); /* Second photo thumbnail (i=1: 6 + 46 + 21 = 73, Dusk Field) */
    step_time(40U);
    save_ppm("build/ui_wallpaper.ppm");
    tap(194, 240); /* SET button */
    step_time(240U);
    assert(ui_srv_get_wallpaper() == 1U);
    ui_srv_set_wallpaper(0U);

    /* (n) Real Notification Center: ongoing + alert + swipe dismiss */
    struct ui_notification test_n;
    memset(&test_n, 0, sizeof(test_n));
    snprintf(test_n.id, sizeof(test_n.id), "test.alert");
    snprintf(test_n.title, sizeof(test_n.title), "Test Alert");
    snprintf(test_n.sub, sizeof(test_n.sub), "Swipe left to dismiss");
    test_n.icon = &g_ic_set_about;
    ui_srv_notify_post(&test_n);
    struct ui_notification nout[UI_NOTIF_MAX];
    uint32_t ncnt_before = ui_notify_list(nout, UI_NOTIF_MAX);
    assert(ncnt_before >= 3U); /* USB ongoing + Charging ongoing + test.alert */

    /* Open Shade -> swipe test.alert (index 2: y=20+42+2*50+20 = 182) left by 90px */
    send_touch(IPC_MSG_TOUCH_DOWN, 120, 10);
    send_touch(IPC_MSG_TOUCH_MOVE, 120, 50);
    send_touch(IPC_MSG_TOUCH_UP, 120, 50);
    step_time(240U);
    send_touch(IPC_MSG_TOUCH_DOWN, 160, 182);
    send_touch(IPC_MSG_TOUCH_MOVE, 60, 182);
    send_touch(IPC_MSG_TOUCH_UP, 60, 182);
    step_time(40U);
    assert(ui_notify_list(nout, UI_NOTIF_MAX) == ncnt_before - 1U);

    /* (o) Quick Settings Edit Mode: swap, remove, add, reset, done */
    tap(217, 38); /* Switch to Quick Settings */
    step_time(40U);
    tap(174, 38); /* Enter EDIT mode */
    step_time(40U);
    save_ppm("build/ui_qs_edit.ppm");
    tap(108, 66); /* Tap 'x' on slot 0 to remove QS_BATTERY */
    step_time(40U);
    tap(140, 38); /* RESET defaults */
    step_time(40U);
    tap(200, 38); /* DONE */
    step_time(40U);
    ui_shade_close(0);

    /* (p) Drawer Search icon & filter */
    ui_drawer_open_search();
    step_time(240U);
    tap(16, 232); /* 'Q' or 'C' on mini keyboard */
    send_key(IPC_MSG_TOUCHKEY_DOWN, TSP_KEY_RIGHT); /* Exit search mode */
    step_time(40U);
    send_key(IPC_MSG_TOUCHKEY_DOWN, TSP_KEY_RIGHT); /* Back to Home */
    step_time(240U);

    /* (q) Customizable Bottom Dock: long-press slot 0 -> set Clock -> clear -> restore SysMon */
    assert(ui_dock_manifest_at(0U) == ui_app_find_by_id("org.catfishos.sysmon"));
    send_touch(IPC_MSG_TOUCH_DOWN, 24, 296);
    step_time(480U);
    send_touch(IPC_MSG_TOUCH_UP, 24, 296); /* Enters HMODE_PICK_DOCK for slot 0 */
    step_time(40U);
    tap(64, 107); /* Row 1 = Clock (y = 70 + 1*25 + 12) */
    step_time(40U);
    assert(ui_dock_manifest_at(0U) == ui_app_find_by_id("org.catfishos.clock"));

    send_touch(IPC_MSG_TOUCH_DOWN, 24, 296);
    step_time(480U);
    send_touch(IPC_MSG_TOUCH_UP, 24, 296);
    step_time(40U);
    tap(64, 282); /* Row 8 = Empty (y = 70 + 8*25 + 12 = 282) */
    step_time(40U);
    assert(ui_dock_manifest_at(0U) == NULL);

    tap(24, 296); /* Tapping empty outer dock slot opens HMODE_PICK_DOCK */
    step_time(40U);
    tap(64, 132); /* Row 2 = SysMon (y = 70 + 2*25 + 12 = 132) */
    step_time(40U);
    assert(ui_dock_manifest_at(0U) == ui_app_find_by_id("org.catfishos.sysmon"));

    /* (r) Every notification can be swiped away (including USB/Charging) & CLEAR works */
    send_touch(IPC_MSG_TOUCH_DOWN, 120, 10);
    send_touch(IPC_MSG_TOUCH_MOVE, 120, 50);
    send_touch(IPC_MSG_TOUCH_UP, 120, 50);
    step_time(240U);
    uint32_t sys_ncnt = ui_notify_list(nout, UI_NOTIF_MAX);
    assert(sys_ncnt >= 2U);
    send_touch(IPC_MSG_TOUCH_DOWN, 160, 82); /* Swipe row 0 (USB connected) left by 80px */
    send_touch(IPC_MSG_TOUCH_MOVE, 70, 82);
    send_touch(IPC_MSG_TOUCH_UP, 70, 82);
    step_time(40U);
    assert(ui_notify_list(nout, UI_NOTIF_MAX) == sys_ncnt - 1U);
    tap(170, 38); /* CLEAR remaining */
    step_time(40U);
    assert(ui_notify_list(nout, UI_NOTIF_MAX) == 0U);
    ui_shade_close(0);
    g_usb_cfg = 0U;
    (void)ui_notify_list(nout, UI_NOTIF_MAX);
    g_usb_cfg = 1U;
    assert(ui_notify_list(nout, UI_NOTIF_MAX) >= 1U); /* Replug restores USB notif */

    /* (s) Settings -> Date & Time manual Time & Date editors + Lockscreen date */
    ui_settings_jump(6); /* SET_DATETIME */
    step_time(220U);
    uint16_t yr0 = 0U; uint8_t mo0 = 0U, dy0 = 0U, wd0 = 0U, hh0 = 0U, mm0 = 0U, ss0 = 0U;
    ui_srv_get_datetime(&yr0, &mo0, &dy0, &wd0, &hh0, &mm0, &ss0);
    tap(120, 81); /* Row 0: Set Time (y0=58 + 23) */
    step_time(40U);
    tap(68, 108); /* + HOUR */
    tap(172, 108); /* + MIN */
    tap(175, 278); /* SET */
    step_time(40U);
    uint16_t yr1 = 0U; uint8_t mo1 = 0U, dy1 = 0U, wd1 = 0U, hh1 = 0U, mm1 = 0U, ss1 = 0U;
    ui_srv_get_datetime(&yr1, &mo1, &dy1, &wd1, &hh1, &mm1, &ss1);
    assert(hh1 == (uint8_t)((hh0 + 1U) % 24U) && mm1 == (uint8_t)((mm0 + 1U) % 60U));

    tap(120, 127); /* Row 1: Set Date (y0=58 + 46 + 23) */
    step_time(40U);
    save_ppm("build/ui_date_edit.ppm");
    tap(47, 108);  /* + DAY (16 -> 17) */
    tap(191, 108); /* + YEAR (2026 -> 2027) */
    tap(175, 278); /* SET */
    step_time(40U);
    ui_srv_get_datetime(&yr1, &mo1, &dy1, &wd1, &hh1, &mm1, &ss1);
    assert(dy1 == (uint8_t)(dy0 + 1U) && yr1 == (uint16_t)(yr0 + 1U));

    ui_open_lockscreen();
    save_ppm("build/ui_lock.ppm");

    /* (t) Pull down translucent shade directly on Lockscreen and verify security gate */
    assert(ui_is_locked() == 1);
    uint16_t sb_snap[LCD_WIDTH * UI_STATUSBAR_H];
    memcpy(sb_snap, g_fb, sizeof(sb_snap));
    /* Partial pull (10 px < 14 px handle height) must NOT overwrite StatusBar */
    send_touch(IPC_MSG_TOUCH_DOWN, 120, 10);
    send_touch(IPC_MSG_TOUCH_MOVE, 120, 20);
    assert(memcmp(sb_snap, g_fb, sizeof(sb_snap)) == 0);
    send_touch(IPC_MSG_TOUCH_MOVE, 120, 50);
    send_touch(IPC_MSG_TOUCH_UP, 120, 50);
    step_time(240U);
    assert(ui_shade_is_open() == 1);
    assert(ui_shade_is_opaque(1) == 0);
    save_ppm("build/ui_shade_lock.ppm");

    /* Tapping a notification or Quick Settings launch tile must NOT bypass Lockscreen */
    tap(120, 80); /* notif card 0 */
    step_time(40U);
    assert(ui_is_locked() == 1);
    tap(120, 272); /* "Pull or tap for Quick Settings" */
    step_time(40U);
    tap(60, 84);   /* QS_BATTERY */
    tap(60, 132);  /* QS_USB */
    assert(ui_is_locked() == 1);
    ui_settings_jump(0);
    ui_push_screen(UI_SCR_CONSOLE);
    assert(ui_is_locked() == 1);

    /* Brightness slider midpoint (x=120 on [12..228]) sets 60% matching knob draw scale */
    tap(120, 276);
    assert(g_bl_hw == 60U);

    send_key(IPC_MSG_TOUCHKEY_DOWN, TSP_KEY_RIGHT);
    step_time(240U);
    assert(ui_shade_is_open() == 0);
    assert(ui_is_locked() == 1);

    /* (u) >4 notifications scroll & tap access on unlocked Home */
    send_touch(IPC_MSG_TOUCH_DOWN, 36, 256);
    send_touch(IPC_MSG_TOUCH_MOVE, 180, 256);
    send_touch(IPC_MSG_TOUCH_UP, 180, 256);
    step_time(40U);
    assert(ui_is_locked() == 0);
    for (uint32_t i = 0U; i < 6U; i++) {
        struct ui_notification nn;
        memset(&nn, 0, sizeof(nn));
        snprintf(nn.id, sizeof(nn.id), "n_%u", (unsigned)i);
        snprintf(nn.title, sizeof(nn.title), "Alert %u", (unsigned)i);
        snprintf(nn.sub, sizeof(nn.sub), "Body");
        nn.hh = 14U;
        nn.mm = 35U;
        ui_srv_notify_post(&nn);
    }
    send_touch(IPC_MSG_TOUCH_DOWN, 120, 10);
    send_touch(IPC_MSG_TOUCH_MOVE, 120, 50);
    send_touch(IPC_MSG_TOUCH_UP, 120, 50);
    step_time(240U);
    assert(ui_shade_is_open() == 1);
    /* Scroll notifications list upward and verify shade remains responsive */
    send_touch(IPC_MSG_TOUCH_DOWN, 120, 180);
    send_touch(IPC_MSG_TOUCH_MOVE, 120, 90);
    send_touch(IPC_MSG_TOUCH_UP, 120, 90);
    tap(120, 272); /* Tap "Pull or tap for Quick Settings" -> closes/switches */
    step_time(40U);
    ui_shade_close(0);

    /* (v) Settings -> Sound & Mic page (SET_SOUND = 9) */
    ui_settings_jump(9);
    step_time(220U);
    save_ppm("build/ui_sound.ppm");
    tap(120, 128); /* row 1: Mute toggle (58 + 48 + 22) */
    step_time(40U);
    assert(g_aud.muted == 1U);
    tap(120, 128); /* unmute */
    tap(120, 176); /* row 2: Output Path spk -> rcv */
    assert(g_aud.route == AUDIO_ROUTE_RCV);
    tap(120, 224); /* row 3: Test Sound chime */
    assert(g_aud_chimes >= 1U);
    tap(120, 272); /* row 4: Mic capture start */
    assert(g_aud.pcm_rx_active == 1U);
    struct ui_audio_stats aud_st;
    ui_srv_audio_get(&aud_st);
    assert(aud_st.mic_rms_pct == 20U && aud_st.mic_peak_pct == 50U);
    (void)audio_pcm_rx_stop();

    /* (w) Voice Recorder (RAM-backed) */
    g_aud_rx_reads = 0U;
    ui_push_screen(UI_SCR_RECORDER);
    step_time(220U);
    tap(43, 168); /* REC */
    step_time(240U);
    struct ui_rec_state rs;
    ui_srv_rec_get_state(&rs);
    assert(rs.recording == 1U && rs.cur_samples > 0U);
    tap(43, 168); /* STOP */
    step_time(40U);
    save_ppm("build/ui_recorder.ppm");
    ui_srv_rec_get_state(&rs);
    assert(rs.recording == 0U && rs.clip_count == 1U && rs.total_bytes > 0U);
    tap(120, 168); /* PLAY */
    step_time(40U);
    ui_srv_rec_get_state(&rs);
    assert(rs.playing == 1U);
    tap(120, 168); /* STOP play */
    tap(197, 168); /* DEL */
    ui_srv_rec_get_state(&rs);
    assert(rs.clip_count == 0U && rs.total_bytes == 0U);

    /* (x) FM Radio (full driver math + UI controls) */
    {
        uint32_t div = 0U, n23 = 0U;
        fmr_calc_lo_div(98500000U + 525000U, &div, &n23);
        assert(div == 8U && n23 == 7987326U); /* exact 99.025/26*16*2^17 */
        assert(fmr_vol_pct_to_reg(0U) == 0U);
        assert(fmr_vol_pct_to_reg(100U) == 32767U);
        assert(fmr_vol_pct_to_reg(50U) == 1843U);
        assert(fmr_f9f0_lookup(10240U) == 163U);
        assert(fmr_f9f0_lookup(10620U) == 131U);
        assert(fmr_f9f0_lookup(10780U) == 145U);
        assert(fmr_noise_metric(15U, 15U, 1U) == 0);
        assert(fmr_noise_metric(10U, 12U, 0U) == 28);
        uint8_t c1 = 0U, c2 = 0U;
        fmr_vco_split_caps(0U, &c1, &c2);
        assert(c1 == 0U && c2 == 0U);
        fmr_vco_split_caps(31U, &c1, &c2);
        assert(c1 == 0U && c2 == 31U);
        fmr_vco_split_caps(32U, &c1, &c2);
        assert(c1 == 1U && c2 == 0U);
        fmr_vco_split_caps(367U, &c1, &c2);
        assert(c1 == 11U && c2 == 15U);
        fmr_vco_split_caps(511U, &c1, &c2);
        assert(c1 == 15U && c2 == 31U);
        for (uint32_t v = 0U; v < 512U; v++) {
            fmr_vco_split_caps(v, &c1, &c2);
            assert(c1 <= 15U && c2 <= 31U && (((uint32_t)c1 << 5) | c2) == v);
        }
        assert(fmr_combine_rssi_img(80, 120) == 80);
        assert(fmr_combine_rssi_img(80, 100) == 80);
        assert(fmr_combine_rssi_img(80, 200) == 86);
        assert(fmr_combine_rssi_img(60, 200) == 81);
        assert(fmr_combine_rssi_img(50, 200) == 80);
    }
    (void)fmr_init();
    ui_push_screen(UI_SCR_FMRADIO);
    step_time(220U);
    save_ppm("build/ui_fmradio.ppm");
    struct ui_fmr_stats fst0, fst1;
    ui_srv_fmr_get(&fst0);
    tap(197, 188); /* +0.1 > */
    step_time(40U);
    ui_srv_fmr_get(&fst1);
    assert(fst1.freq_10khz == fst0.freq_10khz + 10U);
    tap(43, 226);  /* EU -> JP */
    ui_srv_fmr_get(&fst1);
    assert(fst1.band == 1U);
    tap(120, 226); /* MUTE */
    ui_srv_fmr_get(&fst1);
    assert(fst1.muted == 1U);
    tap(197, 255); /* SAVE preset */
    tap(43, 226);  /* JP -> EU */
    tap(34, 290);  /* preset 0 */
    ui_srv_fmr_get(&fst1);
    assert(fst1.band == 0U);

    /* (y) Settings -> Wi-Fi (first item in SET_MAIN), connected-on-top, Advanced & Saved */
    ui_settings_jump(0);
    step_time(240U);
    tap(120, 102); /* Row 0 in SET_MAIN is now Wi-Fi */
    step_time(240U);
    tap(120, 81);  /* Row 0: Wi-Fi toggle ON (auto-scans) */
    step_time(80U);
    struct ui_wifi_stats wst;
    ui_srv_wifi_get(&wst);
    assert(wst.link_state == 4U && wst.bss_count == 2U);
    /* Connect to OpenLab (weaker RSSI -72 dBm, initially row 2) -> moves to row 1 (top!) */
    tap(120, 173); /* Row 2: OpenLab */
    step_time(80U);
    ui_srv_wifi_get(&wst);
    assert(wst.link_state == 7U && strcmp(wst.ssid, "OpenLab") == 0);
    /* Now TP-Link_Guest_1A60 (WPA2/3) moved to row 2 -> opens password keyboard */
    tap(120, 173);
    step_time(40U);
    for (int k = 0; k < 8; k++) {
        tap(12, 166); /* key 'q' x8 */
    }
    tap(208, 293); /* JOIN */
    step_time(80U);
    ui_srv_wifi_get(&wst);
    assert(wst.link_state == 7U && strcmp(wst.ssid, "TP-Link_Guest_1A60") == 0 &&
           wst.ip == 0xC0A80064U);
    save_ppm("build/ui_settings_wifi.ppm");

    /* Open Advanced (row 3: 58 + 3*46 + 23 = 219) */
    tap(120, 219);
    step_time(240U);
    tap(120, 219); /* Row 3: Ping Gateway */
    step_time(40U);
    ui_srv_wifi_get(&wst);
    assert(wst.ping_ok == 1U && wst.ping_rtt_ms == 12U);
    save_ppm("build/ui_settings_wifi_adv.ppm");

    /* Open Saved Networks (row 0 of Advanced: y=81) and forget first saved entry */
    struct ui_wifi_saved sv[4];
    uint32_t sv0 = ui_srv_wifi_get_saved(sv, 4U);
    assert(sv0 == 2U);
    tap(120, 81);
    step_time(240U);
    save_ppm("build/ui_settings_wifi_saved.ppm");
    tap(120, 81); /* Forget first saved network */
    step_time(40U);
    assert(ui_srv_wifi_get_saved(sv, 4U) == sv0 - 1U);

    printf("[PASS] test_ui_host (presents=%u, sw_500ms_presents=%u, bl_hw_updates=%u, recents=%u)\n",
           (unsigned)g_present_calls, (unsigned)sw_pres_delta,
           (unsigned)g_bl_calls, (unsigned)ui_recent_count());
    return 0;
}
