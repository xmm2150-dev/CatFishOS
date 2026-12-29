/*
 * ui_widgets.h - Reusable Android 2.3/3.x widgets and kinetic list helper.
 */
#ifndef CATFISHOS_UI_WIDGETS_H
#define CATFISHOS_UI_WIDGETS_H

#include "ui_app_sdk.h"

#define UI_ACT_HIT_NONE (-1)
#define UI_ACT_HIT_0      0
#define UI_ACT_HIT_1      1
#define UI_ACT_HIT_BACK   2

enum ui_row_widget {
    UI_ROW_PLAIN    = 0,
    UI_ROW_TOGGLE   = 1,
    UI_ROW_RADIO    = 2,
    UI_ROW_SLIDER      = 3,
    UI_ROW_PROGRESS    = 4,
    UI_ROW_SLIDER_FULL = 5
};

struct ui_list_state {
    int16_t  y0;
    int16_t  view_h;
    int16_t  row_h;
    uint16_t row_count;
    int16_t  scroll_y;
    int16_t  max_scroll;
    int16_t  vel;
    uint8_t  over_top;
    uint8_t  over_bot;
    uint8_t  dragging;
    int16_t  down_y;
    int16_t  last_y;
    int16_t  start_scroll;
    int16_t  hot_row;
    uint16_t inv_row_q16;
    uint16_t bar_h;
    uint16_t inv_max_q16;
};

void ui_draw_centered_text(struct gfx_ctx *ctx, int16_t cx, int16_t y,
                           const struct gfx_font *f, const char *str,
                           uint16_t col, uint16_t shadow);

void ui_draw_actionbar(struct gfx_ctx *ctx, int16_t ox, int16_t oy,
                       const char *title, const struct gfx_icon_rgb565 *icon,
                       int show_back,
                       const struct gfx_icon_a4 *act0,
                       const struct gfx_icon_a4 *act1,
                       int hot_act);
int ui_actionbar_hit(int16_t x, int16_t y, int show_back, int has_act0, int has_act1);

void ui_draw_tabbar(struct gfx_ctx *ctx, int16_t ox, int16_t oy,
                    uint32_t count, const char *const *names,
                    uint8_t active_tab, int16_t ind_x, int hot_tab);

void ui_draw_toggle_pill(struct gfx_ctx *ctx, int16_t x, int16_t y, int on);
void ui_draw_radio_dot(struct gfx_ctx *ctx, int16_t cx, int16_t cy, int selected);
void ui_draw_slider_bar_min(struct gfx_ctx *ctx, int16_t x, int16_t y, int16_t w,
                            uint8_t val_pct, uint8_t min_pct);
uint8_t ui_slider_pct_from_x_min(int16_t x, int16_t bx, int16_t bw, uint8_t min_pct);
void ui_draw_slider_bar(struct gfx_ctx *ctx, int16_t x, int16_t y, int16_t w, uint8_t val_pct);
uint8_t ui_slider_pct_from_x(int16_t x, int16_t bx, int16_t bw);

void ui_draw_analog_dial(struct gfx_ctx *ctx, int16_t cx, int16_t cy, int16_t r);
void ui_draw_analog_clock(struct gfx_ctx *ctx, int16_t cx, int16_t cy, int16_t r);
void ui_draw_app_shortcut(struct gfx_ctx *ctx, int16_t bx, int16_t by, int16_t bw,
                          const struct ui_app_manifest *app, int pressed);

void ui_draw_list_row(struct gfx_ctx *ctx, const struct ui_list_state *ls,
                      int16_t ox, uint32_t idx,
                      const char *title, const char *sub,
                      const char *badge, int highlight,
                      enum ui_row_widget wtype, int wval);

void ui_draw_section_header(struct gfx_ctx *ctx, int16_t ox, int16_t y, const char *title);
void ui_draw_icon_row(struct gfx_ctx *ctx, int16_t ox, int16_t y, int16_t row_h,
                      const struct gfx_icon_a4 *icon, const char *title,
                      const char *sub, int hot, int show_chevron);

void ui_list_init(struct ui_list_state *ls, int16_t y0, int16_t view_h,
                  int16_t row_h, uint16_t row_count);
void ui_list_set_count(struct ui_list_state *ls, uint16_t row_count);
void ui_list_set_max_scroll(struct ui_list_state *ls, int16_t max_scroll);
int  ui_list_anim(struct ui_list_state *ls);
void ui_list_draw_chrome(struct gfx_ctx *ctx, int16_t ox, const struct ui_list_state *ls);
int  ui_list_handle_key(struct ui_list_state *ls, uint32_t key);
int  ui_list_row_at(const struct ui_list_state *ls, int16_t y);
void ui_list_begin_drag(struct ui_list_state *ls, int16_t y);
void ui_list_move_drag(struct ui_list_state *ls, int16_t y);
void ui_list_end_drag(struct ui_list_state *ls);

#endif /* CATFISHOS_UI_WIDGETS_H */
