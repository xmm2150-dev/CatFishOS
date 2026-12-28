/*
 * app_fmradio.c - AOSP Holo FM Radio app (X-GOLD 215 FMR 0xE1600000).
 *
 * Read-only probe status is shown honestly until live RF tuning is verified.
 */
#include "ui_kit.h"

#include <stddef.h>

static int      s_fm_act_hot = UI_ACT_HIT_NONE;
static int8_t   s_fm_hot = -1; /* 0=-, 1=PWR, 2=+, 3=BAND, 4=MUTE, 5=OUT, 10..13=presets, 14=SAVE */
static uint32_t s_fm_presets[4] = { 8800U, 9540U, 10120U, 10470U };
static uint8_t  s_fm_psel;

static void fm_fmt_freq(char *dst, size_t cap, uint32_t f10k) {
    size_t pos = 0U;
    ui_fmt_u32(dst, cap, &pos, f10k / 100U);
    ui_fmt_ch(dst, cap, &pos, '.');
    ui_fmt_u32(dst, cap, &pos, (f10k / 10U) % 10U);
}

static void fm_fmt_hex(char *dst, size_t cap, size_t *pos, uint32_t v) {
    static const char hex[] = "0123456789abcdef";
    for (int i = 28; i >= 0; i -= 4) {
        ui_fmt_ch(dst, cap, pos, hex[(v >> (unsigned)i) & 0xFU]);
    }
}

static void fm_on_reset(void) {
    (void)ui_srv_fmr_set_power(0);
    s_fm_act_hot = UI_ACT_HIT_NONE;
    s_fm_hot = -1;
}

static void fm_on_enter(void) {
    s_fm_act_hot = UI_ACT_HIT_NONE;
    s_fm_hot = -1;
}

