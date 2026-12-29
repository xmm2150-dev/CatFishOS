/*
 * ui_srv.h - Public CatFishOS UI Services & Application SDK.
 *
 * Applications under src/ui/apps/ include ui_kit.h (which includes this
 * header) and must never include ui_priv.h, ui_plat.h, or kernel headers.
 */
#ifndef CATFISHOS_UI_SRV_H
#define CATFISHOS_UI_SRV_H

#include "gfx.h"
#include "ui_abi.h"

#include <stddef.h>
#include <stdint.h>

#define UI_W           240
#define UI_H           320
#define UI_STATUS_H    20
#define UI_APPBAR_H    38
#define UI_TABBAR_H    28
#define UI_BODY_Y      (UI_STATUS_H + UI_APPBAR_H)
#define UI_BODY_H      (UI_H - UI_BODY_Y)
#define UI_TOUCH_SLOP  10   /* px movement before touch becomes a drag */
#define UI_FRAME_MS    16U  /* 60 FPS target frame budget */

/* CyanogenMod 13.0 / Material Design 1 palette (colors_material.xml). */
#define CM_TEAL_900       GFX_HEX(0x004D40U)
#define CM_TEAL_800       GFX_HEX(0x00695CU)
#define CM_TEAL_700       GFX_HEX(0x00796BU)
#define CM_TEAL_500       GFX_HEX(0x009688U)
#define CM_TEAL_200       GFX_HEX(0x80CBC4U)
#define CM_TEAL_A400      GFX_HEX(0x1DE9B6U)
#define CM_BG_900         GFX_HEX(0x263238U)
#define CM_BG_800         GFX_HEX(0x37474FU)
#define CM_BG_700         GFX_HEX(0x455A64U)
#define CM_BG_500         GFX_HEX(0x607D8BU)
#define CM_BG_SEC         GFX_HEX(0x384248U)
#define CM_BG_200         GFX_HEX(0xB0BEC5U)
#define CM_BG_100         GFX_HEX(0xCFD8DCU)
#define CM_BG_EMPTY       GFX_HEX(0xCED7DBU)
#define CM_CYAN_500       GFX_HEX(0x00BCD4U)
#define CM_CALC_ERR       GFX_HEX(0xF40056U)
#define CM_CALC_NUM       GFX_HEX(0x434343U)
#define CM_CALC_OP        GFX_HEX(0x636363U)
#define CM_CLK_BG         GFX_HEX(0x1A237EU)
#define CM_CLK_DARK       GFX_HEX(0x121858U)
#define CM_CLK_ACCENT     GFX_HEX(0xDA4336U)
#define CM_INDIGO_100     GFX_HEX(0xC5CAE9U)
#define CM_WARN           GFX_HEX(0xF4511EU)
#define CM_AMBER          GFX_HEX(0xF3B300U)
#define CM_GREEN          GFX_HEX(0x4CAF50U)
#define CM_GREY_900       GFX_HEX(0x212121U)
#define CM_GREY_850       GFX_HEX(0x303030U)
#define CM_GREY_800       GFX_HEX(0x424242U)
#define CM_GREY_600       GFX_HEX(0x757575U)
#define CM_GREY_400       GFX_HEX(0xBDBDBDU)
#define CM_GREY_300       GFX_HEX(0xE0E0E0U)
#define CM_GREY_200       GFX_HEX(0xEEEEEEU)
#define CM_GREY_100       GFX_HEX(0xF5F5F5U)
#define CM_GREY_50        GFX_HEX(0xFAFAFAU)
#define CM_WHITE          GFX_HEX(0xFFFFFFU)
#define CM_BLACK          GFX_HEX(0x000000U)
#define CM_TEXT_LIGHT_PRI GFX_HEX(0x212121U)
#define CM_TEXT_LIGHT_SEC GFX_HEX(0x757575U)
#define CM_TEXT_DARK_SEC  GFX_HEX(0xB3B3B3U)
#define CM_SWITCH_ACCENT  GFX_HEX(0x7FCAC3U)

struct ui_theme {
    uint16_t status_bg;
    uint16_t primary;
    uint16_t accent;
    uint16_t bg;
    uint16_t surface;
    uint16_t surface_alt;
    uint16_t divider;
    uint16_t text;
    uint16_t muted;
    uint16_t sw_off_track;
    uint16_t sw_off_thumb;
    uint16_t sw_on_track;
    uint8_t  is_dark;
};

enum ui_screen_id {
    UI_SCR_LOCK      = 0,
    UI_SCR_HOME      = 1,
    UI_SCR_SETTINGS  = 2,
    UI_SCR_CLOCK     = 3,
    UI_SCR_SYSMON    = 4,
    UI_SCR_CONSOLE   = 5,
    UI_SCR_CALC      = 6,
    UI_SCR_TOUCH     = 7,
    UI_SCR_FMRADIO   = 8,
    UI_SCR_AUDIO     = 9,
    UI_SCR_WALLPAPER = 10,
    UI_SCR_COUNT     = 11
};

enum ui_shade_mode {
    UI_SHADE_CLOSED = 0,
    UI_SHADE_NOTIF  = 1,
    UI_SHADE_QS     = 2
};

enum ui_touch_ev {
    UI_EV_DOWN       = 1,
    UI_EV_MOVE       = 2,
    UI_EV_UP         = 3,
    UI_EV_LONG_PRESS = 4
};

