/*
 * ui_main.c - Event-driven CM 13.0 UI server, registry router, long-press
 * detector, smooth volume animations, and multi-mode two-layer compositor.
 */
#include "ui_priv.h"

/* Theme 0: CM 13.0 Material Light */
static const struct ui_theme s_theme_light = {
    .status_bg    = CM_TEAL_800,
    .primary      = CM_TEAL_500,
    .accent       = CM_TEAL_500,
    .bg           = CM_GREY_50,
    .surface      = CM_WHITE,
    .surface_alt  = CM_GREY_200,
    .divider      = CM_GREY_300,
    .text         = CM_TEXT_LIGHT_PRI,
    .muted        = CM_TEXT_LIGHT_SEC,
    .sw_off_track = CM_GREY_400,
    .sw_off_thumb = GFX_HEX(0xF1F1F1U),
    .sw_on_track  = CM_SWITCH_ACCENT,
    .is_dark      = 0U,
};

/* Theme 1: CM 13.0 Material Dark */
static const struct ui_theme s_theme_dark = {
    .status_bg    = CM_BLACK,
    .primary      = CM_GREY_900,
    .accent       = CM_TEAL_200,
    .bg           = CM_GREY_850,
    .surface      = CM_GREY_800,
    .surface_alt  = CM_BG_SEC,
    .divider      = GFX_HEX(0x4F4F4FU),
    .text         = CM_WHITE,
    .muted        = CM_TEXT_DARK_SEC,
    .sw_off_track = GFX_HEX(0x616161U),
    .sw_off_thumb = CM_GREY_400,
    .sw_on_track  = CM_TEAL_700,
    .is_dark      = 1U,
};

static const struct ui_app_desc *const s_apps[] = {
    &g_app_settings,
    &g_app_clock,
    &g_app_sysmon,
    &g_app_console,
    &g_app_calc,
    &g_app_touch,
    &g_app_fmradio,
    &g_app_audio,
};
#define APP_COUNT ((uint32_t)(sizeof(s_apps) / sizeof(s_apps[0])))

enum ui_trans_kind {
    TRANS_NONE       = 0,
    TRANS_APP_OPEN   = 1,
    TRANS_APP_CLOSE  = 2,
    TRANS_SLIDE_PUSH = 3,
    TRANS_SLIDE_POP  = 4,
    TRANS_UNLOCK     = 5
};

/* Off-screen compositor buffers in .user.bss (300 KiB NOLOAD, 0 B in .bin). */
static uint16_t s_layer_prev[UI_W * UI_H];
static uint16_t s_layer_next[UI_W * UI_H];

static struct gfx_ctx s_gfx;
static uint32_t s_theme_idx;
static uint8_t  s_locked = 1U;
static uint8_t  s_sleeping;
static uint8_t  s_enabled = 1U;
static uint8_t  s_bl_pct = 70U;
static uint8_t  s_dirty_full = 1U;
static uint8_t  s_band_valid;
static int16_t  s_band_y0;
static int16_t  s_band_y1;
static uint8_t  s_under_stale;

struct nav_entry {
    enum ui_screen_id id;
    uint8_t           is_subpage;
};
#define UI_STACK_MAX 8U
static struct nav_entry  s_stack[UI_STACK_MAX];
static uint8_t           s_stack_len;
static enum ui_screen_id s_cur = UI_SCR_LOCK;

static struct ui_abi_stats s_stats;
static struct ui_abi_rtc   s_rtc;
static uint8_t  s_stats_ok;
static uint8_t  s_rtc_ok;
static uint32_t s_last_1s_ms;
static uint32_t s_frame_now_ms;
static uint32_t s_poll_req_ms;

/* Centralized touch gesture & long-press state. */
static int16_t  s_g_down_x;
static int16_t  s_g_down_y;
static int16_t  s_g_last_x;
static int16_t  s_g_last_y;
static int16_t  s_g_cur_x;
static int16_t  s_g_cur_y;
static int16_t  s_g_step_dy;
static uint8_t  s_g_is_drag;
static uint8_t  s_g_down;
static uint8_t  s_g_long_fired;
static uint32_t s_g_down_ms;

/* Transient overlays & smooth animations. */
static char     s_toast[48];
static uint32_t s_toast_until_ms;

static uint8_t  s_vol_open;
static uint8_t  s_vol_showing;
static uint8_t  s_vol_hiding;
static uint8_t  s_vol_val = 70U;
static uint32_t s_vol_disp_q4 = 70U << 4;
static uint8_t  s_vol_muted;
static uint8_t  s_vol_is_fm;
static uint32_t s_vol_until_ms;
static uint32_t s_vol_anim_start_ms;
static uint32_t s_vol_hide_start_ms;

static uint8_t  s_shade_anim_active;
static uint8_t  s_shade_snap_ok;
static int16_t  s_shade_cur_h;
static int16_t  s_shade_from_h;
static int16_t  s_shade_to_h;
static uint8_t  s_shade_cur_scrim;
static uint8_t  s_shade_from_scrim;
static uint8_t  s_shade_to_scrim;
static uint32_t s_shade_anim_start_ms;

static uint8_t  s_ripple_active;
static int16_t  s_ripple_x;
static int16_t  s_ripple_y;
static uint32_t s_ripple_start_ms;

static enum ui_trans_kind s_trans_kind = TRANS_NONE;
static uint32_t           s_trans_start_ms;
static uint8_t            s_slide_captured;

#define LONG_PRESS_MS   450U
#define ANIM_SHADE_OPEN 220U
#define ANIM_SHADE_CLS  180U
#define ANIM_VOL_IN     140U
#define ANIM_VOL_OUT    140U
#define ANIM_RIPPLE_MS  160U
#define ANIM_OPEN_MS    200U
#define ANIM_CLOSE_MS   160U
#define ANIM_SLIDE_PUSH 190U
#define ANIM_SLIDE_POP  170U
#define ANIM_UNLOCK_MS  220U
#define ANIM_TRANS_Y    24

static const struct ui_app_desc *find_app(enum ui_screen_id id) {
    for (uint32_t i = 0U; i < APP_COUNT; i++) {
        if (s_apps[i]->id == id) return s_apps[i];
    }
    return NULL;
}

uint32_t ui_srv_app_count(void) { return APP_COUNT; }
const struct ui_app_desc *ui_srv_app_at(uint32_t idx) { return (idx < APP_COUNT) ? s_apps[idx] : NULL; }
uint16_t *ui_priv_layer_prev(void) { return s_layer_prev; }
uint16_t *ui_priv_layer_next(void) { return s_layer_next; }
int ui_priv_is_transitioning(void) { return (s_trans_kind != TRANS_NONE) ? 1 : 0; }
int ui_srv_is_volume_open(void)    { return s_vol_open ? 1 : 0; }

/* ---- Gesture & core query API -------------------------------------------- */

