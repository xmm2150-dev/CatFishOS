/*
 * sys_lock.c - CatFishOS SystemUI AOSP 2.3 Gingerbread SlidingTab Lockscreen.
 *
 * Visual layout matching AOSP keyguard_screen_tab_unlock:
 *   - Top-right platform tag, left-aligned big HH:MM + :SS clock and status;
 *   - Bottom dual SlidingTab pills: left green/accent Unlock tab (drag right
 *     to unlock), right silver Theme/Sound toggle tab (drag left to toggle).
 */

#include "ui_priv.h"
#include "ui_kit.h"

#include <stddef.h>

#define LOCK_TAB_CY      244
#define LOCK_TAB_R       24
#define LOCK_KNOB_R      18
#define LOCK_LEFT_CX     36
#define LOCK_RIGHT_CX    204
#define LOCK_MAX_SLIDE   152

static int16_t s_lock_l_x;
static int16_t s_lock_r_x;
static uint8_t s_lock_drag; /* 0=none, 1=left(unlock), 2=right(toggle) */
static int16_t s_lock_down_x;

static void lock_on_enter(void) {
    s_lock_l_x = 0;
    s_lock_r_x = 0;
    s_lock_drag = 0U;
}

static void lock_draw_tab_pill(struct gfx_ctx *ctx, int16_t knob_cx, int is_left,
                               uint16_t knob_col, const struct gfx_icon_a4 *ic,
                               uint16_t ic_col, int active) {
    int16_t pill_x = is_left ? -LOCK_TAB_R : (int16_t)(knob_cx - LOCK_TAB_R);
    int16_t pill_w = is_left ? (int16_t)(knob_cx + 2 * LOCK_TAB_R)
                             : (int16_t)(UI_W - knob_cx + 2 * LOCK_TAB_R);
    int16_t py = (int16_t)(LOCK_TAB_CY - LOCK_TAB_R);

    gfx_fill_round_rect(ctx, pill_x, py, pill_w, LOCK_TAB_R * 2, LOCK_TAB_R,
                        GFX_RGB(0x1E, 0x20, 0x24), active ? 14 : 12);
    gfx_round_rect_outline(ctx, pill_x, py, pill_w, LOCK_TAB_R * 2, LOCK_TAB_R,
                           active ? knob_col : GFX_RGB(0x46, 0x4A, 0x52));

    /* Circular Gingerbread dial knob */
    gfx_fill_circle(ctx, knob_cx, LOCK_TAB_CY, (int16_t)(LOCK_KNOB_R + 1),
                    GFX_RGB(0x10, 0x10, 0x10));
    gfx_fill_circle(ctx, knob_cx, LOCK_TAB_CY, LOCK_KNOB_R, knob_col);
    if (ic != NULL) {
        gfx_blit_a4(ctx, (int16_t)(knob_cx - (int16_t)ic->w / 2),
                    (int16_t)(LOCK_TAB_CY - (int16_t)ic->h / 2), ic, ic_col);
    }

    /* Small directional chevron next to knob */
    int16_t ax = is_left ? (int16_t)(knob_cx + LOCK_KNOB_R + 4)
                         : (int16_t)(knob_cx - LOCK_KNOB_R - 5);
    int16_t dx = is_left ? 3 : -3;
    gfx_draw_line(ctx, ax, (int16_t)(LOCK_TAB_CY - 3),
                  (int16_t)(ax + dx), LOCK_TAB_CY, GFX_RGB(0xAA, 0xAA, 0xAA), 1);
    gfx_draw_line(ctx, (int16_t)(ax + dx), LOCK_TAB_CY,
                  ax, (int16_t)(LOCK_TAB_CY + 3), GFX_RGB(0xAA, 0xAA, 0xAA), 1);
}

