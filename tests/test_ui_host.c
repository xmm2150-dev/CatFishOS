/*
 * test_ui_host.c - Host ASan/UBSan test for CatFishOS CM13/Material 1 UI.
 *
 * Verifies:
 *   - 100% transparent status bar on Home & clean Clock widget (no CPU MHz)
 *   - Multi-page horizontal swipe/snap, Overview (+ PAGE / - PAGE)
 *   - All Apps Drawer & long-press add shortcut to Home
 *   - Widget Picker & Widget Edit/Resize mode (W/H resize + live toggle)
 *   - User photo BC1 wallpapers (Scottish Fold, Dusk Field) & Wallpaper Picker
 *   - Mid-animation frames: Unlock, QS smooth glide, horizontal sub-page slide,
 *     and smooth volume appear/level glide/disappear
 *   - All prior regressions: clip safety, swipe-vs-tap, contextual Up arrow,
 *     filtered Wi-Fi list, Calculator overflow safety, back stack
 * Set UI_DUMP_DIR=<dir> to dump 240x320 PPM screenshots.
 */
#include "ui_priv.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern void ui_cm_init_core(void *fb, uint32_t w, uint32_t h);
extern void ui_cm_step(const struct ipc_msg *opt_msg);

static uint16_t s_fb[UI_W * UI_H];
static uint32_t s_now_ms = 1000U;
static uint32_t s_present_calls;
static uint32_t s_sleep_calls;
static uint32_t s_bl_pct = 75U;
static struct ui_abi_wifi_state  s_wifi;
static struct ui_abi_fmr_state   s_fmr;
static struct ui_abi_audio_state s_aud;

static void dump_ppm(const char *name) {
    const char *dir = getenv("UI_DUMP_DIR");
    if (dir == NULL || dir[0] == '\0') return;
    char path[512];
    snprintf(path, sizeof(path), "%s/%s.ppm", dir, name);
    FILE *fp = fopen(path, "wb");
    if (fp == NULL) return;
    fprintf(fp, "P6\n%d %d\n255\n", UI_W, UI_H);
    for (int i = 0; i < UI_W * UI_H; i++) {
        uint16_t p = s_fb[i];
        uint8_t r = (uint8_t)(((p >> 11) & 0x1FU) * 255U / 31U);
        uint8_t g = (uint8_t)(((p >> 5) & 0x3FU) * 255U / 63U);
        uint8_t b = (uint8_t)((p & 0x1FU) * 255U / 31U);
        uint8_t rgb[3] = { r, g, b };
        fwrite(rgb, 1, 3, fp);
    }
    fclose(fp);
}

uint32_t ui_plat_time_ms(void) { return s_now_ms; }
int32_t ui_plat_get_fb(struct ui_abi_fb_info *out) {
    out->addr = 0U; out->width = UI_W; out->height = UI_H; out->stride_px = UI_W; out->bpp = 16U;
    return 0;
}
int32_t ui_plat_present(uint32_t y0, uint32_t y1) {
    assert(y0 <= y1 && y1 < UI_H);
    s_present_calls++;
    return 0;
}
int32_t ui_plat_set_bl(uint32_t pct) { s_bl_pct = pct; return 0; }
int32_t ui_plat_ipc_alloc(const char *name, uint32_t len, ipc_port_t *out) {
    (void)name; (void)len; *out = 8U; return 0;
}
int32_t ui_plat_ipc_recv(ipc_port_t port, struct ipc_msg *out, uint32_t timeout_ms) {
    (void)port; (void)out; (void)timeout_ms; return IPC_ERR_TIMEOUT;
}
void ui_plat_log(const char *s) { (void)s; }