int     ui_srv_gesture_is_tap(void)  { return s_g_is_drag ? 0 : 1; }
int     ui_srv_gesture_is_drag(void) { return s_g_is_drag ? 1 : 0; }
int16_t ui_srv_gesture_dx(void)      { return (int16_t)(s_g_cur_x - s_g_down_x); }
int16_t ui_srv_gesture_dy(void)      { return (int16_t)(s_g_cur_y - s_g_down_y); }
int16_t ui_srv_gesture_step_dy(void) { return s_g_step_dy; }

const struct ui_theme *ui_srv_theme(void) { return s_theme_idx ? &s_theme_dark : &s_theme_light; }
uint32_t ui_srv_theme_idx(void) { return s_theme_idx; }

void ui_srv_set_theme(uint32_t theme_idx) {
    s_theme_idx = theme_idx ? 1U : 0U;
    s_under_stale = 1U;
    ui_srv_invalidate();
}

int ui_srv_is_locked(void) { return s_locked ? 1 : 0; }
enum ui_screen_id ui_srv_current_screen(void) { return s_cur; }
int ui_srv_is_subpage(void) { return (s_stack_len > 0U && s_stack[s_stack_len - 1U].is_subpage) ? 1 : 0; }
uint8_t ui_srv_get_backlight(void) { return s_bl_pct; }

void ui_srv_set_backlight(uint8_t pct) {
    if (pct < 5U) pct = 5U;
    if (pct > 100U) pct = 100U;
    s_bl_pct = pct;
    (void)ui_plat_set_bl(pct);
}

uint32_t ui_srv_now_ms(void) { return ui_plat_time_ms(); }
uint32_t ui_srv_frame_now_ms(void) { return s_frame_now_ms; }

void ui_srv_request_frame(uint32_t ms) {
    if (ms == 0U) ms = 1U;
    if (s_poll_req_ms == 0U || ms < s_poll_req_ms) {
        s_poll_req_ms = ms;
    }
}

void ui_srv_invalidate(void) {
    s_dirty_full = 1U;
    s_band_valid = 0U;
}

void ui_srv_invalidate_band(int16_t y0, int16_t y1) {
    if (s_dirty_full) return;
    if (y0 < 0) y0 = 0;
    if (y1 > UI_H) y1 = UI_H;
    if (y0 >= y1) return;
    if (!s_band_valid) {
        s_band_y0 = y0;
        s_band_y1 = y1;
        s_band_valid = 1U;
    } else {
        if (y0 < s_band_y0) s_band_y0 = y0;
        if (y1 > s_band_y1) s_band_y1 = y1;
    }
}

int32_t ui_srv_ctl(uint32_t cmd, void *buf, uint32_t len) {
    return ui_plat_ctl(cmd, buf, len);
}

void ui_srv_notify_wifi_changed(void) {
    ui_shell_sync_quick_state();
    ui_srv_invalidate_band(0, UI_STATUS_H);
}

/* ---- Wallpaper public wrappers ------------------------------------------- */

uint32_t    ui_srv_wp_count(void)        { return ui_wp_count(); }
const char *ui_srv_wp_name(uint32_t idx) { return ui_wp_name(idx); }
uint32_t    ui_srv_wp_get(void)          { return ui_wp_get(); }
void        ui_srv_wp_set(uint32_t idx)  { ui_wp_set(idx); s_under_stale = 1U; }
void        ui_srv_open_wallpaper_picker(void) { ui_srv_open_child(UI_SCR_WALLPAPER, 0); }

void ui_srv_refresh_caches(void) {
    if (ui_plat_ctl(UI_CTL_GET_STATS, &s_stats, sizeof(s_stats)) == 0) {
        s_stats_ok = 1U;
        if (s_stats.backlight_pct > 0U) s_bl_pct = s_stats.backlight_pct;
    }
    if (ui_plat_ctl(UI_CTL_GET_RTC, &s_rtc, sizeof(s_rtc)) == 0) {
        s_rtc_ok = 1U;
    }
}

int ui_srv_get_stats(struct ui_abi_stats *out) {
    if (out == NULL) return -1;
    if (!s_stats_ok) {
        for (size_t i = 0U; i < sizeof(*out); i++) ((uint8_t *)out)[i] = 0U;
        return -1;
    }
    *out = s_stats;
    return 0;
}

int ui_srv_get_rtc(struct ui_abi_rtc *out) {
    if (out == NULL) return -1;
    if (!s_rtc_ok) {
        for (size_t i = 0U; i < sizeof(*out); i++) ((uint8_t *)out)[i] = 0U;
        return -1;
    }
    *out = s_rtc;
    return 0;
}

/* ---- Rendering helpers & compositor -------------------------------------- */

static void draw_screen_by_id(enum ui_screen_id id, struct gfx_ctx *ctx) {
    if (id == UI_SCR_LOCK) {
        ui_lock_draw(ctx);
        return;
    }
    if (id == UI_SCR_HOME) {
        ui_launcher_draw(ctx);
        return;
    }
    if (id == UI_SCR_WALLPAPER) {
        ui_wp_picker_draw(ctx);
        return;
    }
    const struct ui_app_desc *app = find_app(id);
    if (app != NULL && app->on_draw != NULL) {
        app->on_draw(ctx);
    } else {
        ui_launcher_draw(ctx);
    }
}

static void render_screen_to_buf(enum ui_screen_id id, uint16_t *dst) {
    struct gfx_ctx tmp;
    gfx_init(&tmp, dst, UI_W, UI_H);
    draw_screen_by_id(id, &tmp);
}

static void copy_buf_full(uint16_t *dst, const uint16_t *src) {
    uint32_t *d32 = (uint32_t *)(void *)dst;
    const uint32_t *s32 = (const uint32_t *)(const void *)src;
    uint32_t n32 = (uint32_t)(UI_W * UI_H) >> 1;
    uint32_t i = 0U;
    while (i + 3U < n32) {
        d32[i]      = s32[i];
        d32[i + 1U] = s32[i + 1U];
        d32[i + 2U] = s32[i + 2U];
        d32[i + 3U] = s32[i + 3U];
        i += 4U;
    }
    while (i < n32) {
        d32[i] = s32[i];
        i++;
    }
}

static void ensure_shade_snapshot(void) {
    if (!s_shade_snap_ok || s_under_stale) {
        if (s_trans_kind == TRANS_NONE && !s_under_stale && s_gfx.fb != NULL &&
            s_shade_cur_h == 0 && !s_vol_open && s_toast[0] == '\0') {
            copy_buf_full(s_layer_prev, s_gfx.fb);
        } else {
            render_screen_to_buf(s_cur, s_layer_prev);
        }
        s_shade_snap_ok = 1U;
        s_under_stale = 0U;
    }
}

static void trigger_ripple(int16_t x, int16_t y) {
    s_ripple_active = 1U;
    s_ripple_x = x;
    s_ripple_y = y;
    s_ripple_start_ms = ui_plat_time_ms();
    ui_srv_request_frame(UI_FRAME_MS);
    ui_srv_invalidate_band((int16_t)(y - 26), (int16_t)(y + 26));
}

