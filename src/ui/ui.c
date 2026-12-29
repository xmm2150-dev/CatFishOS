/*
 * ui.c - Modular Android 2.3 Gingerbread / 3.x Holo Dark compositor for CatFishOS.
 *
 * Manages:
 *   - 20 px StatusBar (AOSP ldpi icons + 1 Hz RTC HH:MM) & cached theme wallpaper;
 *   - Back stack (Home -> Drawer -> App -> Back), Recent Apps (HOME long-press);
 *   - Pull-down Notification Shade / Quick Settings + live throttled brightness;
 *   - Lockscreen on display wake, smooth 62.5 FPS transitions & Toast fade-out,
 *     and 0 FPS idle in WFI.
 */

#include "ui.h"
#include "ui_priv.h"
#include "ui_shade.h"
#include "ui_widgets.h"

#include <stddef.h>

#define UI_STACK_MAX           6U
#define UI_TIMER_SEC_CK        0x55490001U
#define UI_TIMER_ANIM_CK       0x55490002U
#define UI_TIMER_TOAST_FADE_CK 0x55490003U
#define UI_TIMER_HOME_LONG_CK  0x55490004U
#define UI_TIMER_VOL_CK        0x55490005U

#define UI_VOL_PANEL_MS        2200U
#define UI_VOL_X               12
#define UI_VOL_Y               26
#define UI_VOL_W               216
#define UI_VOL_H               54
#define UI_VOL_SL_X0           52
#define UI_VOL_SL_W            130

static const struct ui_theme s_themes[UI_THEME_COUNT] = {
    [UI_THEME_GINGERBREAD] = {
        .name        = "Gingerbread",
        .accent      = GFX_RGB(0x99, 0xCC, 0x00),
        .accent_dark = GFX_RGB(0x4A, 0x68, 0x00),
        .status_bg   = GFX_RGB(0x00, 0x00, 0x00),
        .act_top     = GFX_RGB(0x20, 0x20, 0x20),
        .act_bot     = GFX_RGB(0x14, 0x14, 0x14),
        .tab_bg      = GFX_RGB(0x1E, 0x1E, 0x1E),
        .bg          = GFX_RGB(0x10, 0x10, 0x10),
        .card_bg     = GFX_RGB(0x1A, 0x1A, 0x1A),
        .divider     = GFX_RGB(0x28, 0x28, 0x28),
        .text_pri    = GFX_RGB(0xEE, 0xEE, 0xEE),
        .text_sec    = GFX_RGB(0x96, 0x96, 0x96),
        .sel_top     = GFX_RGB(0x76, 0x9E, 0x00),
        .sel_bot     = GFX_RGB(0x52, 0x6E, 0x00),
    },
    [UI_THEME_HOLO] = {
        .name        = "Holo Dark",
        .accent      = GFX_RGB(0x33, 0xB5, 0xE5),
        .accent_dark = GFX_RGB(0x00, 0x55, 0x77),
        .status_bg   = GFX_RGB(0x00, 0x00, 0x00),
        .act_top     = GFX_RGB(0x14, 0x14, 0x14),
        .act_bot     = GFX_RGB(0x0B, 0x0B, 0x0B),
        .tab_bg      = GFX_RGB(0x12, 0x12, 0x12),
        .bg          = GFX_RGB(0x00, 0x00, 0x00),
        .card_bg     = GFX_RGB(0x14, 0x14, 0x14),
        .divider     = GFX_RGB(0x20, 0x20, 0x20),
        .text_pri    = GFX_RGB(0xF3, 0xF3, 0xF3),
        .text_sec    = GFX_RGB(0x98, 0x9E, 0xA6),
        .sel_top     = GFX_RGB(0x25, 0x89, 0xB0),
        .sel_bot     = GFX_RGB(0x16, 0x58, 0x74),
    }
};

static struct gfx_ctx   s_ctx;
static uint16_t         s_trans_fb_buf[UI_W * UI_H] __attribute__((aligned(32)));
static uint16_t         s_trans_bg_fb_buf[UI_W * UI_H] __attribute__((aligned(32)));
static uint16_t         s_wp_fb_buf[UI_W * UI_H] __attribute__((aligned(32)));
static uint16_t         s_recent_thumbs[UI_RECENTS_MAX][UI_THUMB_W * UI_THUMB_H] __attribute__((aligned(32)));
static uint16_t        *s_trans_fb = s_trans_fb_buf;
static uint16_t        *s_trans_bg_fb = s_trans_bg_fb_buf;
static uint16_t         s_dirty_y0;
static uint16_t         s_dirty_y1;
static uint8_t          s_has_dirty;

static void on_dirty_band(uint16_t y0, uint16_t y1) {
    if (y0 >= y1) {
        return;
    }
    if (!s_has_dirty) {
        s_dirty_y0 = y0;
        s_dirty_y1 = y1;
        s_has_dirty = 1U;
    } else {
        if (y0 < s_dirty_y0) {
            s_dirty_y0 = y0;
        }
        if (y1 > s_dirty_y1) {
            s_dirty_y1 = y1;
        }
    }
}

static int              s_ready;
static int              s_active;
static int              s_display_off;
static enum ui_theme_id s_theme = UI_THEME_GINGERBREAD;

/* Navigation back stack & MRU Recents (with live 80x106 thumbnails) */
struct ui_recent_slot {
    enum ui_screen scr;
    uint16_t      *thumb;
};

static enum ui_screen        s_screen = UI_SCR_HOME;
static enum ui_screen        s_stack[UI_STACK_MAX];
static uint8_t               s_stack_len;
static struct ui_recent_slot s_recents[UI_RECENTS_MAX];
static uint8_t               s_recents_len;

/* Screen transition state */
static uint8_t                      s_trans_active;
static uint8_t                      s_trans_closing;
static uint8_t                      s_trans_bg_dirty;
static uint8_t                      s_trans_mode; /* 0=slide_x, 1=slide_y, 2=zoom_app */
static enum ui_screen               s_trans_bg_scr;
static enum ui_screen               s_trans_fg_scr;
static const struct ui_app_manifest *s_trans_app;
static struct ui_rect               s_trans_src;
static struct ui_rect               s_app_launch_rects[UI_SCR_COUNT];
static uint32_t                     s_trans_start_ms;
static uint32_t                     s_trans_eq;
static int16_t                      s_trans_ox;
static int16_t                      s_trans_oy;

/* Backlight live-throttling */
static uint8_t          s_backlight = 100U;
static uint8_t          s_hw_backlight = 100U;
static uint32_t         s_hw_bl_ms;

/* Status cache, timers, HOME long-press, and toast */
static uint32_t         s_last_min = 0xFFFFFFFFU;
static uint8_t          s_last_usb = 0xFFU;
static uint8_t          s_last_bat_pct = 0xFFU;
static uint8_t          s_last_chg = 0xFFU;
static uint8_t          s_last_chg_full = 0xFFU;
static uint8_t          s_shade_bg_valid;
static uint8_t          s_shade_bg_dirty;
static uint8_t          s_last_wifi_st = 0xFFU;
static uint8_t          s_last_wifi_lvl = 0xFFU;
static uint32_t         s_last_wifi_ip;
static uint8_t          s_timer_ready;
static uint32_t         s_sec_timer_id;
static uint32_t         s_anim_timer_id;
static uint32_t         s_toast_fade_timer_id;
static uint32_t         s_home_timer_id;
static uint32_t         s_vol_timer_id;
static uint8_t          s_vol_panel_open;
static uint8_t          s_vol_drag;
static uint8_t          s_vol_fb_pct = 70U;
static uint8_t          s_vol_fb_mute;
static uint8_t          s_home_key_down;
static uint8_t          s_home_long_fired;
static char             s_toast[48];
static uint32_t         s_toast_until_ms;
static uint8_t          s_render_pending;
static uint8_t          s_anim_req;

int ui_is_locked(void) {
    return (s_screen == UI_SCR_LOCK) ? 1 : 0;
}

struct gfx_ctx *ui_ctx(void) {
    return &s_ctx;
}

const struct ui_theme *ui_theme_cur(void) {
    return &s_themes[s_theme];
}

enum ui_theme_id ui_theme_id_cur(void) {
    return s_theme;
}

void ui_invalidate_status_clock(void) {
    s_last_min = 0xFFFFFFFFU;
}

void ui_invalidate_shade_bg(void) {
    s_shade_bg_dirty = 1U;
}


void ui_request_render(void) {
    s_render_pending = 1U;
}

void ui_request_anim(void) {
    s_anim_req = 1U;
    ui_sync_anim_timer();
}

uint8_t ui_get_backlight(void) {
    return s_backlight;
}

void ui_set_backlight_live(uint8_t pct, int commit) {
    if (pct < 20U) {
        pct = 20U;
    } else if (pct > 100U) {
        pct = 100U;
    }
    s_backlight = pct;
    uint32_t now = ui_srv_uptime_ms();
    int diff = (int)pct - (int)s_hw_backlight;
    if (diff < 0) {
        diff = -diff;
    }
    if (commit || (diff >= 4 && (uint32_t)(now - s_hw_bl_ms) >= 50U)) {
        ui_srv_hw_set_backlight(pct);
        s_hw_backlight = pct;
        s_hw_bl_ms = now;
    }
}

