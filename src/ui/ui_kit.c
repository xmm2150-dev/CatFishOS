/*
 * ui_kit.c - Unified AOSP Holo application toolkit & page gesture controller.
 */

#include "ui_kit.h"

#include <stddef.h>

void ui_page_init(struct ui_page *pg, const char *title, int show_back,
                  const struct gfx_icon_a4 *act0, const struct gfx_icon_a4 *act1) {
    if (pg == NULL) {
        return;
    }
    pg->title = title;
    pg->icon = NULL;
    pg->act0 = act0;
    pg->act1 = act1;
    pg->show_back = show_back ? 1U : 0U;
    pg->has_list = 0U;
    pg->drag_mode = 0U;
    pg->down_y = 0;
    pg->act_hot = UI_ACT_HIT_NONE;
    pg->slider_row = -1;
    pg->slider_x0 = 0;
    pg->slider_w = 0;
    pg->user = NULL;
    pg->on_row_at = NULL;
    pg->on_row_tap = NULL;
    pg->on_act = NULL;
    pg->on_back = NULL;
    pg->on_slider = NULL;
}

void ui_page_set_list(struct ui_page *pg, int16_t y0, int16_t view_h,
                      int16_t row_h, uint16_t row_count) {
    if (pg == NULL) {
        return;
    }
    pg->has_list = 1U;
    ui_list_init(&pg->list, y0, view_h, row_h, row_count);
}

void ui_page_reset_hot(struct ui_page *pg) {
    if (pg == NULL) {
        return;
    }
    pg->drag_mode = 0U;
    pg->act_hot = UI_ACT_HIT_NONE;
    if (pg->has_list) {
        pg->list.dragging = 0U;
        pg->list.hot_row = -1;
    }
}

void ui_page_begin(const struct ui_page *pg, struct gfx_ctx *ctx, int16_t ox, uint16_t bg) {
    if (pg == NULL || ctx == NULL) {
        return;
    }
    gfx_set_clip(ctx, ox, UI_STATUSBAR_H, UI_W, UI_H);
    ui_draw_actionbar(ctx, ox, 0, pg->title, pg->icon, (int)pg->show_back,
                      pg->act0, pg->act1, pg->act_hot);
    int16_t y0 = pg->has_list ? pg->list.y0 : UI_CONTENT_Y0;
    gfx_set_clip(ctx, ox, UI_CONTENT_Y0, UI_W, UI_H);
    gfx_fill_rect(ctx, ox, UI_CONTENT_Y0, UI_W, (int16_t)(UI_H - UI_CONTENT_Y0), bg);
    if (y0 > UI_CONTENT_Y0) {
        gfx_set_clip(ctx, ox, y0, UI_W, UI_H);
    }
}

void ui_page_end(const struct ui_page *pg, struct gfx_ctx *ctx, int16_t ox) {
    if (pg == NULL || ctx == NULL) {
        return;
    }
    if (pg->has_list) {
        ui_list_draw_chrome(ctx, ox, &pg->list);
    }
    gfx_reset_clip(ctx);
}

static int page_row_at(const struct ui_page *pg, int16_t y) {
    if (pg->on_row_at != NULL) {
        return pg->on_row_at(pg->user, y);
    }
    return pg->has_list ? ui_list_row_at(&pg->list, y) : -1;
}

static void page_fire_back(const struct ui_page *pg) {
    if (pg->on_back != NULL && pg->on_back(pg->user)) {
        return;
    }
    ui_go_back();
}