void ui_srv_toast(const char *msg) {
    if (msg == NULL) return;
    ui_strcpy(s_toast, msg, sizeof(s_toast));
    s_toast_until_ms = ui_plat_time_ms() + 1800U;
    ui_srv_invalidate_band(UI_H - 48, UI_H);
}

void ui_srv_show_volume(uint8_t vol, int muted, int is_fm) {
    uint32_t now = ui_plat_time_ms();
    if (!s_vol_open || s_vol_hiding) {
        s_vol_anim_start_ms = now;
        s_vol_showing = 1U;
        s_vol_hiding = 0U;
        s_vol_disp_q4 = (uint32_t)vol << 4;
    }
    s_vol_open = 1U;
    s_vol_val = vol;
    s_vol_muted = muted ? 1U : 0U;
    s_vol_is_fm = is_fm ? 1U : 0U;
    s_vol_until_ms = now + 2000U;
    ui_srv_request_frame(UI_FRAME_MS);
    ui_srv_invalidate_band(UI_STATUS_H, UI_STATUS_H + 58);
}

static uint8_t target_scrim(enum ui_shade_mode mode) {
    if (mode == UI_SHADE_QS) return 11U;
    if (mode == UI_SHADE_NOTIF) return 9U;
    return 0U;
}

void ui_srv_open_shade(enum ui_shade_mode mode) {
    enum ui_shade_mode prev = ui_shell_get_shade_mode();
    if (mode != UI_SHADE_CLOSED && ui_launcher_cancel_swipe()) {
        s_under_stale = 1U;
        s_shade_snap_ok = 0U;
    }
    if (mode != UI_SHADE_CLOSED && (!s_shade_snap_ok || prev == UI_SHADE_CLOSED)) {
        ensure_shade_snapshot();
    }
    if (ui_shell_shade_drag_active()) {
        s_shade_from_h = ui_shell_shade_drag_h();
        s_shade_from_scrim = s_shade_cur_scrim;
    } else if (s_shade_anim_active) {
        s_shade_from_h = s_shade_cur_h;
        s_shade_from_scrim = s_shade_cur_scrim;
    } else {
        s_shade_from_h = (int16_t)ui_shell_shade_panel_h(prev);
        s_shade_from_scrim = target_scrim(prev);
    }
    s_shade_to_h = (int16_t)ui_shell_shade_panel_h(mode);
    s_shade_to_scrim = target_scrim(mode);
    s_shade_anim_start_ms = ui_plat_time_ms();
    s_shade_anim_active = (s_shade_from_h != s_shade_to_h ||
                           s_shade_from_scrim != s_shade_to_scrim) ? 1U : 0U;
    if (s_shade_anim_active) {
        ui_srv_request_frame(UI_FRAME_MS);
    } else if (mode == UI_SHADE_CLOSED) {
        s_shade_cur_h = 0;
        s_shade_cur_scrim = 0U;
        s_shade_snap_ok = 0U;
    }
    ui_shell_set_shade_mode(mode);
    ui_srv_invalidate();
}

void ui_srv_close_shade(void) { ui_srv_open_shade(UI_SHADE_CLOSED); }

void ui_srv_toggle_shade(void) {
    enum ui_shade_mode m = ui_shell_get_shade_mode();
    if (m == UI_SHADE_CLOSED) ui_srv_open_shade(UI_SHADE_NOTIF);
    else if (m == UI_SHADE_NOTIF) ui_srv_open_shade(UI_SHADE_QS);
    else ui_srv_open_shade(UI_SHADE_CLOSED);
}

int ui_srv_is_shade_open(void) {
    return (ui_shell_get_shade_mode() != UI_SHADE_CLOSED ||
            s_shade_anim_active || ui_shell_shade_drag_active()) ? 1 : 0;
}

enum ui_shade_mode ui_srv_get_shade_mode(void) { return ui_shell_get_shade_mode(); }

void ui_srv_adjust_volume(int delta) {
    if (s_cur == UI_SCR_FMRADIO) {
        struct ui_abi_fmr_state fst;
        if (ui_plat_ctl(UI_CTL_FMR_GET_STATE, &fst, sizeof(fst)) == 0 && fst.available) {
            int32_t nv = (int32_t)fst.volume + delta;
            if (nv < 0) nv = 0;
            if (nv > 100) nv = 100;
            if (ui_plat_ctl(UI_CTL_FMR_SET_VOL, (void *)(uintptr_t)nv, 0U) == 0) {
                const struct ui_app_desc *app = find_app(UI_SCR_FMRADIO);
                if (app != NULL && app->on_tick_1s != NULL) app->on_tick_1s();
                ui_srv_show_volume((uint8_t)nv, fst.muted, 1);
            }
            return;
        }
    }
    struct ui_abi_audio_state ast;
    if (ui_plat_ctl(UI_CTL_AUDIO_GET_STATE, &ast, sizeof(ast)) == 0 && ast.available) {
        int32_t nv = (int32_t)ast.volume + delta;
        if (nv < 0) nv = 0;
        if (nv > 100) nv = 100;
        if (ui_plat_ctl(UI_CTL_AUDIO_SET_VOL, (void *)(uintptr_t)nv, 0U) == 0) {
            if (s_cur == UI_SCR_AUDIO) {
                const struct ui_app_desc *app = find_app(UI_SCR_AUDIO);
                if (app != NULL && app->on_tick_1s != NULL) app->on_tick_1s();
            }
            ui_srv_show_volume((uint8_t)nv, ast.muted, 0);
        }
    } else {
        int32_t nv = (int32_t)s_vol_val + delta;
        if (nv < 0) nv = 0;
        if (nv > 100) nv = 100;
        ui_srv_show_volume((uint8_t)nv, 0, 0);
    }
}

/* ---- Transitions & navigation stack -------------------------------------- */

static uint32_t trans_dur(enum ui_trans_kind k) {
    switch (k) {
    case TRANS_APP_OPEN:   return ANIM_OPEN_MS;
    case TRANS_APP_CLOSE:  return ANIM_CLOSE_MS;
    case TRANS_SLIDE_PUSH: return ANIM_SLIDE_PUSH;
    case TRANS_SLIDE_POP:  return ANIM_SLIDE_POP;
    case TRANS_UNLOCK:     return ANIM_UNLOCK_MS;
    default:               return 0U;
    }
}

void ui_srv_capture_slide_from(void) {
    if (s_sleeping || s_gfx.fb == NULL) return;
    render_screen_to_buf(s_cur, s_layer_prev);
    s_slide_captured = 1U;
}

