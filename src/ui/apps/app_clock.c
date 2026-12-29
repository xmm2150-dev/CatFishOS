/*
 * app_clock.c - CyanogenMod 13.0 DeskClock (#1A237E + #DA4336 FAB).
 * Top-level app: NO back arrow in AppBar (show_up = 0).
 */
#include "ui_kit.h"

static int8_t   s_tab;
static uint8_t  s_edit_hh;
static uint8_t  s_edit_mm;
static uint8_t  s_sw_run;
static uint32_t s_sw_start_ms;
static uint32_t s_sw_acc_ms;
static uint8_t  s_tm_run;
static uint32_t s_tm_end_ms;
static uint32_t s_tm_rem_ms;
static uint32_t s_tm_set_s = 30U;

static const char *const s_tabs[3] = { "CLOCK", "STOPWATCH", "TIMER" };
static const uint32_t s_presets[4] = { 10U, 30U, 60U, 300U };
static const char *const s_preset_lbl[4] = { "10s", "30s", "1m", "5m" };

static void clock_enter(int32_t arg) {
    (void)arg;
    struct ui_abi_rtc r;
    if (ui_srv_get_rtc(&r) == 0) {
        s_edit_hh = r.hh;
        s_edit_mm = r.mm;
    }
}

static void clock_tick_1s(void) {
    if (s_tab == 0) {
        ui_srv_invalidate_band(UI_BODY_Y + UI_TABBAR_H, UI_BODY_Y + 140);
    }
}

void ui_clock_bg_tick(uint32_t now_ms) {
    if (!s_tm_run) return;
    int32_t diff = (int32_t)(s_tm_end_ms - now_ms);
    if (diff <= 0) {
        s_tm_run = 0U;
        s_tm_rem_ms = 0U;
        (void)ui_srv_ctl(UI_CTL_AUDIO_CHIME, (void *)(uintptr_t)2U, 0U);
        ui_srv_toast("Timer done");
        if (ui_srv_current_screen() == UI_SCR_CLOCK && s_tab == 2) {
            ui_srv_invalidate_band(UI_BODY_Y + UI_TABBAR_H, UI_H);
        }
    }
}

static void clock_anim(uint32_t now_ms) {
    if (s_tm_run) {
        int32_t diff = (int32_t)(s_tm_end_ms - now_ms);
        if (diff > 0) {
            ui_srv_request_frame(250U);
        }
        if (s_tab == 2) {
            ui_srv_invalidate_band(UI_BODY_Y + UI_TABBAR_H, UI_H);
        }
    }
    if (s_sw_run && s_tab == 1) {
        ui_srv_request_frame(100U);
        ui_srv_invalidate_band(UI_BODY_Y + UI_TABBAR_H, UI_H);
    }
}