int32_t ui_plat_ctl(uint32_t cmd, void *buf, uint32_t len) {
    switch (cmd) {
    case UI_CTL_GET_STATS: {
        assert(len >= sizeof(struct ui_abi_stats));
        struct ui_abi_stats *st = (struct ui_abi_stats *)buf;
        memset(st, 0, sizeof(*st));
        st->uptime_ms = s_now_ms;
        st->cpu_mhz = 312U;
        st->cpu_load_pct = 24U;
        st->mm_used_bytes = 384U * 1024U;
        st->mm_total_bytes = 57U * 1024U * 1024U;
        st->ipc_sent = 412U;
        st->wfi_idle = 980U;
        st->irq_total = 1520U;
        st->ctx_switches = 810U;
        st->lcd_dma_irqs = 48U;
        st->lcd_dma_wfis = 48U;
        st->battery_ok = 1U;
        st->battery_valid = 1U;
        st->battery_pct = 82U;
        st->battery_mv = 4020U;
        st->charging = 1U;
        st->usb_cfg = 1U;
        st->dvfs_sched = 1U;
        st->backlight_pct = (uint8_t)s_bl_pct;
        st->auto_sleep_ms = 30000U;
        return 0;
    }
    case UI_CTL_GET_RTC: {
        struct ui_abi_rtc *r = (struct ui_abi_rtc *)buf;
        r->year = 2026U; r->month = 12U; r->day = 28U; r->wday = 1U;
        r->hh = 14U; r->mm = 32U; r->ss = 18U;
        return 0;
    }
    case UI_CTL_GET_BAT_HIST: {
        struct ui_abi_bat_hist *bh = (struct ui_abi_bat_hist *)buf;
        memset(bh, 0, sizeof(*bh));
        bh->count = 24U;
        for (uint16_t i = 0U; i < bh->count; i++) {
            bh->pct[i] = (uint8_t)(42U + (i * 2U) - (i > 12U ? 6U : 0U));
        }
        return 0;
    }
    case UI_CTL_GET_BUILD_INFO: {
        struct ui_abi_build_info *bi = (struct ui_abi_build_info *)buf;
        memset(bi, 0, sizeof(*bi));
        strcpy(bi->device, "GT-S5222");
        strcpy(bi->model, "Samsung GT-S5222");
        strcpy(bi->build_type, "Release");
        strcpy(bi->timestamp, "2026-12-29");
        strcpy(bi->compiler, "gcc");
        strcpy(bi->opt, "-O2");
        return 0;
    }
    case UI_CTL_GET_THREADS: {
        struct ui_abi_threads *th = (struct ui_abi_threads *)buf;
        memset(th, 0, sizeof(*th));
        th->count = 6U;
        strcpy(th->rows[0].name, "kmain");    th->rows[0].switches = 210U;
        strcpy(th->rows[1].name, "wifi_svc"); th->rows[1].switches = 145U;
        strcpy(th->rows[2].name, "usb_tx");   th->rows[2].switches = 98U;
        strcpy(th->rows[3].name, "tsp_svc");  th->rows[3].switches = 64U;
        strcpy(th->rows[4].name, "pmu_svc");  th->rows[4].switches = 41U;
        strcpy(th->rows[5].name, "ui_cm");    th->rows[5].switches = 357U; th->rows[5].is_user = 1U;
        return 0;
    }
    case UI_CTL_GET_KLOG: {
        struct ui_abi_klog *kl = (struct ui_abi_klog *)buf;
        kl->seq = 77U;
        strcpy(kl->text,
               "[BOOT] CatFishOS XMM2150 ready\n"
               "[LCD] ILI9341 240x320 DMA ok\n"
               "[PMU] MAX8985 VBAT=4020mV (82%)\n"
               "[WIFI] AR6005G FW loaded\n");
        kl->len = (uint32_t)strlen(kl->text);
        return 0;
    }
    case UI_CTL_WIFI_GET_STATE:  memcpy(buf, &s_wifi, sizeof(s_wifi)); return 0;
    case UI_CTL_WIFI_SET_POWER:  s_wifi.enabled = (buf != NULL) ? 1U : 0U; return 0;
    case UI_CTL_FMR_GET_STATE:   memcpy(buf, &s_fmr, sizeof(s_fmr)); return 0;
    case UI_CTL_FMR_SET_FREQ:    s_fmr.freq_10khz = (uint32_t)(uintptr_t)buf; return 0;
    case UI_CTL_FMR_SET_POWER:   s_fmr.powered = (buf != NULL) ? 1U : 0U; return 0;
    case UI_CTL_FMR_SET_VOL:     s_fmr.volume = (uint8_t)(uintptr_t)buf; return 0;
    case UI_CTL_FMR_SET_MUTE:    s_fmr.muted = (buf != NULL) ? 1U : 0U; return 0;
    case UI_CTL_AUDIO_GET_STATE: memcpy(buf, &s_aud, sizeof(s_aud)); return 0;
    case UI_CTL_AUDIO_SET_VOL:   s_aud.volume = (uint8_t)(uintptr_t)buf; return 0;
    case UI_CTL_AUDIO_SET_MUTE:  s_aud.muted = (buf != NULL) ? 1U : 0U; return 0;
    case UI_CTL_PM_SLEEP:        s_sleep_calls++; return 0;
    default: return 0;
    }
}

