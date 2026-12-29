/*
 * ui_widgets_home.c - Interactive resizable Home widgets for all 9 stock apps.
 *
 * Pure render rule: draw() reads only cached structs refreshed by
 * ui_hwidget_refresh_cache() (called on enter/1s tick) and touch handlers.
 */
#include "ui_priv.h"

static struct ui_abi_wifi_state  s_wf;
static struct ui_abi_fmr_state   s_fmr;
static struct ui_abi_audio_state s_aud;
static struct ui_abi_klog        s_klog;

static const struct ui_widget_desc s_descs[HW_COUNT] = {
    { HW_CLOCK,    UI_SCR_CLOCK,    "Clock",        "Time & date (cLock)",        &g_ic_play,     2, 1, 4, 2, 4, 2 },
    { HW_SETTINGS, UI_SCR_SETTINGS, "Power Toggle", "Wi-Fi, Theme, DVFS",         &g_ic_tune,     2, 1, 4, 1, 4, 1 },
    { HW_FMRADIO,  UI_SCR_FMRADIO,  "FM Radio",     "Freq, power & tune",         &g_ic_radio,    4, 1, 4, 2, 4, 1 },
    { HW_AUDIO,    UI_SCR_AUDIO,    "Audio",        "Volume, mute & chime",       &g_ic_vol,      2, 1, 4, 2, 4, 1 },
    { HW_BATTERY,  UI_SCR_SETTINGS, "Battery",      "Level, mV & charging",       &g_ic_bat,      2, 1, 2, 2, 2, 1 },
    { HW_SYSMON,   UI_SCR_SYSMON,   "Sysmon",       "CPU MHz, load & RAM",        &g_ic_cpu,      2, 1, 4, 2, 2, 1 },
    { HW_CALC,     UI_SCR_CALC,     "Calculator",   "Quick math shortcut",        &g_ic_info,     2, 1, 2, 2, 2, 1 },
    { HW_CONSOLE,  UI_SCR_CONSOLE,  "Terminal",     "Live kernel log tail",       &g_ic_dev,      4, 1, 4, 2, 4, 2 },
    { HW_TOUCH,    UI_SCR_TOUCH,    "Touch Test",   "PointerLocation card",       &g_ic_check,    2, 1, 2, 1, 2, 1 },
};

uint32_t ui_hwidget_count(void) {
    return HW_COUNT;
}

const struct ui_widget_desc *ui_hwidget_get(enum ui_widget_id id) {
    if ((uint32_t)id >= HW_COUNT) {
        return NULL;
    }
    return &s_descs[id];
}

static uint8_t s_wf_en_prev;
static uint8_t s_fmr_pwr_prev;
static uint16_t s_fmr_freq_prev;
static uint8_t s_aud_vol_prev;
static uint8_t s_aud_mute_prev;
static uint32_t s_klog_seq_prev = 0xFFFFFFFFU;
static uint32_t s_klog_len_prev;
static uint8_t s_clk_hh_prev = 0xFFU;
static uint8_t s_clk_mm_prev = 0xFFU;
static uint8_t s_bat_pct_prev = 0xFFU;
static uint8_t s_bat_chg_prev = 0xFFU;
static uint32_t s_cpu_mhz_prev = 0xFFFFFFFFU;
static uint8_t s_cpu_load_prev = 0xFFU;
static uint32_t s_mm_used_prev = 0xFFFFFFFFU;

void ui_hwidget_refresh_cache(void) {
    (void)ui_hwidget_refresh_cache_mask(0xFFFFFFFFU);
}

int ui_hwidget_refresh_cache_mask(uint32_t mask) {
    int chg = 0;
    if ((mask & (1U << HW_CLOCK)) != 0U) {
        struct ui_abi_rtc r;
        if (ui_srv_get_rtc(&r) == 0) {
            if (r.hh != s_clk_hh_prev || r.mm != s_clk_mm_prev) {
                s_clk_hh_prev = r.hh;
                s_clk_mm_prev = r.mm;
                chg = 1;
            }
        }
    }
    if ((mask & ((1U << HW_SETTINGS) | (1U << HW_BATTERY) | (1U << HW_SYSMON))) != 0U) {
        struct ui_abi_stats st;
        if (ui_srv_get_stats(&st) == 0) {
            if ((mask & (1U << HW_BATTERY)) != 0U &&
                (st.battery_pct != s_bat_pct_prev || st.charging != s_bat_chg_prev)) {
                s_bat_pct_prev = st.battery_pct;
                s_bat_chg_prev = st.charging;
                chg = 1;
            }
            if ((mask & (1U << HW_SYSMON)) != 0U &&
                (st.cpu_mhz != s_cpu_mhz_prev || st.cpu_load_pct != s_cpu_load_prev ||
                 st.mm_used_bytes != s_mm_used_prev)) {
                s_cpu_mhz_prev = st.cpu_mhz;
                s_cpu_load_prev = st.cpu_load_pct;
                s_mm_used_prev = st.mm_used_bytes;
                chg = 1;
            }
        }
    }
    if ((mask & (1U << HW_SETTINGS)) != 0U) {
        if (ui_srv_ctl(UI_CTL_WIFI_GET_STATE, &s_wf, sizeof(s_wf)) == 0) {
            if (s_wf.enabled != s_wf_en_prev) {
                s_wf_en_prev = s_wf.enabled;
                chg = 1;
            }
        }
    }
    if ((mask & (1U << HW_FMRADIO)) != 0U) {
        if (ui_srv_ctl(UI_CTL_FMR_GET_STATE, &s_fmr, sizeof(s_fmr)) == 0) {
            if (s_fmr.powered != s_fmr_pwr_prev || s_fmr.freq_10khz != s_fmr_freq_prev) {
                s_fmr_pwr_prev = s_fmr.powered;
                s_fmr_freq_prev = s_fmr.freq_10khz;
                chg = 1;
            }
        }
    }
    if ((mask & (1U << HW_AUDIO)) != 0U) {
        if (ui_srv_ctl(UI_CTL_AUDIO_GET_STATE, &s_aud, sizeof(s_aud)) == 0) {
            if (s_aud.volume != s_aud_vol_prev || s_aud.muted != s_aud_mute_prev) {
                s_aud_vol_prev = s_aud.volume;
                s_aud_mute_prev = s_aud.muted;
                chg = 1;
            }
        }
    }
    if ((mask & (1U << HW_CONSOLE)) != 0U) {
        if (ui_srv_ctl(UI_CTL_GET_KLOG, &s_klog, sizeof(s_klog)) == 0) {
            if (s_klog.len > UI_ABI_KLOG_MAX) s_klog.len = UI_ABI_KLOG_MAX;
            if (s_klog.seq != s_klog_seq_prev || s_klog.len != s_klog_len_prev) {
                s_klog_seq_prev = s_klog.seq;
                s_klog_len_prev = s_klog.len;
                chg = 1;
            }
        }
    }
    return chg;
}

