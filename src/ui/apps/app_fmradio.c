/*
 * app_fmradio.c - CyanogenMod 13.0 FM Radio (#607D8B / #455A64).
 * Top-level app: NO back arrow (show_up = 0). Supports touch/drag tuning dial.
 */
#include "ui_kit.h"

#define FMR_DIAL_Y   (UI_BODY_Y + 90)
#define FMR_DIAL_H   32
#define FMR_BTNS_Y   (FMR_DIAL_Y + 54)
#define FMR_VOL_Y    (FMR_BTNS_Y + 34)

static struct ui_abi_fmr_state s_fmr;
static uint8_t s_vol_drag;
static uint8_t s_dial_drag;

static void fm_refresh(void) {
    (void)ui_srv_ctl(UI_CTL_FMR_GET_STATE, &s_fmr, sizeof(s_fmr));
}

static void fm_enter(int32_t arg) {
    (void)arg;
    s_vol_drag = 0U;
    s_dial_drag = 0U;
    fm_refresh();
}

static void fm_leave(void) {
    s_vol_drag = 0U;
    s_dial_drag = 0U;
}

static void fm_tick(void) {
    fm_refresh();
    ui_srv_invalidate_band(UI_BODY_Y, UI_H);
}

static uint32_t dial_hit_freq(int16_t px) {
    int32_t rel = (int32_t)px - 16;
    int32_t span = UI_W - 32;
    if (rel < 0) rel = 0;
    if (rel > span) rel = span;
    /* Map 0..span -> 8750..10800 in 100 kHz steps (10 units). */
    uint32_t steps = ((uint32_t)rel * 205U + (uint32_t)(span / 2)) / (uint32_t)span;
    uint32_t freq = 8750U + steps * 10U;
    if (freq > 10800U) freq = 10800U;
    return freq;
}

static void fm_draw(struct gfx_ctx *ctx) {
    gfx_fill_rect(ctx, 0, UI_BODY_Y, UI_W, UI_BODY_H, CM_BG_500);
    ui_kit_draw_appbar(ctx, CM_BG_700, CM_BG_500, "FM Radio", 0, NULL);

    uint32_t mhz = s_fmr.freq_10khz / 100U;
    uint32_t dec = (s_fmr.freq_10khz % 100U) / 10U;
    char fbuf[16];
    struct ui_strbuf sb;
    ui_sb_init(&sb, fbuf, sizeof(fbuf));
    ui_sb_u32(&sb, mhz);
    ui_sb_putc(&sb, '.');
    ui_sb_putc(&sb, (char)('0' + dec));

    int16_t fw = gfx_measure_text(&g_font_clock, fbuf);
    gfx_draw_text(ctx, (int16_t)((UI_W - fw) / 2 - 14), UI_BODY_Y + 14,
                  &g_font_clock, fbuf, CM_WHITE);
    gfx_draw_text(ctx, (int16_t)((UI_W + fw) / 2 - 10), UI_BODY_Y + 42,
                  &g_font_bd, "MHz", CM_BG_100);

    const char *st_s = !s_fmr.available ? "Disabled" :
                       (!s_fmr.hw_present ? "No FM hardware" :
                        (s_fmr.powered ? "Playing" : "Powered off"));
    int16_t sw = gfx_measure_text(&g_font_sm, st_s);
    gfx_draw_text(ctx, (int16_t)((UI_W - sw) / 2), UI_BODY_Y + 72,
                  &g_font_sm, st_s, CM_BG_100);

    /* Interactive horizontal tuning dial (87.5 .. 108.0 MHz). */
    gfx_fill_rect(ctx, 0, FMR_DIAL_Y, UI_W, FMR_DIAL_H, CM_BG_700);
    for (int i = 0; i <= 20; i++) {
        int16_t tx = (int16_t)(16 + (i * (UI_W - 32)) / 20);
        int16_t th = (i % 5 == 0) ? 16 : 9;
        gfx_fill_rect(ctx, tx, (int16_t)(FMR_DIAL_Y + FMR_DIAL_H - th), 1, th, CM_BG_100);
    }
    int32_t f_clamped = (int32_t)s_fmr.freq_10khz;
    if (f_clamped < 8750) f_clamped = 8750;
    if (f_clamped > 10800) f_clamped = 10800;
    int16_t needle = (int16_t)(16 + ((f_clamped - 8750) * (UI_W - 32)) / 2050);
    gfx_fill_rect(ctx, (int16_t)(needle - 1), FMR_DIAL_Y, 3, FMR_DIAL_H, CM_CLK_ACCENT);

    gfx_draw_text(ctx, 14, (int16_t)(FMR_DIAL_Y + 38), &g_font_sm, "RSSI", CM_BG_100);
    ui_kit_draw_progress(ctx, 50, (int16_t)(FMR_DIAL_Y + 42), UI_W - 64, 4,
                         s_fmr.rssi, 255U, CM_BG_700, CM_TEAL_A400);

    for (int i = 0; i < 4; i++) {
        int16_t bx = (int16_t)(12 + i * 56);
        if (i == 0 || i == 3) {
            ui_kit_draw_flat_btn(ctx, bx, FMR_BTNS_Y, 48, 28, "", CM_BG_700, CM_WHITE, 0, 1);
            const struct gfx_icon_a4 *ic = (i == 0) ? &g_ic_prev : &g_ic_next;
            gfx_blit_a4(ctx, (int16_t)(bx + (48 - ic->w) / 2),
                        (int16_t)(FMR_BTNS_Y + (28 - ic->h) / 2), ic, CM_WHITE);
        } else {
            ui_kit_draw_flat_btn(ctx, bx, FMR_BTNS_Y, 48, 28,
                                 (i == 1) ? "-0.1" : "+0.1",
                                 CM_BG_700, CM_WHITE, 0, 1);
        }
    }

    gfx_draw_text(ctx, 14, (int16_t)(FMR_VOL_Y + 4), &g_font_sm, "Volume", CM_BG_100);
    ui_kit_draw_seekbar(ctx, 64, FMR_VOL_Y, 116, s_fmr.volume, 0U, 100U,
                        CM_BG_700, CM_WHITE, CM_WHITE);
    ui_kit_draw_switch(ctx, UI_W - 44, (int16_t)(FMR_VOL_Y + 2), s_fmr.muted, 1);

    ui_kit_draw_fab(ctx, UI_W / 2, 290, 21,
                    s_fmr.powered ? CM_CLK_ACCENT : CM_TEAL_500,
                    &g_ic_power, NULL, CM_WHITE, 0);
}