static void lock_on_render(struct gfx_ctx *ctx, int16_t ox, int16_t oy) {
    (void)ox;
    (void)oy;
    ui_draw_wallpaper_band_to(ctx, UI_STATUSBAR_H, UI_H);
    gfx_fill_rect_a4(ctx, 0, UI_STATUSBAR_H, UI_W, (int16_t)(UI_H - UI_STATUSBAR_H),
                     GFX_RGB(0x04, 0x05, 0x08), 4);

    /* Top-right carrier/OS tag (AOSP 2.3 style) */
    int16_t ow = gfx_measure_text(&g_font_ui_sm, "CatFishOS");
    gfx_draw_text_shadow(ctx, (int16_t)(UI_W - 10 - ow), 28, &g_font_ui_sm,
                         "CatFishOS", GFX_RGB(0xEE, 0xEE, 0xEE), GFX_RGB(0, 0, 0));

    /* Left-aligned big Gingerbread clock + seconds */
    uint16_t yr = 2026U;
    uint8_t mo = 12U, dy = 16U, wd = 3U, bh = 0U, bm = 0U, bs = 0U;
    ui_srv_get_datetime(&yr, &mo, &dy, &wd, &bh, &bm, &bs);
    uint32_t hh = bh, mm = bm, ss = bs;
    char hm[8];
    size_t pos = 0U;
    ui_fmt_2d(hm, sizeof(hm), &pos, hh);
    ui_fmt_ch(hm, sizeof(hm), &pos, ':');
    ui_fmt_2d(hm, sizeof(hm), &pos, mm);
    gfx_draw_text_2x_shadow(ctx, 16, 46, &g_font_ui_xl, hm,
                            GFX_RGB(0xFF, 0xFF, 0xFF), GFX_RGB(0, 0, 0));

    int16_t hmw = (int16_t)(gfx_measure_text(&g_font_ui_xl, hm) * 2);
    char sb[6];
    pos = 0U;
    ui_fmt_ch(sb, sizeof(sb), &pos, ':');
    ui_fmt_2d(sb, sizeof(sb), &pos, ss);
    gfx_draw_text_shadow(ctx, (int16_t)(16 + hmw + 8), 75, &g_font_ui_md,
                         sb, GFX_RGB(0xDD, 0xE2, 0xE8), GFX_RGB(0, 0, 0));

    char dbuf[28];
    ui_srv_fmt_date(dbuf, sizeof(dbuf), yr, mo, dy, wd);
    gfx_draw_text_shadow(ctx, 18, 102, &g_font_ui_md, dbuf,
                         GFX_RGB(0xF2, 0xF2, 0xF2), GFX_RGB(0, 0, 0));

    gfx_draw_text_shadow(ctx, 18, 122, &g_font_ui_sm, ui_srv_device_model(),
                         GFX_RGB(0xC2, 0xC8, 0xD0), GFX_RGB(0, 0, 0));

    struct ui_sys_stats st;
    ui_srv_get_stats(&st);
    char sbuf[32];
    pos = 0U;
    if (st.charging && st.battery_valid) {
        ui_fmt_str(sbuf, sizeof(sbuf), &pos, "Charging (");
        ui_fmt_u32(sbuf, sizeof(sbuf), &pos, st.battery_pct);
        ui_fmt_str(sbuf, sizeof(sbuf), &pos, "%)");
    } else if (st.charging) {
        ui_fmt_str(sbuf, sizeof(sbuf), &pos, "Charging");
    } else if (st.charge_full) {
        ui_fmt_str(sbuf, sizeof(sbuf), &pos, "Charged");
        if (st.battery_valid) {
            ui_fmt_str(sbuf, sizeof(sbuf), &pos, " (");
            ui_fmt_u32(sbuf, sizeof(sbuf), &pos, st.battery_pct);
            ui_fmt_str(sbuf, sizeof(sbuf), &pos, "%)");
        }
    } else if (st.battery_valid) {
        ui_fmt_str(sbuf, sizeof(sbuf), &pos, "Battery (");
        ui_fmt_u32(sbuf, sizeof(sbuf), &pos, st.battery_pct);
        ui_fmt_str(sbuf, sizeof(sbuf), &pos, "%)");
    } else {
        ui_fmt_str(sbuf, sizeof(sbuf), &pos, st.battery_ok ? "Battery --%" : "No Battery");
    }
    uint16_t scol = st.charging ? ui_theme_cur()->accent
                  : ((st.battery_valid && st.battery_pct <= 15U) ? GFX_RGB(0xE0, 0x40, 0x30)
                                                                 : GFX_RGB(0xE0, 0xE4, 0xE8));
    ui_draw_centered_text(ctx, UI_W / 2, 290, &g_font_ui_md, sbuf,
                          scol, GFX_RGB(0, 0, 0));

    /* AOSP 2.3 Gingerbread dual SlidingTabs */
    uint16_t unlock_col = (ui_theme_id_cur() == UI_THEME_HOLO)
                        ? GFX_RGB(0x33, 0xB5, 0xE5) : GFX_RGB(0x99, 0xCC, 0x00);
    if (s_lock_drag != 2U) {
        lock_draw_tab_pill(ctx, (int16_t)(LOCK_LEFT_CX + s_lock_l_x), 1,
                           unlock_col, &g_ic_lock_padlock,
                           GFX_RGB(0x10, 0x10, 0x10), s_lock_drag == 1U);
    }
    if (s_lock_drag != 1U) {
        lock_draw_tab_pill(ctx, (int16_t)(LOCK_RIGHT_CX - s_lock_r_x), 0,
                           GFX_RGB(0xB8, 0xB8, 0xB8), &g_ic_lock_sound,
                           GFX_RGB(0x14, 0x14, 0x14), s_lock_drag == 2U);
    }
}