void ui_srv_commit_slide(int dir) {
    if (!s_slide_captured || s_sleeping || s_gfx.fb == NULL) {
        s_slide_captured = 0U;
        ui_srv_invalidate();
        return;
    }
    s_slide_captured = 0U;
    render_screen_to_buf(s_cur, s_layer_next);
    s_trans_kind = (dir >= 0) ? TRANS_SLIDE_PUSH : TRANS_SLIDE_POP;
    s_trans_start_ms = ui_plat_time_ms();
    ui_srv_request_frame(UI_FRAME_MS);
    ui_srv_invalidate();
}

static void notify_leave(enum ui_screen_id id) {
    const struct ui_app_desc *app = find_app(id);
    if (app != NULL && app->on_leave != NULL) app->on_leave();
}

static void notify_enter(enum ui_screen_id id, int32_t arg) {
    if (id == UI_SCR_HOME) {
        ui_launcher_enter();
        return;
    }
    if (id == UI_SCR_WALLPAPER) {
        ui_wp_picker_enter(arg);
        return;
    }
    const struct ui_app_desc *app = find_app(id);
    if (app != NULL && app->on_enter != NULL) app->on_enter(arg);
}

static void start_trans_captured(enum ui_screen_id prev, enum ui_screen_id next,
                                 enum ui_trans_kind kind) {
    if (prev == next || s_sleeping || s_gfx.fb == NULL || kind == TRANS_NONE) {
        return;
    }
    render_screen_to_buf(next, s_layer_next);
    s_trans_kind = kind;
    s_trans_start_ms = ui_plat_time_ms();
    ui_srv_request_frame(UI_FRAME_MS);
}

static void open_impl(enum ui_screen_id id, int32_t arg, int is_subpage) {
    if (s_locked && id != UI_SCR_LOCK) id = UI_SCR_LOCK;
    enum ui_screen_id prev = s_cur;
    enum ui_trans_kind tk = TRANS_NONE;
    if (prev == UI_SCR_LOCK && id == UI_SCR_HOME) tk = TRANS_UNLOCK;
    else if (is_subpage && prev != id) tk = TRANS_SLIDE_PUSH;
    else if (prev != id && prev != UI_SCR_LOCK && id != UI_SCR_LOCK) tk = TRANS_APP_OPEN;
    if (tk != TRANS_NONE && !s_sleeping && s_gfx.fb != NULL) {
        render_screen_to_buf(prev, s_layer_prev);
    }
    if (prev != id) notify_leave(prev);
    s_cur = id;
    if (id == UI_SCR_HOME || id == UI_SCR_LOCK) {
        s_stack[0].id = id;
        s_stack[0].is_subpage = 0U;
        s_stack_len = 1U;
    } else {
        int found = -1;
        for (uint8_t i = 0U; i < s_stack_len; i++) {
            if (s_stack[i].id == id) { found = (int)i; break; }
        }
        if (found >= 0) {
            s_stack_len = (uint8_t)(found + 1);
            s_stack[found].is_subpage = is_subpage ? 1U : 0U;
        } else if (s_stack_len < UI_STACK_MAX) {
            s_stack[s_stack_len].id = id;
            s_stack[s_stack_len].is_subpage = is_subpage ? 1U : 0U;
            s_stack_len++;
        } else {
            s_stack[UI_STACK_MAX - 1U].id = id;
            s_stack[UI_STACK_MAX - 1U].is_subpage = is_subpage ? 1U : 0U;
        }
    }
    notify_enter(id, arg);
    start_trans_captured(prev, id, tk);
    s_under_stale = 1U;
    ui_srv_invalidate();
}

void ui_srv_open(enum ui_screen_id id, int32_t arg)       { open_impl(id, arg, 0); }
void ui_srv_open_child(enum ui_screen_id id, int32_t arg) { open_impl(id, arg, 1); }

void ui_srv_set_locked(int locked) {
    s_locked = locked ? 1U : 0U;
    s_shade_anim_active = 0U;
    s_shade_cur_h = 0;
    s_shade_cur_scrim = 0U;
    s_shade_snap_ok = 0U;
    ui_shell_set_shade_mode(UI_SHADE_CLOSED);
    open_impl(locked ? UI_SCR_LOCK : UI_SCR_HOME, 0, 0);
}

void ui_srv_go_back(void) {
    enum ui_shade_mode sm = ui_shell_get_shade_mode();
    if (sm == UI_SHADE_QS)    { ui_srv_open_shade(UI_SHADE_NOTIF); return; }
    if (sm == UI_SHADE_NOTIF) { ui_srv_close_shade(); return; }
    if (s_locked) return;
    if (s_cur == UI_SCR_HOME) {
        (void)ui_launcher_back();
        return;
    }
    const struct ui_app_desc *app = find_app(s_cur);
    if (app != NULL && app->on_back != NULL && app->on_back()) return;
    if (s_stack_len > 1U) {
        enum ui_screen_id prev = s_cur;
        uint8_t was_sub = s_stack[s_stack_len - 1U].is_subpage;
        if (!s_sleeping && s_gfx.fb != NULL) render_screen_to_buf(prev, s_layer_prev);
        notify_leave(prev);
        s_stack_len--;
        s_cur = s_stack[s_stack_len - 1U].id;
        notify_enter(s_cur, -1);
        start_trans_captured(prev, s_cur, was_sub ? TRANS_SLIDE_POP : TRANS_APP_CLOSE);
        s_under_stale = 1U;
        ui_srv_invalidate();
        return;
    }
    if (s_cur != UI_SCR_HOME) {
        enum ui_screen_id prev = s_cur;
        if (!s_sleeping && s_gfx.fb != NULL) render_screen_to_buf(prev, s_layer_prev);
        notify_leave(prev);
        s_cur = UI_SCR_HOME;
        s_stack[0].id = UI_SCR_HOME;
        s_stack[0].is_subpage = 0U;
        s_stack_len = 1U;
        notify_enter(s_cur, 0);
        start_trans_captured(prev, s_cur, TRANS_APP_CLOSE);
        s_under_stale = 1U;
        ui_srv_invalidate();
    }
}

void ui_srv_go_home(void) {
    if (ui_srv_is_shade_open()) ui_srv_close_shade();
    if (!s_locked && s_cur != UI_SCR_HOME) {
        enum ui_screen_id prev = s_cur;
        if (!s_sleeping && s_gfx.fb != NULL) render_screen_to_buf(prev, s_layer_prev);
        notify_leave(prev);
        s_cur = UI_SCR_HOME;
        s_stack[0].id = UI_SCR_HOME;
        s_stack[0].is_subpage = 0U;
        s_stack_len = 1U;
        notify_enter(s_cur, 0);
        start_trans_captured(prev, s_cur, TRANS_APP_CLOSE);
        s_under_stale = 1U;
        ui_srv_invalidate();
    } else if (s_cur == UI_SCR_HOME && ui_launcher_is_overlay()) {
        (void)ui_launcher_back();
    }
}

/* ---- Frame composer ------------------------------------------------------ */

