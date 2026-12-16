/*
 * ui_shade.c - AOSP 4.2 two-stage Notification & Quick Settings pull-down shade.
 *
 * Stage 1 (`s_shade_page == 0`): Notifications (Power/Charging, USB, System)
 * Stage 2 (`s_shade_page == 1`): 3x3 AOSP Quick Settings tiles + Brightness SeekBar
 *
 * Gesture ergonomics:
 *   - Top 28 px edge pull-down opens smoothly (direction-aware >= 32 px snap).
 *   - Bottom 44 px handle drags up cleanly to close (>= 32 px up snaps shut).
 *   - Top-right header icon toggles Notifications <-> Quick Settings; pulling down
 *     on the Notifications body (>= 32 px) opens Quick Settings, pulling up on
 *     the Quick Settings tile area (>= 32 px) returns to Notifications.
 */

#include "ui_shade.h"
#include "ui_kit.h"

#include <stddef.h>

#define SHADE_MAX_Y       300
#define SHADE_GRAB_TOP_Y  UI_STATUSBAR_H
#define SHADE_HANDLE_HIT  44
#define SHADE_SNAP_DELTA  32
#define SHADE_SNAP_ZONE   90

#define SHADE_HDR_H       38
#define SHADE_NOTIF_Y     42
#define SHADE_NOTIF_H     54
#define SHADE_NOTIF_CNT   3

#define SHADE_GRID_Y      42
#define SHADE_TILE_X0     4
#define SHADE_TILE_W      114
#define SHADE_TILE_H      46
#define SHADE_TILE_GAP    4
#define SHADE_TILE_COLS   2
#define SHADE_TILE_ROWS   4
#define SHADE_SLIDER_Y    256
#define SHADE_SLIDER_X0   12
#define SHADE_SLIDER_W    216

#define SHADE_HIT_NONE    (-1)
#define SHADE_HIT_HDR_QS  9

static uint8_t s_shade_open;
static uint8_t s_shade_page; /* 0=Notifications, 1=Quick Settings */
static uint8_t s_shade_drag; /* 0=none, 1=pull, 2=slider, 3=body */
static int16_t s_shade_y;
static int16_t s_shade_tgt;
static int16_t s_shade_down_y;
static int16_t s_shade_start_y;
static int8_t  s_shade_hot = SHADE_HIT_NONE;

static int shade_hit(int16_t x, int16_t y) {
    int16_t oy = (int16_t)(s_shade_y - SHADE_MAX_Y);
    int16_t base_y = (int16_t)(UI_STATUSBAR_H + oy);
    if (x >= 198 && y >= base_y && y < base_y + SHADE_HDR_H) {
        return SHADE_HIT_HDR_QS;
    }
    if (s_shade_page == 0U) {
        int16_t ny = (int16_t)(y - (base_y + SHADE_NOTIF_Y));
        if (ny < 0 || ny >= SHADE_NOTIF_CNT * SHADE_NOTIF_H) {
            return SHADE_HIT_NONE;
        }
        return (int)(ny / SHADE_NOTIF_H);
    }
    int16_t ry = (int16_t)(y - (base_y + SHADE_GRID_Y));
    int16_t rx = (int16_t)(x - SHADE_TILE_X0);
    if (rx < 0 || ry < 0) {
        return SHADE_HIT_NONE;
    }
    int col = (int)(rx / (SHADE_TILE_W + SHADE_TILE_GAP));
    int row = (int)(ry / (SHADE_TILE_H + SHADE_TILE_GAP));
    if (col < 0 || col >= SHADE_TILE_COLS || row < 0 || row >= SHADE_TILE_ROWS) {
        return SHADE_HIT_NONE;
    }
    if ((rx % (SHADE_TILE_W + SHADE_TILE_GAP)) >= SHADE_TILE_W ||
        (ry % (SHADE_TILE_H + SHADE_TILE_GAP)) >= SHADE_TILE_H) {
        return SHADE_HIT_NONE;
    }
    return row * SHADE_TILE_COLS + col;
}

