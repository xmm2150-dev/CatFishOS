/*
 * ui_priv.h - Internal OS compositor & SystemUI interfaces (NOT for apps).
 *
 * Included only by ui.c, ui_apps.c, ui_shade.c, and src/ui/sys/sys_*.c.
 */
#ifndef CATFISHOS_UI_PRIV_H
#define CATFISHOS_UI_PRIV_H

#include "ui_app_sdk.h"

#define UI_FB_BYTES       ((size_t)UI_W * (size_t)UI_H * sizeof(uint16_t))
#define UI_DOCK_H         48
#define UI_DOCK_Y0        ((int16_t)(UI_H - UI_DOCK_H)) /* 272 */

#define UI_CLOCK_CX       120
#define UI_CLOCK_CY       122
#define UI_CLOCK_R        46
#define UI_BIG_CLK_CX     120
#define UI_BIG_CLK_CY     146
#define UI_BIG_CLK_R      64

#define UI_ANIM_STEP_MS   16U   /* 62.5 FPS (4 ticks at TIME_HZ=250) */
#define UI_TOAST_MS       1800U
#define UI_TOAST_FADE_MS  200U
#define UI_HOME_LONG_MS   500U
#define UI_RECENTS_MAX    4U
#define UI_THUMB_W        116U
#define UI_THUMB_H        84U

enum ui_screen {
    UI_SCR_HOME = 0,
    UI_SCR_DRAWER,
    UI_SCR_SETTINGS,
    UI_SCR_CLOCK,
    UI_SCR_SYSMON,
    UI_SCR_CONSOLE,
    UI_SCR_CALC,
    UI_SCR_TOUCH,
    UI_SCR_RECORDER,
    UI_SCR_FMRADIO,
    UI_SCR_RECENTS,
    UI_SCR_LOCK,
    UI_SCR_WALLPAPER,
    UI_SCR_COUNT
};

/* Modular App Registry (manifest-driven; implemented in ui_apps.c) */
uint32_t                      ui_app_count(void);
const struct ui_app_manifest *ui_app_manifest_at(uint32_t idx);
const struct ui_app_manifest *ui_app_find_by_id(const char *id);
const struct ui_app_manifest *ui_app_for_screen(enum ui_screen scr);
enum ui_screen                ui_app_screen(const struct ui_app_manifest *app);
const struct ui_app_manifest *ui_dock_manifest_at(uint32_t slot);
void                          ui_dock_set_slot(uint32_t slot, const struct ui_app_manifest *app);

void ui_launch_app(uint8_t idx);
void ui_launch_app_manifest(const struct ui_app_manifest *app);
void ui_launch_app_from_rect(const struct ui_app_manifest *app, const struct ui_rect *src);
void ui_launch_app_id(const char *id);

/* SystemUI screen descriptors */
extern const struct ui_screen_ops g_ui_scr_home;
extern const struct ui_screen_ops g_ui_scr_drawer;
extern const struct ui_screen_ops g_ui_scr_recents;
extern const struct ui_screen_ops g_ui_scr_lock;
extern const struct ui_screen_ops g_ui_scr_wallpaper;

/* Standalone modular app manifests */
extern const struct ui_app_manifest g_app_settings;
extern const struct ui_app_manifest g_app_clock;
extern const struct ui_app_manifest g_app_sysmon;
extern const struct ui_app_manifest g_app_console;
extern const struct ui_app_manifest g_app_calc;
extern const struct ui_app_manifest g_app_touch;
extern const struct ui_app_manifest g_app_recorder;
extern const struct ui_app_manifest g_app_fmradio;

const struct ui_screen_ops *ui_get_screen_ops(enum ui_screen scr);

/* Photo wallpaper asset (4-color BC1, 0.5 B/px; scaled aspect-fill to any LCD) */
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
extern const uint32_t                  g_ui_wallpaper_count;

/* Internal OS Compositor / SystemUI services */
struct gfx_ctx *ui_ctx(void);
void            ui_draw_wallpaper_band(int16_t y0, int16_t y1);
void            ui_draw_wallpaper_band_to(struct gfx_ctx *ctx, int16_t y0, int16_t y1);
void            ui_render_wallpaper_id_to(struct gfx_ctx *ctx, uint32_t idx);
void            ui_draw_wallpaper_thumb(struct gfx_ctx *ctx, int16_t x, int16_t y,
                                        int16_t w, int16_t h, uint32_t idx);
const char     *ui_wallpaper_short_name(uint32_t idx);
void            ui_wallpaper_init_fb(uint16_t *fb);
void            ui_render_all(void);
void            ui_sync_anim_timer(void);
void            ui_invalidate_status_clock(void);
void            ui_invalidate_shade_bg(void);
void            ui_push_screen(enum ui_screen target);
void            ui_push_screen_from_rect(enum ui_screen target, const struct ui_rect *src);
void            ui_go_home(void);
void            ui_close_to_home(void);
void            ui_open_lockscreen(void);
int             ui_is_locked(void);
void            ui_step_backlight(int delta);
void            ui_settings_jump(int page_id);
void            ui_srv_sleep_display(void);
void            ui_srv_wake_display(void);
uint16_t       *ui_srv_fb_ptr(void);
void            ui_srv_present(uint16_t y0, uint16_t y1, int has_dirty);
void            ui_srv_hw_set_backlight(uint8_t pct);
void            ui_srv_sync_state(int active, enum ui_theme_id theme, uint8_t backlight);
int             ui_srv_timer_add(uint32_t period_ms, int periodic, uint32_t cookie, uint32_t *out_id);
void            ui_srv_timer_cancel(uint32_t id);
void            ui_srv_log(const char *msg);
uint32_t        ui_srv_wp_count(void);
int             ui_srv_wp_info(uint32_t idx, char name[32], char short_name[16],
                               char license[32], uint16_t *out_swatch);
void            ui_srv_wp_decode(uint32_t idx, uint16_t *dst_fb, int16_t dst_w, int16_t dst_h,
                                 int16_t dx, int16_t dy, int16_t dw, int16_t dh,
                                 int16_t cx0, int16_t cy0, int16_t cx1, int16_t cy1);
void            ui_srv_stats_begin_frame(void);
void            ui_srv_stats_end_frame(void);
void            ui_srv_stats_invalidate(void);
void            ui_handle_timer(const struct ipc_msg *msg);

/* Launcher / Drawer / Notifications coordination */
int             ui_home_is_on_p0(void);
int             ui_home_add_app_shortcut(const struct ui_app_manifest *app);
void            ui_drawer_open_search(void);
uint32_t        ui_notify_count(void);
void            ui_notify_reset(void);
void            ui_notify_sync_system(void);
uint32_t        ui_notify_list(struct ui_notification *out, uint32_t max);
void            ui_notify_dismiss_idx(uint32_t idx);
void            ui_notify_clear_all(void);
void            ui_notify_activate(const struct ui_notification *n);

uint32_t                      ui_recent_count(void);
enum ui_screen                ui_recent_get(uint32_t idx);
const uint16_t               *ui_recent_thumb(uint32_t idx);
void                          ui_recent_remove(uint32_t idx);

#endif /* CATFISHOS_UI_PRIV_H */