struct ui_app_desc {
    enum ui_screen_id             id;
    const char                   *name;
    const struct gfx_icon_rgb565 *icon;
    uint8_t                       in_launcher;
    int8_t                        dock_slot; /* -1 = not in dock, 0..3 = slot */
    void (*on_enter)(int32_t arg);
    void (*on_leave)(void);
    void (*on_tick_1s)(void);
    void (*on_anim)(uint32_t now_ms);
    void (*on_draw)(struct gfx_ctx *ctx);
    int  (*on_touch)(int ev, int16_t x, int16_t y);
    int  (*on_back)(void); /* return 1 if handled internally */
};

/* Geometry & integer easing helpers. */
static inline int ui_pt_in(int16_t x, int16_t y, int16_t rx, int16_t ry,
                           int16_t rw, int16_t rh) {
    return (x >= rx && x < rx + rw && y >= ry && y < ry + rh) ? 1 : 0;
}

static inline uint32_t ui_ease_out_q8(uint32_t t_q8) {
    if (t_q8 >= 256U) return 256U;
    uint32_t inv = 256U - t_q8;
    uint32_t inv2 = (inv * inv) >> 8;
    return 256U - ((inv2 * inv) >> 8);
}

static inline uint32_t ui_ease_out_quint_q8(uint32_t t_q8) {
    if (t_q8 >= 256U) return 256U;
    uint32_t inv = 256U - t_q8;
    uint32_t inv2 = (inv * inv) >> 8;
    uint32_t inv4 = (inv2 * inv2) >> 8;
    return 256U - ((inv4 * inv) >> 8);
}

static inline uint32_t ui_ease_in_quart_q8(uint32_t t_q8) {
    if (t_q8 >= 256U) return 256U;
    uint32_t t2 = (t_q8 * t_q8) >> 8;
    return (t2 * t2) >> 8;
}

/* Safe bounded string builder (zero libc, zero 64-bit div). */
struct ui_strbuf {
    char    *buf;
    uint32_t cap;
    uint32_t len;
};

void ui_strcpy(char *dst, const char *src, uint32_t cap);
int  ui_streq(const char *a, const char *b);
void ui_sb_init(struct ui_strbuf *sb, char *buf, uint32_t cap);
void ui_sb_putc(struct ui_strbuf *sb, char c);
void ui_sb_puts(struct ui_strbuf *sb, const char *s);
void ui_sb_u32(struct ui_strbuf *sb, uint32_t v);
void ui_sb_i32(struct ui_strbuf *sb, int32_t v);
void ui_sb_2d(struct ui_strbuf *sb, uint32_t v);
void ui_sb_hhmm(struct ui_strbuf *sb, uint8_t hh, uint8_t mm);
void ui_sb_hhmmss(struct ui_strbuf *sb, uint8_t hh, uint8_t mm, uint8_t ss);
void ui_sb_date_short(struct ui_strbuf *sb, uint8_t wday, uint8_t month, uint8_t day);
void ui_sb_ip4(struct ui_strbuf *sb, const uint8_t ip[4]);

/* Unified UI server API (implemented in ui_main.c). */
void     ui_srv_open(enum ui_screen_id id, int32_t arg);
void     ui_srv_open_child(enum ui_screen_id id, int32_t arg);
int      ui_srv_is_subpage(void);
void     ui_srv_go_back(void);
void     ui_srv_go_home(void);
enum ui_screen_id ui_srv_current_screen(void);

const struct ui_theme *ui_srv_theme(void);
uint32_t ui_srv_theme_idx(void);
void     ui_srv_set_theme(uint32_t theme_idx);
uint8_t  ui_srv_get_backlight(void);
void     ui_srv_set_backlight(uint8_t pct);

int      ui_srv_is_locked(void);
void     ui_srv_set_locked(int locked);
void     ui_srv_toast(const char *msg);
void     ui_srv_show_volume(uint8_t vol, int muted, int is_fm);
void     ui_srv_open_shade(enum ui_shade_mode mode);
void     ui_srv_close_shade(void);

void     ui_srv_invalidate(void);
void     ui_srv_invalidate_band(int16_t y0, int16_t y1);
void     ui_srv_request_frame(uint32_t ms);
uint32_t ui_srv_now_ms(void);
uint32_t ui_srv_frame_now_ms(void);

int      ui_srv_get_stats(struct ui_abi_stats *out);
int      ui_srv_get_rtc(struct ui_abi_rtc *out);
void     ui_srv_refresh_caches(void);
int32_t  ui_srv_ctl(uint32_t cmd, void *buf, uint32_t len);
void     ui_srv_notify_wifi_changed(void);

int      ui_srv_gesture_is_tap(void);
int      ui_srv_gesture_is_drag(void);
int16_t  ui_srv_gesture_dx(void);
int16_t  ui_srv_gesture_dy(void);
int16_t  ui_srv_gesture_step_dy(void);

/* Wallpapers & horizontal sub-page transitions. */
uint32_t    ui_srv_wp_count(void);
const char *ui_srv_wp_name(uint32_t idx);
uint32_t    ui_srv_wp_get(void);
void        ui_srv_wp_set(uint32_t idx);
void        ui_srv_open_wallpaper_picker(void);
void        ui_srv_capture_slide_from(void);
void        ui_srv_commit_slide(int dir); /* >0 push (from right), <0 pop (to right) */

#endif /* CATFISHOS_UI_SRV_H */
