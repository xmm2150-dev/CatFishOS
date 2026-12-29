/*
 * ui_priv.h - Private internals shared between ui_main.c, ui_shell.c,
 * ui_launcher.c, ui_widgets_home.c, ui_wallpaper.c, ui_kit.c, and host tests.
 * Apps under src/ui/apps/ must NOT include this header.
 */
#ifndef CATFISHOS_UI_PRIV_H
#define CATFISHOS_UI_PRIV_H

#include "ui_kit.h"
#include "ui_plat.h"

/* Shade panel heights (px). */
#define UI_SHADE_NOTIF_H  44
#define UI_SHADE_BL_Y     (UI_SHADE_NOTIF_H + 4)
#define UI_SHADE_GRID_Y   (UI_SHADE_BL_Y + 28)
#define UI_SHADE_TILE_W   74
#define UI_SHADE_TILE_H   48
#define UI_SHADE_QS_H     (UI_SHADE_GRID_Y + UI_SHADE_TILE_H * 2 + 12)

/* Home 4x4 grid constants shared between ui_launcher.c and tests. */
#define HOME_MAX_PAGES    6
#define HOME_MAX_ITEMS    32
#define HOME_COLS         4
#define HOME_ROWS         4
#define HOME_CELL_W       56
#define HOME_CELL_H       56
#define HOME_GRID_X0      8
#define HOME_GRID_Y0      26
#define HOME_DOCK_Y       264

/* BC1 photo wallpaper asset descriptor (ui_wallpaper_assets.c). */
struct ui_wallpaper_photo {
    const char    *name;
    const char    *short_name;
    const char    *license;
    uint16_t       width;
    uint16_t       height;
    uint16_t       swatch;
    const uint8_t *bc1;
};

extern const struct ui_wallpaper_photo g_ui_wallpapers[];
extern const uint32_t g_ui_wallpaper_count;

/* Wallpaper engine (ui_wallpaper.c). */
void        ui_wp_init(void);
uint32_t    ui_wp_count(void);
const char *ui_wp_name(uint32_t idx);
uint32_t    ui_wp_get(void);
void        ui_wp_set(uint32_t idx);
void        ui_wp_draw_band(struct gfx_ctx *ctx, int16_t y0, int16_t y1);
void        ui_wp_draw_thumb(struct gfx_ctx *ctx, int16_t x, int16_t y,
                             int16_t w, int16_t h, uint32_t idx);
void        ui_wp_render_id(struct gfx_ctx *ctx, uint32_t idx);

/* Interactive resizable stock Home widgets (ui_widgets_home.c). */
enum ui_widget_id {
    HW_CLOCK    = 0,
    HW_SETTINGS = 1,
    HW_FMRADIO  = 2,
    HW_AUDIO    = 3,
    HW_BATTERY  = 4,
    HW_SYSMON   = 5,
    HW_CALC     = 6,
    HW_CONSOLE  = 7,
    HW_TOUCH    = 8,
    HW_COUNT    = 9
};

struct ui_widget_desc {
    enum ui_widget_id         id;
    enum ui_screen_id         app_id;
    const char               *name;
    const char               *desc;
    const struct gfx_icon_a4 *icon;
    uint8_t                   min_cw;
    uint8_t                   min_ch;
    uint8_t                   max_cw;
    uint8_t                   max_ch;
    uint8_t                   def_cw;
    uint8_t                   def_ch;
};

uint32_t ui_hwidget_count(void);
const struct ui_widget_desc *ui_hwidget_get(enum ui_widget_id id);
void     ui_hwidget_refresh_cache(void);
int      ui_hwidget_refresh_cache_mask(uint32_t mask);
void     ui_hwidget_draw(struct gfx_ctx *ctx, enum ui_widget_id id,
                         int16_t x, int16_t y, int16_t w, int16_t h,
                         uint8_t cw, uint8_t ch);
int      ui_hwidget_touch(enum ui_widget_id id, int16_t lx, int16_t ly,
                          int16_t w, int16_t h, uint8_t cw, uint8_t ch);

