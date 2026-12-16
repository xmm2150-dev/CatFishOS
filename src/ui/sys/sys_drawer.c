/*
 * sys_drawer.c - CatFishOS SystemUI App Drawer (manifest-driven).
 */

#include "ui_priv.h"
#include "ui_kit.h"

#include <stddef.h>

static int8_t s_drawer_hot = -1;
static int    s_drawer_act_hot = UI_ACT_HIT_NONE;

static int drawer_hit_header(int16_t x, int16_t y) {
    if (y < UI_STATUSBAR_H || y >= UI_CONTENT_Y0) {
        return UI_ACT_HIT_NONE;
    }
    if (x < 78) {
        return UI_ACT_HIT_BACK;
    }
    return UI_ACT_HIT_NONE;
}

static int drawer_hit_app(int16_t x, int16_t y) {
    if (x >= 6 && y >= UI_CONTENT_Y0 + 18) {
        uint32_t col = (uint32_t)(x - 6) / 76U;
        uint32_t row = (uint32_t)(y - (UI_CONTENT_Y0 + 18)) / 84U;
        uint32_t idx = row * 3U + col;
        if (col < 3U && idx < ui_app_count()) {
            return (int)idx;
        }
    }
    return -1;
}

static void drawer_on_enter(void) {
    s_drawer_hot = -1;
    s_drawer_act_hot = UI_ACT_HIT_NONE;
}

static void drawer_on_render(struct gfx_ctx *ctx, int16_t ox, int16_t oy) {
    const struct ui_theme *t = ui_theme_cur();
    gfx_set_clip(ctx, ox, (int16_t)(UI_STATUSBAR_H + oy), UI_W, UI_H);
    gfx_fill_rect_a4(ctx, ox, (int16_t)(UI_STATUSBAR_H + oy), UI_W,
                     (int16_t)(UI_H - UI_STATUSBAR_H), GFX_RGB(0x00, 0x00, 0x00), 14);

    /* AOSP ICS/JB Drawer header: APPS tab + accent underline */
    int16_t hy = (int16_t)(UI_STATUSBAR_H + oy);
    gfx_fill_rect(ctx, ox, hy, UI_W, UI_ACTIONBAR_H, GFX_RGB(0x08, 0x08, 0x08));
    if (s_drawer_act_hot == UI_ACT_HIT_BACK) {
        gfx_fill_rect_a4(ctx, ox, hy, 78, UI_ACTIONBAR_H, t->accent, 4);
    }
    ui_draw_centered_text(ctx, (int16_t)(ox + 38), (int16_t)(hy + 12),
                          &g_font_ui_sm, "APPS", t->text_pri, t->text_pri);
    gfx_fill_rect(ctx, ox, (int16_t)(hy + UI_ACTIONBAR_H - 1), 76, 2, t->accent);
    gfx_fill_rect(ctx, (int16_t)(ox + 76), (int16_t)(hy + UI_ACTIONBAR_H),
                  UI_W - 76, 1, t->divider);

    uint32_t count = ui_app_count();
    for (uint32_t i = 0U; i < count; i++) {
        uint32_t col = i % 3U;
        uint32_t row = i / 3U;
        int16_t bx = (int16_t)(ox + 6 + (int16_t)(col * 76U));
        int16_t by = (int16_t)(UI_CONTENT_Y0 + oy + 18 + (int16_t)(row * 84U));
        ui_draw_app_shortcut(ctx, bx, by, 76, ui_app_manifest_at(i), s_drawer_hot == (int8_t)i);
    }
    gfx_reset_clip(ctx);
}

static int drawer_on_input(const struct ipc_msg *msg) {
    if (msg->type == IPC_MSG_TOUCH_DOWN) {
        int16_t x = (int16_t)msg->arg[0];
        int16_t y = (int16_t)msg->arg[1];
        s_drawer_act_hot = drawer_hit_header(x, y);
        s_drawer_hot = (s_drawer_act_hot == UI_ACT_HIT_NONE) ? (int8_t)drawer_hit_app(x, y) : -1;
        if (s_drawer_act_hot != UI_ACT_HIT_NONE || s_drawer_hot >= 0) {
            ui_request_render();
        }
        return 1;
    }
    if (msg->type == IPC_MSG_TOUCH_MOVE) {
        int16_t x = (int16_t)msg->arg[0];
        int16_t y = (int16_t)msg->arg[1];
        if (s_drawer_act_hot != UI_ACT_HIT_NONE && drawer_hit_header(x, y) != s_drawer_act_hot) {
            s_drawer_act_hot = UI_ACT_HIT_NONE;
            ui_request_render();
        } else if (s_drawer_hot >= 0 && drawer_hit_app(x, y) != (int)s_drawer_hot) {
            s_drawer_hot = -1;
            ui_request_render();
        }
        return 1;
    }
    if (msg->type == IPC_MSG_TOUCH_UP) {
        int16_t x = (int16_t)msg->arg[0];
        int16_t y = (int16_t)msg->arg[1];
        int ah = s_drawer_act_hot;
        int8_t app = s_drawer_hot;
        s_drawer_act_hot = UI_ACT_HIT_NONE;
        s_drawer_hot = -1;
        if (ah == UI_ACT_HIT_BACK && drawer_hit_header(x, y) == UI_ACT_HIT_BACK) {
            ui_go_back();
        } else if (app >= 0 && drawer_hit_app(x, y) == (int)app) {
            ui_launch_app((uint8_t)app);
        } else if (ah != UI_ACT_HIT_NONE || app >= 0) {
            ui_request_render();
        }
        return 1;
    }
    return 0;
}

const struct ui_screen_ops g_ui_scr_drawer = {
    "Apps", drawer_on_enter, NULL, drawer_on_render, drawer_on_input, NULL,
    NULL, NULL, NULL
};