static void draw_card_bg(struct gfx_ctx *ctx, int16_t x, int16_t y,
                         int16_t w, int16_t h, uint16_t bg, uint8_t a4) {
    gfx_fill_round_rect(ctx, (int16_t)(x + 2), (int16_t)(y + 3),
                        (int16_t)(w - 4), (int16_t)(h - 4), 4, CM_BLACK, 5U);
    gfx_fill_round_rect(ctx, (int16_t)(x + 2), (int16_t)(y + 2),
                        (int16_t)(w - 4), (int16_t)(h - 4), 4, bg, a4);
}

static void draw_clock_widget(struct gfx_ctx *ctx, int16_t x, int16_t y,
                              int16_t w, int16_t h, uint8_t cw, uint8_t ch) {
    struct ui_abi_rtc r;
    char tbuf[8], dbuf[20];
    struct ui_strbuf sb;
    if (ui_srv_get_rtc(&r) == 0) {
        ui_sb_init(&sb, tbuf, sizeof(tbuf));
        ui_sb_hhmm(&sb, r.hh, r.mm);
        ui_sb_init(&sb, dbuf, sizeof(dbuf));
        ui_sb_date_short(&sb, r.wday, r.month, r.day);
    } else {
        ui_strcpy(tbuf, "--:--", sizeof(tbuf));
        ui_strcpy(dbuf, "MON, DEC 28", sizeof(dbuf));
    }

    if (cw >= 4U && ch >= 2U) {
        /* Classic CM 13.0 cLock: clean time + date ONLY (no CPU MHz!). */
        int16_t tw = gfx_measure_text(&g_font_clock, tbuf);
        gfx_draw_text_shadow(ctx, (int16_t)(x + (w - tw) / 2), (int16_t)(y + 18),
                             &g_font_clock, tbuf, CM_WHITE, GFX_HEX(0x0A1A20U));
        int16_t dw = gfx_measure_text(&g_font_sm, dbuf);
        gfx_draw_text_shadow(ctx, (int16_t)(x + (w - dw) / 2), (int16_t)(y + 74),
                             &g_font_sm, dbuf, GFX_HEX(0xECEFF1U), CM_BLACK);
    } else if (cw >= 4U) {
        int16_t tw = gfx_measure_text(&g_font_lg, tbuf);
        gfx_draw_text_shadow(ctx, (int16_t)(x + (w - tw) / 2), (int16_t)(y + 8),
                             &g_font_lg, tbuf, CM_WHITE, CM_BLACK);
        int16_t dw = gfx_measure_text(&g_font_sm, dbuf);
        gfx_draw_text_shadow(ctx, (int16_t)(x + (w - dw) / 2), (int16_t)(y + 34),
                             &g_font_sm, dbuf, CM_GREY_200, CM_BLACK);
    } else {
        draw_card_bg(ctx, x, y, w, h, CM_CLK_BG, 13U);
        int16_t tw = gfx_measure_text(&g_font_lg, tbuf);
        gfx_draw_text(ctx, (int16_t)(x + (w - tw) / 2), (int16_t)(y + 8),
                      &g_font_lg, tbuf, CM_WHITE);
        int16_t dw = gfx_measure_text(&g_font_sm, dbuf);
        gfx_draw_text_clipped(ctx, (int16_t)(x + (w - dw) / 2), (int16_t)(y + 34),
                              (int16_t)(w - 8), &g_font_sm, dbuf, CM_INDIGO_100);
    }
}