static int lock_on_input(const struct ipc_msg *msg) {
    if (msg->type == IPC_MSG_TOUCH_DOWN) {
        int16_t x = (int16_t)msg->arg[0];
        int16_t y = (int16_t)msg->arg[1];
        if (y >= LOCK_TAB_CY - 30 && y <= LOCK_TAB_CY + 30) {
            if (x < 84) {
                s_lock_drag = 1U;
                s_lock_down_x = x;
                ui_request_render();
            } else if (x > UI_W - 84) {
                s_lock_drag = 2U;
                s_lock_down_x = x;
                ui_request_render();
            }
        }
        return 1;
    }
    if (msg->type == IPC_MSG_TOUCH_MOVE && s_lock_drag != 0U) {
        int16_t x = (int16_t)msg->arg[0];
        int32_t d = (s_lock_drag == 1U) ? (int32_t)(x - s_lock_down_x)
                                        : (int32_t)(s_lock_down_x - x);
        if (d < 0) {
            d = 0;
        }
        if (d > LOCK_MAX_SLIDE) {
            d = LOCK_MAX_SLIDE;
        }
        if (s_lock_drag == 1U) {
            s_lock_l_x = (int16_t)d;
        } else {
            s_lock_r_x = (int16_t)d;
        }
        ui_request_render();
        return 1;
    }
    if (msg->type == IPC_MSG_TOUCH_UP && s_lock_drag != 0U) {
        uint8_t mode = s_lock_drag;
        s_lock_drag = 0U;
        if (mode == 1U && s_lock_l_x >= 108) {
            s_lock_l_x = 0;
            ui_go_home();
        } else if (mode == 2U && s_lock_r_x >= 108) {
            s_lock_r_x = 0;
            enum ui_theme_id next = (ui_theme_id_cur() == UI_THEME_GINGERBREAD)
                                  ? UI_THEME_HOLO : UI_THEME_GINGERBREAD;
            ui_set_theme(next);
            ui_show_toast((next == UI_THEME_HOLO) ? "Theme: Holo Dark" : "Theme: Gingerbread");
        } else {
            ui_request_anim();
        }
        return 1;
    }
    return 1; /* Lockscreen swallows all other input while locked */
}

static int lock_on_anim(uint32_t now_ms) {
    (void)now_ms;
    int more = 0;
    int changed = 0;
    if (s_lock_drag != 1U && s_lock_l_x > 0) {
        s_lock_l_x = ui_spring_step(s_lock_l_x, 0, 6);
        changed = 1;
        if (s_lock_l_x > 0) {
            more = 1;
        }
    }
    if (s_lock_drag != 2U && s_lock_r_x > 0) {
        s_lock_r_x = ui_spring_step(s_lock_r_x, 0, 6);
        changed = 1;
        if (s_lock_r_x > 0) {
            more = 1;
        }
    }
    if (changed) {
        ui_request_render();
    }
    return more;
}

static void lock_on_tick_1s(void) {
    ui_request_render();
}

const struct ui_screen_ops g_ui_scr_lock = {
    "Lockscreen", lock_on_enter, NULL, lock_on_render,
    lock_on_input, NULL, lock_on_anim, lock_on_tick_1s, NULL
};