void ui_step_backlight(int delta) {
    int32_t next = (int32_t)s_backlight + delta;
    if (next < 20) {
        next = (delta < 0) ? 20 : 100;
    } else if (next > 100) {
        next = (delta > 0 && s_backlight == 100U) ? 20 : 100;
    }
    ui_set_backlight_live((uint8_t)next, 1);

    char msg[24];
    size_t pos = 0U;
    ui_fmt_str(msg, sizeof(msg), &pos, "Brightness: ");
    ui_fmt_u32(msg, sizeof(msg), &pos, s_backlight);
    ui_fmt_ch(msg, sizeof(msg), &pos, '%');
    ui_show_toast(msg);
}

static void ui_get_volume_state(uint8_t *out_pct, uint8_t *out_muted) {
    struct ui_audio_stats aud;
    ui_srv_audio_get(&aud);
    if (aud.dsp_booted) {
        *out_pct = (aud.volume > 100U) ? 100U : aud.volume;
        *out_muted = aud.muted ? 1U : 0U;
    } else {
        *out_pct = s_vol_fb_pct;
        *out_muted = s_vol_fb_mute;
    }
}

static void ui_arm_vol_timer(void) {
    if (s_vol_timer_id != 0U) {
        ui_srv_timer_cancel(s_vol_timer_id);
        s_vol_timer_id = 0U;
    }
    if (s_timer_ready) {
        (void)ui_srv_timer_add(UI_VOL_PANEL_MS, 0, UI_TIMER_VOL_CK, &s_vol_timer_id);
    }
}

static void ui_apply_volume(uint8_t pct, uint8_t mute) {
    if (pct > 100U) {
        pct = 100U;
    }
    s_vol_fb_pct = pct;
    s_vol_fb_mute = mute ? 1U : 0U;
    (void)ui_srv_audio_set_mute(s_vol_fb_mute);
    (void)ui_srv_audio_set_volume(s_vol_fb_pct);
    s_vol_panel_open = 1U;
    ui_arm_vol_timer();
    ui_render_all();
}

static void ui_step_volume(int delta) {
    uint8_t cur = 0U, muted = 0U;
    ui_get_volume_state(&cur, &muted);
    int32_t next = (int32_t)cur + delta;
    if (next < 0) {
        next = 0;
    } else if (next > 100) {
        next = 100;
    }
    uint8_t next_mute = (delta > 0) ? 0U : ((next == 0) ? 1U : muted);
    ui_apply_volume((uint8_t)next, next_mute);
}

/* ---------- MRU Recents & Navigation Stack ---------- */

static int is_recentable(enum ui_screen scr) {
    return (scr != UI_SCR_HOME && scr != UI_SCR_DRAWER &&
            scr != UI_SCR_RECENTS && scr != UI_SCR_LOCK &&
            scr != UI_SCR_WALLPAPER && scr < UI_SCR_COUNT) ? 1 : 0;
}

static void recents_record(enum ui_screen scr) {
    if (!is_recentable(scr)) {
        return;
    }
    int found = -1;
    for (uint8_t i = 0U; i < s_recents_len; i++) {
        if (s_recents[i].scr == scr) {
            found = (int)i;
            break;
        }
    }
    if (found >= 0) {
        struct ui_recent_slot cur = s_recents[found];
        for (int i = found; i > 0; i--) {
            s_recents[i] = s_recents[i - 1];
        }
        s_recents[0] = cur;
        return;
    }
    uint16_t *reused = NULL;
    if (s_recents_len < UI_RECENTS_MAX) {
        reused = s_recents[s_recents_len].thumb;
        for (int i = (int)s_recents_len; i > 0; i--) {
            s_recents[i] = s_recents[i - 1];
        }
        s_recents_len++;
    } else {
        reused = s_recents[UI_RECENTS_MAX - 1U].thumb;
        for (int i = (int)UI_RECENTS_MAX - 1; i > 0; i--) {
            s_recents[i] = s_recents[i - 1];
        }
    }
    s_recents[0].scr = scr;
    s_recents[0].thumb = reused;
}

static void capture_recent_thumb(enum ui_screen scr) {
    if (!is_recentable(scr) || s_trans_active || s_ctx.fb == NULL) {
        return;
    }
    recents_record(scr);
    if (s_recents_len == 0U || s_recents[0].scr != scr) {
        return;
    }
    if (s_recents[0].thumb == NULL) {
        uint8_t slot = (s_recents_len > 0U && s_recents_len <= UI_RECENTS_MAX)
                     ? (uint8_t)(s_recents_len - 1U) : 0U;
        s_recents[0].thumb = s_recent_thumbs[slot];
    }
    uint16_t *dst = s_recents[0].thumb;
    const uint16_t *src = s_ctx.fb;
    for (uint32_t ty = 0U; ty < UI_THUMB_H; ty++) {
        uint32_t sy = UI_STATUSBAR_H + ((ty * 914U) >> 8);
        if (sy >= (uint32_t)UI_H) {
            sy = (uint32_t)UI_H - 1U;
        }
        const uint16_t *srow = src + (sy * (uint32_t)UI_W);
        uint16_t *drow = dst + (ty * UI_THUMB_W);
        for (uint32_t tx = 0U; tx < UI_THUMB_W; tx++) {
            drow[tx] = srow[tx * 2U + 4U];
        }
    }
}

uint32_t ui_recent_count(void) {
    return (uint32_t)s_recents_len;
}

enum ui_screen ui_recent_get(uint32_t idx) {
    return (idx < s_recents_len) ? s_recents[idx].scr : UI_SCR_HOME;
}

const uint16_t *ui_recent_thumb(uint32_t idx) {
    return (idx < s_recents_len) ? s_recents[idx].thumb : NULL;
}

void ui_recent_remove(uint32_t idx) {
    if (idx >= s_recents_len) {
        return;
    }
    enum ui_screen removed_scr = s_recents[idx].scr;
    uint16_t *old_thumb = s_recents[idx].thumb;
    for (uint32_t i = idx; i + 1U < s_recents_len; i++) {
        s_recents[i] = s_recents[i + 1U];
    }
    s_recents_len--;
    s_recents[s_recents_len].scr = UI_SCR_HOME;
    s_recents[s_recents_len].thumb = old_thumb;

    uint8_t w = 0U;
    for (uint8_t i = 0U; i < s_stack_len; i++) {
        if (i == 0U || s_stack[i] != removed_scr) {
            s_stack[w++] = s_stack[i];
        }
    }
    s_stack_len = w;

    const struct ui_screen_ops *rops = ui_get_screen_ops(removed_scr);
    if (rops->on_reset != NULL) {
        rops->on_reset();
    }
}

static struct ui_rect default_launch_rect(void) {
    struct ui_rect r = { (int16_t)((UI_W - 48) / 2), (int16_t)(UI_STATUSBAR_H + 116), 48, 48 };
    return r;
}

static struct ui_rect clamp_launch_rect(const struct ui_rect *src) {
    if (src == NULL || src->w <= 0 || src->h <= 0) {
        return default_launch_rect();
    }
    struct ui_rect r = *src;
    if (r.x < 0) {
        r.x = 0;
    }
    if (r.y < UI_STATUSBAR_H) {
        r.y = UI_STATUSBAR_H;
    }
    if (r.x + r.w > UI_W) {
        r.w = (int16_t)(UI_W - r.x);
    }
    if (r.y + r.h > UI_H) {
        r.h = (int16_t)(UI_H - r.y);
    }
    if (r.w < 16) {
        r.w = 16;
    }
    if (r.h < 16) {
        r.h = 16;
    }
    return r;
}

static void capture_screen_to_buf(uint16_t *dst, enum ui_screen scr, int from_live_fb) {
    if (dst == NULL) {
        return;
    }
    if (from_live_fb && s_ctx.fb != NULL) {
        const uint32_t *s32 = (const uint32_t *)(const void *)s_ctx.fb;
        uint32_t *d32 = (uint32_t *)(void *)dst;
        size_t n32 = ((size_t)UI_W * (size_t)UI_H) >> 1;
        for (size_t i = 0U; i < n32; i++) {
            d32[i] = s32[i];
        }
        return;
    }
    const struct ui_screen_ops *ops = ui_get_screen_ops(scr);
    if (ops->on_render != NULL) {
        struct gfx_ctx tctx;
        gfx_init(&tctx, dst, UI_W, UI_H, 0);
        ops->on_render(&tctx, 0, 0);
    }
}

static void capture_screen_to_trans(enum ui_screen scr, int from_live_fb) {
    capture_screen_to_buf(s_trans_fb, scr, from_live_fb);
}

static inline uint16_t dim_rgb565_scale16(uint16_t px, uint32_t scale) {
    uint32_t x = ((uint32_t)px | ((uint32_t)px << 16)) & 0x07E0F81FU;
    uint32_t y = ((x * scale) >> 4) & 0x07E0F81FU;
    return (uint16_t)(y | (y >> 16));
}