static void shade_exec_hit(int hit) {
    if (hit == SHADE_HIT_HDR_QS) {
        s_shade_page ^= 1U;
        ui_request_render();
        return;
    }
    if (s_shade_page == 0U) {
        if (hit == 0) {
            ui_settings_jump(2); /* SET_BATTERY */
        } else if (hit == 1) {
            ui_settings_jump(3); /* SET_USB */
        } else if (hit == 2) {
            ui_push_screen(UI_SCR_CONSOLE);
        }
        return;
    }
    switch (hit) {
    case 0:
        ui_settings_jump(2); /* SET_BATTERY */
        break;
    case 1: {
        uint8_t cur = ui_get_backlight();
        uint8_t next = (cur < 40U) ? 40U : ((cur < 70U) ? 70U : ((cur < 100U) ? 100U : 20U));
        ui_set_backlight_live(next, 1);
        ui_request_render();
        break;
    }
    case 2:
        ui_settings_jump(3); /* SET_USB */
        break;
    case 3:
        ui_set_theme((ui_theme_id_cur() == UI_THEME_GINGERBREAD)
                     ? UI_THEME_HOLO : UI_THEME_GINGERBREAD);
        break;
    case 4:
        ui_push_screen(UI_SCR_CONSOLE);
        break;
    case 5:
        ui_push_screen(UI_SCR_CLOCK);
        break;
    case 6:
        ui_open_lockscreen();
        break;
    case 7:
        ui_shade_reset();
        ui_srv_sleep_display();
        break;
    default:
        break;
    }
}

void ui_shade_reset(void) {
    s_shade_open = 0U;
    s_shade_page = 0U;
    s_shade_drag = 0U;
    s_shade_y = 0;
    s_shade_tgt = 0;
    s_shade_hot = SHADE_HIT_NONE;
}

int ui_shade_is_open(void) {
    return (s_shade_open || s_shade_y > 0) ? 1 : 0;
}

int ui_shade_is_active(void) {
    return (s_shade_drag != 1U && s_shade_drag != 2U && s_shade_y != s_shade_tgt) ? 1 : 0;
}

int ui_shade_is_opaque(int is_home) {
    return (!is_home && s_shade_y >= SHADE_MAX_Y) ? 1 : 0;
}

void ui_shade_close(int animate) {
    if (animate) {
        s_shade_open = 0U;
        s_shade_tgt = 0;
        s_shade_drag = 0U;
        s_shade_hot = SHADE_HIT_NONE;
    } else {
        ui_shade_reset();
    }
}