static void clock_draw(struct gfx_ctx *ctx) {
    gfx_fill_rect(ctx, 0, UI_BODY_Y, UI_W, UI_BODY_H, CM_CLK_BG);
    ui_kit_draw_appbar(ctx, CM_CLK_DARK, CM_CLK_BG, "Clock", 0, NULL);
    ui_kit_draw_tabs(ctx, UI_BODY_Y, CM_CLK_BG, CM_WHITE, s_tabs, 3, s_tab);

    int16_t y0 = (int16_t)(UI_BODY_Y + UI_TABBAR_H + 6);
    struct ui_strbuf sb;

    if (s_tab == 0) {
        struct ui_abi_rtc r;
        char tbuf[10], dbuf[20];
        if (ui_srv_get_rtc(&r) == 0) {
            ui_sb_init(&sb, tbuf, sizeof(tbuf));
            ui_sb_hhmm(&sb, r.hh, r.mm);
            ui_sb_init(&sb, dbuf, sizeof(dbuf));
            ui_sb_date_short(&sb, r.wday, r.month, r.day);
        } else {
            ui_strcpy(tbuf, "--:--", sizeof(tbuf));
            ui_strcpy(dbuf, "MON, DEC 28", sizeof(dbuf));
        }
        int16_t cw = gfx_measure_text(&g_font_clock, tbuf);
        gfx_draw_text(ctx, (int16_t)((UI_W - cw) / 2), (int16_t)(y0 + 18),
                      &g_font_clock, tbuf, CM_WHITE);
        int16_t dw = gfx_measure_text(&g_font_bd, dbuf);
        gfx_draw_text(ctx, (int16_t)((UI_W - dw) / 2), (int16_t)(y0 + 76),
                      &g_font_bd, dbuf, CM_INDIGO_100);

        char hh[4], mm[4];
        ui_sb_init(&sb, hh, sizeof(hh));
        ui_sb_2d(&sb, s_edit_hh);
        ui_sb_init(&sb, mm, sizeof(mm));
        ui_sb_2d(&sb, s_edit_mm);

        ui_kit_draw_divider(ctx, 20, (int16_t)(y0 + 112), UI_W - 40, GFX_HEX(0x303F9FU));
        ui_kit_draw_flat_btn(ctx, 18, (int16_t)(y0 + 126), 24, 28, "-", GFX_HEX(0x283593U), CM_WHITE, 0, 0);
        gfx_draw_text(ctx, 50, (int16_t)(y0 + 126), &g_font_lg, hh, CM_WHITE);
        ui_kit_draw_flat_btn(ctx, 84, (int16_t)(y0 + 126), 24, 28, "+", GFX_HEX(0x283593U), CM_WHITE, 0, 0);
        gfx_draw_text(ctx, 117, (int16_t)(y0 + 125), &g_font_lg, ":", CM_WHITE);
        ui_kit_draw_flat_btn(ctx, 132, (int16_t)(y0 + 126), 24, 28, "-", GFX_HEX(0x283593U), CM_WHITE, 0, 0);
        gfx_draw_text(ctx, 164, (int16_t)(y0 + 126), &g_font_lg, mm, CM_WHITE);
        ui_kit_draw_flat_btn(ctx, 198, (int16_t)(y0 + 126), 24, 28, "+", GFX_HEX(0x283593U), CM_WHITE, 0, 0);
        ui_kit_draw_flat_btn(ctx, 64, (int16_t)(y0 + 172), 112, 32, "SET RTC TIME",
                             CM_CLK_ACCENT, CM_WHITE, 0, 1);
    } else if (s_tab == 1) {
        uint32_t ms = s_sw_acc_ms + (s_sw_run ? (ui_srv_frame_now_ms() - s_sw_start_ms) : 0U);
        uint32_t sec = ms / 1000U;
        char buf[12];
        ui_sb_init(&sb, buf, sizeof(buf));
        ui_sb_2d(&sb, sec / 60U);
        ui_sb_putc(&sb, ':');
        ui_sb_2d(&sb, sec % 60U);
        ui_sb_putc(&sb, '.');
        ui_sb_putc(&sb, (char)('0' + ((ms % 1000U) / 100U)));
        int16_t bw = gfx_measure_text(&g_font_clock, buf);
        gfx_draw_text(ctx, (int16_t)((UI_W - bw) / 2), (int16_t)(y0 + 36),
                      &g_font_clock, buf, CM_WHITE);
        ui_kit_draw_flat_btn(ctx, 20, 266, 68, 30, "RESET", GFX_HEX(0x283593U), CM_WHITE, 0, 0);
        ui_kit_draw_fab(ctx, UI_W / 2, 276, 24, CM_CLK_ACCENT,
                        s_sw_run ? &g_ic_pause : &g_ic_play, NULL, CM_WHITE, 0);
    } else {
        uint32_t rem = (s_tm_rem_ms > 0U) ? ((s_tm_rem_ms + 999U) / 1000U) : s_tm_set_s;
        if (s_tm_run) {
            int32_t diff = (int32_t)(s_tm_end_ms - ui_srv_frame_now_ms());
            rem = (diff > 0) ? (((uint32_t)diff + 999U) / 1000U) : 0U;
        }
        char buf[8];
        ui_sb_init(&sb, buf, sizeof(buf));
        ui_sb_hhmm(&sb, (uint8_t)(rem / 60U), (uint8_t)(rem % 60U));
        int16_t bw = gfx_measure_text(&g_font_clock, buf);
        gfx_draw_text(ctx, (int16_t)((UI_W - bw) / 2), (int16_t)(y0 + 36),
                      &g_font_clock, buf, CM_WHITE);

        for (int i = 0; i < 4; i++) {
            uint16_t bg = (s_tm_set_s == s_presets[i]) ? CM_TEAL_500 : GFX_HEX(0x283593U);
            ui_kit_draw_flat_btn(ctx, (int16_t)(16 + i * 53), (int16_t)(y0 + 114),
                                 49, 28, s_preset_lbl[i], bg, CM_WHITE, 0, 0);
        }
        ui_kit_draw_fab(ctx, UI_W / 2, 276, 24, CM_CLK_ACCENT,
                        s_tm_run ? &g_ic_pause : &g_ic_play, NULL, CM_WHITE, 0);
    }
}