static void blit_bg_dim_span(uint16_t *dst, const uint16_t *src, int16_t w, uint8_t scrim_a) {
    if (w <= 0) {
        return;
    }
    if (scrim_a == 0U) {
        int16_t c = 0;
        if ((((uintptr_t)dst | (uintptr_t)src) & 2U) == 0U) {
            uint32_t *d32 = (uint32_t *)(void *)dst;
            const uint32_t *s32 = (const uint32_t *)(const void *)src;
            int16_t n32 = (int16_t)(w >> 1);
            for (int16_t i = 0; i < n32; i++) {
                d32[i] = s32[i];
            }
            c = (int16_t)(n32 << 1);
        }
        while (c < w) {
            dst[c] = src[c];
            c++;
        }
        return;
    }
    if (scrim_a >= 15U) {
        for (int16_t c = 0; c < w; c++) {
            dst[c] = 0U;
        }
        return;
    }
    uint32_t scale = (uint32_t)(16U - scrim_a);
    for (int16_t c = 0; c < w; c++) {
        dst[c] = dim_rgb565_scale16(src[c], scale);
    }
}

static void start_transition(enum ui_screen bg, enum ui_screen fg, int closing) {
    int was_active = (s_trans_active != 0U) ? 1 : 0;
    int bg_dirty = (s_trans_bg_dirty != 0U) ? 1 : 0;
    s_trans_bg_dirty = 0U;
    s_trans_active = 1U;
    s_trans_closing = closing ? 1U : 0U;
    s_trans_bg_scr = bg;
    s_trans_fg_scr = fg;
    s_trans_app = ui_app_for_screen(fg);
    s_trans_start_ms = ui_srv_uptime_ms();
    s_trans_eq = 0U;

    /* Cache the static background once so animation frames never re-render
     * wallpaper/icons/widgets on every tick. */
    if (s_trans_bg_fb != NULL) {
        capture_screen_to_buf(s_trans_bg_fb, bg,
                              (!closing && !was_active && !bg_dirty) ? 1 : 0);
    }

    if (fg == UI_SCR_DRAWER || fg == UI_SCR_RECENTS) {
        s_trans_mode = 1U;
        s_trans_ox = 0;
        s_trans_oy = closing ? 0 : (UI_H - UI_STATUSBAR_H);
    } else if (s_trans_app != NULL || fg == UI_SCR_WALLPAPER) {
        s_trans_mode = 2U;
        s_trans_src = clamp_launch_rect(&s_app_launch_rects[fg]);
        if (!closing) {
            capture_screen_to_trans(fg, 0);
        }
        s_trans_ox = 0;
        s_trans_oy = 0;
    } else {
        s_trans_mode = 0U;
        s_trans_ox = closing ? 0 : UI_W;
        s_trans_oy = 0;
    }
    ui_sync_anim_timer();
    ui_render_all();
}

void ui_push_screen_from_rect(enum ui_screen target, const struct ui_rect *src) {
    if (target >= UI_SCR_COUNT) {
        return;
    }
    if (s_screen == UI_SCR_LOCK && target != UI_SCR_LOCK) {
        return;
    }
    if (target == UI_SCR_HOME) {
        ui_go_home();
        return;
    }
    if (target == UI_SCR_LOCK) {
        ui_open_lockscreen();
        return;
    }
    if (target == s_screen && !s_trans_active) {
        return;
    }
    s_app_launch_rects[target] = clamp_launch_rect(src);
    enum ui_screen prev = s_screen;
    capture_recent_thumb(prev);
    if (s_stack_len > 1U && s_stack[s_stack_len - 1U] == UI_SCR_RECENTS) {
        s_stack_len--;
    }
    if (s_stack_len == 0U) {
        s_stack[s_stack_len++] = UI_SCR_HOME;
    }
    int found = -1;
    for (uint8_t i = 0U; i < s_stack_len; i++) {
        if (s_stack[i] == target) {
            found = (int)i;
            break;
        }
    }
    if (found >= 0) {
        s_stack_len = (uint8_t)(found + 1);
    } else if (s_stack_len < UI_STACK_MAX) {
        s_stack[s_stack_len++] = target;
    } else {
        s_stack[UI_STACK_MAX - 1U] = target;
    }

    s_toast[0] = '\0';
    s_trans_bg_dirty = ui_shade_is_open() ? 1U : 0U;
    ui_shade_reset();
    s_screen = target;
    recents_record(target);
    const struct ui_screen_ops *ops = ui_get_screen_ops(target);
    if (ops->on_enter != NULL) {
        ops->on_enter();
    }
    start_transition(prev, target, 0);
}

void ui_push_screen(enum ui_screen target) {
    ui_push_screen_from_rect(target, NULL);
}

static void ui_send_cmd(enum ui_screen scr, int cmd, int arg) {
    const struct ui_screen_ops *ops = ui_get_screen_ops(scr);
    if (ops->on_command != NULL) {
        ops->on_command(cmd, arg);
    }
}

void ui_settings_jump(int page_id) {
    if (s_screen == UI_SCR_LOCK) {
        return;
    }
    ui_send_cmd(UI_SCR_SETTINGS, UI_CMD_SETTINGS_JUMP, page_id);
    if (s_screen == UI_SCR_SETTINGS && !s_trans_active) {
        s_toast[0] = '\0';
        s_toast_until_ms = 0U;
        ui_shade_reset();
        ui_render_all();
    } else {
        ui_push_screen(UI_SCR_SETTINGS);
    }
}

void ui_go_back(void) {
    if (s_toast[0] != '\0') {
        s_toast[0] = '\0';
        s_toast_until_ms = 0U;
        ui_render_all();
        return;
    }
    if (ui_shade_is_open()) {
        ui_shade_close(1);
        ui_sync_anim_timer();
        return;
    }
    if (s_screen == UI_SCR_LOCK) {
        return;
    }
    const struct ui_screen_ops *cur_ops = ui_get_screen_ops(s_screen);
    if (cur_ops->on_back != NULL && cur_ops->on_back() != 0) {
        return;
    }
    if (s_stack_len > 1U) {
        enum ui_screen closing_scr = s_screen;
        capture_recent_thumb(closing_scr);
        if (ui_app_for_screen(closing_scr) != NULL || closing_scr == UI_SCR_WALLPAPER) {
            capture_screen_to_trans(closing_scr, s_trans_active ? 0 : 1);
        }
        s_stack_len--;
        enum ui_screen prev = s_stack[s_stack_len - 1U];
        s_screen = prev;
        const struct ui_screen_ops *ops = ui_get_screen_ops(prev);
        if (ops->on_enter != NULL) {
            ops->on_enter();
        }
        start_transition(prev, closing_scr, 1);
        return;
    }
    if (s_screen == UI_SCR_HOME) {
        ui_send_cmd(UI_SCR_HOME, UI_CMD_HOME_RESET_PAGE, 0);
    }
}

void ui_go_home(void) {
    s_toast[0] = '\0';
    s_toast_until_ms = 0U;
    s_vol_panel_open = 0U;
    s_vol_drag = 0U;
    if (s_vol_timer_id != 0U) {
        ui_srv_timer_cancel(s_vol_timer_id);
        s_vol_timer_id = 0U;
    }
    ui_shade_reset();
    if (s_screen == UI_SCR_LOCK) {
        s_stack[0] = UI_SCR_HOME;
        s_stack_len = 1U;
        s_screen = UI_SCR_HOME;
        ui_send_cmd(UI_SCR_HOME, UI_CMD_HOME_RESET_PAGE, 0);
        const struct ui_screen_ops *hops = ui_get_screen_ops(UI_SCR_HOME);
        if (hops->on_enter != NULL) {
            hops->on_enter();
        }
        ui_render_all();
        return;
    }
    if (s_screen != UI_SCR_HOME) {
        enum ui_screen closing_scr = s_screen;
        capture_recent_thumb(closing_scr);
        if (ui_app_for_screen(closing_scr) != NULL || closing_scr == UI_SCR_WALLPAPER) {
            capture_screen_to_trans(closing_scr, s_trans_active ? 0 : 1);
        }
        s_stack[0] = UI_SCR_HOME;
        s_stack_len = 1U;
        s_screen = UI_SCR_HOME;
        const struct ui_screen_ops *hops = ui_get_screen_ops(UI_SCR_HOME);
        if (hops->on_enter != NULL) {
            hops->on_enter();
        }
        start_transition(UI_SCR_HOME, closing_scr, 1);
    } else {
        ui_send_cmd(UI_SCR_HOME, UI_CMD_HOME_RESET_PAGE, 0);
    }
}