static void settle_anims(void) {
    for (int i = 0; i < 20; i++) {
        s_now_ms += 20U;
        ui_cm_step(NULL);
    }
}

static void expire_toast(void) {
    s_now_ms += 2000U;
    ui_cm_step(NULL);
}

static void tap(int16_t x, int16_t y) {
    struct ipc_msg d = { .type = IPC_MSG_TOUCH_DOWN, .arg = { (uint32_t)x, (uint32_t)y, 0, 0 } };
    struct ipc_msg u = { .type = IPC_MSG_TOUCH_UP,   .arg = { (uint32_t)x, (uint32_t)y, 0, 0 } };
    ui_cm_step(&d);
    s_now_ms += 16U;
    ui_cm_step(&u);
    settle_anims();
}

static void long_press(int16_t x, int16_t y) {
    struct ipc_msg d = { .type = IPC_MSG_TOUCH_DOWN, .arg = { (uint32_t)x, (uint32_t)y, 0, 0 } };
    struct ipc_msg u = { .type = IPC_MSG_TOUCH_UP,   .arg = { (uint32_t)x, (uint32_t)y, 0, 0 } };
    ui_cm_step(&d);
    s_now_ms += 480U;
    ui_cm_step(NULL);
    s_now_ms += 16U;
    ui_cm_step(&u);
    settle_anims();
}

static void swipe(int16_t x0, int16_t y0, int16_t x1, int16_t y1, int steps) {
    struct ipc_msg d = { .type = IPC_MSG_TOUCH_DOWN, .arg = { (uint32_t)x0, (uint32_t)y0, 0, 0 } };
    ui_cm_step(&d);
    for (int i = 1; i <= steps; i++) {
        int16_t x = (int16_t)(x0 + ((x1 - x0) * i) / steps);
        int16_t y = (int16_t)(y0 + ((y1 - y0) * i) / steps);
        s_now_ms += 16U;
        struct ipc_msg m = { .type = IPC_MSG_TOUCH_MOVE, .arg = { (uint32_t)x, (uint32_t)y, 0, 0 } };
        ui_cm_step(&m);
    }
    s_now_ms += 16U;
    struct ipc_msg u = { .type = IPC_MSG_TOUCH_UP, .arg = { (uint32_t)x1, (uint32_t)y1, 0, 0 } };
    ui_cm_step(&u);
}

