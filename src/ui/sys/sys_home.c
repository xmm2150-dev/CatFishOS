/*
 * sys_home.c - CatFishOS SystemUI Launcher Home screen.
 */

#include "ui_priv.h"
#include "ui_kit.h"

#include <stddef.h>

enum home_hit {
    HH_NONE = 0,
    HH_SEARCH,
    HH_P0_SETTINGS,
    HH_P0_CLOCK,
    HH_P1_SYSMON,
    HH_P1_TOUCH,
    HH_DOCK_0, HH_DOCK_1, HH_DOCK_2, HH_DOCK_3, HH_DOCK_4
};

static uint8_t       s_home_page;
static int16_t       s_home_pan_x;
static int16_t       s_home_pan_tgt;
static uint8_t       s_home_drag; /* 0=none, 1=undecided, 2=pan */
static int16_t       s_home_down_x;
static int16_t       s_home_down_y;
static int16_t       s_home_start_pan;
static enum home_hit s_home_hot;

static enum home_hit home_hit_test(int16_t x, int16_t y) {
    if (ui_kit_pt_in(x, y, 8, 26, 224, 30)) {
        return HH_SEARCH;
    }
    if (y >= UI_DOCK_Y0) {
        uint32_t slot = (uint32_t)x / 48U;
        return (slot < 5U) ? (enum home_hit)(HH_DOCK_0 + (int)slot) : HH_NONE;
    }
    if (s_home_page == 0U && y >= 196 && y < 258) {
        if (x >= 26 && x < 102) {
            return HH_P0_SETTINGS;
        }
        if (x >= 138 && x < 214) {
            return HH_P0_CLOCK;
        }
    }
    if (s_home_page == 1U && y >= 180 && y < 244) {
        if (x >= 26 && x < 102) {
            return HH_P1_SYSMON;
        }
        if (x >= 138 && x < 214) {
            return HH_P1_TOUCH;
        }
    }
    return HH_NONE;
}