static void draw_settings_widget(struct gfx_ctx *ctx, int16_t x, int16_t y,
                                 int16_t w, int16_t h, uint8_t cw) {
    struct ui_abi_stats st;
    int has_st = (ui_srv_get_stats(&st) == 0);
    draw_card_bg(ctx, x, y, w, h, CM_BG_900, 13U);

    int slots = (cw >= 4U) ? 4 : 2;
    int16_t sw = (int16_t)((w - 8) / slots);
    static const struct gfx_icon_a4 *const s_ic[4] = {
        &g_ic_wifi, &g_ic_theme, &g_ic_cpu, &g_ic_settings
    };
    static const char *const s_lb[4] = { "Wi-Fi", "Dark", "DVFS", "Setup" };
    uint8_t on[4] = {
        s_wf.enabled ? 1U : 0U,
        ui_srv_theme_idx() ? 1U : 0U,
        (has_st && st.dvfs_sched) ? 1U : 0U,
        0U
    };
    for (int i = 0; i < slots; i++) {
        int16_t bx = (int16_t)(x + 4 + i * sw);
        const struct gfx_icon_a4 *ic = (i == 0 && !on[0]) ? &g_ic_wifi_off : s_ic[i];
        uint16_t col = on[i] ? CM_TEAL_A400 : CM_BG_200;
        gfx_blit_a4(ctx, (int16_t)(bx + (sw - ic->w) / 2), (int16_t)(y + 10), ic, col);
        int16_t lw = gfx_measure_text(&g_font_sm, s_lb[i]);
        gfx_draw_text(ctx, (int16_t)(bx + (sw - lw) / 2), (int16_t)(y + 29),
                      &g_font_sm, s_lb[i], on[i] ? CM_WHITE : CM_BG_200);
        if (on[i]) {
            gfx_fill_rect(ctx, (int16_t)(bx + 6), (int16_t)(y + h - 6),
                          (int16_t)(sw - 12), 2, CM_TEAL_A400);
        }
    }
}

static void draw_fmradio_widget(struct gfx_ctx *ctx, int16_t x, int16_t y,
                                int16_t w, int16_t h, uint8_t ch) {
    draw_card_bg(ctx, x, y, w, h, CM_BG_700, 14U);
    char fb[14];
    struct ui_strbuf sb;
    ui_sb_init(&sb, fb, sizeof(fb));
    ui_sb_u32(&sb, s_fmr.freq_10khz / 100U);
    ui_sb_putc(&sb, '.');
    ui_sb_putc(&sb, (char)('0' + ((s_fmr.freq_10khz % 100U) / 10U)));
    ui_sb_puts(&sb, " MHz");

    if (ch >= 2U) {
        gfx_draw_text(ctx, (int16_t)(x + 12), (int16_t)(y + 10), &g_font_sm, "FM RADIO", CM_BG_100);
        gfx_draw_text(ctx, (int16_t)(x + 12), (int16_t)(y + 28), &g_font_lg, fb, CM_WHITE);
        ui_kit_draw_progress(ctx, (int16_t)(x + 12), (int16_t)(y + 58), (int16_t)(w - 24),
                             4, s_fmr.rssi, 255U, CM_BG_900, CM_TEAL_A400);
        ui_kit_draw_flat_btn(ctx, (int16_t)(x + 10), (int16_t)(y + 70), 58, 28,
                             "-0.1", CM_BG_900, CM_WHITE, 0, 0);
        ui_kit_draw_flat_btn(ctx, (int16_t)(x + w / 2 - 32), (int16_t)(y + 70), 64, 28,
                             s_fmr.powered ? "OFF" : "ON",
                             s_fmr.powered ? CM_CLK_ACCENT : CM_TEAL_500, CM_WHITE, 0, 1);
        ui_kit_draw_flat_btn(ctx, (int16_t)(x + w - 68), (int16_t)(y + 70), 58, 28,
                             "+0.1", CM_BG_900, CM_WHITE, 0, 0);
    } else {
        gfx_blit_a4(ctx, (int16_t)(x + 10), (int16_t)(y + 18), &g_ic_radio,
                    s_fmr.powered ? CM_TEAL_A400 : CM_BG_200);
        gfx_draw_text(ctx, (int16_t)(x + 32), (int16_t)(y + 12), &g_font_bd, fb, CM_WHITE);
        gfx_draw_text(ctx, (int16_t)(x + 32), (int16_t)(y + 30), &g_font_sm,
                      s_fmr.powered ? "Playing" : "Off", CM_BG_100);
        ui_kit_draw_flat_btn(ctx, (int16_t)(x + w - 102), (int16_t)(y + 14), 28, 28,
                             "<", CM_BG_900, CM_WHITE, 0, 0);
        ui_kit_draw_flat_btn(ctx, (int16_t)(x + w - 70), (int16_t)(y + 14), 32, 28,
                             s_fmr.powered ? "II" : "I",
                             s_fmr.powered ? CM_CLK_ACCENT : CM_TEAL_500, CM_WHITE, 0, 1);
        ui_kit_draw_flat_btn(ctx, (int16_t)(x + w - 34), (int16_t)(y + 14), 28, 28,
                             ">", CM_BG_900, CM_WHITE, 0, 0);
    }
}