static int clock_touch(int ev, int16_t x, int16_t y) {
    int tab = ui_kit_tabs_hit(ev, x, y, UI_BODY_Y, 3);
    if (tab >= 0) {
        s_tab = (int8_t)tab;
        if (s_sw_run && s_tab == 1) ui_srv_request_frame(100U);
        if (s_tm_run && s_tab == 2) ui_srv_request_frame(250U);
        ui_srv_invalidate_band(UI_BODY_Y, UI_H);
        return 1;
    }
    if (ev != UI_EV_UP || !ui_srv_gesture_is_tap()) {
        return 0;
    }

    int16_t y0 = (int16_t)(UI_BODY_Y + UI_TABBAR_H + 6);
    if (s_tab == 0) {
        if (ui_pt_in(x, y, 14, (int16_t)(y0 + 122), 32, 36)) s_edit_hh = (uint8_t)((s_edit_hh + 23U) % 24U);
        else if (ui_pt_in(x, y, 80, (int16_t)(y0 + 122), 32, 36)) s_edit_hh = (uint8_t)((s_edit_hh + 1U) % 24U);
        else if (ui_pt_in(x, y, 128, (int16_t)(y0 + 122), 32, 36)) s_edit_mm = (uint8_t)((s_edit_mm + 59U) % 60U);
        else if (ui_pt_in(x, y, 194, (int16_t)(y0 + 122), 32, 36)) s_edit_mm = (uint8_t)((s_edit_mm + 1U) % 60U);
        else if (ui_pt_in(x, y, 64, (int16_t)(y0 + 172), 112, 32)) {
            struct ui_abi_rtc r;
            if (ui_srv_ctl(UI_CTL_GET_RTC, &r, sizeof(r)) == 0) {
                r.hh = s_edit_hh;
                r.mm = s_edit_mm;
                r.ss = 0U;
                int rc = ui_srv_ctl(UI_CTL_SET_RTC, &r, sizeof(r));
                ui_srv_refresh_caches();
                ui_srv_toast((rc == 0) ? "RTC updated" : "RTC error");
            } else {
                ui_srv_toast("RTC error");
            }
        }
        ui_srv_invalidate_band(UI_BODY_Y, UI_H);
        return 1;
    }
    if (s_tab == 1) {
        if (ui_pt_in(x, y, 20, 266, 68, 30)) {
            s_sw_run = 0U;
            s_sw_acc_ms = 0U;
        } else if (ui_pt_in(x, y, UI_W / 2 - 28, 248, 56, 56)) {
            uint32_t now = ui_srv_now_ms();
            if (s_sw_run) {
                s_sw_acc_ms += (now - s_sw_start_ms);
                s_sw_run = 0U;
            } else {
                s_sw_start_ms = now;
                s_sw_run = 1U;
                ui_srv_request_frame(100U);
            }
        }
        ui_srv_invalidate_band(UI_BODY_Y, UI_H);
        return 1;
    }
    if (s_tab == 2) {
        for (int i = 0; i < 4; i++) {
            if (ui_pt_in(x, y, (int16_t)(16 + i * 53), (int16_t)(y0 + 114), 49, 28)) {
                s_tm_set_s = s_presets[i];
                s_tm_rem_ms = 0U;
                s_tm_run = 0U;
            }
        }
        if (ui_pt_in(x, y, UI_W / 2 - 28, 248, 56, 56)) {
            uint32_t now = ui_srv_now_ms();
            if (s_tm_run) {
                int32_t diff = (int32_t)(s_tm_end_ms - now);
                s_tm_rem_ms = (diff > 0) ? (uint32_t)diff : 0U;
                s_tm_run = 0U;
            } else {
                uint32_t dur = (s_tm_rem_ms > 0U) ? s_tm_rem_ms : (s_tm_set_s * 1000U);
                s_tm_end_ms = now + dur;
                s_tm_rem_ms = 0U;
                s_tm_run = 1U;
                ui_srv_request_frame(250U);
            }
        }
        ui_srv_invalidate_band(UI_BODY_Y, UI_H);
        return 1;
    }
    return 0;
}

const struct ui_app_desc g_app_clock = {
    .id          = UI_SCR_CLOCK,
    .name        = "Clock",
    .icon        = &g_ic_app_clock,
    .in_launcher = 1U,
    .dock_slot   = 1,
    .on_enter    = clock_enter,
    .on_leave    = NULL,
    .on_tick_1s  = clock_tick_1s,
    .on_anim     = clock_anim,
    .on_draw     = clock_draw,
    .on_touch    = clock_touch,
    .on_back     = NULL,
};