void ui_close_to_home(void) {
    s_toast[0] = '\0';
    s_toast_until_ms = 0U;
    s_vol_panel_open = 0U;
    s_vol_drag = 0U;
    if (s_vol_timer_id != 0U) {
        ui_srv_timer_cancel(s_vol_timer_id);
        s_vol_timer_id = 0U;
    }
    ui_shade_reset();
    if (s_screen == UI_SCR_LOCK || s_screen == UI_SCR_HOME) {
        return;
    }
    enum ui_screen old_scr = s_screen;
    if (ui_app_for_screen(old_scr) != NULL || old_scr == UI_SCR_WALLPAPER) {
        capture_screen_to_trans(old_scr, s_trans_active ? 0 : 1);
    }
    int removed = 0;
    for (uint32_t i = 0U; i < s_recents_len; i++) {
        if (s_recents[i].scr == old_scr) {
            ui_recent_remove(i);
            removed = 1;
            break;
        }
    }
    if (!removed) {
        const struct ui_screen_ops *old_ops = ui_get_screen_ops(old_scr);
        if (old_ops->on_reset != NULL) {
            old_ops->on_reset();
        }
    }
    s_stack[0] = UI_SCR_HOME;
    s_stack_len = 1U;
    s_screen = UI_SCR_HOME;
    const struct ui_screen_ops *hops = ui_get_screen_ops(UI_SCR_HOME);
    if (hops->on_enter != NULL) {
        hops->on_enter();
    }
    start_transition(UI_SCR_HOME, old_scr, 1);
}

void ui_open_lockscreen(void) {
    s_trans_active = 0U;
    ui_shade_reset();
    s_toast[0] = '\0';
    s_toast_until_ms = 0U;
    s_stack[0] = UI_SCR_HOME;
    s_stack_len = 1U;
    s_screen = UI_SCR_LOCK;
    const struct ui_screen_ops *ops = ui_get_screen_ops(UI_SCR_LOCK);
    if (ops->on_enter != NULL) {
        ops->on_enter();
    }
    ui_sync_anim_timer();
    ui_render_all();
}

void ui_launch_app_from_rect(const struct ui_app_manifest *app, const struct ui_rect *src) {
    if (app != NULL) {
        ui_push_screen_from_rect(ui_app_screen(app), src);
    }
}

void ui_launch_app(uint8_t idx) {
    const struct ui_app_manifest *app = ui_app_manifest_at((uint32_t)idx);
    if (app != NULL) {
        ui_launch_app_from_rect(app, NULL);
    }
}

void ui_launch_app_manifest(const struct ui_app_manifest *app) {
    ui_launch_app_from_rect(app, NULL);
}

void ui_launch_app_id(const char *id) {
    ui_launch_app_from_rect(ui_app_find_by_id(id), NULL);
}

/* ---------- Chrome: Status Bar, Notification Shade, Toast ---------- */

static uint8_t wifi_signal_level_vals(uint8_t link_state, int16_t rssi_dbm) {
    if (link_state != 7U) {
        return 0U;
    }
    if (rssi_dbm >= -55) return 4U;
    if (rssi_dbm >= -65) return 3U;
    if (rssi_dbm >= -75) return 2U;
    if (rssi_dbm >= -85) return 1U;
    return 0U;
}

static uint32_t ics_bat_level_idx(uint32_t pct) {
    if (pct <= 4U)  return 0U;
    if (pct <= 15U) return 1U;
    if (pct <= 35U) return 2U;
    if (pct <= 49U) return 3U;
    if (pct <= 60U) return 4U;
    if (pct <= 75U) return 5U;
    if (pct <= 90U) return 6U;
    return 7U;
}

static void render_statusbar(void) {
    static const struct gfx_icon_a4 *const k_wifi_stat_ic[5] = {
        &g_ic_stat_wifi_0, &g_ic_stat_wifi_1, &g_ic_stat_wifi_2,
        &g_ic_stat_wifi_3, &g_ic_stat_wifi_4
    };
    const struct ui_theme *t = &s_themes[s_theme];
    struct ui_status_snap sb;
    ui_srv_get_status_bar(&sb);
    uint32_t hh = sb.hh, mm = sb.mm;
    uint8_t usb_cfg = sb.usb_cfg;
    uint8_t bat_ok = sb.bat_ok;
    uint8_t wifi_lvl = wifi_signal_level_vals(sb.wifi_link_state, sb.wifi_rssi_dbm);

    s_last_min = hh * 60U + mm;
    s_last_usb = usb_cfg;
    s_last_bat_pct = sb.bat_valid ? sb.bat_pct : 0xFFU;
    s_last_chg = sb.charging;
    s_last_chg_full = sb.charge_full;
    s_last_wifi_st = sb.wifi_link_state;
    s_last_wifi_lvl = wifi_lvl;
    s_last_wifi_ip = sb.wifi_ip;

    gfx_fill_rect(&s_ctx, 0, 0, UI_W, UI_STATUSBAR_H - 1, t->status_bg);
    gfx_fill_rect(&s_ctx, 0, UI_STATUSBAR_H - 1, UI_W, 1, GFX_RGB(0x14, 0x14, 0x14));

    if (usb_cfg) {
        gfx_blit_a4(&s_ctx, 6, 0, &g_ic_stat_usb, t->text_pri);
    }
    uint32_t ncnt = ui_notify_count();
    if (ncnt > 0U) {
        int16_t nx = usb_cfg ? 26 : 6;
        gfx_fill_round_rect(&s_ctx, nx, 4, 12, 12, 3, t->accent, 14U);
        char nb[3];
        nb[0] = (ncnt >= 10U) ? '+' : (char)('0' + ncnt);
        nb[1] = '\0';
        gfx_draw_text(&s_ctx, (int16_t)(nx + 3), 4, &g_font_ui_sm, nb, GFX_RGB(0x00, 0x00, 0x00));
    }
    if (sb.wifi_link_state >= 4U) {
        int16_t wx = sb.bat_valid ? 126 : 158;
        uint16_t wcol = (sb.wifi_link_state == 7U)
                      ? ((sb.wifi_ip != 0U) ? t->accent : t->text_pri)
                      : t->text_sec;
        gfx_blit_a4(&s_ctx, wx, 1, &g_ic_stat_wifi_4, GFX_RGB(0x3C, 0x40, 0x46));
        gfx_blit_a4(&s_ctx, wx, 1, k_wifi_stat_ic[wifi_lvl], wcol);
    }

    if (sb.bat_valid) {
        char pbuf[6];
        size_t ppos = 0U;
        ui_fmt_u32(pbuf, sizeof(pbuf), &ppos, sb.bat_pct);
        ui_fmt_ch(pbuf, sizeof(pbuf), &ppos, '%');
        int16_t pw = gfx_measure_text(&g_font_ui_sm, pbuf);
        uint16_t pcol = (sb.bat_pct <= 15U && !sb.charging)
                      ? GFX_RGB(0xE0, 0x40, 0x30) : t->text_pri;
        gfx_draw_text(&s_ctx, (int16_t)(176 - pw), 4, &g_font_ui_sm, pbuf, pcol);
    }
    if (s_theme == UI_THEME_HOLO) {
        /* Authentic AOSP android-4.0.4_r2.1 SystemUI stat_sys_battery_*.png */
        uint32_t pct = sb.bat_valid ? sb.bat_pct : (bat_ok ? 100U : 0U);
        uint32_t bidx = ics_bat_level_idx(pct);
        const struct gfx_icon_rgb565 *bic = sb.charging
                                          ? &g_ic_ics_bat_chg[bidx]
                                          : &g_ic_ics_bat[bidx];
        gfx_blit_rgb565_a4(&s_ctx, 180, 1, bic);
    } else {
        /* Authentic AOSP Gingerbread/core stat_sys_battery_100.png */
        uint16_t bat_col = bat_ok ? t->accent : t->text_sec;
        if (sb.charging) {
            bat_col = GFX_RGB(0x99, 0xCC, 0x00);
        } else if (sb.bat_valid && sb.bat_pct <= 15U) {
            bat_col = GFX_RGB(0xE0, 0x40, 0x30);
        }
        gfx_blit_a4(&s_ctx, 180, 0, &g_ic_stat_bat, bat_col);
        if (sb.bat_valid && sb.bat_pct < 100U) {
            int16_t fill_h = (int16_t)((sb.bat_pct * 10U + 5U) / 100U);
            if (fill_h < 10) {
                gfx_fill_rect(&s_ctx, 182, 5, 7, (int16_t)(10 - fill_h), t->status_bg);
            }
        }
        if (sb.charging) {
            gfx_draw_line(&s_ctx, 186, 6, 184, 10, GFX_RGB(0xFF, 0xFF, 0xFF), 1);
            gfx_draw_line(&s_ctx, 184, 10, 186, 10, GFX_RGB(0xFF, 0xFF, 0xFF), 1);
            gfx_draw_line(&s_ctx, 186, 10, 184, 13, GFX_RGB(0xFF, 0xFF, 0xFF), 1);
        }
    }

    char hm[6];
    size_t pos = 0U;
    ui_fmt_2d(hm, sizeof(hm), &pos, hh);
    ui_fmt_ch(hm, sizeof(hm), &pos, ':');
    ui_fmt_2d(hm, sizeof(hm), &pos, mm);
    int16_t tw = gfx_measure_text(&g_font_ui_bd, hm);
    gfx_draw_text(&s_ctx, (int16_t)(UI_W - 6 - tw), 3, &g_font_ui_bd, hm,
                  (s_theme == UI_THEME_HOLO) ? t->accent : t->text_pri);
}