static void draw_audio_widget(struct gfx_ctx *ctx, int16_t x, int16_t y,
                              int16_t w, int16_t h, uint8_t cw, uint8_t ch) {
    draw_card_bg(ctx, x, y, w, h, CM_BG_SEC, 14U);
    char vb[16];
    struct ui_strbuf sb;
    ui_sb_init(&sb, vb, sizeof(vb));
    ui_sb_puts(&sb, s_aud.muted ? "Muted" : "Vol ");
    if (!s_aud.muted) {
        ui_sb_u32(&sb, s_aud.volume);
        ui_sb_putc(&sb, '%');
    }

    if (cw <= 2U && ch >= 2U) {
        gfx_draw_text(ctx, (int16_t)(x + 10), (int16_t)(y + 10), &g_font_bd, "Audio", CM_WHITE);
        gfx_draw_text(ctx, (int16_t)(x + 10), (int16_t)(y + 28), &g_font_sm, vb, CM_TEAL_200);
        ui_kit_draw_progress(ctx, (int16_t)(x + 10), (int16_t)(y + 46), (int16_t)(w - 20),
                             5, s_aud.muted ? 0U : s_aud.volume, 100U, CM_BG_900, CM_TEAL_200);
        ui_kit_draw_flat_btn(ctx, (int16_t)(x + 8), (int16_t)(y + 60), 42, 24, "-", CM_BG_900, CM_WHITE, 0, 0);
        ui_kit_draw_flat_btn(ctx, (int16_t)(x + w - 50), (int16_t)(y + 60), 42, 24, "+", CM_BG_900, CM_WHITE, 0, 0);
        ui_kit_draw_flat_btn(ctx, (int16_t)(x + 8), (int16_t)(y + 88), (int16_t)(w - 16), 18,
                             s_aud.muted ? "UNMUTE" : "MUTE", CM_TEAL_700, CM_WHITE, 0, 0);
    } else if (cw <= 2U) {
        gfx_draw_text(ctx, (int16_t)(x + 8), (int16_t)(y + 7), &g_font_sm, vb, CM_WHITE);
        ui_kit_draw_progress(ctx, (int16_t)(x + 8), (int16_t)(y + 22), (int16_t)(w - 16),
                             4, s_aud.muted ? 0U : s_aud.volume, 100U, CM_BG_900, CM_TEAL_200);
        ui_kit_draw_flat_btn(ctx, (int16_t)(x + 6), (int16_t)(y + 30), 28, 20, "-", CM_BG_900, CM_WHITE, 0, 0);
        ui_kit_draw_flat_btn(ctx, (int16_t)(x + w / 2 - 14), (int16_t)(y + 30), 28, 20, "M",
                             s_aud.muted ? CM_WARN : CM_TEAL_700, CM_WHITE, 0, 0);
        ui_kit_draw_flat_btn(ctx, (int16_t)(x + w - 34), (int16_t)(y + 30), 28, 20, "+", CM_BG_900, CM_WHITE, 0, 0);
    } else if (ch >= 2U) {
        gfx_draw_text(ctx, (int16_t)(x + 12), (int16_t)(y + 10), &g_font_bd, "Audio", CM_WHITE);
        gfx_draw_text(ctx, (int16_t)(x + 12), (int16_t)(y + 29), &g_font_sm, vb, CM_TEAL_200);
        ui_kit_draw_progress(ctx, (int16_t)(x + 12), (int16_t)(y + 48), (int16_t)(w - 24),
                             6, s_aud.muted ? 0U : s_aud.volume, 100U, CM_BG_900, CM_TEAL_A400);
        int16_t bw = (int16_t)((w - 28) / 4);
        ui_kit_draw_flat_btn(ctx, (int16_t)(x + 8), (int16_t)(y + 68), bw, 28, "-", CM_BG_900, CM_WHITE, 0, 0);
        ui_kit_draw_flat_btn(ctx, (int16_t)(x + 12 + bw), (int16_t)(y + 68), bw, 28,
                             s_aud.muted ? "ON" : "MUTE", CM_TEAL_700, CM_WHITE, 0, 0);
        ui_kit_draw_flat_btn(ctx, (int16_t)(x + 16 + bw * 2), (int16_t)(y + 68), bw, 28, "+", CM_BG_900, CM_WHITE, 0, 0);
        ui_kit_draw_flat_btn(ctx, (int16_t)(x + 20 + bw * 3), (int16_t)(y + 68), bw, 28, "PING", CM_TEAL_500, CM_WHITE, 0, 1);
    } else {
        int16_t bar_w = (int16_t)(w - 138);
        if (bar_w < 20) bar_w = 20;
        gfx_blit_a4(ctx, (int16_t)(x + 10), (int16_t)(y + 18),
                    s_aud.muted ? &g_ic_mute : &g_ic_vol, CM_TEAL_200);
        gfx_draw_text(ctx, (int16_t)(x + 32), (int16_t)(y + 10), &g_font_sm, vb, CM_WHITE);
        ui_kit_draw_progress(ctx, (int16_t)(x + 32), (int16_t)(y + 28), bar_w,
                             5, s_aud.muted ? 0U : s_aud.volume, 100U, CM_BG_900, CM_TEAL_200);
        ui_kit_draw_flat_btn(ctx, (int16_t)(x + w - 98), (int16_t)(y + 14), 28, 28, "-", CM_BG_900, CM_WHITE, 0, 0);
        ui_kit_draw_flat_btn(ctx, (int16_t)(x + w - 66), (int16_t)(y + 14), 30, 28, "M",
                             s_aud.muted ? CM_WARN : CM_TEAL_700, CM_WHITE, 0, 0);
        ui_kit_draw_flat_btn(ctx, (int16_t)(x + w - 32), (int16_t)(y + 14), 26, 28, "+", CM_BG_900, CM_WHITE, 0, 0);
    }
}