static void render_transition(uint32_t now) {
    uint32_t dur = trans_dur(s_trans_kind);
    uint32_t el = now - s_trans_start_ms;
    if (el >= dur) {
        s_trans_kind = TRANS_NONE;
        gfx_copy_rows(&s_gfx, s_layer_next, 0, 0, UI_H);
        return;
    }
    uint32_t t = (el * 256U) / dur;
    int16_t body_h = UI_H - UI_STATUS_H;

    if (s_trans_kind == TRANS_UNLOCK) {
        uint32_t e = ui_ease_out_quint_q8(t);
        int16_t lock_up = (int16_t)((64U * e) >> 8);
        int16_t home_dy = (int16_t)((16U * (256U - e)) >> 8);
        /* Incoming Home settles subtly into place from +16 -> 0. */
        gfx_copy_rows(&s_gfx, s_layer_next, 0, 0, UI_H);
        if (home_dy > 0) {
            gfx_copy_rows(&s_gfx, s_layer_next, home_dy, 0, (int16_t)(UI_H - home_dy));
        }
        /* Lockscreen glides smoothly up off the top edge. */
        int16_t vis_h = (int16_t)(UI_H - lock_up);
        if (vis_h > 0) {
            uint8_t dim = (uint8_t)((4U * e) >> 8);
            gfx_copy_dim_rows(&s_gfx, s_layer_prev, 0, lock_up, vis_h, dim);
            if (vis_h < UI_H - 3) {
                gfx_draw_shadow_h(&s_gfx, 0, vis_h, UI_W, 3);
            }
        }
        return;
    }

    /* All app & sub-page transitions keep the status bar strictly stationary! */
    gfx_copy_rows(&s_gfx, s_layer_next, 0, 0, UI_STATUS_H);

    if (s_trans_kind == TRANS_SLIDE_PUSH) {
        uint32_t e = ui_ease_out_quint_q8(t);
        int16_t in_x = (int16_t)((UI_W * (256U - e)) >> 8);
        int16_t out_shift = (int16_t)((48U * e) >> 8);
        uint8_t dim = (uint8_t)((5U * e) >> 8);
        if (in_x > 0) {
            gfx_copy_rect_fb_dim(&s_gfx, s_layer_prev, 0, UI_STATUS_H,
                                 out_shift, UI_STATUS_H, in_x, body_h, dim);
            if (in_x >= 3) {
                gfx_fill_rect_a4(&s_gfx, (int16_t)(in_x - 3), UI_STATUS_H, 3, body_h, CM_BLACK, 2U);
                gfx_fill_rect_a4(&s_gfx, (int16_t)(in_x - 1), UI_STATUS_H, 1, body_h, CM_BLACK, 5U);
            }
        }
        gfx_copy_rect_fb(&s_gfx, s_layer_next, in_x, UI_STATUS_H,
                         0, UI_STATUS_H, (int16_t)(UI_W - in_x), body_h);
    } else if (s_trans_kind == TRANS_SLIDE_POP) {
        uint32_t e = ui_ease_out_quint_q8(t);
        int16_t out_x = (int16_t)((UI_W * e) >> 8);
        int16_t in_shift = (int16_t)((48U * (256U - e)) >> 8);
        uint8_t dim = (uint8_t)((5U * (256U - e)) >> 8);
        if (out_x > 0) {
            gfx_copy_rect_fb_dim(&s_gfx, s_layer_next, 0, UI_STATUS_H,
                                 in_shift, UI_STATUS_H, out_x, body_h, dim);
            if (out_x >= 3) {
                gfx_fill_rect_a4(&s_gfx, (int16_t)(out_x - 3), UI_STATUS_H, 3, body_h, CM_BLACK, 2U);
                gfx_fill_rect_a4(&s_gfx, (int16_t)(out_x - 1), UI_STATUS_H, 1, body_h, CM_BLACK, 5U);
            }
        }
        gfx_copy_rect_fb(&s_gfx, s_layer_prev, out_x, UI_STATUS_H,
                         0, UI_STATUS_H, (int16_t)(UI_W - out_x), body_h);
    } else if (s_trans_kind == TRANS_APP_OPEN) {
        uint32_t e = ui_ease_out_quint_q8(t);
        int16_t dy = (int16_t)((ANIM_TRANS_Y * (256U - e)) >> 8);
        uint8_t dim = (uint8_t)((5U * e) >> 8);
        if (dy > 0) {
            gfx_copy_dim_rows(&s_gfx, s_layer_prev, UI_STATUS_H, UI_STATUS_H, dy, dim);
            int16_t sh_y = (int16_t)(UI_STATUS_H + dy - 3);
            if (sh_y >= UI_STATUS_H) gfx_draw_shadow_h(&s_gfx, 0, sh_y, UI_W, 3);
        }
        gfx_copy_rows(&s_gfx, s_layer_next, (int16_t)(UI_STATUS_H + dy),
                      UI_STATUS_H, (int16_t)(body_h - dy));
    } else {
        uint32_t e = ui_ease_in_quart_q8(t);
        int16_t dy = (int16_t)((ANIM_TRANS_Y * e) >> 8);
        uint8_t dim = (uint8_t)((5U * (256U - e)) >> 8);
        if (dy > 0) {
            gfx_copy_dim_rows(&s_gfx, s_layer_next, UI_STATUS_H, UI_STATUS_H, dy, dim);
            int16_t sh_y = (int16_t)(UI_STATUS_H + dy - 3);
            if (sh_y >= UI_STATUS_H) gfx_draw_shadow_h(&s_gfx, 0, sh_y, UI_W, 3);
        }
        gfx_copy_rows(&s_gfx, s_layer_prev, (int16_t)(UI_STATUS_H + dy),
                      UI_STATUS_H, (int16_t)(body_h - dy));
    }
}