static void render_toast_if_active(void) {
    if (s_toast[0] == '\0' || s_toast_until_ms == 0U) {
        return;
    }
    const struct ui_theme *t = &s_themes[s_theme];
    int32_t rem = (int32_t)(s_toast_until_ms - ui_srv_uptime_ms());
    if (rem <= 0) {
        return;
    }
    uint8_t a4 = (rem < (int32_t)UI_TOAST_FADE_MS)
               ? (uint8_t)((rem * 13) / (int32_t)UI_TOAST_FADE_MS) : 13U;
    if (a4 == 0U) {
        a4 = 1U;
    }
    int16_t y_off = (rem > (int32_t)UI_TOAST_MS - 120)
                  ? (int16_t)(((int32_t)UI_TOAST_MS - rem) * 14 / 120) : 14;
    int16_t by = (int16_t)(244 - y_off);
    int16_t tw = gfx_measure_text(&g_font_ui_sm, s_toast);
    int16_t bw = (int16_t)(tw + 24);
    if (bw > 224) {
        bw = 224;
    }
    int16_t bx = (int16_t)((UI_W - bw) / 2);
    gfx_fill_round_rect(&s_ctx, bx, by, bw, 26, 12, GFX_RGB(0x10, 0x12, 0x16), a4);
    gfx_round_rect_outline(&s_ctx, bx, by, bw, 26, 12, t->accent);
    ui_draw_centered_text(&s_ctx, (int16_t)(bx + bw / 2), (int16_t)(by + 7),
                          &g_font_ui_sm, s_toast, t->text_pri, t->text_pri);
}

static void render_zoom_transition(void) {
    const struct ui_theme *t = &s_themes[s_theme];
    const struct ui_screen_ops *fg = ui_get_screen_ops(s_trans_fg_scr);

    int32_t frac = s_trans_closing ? (256 - (int32_t)s_trans_eq) : (int32_t)s_trans_eq;
    if (frac < 0) {
        frac = 0;
    }
    if (frac > 256) {
        frac = 256;
    }

    uint8_t scrim_a = (uint8_t)((frac * 9) >> 8);
    int16_t full_h = (int16_t)(UI_H - UI_STATUSBAR_H);
    int16_t cx = (int16_t)(s_trans_src.x + (((0 - (int32_t)s_trans_src.x) * frac + 128) >> 8));
    int16_t cy = (int16_t)(s_trans_src.y + ((((int32_t)UI_STATUSBAR_H - s_trans_src.y) * frac + 128) >> 8));
    int16_t cw = (int16_t)(s_trans_src.w + ((((int32_t)UI_W - s_trans_src.w) * frac + 128) >> 8));
    int16_t ch = (int16_t)(s_trans_src.h + ((((int32_t)full_h - s_trans_src.h) * frac + 128) >> 8));
    if (cw < 16) {
        cw = 16;
    }
    if (ch < 16) {
        ch = 16;
    }
    int16_t rr = (int16_t)(((256 - frac) * 10) >> 8);

    uint8_t snap_a4 = 0U;
    if (s_trans_fb != NULL) {
        if (frac >= 144) {
            snap_a4 = 15U;
        } else if (frac > 16) {
            snap_a4 = (uint8_t)(((frac - 16) * 15 + 64) >> 7);
            if (snap_a4 > 15U) {
                snap_a4 = 15U;
            }
        }
    }

    if (s_trans_bg_fb != NULL && s_ctx.fb != NULL) {
        /* Single-pass dimmed copy of cached bg; skip opaque interior of app snapshot. */
        int16_t hole_y0 = (snap_a4 >= 15U) ? (int16_t)(cy + rr) : UI_H;
        int16_t hole_y1 = (snap_a4 >= 15U) ? (int16_t)(cy + ch - rr) : 0;
        int16_t hole_x0 = (cx < 0) ? 0 : cx;
        int16_t hole_x1 = ((int32_t)cx + cw > UI_W) ? UI_W : (int16_t)(cx + cw);
        for (int16_t row = UI_STATUSBAR_H; row < UI_H; row++) {
            uint16_t *dst = s_ctx.fb + (int32_t)row * UI_W;
            const uint16_t *src = s_trans_bg_fb + (int32_t)row * UI_W;
            if (row >= hole_y0 && row < hole_y1 && hole_x0 < hole_x1) {
                blit_bg_dim_span(dst, src, hole_x0, scrim_a);
                blit_bg_dim_span(dst + hole_x1, src + hole_x1,
                                 (int16_t)(UI_W - hole_x1), scrim_a);
            } else {
                blit_bg_dim_span(dst, src, UI_W, scrim_a);
            }
        }
        if (s_ctx.track_dirty && s_ctx.dirty_cb != NULL) {
            s_ctx.dirty_cb(UI_STATUSBAR_H, UI_H);
        }
    } else {
        const struct ui_screen_ops *bg = ui_get_screen_ops(s_trans_bg_scr);
        if (bg->on_render != NULL) {
            bg->on_render(&s_ctx, 0, 0);
        }
        if (scrim_a > 0U) {
            gfx_fill_rect_a4(&s_ctx, 0, UI_STATUSBAR_H, UI_W, full_h,
                             GFX_RGB(0x00, 0x00, 0x00), scrim_a);
        }
    }

    gfx_set_clip(&s_ctx, 0, UI_STATUSBAR_H, UI_W, UI_H);
    if (s_trans_fb != NULL) {
        if (snap_a4 < 15U) {
            gfx_fill_round_rect(&s_ctx, cx, cy, cw, ch, rr, t->card_bg, 14U);
        }
        if (snap_a4 > 0U) {
            gfx_blit_rgb565_scaled(&s_ctx, cx, cy, cw, ch, rr,
                                   s_trans_fb + ((size_t)UI_STATUSBAR_H * (size_t)UI_W),
                                   UI_W, UI_W, full_h, snap_a4);
        }
        if (rr > 1) {
            gfx_round_rect_outline(&s_ctx, cx, cy, cw, ch, rr,
                                   (snap_a4 == 0U) ? t->accent : t->divider);
        }
    } else if (fg->on_render != NULL) {
        gfx_set_clip(&s_ctx, cx, cy, (int16_t)(cx + cw), (int16_t)(cy + ch));
        fg->on_render(&s_ctx, 0, 0);
        gfx_set_clip(&s_ctx, 0, UI_STATUSBAR_H, UI_W, UI_H);
        gfx_round_rect_outline(&s_ctx, cx, cy, cw, ch, rr, t->accent);
    }

    if (frac < 112 && s_trans_app != NULL && s_trans_app->icon != NULL) {
        const struct gfx_icon_rgb565 *ic = s_trans_app->icon;
        if (cw >= (int16_t)ic->w + 4 && ch >= (int16_t)ic->h + 4) {
            gfx_blit_rgb565_a4(&s_ctx, (int16_t)(cx + (cw - (int16_t)ic->w) / 2),
                               (int16_t)(cy + (ch - (int16_t)ic->h) / 2), ic);
        } else if (cw >= 20 && ch >= 20) {
            gfx_blit_rgb565_a4_half(&s_ctx, (int16_t)(cx + (cw - (int16_t)(ic->w >> 1)) / 2),
                                    (int16_t)(cy + (ch - (int16_t)(ic->h >> 1)) / 2), ic);
        }
    }
    gfx_reset_clip(&s_ctx);
}

#define UI_DIRTY_STATUS  (1U << 0)
#define UI_DIRTY_CONTENT (1U << 1)
#define UI_DIRTY_SHADE   (1U << 2)
#define UI_DIRTY_TOAST   (1U << 3)
#define UI_DIRTY_ALL     (UI_DIRTY_STATUS | UI_DIRTY_CONTENT | UI_DIRTY_SHADE | UI_DIRTY_TOAST)

