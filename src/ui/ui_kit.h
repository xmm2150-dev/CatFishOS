/*
 * ui_kit.h - Public Material 1 / CM 13.0 widgets, scroll physics, and
 * declarative scrollable list engine.
 */
#ifndef CATFISHOS_UI_KIT_H
#define CATFISHOS_UI_KIT_H

#include "ui_srv.h"

/* AppBar touch return flags. */
#define UI_APPBAR_NONE   0
#define UI_APPBAR_UP     1
#define UI_APPBAR_ACTION 2

/* Reusable integer inertial scroll state (Q4 fixed-point, zero heap). */
struct ui_scroll {
    int32_t  off_q4;
    int32_t  max_px;
    int32_t  vel_q4;
    uint32_t last_ms;
    uint8_t  dragging;
    uint8_t  flinging;
    uint8_t  show_bar;
    uint8_t  over_top;
    uint8_t  over_bot;
};

void    ui_kit_scroll_init(struct ui_scroll *sc, int32_t max_px);
void    ui_kit_scroll_set_max(struct ui_scroll *sc, int32_t max_px);
int16_t ui_kit_scroll_px(const struct ui_scroll *sc);
int     ui_kit_scroll_touch(struct ui_scroll *sc, int ev, uint32_t now_ms);
int     ui_kit_scroll_tick(struct ui_scroll *sc, uint32_t now_ms);
void    ui_kit_scroll_draw_bar(const struct ui_scroll *sc, struct gfx_ctx *ctx,
                               int16_t y0, int16_t view_h, uint16_t col);

/* Declarative list item model (single source of truth for draw/hit/scroll). */
enum ui_list_kind {
    UI_ITEM_HEADER  = 0,
    UI_ITEM_NAV     = 1,
    UI_ITEM_KV      = 2,
    UI_ITEM_SWITCH  = 3,
    UI_ITEM_SEEKBAR = 4,
    UI_ITEM_BUTTON  = 5
};

struct ui_list_item {
    enum ui_list_kind         kind;
    int32_t                   id;
    const struct gfx_icon_a4 *icon;
    const char               *title;
    const char               *sub;
    uint32_t                  val;
    uint32_t                  min_v;
    uint32_t                  max_v;
    uint8_t                   checked;
    int16_t                   btn_w;
};

int32_t ui_kit_list_content_h(const struct ui_list_item *items, uint32_t count);
int32_t ui_kit_list_max_scroll(const struct ui_list_item *items, uint32_t count,
                               int16_t view_h);
void    ui_kit_list_draw(struct gfx_ctx *ctx, int16_t y0, int16_t view_h,
                         const struct ui_scroll *sc,
                         const struct ui_list_item *items, uint32_t count,
                         int32_t hot_id);
int32_t ui_kit_list_hit_y(int16_t touch_y, int16_t y0, const struct ui_scroll *sc,
                          const struct ui_list_item *items, uint32_t count,
                          int16_t *out_item_y, int16_t *out_item_h);

/* Material 1 widgets & cached wallpaper. */
void     ui_kit_draw_wallpaper(struct gfx_ctx *ctx, int16_t y0, int16_t y1);
void     ui_kit_draw_statusbar(struct gfx_ctx *ctx, uint16_t status_bg);
void     ui_kit_draw_appbar(struct gfx_ctx *ctx, uint16_t status_bg, uint16_t bar_bg,
                            const char *title, int show_up,
                            const struct gfx_icon_a4 *act_ic);
int      ui_kit_appbar_touch(int ev, int16_t x, int16_t y, int show_up, int has_action);
void     ui_kit_draw_tabs(struct gfx_ctx *ctx, int16_t y, uint16_t bar_bg,
                          uint16_t ind_color, const char *const *labels,
                          int count, int active);
int      ui_kit_tabs_hit(int ev, int16_t x, int16_t y, int16_t tab_y, int count);
void     ui_kit_draw_switch(struct gfx_ctx *ctx, int16_t x, int16_t y, int on, int dark_bg);
void     ui_kit_draw_seekbar(struct gfx_ctx *ctx, int16_t x, int16_t y, int16_t w,
                             uint32_t val, uint32_t min_v, uint32_t max_v,
                             uint16_t track_col, uint16_t active_col, uint16_t thumb_col);
uint32_t ui_kit_seekbar_hit(int16_t px, int16_t x, int16_t w,
                            uint32_t min_v, uint32_t max_v);
void     ui_kit_draw_progress(struct gfx_ctx *ctx, int16_t x, int16_t y,
                              int16_t w, int16_t h, uint32_t val, uint32_t max_v,
                              uint16_t track_col, uint16_t fill_col);
void     ui_kit_draw_flat_btn(struct gfx_ctx *ctx, int16_t x, int16_t y,
                              int16_t w, int16_t h, const char *label,
                              uint16_t bg, uint16_t fg, int pressed, int raised);
void     ui_kit_draw_fab(struct gfx_ctx *ctx, int16_t cx, int16_t cy, int16_t r,
                         uint16_t bg, const struct gfx_icon_a4 *ic, const char *txt,
                         uint16_t fg, int pressed);
void     ui_kit_draw_divider(struct gfx_ctx *ctx, int16_t x, int16_t y,
                             int16_t w, uint16_t col);
void     ui_kit_draw_section_hdr(struct gfx_ctx *ctx, int16_t x, int16_t y,
                                 const char *text, uint16_t color);
void     ui_kit_draw_battery_icon(struct gfx_ctx *ctx, int16_t x, int16_t y,
                                  uint8_t pct, int charging, int present, uint16_t fg);

#endif /* CATFISHOS_UI_KIT_H */
