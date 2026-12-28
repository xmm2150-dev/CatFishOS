/*
 * ui_kit.h - Unified AOSP Holo application toolkit & page controller for CatFishOS.
 *
 * Provides one shared page/gesture controller (`struct ui_page`), Holo Dark
 * surface primitives (Quick Settings tiles, flat keypads), and geometry helpers
 * so applications never duplicate touch state machines or include driver headers.
 */
#ifndef CATFISHOS_UI_KIT_H
#define CATFISHOS_UI_KIT_H

#include "ui_widgets.h"

/* Convenience alias: apps treat returning from top activity as finishing. */
static inline void ui_app_finish(void) {
    ui_go_back();
}

struct ui_page {
    const char                   *title;
    const struct gfx_icon_rgb565 *icon;
    const struct gfx_icon_a4     *act0;
    const struct gfx_icon_a4     *act1;
    uint8_t                       show_back;
    uint8_t                       has_list;
    uint8_t                       drag_mode; /* 0=none, 1=tap, 2=vscroll, 3=slider */
    uint8_t                       slider_full; /* 0=backlight 20..100%, 1=full 0..100% */
    int16_t                       down_y;
    int                           act_hot;
    int16_t                       slider_row;
    int16_t                       slider_x0;
    int16_t                       slider_w;
    struct ui_list_state          list;
    void                         *user;
    int  (*on_row_at)(void *user, int16_t y);
    void (*on_row_tap)(void *user, int row);
    void (*on_act)(void *user, int act_id);
    int  (*on_back)(void *user);
    void (*on_slider)(void *user, int row, uint8_t pct, int commit);
};

static inline int ui_kit_pt_in(int16_t x, int16_t y,
                               int16_t rx, int16_t ry, int16_t rw, int16_t rh) {
    return (x >= rx && x < rx + rw && y >= ry && y < ry + rh) ? 1 : 0;
}

void ui_page_init(struct ui_page *pg, const char *title, int show_back,
                  const struct gfx_icon_a4 *act0, const struct gfx_icon_a4 *act1);
void ui_page_set_list(struct ui_page *pg, int16_t y0, int16_t view_h,
                      int16_t row_h, uint16_t row_count);
void ui_page_reset_hot(struct ui_page *pg);

void ui_page_begin(const struct ui_page *pg, struct gfx_ctx *ctx, int16_t ox, uint16_t bg);
void ui_page_end(const struct ui_page *pg, struct gfx_ctx *ctx, int16_t ox);
int  ui_page_handle_input(struct ui_page *pg, const struct ipc_msg *msg);
int  ui_page_anim(struct ui_page *pg);

/* Unified AOSP Holo primitives */
void ui_kit_draw_tile(struct gfx_ctx *ctx, int16_t x, int16_t y, int16_t w, int16_t h,
                      const struct gfx_icon_a4 *icon, const char *label,
                      int active, int pressed);
void ui_kit_draw_key(struct gfx_ctx *ctx, int16_t x, int16_t y, int16_t w, int16_t h,
                     const char *label, uint16_t bg, uint16_t fg, int pressed);

#endif /* CATFISHOS_UI_KIT_H */