static void home_render_page1(struct gfx_ctx *ctx, int16_t x0, int16_t oy) {
    const struct ui_theme *t = ui_theme_cur();
    struct ui_sys_stats st;
    ui_srv_get_stats(&st);

    int16_t cx = (int16_t)(x0 + 12);
    int16_t cw = UI_W - 24;

    /* Translucent AOSP Holo widget surface */
    gfx_fill_rect_a4(ctx, cx, (int16_t)(70 + oy), cw, 76, GFX_RGB(0x00, 0x00, 0x00), 11);
    gfx_fill_rect(ctx, cx, (int16_t)(70 + oy), cw, 1, t->accent);
    gfx_draw_text(ctx, (int16_t)(cx + 10), (int16_t)(78 + oy), &g_font_ui_sm, "SYSTEM STATUS", t->accent);

    uint32_t free_mb = st.mm_free_bytes >> 20;
    uint32_t tot_mb  = st.mm_total_bytes >> 20;
    char hbuf[36];
    size_t pos = 0U;
    ui_fmt_str(hbuf, sizeof(hbuf), &pos, "RAM: ");
    ui_fmt_u32(hbuf, sizeof(hbuf), &pos, free_mb);
    ui_fmt_str(hbuf, sizeof(hbuf), &pos, " / ");
    ui_fmt_u32(hbuf, sizeof(hbuf), &pos, tot_mb);
    ui_fmt_str(hbuf, sizeof(hbuf), &pos, " MB free");
    gfx_draw_text(ctx, (int16_t)(cx + 10), (int16_t)(96 + oy), &g_font_ui_sm, hbuf, t->text_pri);

    gfx_fill_rect(ctx, (int16_t)(cx + 10), (int16_t)(114 + oy), (int16_t)(cw - 20), 2, t->divider);
    uint32_t tot_k = st.mm_total_bytes >> 10;
    uint32_t used_k = st.mm_used_bytes >> 10;
    int16_t used_px = (tot_k > 0U)
                    ? (int16_t)((used_k * (uint32_t)(cw - 20)) / tot_k) : 4;
    if (used_px < 4) {
        used_px = 4;
    }
    gfx_fill_rect(ctx, (int16_t)(cx + 10), (int16_t)(114 + oy), used_px, 2, t->accent);

    pos = 0U;
    if (st.battery_valid) {
        ui_fmt_str(hbuf, sizeof(hbuf), &pos, "Bat ");
        ui_fmt_u32(hbuf, sizeof(hbuf), &pos, st.battery_pct);
        ui_fmt_ch(hbuf, sizeof(hbuf), &pos, '%');
        if (st.charging) {
            ui_fmt_str(hbuf, sizeof(hbuf), &pos, " Chg");
        } else if (st.charge_full) {
            ui_fmt_str(hbuf, sizeof(hbuf), &pos, " Full");
        }
    } else {
        ui_fmt_str(hbuf, sizeof(hbuf), &pos, st.battery_ok ? "Bat --%" : "No Bat");
    }
    ui_fmt_str(hbuf, sizeof(hbuf), &pos, " | ");
    ui_fmt_u32(hbuf, sizeof(hbuf), &pos, st.cpu_mhz);
    ui_fmt_str(hbuf, sizeof(hbuf), &pos, "M ");
    ui_fmt_u32(hbuf, sizeof(hbuf), &pos, st.cpu_load_pct);
    ui_fmt_ch(hbuf, sizeof(hbuf), &pos, '%');
    gfx_draw_text(ctx, (int16_t)(cx + 10), (int16_t)(125 + oy), &g_font_ui_sm, hbuf, t->text_sec);

    gfx_fill_rect_a4(ctx, cx, (int16_t)(156 + oy), cw, 92, GFX_RGB(0x00, 0x00, 0x00), 10);
    gfx_fill_rect(ctx, cx, (int16_t)(156 + oy), cw, 1, t->divider);
    gfx_draw_text(ctx, (int16_t)(cx + 10), (int16_t)(163 + oy), &g_font_ui_sm, "QUICK TOOLS", t->accent);
    ui_draw_app_shortcut(ctx, (int16_t)(x0 + 26),  (int16_t)(180 + oy), 76,
                         ui_app_find_by_id("org.catfishos.sysmon"), s_home_hot == HH_P1_SYSMON);
    ui_draw_app_shortcut(ctx, (int16_t)(x0 + 138), (int16_t)(180 + oy), 76,
                         ui_app_find_by_id("org.catfishos.touch"), s_home_hot == HH_P1_TOUCH);
}

static void home_on_enter(void) {
    s_home_drag = 0U;
    s_home_hot = HH_NONE;
}