static void fm_on_render(struct gfx_ctx *ctx, int16_t ox, int16_t oy) {
    (void)oy;
    const struct ui_theme *t = ui_theme_cur();
    struct ui_fmr_stats st;
    ui_srv_fmr_get(&st);

    gfx_set_clip(ctx, ox, UI_STATUSBAR_H, UI_W, UI_H);
    ui_draw_actionbar(ctx, ox, 0, "FM Radio", &g_ic_app_fmradio, 1, NULL, NULL, s_fm_act_hot);
    gfx_set_clip(ctx, ox, UI_CONTENT_Y0, UI_W, UI_H);
    gfx_fill_rect(ctx, ox, UI_CONTENT_Y0, UI_W, (int16_t)(UI_H - UI_CONTENT_Y0), t->bg);

    /* Tuner readout card */
    gfx_fill_rect(ctx, (int16_t)(ox + 8), 64, UI_W - 16, 98, t->card_bg);
    gfx_rect_outline(ctx, (int16_t)(ox + 8), 64, UI_W - 16, 98,
                     st.hw_tuned ? t->accent : t->divider);

    const char *badge = !st.powered ? "OFF"
                      : (st.muted ? "MUTE" : (st.hw_tuned ? "ON" : "ERR"));
    gfx_draw_text(ctx, (int16_t)(ox + 16), 72, &g_font_ui_sm, badge,
                  st.powered ? t->accent : t->text_sec);
    gfx_draw_text(ctx, (int16_t)(ox + 150), 72, &g_font_ui_sm,
                  st.band ? "JP 76-90" : "EU 87-108", t->text_sec);

    char fbuf[16];
    fm_fmt_freq(fbuf, sizeof(fbuf), st.freq_10khz);
    ui_draw_centered_text(ctx, (int16_t)(ox + 104), 92, &g_font_ui_xl,
                          fbuf, t->text_pri, t->card_bg);
    gfx_draw_text(ctx, (int16_t)(ox + 148), 99, &g_font_ui_md, "MHz", t->text_sec);

    /* Analog dial bar */
    uint32_t lo = st.band ? 7600U : 8750U;
    uint32_t span = st.band ? 1400U : 2050U;
    int16_t dx = (int16_t)(ox + 16), dw = UI_W - 32;
    gfx_fill_rect(ctx, dx, 126, dw, 14, GFX_RGB(0x0B, 0x10, 0x16));
    for (int i = 0; i <= 10; i++) {
        int16_t tx = (int16_t)(dx + (i * dw) / 10);
        gfx_fill_rect(ctx, tx, (int16_t)((i & 1) ? 131 : 128), 1, (int16_t)((i & 1) ? 6 : 10),
                      GFX_RGB(0x40, 0x54, 0x66));
    }
    uint32_t rel = (st.freq_10khz > lo) ? (st.freq_10khz - lo) : 0U;
    if (rel > span) rel = span;
    int16_t nx = (int16_t)(dx + ((rel * (uint32_t)(dw - 2)) / span));
    gfx_fill_rect(ctx, nx, 124, 2, 18, GFX_RGB(0xEE, 0x48, 0x38));

    /* Honest hardware status line */
    char info[40];
    size_t pos = 0U;
    ui_fmt_str(info, sizeof(info), &pos, st.hw_tuned ? "RSSI " : "FMR 0xE1600000 id=");
    if (st.hw_tuned) {
        ui_fmt_u32(info, sizeof(info), &pos, st.rssi);
        ui_fmt_str(info, sizeof(info), &pos, st.speaker ? " | SPK" : " | HS");
    } else {
        fm_fmt_hex(info, sizeof(info), &pos, st.raw_id);
        ui_fmt_str(info, sizeof(info), &pos, st.powered ? " (TUNING)" : " (OFF)");
    }
    gfx_draw_text(ctx, (int16_t)(ox + 16), 146, &g_font_ui_sm, info, t->text_sec);

    /* Tuning & power controls */
    ui_kit_draw_key(ctx, (int16_t)(ox + 8), 170, 70, 36, "< -0.1",
                    GFX_RGB(0x22, 0x22, 0x22), t->text_pri, s_fm_hot == 0);
    ui_kit_draw_key(ctx, (int16_t)(ox + 85), 170, 70, 36, st.powered ? "OFF" : "PWR",
                    st.powered ? t->accent_dark : GFX_RGB(0x22, 0x22, 0x22),
                    GFX_RGB(0xFF, 0xFF, 0xFF), s_fm_hot == 1);
    ui_kit_draw_key(ctx, (int16_t)(ox + 162), 170, 70, 36, "+0.1 >",
                    GFX_RGB(0x22, 0x22, 0x22), t->text_pri, s_fm_hot == 2);

    ui_kit_draw_key(ctx, (int16_t)(ox + 8), 212, 70, 28, st.band ? "JP" : "EU",
                    GFX_RGB(0x1C, 0x1C, 0x1C), t->text_pri, s_fm_hot == 3);
    ui_kit_draw_key(ctx, (int16_t)(ox + 85), 212, 70, 28, st.muted ? "UNMUTE" : "MUTE",
                    st.muted ? GFX_RGB(0x6E, 0x24, 0x1E) : GFX_RGB(0x1C, 0x1C, 0x1C),
                    t->text_pri, s_fm_hot == 4);
    ui_kit_draw_key(ctx, (int16_t)(ox + 162), 212, 70, 28, st.speaker ? "SPK" : "HS",
                    GFX_RGB(0x1C, 0x1C, 0x1C), t->text_pri, s_fm_hot == 5);

    /* Presets */
    gfx_draw_text(ctx, (int16_t)(ox + 10), 248, &g_font_ui_sm, "PRESETS", t->text_sec);
    ui_kit_draw_key(ctx, (int16_t)(ox + 162), 244, 70, 22, "SAVE",
                    GFX_RGB(0x20, 0x20, 0x20), t->accent, s_fm_hot == 14);
    for (int i = 0; i < 4; i++) {
        int16_t px = (int16_t)(ox + 8 + i * 57);
        fm_fmt_freq(fbuf, sizeof(fbuf), s_fm_presets[i]);
        ui_kit_draw_key(ctx, px, 272, 53, 38, fbuf,
                        (s_fm_psel == (uint8_t)i) ? t->accent_dark : GFX_RGB(0x1A, 0x1A, 0x1A),
                        t->text_pri, s_fm_hot == (10 + i));
    }
    gfx_reset_clip(ctx);
}