static void draw_battery_widget(struct gfx_ctx *ctx, int16_t x, int16_t y,
                                int16_t w, int16_t h, uint8_t ch) {
    struct ui_abi_stats st;
    int has_st = (ui_srv_get_stats(&st) == 0);
    draw_card_bg(ctx, x, y, w, h, CM_BG_900, 13U);

    char pbuf[16], mvbuf[20];
    struct ui_strbuf sb;
    ui_sb_init(&sb, pbuf, sizeof(pbuf));
    if (has_st && st.battery_ok) {
        ui_sb_u32(&sb, st.battery_pct);
        ui_sb_putc(&sb, '%');
    } else {
        ui_sb_puts(&sb, "--");
    }
    ui_sb_init(&sb, mvbuf, sizeof(mvbuf));
    if (has_st && st.battery_ok) {
        ui_sb_u32(&sb, st.battery_mv);
        ui_sb_puts(&sb, " mV");
    } else {
        ui_sb_puts(&sb, "No bat");
    }

    uint16_t fill = (has_st && st.battery_pct <= 15U) ? CM_WARN : CM_TEAL_A400;
    if (ch >= 2U) {
        gfx_draw_text(ctx, (int16_t)(x + 10), (int16_t)(y + 10), &g_font_sm, "BATTERY", CM_BG_200);
        gfx_draw_text(ctx, (int16_t)(x + 10), (int16_t)(y + 28), &g_font_lg, pbuf, CM_WHITE);
        gfx_draw_text(ctx, (int16_t)(x + 10), (int16_t)(y + 56), &g_font_sm, mvbuf, CM_BG_100);
        gfx_draw_text(ctx, (int16_t)(x + 10), (int16_t)(y + 72), &g_font_sm,
                      st.charging ? "Charging" : "Battery", st.charging ? CM_TEAL_A400 : CM_BG_200);
        ui_kit_draw_progress(ctx, (int16_t)(x + 10), (int16_t)(y + 92), (int16_t)(w - 20),
                             6, st.battery_pct, 100U, CM_BG_700, fill);
    } else {
        gfx_draw_text(ctx, (int16_t)(x + 10), (int16_t)(y + 9), &g_font_bd, pbuf, CM_WHITE);
        ui_kit_draw_battery_icon(ctx, (int16_t)(x + w - 20), (int16_t)(y + 10),
                                 st.battery_pct, st.charging, st.battery_ok, fill);
        gfx_draw_text(ctx, (int16_t)(x + 10), (int16_t)(y + 28), &g_font_sm, mvbuf, CM_BG_100);
        ui_kit_draw_progress(ctx, (int16_t)(x + 10), (int16_t)(y + 44), (int16_t)(w - 20),
                             4, st.battery_pct, 100U, CM_BG_700, fill);
    }
}

static void draw_sysmon_widget(struct gfx_ctx *ctx, int16_t x, int16_t y,
                               int16_t w, int16_t h, uint8_t cw, uint8_t ch) {
    struct ui_abi_stats st;
    if (ui_srv_get_stats(&st) != 0) {
        st.cpu_mhz = 0U;
        st.cpu_load_pct = 0U;
        st.mm_used_bytes = 0U;
        st.mm_total_bytes = 1U;
    }
    draw_card_bg(ctx, x, y, w, h, CM_BG_900, 13U);

    char cb[24], rb[24];
    struct ui_strbuf sb;
    ui_sb_init(&sb, cb, sizeof(cb));
    ui_sb_u32(&sb, st.cpu_mhz);
    ui_sb_puts(&sb, "MHz ");
    ui_sb_u32(&sb, st.cpu_load_pct);
    ui_sb_putc(&sb, '%');

    uint32_t ukb = st.mm_used_bytes / 1024U;
    uint32_t tkb = st.mm_total_bytes / 1024U;
    ui_sb_init(&sb, rb, sizeof(rb));
    ui_sb_puts(&sb, "RAM ");
    ui_sb_u32(&sb, ukb);
    ui_sb_puts(&sb, "K");

    if (cw >= 4U && ch >= 2U) {
        gfx_draw_text(ctx, (int16_t)(x + 12), (int16_t)(y + 10), &g_font_sm, "SYSTEM MONITOR", CM_TEAL_200);
        gfx_draw_text(ctx, (int16_t)(x + 12), (int16_t)(y + 28), &g_font_md, cb, CM_WHITE);
        ui_kit_draw_progress(ctx, (int16_t)(x + 12), (int16_t)(y + 48), (int16_t)(w - 24),
                             6, st.cpu_load_pct, 100U, CM_BG_700, CM_TEAL_500);
        gfx_draw_text(ctx, (int16_t)(x + 12), (int16_t)(y + 64), &g_font_md, rb, CM_WHITE);
        ui_kit_draw_progress(ctx, (int16_t)(x + 12), (int16_t)(y + 84), (int16_t)(w - 24),
                             6, ukb, tkb ? tkb : 1U, CM_BG_700, CM_TEAL_A400);
    } else if (cw >= 4U) {
        gfx_draw_text(ctx, (int16_t)(x + 12), (int16_t)(y + 10), &g_font_sm, cb, CM_WHITE);
        ui_kit_draw_progress(ctx, (int16_t)(x + 12), (int16_t)(y + 28), (int16_t)(w / 2 - 20),
                             5, st.cpu_load_pct, 100U, CM_BG_700, CM_TEAL_500);
        gfx_draw_text(ctx, (int16_t)(x + w / 2 + 6), (int16_t)(y + 10), &g_font_sm, rb, CM_BG_100);
        ui_kit_draw_progress(ctx, (int16_t)(x + w / 2 + 6), (int16_t)(y + 28), (int16_t)(w / 2 - 18),
                             5, ukb, tkb ? tkb : 1U, CM_BG_700, CM_TEAL_A400);
    } else if (ch >= 2U) {
        gfx_draw_text(ctx, (int16_t)(x + 10), (int16_t)(y + 10), &g_font_sm, "CPU", CM_TEAL_200);
        gfx_draw_text(ctx, (int16_t)(x + 10), (int16_t)(y + 26), &g_font_sm, cb, CM_WHITE);
        ui_kit_draw_progress(ctx, (int16_t)(x + 10), (int16_t)(y + 44), (int16_t)(w - 20),
                             5, st.cpu_load_pct, 100U, CM_BG_700, CM_TEAL_500);
        gfx_draw_text(ctx, (int16_t)(x + 10), (int16_t)(y + 62), &g_font_sm, rb, CM_BG_100);
        ui_kit_draw_progress(ctx, (int16_t)(x + 10), (int16_t)(y + 80), (int16_t)(w - 20),
                             5, ukb, tkb ? tkb : 1U, CM_BG_700, CM_TEAL_A400);
    } else {
        gfx_draw_text(ctx, (int16_t)(x + 10), (int16_t)(y + 9), &g_font_sm, "CPU", CM_TEAL_200);
        gfx_draw_text_clipped(ctx, (int16_t)(x + 10), (int16_t)(y + 26), (int16_t)(w - 18),
                              &g_font_sm, cb, CM_WHITE);
        ui_kit_draw_progress(ctx, (int16_t)(x + 10), (int16_t)(y + 44), (int16_t)(w - 20),
                             4, st.cpu_load_pct, 100U, CM_BG_700, CM_TEAL_500);
    }
}