static int fm_touch(int ev, int16_t x, int16_t y) {
    if (ev == UI_EV_DOWN && ui_pt_in(x, y, 0, FMR_DIAL_Y, UI_W, FMR_DIAL_H)) {
        s_dial_drag = 1U;
        uint32_t nf = dial_hit_freq(x);
        if (ui_srv_ctl(UI_CTL_FMR_SET_FREQ, (void *)(uintptr_t)nf, 0U) == 0) {
            s_fmr.freq_10khz = nf;
        }
        ui_srv_invalidate_band(UI_BODY_Y, FMR_DIAL_Y + FMR_DIAL_H);
        return 1;
    }
    if (ev == UI_EV_MOVE && s_dial_drag) {
        uint32_t nf = dial_hit_freq(x);
        if (ui_srv_ctl(UI_CTL_FMR_SET_FREQ, (void *)(uintptr_t)nf, 0U) == 0) {
            s_fmr.freq_10khz = nf;
        }
        ui_srv_invalidate_band(UI_BODY_Y, FMR_DIAL_Y + FMR_DIAL_H);
        return 1;
    }
    if (ev == UI_EV_DOWN && ui_pt_in(x, y, 60, FMR_VOL_Y, 124, 28)) {
        s_vol_drag = 1U;
        uint32_t v = ui_kit_seekbar_hit(x, 64, 116, 0U, 100U);
        if (ui_srv_ctl(UI_CTL_FMR_SET_VOL, (void *)(uintptr_t)v, 0U) == 0) {
            s_fmr.volume = (uint8_t)v;
        }
        ui_srv_invalidate_band(FMR_VOL_Y, (int16_t)(FMR_VOL_Y + 30));
        return 1;
    }
    if (ev == UI_EV_MOVE && s_vol_drag) {
        uint32_t v = ui_kit_seekbar_hit(x, 64, 116, 0U, 100U);
        if (ui_srv_ctl(UI_CTL_FMR_SET_VOL, (void *)(uintptr_t)v, 0U) == 0) {
            s_fmr.volume = (uint8_t)v;
        }
        ui_srv_invalidate_band(FMR_VOL_Y, (int16_t)(FMR_VOL_Y + 30));
        return 1;
    }
    if (ev == UI_EV_UP) {
        if (s_dial_drag) {
            s_dial_drag = 0U;
            return 1;
        }
        if (s_vol_drag) {
            s_vol_drag = 0U;
            return 1;
        }
        if (!ui_srv_gesture_is_tap()) {
            return 0;
        }
        for (int i = 0; i < 4; i++) {
            if (ui_pt_in(x, y, (int16_t)(12 + i * 56), FMR_BTNS_Y, 48, 30)) {
                int rc;
                if (i == 0 || i == 3) {
                    rc = ui_srv_ctl(UI_CTL_FMR_SEEK, (void *)(uintptr_t)(i == 3 ? 1U : 0U), 0U);
                } else {
                    int32_t cur_f = (s_fmr.freq_10khz >= 8750U) ? (int32_t)s_fmr.freq_10khz : 8750;
                    int32_t nf = cur_f + ((i == 2) ? 10 : -10);
                    if (nf < 8750) nf = 10800;
                    if (nf > 10800) nf = 8750;
                    rc = ui_srv_ctl(UI_CTL_FMR_SET_FREQ, (void *)(uintptr_t)nf, 0U);
                }
                if (rc != 0) ui_srv_toast("FM error");
                fm_tick();
                return 1;
            }
        }
        if (ui_pt_in(x, y, UI_W - 50, FMR_VOL_Y, 46, 28)) {
            uint32_t nm = s_fmr.muted ? 0U : 1U;
            if (ui_srv_ctl(UI_CTL_FMR_SET_MUTE, (void *)(uintptr_t)nm, 0U) != 0) {
                ui_srv_toast("FM error");
            }
            fm_tick();
            return 1;
        }
        if (ui_pt_in(x, y, UI_W / 2 - 26, 260, 52, 52)) {
            int rc = ui_srv_ctl(UI_CTL_FMR_SET_POWER,
                                (void *)(uintptr_t)(s_fmr.powered ? 0U : 1U), 0U);
            if (rc != 0) ui_srv_toast("FM unavailable");
            fm_tick();
            return 1;
        }
    }
    return 0;
}

const struct ui_app_desc g_app_fmradio = {
    .id          = UI_SCR_FMRADIO,
    .name        = "FM Radio",
    .icon        = &g_ic_app_fmradio,
    .in_launcher = 1U,
    .dock_slot   = 3,
    .on_enter    = fm_enter,
    .on_leave    = fm_leave,
    .on_tick_1s  = fm_tick,
    .on_anim     = NULL,
    .on_draw     = fm_draw,
    .on_touch    = fm_touch,
    .on_back     = NULL,
};