static void render_volume_panel_if_active(void) {
    if (!s_vol_panel_open) {
        return;
    }
    const struct ui_theme *t = &s_themes[s_theme];
    uint8_t vol = 0U, muted = 0U;
    ui_get_volume_state(&vol, &muted);

    /* Subtle drop shadow + solid Android 4.0 Holo Dark dialog card */
    gfx_fill_round_rect(&s_ctx, (int16_t)(UI_VOL_X - 2), (int16_t)(UI_VOL_Y + 2),
                        (int16_t)(UI_VOL_W + 4), (int16_t)(UI_VOL_H + 2), 4,
                        GFX_RGB(0x00, 0x00, 0x00), 8U);
    gfx_fill_round_rect(&s_ctx, UI_VOL_X, UI_VOL_Y, UI_VOL_W, UI_VOL_H, 2,
                        GFX_RGB(0x1C, 0x1E, 0x22), 15U);
    gfx_rect_outline(&s_ctx, UI_VOL_X, UI_VOL_Y, UI_VOL_W, UI_VOL_H,
                     GFX_RGB(0x42, 0x46, 0x4E));
    gfx_fill_rect(&s_ctx, UI_VOL_X, (int16_t)(UI_VOL_Y + UI_VOL_H - 2),
                  UI_VOL_W, 2, t->accent);

    /* Left authentic AOSP 4.0.4 speaker / mute icon */
    gfx_blit_la4(&s_ctx, (int16_t)(UI_VOL_X + 10), (int16_t)(UI_VOL_Y + 15),
                 (muted || vol == 0U) ? &g_ic_aosp_vol_mute : &g_ic_aosp_vol);

    /* Label + percentage above Holo SeekBar */
    gfx_draw_text(&s_ctx, UI_VOL_SL_X0, (int16_t)(UI_VOL_Y + 7),
                  &g_font_ui_sm, "Volume", GFX_RGB(0xCC, 0xD2, 0xD8));
    char vbuf[8];
    size_t pos = 0U;
    if (muted || vol == 0U) {
        ui_fmt_str(vbuf, sizeof(vbuf), &pos, "Muted");
    } else {
        ui_fmt_u32(vbuf, sizeof(vbuf), &pos, vol);
        ui_fmt_ch(vbuf, sizeof(vbuf), &pos, '%');
    }
    int16_t vw = gfx_measure_text(&g_font_ui_sm, vbuf);
    gfx_draw_text(&s_ctx, (int16_t)(UI_VOL_SL_X0 + UI_VOL_SL_W - vw),
                  (int16_t)(UI_VOL_Y + 7), &g_font_ui_sm, vbuf,
                  (muted || vol == 0U) ? GFX_RGB(0x90, 0x96, 0x9E) : t->accent);

    /* Android 4 Holo SeekBar */
    ui_draw_slider_bar_min(&s_ctx, UI_VOL_SL_X0, (int16_t)(UI_VOL_Y + 24),
                           UI_VOL_SL_W, muted ? 0U : vol, 0U);

    /* Right subtle divider + expandable Sound settings button */
    int16_t rx = (int16_t)(UI_VOL_SL_X0 + UI_VOL_SL_W + 9);
    gfx_fill_rect(&s_ctx, rx, (int16_t)(UI_VOL_Y + 12), 1,
                  (int16_t)(UI_VOL_H - 24), GFX_RGB(0x34, 0x38, 0x40));
    gfx_blit_a4(&s_ctx, (int16_t)(rx + 8), (int16_t)(UI_VOL_Y + 19),
                &g_ic_notify_qs, GFX_RGB(0xC8, 0xCE, 0xD4));
}

static void ui_render_regions(uint8_t mask) {
    if (!s_active || s_display_off || mask == 0U) {
        return;
    }
    int translucent_shade = (s_screen == UI_SCR_HOME || s_screen == UI_SCR_LOCK) ? 1 : 0;
    ui_srv_stats_begin_frame();
    if ((mask & UI_DIRTY_STATUS) != 0U) {
        gfx_set_clip(&s_ctx, 0, 0, UI_W, UI_STATUSBAR_H);
        render_statusbar();
    }
    if ((mask & (UI_DIRTY_CONTENT | UI_DIRTY_SHADE | UI_DIRTY_TOAST)) != 0U) {
        gfx_reset_clip(&s_ctx);
        if ((mask & UI_DIRTY_CONTENT) != 0U) {
            if (s_trans_active) {
                s_shade_bg_valid = 0U;
                s_shade_bg_dirty = 0U;
                if (s_trans_mode == 2U) {
                    render_zoom_transition();
                } else {
                    const struct ui_screen_ops *fg = ui_get_screen_ops(s_trans_fg_scr);
                    if (s_trans_ox > 0 || s_trans_oy > 0) {
                        if (s_trans_bg_fb != NULL && s_ctx.fb != NULL) {
                            int16_t ry1 = (s_trans_oy > 0) ? (int16_t)(UI_STATUSBAR_H + s_trans_oy) : UI_H;
                            int16_t rxw = (s_trans_oy > 0) ? UI_W : ((s_trans_ox > UI_W) ? UI_W : s_trans_ox);
                            if (ry1 > UI_H) {
                                ry1 = UI_H;
                            }
                            for (int16_t row = UI_STATUSBAR_H; row < ry1; row++) {
                                uint16_t *dst = s_ctx.fb + (int32_t)row * UI_W;
                                const uint16_t *src = s_trans_bg_fb + (int32_t)row * UI_W;
                                blit_bg_dim_span(dst, src, rxw, 0U);
                            }
                            if (s_ctx.track_dirty && s_ctx.dirty_cb != NULL && ry1 > UI_STATUSBAR_H) {
                                s_ctx.dirty_cb(UI_STATUSBAR_H, (uint16_t)ry1);
                            }
                        } else {
                            const struct ui_screen_ops *bg = ui_get_screen_ops(s_trans_bg_scr);
                            if (bg->on_render != NULL) {
                                bg->on_render(&s_ctx, 0, 0);
                            }
                        }
                    }
                    if (fg->on_render != NULL) {
                        fg->on_render(&s_ctx, s_trans_ox, s_trans_oy);
                    }
                }
            } else if (!ui_shade_is_opaque(translucent_shade)) {
                if (ui_shade_is_open() && s_trans_bg_fb != NULL && s_ctx.fb != NULL) {
                    if (!s_shade_bg_valid || s_shade_bg_dirty) {
                        capture_screen_to_buf(s_trans_bg_fb, s_screen, 0);
                        s_shade_bg_valid = 1U;
                        s_shade_bg_dirty = 0U;
                    }
                    for (int16_t row = UI_STATUSBAR_H; row < UI_H; row++) {
                        uint16_t *dst = s_ctx.fb + (int32_t)row * UI_W;
                        const uint16_t *src = s_trans_bg_fb + (int32_t)row * UI_W;
                        blit_bg_dim_span(dst, src, UI_W, 0U);
                    }
                    if (s_ctx.track_dirty && s_ctx.dirty_cb != NULL) {
                        s_ctx.dirty_cb(UI_STATUSBAR_H, UI_H);
                    }
                } else {
                    s_shade_bg_valid = 0U;
                    s_shade_bg_dirty = 0U;
                    const struct ui_screen_ops *ops = ui_get_screen_ops(s_screen);
                    if (ops->on_render != NULL) {
                        ops->on_render(&s_ctx, 0, 0);
                    }
                }
            }
        }
        if ((mask & UI_DIRTY_SHADE) != 0U) {
            ui_shade_render(&s_ctx, translucent_shade);
        }
        if ((mask & UI_DIRTY_TOAST) != 0U) {
            render_toast_if_active();
            render_volume_panel_if_active();
        }
    }
    gfx_reset_clip(&s_ctx);
    ui_srv_stats_end_frame();
    ui_srv_present(s_dirty_y0, s_dirty_y1, s_has_dirty);
    s_has_dirty = 0U;
    s_dirty_y0 = 0U;
    s_dirty_y1 = 0U;
    s_render_pending = 0U;
}

void ui_render_all(void) {
    ui_render_regions(UI_DIRTY_ALL);
}

/* ---------- Animation & Timers ---------- */

static int anim_needed(void) {
    if (!s_active || s_display_off) {
        return 0;
    }
    if (s_trans_active || s_anim_req || ui_shade_is_active()) {
        return 1;
    }
    if (s_toast[0] != '\0') {
        int32_t rem = (int32_t)(s_toast_until_ms - ui_srv_uptime_ms());
        if (rem > 0 && (rem <= (int32_t)UI_TOAST_FADE_MS + 16 ||
                        rem > (int32_t)(UI_TOAST_MS - 140))) {
            return 1;
        }
    }
    return 0;
}

void ui_sync_anim_timer(void) {
    if (!s_timer_ready) {
        return;
    }
    int need = anim_needed();
    if (need && s_anim_timer_id == 0U) {
        (void)ui_srv_timer_add(UI_ANIM_STEP_MS, 1,
                               UI_TIMER_ANIM_CK, &s_anim_timer_id);
    } else if (!need && s_anim_timer_id != 0U) {
        ui_srv_timer_cancel(s_anim_timer_id);
        s_anim_timer_id = 0U;
    }
}

void ui_show_toast(const char *msg) {
    if (s_toast_fade_timer_id != 0U) {
        ui_srv_timer_cancel(s_toast_fade_timer_id);
        s_toast_fade_timer_id = 0U;
    }
    if (msg == NULL) {
        s_toast[0] = '\0';
        s_toast_until_ms = 0U;
        ui_sync_anim_timer();
        return;
    }
    size_t i = 0U;
    while (msg[i] != '\0' && i + 1U < sizeof(s_toast)) {
        s_toast[i] = msg[i];
        i++;
    }
    s_toast[i] = '\0';
    s_toast_until_ms = ui_srv_uptime_ms() + UI_TOAST_MS;
    if (s_toast_until_ms == 0U) {
        s_toast_until_ms = 1U;
    }
    if (s_timer_ready) {
        (void)ui_srv_timer_add(UI_TOAST_MS - UI_TOAST_FADE_MS, 0,
                               UI_TIMER_TOAST_FADE_CK, &s_toast_fade_timer_id);
    }
    ui_sync_anim_timer();
    ui_render_all();
}