static void draw_console_widget(struct gfx_ctx *ctx, int16_t x, int16_t y,
                                int16_t w, int16_t h, uint8_t ch) {
    draw_card_bg(ctx, x, y, w, h, CM_GREY_900, 14U);
    gfx_fill_rect(ctx, (int16_t)(x + 2), (int16_t)(y + 2), (int16_t)(w - 4), 16, CM_BG_800);
    gfx_draw_text(ctx, (int16_t)(x + 8), (int16_t)(y + 4), &g_font_sm, ">_ Terminal", CM_TEAL_200);

    int max_lines = (ch >= 2U) ? 5 : 2;
    uint32_t klen = (s_klog.len <= UI_ABI_KLOG_MAX) ? s_klog.len : UI_ABI_KLOG_MAX;
    if (klen == 0U) {
        gfx_draw_text(ctx, (int16_t)(x + 8), (int16_t)(y + 22), &g_font_sm, "(klog empty)", CM_GREEN);
        return;
    }
    /* Find start of the newest max_lines lines (tail). */
    uint32_t start = klen;
    int nl = 0;
    while (start > 0U) {
        uint32_t idx = start - 1U;
        if (s_klog.text[idx] == '\n') {
            if (start < klen) {
                nl++;
                if (nl >= max_lines) break;
            }
        }
        start--;
    }
    int16_t ly = (int16_t)(y + 22);
    char line[36];
    int col = 0;
    int drawn = 0;
    for (uint32_t i = start; i <= klen && drawn < max_lines; i++) {
        char c = (i < klen) ? s_klog.text[i] : '\0';
        if (c == '\r') continue;
        if (c == '\n' || c == '\0' || col >= 32) {
            line[col] = '\0';
            if (col > 0) {
                gfx_draw_text_clipped(ctx, (int16_t)(x + 8), ly, (int16_t)(w - 16),
                                      &g_font_sm, line, CM_GREY_300);
                ly = (int16_t)(ly + 15);
                drawn++;
            }
            col = 0;
            if (c == '\0') break;
            if (c == '\n') continue;
        }
        line[col++] = c;
    }
}

static void draw_simple_card(struct gfx_ctx *ctx, int16_t x, int16_t y,
                             int16_t w, int16_t h, uint16_t bg, uint16_t accent,
                             const char *title, const char *sub) {
    draw_card_bg(ctx, x, y, w, h, bg, 14U);
    gfx_fill_rect(ctx, (int16_t)(x + 2), (int16_t)(y + 2), 4, (int16_t)(h - 4), accent);
    gfx_draw_text(ctx, (int16_t)(x + 12), (int16_t)(y + 10), &g_font_bd, title, CM_WHITE);
    gfx_draw_text_clipped(ctx, (int16_t)(x + 12), (int16_t)(y + 29), (int16_t)(w - 18),
                          &g_font_sm, sub, CM_GREY_200);
}