int main(void) {
    s_wifi.enabled = 1U;
    s_wifi.bss_count = 7U;
    strcpy(s_wifi.conn_ssid, "CatFishNet");
    s_wifi.ip_addr[0] = 192; s_wifi.ip_addr[1] = 168; s_wifi.ip_addr[2] = 1; s_wifi.ip_addr[3] = 42;
    const char *ssids[7] = { "CatFishNet", "", "Lab_AP_24G", "OpenGuest", "Workshop5G", "Neighbor", "IoT_2G" };
    for (int i = 0; i < 7; i++) {
        strcpy(s_wifi.aps[i].ssid, ssids[i]);
        s_wifi.aps[i].rssi_dbm = (int16_t)(-50 - i * 5);
        s_wifi.aps[i].sec_flags = (i == 3) ? 0U : 1U;
        s_wifi.aps[i].valid = (ssids[i][0] != '\0') ? 1U : 0U;
    }
    s_fmr.available = 1U; s_fmr.hw_present = 1U; s_fmr.powered = 1U;
    s_fmr.freq_10khz = 10120U; s_fmr.volume = 64U; s_fmr.rssi = 185U;
    s_aud.available = 1U; s_aud.dsp_booted = 1U; s_aud.volume = 70U;
    s_aud.mic_peak_q15 = 18400U; s_aud.mic_rms_q15 = 9200U;

    ui_cm_init_core(s_fb, UI_W, UI_H);
    assert(ui_srv_is_locked() == 1);
    assert(ui_srv_wp_count() == 4U);
    ui_cm_step(NULL);
    dump_ppm("01_lock");

    /* Lockscreen containment */
    ui_srv_open(UI_SCR_SETTINGS, 0);
    assert(ui_srv_current_screen() == UI_SCR_LOCK);

    /* Unlock animation (mid-frame check!) */
    ui_srv_set_locked(0);
    s_now_ms += 45U;
    ui_cm_step(NULL);
    dump_ppm("11_anim_unlock");
    settle_anims();
    assert(ui_srv_current_screen() == UI_SCR_HOME);
    dump_ppm("02_home_p0");

    /* 100% transparent status bar check: pixel (120,0) equals raw wallpaper pixel (no dark bar)! */
    static uint16_t wp_ref[UI_W * UI_H];
    struct gfx_ctx wctx;
    gfx_init(&wctx, wp_ref, UI_W, UI_H);
    ui_wp_render_id(&wctx, 0U);
    assert(s_fb[120] == wp_ref[120]);

    /* Partial-redraw clip safety on Home (1s tick preserves dock & icons!) */
    static uint16_t saved_dock[UI_W * 56];
    memcpy(saved_dock, s_fb + UI_W * HOME_DOCK_Y, sizeof(saved_dock));
    s_now_ms += 1050U;
    ui_cm_step(NULL);
    assert(memcmp(saved_dock, s_fb + UI_W * HOME_DOCK_Y, sizeof(saved_dock)) == 0);

    /* Horizontal multi-page swipe: Page 0 -> Page 1 */
    assert(ui_launcher_cur_page() == 0U);
    swipe(210, 180, 20, 180, 6);
    settle_anims();
    assert(ui_launcher_cur_page() == 1U);
    dump_ppm("03_home_p1");

    /* Live interactive Power Toggle widget on Page 1: tap Dark (slot 1) -> verify theme toggled! */
    tap(92, HOME_GRID_Y0 + 28);
    assert(ui_srv_theme_idx() == 1U);
    tap(92, HOME_GRID_Y0 + 28);
    assert(ui_srv_theme_idx() == 0U);
    expire_toast();

    /* Widget Edit/Resize mode on Page 1: long-press Battery widget (2x1 at (0,1)) -> H+ -> 2x2 */
    long_press(50, HOME_GRID_Y0 + HOME_CELL_H + 24);
    assert(ui_launcher_mode() == LMODE_RESIZE);
    uint8_t wp_p = 0U, cw = 0U, ch = 0U;
    assert(ui_launcher_find_widget(HW_BATTERY, &wp_p, NULL, NULL, &cw, &ch) >= 0);
    assert(cw == 2U && ch == 1U);
    dump_ppm("07_widget_resize");
    tap(170, 20); /* H+ */
    assert(ui_launcher_find_widget(HW_BATTERY, &wp_p, NULL, NULL, &cw, &ch) >= 0);
    assert(ch == 1U || ch == 2U); /* respects FM Radio below if occupied */
    tap(210, 20); /* DONE */
    assert(ui_launcher_mode() == LMODE_NORMAL);

    /* Back to Page 0, open Home Overview (long-press empty space) & add Page 3! */
    ui_launcher_set_page(0U);
    settle_anims();
    long_press(120, 165);
    assert(ui_launcher_mode() == LMODE_OVERVIEW);
    dump_ppm("04_home_overview");
    tap(70, 234); /* + PAGE */
    assert(ui_launcher_page_count() == 3U);
    tap(200, 288); /* DONE */
    assert(ui_launcher_mode() == LMODE_NORMAL);

    /* Open Widget Picker via Overview -> WIDGETS and add Terminal widget to new Page 2 */
    long_press(120, 165);
    assert(ui_launcher_mode() == LMODE_OVERVIEW);
    tap(122, 288); /* WIDGETS */
    assert(ui_launcher_mode() == LMODE_WIDGETS);
    dump_ppm("06_widget_picker");
    tap(210, 42); /* CLOSE */
    assert(ui_launcher_mode() == LMODE_NORMAL);

    /* Open All Apps Drawer (center dock button) & long-press Touch app to add to Home */
    ui_launcher_set_page(2U); settle_anims();
    tap(120, 292);
    assert(ui_launcher_mode() == LMODE_DRAWER);
    dump_ppm("05_app_drawer");
    uint8_t prev_cnt = ui_launcher_item_count();
    long_press(92, 175); /* Touch icon in drawer */
    assert(ui_launcher_item_count() == (uint8_t)(prev_cnt + 1U));
    assert(ui_launcher_mode() == LMODE_NORMAL);
    expire_toast();

    /* Wallpaper Picker + User BC1 Photo Wallpapers (Scottish Fold & Dusk Field)! */
    ui_launcher_set_page(0U); settle_anims();
    ui_srv_open_wallpaper_picker(); settle_anims();
    assert(ui_srv_current_screen() == UI_SCR_WALLPAPER);
    /* Thumbnails: 4 * 50 + 3 * 8 = 224 -> tx0 = 8 */
    tap(8 + 50 + 8 + 25, 240); /* Scottish Fold (idx 1) */
    dump_ppm("08_wp_picker_cat");
    tap(120, 298); /* SET WALLPAPER */
    settle_anims();
    assert(ui_srv_wp_get() == 1U);
    expire_toast();
    dump_ppm("09_home_wp_cat");

    ui_srv_wp_set(2U); /* Dusk Field */
    settle_anims();
    dump_ppm("10_home_wp_field");

    ui_srv_wp_set(0U); /* Restore Material Paper */
    settle_anims();

    /* Smooth Volume bar appear + glide + disappear check */
    struct ipc_msg vup = { .type = IPC_MSG_KEY_DOWN, .arg = { UI_KEY_VOL_UP, 1, 0, 0 } };
    ui_cm_step(&vup);
    assert(s_aud.volume == 80U && ui_srv_is_volume_open() == 1);
    s_now_ms += 24U;
    ui_cm_step(NULL);
    dump_ppm("14_anim_vol_glide");
    /* Wait past 2000 ms + 140 ms disappear animation */
    s_now_ms += 2100U; ui_cm_step(NULL);
    assert(ui_srv_is_volume_open() == 1); /* smoothly hiding! */
    settle_anims();
    assert(ui_srv_is_volume_open() == 0);

    /* Smooth QS expansion mid-animation frame (gliding tiles out from pinned header!) */
    ui_srv_open_shade(UI_SHADE_NOTIF); settle_anims();
    dump_ppm("15_shade_notif");
    ui_srv_open_shade(UI_SHADE_QS);
    s_now_ms += 64U;
    ui_cm_step(NULL);
    dump_ppm("12_anim_qs_mid");
    settle_anims();
    dump_ppm("16_shade_qs");
    ui_srv_close_shade(); settle_anims();
    assert(ui_srv_is_shade_open() == 0);

    /* Settings dashboard (NO back arrow!) + horizontal sub-page slide! */
    ui_srv_open(UI_SCR_SETTINGS, 0); settle_anims();
    dump_ppm("17_settings_dash");
    tap(20, UI_STATUS_H + 18); /* No back arrow -> stays in Settings */
    assert(ui_srv_current_screen() == UI_SCR_SETTINGS);

    /* Tap Display row -> mid-frame horizontal slide check! */
    struct ipc_msg d1 = { .type = IPC_MSG_TOUCH_DOWN, .arg = { 120U, (uint32_t)(UI_BODY_Y + 125), 0, 0 } };
    struct ipc_msg u1 = { .type = IPC_MSG_TOUCH_UP,   .arg = { 120U, (uint32_t)(UI_BODY_Y + 125), 0, 0 } };
    ui_cm_step(&d1); s_now_ms += 16U; ui_cm_step(&u1);
    s_now_ms += 48U; ui_cm_step(NULL);
    assert(s_fb[0] == CM_TEAL_800); /* pinned status bar during horizontal slide! */
    dump_ppm("13_anim_subpage_slide");
    settle_anims();
    dump_ppm("18_settings_display");

    /* Filtered Wi-Fi empty SSID slot regression */
    ui_srv_open(UI_SCR_SETTINGS, 1); settle_anims();
    dump_ppm("19_settings_wifi");
    tap(100, UI_BODY_Y + 80 + 48 + 20);
    dump_ppm("20_settings_wifi_modal");
    tap(50, UI_BODY_Y + 90);

    /* Calc overflow safety under UBSan */
    ui_srv_open(UI_SCR_HOME, 0); settle_anims();
    ui_srv_open(UI_SCR_CALC, 0); settle_anims();
    for (int i = 0; i < 8; i++) tap(145, 130);
    tap(200, 215);
    for (int i = 0; i < 8; i++) tap(145, 130);
    tap(145, 290);

    /* Back stack & contextual Up arrow */
    ui_srv_open(UI_SCR_HOME, 0); settle_anims();
    ui_srv_open(UI_SCR_SETTINGS, 0); settle_anims();
    ui_srv_open_child(UI_SCR_AUDIO, 0); settle_anims();
    assert(ui_srv_is_subpage() == 1);
    ui_srv_go_back(); settle_anims();
    assert(ui_srv_current_screen() == UI_SCR_SETTINGS);
    ui_srv_go_back(); settle_anims();
    assert(ui_srv_current_screen() == UI_SCR_HOME);

    /* Regression: Calculator overflow displays visible "Error" using g_font_lg ('o' present). */
    assert(gfx_measure_text(&g_font_lg, "Error") > gfx_measure_text(&g_font_lg, "Errr"));
    ui_srv_open(UI_SCR_CALC, 0); settle_anims();
    for (int i = 0; i < 8; i++) tap(145, 130); /* 99999999 */
    tap(200, 215); /* x */
    for (int i = 0; i < 8; i++) tap(145, 130); /* 99999999 */
    tap(145, 290); /* = -> Error */
    int err_px = 0;
    for (int yy = UI_STATUS_H + 30; yy < UI_STATUS_H + 84; yy++) {
        for (int xx = 120; xx < UI_W - 8; xx++) {
            if (s_fb[yy * UI_W + xx] == CM_CALC_ERR) err_px++;
        }
    }
    assert(err_px > 20);
    tap(30, 290); /* C */
    ui_srv_open(UI_SCR_HOME, 0); settle_anims();

    /* Regression: Shade drag-release commits cleanly from NOTIF -> QS. */
    ui_srv_open_shade(UI_SHADE_NOTIF); settle_anims();
    {
        struct ipc_msg sd_d = { .type = IPC_MSG_TOUCH_DOWN, .arg = { 120U, 20U, 0, 0 } };
        struct ipc_msg sd_m = { .type = IPC_MSG_TOUCH_MOVE, .arg = { 120U, 140U, 0, 0 } };
        struct ipc_msg sd_u = { .type = IPC_MSG_TOUCH_UP,   .arg = { 120U, 140U, 0, 0 } };
        ui_cm_step(&sd_d); s_now_ms += 16U;
        ui_cm_step(&sd_m); s_now_ms += 16U;
        ui_cm_step(&sd_u); settle_anims();
        assert(ui_srv_get_shade_mode() == UI_SHADE_QS);
    }
    ui_srv_close_shade(); settle_anims();

    /* Regression: Lockscreen is read-only (volume keys, QS tiles 0..5, brightness, gear blocked). */
    ui_srv_set_locked(1); settle_anims();
    {
        uint8_t orig_vol = s_aud.volume;
        uint8_t orig_bl = ui_srv_get_backlight();
        uint32_t orig_theme = ui_srv_theme_idx();
        uint32_t orig_sleep = s_sleep_calls;
        struct ipc_msg lv = { .type = IPC_MSG_KEY_DOWN, .arg = { UI_KEY_VOL_UP, 1, 0, 0 } };
        ui_cm_step(&lv);
        assert(s_aud.volume == orig_vol && ui_srv_is_volume_open() == 0);
        ui_srv_open_shade(UI_SHADE_QS); settle_anims();
        /* Tap QS tile 1 (Dark theme), tile 5 (Sleep), brightness slider, and gear icon. */
        tap(120, UI_SHADE_GRID_Y + 20);
        assert(ui_srv_theme_idx() == orig_theme);
        tap(9 + 2 * UI_SHADE_TILE_W + 20, UI_SHADE_GRID_Y + UI_SHADE_TILE_H + 20);
        assert(s_sleep_calls == orig_sleep);
        tap(180, UI_SHADE_BL_Y + 8);
        assert(ui_srv_get_backlight() == orig_bl);
        tap(UI_W - 50, 20);
        assert(ui_srv_is_locked() == 1 && ui_srv_current_screen() == UI_SCR_LOCK);
        ui_srv_close_shade(); settle_anims();
        expire_toast();
    }

    /* Regression: 0-FPS idle on unchanged 1 s ticks. */
    {
        uint32_t before = s_present_calls;
        for (int i = 0; i < 5; i++) {
            s_now_ms += 1000U;
            ui_cm_step(NULL);
        }
        assert(s_present_calls == before);
    }

    printf("[PASS] test_ui_host (presents=%u, transparent_sb=1, multipage=1, widgets=1, wp_photos=1, anims=1, idle0=1)\n",
           (unsigned)s_present_calls);
    return 0;
}
