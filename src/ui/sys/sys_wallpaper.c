/*
 * sys_wallpaper.c - CatFishOS SystemUI live Wallpaper Picker & Preview.
 */

#include "ui_priv.h"
#include "ui_kit.h"

#include <stddef.h>

static enum ui_wallpaper_id s_wp_sel = UI_WP_AUTO;
static int                  s_wp_act_hot = UI_ACT_HIT_NONE;
static int8_t               s_wp_btn_hot = -1; /* 0..4 preset, 10=Apply */

static void wp_on_enter(void) {
    s_wp_sel = ui_srv_get_wallpaper();
    s_wp_act_hot = UI_ACT_HIT_NONE;
    s_wp_btn_hot = -1;
}

static uint16_t wp_swatch_color(enum ui_wallpaper_id wp) {
    switch (wp) {
    case UI_WP_AUTO:  return ui_theme_cur()->accent;
    case UI_WP_NEXUS: return GFX_RGB(0x7A, 0xCC, 0x18);
    case UI_WP_HOLO:  return GFX_RGB(0x1C, 0x8A, 0xE8);
    case UI_WP_AMBER: return GFX_RGB(0xFF, 0x78, 0x18);
    case UI_WP_GRID:  return GFX_RGB(0x18, 0xBB, 0x66);
    default:          return GFX_RGB(0x44, 0x44, 0x44);
    }
}

static void wp_on_render(struct gfx_ctx *ctx, int16_t ox, int16_t oy) {
    (void)oy;
    const struct ui_theme *t = ui_theme_cur();
    gfx_set_clip(ctx, ox, UI_STATUSBAR_H, UI_W, UI_H);
    ui_draw_actionbar(ctx, ox, 0, "Wallpaper", NULL, 1, NULL, NULL, s_wp_act_hot);

    /* Render full selected wallpaper in background below ActionBar */
    gfx_set_clip(ctx, ox, UI_CONTENT_Y0, UI_W, UI_H);
    ui_render_wallpaper_id_to(ctx, s_wp_sel);

    /* Simulated Home widget/dock preview silhouette over the live wallpaper */
    int16_t px = (int16_t)(ox + 34);
    int16_t py = 68;
    int16_t pw = 172;
    int16_t ph = 152;
    gfx_rect_outline(ctx, (int16_t)(px - 1), (int16_t)(py - 1),
                     (int16_t)(pw + 2), (int16_t)(ph + 2), t->accent);
    gfx_fill_rect_a4(ctx, px, py, pw, 12, GFX_RGB(0x00, 0x00, 0x00), 12U);
    ui_draw_analog_clock(ctx, (int16_t)(px + pw / 2), (int16_t)(py + 64), 28);
    gfx_fill_rect_a4(ctx, px, (int16_t)(py + ph - 26), pw, 26, GFX_RGB(0x00, 0x00, 0x00), 11U);
    for (int i = 0; i < 4; i++) {
        gfx_fill_round_rect(ctx, (int16_t)(px + 18 + i * 38), (int16_t)(py + ph - 20),
                            18, 14, 3, GFX_RGB(0xCC, 0xCC, 0xCC), 7U);
    }

    /* Bottom picker dock */
    gfx_fill_rect_a4(ctx, ox, 226, UI_W, 94, GFX_RGB(0x00, 0x00, 0x00), 13U);
    gfx_fill_rect(ctx, ox, 226, UI_W, 1, t->divider);

    const char *name = ui_srv_wallpaper_name(s_wp_sel);
    gfx_draw_text(ctx, (int16_t)(ox + 10), 232, &g_font_ui_md, name, t->text_pri);
    ui_kit_draw_key(ctx, (int16_t)(ox + 156), 229, 76, 24, "SET",
                    t->accent_dark, GFX_RGB(0xFF, 0xFF, 0xFF), s_wp_btn_hot == 10);

    static const char *const short_names[UI_WP_COUNT] = {
        "Auto", "Nexus", "Holo", "Amber", "Grid"
    };
    for (int i = 0; i < (int)UI_WP_COUNT; i++) {
        int16_t sx = (int16_t)(ox + 6 + i * 46);
        int16_t sy = 260;
        int sel = ((int)s_wp_sel == i);
        uint16_t card_bg = (s_wp_btn_hot == i) ? GFX_RGB(0x28, 0x28, 0x28) : GFX_RGB(0x14, 0x14, 0x14);
        gfx_fill_rect(ctx, sx, sy, 42, 50, card_bg);
        gfx_fill_rect(ctx, (int16_t)(sx + 5), (int16_t)(sy + 5), 32, 26,
                      wp_swatch_color((enum ui_wallpaper_id)i));
        gfx_rect_outline(ctx, sx, sy, 42, 50, sel ? t->accent : t->divider);
        ui_draw_centered_text(ctx, (int16_t)(sx + 21), (int16_t)(sy + 35), &g_font_ui_sm,
                              short_names[i], sel ? t->accent : t->text_sec, GFX_RGB(0, 0, 0));
    }
    gfx_reset_clip(ctx);
}