/* Launcher modes (for tests & shell). */
enum ui_launcher_mode {
    LMODE_NORMAL   = 0,
    LMODE_DRAWER   = 1,
    LMODE_OVERVIEW = 2,
    LMODE_WIDGETS  = 3,
    LMODE_RESIZE   = 4
};

/* Multi-page Trebuchet launcher & Wallpaper Picker (ui_launcher.c). */
void     ui_launcher_init(void);
void     ui_launcher_enter(void);
void     ui_launcher_tick_1s(void);
int      ui_launcher_cancel_swipe(void);
void     ui_launcher_anim(uint32_t now_ms);
void     ui_launcher_draw(struct gfx_ctx *ctx);
int      ui_launcher_touch(int ev, int16_t x, int16_t y);
int      ui_launcher_back(void);
int      ui_launcher_is_overlay(void);
uint8_t  ui_launcher_page_count(void);
uint8_t  ui_launcher_cur_page(void);
void     ui_launcher_set_page(uint8_t p);
int      ui_launcher_add_page(void);
uint8_t  ui_launcher_item_count(void);
enum ui_launcher_mode ui_launcher_mode(void);
int      ui_launcher_find_widget(enum ui_widget_id wid, uint8_t *out_page,
                                 int16_t *out_cx, int16_t *out_cy,
                                 uint8_t *out_cw, uint8_t *out_ch);
int      ui_launcher_has_shortcut(enum ui_screen_id app_id);

void     ui_wp_picker_enter(int32_t arg);
void     ui_wp_picker_draw(struct gfx_ctx *ctx);
int      ui_wp_picker_touch(int ev, int16_t x, int16_t y);

/* App registry & compositor layer accessors (ui_main.c). */
uint32_t ui_srv_app_count(void);
const struct ui_app_desc *ui_srv_app_at(uint32_t idx);
void     ui_srv_toggle_shade(void);
int      ui_srv_is_shade_open(void);
enum ui_shade_mode ui_srv_get_shade_mode(void);
void     ui_srv_adjust_volume(int delta);
int      ui_srv_is_volume_open(void);
uint16_t *ui_priv_layer_prev(void);
uint16_t *ui_priv_layer_next(void);
int      ui_priv_is_transitioning(void);

/* Shell hooks (ui_shell.c). */
void ui_shell_draw_statusbar(struct gfx_ctx *ctx, int translucent, int hide_clock, uint16_t bg);
void ui_shell_draw_shade_panel(struct gfx_ctx *ctx, int16_t panel_h, uint8_t scrim_a4,
                               const uint16_t *under_fb);
int  ui_shell_shade_touch(int ev, int16_t x, int16_t y);
int  ui_shell_shade_panel_h(enum ui_shade_mode mode);
int  ui_shell_shade_drag_active(void);
int16_t ui_shell_shade_drag_h(void);
void ui_shell_reset_drag(void);
void ui_shell_set_shade_mode(enum ui_shade_mode mode);
enum ui_shade_mode ui_shell_get_shade_mode(void);
int  ui_shell_sync_quick_state(void);
uint32_t ui_shell_status_sig(void);

void ui_shell_draw_volume(struct gfx_ctx *ctx, uint32_t disp_vol_q4, int muted,
                          int is_fm, int16_t slide_y);
int  ui_shell_volume_touch(int ev, int16_t x, int16_t y, uint8_t *vol, uint8_t *muted,
                           int is_fm, uint32_t *until_ms);
void ui_shell_draw_toast(struct gfx_ctx *ctx, const char *msg);

void ui_lock_draw(struct gfx_ctx *ctx);
int  ui_lock_touch(int ev, int16_t x, int16_t y);

/* Built-in app descriptors (src/ui/apps/). */
extern const struct ui_app_desc g_app_settings;
extern const struct ui_app_desc g_app_clock;
void ui_clock_bg_tick(uint32_t now_ms);
extern const struct ui_app_desc g_app_sysmon;
extern const struct ui_app_desc g_app_console;
extern const struct ui_app_desc g_app_calc;
extern const struct ui_app_desc g_app_touch;
extern const struct ui_app_desc g_app_fmradio;
extern const struct ui_app_desc g_app_audio;

#endif /* CATFISHOS_UI_PRIV_H */
