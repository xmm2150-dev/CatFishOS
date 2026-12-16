/*
 * sys_recents.c - CatFishOS SystemUI AOSP ICS stackFromBottom Recent Apps switcher.
 */

#include "ui_priv.h"
#include "ui_kit.h"

#include <stddef.h>

#define REC_Y0      UI_STATUSBAR_H
#define REC_ITEM_H  92
#define REC_STRIDE  98
#define REC_THUMB_X 114
#define REC_ICON_X  92

static struct ui_list_state s_rec_list;
static uint8_t              s_rec_drag; /* 0=none, 1=undecided, 2=vscroll, 3=hswipe */
static int16_t              s_rec_down_x;
static int16_t              s_rec_down_y;
static int8_t               s_rec_hot = -1;
static int8_t               s_rec_swipe_idx = -1;
static int16_t              s_rec_swipe_dx;

static int32_t recents_top_y(uint32_t cnt) {
    int32_t view_h = UI_H - REC_Y0 - 4;
    int32_t total_h = (int32_t)cnt * REC_STRIDE;
    if (total_h <= view_h) {
        return (int32_t)UI_H - 4 - total_h;
    }
    return (int32_t)REC_Y0 - s_rec_list.scroll_y;
}

static int recents_card_at(int16_t x, int16_t y) {
    uint32_t cnt = ui_recent_count();
    if (cnt == 0U || x < 6 || x >= UI_W - 6 || y < REC_Y0 || y >= UI_H - 4) {
        return -1;
    }
    int32_t top = recents_top_y(cnt);
    if ((int32_t)y < top) {
        return -1;
    }
    int32_t ry = (int32_t)y - top;
    int v = (int)(ry / REC_STRIDE);
    if (v < 0 || (uint32_t)v >= cnt || (ry % REC_STRIDE) >= REC_ITEM_H) {
        return -1;
    }
    return (int)(cnt - 1U - (uint32_t)v);
}

static void recents_on_enter(void) {
    s_rec_drag = 0U;
    s_rec_hot = -1;
    s_rec_swipe_idx = -1;
    s_rec_swipe_dx = 0;
    ui_list_init(&s_rec_list, REC_Y0, UI_H - REC_Y0 - 4, REC_STRIDE, (uint16_t)ui_recent_count());
    s_rec_list.scroll_y = s_rec_list.max_scroll;
}

static void recents_on_render(struct gfx_ctx *ctx, int16_t ox, int16_t oy) {
    const struct ui_theme *t = ui_theme_cur();
    int16_t view_y0 = (int16_t)(REC_Y0 + oy);
    gfx_set_clip(ctx, ox, view_y0, UI_W, UI_H);
    if (ox == 0 && oy == 0) {
        ui_draw_wallpaper_band(UI_STATUSBAR_H, UI_H);
    }
    gfx_fill_grad_v_a4(ctx, ox, view_y0, UI_W, (int16_t)(UI_H - REC_Y0),
                       GFX_RGB(0, 0, 0), 13, 11);

    uint32_t cnt = ui_recent_count();
    if (cnt == 0U) {
        ui_draw_centered_text(ctx, (int16_t)(ox + 120), (int16_t)(oy + 166),
                              &g_font_ui_md, "No recent apps",
                              GFX_RGB(0x33, 0xB5, 0xE5), GFX_RGB(0, 0, 0));
    } else {
        int32_t top = recents_top_y(cnt) + oy;
        for (uint32_t v = 0U; v < cnt; v++) {
            uint32_t i = cnt - 1U - v;
            int16_t iy = (int16_t)(top + (int32_t)v * REC_STRIDE);
            if (iy + REC_ITEM_H <= view_y0 || iy >= UI_H) {
                continue;
            }
            enum ui_screen scr = ui_recent_get(i);
            const struct ui_app_manifest *app = ui_app_for_screen(scr);
            const uint16_t *thumb = ui_recent_thumb(i);
            int16_t cx = (int16_t)(ox + ((s_rec_swipe_idx == (int8_t)i) ? s_rec_swipe_dx : 0));
            int hot = (s_rec_hot == (int8_t)i || s_rec_swipe_idx == (int8_t)i);

            if (app != NULL) {
                gfx_draw_text_clipped(ctx, (int16_t)(cx + 8), (int16_t)(iy + 8), 82,
                                      &g_font_ui_md, app->label, GFX_RGB(0xFF, 0xFF, 0xFF));
            }
            gfx_fill_rect_a4(ctx, (int16_t)(cx + 8), (int16_t)(iy + 24),
                             REC_THUMB_X - 8, 1, GFX_RGB(0xFF, 0xFF, 0xFF), 9);

            int16_t tx = (int16_t)(cx + REC_THUMB_X);
            int16_t ty = (int16_t)(iy + 4);
            if (thumb != NULL) {
                gfx_blit_rgb565(ctx, tx, ty, UI_THUMB_W, UI_THUMB_H, thumb);
            } else {
                gfx_fill_rect(ctx, tx, ty, UI_THUMB_W, UI_THUMB_H, t->bg);
            }
            if (hot) {
                gfx_fill_rect_a4(ctx, tx, ty, UI_THUMB_W, UI_THUMB_H,
                                 GFX_RGB(0x33, 0xB5, 0xE5), 4);
            }
            gfx_rect_outline(ctx, (int16_t)(tx - 1), (int16_t)(ty - 1),
                             UI_THUMB_W + 2, UI_THUMB_H + 2,
                             hot ? t->accent : GFX_RGB(0x40, 0x44, 0x4C));

            if (app != NULL) {
                gfx_blit_rgb565_a4(ctx, (int16_t)(cx + REC_ICON_X), (int16_t)(iy + 6), app->icon);
            }
        }
    }
    if (s_rec_list.max_scroll > 0 && oy == 0) {
        ui_list_draw_chrome(ctx, ox, &s_rec_list);
    }
    gfx_reset_clip(ctx);
}