int ui_shade_handle_input(const struct ipc_msg *msg) {
    if (msg->type == IPC_MSG_TOUCH_DOWN) {
        int16_t x = (int16_t)msg->arg[0];
        int16_t y = (int16_t)msg->arg[1];
        if (!s_shade_open && s_shade_y == 0) {
            if (y < SHADE_GRAB_TOP_Y) {
                s_shade_page = 0U;
                s_shade_drag = 1U;
                s_shade_down_y = y;
                s_shade_start_y = 0;
                s_shade_y = y;
                s_shade_tgt = y;
                ui_request_render();
                return 1;
            }
            return 0;
        }
        int16_t bot = (int16_t)(UI_STATUSBAR_H + s_shade_y);
        if (y >= bot) {
            ui_shade_close(1);
            ui_request_anim();
            return 1;
        }
        if (s_shade_page == 1U) {
            int16_t oy = (int16_t)(s_shade_y - SHADE_MAX_Y);
            int16_t sy = (int16_t)(UI_STATUSBAR_H + oy + SHADE_SLIDER_Y);
            if (y >= sy - 10 && y <= sy + 18 && x >= 4 && x <= UI_W - 4) {
                s_shade_drag = 2U;
                ui_set_backlight_live(ui_slider_pct_from_x(x, SHADE_SLIDER_X0, SHADE_SLIDER_W), 0);
                ui_request_render();
                return 1;
            }
        }
        if (y >= bot - ((s_shade_page == 0U) ? SHADE_HANDLE_HIT : 26)) {
            s_shade_drag = 1U;
            s_shade_down_y = y;
            s_shade_start_y = s_shade_y;
            return 1;
        }
        s_shade_drag = 3U;
        s_shade_down_y = y;
        s_shade_hot = (int8_t)shade_hit(x, y);
        if (s_shade_hot >= 0) {
            ui_request_render();
        }
        return 1;
    }

    if (msg->type == IPC_MSG_TOUCH_MOVE && s_shade_drag != 0U) {
        int16_t x = (int16_t)msg->arg[0];
        int16_t y = (int16_t)msg->arg[1];
        if (s_shade_drag == 2U) {
            ui_set_backlight_live(ui_slider_pct_from_x(x, SHADE_SLIDER_X0, SHADE_SLIDER_W), 0);
            ui_request_render();
            return 1;
        }
        if (s_shade_drag == 3U) {
            int16_t dy = (int16_t)(y - s_shade_down_y);
            if (ui_abs16(dy) > UI_DRAG_SLOP && s_shade_hot != SHADE_HIT_NONE) {
                s_shade_hot = SHADE_HIT_NONE;
                ui_request_render();
            }
            if (s_shade_page == 0U && dy >= SHADE_SNAP_DELTA) {
                s_shade_page = 1U;
                s_shade_drag = 0U;
                s_shade_hot = SHADE_HIT_NONE;
                ui_request_render();
            } else if (s_shade_page == 1U && dy <= -SHADE_SNAP_DELTA) {
                s_shade_page = 0U;
                s_shade_drag = 0U;
                s_shade_hot = SHADE_HIT_NONE;
                ui_request_render();
            }
            return 1;
        }
        int32_t ny = (int32_t)s_shade_start_y + (y - s_shade_down_y);
        if (ny < 0) {
            ny = 0;
        }
        if (ny > SHADE_MAX_Y) {
            ny = SHADE_MAX_Y;
        }
        s_shade_y = (int16_t)ny;
        s_shade_tgt = s_shade_y;
        ui_request_render();
        return 1;
    }

    if (msg->type == IPC_MSG_TOUCH_UP && (s_shade_drag != 0U || s_shade_open)) {
        int16_t x = (int16_t)msg->arg[0];
        int16_t y = (int16_t)msg->arg[1];
        uint8_t drag = s_shade_drag;
        int8_t hot = s_shade_hot;
        s_shade_drag = 0U;
        s_shade_hot = SHADE_HIT_NONE;

        if (drag == 2U) {
            ui_set_backlight_live(ui_slider_pct_from_x(x, SHADE_SLIDER_X0, SHADE_SLIDER_W), 1);
            ui_request_render();
            return 1;
        }
        if (drag == 1U) {
            int32_t delta = (int32_t)s_shade_y - (int32_t)s_shade_start_y;
            int open_it;
            if (s_shade_start_y < (SHADE_MAX_Y / 2)) {
                open_it = (delta >= SHADE_SNAP_DELTA || s_shade_y >= SHADE_SNAP_ZONE);
            } else {
                open_it = !(delta <= -SHADE_SNAP_DELTA || s_shade_y <= SHADE_MAX_Y - SHADE_SNAP_ZONE);
            }
            if (open_it) {
                s_shade_open = 1U;
                s_shade_tgt = SHADE_MAX_Y;
            } else {
                s_shade_open = 0U;
                s_shade_tgt = 0;
            }
            ui_request_anim();
            return 1;
        }
        if (hot >= 0 && shade_hit(x, y) == (int)hot) {
            shade_exec_hit((int)hot);
        } else if (hot >= 0) {
            ui_request_render();
        }
        return 1;
    }
    return s_shade_open ? 1 : 0;
}

int ui_shade_anim(void) {
    if (s_shade_drag != 1U && s_shade_y != s_shade_tgt) {
        s_shade_y = ui_spring_step(s_shade_y, s_shade_tgt, 6);
        if (s_shade_y == s_shade_tgt) {
            if (s_shade_y == 0) {
                s_shade_page = 0U;
            }
            return 0;
        }
        return 1;
    }
    return 0;
}

static void draw_notif_row(struct gfx_ctx *ctx, int16_t y, const struct gfx_icon_a4 *ic,
                           uint16_t ic_col, const char *title, const char *sub,
                           int hot, int translucent) {
    const struct ui_theme *t = ui_theme_cur();
    uint16_t row_bg = hot ? GFX_RGB(0x18, 0x22, 0x28) : GFX_RGB(0x0B, 0x0B, 0x0B);
    if (translucent) {
        gfx_fill_rect_a4(ctx, 0, y, UI_W, SHADE_NOTIF_H - 1, row_bg, hot ? 12U : 10U);
        gfx_fill_rect_a4(ctx, 6, (int16_t)(y + 7), 40, 40, GFX_RGB(0x16, 0x16, 0x16), 11U);
    } else {
        gfx_fill_rect(ctx, 0, y, UI_W, SHADE_NOTIF_H - 1, row_bg);
        gfx_fill_rect(ctx, 6, (int16_t)(y + 7), 40, 40, GFX_RGB(0x16, 0x16, 0x16));
    }
    gfx_blit_a4(ctx, 16, (int16_t)(y + 17), ic, ic_col);
    gfx_draw_text(ctx, 54, (int16_t)(y + 10), &g_font_ui_bd, title,
                  GFX_RGB(0xF0, 0xF0, 0xF0));
    gfx_draw_text(ctx, 54, (int16_t)(y + 28), &g_font_ui_sm, sub,
                  GFX_RGB(0x90, 0x90, 0x90));
    gfx_fill_rect(ctx, 0, (int16_t)(y + SHADE_NOTIF_H - 1), UI_W, 1,
                  hot ? t->accent : GFX_RGB(0x1C, 0x1C, 0x1C));
}