static void render_frame(uint32_t now) {
    if (!s_enabled || s_sleeping || s_gfx.fb == NULL) return;
    if (!s_dirty_full && !s_band_valid) return;
    int16_t y0 = s_dirty_full ? 0 : s_band_y0;
    int16_t y1 = s_dirty_full ? UI_H : s_band_y1;
    s_dirty_full = 0U;
    s_band_valid = 0U;

    gfx_clear_dirty(&s_gfx);
    gfx_set_clip(&s_gfx, 0, y0, UI_W, y1);
    s_gfx.oy = 0;

    if (s_trans_kind != TRANS_NONE) {
        render_transition(now);
    } else if (ui_srv_is_shade_open()) {
        int16_t panel_h = s_shade_cur_h;
        uint8_t scrim = s_shade_cur_scrim;
        if (ui_shell_shade_drag_active()) {
            panel_h = ui_shell_shade_drag_h();
            int32_t s = (panel_h * 11) / UI_SHADE_QS_H;
            scrim = (s < 1 && panel_h > 0) ? 1U : (uint8_t)((s > 11) ? 11 : s);
        } else if (s_shade_anim_active) {
            uint32_t dur = (s_shade_to_h >= s_shade_from_h) ? ANIM_SHADE_OPEN : ANIM_SHADE_CLS;
            uint32_t el = now - s_shade_anim_start_ms;
            if (el < dur) {
                uint32_t t = (el * 256U) / dur;
                uint32_t e = (s_shade_to_h >= s_shade_from_h)
                           ? ui_ease_out_quint_q8(t) : ui_ease_out_q8(t);
                panel_h = (int16_t)(s_shade_from_h +
                                    (((int32_t)(s_shade_to_h - s_shade_from_h) * (int32_t)e) >> 8));
                int32_t sc = (int32_t)s_shade_from_scrim +
                             (((int32_t)(s_shade_to_scrim - s_shade_from_scrim) * (int32_t)e) >> 8);
                scrim = (sc < 0) ? 0U : (uint8_t)((sc > 15) ? 15 : sc);
            } else {
                panel_h = s_shade_to_h;
                scrim = s_shade_to_scrim;
            }
        } else {
            panel_h = (int16_t)ui_shell_shade_panel_h(ui_shell_get_shade_mode());
            scrim = target_scrim(ui_shell_get_shade_mode());
        }
        s_shade_cur_h = panel_h;
        s_shade_cur_scrim = scrim;
        if (panel_h <= 0 && ui_shell_get_shade_mode() == UI_SHADE_CLOSED) {
            s_shade_anim_active = 0U;
            s_shade_snap_ok = 0U;
            draw_screen_by_id(s_cur, &s_gfx);
        } else {
            ensure_shade_snapshot();
            ui_shell_draw_shade_panel(&s_gfx, panel_h, scrim, s_layer_prev);
        }
    } else {
        draw_screen_by_id(s_cur, &s_gfx);
    }

    if (s_ripple_active) {
        uint32_t el = now - s_ripple_start_ms;
        if (el < ANIM_RIPPLE_MS) {
            uint32_t e = ui_ease_out_q8((el * 256U) / ANIM_RIPPLE_MS);
            int16_t rad = (int16_t)(6U + (e * 18U) / 256U);
            uint8_t a = (uint8_t)(4U - (e * 3U) / 256U);
            gfx_fill_circle_a4(&s_gfx, s_ripple_x, s_ripple_y, rad, CM_WHITE, a);
        }
    }

    if (s_vol_open) {
        int16_t dy = 0;
        if (s_vol_hiding) {
            uint32_t el = now - s_vol_hide_start_ms;
            if (el < ANIM_VOL_OUT) {
                uint32_t e = ui_ease_in_quart_q8((el * 256U) / ANIM_VOL_OUT);
                dy = (int16_t)(-((int32_t)((e * 48U) >> 8)));
            } else {
                dy = -48;
            }
        } else if (s_vol_showing) {
            uint32_t el = now - s_vol_anim_start_ms;
            if (el < ANIM_VOL_IN) {
                uint32_t e = ui_ease_out_quint_q8((el * 256U) / ANIM_VOL_IN);
                dy = (int16_t)(-48 + (int32_t)((e * 48U) >> 8));
            }
        }
        struct gfx_clip saved;
        gfx_clip_push(&s_gfx, 0, UI_STATUS_H, UI_W, UI_H, &saved);
        ui_shell_draw_volume(&s_gfx, s_vol_disp_q4, s_vol_muted, s_vol_is_fm, dy);
        gfx_clip_pop(&s_gfx, &saved);
    }

    if (s_toast[0] != '\0') {
        ui_shell_draw_toast(&s_gfx, s_toast);
    }

    gfx_reset_clip(&s_gfx);
    if (s_gfx.dirty_valid) {
        (void)ui_plat_present(s_gfx.dirty_y0, s_gfx.dirty_y1);
    }
}

/* ---- Input & IPC dispatch ------------------------------------------------ */

static void route_touch(int ev, int16_t x, int16_t y) {
    if (s_cur == UI_SCR_LOCK) {
        (void)ui_lock_touch(ev, x, y);
        return;
    }
    if (s_cur == UI_SCR_HOME) {
        (void)ui_launcher_touch(ev, x, y);
        return;
    }
    if (s_cur == UI_SCR_WALLPAPER) {
        (void)ui_wp_picker_touch(ev, x, y);
        return;
    }
    const struct ui_app_desc *app = find_app(s_cur);
    if (app != NULL && app->on_touch != NULL) {
        (void)app->on_touch(ev, x, y);
    }
}

static void dispatch_touch(int ev, int16_t x, int16_t y) {
    uint32_t now = ui_plat_time_ms();
    if (ev == UI_EV_DOWN) {
        s_g_down_x = s_g_last_x = s_g_cur_x = x;
        s_g_down_y = s_g_last_y = s_g_cur_y = y;
        s_g_step_dy = 0;
        s_g_is_drag = 0U;
        s_g_down = 1U;
        s_g_long_fired = 0U;
        s_g_down_ms = now;
        if (s_cur == UI_SCR_HOME && !ui_srv_is_shade_open()) {
            ui_srv_request_frame(LONG_PRESS_MS);
        }
    } else if (ev == UI_EV_MOVE) {
        s_g_step_dy = (int16_t)(y - s_g_last_y);
        s_g_last_x = s_g_cur_x = x;
        s_g_last_y = s_g_cur_y = y;
        int16_t ax = (x > s_g_down_x) ? (int16_t)(x - s_g_down_x) : (int16_t)(s_g_down_x - x);
        int16_t ay = (y > s_g_down_y) ? (int16_t)(y - s_g_down_y) : (int16_t)(s_g_down_y - y);
        if (ax >= UI_TOUCH_SLOP || ay >= UI_TOUCH_SLOP) {
            s_g_is_drag = 1U;
        }
    } else if (ev == UI_EV_UP) {
        s_g_step_dy = (int16_t)(y - s_g_last_y);
        s_g_cur_x = x;
        s_g_cur_y = y;
        s_g_down = 0U;
        int16_t ax = (x > s_g_down_x) ? (int16_t)(x - s_g_down_x) : (int16_t)(s_g_down_x - x);
        int16_t ay = (y > s_g_down_y) ? (int16_t)(y - s_g_down_y) : (int16_t)(s_g_down_y - y);
        if (ax >= UI_TOUCH_SLOP || ay >= UI_TOUCH_SLOP) {
            s_g_is_drag = 1U;
        }
        /* Suppress synthetic UP tap right after a long-press handled action. */
        if (s_g_long_fired && !s_g_is_drag) {
            s_g_long_fired = 0U;
            return;
        }
    }

    if (s_vol_open && !s_vol_hiding &&
        ui_shell_volume_touch(ev, x, y, &s_vol_val, &s_vol_muted,
                              s_vol_is_fm, &s_vol_until_ms)) {
        return;
    }

    if (ev == UI_EV_UP && ui_srv_gesture_is_tap() && s_cur != UI_SCR_TOUCH && !s_g_long_fired) {
        trigger_ripple(x, y);
    }
    if (ui_srv_is_shade_open()) {
        (void)ui_shell_shade_touch(ev, x, y);
        return;
    }
    if (ev == UI_EV_DOWN && y < UI_STATUS_H && s_cur != UI_SCR_TOUCH &&
        !(s_cur == UI_SCR_HOME && ui_launcher_is_overlay())) {
        ui_srv_open_shade(UI_SHADE_NOTIF);
        return;
    }
    route_touch(ev, x, y);
}