static void on_anim_tick(void) {
    uint32_t now = ui_srv_uptime_ms();
    uint8_t dirty_mask = 0U;

    if (s_trans_active) {
        dirty_mask |= UI_DIRTY_CONTENT | UI_DIRTY_SHADE | UI_DIRTY_TOAST;
        uint32_t el = now - s_trans_start_ms;
        uint32_t p = (el >= UI_TRANS_MS) ? 256U : ((el * 328U) >> 8);
        if (p > 256U) {
            p = 256U;
        }
        uint32_t eq = ui_ease_out_q8(p);
        s_trans_eq = eq;
        if (s_trans_mode == 1U) {
            int16_t full = UI_H - UI_STATUSBAR_H;
            s_trans_oy = s_trans_closing
                       ? (int16_t)((full * (int32_t)eq) >> 8)
                       : (int16_t)(full - ((full * (int32_t)eq) >> 8));
        } else if (s_trans_mode == 0U) {
            s_trans_ox = s_trans_closing
                       ? (int16_t)((UI_W * (int32_t)eq) >> 8)
                       : (int16_t)(UI_W - ((UI_W * (int32_t)eq) >> 8));
        }
        if (p >= 256U) {
            s_trans_active = 0U;
            s_trans_ox = 0;
            s_trans_oy = 0;
        }
    }

    int shade_was_active = ui_shade_is_active();
    int shade_more = ui_shade_anim();
    if (shade_was_active || shade_more) {
        dirty_mask |= UI_DIRTY_CONTENT | UI_DIRTY_SHADE | UI_DIRTY_TOAST;
    }

    const struct ui_screen_ops *ops = ui_get_screen_ops(s_screen);
    s_render_pending = 0U;
    s_anim_req = (ops->on_anim != NULL) ? (uint8_t)(ops->on_anim(now) ? 1U : 0U) : 0U;
    if (s_render_pending) {
        dirty_mask |= UI_DIRTY_CONTENT | UI_DIRTY_SHADE | UI_DIRTY_TOAST;
    }

    if (s_toast[0] != '\0') {
        int32_t rem = (int32_t)(s_toast_until_ms - now);
        if (rem <= 0) {
            s_toast[0] = '\0';
            s_toast_until_ms = 0U;
            dirty_mask |= UI_DIRTY_CONTENT | UI_DIRTY_SHADE | UI_DIRTY_TOAST;
        } else if (rem <= (int32_t)UI_TOAST_FADE_MS + 16 ||
                   rem > (int32_t)(UI_TOAST_MS - 140)) {
            dirty_mask |= UI_DIRTY_CONTENT | UI_DIRTY_SHADE | UI_DIRTY_TOAST;
        }
    }

    if (dirty_mask != 0U) {
        ui_render_regions(dirty_mask);
    }
    ui_sync_anim_timer();
}

void ui_handle_timer(const struct ipc_msg *msg) {
    if (msg == NULL || msg->type != IPC_MSG_TIMER_ALARM || !s_active) {
        return;
    }
    if (msg->arg[1] == UI_TIMER_HOME_LONG_CK) {
        s_home_timer_id = 0U;
        if (!s_display_off && s_home_key_down && s_screen != UI_SCR_LOCK) {
            s_home_long_fired = 1U;
            ui_shade_reset();
            ui_push_screen(UI_SCR_RECENTS);
        }
        return;
    }
    if (s_display_off) {
        return;
    }
    if (msg->arg[1] == UI_TIMER_VOL_CK) {
        s_vol_timer_id = 0U;
        if (!s_vol_drag && s_vol_panel_open) {
            s_vol_panel_open = 0U;
            ui_render_all();
        }
        return;
    }
    if (msg->arg[1] == UI_TIMER_TOAST_FADE_CK) {
        s_toast_fade_timer_id = 0U;
        ui_sync_anim_timer();
        return;
    }
    if (msg->arg[1] == UI_TIMER_ANIM_CK) {
        on_anim_tick();
        return;
    }
    if (msg->arg[1] != UI_TIMER_SEC_CK) {
        return;
    }
    int need_full_render = 0;
    if (s_toast[0] != '\0' && (int32_t)(ui_srv_uptime_ms() - s_toast_until_ms) >= 0) {
        s_toast[0] = '\0';
        s_toast_until_ms = 0U;
        need_full_render = 1;
    }
    if (s_anim_timer_id != 0U) {
        if (need_full_render) {
            ui_render_all();
        }
        return;
    }

    struct ui_status_snap sb;
    ui_srv_get_status_bar(&sb);
    uint32_t cur_min = (uint32_t)sb.hh * 60U + (uint32_t)sb.mm;
    uint8_t cur_usb = sb.usb_cfg;
    uint8_t cur_bat = sb.bat_valid ? sb.bat_pct : 0xFFU;
    uint8_t cur_wifi_lvl = wifi_signal_level_vals(sb.wifi_link_state, sb.wifi_rssi_dbm);

    int sb_dirty = (!need_full_render &&
                    (cur_min != s_last_min || cur_usb != s_last_usb ||
                     cur_bat != s_last_bat_pct || sb.charging != s_last_chg ||
                     sb.charge_full != s_last_chg_full ||
                     sb.wifi_link_state != s_last_wifi_st || cur_wifi_lvl != s_last_wifi_lvl ||
                     sb.wifi_ip != s_last_wifi_ip));

    if (!ui_shade_is_open()) {
        const struct ui_screen_ops *ops = ui_get_screen_ops(s_screen);
        if (ops->on_tick_1s != NULL) {
            s_render_pending = 0U;
            ops->on_tick_1s();
            if (s_render_pending) {
                need_full_render = 1;
            }
        }
    } else if (sb_dirty) {
        s_shade_bg_dirty = 1U;
        need_full_render = 1;
    }

    if (need_full_render) {
        ui_render_regions(sb_dirty ? UI_DIRTY_ALL
                                   : (uint8_t)(UI_DIRTY_CONTENT | UI_DIRTY_SHADE | UI_DIRTY_TOAST));
    } else if (sb_dirty) {
        ui_notify_sync_system();
        ui_render_regions(UI_DIRTY_STATUS);
    }
}

/* ---------- Display Sleep / Wake & Input Dispatch ---------- */

void ui_on_pm_dim(uint8_t *out_bl_pct) {
    uint8_t dim_bl = (s_backlight < 10U) ? s_backlight : 10U;
    s_hw_backlight = dim_bl;
    if (out_bl_pct != NULL) {
        *out_bl_pct = dim_bl;
    }
}

void ui_on_pm_undim(uint8_t *out_bl_pct) {
    s_hw_backlight = s_backlight;
    if (out_bl_pct != NULL) {
        *out_bl_pct = s_backlight;
    }
}

void ui_on_pm_sleep(void) {
    if (s_display_off) {
        return;
    }
    s_display_off = 1;
    s_home_key_down = 0U;
    s_home_long_fired = 0U;
    s_toast[0] = '\0';
    s_toast_until_ms = 0U;
    s_vol_panel_open = 0U;
    s_vol_drag = 0U;
    if (s_vol_timer_id != 0U) {
        ui_srv_timer_cancel(s_vol_timer_id);
        s_vol_timer_id = 0U;
    }
    ui_shade_reset();
    if (s_home_timer_id != 0U) {
        ui_srv_timer_cancel(s_home_timer_id);
        s_home_timer_id = 0U;
    }
    if (s_toast_fade_timer_id != 0U) {
        ui_srv_timer_cancel(s_toast_fade_timer_id);
        s_toast_fade_timer_id = 0U;
    }
    if (s_sec_timer_id != 0U) {
        ui_srv_timer_cancel(s_sec_timer_id);
        s_sec_timer_id = 0U;
    }
    ui_sync_anim_timer();
}

void ui_on_pm_wake(uint8_t *out_bl_pct) {
    s_display_off = 0;
    if (s_timer_ready && s_sec_timer_id == 0U && s_active) {
        (void)ui_srv_timer_add(1000U, 1, UI_TIMER_SEC_CK, &s_sec_timer_id);
    }
    ui_open_lockscreen();
    s_hw_backlight = s_backlight;
    if (out_bl_pct != NULL) {
        *out_bl_pct = s_backlight;
    }
}

static void ui_sleep_display(void) {
    if (s_display_off) {
        return;
    }
    ui_srv_sleep_display();
}

static void ui_wake_display(void) {
    if (!s_display_off) {
        return;
    }
    ui_srv_wake_display();
}