static void render_notifications(struct gfx_ctx *ctx, int16_t base_y,
                                 const struct ui_sys_stats *st, int translucent) {
    const struct ui_theme *t = ui_theme_cur();
    size_t pos;

    char p_tit[28], p_sub[36];
    pos = 0U;
    if (st->charging) {
        ui_fmt_str(p_tit, sizeof(p_tit), &pos, "Charging");
        if (st->battery_valid) {
            ui_fmt_str(p_tit, sizeof(p_tit), &pos, " (");
            ui_fmt_u32(p_tit, sizeof(p_tit), &pos, st->battery_pct);
            ui_fmt_str(p_tit, sizeof(p_tit), &pos, "%)");
        }
    } else if (st->charge_full) {
        ui_fmt_str(p_tit, sizeof(p_tit), &pos, "Charged (100%)");
    } else if (st->battery_valid) {
        ui_fmt_str(p_tit, sizeof(p_tit), &pos, "Battery ");
        ui_fmt_u32(p_tit, sizeof(p_tit), &pos, st->battery_pct);
        ui_fmt_ch(p_tit, sizeof(p_tit), &pos, '%');
    } else {
        ui_fmt_str(p_tit, sizeof(p_tit), &pos,
                   st->battery_ok ? "Battery --%" : "No battery");
    }

    pos = 0U;
    if (st->battery_valid) {
        ui_fmt_u32(p_sub, sizeof(p_sub), &pos, st->battery_mv);
        ui_fmt_str(p_sub, sizeof(p_sub), &pos, " mV | ");
        ui_fmt_str(p_sub, sizeof(p_sub), &pos, st->charging ? "USB Charger" : "Discharging");
    } else {
        ui_fmt_str(p_sub, sizeof(p_sub), &pos, "Tap for Battery settings");
    }

    uint16_t bat_col = st->charging ? GFX_RGB(0x99, 0xCC, 0x00)
                     : (st->battery_ok ? t->accent : GFX_RGB(0x88, 0x88, 0x88));
    draw_notif_row(ctx, (int16_t)(base_y + SHADE_NOTIF_Y),
                   &g_ic_set_battery, bat_col, p_tit, p_sub, s_shade_hot == 0, translucent);

    const char *u_tit = st->usb_cfg ? "USB connected" : "USB disconnected";
    const char *u_sub = st->usb_cfg ? "USB data & power active"
                                    : "Connect USB cable";
    draw_notif_row(ctx, (int16_t)(base_y + SHADE_NOTIF_Y + SHADE_NOTIF_H),
                   &g_ic_set_usb, st->usb_cfg ? t->accent : GFX_RGB(0x88, 0x88, 0x88),
                   u_tit, u_sub, s_shade_hot == 1, translucent);

    char s_sub[36];
    pos = 0U;
    ui_fmt_u32(s_sub, sizeof(s_sub), &pos, st->mm_free_bytes >> 20);
    ui_fmt_str(s_sub, sizeof(s_sub), &pos, " MB free | up ");
    ui_fmt_u32(s_sub, sizeof(s_sub), &pos, st->uptime_ms / 1000U);
    ui_fmt_ch(s_sub, sizeof(s_sub), &pos, 's');
    draw_notif_row(ctx, (int16_t)(base_y + SHADE_NOTIF_Y + 2 * SHADE_NOTIF_H),
                   &g_ic_qs_console, t->accent, "CatFishOS running", s_sub,
                   s_shade_hot == 2, translucent);

    if (translucent) {
        gfx_draw_text_shadow(ctx, 18, (int16_t)(base_y + 236), &g_font_ui_sm,
                             "Pull down or tap icon for Quick Settings",
                             GFX_RGB(0x90, 0x90, 0x90), GFX_RGB(0x00, 0x00, 0x00));
    } else {
        ui_draw_centered_text(ctx, UI_W / 2, (int16_t)(base_y + 236), &g_font_ui_sm,
                              "Pull down or tap icon for Quick Settings",
                              GFX_RGB(0x68, 0x68, 0x68), GFX_RGB(0x00, 0x00, 0x00));
    }
}