void ui_hwidget_draw(struct gfx_ctx *ctx, enum ui_widget_id id,
                     int16_t x, int16_t y, int16_t w, int16_t h,
                     uint8_t cw, uint8_t ch) {
    struct gfx_clip saved;
    gfx_clip_push(ctx, x, y, (int16_t)(x + w), (int16_t)(y + h), &saved);

    switch (id) {
    case HW_CLOCK:    draw_clock_widget(ctx, x, y, w, h, cw, ch);    break;
    case HW_SETTINGS: draw_settings_widget(ctx, x, y, w, h, cw);     break;
    case HW_FMRADIO:  draw_fmradio_widget(ctx, x, y, w, h, ch);      break;
    case HW_AUDIO:    draw_audio_widget(ctx, x, y, w, h, cw, ch);    break;
    case HW_BATTERY:  draw_battery_widget(ctx, x, y, w, h, ch);      break;
    case HW_SYSMON:   draw_sysmon_widget(ctx, x, y, w, h, cw, ch);   break;
    case HW_CALC:     draw_simple_card(ctx, x, y, w, h, CM_CALC_NUM, CM_CYAN_500, "Calc", "7 8 9  ="); break;
    case HW_CONSOLE:  draw_console_widget(ctx, x, y, w, h, ch);      break;
    case HW_TOUCH:    draw_simple_card(ctx, x, y, w, h, CM_BG_800, CM_TEAL_A400, "Touch", "Grid test"); break;
    default: break;
    }

    gfx_clip_pop(ctx, &saved);
}