static void home_on_render(struct gfx_ctx *ctx, int16_t ox, int16_t oy) {
    const struct ui_theme *t = ui_theme_cur();
    gfx_set_clip(ctx, ox, (int16_t)(UI_STATUSBAR_H + oy), UI_W, UI_H);
    ui_draw_wallpaper_band(UI_STATUSBAR_H, UI_H);

    /* Persistent AOSP ICS translucent Search widget */
    gfx_fill_rect_a4(ctx, (int16_t)(ox + 8), (int16_t)(oy + 26), 224, 28,
                     (s_home_hot == HH_SEARCH) ? t->accent : GFX_RGB(0x00, 0x00, 0x00),
                     (s_home_hot == HH_SEARCH) ? 5U : 8U);
    gfx_fill_rect_a4(ctx, (int16_t)(ox + 8), (int16_t)(oy + 53), 224, 1,
                     (s_home_hot == HH_SEARCH) ? t->accent : GFX_RGB(0xFF, 0xFF, 0xFF),
                     (s_home_hot == HH_SEARCH) ? 15U : 6U);
    gfx_draw_text(ctx, (int16_t)(ox + 18), (int16_t)(oy + 34), &g_font_ui_md, "Search Apps", t->text_sec);
    gfx_blit_a4(ctx, (int16_t)(ox + 206), (int16_t)(oy + 30), &g_ic_menu_search, t->text_sec);

    /* Sliding workspace pages */
    gfx_set_clip(ctx, ox, (int16_t)(oy + 60), (int16_t)(ox + UI_W), (int16_t)(oy + 260));
    if (s_home_pan_x > -UI_W) {
        int16_t p0x = (int16_t)(ox + s_home_pan_x);
        ui_draw_analog_clock(ctx, (int16_t)(p0x + UI_CLOCK_CX), (int16_t)(oy + UI_CLOCK_CY), UI_CLOCK_R);
        ui_draw_app_shortcut(ctx, (int16_t)(p0x + 26),  (int16_t)(oy + 196), 76,
                             ui_app_find_by_id("org.catfishos.settings"), s_home_hot == HH_P0_SETTINGS);
        ui_draw_app_shortcut(ctx, (int16_t)(p0x + 138), (int16_t)(oy + 196), 76,
                             ui_app_find_by_id("org.catfishos.clock"), s_home_hot == HH_P0_CLOCK);
    }
    if (s_home_pan_x < 0) {
        home_render_page1(ctx, (int16_t)(ox + s_home_pan_x + UI_W), oy);
    }
    gfx_set_clip(ctx, ox, (int16_t)(UI_STATUSBAR_H + oy), UI_W, UI_H);

    /* AOSP Launcher2 thin bar page indicator above dock */
    int16_t active_p = (s_home_pan_x < -120) ? 1 : 0;
    gfx_fill_rect_a4(ctx, (int16_t)(ox + 16), (int16_t)(oy + 266), UI_W - 32, 1, GFX_RGB(0xFF, 0xFF, 0xFF), 4);
    gfx_fill_rect(ctx, (int16_t)(ox + ((active_p == 0) ? 16 : 120)), (int16_t)(oy + 265), 104, 2, t->accent);

    /* Translucent AOSP Holo Dock */
    gfx_fill_grad_v_a4(ctx, ox, (int16_t)(oy + UI_DOCK_Y0), UI_W, UI_DOCK_H,
                       GFX_RGB(0x00, 0x00, 0x00), 8, 14);
    gfx_fill_rect_a4(ctx, ox, (int16_t)(oy + UI_DOCK_Y0), UI_W, 1, GFX_RGB(0xFF, 0xFF, 0xFF), 2);

    for (uint32_t i = 0U; i < 5U; i++) {
        int16_t dx = (int16_t)(ox + (int16_t)(i * 48U));
        if (s_home_hot == (enum home_hit)(HH_DOCK_0 + (int)i)) {
            gfx_fill_circle_soft(ctx, (int16_t)(dx + 24), (int16_t)(oy + UI_DOCK_Y0 + 24),
                                 22, t->accent, 9);
        }
        const struct ui_app_manifest *dapp = ui_dock_manifest_at(i);
        if (dapp == NULL) {
            gfx_blit_a4(ctx, (int16_t)(dx + (48 - (int16_t)g_ic_all_apps.w) / 2),
                        (int16_t)(oy + UI_DOCK_Y0 + (UI_DOCK_H - (int16_t)g_ic_all_apps.h) / 2),
                        &g_ic_all_apps, t->text_pri);
        } else {
            const struct gfx_icon_rgb565 *ic = dapp->icon;
            gfx_blit_rgb565_a4(ctx, (int16_t)(dx + (48 - (int16_t)ic->w) / 2),
                               (int16_t)(oy + UI_DOCK_Y0 + (UI_DOCK_H - (int16_t)ic->h) / 2), ic);
        }
    }
    gfx_reset_clip(ctx);
}