static int fm_hit(int16_t x, int16_t y) {
    if (y >= 170 && y < 206) {
        if (x >= 8 && x < 78)   return 0;
        if (x >= 85 && x < 155) return 1;
        if (x >= 162 && x < 232) return 2;
    }
    if (y >= 212 && y < 240) {
        if (x >= 8 && x < 78)   return 3;
        if (x >= 85 && x < 155) return 4;
        if (x >= 162 && x < 232) return 5;
    }
    if (y >= 244 && y < 266 && x >= 162 && x < 232) return 14;
    if (y >= 272 && y < 310 && x >= 8) {
        int idx = (x - 8) / 57;
        if (idx >= 0 && idx < 4 && ((x - 8) % 57) < 53) return 10 + idx;
    }
    return -1;
}

static int fm_on_input(const struct ipc_msg *msg) {
    if (msg->type == IPC_MSG_TOUCH_DOWN) {
        int16_t x = (int16_t)msg->arg[0], y = (int16_t)msg->arg[1];
        s_fm_act_hot = ui_actionbar_hit(x, y, 1, 0, 0);
        s_fm_hot = (s_fm_act_hot == UI_ACT_HIT_NONE) ? (int8_t)fm_hit(x, y) : -1;
        if (s_fm_act_hot != UI_ACT_HIT_NONE || s_fm_hot >= 0) ui_request_render();
        return 1;
    }
    if (msg->type == IPC_MSG_TOUCH_UP) {
        int16_t x = (int16_t)msg->arg[0], y = (int16_t)msg->arg[1];
        int ah = s_fm_act_hot;
        int8_t bh = s_fm_hot;
        s_fm_act_hot = UI_ACT_HIT_NONE;
        s_fm_hot = -1;
        if (ah == UI_ACT_HIT_BACK && ui_actionbar_hit(x, y, 1, 0, 0) == UI_ACT_HIT_BACK) {
            ui_go_back();
        } else if (bh >= 0 && fm_hit(x, y) == (int)bh) {
            struct ui_fmr_stats st;
            ui_srv_fmr_get(&st);
            if (bh == 0) {
                (void)ui_srv_fmr_seek(-1);
            } else if (bh == 1) {
                int rc = ui_srv_fmr_set_power(st.powered ? 0 : 1);
                if (rc != 0) ui_show_toast("FM init failed");
            } else if (bh == 2) {
                (void)ui_srv_fmr_seek(1);
            } else if (bh == 3) {
                (void)ui_srv_fmr_set_band(st.band ? 0U : 1U);
            } else if (bh == 4) {
                (void)ui_srv_fmr_set_mute(st.muted ? 0 : 1);
            } else if (bh == 5) {
                (void)ui_srv_fmr_set_speaker(st.speaker ? 0 : 1);
            } else if (bh == 14) {
                s_fm_presets[s_fm_psel] = st.freq_10khz;
                ui_show_toast("Preset saved");
            } else if (bh >= 10 && bh < 14) {
                s_fm_psel = (uint8_t)(bh - 10);
                (void)ui_srv_fmr_set_freq(s_fm_presets[s_fm_psel]);
            }
            ui_request_render();
        } else if (ah != UI_ACT_HIT_NONE || bh >= 0) {
            ui_request_render();
        }
        return 1;
    }
    return 0;
}

static const struct ui_screen_ops s_fm_ops = {
    "FM Radio", fm_on_enter, fm_on_reset, fm_on_render,
    fm_on_input, NULL, NULL, NULL, NULL
};

const struct ui_app_manifest g_app_fmradio = {
    .id            = "org.catfishos.fmradio",
    .label         = "FM Radio",
    .category      = UI_APP_CAT_UTILITY,
    .icon          = &g_ic_app_fmradio,
    .ops           = &s_fm_ops,
    .widgets       = NULL,
    .widget_count  = 0U
};