static int wp_hit_btn(int16_t x, int16_t y) {
    if (y >= 228 && y < 254 && x >= 156 && x < 232) {
        return 10;
    }
    if (y >= 260 && y < 310 && x >= 6) {
        int idx = (x - 6) / 46;
        if (idx >= 0 && idx < (int)UI_WP_COUNT && ((x - 6) % 46) < 42) {
            return idx;
        }
    }
    return -1;
}

static int wp_on_input(const struct ipc_msg *msg) {
    if (msg->type == IPC_MSG_TOUCH_DOWN) {
        int16_t x = (int16_t)msg->arg[0];
        int16_t y = (int16_t)msg->arg[1];
        s_wp_act_hot = ui_actionbar_hit(x, y, 1, 0, 0);
        s_wp_btn_hot = (s_wp_act_hot == UI_ACT_HIT_NONE) ? (int8_t)wp_hit_btn(x, y) : -1;
        if (s_wp_act_hot != UI_ACT_HIT_NONE || s_wp_btn_hot >= 0) {
            ui_request_render();
        }
        return 1;
    }
    if (msg->type == IPC_MSG_TOUCH_MOVE) {
        int16_t x = (int16_t)msg->arg[0];
        int16_t y = (int16_t)msg->arg[1];
        if (s_wp_act_hot != UI_ACT_HIT_NONE &&
            ui_actionbar_hit(x, y, 1, 0, 0) != s_wp_act_hot) {
            s_wp_act_hot = UI_ACT_HIT_NONE;
            ui_request_render();
        } else if (s_wp_btn_hot >= 0 && wp_hit_btn(x, y) != (int)s_wp_btn_hot) {
            s_wp_btn_hot = -1;
            ui_request_render();
        }
        return 1;
    }
    if (msg->type == IPC_MSG_TOUCH_UP) {
        int16_t x = (int16_t)msg->arg[0];
        int16_t y = (int16_t)msg->arg[1];
        int ah = s_wp_act_hot;
        int8_t bh = s_wp_btn_hot;
        s_wp_act_hot = UI_ACT_HIT_NONE;
        s_wp_btn_hot = -1;
        if (ah == UI_ACT_HIT_BACK && ui_actionbar_hit(x, y, 1, 0, 0) == UI_ACT_HIT_BACK) {
            ui_go_back();
        } else if (bh >= 0 && wp_hit_btn(x, y) == (int)bh) {
            if (bh == 10) {
                ui_srv_set_wallpaper(s_wp_sel);
                ui_go_back();
                ui_show_toast("Wallpaper applied");
            } else {
                s_wp_sel = (enum ui_wallpaper_id)bh;
                ui_request_render();
            }
        } else if (ah != UI_ACT_HIT_NONE || bh >= 0) {
            ui_request_render();
        }
        return 1;
    }
    return 0;
}

const struct ui_screen_ops g_ui_scr_wallpaper = {
    "Wallpaper", wp_on_enter, NULL, wp_on_render, wp_on_input, NULL,
    NULL, NULL, NULL
};