static int recents_on_input(const struct ipc_msg *msg) {
    if (msg->type == IPC_MSG_KEY_DOWN) {
        return ui_list_handle_key(&s_rec_list, msg->arg[0]);
    }
    if (msg->type == IPC_MSG_TOUCH_DOWN) {
        int16_t x = (int16_t)msg->arg[0];
        int16_t y = (int16_t)msg->arg[1];
        s_rec_down_x = x;
        s_rec_down_y = y;
        s_rec_drag = 1U;
        s_rec_hot = (int8_t)recents_card_at(x, y);
        s_rec_swipe_idx = -1;
        s_rec_swipe_dx = 0;
        ui_list_begin_drag(&s_rec_list, y);
        if (s_rec_hot >= 0) {
            ui_request_render();
        }
        return 1;
    }
    if (msg->type == IPC_MSG_TOUCH_MOVE && s_rec_drag != 0U) {
        int16_t x = (int16_t)msg->arg[0];
        int16_t y = (int16_t)msg->arg[1];
        int16_t dx = (int16_t)(x - s_rec_down_x);
        int16_t dy = (int16_t)(y - s_rec_down_y);
        if (s_rec_drag == 1U && (ui_abs16(dx) > UI_DRAG_SLOP || ui_abs16(dy) > UI_DRAG_SLOP)) {
            if (s_rec_hot >= 0 && ui_abs16(dx) > ui_abs16(dy)) {
                s_rec_drag = 3U;
                s_rec_swipe_idx = s_rec_hot;
                s_rec_hot = -1;
                s_rec_list.dragging = 0U;
            } else {
                s_rec_drag = 2U;
                s_rec_hot = -1;
            }
        }
        if (s_rec_drag == 2U) {
            ui_list_move_drag(&s_rec_list, y);
            ui_request_render();
        } else if (s_rec_drag == 3U) {
            s_rec_swipe_dx = dx;
            ui_request_render();
        }
        return 1;
    }
    if (msg->type == IPC_MSG_TOUCH_UP && s_rec_drag != 0U) {
        int16_t x = (int16_t)msg->arg[0];
        int16_t y = (int16_t)msg->arg[1];
        uint8_t drag = s_rec_drag;
        int8_t hr = s_rec_hot;
        s_rec_drag = 0U;
        s_rec_hot = -1;
        s_rec_list.dragging = 0U;

        if (drag == 2U) {
            ui_list_end_drag(&s_rec_list);
        } else if (drag == 3U && s_rec_swipe_idx >= 0) {
            if (ui_abs16(s_rec_swipe_dx) >= 68) {
                ui_recent_remove((uint32_t)s_rec_swipe_idx);
                s_rec_swipe_idx = -1;
                s_rec_swipe_dx = 0;
                ui_list_set_count(&s_rec_list, (uint16_t)ui_recent_count());
                ui_request_render();
            } else {
                ui_request_anim();
            }
        } else if (hr >= 0 && recents_card_at(x, y) == (int)hr) {
            enum ui_screen scr = ui_recent_get((uint32_t)hr);
            if (scr < UI_SCR_COUNT) {
                ui_push_screen(scr);
            }
        } else if (hr < 0 && recents_card_at(x, y) < 0) {
            ui_go_back();
        } else {
            ui_request_render();
        }
        return 1;
    }
    return 0;
}

static int recents_on_anim(uint32_t now_ms) {
    (void)now_ms;
    int more = ui_list_anim(&s_rec_list);
    if (s_rec_drag != 3U && s_rec_swipe_idx >= 0) {
        s_rec_swipe_dx = ui_spring_step(s_rec_swipe_dx, 0, 8);
        ui_request_render();
        if (s_rec_swipe_dx == 0) {
            s_rec_swipe_idx = -1;
        } else {
            more = 1;
        }
    }
    return more;
}

const struct ui_screen_ops g_ui_scr_recents = {
    "Recent Apps", recents_on_enter, NULL, recents_on_render,
    recents_on_input, NULL, recents_on_anim, NULL, NULL
};