void ui_handle_input(const struct ipc_msg *msg) {
    if (!s_active || msg == NULL) {
        return;
    }

    if (msg->type == IPC_MSG_KEY_DOWN && msg->arg[0] == UI_KEY_POWER) {
        if (s_display_off) {
            ui_wake_display();
        } else {
            ui_sleep_display();
        }
        return;
    }

    if (s_display_off) {
        if (msg->type == IPC_MSG_KEY_DOWN && msg->arg[0] == UI_KEY_HOME) {
            ui_wake_display();
        }
        return;
    }

    if (msg->type == IPC_MSG_KEY_DOWN && msg->arg[0] == UI_KEY_HOME) {
        s_home_key_down = 1U;
        s_home_long_fired = 0U;
        if (s_home_timer_id != 0U) {
            ui_srv_timer_cancel(s_home_timer_id);
            s_home_timer_id = 0U;
        }
        if (s_timer_ready && s_screen != UI_SCR_LOCK) {
            (void)ui_srv_timer_add(UI_HOME_LONG_MS, 0,
                                   UI_TIMER_HOME_LONG_CK, &s_home_timer_id);
        }
        return;
    }

    if (msg->type == IPC_MSG_KEY_UP && msg->arg[0] == UI_KEY_HOME) {
        if (s_home_timer_id != 0U) {
            ui_srv_timer_cancel(s_home_timer_id);
            s_home_timer_id = 0U;
        }
        if (s_home_key_down && !s_home_long_fired) {
            if (ui_shade_is_open()) {
                ui_shade_close(1);
                ui_sync_anim_timer();
            } else if (s_screen != UI_SCR_LOCK) {
                ui_go_back();
            }
        }
        s_home_key_down = 0U;
        s_home_long_fired = 0U;
        return;
    }

    if (msg->type == IPC_MSG_KEY_DOWN) {
        if (msg->arg[0] == UI_KEY_VOL_UP) {
            ui_step_volume(10);
            return;
        }
        if (msg->arg[0] == UI_KEY_VOL_DN) {
            ui_step_volume(-10);
            return;
        }
    }

    if (s_vol_panel_open) {
        if (msg->type == IPC_MSG_TOUCH_MOVE && s_vol_drag) {
            int16_t x = (int16_t)msg->arg[0];
            uint8_t pct = ui_slider_pct_from_x_min(x, UI_VOL_SL_X0, UI_VOL_SL_W, 0U);
            ui_apply_volume(pct, (pct == 0U) ? 1U : 0U);
            return;
        }
        if (msg->type == IPC_MSG_TOUCH_UP && s_vol_drag) {
            s_vol_drag = 0U;
            ui_arm_vol_timer();
            return;
        }
        if (msg->type == IPC_MSG_TOUCH_DOWN) {
            int16_t x = (int16_t)msg->arg[0];
            int16_t y = (int16_t)msg->arg[1];
            if (x >= UI_VOL_X && x < UI_VOL_X + UI_VOL_W &&
                y >= UI_VOL_Y && y < UI_VOL_Y + UI_VOL_H) {
                if (x < UI_VOL_SL_X0 - 4) {
                    uint8_t cur = 0U, muted = 0U;
                    ui_get_volume_state(&cur, &muted);
                    ui_apply_volume(cur, muted ? 0U : 1U);
                } else if (x >= UI_VOL_SL_X0 + UI_VOL_SL_W + 6) {
                    if (s_screen != UI_SCR_LOCK) {
                        s_vol_panel_open = 0U;
                        s_vol_drag = 0U;
                        if (s_vol_timer_id != 0U) {
                            ui_srv_timer_cancel(s_vol_timer_id);
                            s_vol_timer_id = 0U;
                        }
                        ui_settings_jump(UI_SET_PAGE_SOUND);
                    }
                } else {
                    s_vol_drag = 1U;
                    uint8_t pct = ui_slider_pct_from_x_min(x, UI_VOL_SL_X0, UI_VOL_SL_W, 0U);
                    ui_apply_volume(pct, (pct == 0U) ? 1U : 0U);
                }
                return;
            }
            s_vol_panel_open = 0U;
            s_vol_drag = 0U;
            if (s_vol_timer_id != 0U) {
                ui_srv_timer_cancel(s_vol_timer_id);
                s_vol_timer_id = 0U;
            }
            ui_render_all();
        }
    }

    if (ui_shade_is_open()) {
        if (msg->type == IPC_MSG_TOUCHKEY_DOWN) {
            if (msg->arg[0] == UI_BEZEL_BACK) {
                ui_shade_close(1);
                ui_sync_anim_timer();
            } else if (msg->arg[0] == UI_BEZEL_MENU && s_screen != UI_SCR_LOCK) {
                ui_set_theme((s_theme == UI_THEME_GINGERBREAD) ? UI_THEME_HOLO : UI_THEME_GINGERBREAD);
            }
            return;
        }
    }

    if (s_screen != UI_SCR_LOCK &&
        msg->type == IPC_MSG_TOUCHKEY_DOWN && msg->arg[0] == UI_BEZEL_BACK) {
        if (s_screen == UI_SCR_HOME || s_screen == UI_SCR_DRAWER) {
            ui_go_back();
        } else {
            ui_close_to_home();
        }
        return;
    }

    s_render_pending = 0U;
    s_anim_req = 0U;
    if (ui_shade_handle_input(msg)) {
        if (s_anim_req) {
            ui_sync_anim_timer();
        }
        if (s_render_pending) {
            ui_render_all();
        }
        return;
    }

    if (s_screen == UI_SCR_LOCK) {
        const struct ui_screen_ops *lops = ui_get_screen_ops(UI_SCR_LOCK);
        if (lops->on_input != NULL) {
            s_render_pending = 0U;
            (void)lops->on_input(msg);
            if (s_render_pending) {
                ui_render_all();
            }
            ui_sync_anim_timer();
        }
        return;
    }

    const struct ui_screen_ops *ops = ui_get_screen_ops(s_screen);
    int handled = 0;
    s_render_pending = 0U;
    s_anim_req = 0U;
    if (ops->on_input != NULL) {
        handled = ops->on_input(msg);
    }

    if (!handled) {
        if (msg->type == IPC_MSG_TOUCHKEY_DOWN && msg->arg[0] == UI_BEZEL_MENU) {
            if (s_screen == UI_SCR_HOME) {
                ui_push_screen(UI_SCR_SETTINGS);
                return;
            }
        }
    }

    if (s_anim_req) {
        ui_sync_anim_timer();
    }
    if (s_render_pending) {
        ui_render_all();
    }
}

/* ---------- Public Lifecycle ---------- */

int ui_init(void) {
    uint16_t *fb = ui_srv_fb_ptr();
    if (fb == NULL) {
        return -1;
    }
    static uint8_t s_wp_inited;
    if (!s_wp_inited) {
        ui_wallpaper_init_fb(s_wp_fb_buf);
        s_wp_inited = 1U;
    }
    s_trans_fb = s_trans_fb_buf;
    s_trans_bg_fb = s_trans_bg_fb_buf;
    s_has_dirty = 0U;
    s_dirty_y0 = 0U;
    s_dirty_y1 = 0U;
    gfx_init(&s_ctx, fb, UI_W, UI_H, 1);
    gfx_set_dirty_cb(&s_ctx, on_dirty_band);

    s_timer_ready = 1U;
    if (s_sec_timer_id == 0U) {
        (void)ui_srv_timer_add(1000U, 1, UI_TIMER_SEC_CK, &s_sec_timer_id);
    }

    s_ready = 1;
    s_active = 1;
    s_display_off = 0;
    s_stack[0] = UI_SCR_HOME;
    s_stack_len = 1U;
    s_screen = UI_SCR_HOME;
    ui_notify_reset();
    ui_notify_sync_system();
    ui_shade_reset();
    s_hw_backlight = s_backlight;
    ui_srv_sync_state(s_active, s_theme, s_backlight);
    for (uint32_t i = 0U; i < (uint32_t)UI_SCR_COUNT; i++) {
        const struct ui_screen_ops *ops = ui_get_screen_ops((enum ui_screen)i);
        if (ops->on_reset != NULL) {
            ops->on_reset();
        }
    }
    ui_get_screen_ops(UI_SCR_HOME)->on_enter();
    ui_render_all();
    ui_srv_log("[UI] Modular Gingerbread/Holo compositor active (240x320, 62fps anim / 0fps idle)\n");
    return 0;
}

void ui_set_enabled(int on) {
    if (!s_ready) {
        return;
    }
    s_active = on ? 1 : 0;
    ui_srv_sync_state(s_active, s_theme, s_backlight);
    if (s_active) {
        ui_shade_close(0);
        ui_get_screen_ops(s_screen)->on_enter();
        ui_render_all();
    }
    ui_sync_anim_timer();
}

int ui_is_active(void) {
    return s_active;
}

void ui_set_theme(enum ui_theme_id theme) {
    if ((uint32_t)theme >= (uint32_t)UI_THEME_COUNT) {
        return;
    }
    s_theme = theme;
    s_shade_bg_dirty = 1U;
    ui_srv_sync_state(s_active, s_theme, s_backlight);
    ui_notify_sync_system();
    if (s_active) {
        ui_render_all();
    }
}

enum ui_theme_id ui_get_theme(void) {
    return s_theme;
}