int ui_page_handle_input(struct ui_page *pg, const struct ipc_msg *msg) {
    if (pg == NULL || msg == NULL) {
        return 0;
    }
    if (msg->type == IPC_MSG_KEY_DOWN && pg->has_list) {
        return ui_list_handle_key(&pg->list, msg->arg[0]);
    }
    if (msg->type == IPC_MSG_TOUCH_DOWN) {
        int16_t x = (int16_t)msg->arg[0];
        int16_t y = (int16_t)msg->arg[1];
        pg->down_y = y;
        pg->act_hot = ui_actionbar_hit(x, y, (int)pg->show_back,
                                       pg->act0 != NULL, pg->act1 != NULL);
        if (pg->act_hot != UI_ACT_HIT_NONE) {
            pg->drag_mode = 1U;
            ui_request_render();
            return 1;
        }
        if (pg->has_list && pg->on_slider != NULL && pg->slider_row >= 0 && y >= pg->list.y0 &&
            x >= pg->slider_x0 - 8 && x <= pg->slider_x0 + pg->slider_w + 12) {
            int row = page_row_at(pg, y);
            if (row == pg->slider_row) {
                int16_t ry = (int16_t)(pg->list.y0 - pg->list.scroll_y + row * pg->list.row_h);
                if (y >= ry + 18) {
                    pg->drag_mode = 3U;
                    pg->on_slider(pg->user, row,
                                  ui_slider_pct_from_x_min(x, pg->slider_x0, pg->slider_w,
                                                           pg->slider_full ? 0U : 20U), 0);
                    ui_request_render();
                    return 1;
                }
            }
        }
        if (pg->has_list) {
            pg->drag_mode = 1U;
            ui_list_begin_drag(&pg->list, y);
            pg->list.hot_row = (int16_t)page_row_at(pg, y);
            if (pg->list.hot_row >= 0) {
                ui_request_render();
            }
        }
        return 1;
    }
    if (msg->type == IPC_MSG_TOUCH_MOVE && pg->drag_mode != 0U) {
        int16_t x = (int16_t)msg->arg[0];
        int16_t y = (int16_t)msg->arg[1];
        if (pg->drag_mode == 3U && pg->on_slider != NULL) {
            pg->on_slider(pg->user, pg->slider_row,
                          ui_slider_pct_from_x_min(x, pg->slider_x0, pg->slider_w,
                                                   pg->slider_full ? 0U : 20U), 0);
            ui_request_render();
            return 1;
        }
        if (pg->drag_mode == 1U && pg->act_hot != UI_ACT_HIT_NONE) {
            if (ui_actionbar_hit(x, y, (int)pg->show_back,
                                 pg->act0 != NULL, pg->act1 != NULL) != pg->act_hot) {
                pg->act_hot = UI_ACT_HIT_NONE;
                pg->drag_mode = 0U;
                ui_request_render();
            }
            return 1;
        }
        if (pg->drag_mode == 1U && ui_abs16((int16_t)(y - pg->down_y)) > UI_DRAG_SLOP) {
            pg->act_hot = UI_ACT_HIT_NONE;
            if (pg->has_list) {
                pg->list.hot_row = -1;
            }
            if (pg->has_list && pg->down_y >= pg->list.y0) {
                pg->drag_mode = 2U;
            } else {
                pg->drag_mode = 0U;
                ui_request_render();
                return 1;
            }
        }
        if (pg->drag_mode == 2U && pg->has_list) {
            ui_list_move_drag(&pg->list, y);
            ui_request_render();
        }
        return 1;
    }
    if (msg->type == IPC_MSG_TOUCH_UP && pg->drag_mode != 0U) {
        int16_t x = (int16_t)msg->arg[0];
        int16_t y = (int16_t)msg->arg[1];
        uint8_t mode = pg->drag_mode;
        int ah = pg->act_hot;
        int16_t hrow = pg->has_list ? pg->list.hot_row : -1;
        pg->drag_mode = 0U;
        pg->act_hot = UI_ACT_HIT_NONE;
        if (pg->has_list) {
            pg->list.hot_row = -1;
            pg->list.dragging = 0U;
        }
        if (mode == 3U && pg->on_slider != NULL) {
            pg->on_slider(pg->user, pg->slider_row,
                          ui_slider_pct_from_x_min(x, pg->slider_x0, pg->slider_w,
                                                   pg->slider_full ? 0U : 20U), 1);
            ui_request_render();
            return 1;
        }
        if (mode == 2U && pg->has_list) {
            ui_list_end_drag(&pg->list);
        } else if (ah != UI_ACT_HIT_NONE &&
                   ui_actionbar_hit(x, y, (int)pg->show_back,
                                    pg->act0 != NULL, pg->act1 != NULL) == ah) {
            if (ah == UI_ACT_HIT_BACK) {
                page_fire_back(pg);
            } else if (pg->on_act != NULL) {
                pg->on_act(pg->user, ah);
            }
        } else if (hrow >= 0 && page_row_at(pg, y) == (int)hrow) {
            if (pg->on_row_tap != NULL) {
                pg->on_row_tap(pg->user, (int)hrow);
            } else {
                ui_request_render();
            }
        } else if (ah != UI_ACT_HIT_NONE || hrow >= 0) {
            ui_request_render();
        }
        return 1;
    }
    return 0;
}

int ui_page_anim(struct ui_page *pg) {
    if (pg == NULL || !pg->has_list) {
        return 0;
    }
    return ui_list_anim(&pg->list);
}

void ui_kit_draw_tile(struct gfx_ctx *ctx, int16_t x, int16_t y, int16_t w, int16_t h,
                      const struct gfx_icon_a4 *icon, const char *label,
                      int active, int pressed) {
    const struct ui_theme *t = ui_theme_cur();
    uint16_t bg = pressed ? GFX_RGB(0x28, 0x28, 0x28) : GFX_RGB(0x16, 0x16, 0x16);
    gfx_fill_rect(ctx, x, y, w, h, bg);
    if (pressed) {
        gfx_fill_rect_a4(ctx, x, y, w, h, t->accent, 3);
    }
    if (icon != NULL) {
        int16_t ix = (int16_t)(x + (w - (int16_t)icon->w) / 2);
        int16_t iy = (int16_t)(y + (h - (int16_t)icon->h - 14) / 2);
        uint16_t ic = active ? t->accent : GFX_RGB(0xD8, 0xD8, 0xD8);
        gfx_blit_a4(ctx, ix, iy, icon, ic);
    }
    if (label != NULL) {
        uint16_t tc = active ? GFX_RGB(0xEC, 0xEC, 0xEC) : GFX_RGB(0xAE, 0xAE, 0xAE);
        ui_draw_centered_text(ctx, (int16_t)(x + w / 2), (int16_t)(y + h - 16),
                              &g_font_ui_sm, label, tc, tc);
    }
}

void ui_kit_draw_key(struct gfx_ctx *ctx, int16_t x, int16_t y, int16_t w, int16_t h,
                     const char *label, uint16_t bg, uint16_t fg, int pressed) {
    const struct ui_theme *t = ui_theme_cur();
    gfx_fill_rect(ctx, x, y, w, h, bg);
    if (pressed) {
        gfx_fill_rect_a4(ctx, x, y, w, h, t->accent, 6);
    }
    if (label != NULL) {
        ui_draw_centered_text(ctx, (int16_t)(x + w / 2), (int16_t)(y + (h - 13) / 2),
                              &g_font_ui_bd, label, fg, fg);
    }
}