static int home_on_input(const struct ipc_msg *msg) {
    if (msg->type == IPC_MSG_TOUCH_DOWN) {
        int16_t x = (int16_t)msg->arg[0];
        int16_t y = (int16_t)msg->arg[1];
        s_home_down_x = x;
        s_home_down_y = y;
        s_home_start_pan = s_home_pan_x;
        s_home_drag = 1U;
        s_home_hot = home_hit_test(x, y);
        if (s_home_hot != HH_NONE) {
            ui_request_render();
        }
        return 1;
    }
    if (msg->type == IPC_MSG_TOUCH_MOVE && s_home_drag != 0U) {
        int16_t x = (int16_t)msg->arg[0];
        int16_t y = (int16_t)msg->arg[1];
        int16_t dx = (int16_t)(x - s_home_down_x);
        int16_t dy = (int16_t)(y - s_home_down_y);
        if (s_home_drag == 1U) {
            if (ui_abs16(dx) > UI_DRAG_SLOP || ui_abs16(dy) > UI_DRAG_SLOP) {
                s_home_hot = HH_NONE;
                if (s_home_down_y >= 60 && s_home_down_y < UI_DOCK_Y0 &&
                    ui_abs16(dx) >= ui_abs16(dy)) {
                    s_home_drag = 2U;
                } else {
                    s_home_drag = 0U;
                    ui_request_render();
                    return 1;
                }
            } else if (s_home_hot != HH_NONE && home_hit_test(x, y) != s_home_hot) {
                s_home_hot = HH_NONE;
                ui_request_render();
            }
        }
        if (s_home_drag == 2U) {
            int32_t pan = (int32_t)s_home_start_pan + dx;
            if (pan > 24) {
                pan = 24;
            }
            if (pan < -UI_W - 24) {
                pan = -UI_W - 24;
            }
            s_home_pan_x = (int16_t)pan;
            ui_request_render();
        }
        return 1;
    }
    if (msg->type == IPC_MSG_TOUCH_UP && s_home_drag != 0U) {
        int16_t x = (int16_t)msg->arg[0];
        int16_t y = (int16_t)msg->arg[1];
        uint8_t drag = s_home_drag;
        enum home_hit target = s_home_hot;
        s_home_drag = 0U;
        s_home_hot = HH_NONE;

        if (drag == 2U) {
            int16_t dx = (int16_t)(x - s_home_down_x);
            if (s_home_page == 0U) {
                if (dx < -40 || s_home_pan_x < -120) {
                    s_home_page = 1U;
                    s_home_pan_tgt = -UI_W;
                } else {
                    s_home_page = 0U;
                    s_home_pan_tgt = 0;
                }
            } else {
                if (dx > 40 || s_home_pan_x > -120) {
                    s_home_page = 0U;
                    s_home_pan_tgt = 0;
                } else {
                    s_home_page = 1U;
                    s_home_pan_tgt = -UI_W;
                }
            }
            ui_request_anim();
            return 1;
        }
        if (target != HH_NONE && home_hit_test(x, y) == target) {
            if (target == HH_SEARCH) {
                ui_push_screen(UI_SCR_DRAWER);
            } else if (target == HH_P0_SETTINGS) {
                ui_launch_app_id("org.catfishos.settings");
            } else if (target == HH_P0_CLOCK) {
                ui_launch_app_id("org.catfishos.clock");
            } else if (target == HH_P1_SYSMON) {
                ui_launch_app_id("org.catfishos.sysmon");
            } else if (target == HH_P1_TOUCH) {
                ui_launch_app_id("org.catfishos.touch");
            } else if (target >= HH_DOCK_0 && target <= HH_DOCK_4) {
                const struct ui_app_manifest *dapp =
                    ui_dock_manifest_at((uint32_t)((int)target - (int)HH_DOCK_0));
                if (dapp == NULL) {
                    ui_push_screen(UI_SCR_DRAWER);
                } else {
                    ui_launch_app_manifest(dapp);
                }
            }
        } else if (target != HH_NONE) {
            ui_request_render();
        }
        return 1;
    }
    return 0;
}

static int home_on_anim(uint32_t now_ms) {
    (void)now_ms;
    if (s_home_drag != 2U && s_home_pan_x != s_home_pan_tgt) {
        s_home_pan_x = ui_spring_step(s_home_pan_x, s_home_pan_tgt, 4);
        ui_request_render();
        return (s_home_pan_x != s_home_pan_tgt) ? 1 : 0;
    }
    return 0;
}

static void home_on_tick_1s(void) {
    if (s_home_page == 0U && s_home_pan_x == 0) {
        ui_request_render();
    }
}

static void home_on_command(int cmd, int arg) {
    (void)arg;
    if (cmd == UI_CMD_HOME_RESET_PAGE) {
        if (s_home_page != 0U || s_home_pan_tgt != 0) {
            s_home_page = 0U;
            s_home_pan_tgt = 0;
            ui_request_anim();
        }
    }
}

int ui_home_is_on_p0(void) {
    return (s_home_page == 0U && s_home_pan_x == 0) ? 1 : 0;
}

const struct ui_screen_ops g_ui_scr_home = {
    "Home", home_on_enter, NULL, home_on_render, home_on_input, NULL,
    home_on_anim, home_on_tick_1s, home_on_command
};