static void render_quick_settings(struct gfx_ctx *ctx, int16_t base_y,
                                  const struct ui_sys_stats *st, int translucent) {
    uint8_t bl = ui_get_backlight();
    char bl_lbl[12], bat_lbl[12];
    size_t pos = 0U;
    ui_fmt_str(bl_lbl, sizeof(bl_lbl), &pos, "BL ");
    ui_fmt_u32(bl_lbl, sizeof(bl_lbl), &pos, bl);
    ui_fmt_ch(bl_lbl, sizeof(bl_lbl), &pos, '%');

    pos = 0U;
    if (!st->battery_ok) {
        ui_fmt_str(bat_lbl, sizeof(bat_lbl), &pos, "NO BAT");
    } else if (st->battery_valid) {
        ui_fmt_u32(bat_lbl, sizeof(bat_lbl), &pos, st->battery_pct);
        ui_fmt_str(bat_lbl, sizeof(bat_lbl), &pos, st->charging ? "% CHG" : "% BAT");
    } else {
        ui_fmt_str(bat_lbl, sizeof(bat_lbl), &pos, st->charging ? "CHARGING" : "BATTERY");
    }

    struct {
        const struct gfx_icon_a4 *ic;
        const char               *lbl;
        uint8_t                   active;
    } tiles[8] = {
        { &g_ic_set_battery,   bat_lbl, (uint8_t)((st->charging || st->battery_ok) ? 1U : 0U) },
        { &g_ic_qs_brightness, bl_lbl,  1U },
        { &g_ic_set_usb,       st->usb_cfg ? "USB ON" : "USB OFF", st->usb_cfg },
        { &g_ic_set_display,   (ui_theme_id_cur() == UI_THEME_HOLO) ? "HOLO DARK" : "GB DARK",
                               (uint8_t)(ui_theme_id_cur() == UI_THEME_HOLO) },
        { &g_ic_qs_console,    "CONSOLE", 0U },
        { &g_ic_set_time,      "CLOCK",   0U },
        { &g_ic_qs_lock,       "LOCK",    0U },
        { &g_ic_qs_power,      "SLEEP",   0U },
    };

    for (int i = 0; i < 8; i++) {
        int row = i / SHADE_TILE_COLS;
        int col = i % SHADE_TILE_COLS;
        int16_t tx = (int16_t)(SHADE_TILE_X0 + col * (SHADE_TILE_W + SHADE_TILE_GAP));
        int16_t ty = (int16_t)(base_y + SHADE_GRID_Y + row * (SHADE_TILE_H + SHADE_TILE_GAP));
        ui_kit_draw_tile(ctx, tx, ty, SHADE_TILE_W, SHADE_TILE_H,
                         tiles[i].ic, tiles[i].lbl, tiles[i].active, s_shade_hot == i);
    }

    if (translucent) {
        gfx_fill_rect_a4(ctx, 4, (int16_t)(base_y + 244), UI_W - 8, 36,
                         GFX_RGB(0x10, 0x10, 0x10), 11U);
    } else {
        gfx_fill_rect(ctx, 4, (int16_t)(base_y + 244), UI_W - 8, 36, GFX_RGB(0x10, 0x10, 0x10));
    }
    gfx_draw_text(ctx, 12, (int16_t)(base_y + 246), &g_font_ui_sm, "BRIGHTNESS",
                  GFX_RGB(0x9E, 0x9E, 0x9E));
    ui_draw_slider_bar(ctx, SHADE_SLIDER_X0, (int16_t)(base_y + SHADE_SLIDER_Y),
                       SHADE_SLIDER_W, bl);
}