static void handle_ipc(const struct ipc_msg *msg) {
    if (msg == NULL) return;
    switch (msg->type) {
    case IPC_MSG_TOUCH_DOWN:
        if (!s_sleeping) dispatch_touch(UI_EV_DOWN, (int16_t)msg->arg[0], (int16_t)msg->arg[1]);
        break;
    case IPC_MSG_TOUCH_MOVE:
        if (!s_sleeping) dispatch_touch(UI_EV_MOVE, (int16_t)msg->arg[0], (int16_t)msg->arg[1]);
        break;
    case IPC_MSG_TOUCH_UP:
        if (!s_sleeping) dispatch_touch(UI_EV_UP, (int16_t)msg->arg[0], (int16_t)msg->arg[1]);
        break;
    case IPC_MSG_KEY_DOWN:
        if (s_sleeping) break;
        if (msg->arg[0] == UI_KEY_HOME) ui_srv_go_back();
        else if (!s_locked && msg->arg[0] == UI_KEY_VOL_UP) ui_srv_adjust_volume(10);
        else if (!s_locked && msg->arg[0] == UI_KEY_VOL_DN) ui_srv_adjust_volume(-10);
        break;
    case IPC_MSG_TOUCHKEY_DOWN:
        if (s_sleeping) break;
        if (msg->arg[0] == UI_TKEY_LEFT) ui_srv_toggle_shade();
        else if (msg->arg[0] == UI_TKEY_RIGHT) ui_srv_go_home();
        break;
    case IPC_MSG_UI_PM_SLEEP:
        notify_leave(s_cur);
        ui_shell_reset_drag();
        s_sleeping = 1U;
        s_g_down = 0U;
        s_vol_open = 0U;
        s_vol_showing = 0U;
        s_vol_hiding = 0U;
        s_shade_anim_active = 0U;
        s_shade_cur_h = 0;
        s_shade_cur_scrim = 0U;
        s_shade_snap_ok = 0U;
        s_trans_kind = TRANS_NONE;
        s_ripple_active = 0U;
        ui_shell_set_shade_mode(UI_SHADE_CLOSED);
        s_locked = 1U;
        s_cur = UI_SCR_LOCK;
        s_stack[0].id = UI_SCR_LOCK;
        s_stack[0].is_subpage = 0U;
        s_stack_len = 1U;
        break;
    case IPC_MSG_UI_PM_WAKE:
        s_sleeping = 0U;
        ui_srv_refresh_caches();
        ui_shell_sync_quick_state();
        ui_srv_invalidate();
        break;
    case IPC_MSG_UI_THEME:
        ui_srv_set_theme(msg->arg[0]);
        break;
    case IPC_MSG_UI_ENABLE:
        s_enabled = msg->arg[0] ? 1U : 0U;
        if (s_enabled && !s_sleeping) ui_srv_invalidate();
        break;
    default:
        break;
    }
}

static void tick_periodic(uint32_t now) {
    /* Long-press timer (zero polling when finger is up or dragging). */
    if (s_g_down && !s_g_is_drag && !s_g_long_fired &&
        s_cur == UI_SCR_HOME && !ui_srv_is_shade_open()) {
        uint32_t held = now - s_g_down_ms;
        if (held >= LONG_PRESS_MS) {
            s_g_long_fired = 1U;
            route_touch(UI_EV_LONG_PRESS, s_g_cur_x, s_g_cur_y);
        } else {
            ui_srv_request_frame(LONG_PRESS_MS - held);
        }
    }

    if (s_trans_kind != TRANS_NONE) {
        if ((uint32_t)(now - s_trans_start_ms) >= trans_dur(s_trans_kind)) {
            s_trans_kind = TRANS_NONE;
            ui_srv_invalidate();
        } else {
            ui_srv_request_frame(UI_FRAME_MS);
            ui_srv_invalidate();
        }
    }
    if (s_shade_anim_active) {
        uint32_t dur = (s_shade_to_h >= s_shade_from_h) ? ANIM_SHADE_OPEN : ANIM_SHADE_CLS;
        if ((uint32_t)(now - s_shade_anim_start_ms) >= dur) {
            s_shade_anim_active = 0U;
            s_shade_cur_h = s_shade_to_h;
            s_shade_cur_scrim = s_shade_to_scrim;
            if (ui_shell_get_shade_mode() == UI_SHADE_CLOSED) {
                s_shade_snap_ok = 0U;
            }
        } else {
            ui_srv_request_frame(UI_FRAME_MS);
        }
        ui_srv_invalidate();
    }
    if (s_ripple_active) {
        if ((uint32_t)(now - s_ripple_start_ms) >= ANIM_RIPPLE_MS) {
            s_ripple_active = 0U;
        } else {
            ui_srv_request_frame(UI_FRAME_MS);
        }
        ui_srv_invalidate_band((int16_t)(s_ripple_y - 26), (int16_t)(s_ripple_y + 26));
    }

    /* Smooth volume appear, level glide, and disappear animation. */
    if (s_vol_open) {
        uint32_t tgt_q4 = (uint32_t)s_vol_val << 4;
        if (s_vol_disp_q4 != tgt_q4) {
            int32_t diff = (int32_t)tgt_q4 - (int32_t)s_vol_disp_q4;
            int32_t step = diff >> 1;
            if (step == 0) step = (diff > 0) ? 1 : -1;
            s_vol_disp_q4 = (uint32_t)((int32_t)s_vol_disp_q4 + step);
            ui_srv_request_frame(UI_FRAME_MS);
            ui_srv_invalidate_band(UI_STATUS_H, UI_STATUS_H + 58);
        }
        if (s_vol_hiding) {
            if ((uint32_t)(now - s_vol_hide_start_ms) >= ANIM_VOL_OUT) {
                s_vol_open = 0U;
                s_vol_hiding = 0U;
                s_vol_showing = 0U;
            } else {
                ui_srv_request_frame(UI_FRAME_MS);
            }
            ui_srv_invalidate_band(UI_STATUS_H, UI_STATUS_H + 58);
        } else if ((int32_t)(now - s_vol_until_ms) >= 0) {
            s_vol_hiding = 1U;
            s_vol_showing = 0U;
            s_vol_hide_start_ms = now;
            ui_srv_request_frame(UI_FRAME_MS);
            ui_srv_invalidate_band(UI_STATUS_H, UI_STATUS_H + 58);
        } else if (s_vol_showing) {
            if ((uint32_t)(now - s_vol_anim_start_ms) >= ANIM_VOL_IN) {
                s_vol_showing = 0U;
            } else {
                ui_srv_request_frame(UI_FRAME_MS);
            }
            ui_srv_invalidate_band(UI_STATUS_H, UI_STATUS_H + 58);
        }
    }

    if (s_toast[0] != '\0' && (int32_t)(now - s_toast_until_ms) >= 0) {
        s_toast[0] = '\0';
        ui_srv_invalidate_band(UI_H - 48, UI_H);
    }

    if (s_cur == UI_SCR_HOME) {
        ui_launcher_anim(now);
    } else {
        const struct ui_app_desc *app = find_app(s_cur);
        if (app != NULL && app->on_anim != NULL) app->on_anim(now);
    }

    ui_clock_bg_tick(now);

    if ((uint32_t)(now - s_last_1s_ms) >= 1000U) {
        s_last_1s_ms = now;
        uint8_t prev_hh = s_rtc.hh, prev_mm = s_rtc.mm;
        uint8_t prev_rok = s_rtc_ok, prev_sok = s_stats_ok;
        uint8_t prev_bp = s_stats.battery_pct, prev_bv = s_stats.battery_valid;
        uint8_t prev_bo = s_stats.battery_ok, prev_ch = s_stats.charging;
        uint8_t prev_usb = s_stats.usb_cfg;
        uint16_t prev_mv = s_stats.battery_mv;
        ui_srv_refresh_caches();
        int qs_chg = ui_shell_sync_quick_state();
        int sb_chg = (prev_rok != s_rtc_ok || prev_sok != s_stats_ok ||
                      prev_hh != s_rtc.hh || prev_mm != s_rtc.mm ||
                      prev_bp != s_stats.battery_pct || prev_bv != s_stats.battery_valid ||
                      prev_bo != s_stats.battery_ok || prev_ch != s_stats.charging ||
                      prev_usb != s_stats.usb_cfg || qs_chg);
        int lk_chg = (prev_rok != s_rtc_ok || prev_sok != s_stats_ok ||
                      prev_hh != s_rtc.hh || prev_mm != s_rtc.mm ||
                      prev_bp != s_stats.battery_pct || prev_bo != s_stats.battery_ok ||
                      prev_ch != s_stats.charging || prev_mv != s_stats.battery_mv);
        if (sb_chg || lk_chg) {
            s_under_stale = 1U;
        }
        if (!ui_srv_is_shade_open() && s_trans_kind == TRANS_NONE) {
            if (sb_chg) ui_srv_invalidate_band(0, UI_STATUS_H);
            if (s_cur == UI_SCR_LOCK) {
                if (lk_chg) ui_srv_invalidate_band(44, 220);
            } else if (s_cur == UI_SCR_HOME) {
                ui_launcher_tick_1s();
            } else {
                const struct ui_app_desc *app = find_app(s_cur);
                if (app != NULL && app->on_tick_1s != NULL) app->on_tick_1s();
            }
        }
    }
}