int ui_hwidget_touch(enum ui_widget_id id, int16_t lx, int16_t ly,
                     int16_t w, int16_t h, uint8_t cw, uint8_t ch) {
    (void)h;
    if (id == HW_SETTINGS) {
        int slots = (cw >= 4U) ? 4 : 2;
        int16_t sw = (int16_t)((w - 8) / slots);
        int idx = (lx - 4) / sw;
        if (idx < 0) idx = 0;
        if (idx >= slots) idx = slots - 1;
        if (idx == 0) {
            uint32_t next = s_wf.enabled ? 0U : 1U;
            if (ui_srv_ctl(UI_CTL_WIFI_SET_POWER, (void *)(uintptr_t)next, 0U) == 0) {
                s_wf.enabled = (uint8_t)next;
                ui_srv_notify_wifi_changed();
                ui_srv_toast(next ? "Wi-Fi starting..." : "Wi-Fi off");
            } else {
                ui_srv_toast("Wi-Fi unavailable");
            }
            return 1;
        }
        if (idx == 1) {
            ui_srv_set_theme(ui_srv_theme_idx() ? 0U : 1U);
            ui_srv_toast(ui_srv_theme_idx() ? "Material Dark" : "Material Light");
            return 1;
        }
        if (idx == 2) {
            struct ui_abi_stats st;
            if (ui_srv_get_stats(&st) == 0) {
                uint32_t next = st.dvfs_sched ? 0U : 1U;
                if (ui_srv_ctl(UI_CTL_SET_DVFS, (void *)(uintptr_t)next, 0U) == 0) {
                    ui_srv_refresh_caches();
                    ui_srv_toast(next ? "DVFS scaling on" : "DVFS fixed");
                }
            }
            return 1;
        }
        ui_srv_open(UI_SCR_SETTINGS, 0);
        return 1;
    }

    if (id == HW_FMRADIO) {
        int32_t cur_f = (s_fmr.freq_10khz >= 8750U) ? (int32_t)s_fmr.freq_10khz : 8750;
        if (ch >= 2U && ly >= 66) {
            if (lx < 74) {
                int32_t nf = cur_f - 10;
                if (nf < 8750) nf = 10800;
                if (ui_srv_ctl(UI_CTL_FMR_SET_FREQ, (void *)(uintptr_t)nf, 0U) == 0) s_fmr.freq_10khz = (uint16_t)nf;
            } else if (lx > w - 74) {
                int32_t nf = cur_f + 10;
                if (nf > 10800) nf = 8750;
                if (ui_srv_ctl(UI_CTL_FMR_SET_FREQ, (void *)(uintptr_t)nf, 0U) == 0) s_fmr.freq_10khz = (uint16_t)nf;
            } else {
                uint32_t next = s_fmr.powered ? 0U : 1U;
                if (ui_srv_ctl(UI_CTL_FMR_SET_POWER, (void *)(uintptr_t)next, 0U) == 0) s_fmr.powered = (uint8_t)next;
            }
            return 1;
        }
        if (ch == 1U && lx >= w - 104) {
            if (lx < w - 72) {
                int32_t nf = cur_f - 10;
                if (nf < 8750) nf = 10800;
                if (ui_srv_ctl(UI_CTL_FMR_SET_FREQ, (void *)(uintptr_t)nf, 0U) == 0) s_fmr.freq_10khz = (uint16_t)nf;
            } else if (lx < w - 36) {
                uint32_t next = s_fmr.powered ? 0U : 1U;
                if (ui_srv_ctl(UI_CTL_FMR_SET_POWER, (void *)(uintptr_t)next, 0U) == 0) s_fmr.powered = (uint8_t)next;
            } else {
                int32_t nf = cur_f + 10;
                if (nf > 10800) nf = 8750;
                if (ui_srv_ctl(UI_CTL_FMR_SET_FREQ, (void *)(uintptr_t)nf, 0U) == 0) s_fmr.freq_10khz = (uint16_t)nf;
            }
            return 1;
        }
        ui_srv_open(UI_SCR_FMRADIO, 0);
        return 1;
    }

    if (id == HW_AUDIO) {
        if (cw <= 2U && ch >= 2U && ly >= 56) {
            if (ly >= 86) {
                uint32_t nm = s_aud.muted ? 0U : 1U;
                if (ui_srv_ctl(UI_CTL_AUDIO_SET_MUTE, (void *)(uintptr_t)nm, 0U) == 0) s_aud.muted = (uint8_t)nm;
            } else if (lx < w / 2) {
                int32_t nv = (int32_t)s_aud.volume - 10; if (nv < 0) nv = 0;
                if (ui_srv_ctl(UI_CTL_AUDIO_SET_VOL, (void *)(uintptr_t)nv, 0U) == 0) s_aud.volume = (uint8_t)nv;
            } else {
                int32_t nv = (int32_t)s_aud.volume + 10; if (nv > 100) nv = 100;
                if (ui_srv_ctl(UI_CTL_AUDIO_SET_VOL, (void *)(uintptr_t)nv, 0U) == 0) s_aud.volume = (uint8_t)nv;
            }
            return 1;
        }
        if (cw <= 2U && ch == 1U && ly >= 28) {
            if (lx < w / 3) {
                int32_t nv = (int32_t)s_aud.volume - 10; if (nv < 0) nv = 0;
                if (ui_srv_ctl(UI_CTL_AUDIO_SET_VOL, (void *)(uintptr_t)nv, 0U) == 0) s_aud.volume = (uint8_t)nv;
            } else if (lx < (w * 2) / 3) {
                uint32_t nm = s_aud.muted ? 0U : 1U;
                if (ui_srv_ctl(UI_CTL_AUDIO_SET_MUTE, (void *)(uintptr_t)nm, 0U) == 0) s_aud.muted = (uint8_t)nm;
            } else {
                int32_t nv = (int32_t)s_aud.volume + 10; if (nv > 100) nv = 100;
                if (ui_srv_ctl(UI_CTL_AUDIO_SET_VOL, (void *)(uintptr_t)nv, 0U) == 0) s_aud.volume = (uint8_t)nv;
            }
            return 1;
        }
        if (cw >= 3U && ch >= 2U && ly >= 62) {
            int16_t bw = (int16_t)((w - 28) / 4);
            if (lx < 10 + bw) {
                int32_t nv = (int32_t)s_aud.volume - 10; if (nv < 0) nv = 0;
                if (ui_srv_ctl(UI_CTL_AUDIO_SET_VOL, (void *)(uintptr_t)nv, 0U) == 0) s_aud.volume = (uint8_t)nv;
            } else if (lx < 14 + bw * 2) {
                uint32_t nm = s_aud.muted ? 0U : 1U;
                if (ui_srv_ctl(UI_CTL_AUDIO_SET_MUTE, (void *)(uintptr_t)nm, 0U) == 0) s_aud.muted = (uint8_t)nm;
            } else if (lx < 18 + bw * 3) {
                int32_t nv = (int32_t)s_aud.volume + 10; if (nv > 100) nv = 100;
                if (ui_srv_ctl(UI_CTL_AUDIO_SET_VOL, (void *)(uintptr_t)nv, 0U) == 0) s_aud.volume = (uint8_t)nv;
            } else {
                (void)ui_srv_ctl(UI_CTL_AUDIO_CHIME, (void *)(uintptr_t)0U, 0U);
            }
            return 1;
        }
        if (cw >= 3U && ch == 1U && lx >= w - 100) {
            if (lx < w - 68) {
                int32_t nv = (int32_t)s_aud.volume - 10; if (nv < 0) nv = 0;
                if (ui_srv_ctl(UI_CTL_AUDIO_SET_VOL, (void *)(uintptr_t)nv, 0U) == 0) s_aud.volume = (uint8_t)nv;
            } else if (lx < w - 34) {
                uint32_t nm = s_aud.muted ? 0U : 1U;
                if (ui_srv_ctl(UI_CTL_AUDIO_SET_MUTE, (void *)(uintptr_t)nm, 0U) == 0) s_aud.muted = (uint8_t)nm;
            } else {
                int32_t nv = (int32_t)s_aud.volume + 10; if (nv > 100) nv = 100;
                if (ui_srv_ctl(UI_CTL_AUDIO_SET_VOL, (void *)(uintptr_t)nv, 0U) == 0) s_aud.volume = (uint8_t)nv;
            }
            return 1;
        }
        ui_srv_open(UI_SCR_AUDIO, 0);
        return 1;
    }

    if (id == HW_BATTERY) {
        ui_srv_open(UI_SCR_SETTINGS, 3); /* Battery sub-page */
        return 1;
    }
    if (id == HW_CLOCK)   { ui_srv_open(UI_SCR_CLOCK, 0);   return 1; }
    if (id == HW_SYSMON)  { ui_srv_open(UI_SCR_SYSMON, 0);  return 1; }
    if (id == HW_CALC)    { ui_srv_open(UI_SCR_CALC, 0);    return 1; }
    if (id == HW_CONSOLE) { ui_srv_open(UI_SCR_CONSOLE, 0); return 1; }
    if (id == HW_TOUCH)   { ui_srv_open(UI_SCR_TOUCH, 0);   return 1; }
    return 0;
}