void ui_shade_render(struct gfx_ctx *ctx, int translucent) {
    if (s_shade_y <= 0) {
        return;
    }
    const struct ui_theme *t = ui_theme_cur();
    int16_t y0 = UI_STATUSBAR_H;
    int16_t y1 = (int16_t)(y0 + s_shade_y);
    if (y1 > UI_H) {
        y1 = UI_H;
    }
    int16_t oy = (int16_t)(s_shade_y - SHADE_MAX_Y);
    int16_t base_y = (int16_t)(y0 + oy);

    gfx_set_clip(ctx, 0, y0, UI_W, y1);
    if (translucent) {
        gfx_fill_rect_a4(ctx, 0, y0, UI_W, (int16_t)(y1 - y0), GFX_RGB(0x00, 0x00, 0x00), 11U);
    } else {
        gfx_fill_rect(ctx, 0, y0, UI_W, (int16_t)(y1 - y0), GFX_RGB(0x00, 0x00, 0x00));
    }

    uint32_t hh = 0U, mm = 0U, ss = 0U;
    ui_srv_get_hms(&hh, &mm, &ss, NULL);
    struct ui_sys_stats st;
    ui_srv_get_stats(&st);

    char tbuf[8];
    size_t pos = 0U;
    ui_fmt_2d(tbuf, sizeof(tbuf), &pos, hh);
    ui_fmt_ch(tbuf, sizeof(tbuf), &pos, ':');
    ui_fmt_2d(tbuf, sizeof(tbuf), &pos, mm);
    gfx_draw_text(ctx, 10, (int16_t)(base_y + 7), &g_font_ui_xl, tbuf,
                  GFX_RGB(0xFF, 0xFF, 0xFF));

    int16_t cw = gfx_measure_text(&g_font_ui_xl, tbuf);
    int16_t sx = (int16_t)(18 + cw);
    char bat_hdr[24];
    pos = 0U;
    if (st.charging) {
        ui_fmt_str(bat_hdr, sizeof(bat_hdr), &pos, "CHARGING");
        if (st.battery_valid) {
            ui_fmt_ch(bat_hdr, sizeof(bat_hdr), &pos, ' ');
            ui_fmt_u32(bat_hdr, sizeof(bat_hdr), &pos, st.battery_pct);
            ui_fmt_ch(bat_hdr, sizeof(bat_hdr), &pos, '%');
        }
    } else if (st.charge_full) {
        ui_fmt_str(bat_hdr, sizeof(bat_hdr), &pos, "FULL 100%");
    } else if (st.battery_valid) {
        ui_fmt_str(bat_hdr, sizeof(bat_hdr), &pos, "BATTERY ");
        ui_fmt_u32(bat_hdr, sizeof(bat_hdr), &pos, st.battery_pct);
        ui_fmt_ch(bat_hdr, sizeof(bat_hdr), &pos, '%');
    } else {
        ui_fmt_str(bat_hdr, sizeof(bat_hdr), &pos,
                   st.battery_ok ? "BATTERY --%" : "NO BATTERY");
    }
    gfx_draw_text(ctx, sx, (int16_t)(base_y + 8), &g_font_ui_sm,
                  bat_hdr, GFX_RGB(0xCC, 0xCC, 0xCC));

    char sline[24];
    pos = 0U;
    ui_fmt_str(sline, sizeof(sline), &pos,
               (s_shade_page == 0U) ? "NOTIFICATIONS" : "QUICK SETTINGS");
    gfx_draw_text(ctx, sx, (int16_t)(base_y + 20), &g_font_ui_sm, sline,
                  GFX_RGB(0x88, 0x88, 0x88));

    if (s_shade_hot == SHADE_HIT_HDR_QS) {
        gfx_fill_rect_a4(ctx, 200, (int16_t)(base_y + 3), 34, 32, t->accent, 5);
    }
    gfx_blit_a4(ctx, 208, (int16_t)(base_y + 9), &g_ic_notify_qs,
                (s_shade_page == 1U) ? t->accent : GFX_RGB(0xEE, 0xEE, 0xEE));
    gfx_fill_rect(ctx, 0, (int16_t)(base_y + SHADE_HDR_H), UI_W, 1,
                  GFX_RGB(0x1C, 0x1C, 0x1C));

    if (s_shade_page == 0U) {
        render_notifications(ctx, base_y, &st, translucent);
    } else {
        render_quick_settings(ctx, base_y, &st, translucent);
    }

    gfx_reset_clip(ctx);

    if (translucent) {
        gfx_fill_rect_a4(ctx, 0, (int16_t)(y1 - 14), UI_W, 13, GFX_RGB(0x0A, 0x0A, 0x0A), 12U);
    } else {
        gfx_fill_rect(ctx, 0, (int16_t)(y1 - 14), UI_W, 13, GFX_RGB(0x0A, 0x0A, 0x0A));
    }
    gfx_fill_rect(ctx, 96, (int16_t)(y1 - 8), 48, 2, t->accent);
    gfx_fill_rect(ctx, 0, (int16_t)(y1 - 1), UI_W, 1, t->accent);
}