/* ---- Entry points -------------------------------------------------------- */

void ui_cm_init_core(void *fb, uint32_t w, uint32_t h) {
    gfx_init(&s_gfx, (uint16_t *)fb, (uint16_t)w, (uint16_t)h);
    ui_wp_init();
    ui_launcher_init();
    s_theme_idx = 0U;
    s_locked = 1U;
    s_sleeping = 0U;
    s_enabled = 1U;
    s_toast[0] = '\0';
    s_vol_open = 0U;
    s_vol_showing = 0U;
    s_vol_hiding = 0U;
    s_vol_val = 70U;
    s_vol_disp_q4 = 70U << 4;
    s_vol_muted = 0U;
    s_shade_anim_active = 0U;
    s_shade_snap_ok = 0U;
    s_shade_cur_h = 0;
    s_shade_cur_scrim = 0U;
    s_trans_kind = TRANS_NONE;
    s_slide_captured = 0U;
    s_ripple_active = 0U;
    s_g_is_drag = 0U;
    s_g_down = 0U;
    s_g_long_fired = 0U;
    s_under_stale = 0U;
    s_stack[0].id = UI_SCR_LOCK;
    s_stack[0].is_subpage = 0U;
    s_stack_len = 1U;
    s_cur = UI_SCR_LOCK;
    ui_shell_set_shade_mode(UI_SHADE_CLOSED);
    ui_srv_refresh_caches();
    ui_shell_sync_quick_state();
    ui_hwidget_refresh_cache();
    s_last_1s_ms = ui_plat_time_ms();
    s_frame_now_ms = s_last_1s_ms;
    ui_srv_invalidate();
}

void ui_cm_step(const struct ipc_msg *opt_msg) {
    if (opt_msg != NULL) handle_ipc(opt_msg);
    if (!s_sleeping) {
        uint32_t now = ui_plat_time_ms();
        s_frame_now_ms = now;
        tick_periodic(now);
        render_frame(now);
    }
}

void ui_cm_entry(void *arg) {
    (void)arg;
    struct ui_abi_fb_info fb;
    if (ui_plat_get_fb(&fb) != 0 || fb.addr == 0U) {
        ui_plat_log("[UI] get_fb failed\n");
        return;
    }
    ipc_port_t port = IPC_PORT_NONE;
    if (ui_plat_ipc_alloc("ui_cm", 5U, &port) != 0 || port == IPC_PORT_NONE) {
        ui_plat_log("[UI] ipc_alloc failed\n");
        return;
    }
    (void)ui_plat_ctl(UI_CTL_SET_INPUT_PORT, (void *)(uintptr_t)port, 0U);

    ui_cm_init_core((void *)(uintptr_t)fb.addr, fb.width, fb.height);
    render_frame(ui_plat_time_ms());

    struct ipc_msg msg;
    for (;;) {
        uint32_t frame_start = ui_plat_time_ms();
        uint32_t wait_ms = s_sleeping ? 60000U : 1000U;
        if (!s_sleeping && s_poll_req_ms > 0U && s_poll_req_ms < wait_ms) {
            wait_ms = s_poll_req_ms;
        }
        s_poll_req_ms = 0U;

        if (ui_plat_ipc_recv(port, &msg, wait_ms) == IPC_OK) {
            handle_ipc(&msg);
            while (ui_plat_ipc_recv(port, &msg, 0U) == IPC_OK) {
                handle_ipc(&msg);
            }
        }
        if (!s_sleeping) {
            frame_start = ui_plat_time_ms();
            s_frame_now_ms = frame_start;
            tick_periodic(frame_start);
            render_frame(frame_start);
            if (s_poll_req_ms > 0U) {
                uint32_t elapsed = ui_plat_time_ms() - frame_start;
                s_poll_req_ms = (elapsed < s_poll_req_ms)
                              ? (s_poll_req_ms - elapsed)
                              : 1U;
            }
        }
    }
}
