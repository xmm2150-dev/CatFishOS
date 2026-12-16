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

#include "dwc2.h"
#include "icu.h"
#include "kpd.h"
#include "lcd.h"
#include "log.h"
#include "mm.h"
#include "pm.h"
#include "pmu.h"
#include "rtc.h"
#include "thread.h"
#include "time.h"
#include "tsp.h"

_Static_assert(UI_W == LCD_WIDTH, "UI_W must match LCD_WIDTH");
_Static_assert(UI_H == LCD_HEIGHT, "UI_H must match LCD_HEIGHT");
_Static_assert(UI_KEY_HOME == KPD_KEY_HOME, "UI_KEY_HOME mismatch");
_Static_assert(UI_KEY_POWER == KPD_KEY_POWER, "UI_KEY_POWER mismatch");
_Static_assert(UI_KEY_VOL_UP == KPD_KEY_VOL_UP, "UI_KEY_VOL_UP mismatch");
_Static_assert(UI_KEY_VOL_DN == KPD_KEY_VOL_DN, "UI_KEY_VOL_DN mismatch");
_Static_assert(UI_BEZEL_MENU == TSP_KEY_LEFT, "UI_BEZEL_MENU mismatch");
_Static_assert(UI_BEZEL_BACK == TSP_KEY_RIGHT, "UI_BEZEL_BACK mismatch");

#define UI_STACK_MAX           6U
#define UI_TIMER_SEC_CK        0x55490001U
#define UI_TIMER_ANIM_CK       0x55490002U
#define UI_TIMER_TOAST_FADE_CK 0x55490003U
#define UI_TIMER_HOME_LONG_CK  0x55490004U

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
static uint16_t        *s_wallpaper_fb;
static uint8_t          s_wp_built_theme = 0xFFU;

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
static uint8_t          s_trans_active;
static uint8_t          s_trans_closing;
static enum ui_screen   s_trans_bg_scr;
static enum ui_screen   s_trans_fg_scr;
static uint32_t         s_trans_start_ms;
static int16_t          s_trans_ox;
static int16_t          s_trans_oy;

/* Backlight live-throttling */
static uint8_t          s_backlight = 100U;
static uint8_t          s_hw_backlight = 100U;
static uint32_t         s_hw_bl_ms;

/* Status cache, timers, HOME long-press, and toast */
static uint32_t         s_last_min = 0xFFFFFFFFU;
static uint8_t          s_last_usb = 0xFFU;
static uint8_t          s_last_bat_pct = 0xFFU;
static uint8_t          s_last_chg = 0xFFU;
static ipc_port_t       s_timer_port = IPC_PORT_NONE;
static uint32_t         s_sec_timer_id;
static uint32_t         s_anim_timer_id;
static uint32_t         s_toast_fade_timer_id;
static uint32_t         s_home_timer_id;
static uint8_t          s_home_key_down;
static uint8_t          s_home_long_fired;
static char             s_toast[48];
static uint32_t         s_toast_until_ms;
static uint8_t          s_render_pending;
static uint8_t          s_anim_req;

static void sync_anim_timer(void);
static void ui_render_all(void);

/* ---------- Wallpaper Cache ---------- */

static void ensure_wallpaper(enum ui_theme_id theme) {
    if (s_wallpaper_fb == NULL || s_wp_built_theme == (uint8_t)theme) {
        return;
    }
    struct gfx_ctx wp;
    gfx_init(&wp, s_wallpaper_fb, LCD_WIDTH, LCD_HEIGHT, 0);

    if (theme == UI_THEME_HOLO) {
        gfx_fill_grad_v(&wp, 0, 0, UI_W, 180,
                        GFX_RGB(0x0B, 0x21, 0x3E), GFX_RGB(0x1B, 0x11, 0x32));
        gfx_fill_grad_v(&wp, 0, 180, UI_W, 140,
                        GFX_RGB(0x1B, 0x11, 0x32), GFX_RGB(0x07, 0x09, 0x12));
        gfx_fill_circle_soft(&wp, 38,  86,  62, GFX_RGB(0x1C, 0x8A, 0xE8), 7);
        gfx_fill_circle_soft(&wp, 196, 132, 54, GFX_RGB(0x74, 0x30, 0xCC), 7);
        gfx_fill_circle_soft(&wp, 118, 124, 48, GFX_RGB(0x28, 0x6C, 0xC8), 5);
        gfx_fill_circle_soft(&wp, 34,  214, 40, GFX_RGB(0x66, 0x2E, 0xCC), 6);
        gfx_fill_circle_soft(&wp, 204, 248, 36, GFX_RGB(0x22, 0x7A, 0xD4), 5);
    } else {
        gfx_fill_grad_v(&wp, 0, 0, UI_W, 160,
                        GFX_RGB(0x15, 0x18, 0x1E), GFX_RGB(0x25, 0x2A, 0x32));
        gfx_fill_grad_v(&wp, 0, 160, UI_W, 160,
                        GFX_RGB(0x25, 0x2A, 0x32), GFX_RGB(0x0E, 0x10, 0x14));
        gfx_fill_circle_soft(&wp, 120, 140, 72, GFX_RGB(0x3A, 0x46, 0x56), 4);
        gfx_fill_rect_a4(&wp, 0,   88,  108, 4, GFX_RGB(0xE0, 0x42, 0x38), 5);
        gfx_fill_rect_a4(&wp, 18,  114, 176, 4, GFX_RGB(0x7A, 0xCC, 0x18), 5);
        gfx_fill_rect_a4(&wp, 18,  114, 14,  4, GFX_RGB(0xCC, 0xFF, 0x88), 11);
        gfx_fill_rect_a4(&wp, 116, 120, 8,  144, GFX_RGB(0x33, 0x99, 0xFF), 5);
        gfx_fill_rect_a4(&wp, 116, 120, 8,  10, GFX_RGB(0xAA, 0xEE, 0xFF), 11);
        gfx_fill_rect_a4(&wp, 176, 172, 7,  96, GFX_RGB(0xE8, 0xB8, 0x30), 5);
        gfx_fill_rect_a4(&wp, 176, 172, 7,  8,  GFX_RGB(0xFF, 0xF0, 0xAA), 11);
        gfx_fill_rect_a4(&wp, 56,  234, 184, 5, GFX_RGB(0x66, 0xCC, 0x22), 5);
    }
    s_wp_built_theme = (uint8_t)theme;
}

/* ---------- System Service Facade (Apps & Shade) ---------- */

#ifdef CATFISHOS_HOST_TEST
static uint32_t s_host_auto_dim_ms = 20000U;
static uint32_t s_host_auto_sleep_ms = 30000U;
#endif

void ui_srv_get_stats(struct ui_sys_stats *out) {
    if (out == NULL) {
        return;
    }
    struct tsp_state tst;
    struct ipc_stats ist;
    struct pmu_state pst;
    struct thread_info th[THREAD_MAX];
    tsp_get_state(&tst);
    ipc_get_stats(&ist);
    pmu_get_state(&pst);
    uint32_t nth = thread_list(th, THREAD_MAX);
    uint32_t total_sw = 0U;
    for (uint32_t i = 0U; i < nth; i++) {
        total_sw += th[i].switches;
    }
    int dma_on = 0;
    lcd_get_dma_stats(&out->lcd_dma_irqs, &out->lcd_dma_wfis, &dma_on);
    out->mm_free_bytes = (uint32_t)mm_free_bytes();
    out->mm_total_bytes = (uint32_t)mm_total_bytes();
    out->mm_used_bytes = (uint32_t)mm_used_bytes();
    out->mm_allocs = mm_alloc_count();
    out->dma_free_bytes = (uint32_t)mm_dma_free_bytes();
    out->dma_total_bytes = (uint32_t)mm_dma_total_bytes();
    out->dma_used_bytes = (uint32_t)mm_dma_used_bytes();
    out->uptime_ms = uptime_ms();
    out->ipc_sent = ist.sent;
    out->ipc_dropped = ist.dropped;
    out->ipc_timers = ist.timers_fired;
    out->wfi_idle = ist.wfi_sleeps;
    out->irq_total = icu_total_irqs();
    out->ctx_switches = total_sw;
    out->cpu_mhz = (uint16_t)((time_cpu_khz() + 500U) / 1000U);
    out->cpu_load_pct = time_cpu_load_pct();
    out->lcd_dma_on = dma_on ? 1U : 0U;
    out->dwc2_irqs = dwc2_irq_count();
    out->tsp_irq_hits = tst.irq_hits;
    out->tsp_samples = tst.samples;
    out->kpd_irq_hits = kpd_irq_count();
    out->tsp_x = (int16_t)tst.x;
    out->tsp_y = (int16_t)tst.y;
    out->tsp_fw_ver = (uint8_t)tst.fw_ver;
    out->tsp_present = tst.present ? 1U : 0U;
    out->battery_ok = lcd_battery_present() ? 1U : 0U;
    out->battery_mv = pst.vbat_mv;
    out->battery_pct = pst.battery_pct;
    out->battery_valid = pst.vbat_valid;
    out->charging = pst.charging;
    out->charge_full = pst.charge_full;
    out->charger_type = pst.charger_type;
    out->pmu_present = pst.present;
    out->chg_user_off = pst.user_disabled;
    out->usb_cfg = usb_is_configured() ? 1U : 0U;
    out->dwc2_irq_on = dwc2_irq_is_enabled() ? 1U : 0U;
#ifndef CATFISHOS_HOST_TEST
    struct pm_stats pmst;
    pm_get_stats(&pmst);
    out->deep_idle = pmst.deep_idle;
    out->auto_dim_ms = pmst.auto_dim_ms;
    out->auto_sleep_ms = pmst.auto_sleep_ms;
    out->sleep_count = pmst.sleep_count;
    out->total_sleep_ms = pmst.total_sleep_ms;
#else
    out->deep_idle = 0U;
    out->auto_dim_ms = s_host_auto_dim_ms;
    out->auto_sleep_ms = s_host_auto_sleep_ms;
    out->sleep_count = 0U;
    out->total_sleep_ms = 0U;
#endif
}

void ui_srv_set_auto_dim_ms(uint32_t ms) {
#ifndef CATFISHOS_HOST_TEST
    pm_set_auto_dim_ms(ms);
#else
    if (s_host_auto_sleep_ms > 0U && ms >= s_host_auto_sleep_ms) {
        ms = 0U;
    }
    s_host_auto_dim_ms = ms;
#endif
}

void ui_srv_set_auto_sleep_ms(uint32_t ms) {
#ifndef CATFISHOS_HOST_TEST
    pm_set_auto_sleep_ms(ms);
#else
    s_host_auto_sleep_ms = ms;
    if (ms > 0U && s_host_auto_dim_ms >= ms) {
        s_host_auto_dim_ms = (ms >= 10000U) ? (ms - 5000U) : (ms / 2U);
    }
#endif
}

void ui_srv_set_charging(int enable) {
    (void)pmu_set_user_charge(enable);
    ui_request_render();
}

uint32_t ui_srv_get_threads(struct ui_thread_snap *out, uint32_t max) {
    if (out == NULL || max == 0U) {
        return 0U;
    }
    struct thread_info th[THREAD_MAX];
    uint32_t n = thread_list(th, THREAD_MAX);
    if (n > max) {
        n = max;
    }
    for (uint32_t i = 0U; i < n; i++) {
        out[i].id = th[i].id;
        out[i].switches = th[i].switches;
        out[i].mode = th[i].is_user ? 0U : 1U;
        out[i].state = (th[i].state == THREAD_RUNNING) ? 1U
                     : ((th[i].state == THREAD_READY) ? 0U : 2U);
        out[i].prio = th[i].prio;
        for (size_t k = 0U; k < 15U; k++) {
            out[i].name[k] = th[i].name[k];
            if (th[i].name[k] == '\0') {
                break;
            }
        }
        out[i].name[15] = '\0';
    }
    return n;
}

void ui_srv_get_hms(uint32_t *hh, uint32_t *mm, uint32_t *ss, uint32_t *sub) {
    uint32_t h = 0U, m = 0U, s = 0U;
    rtc_get_hms(&h, &m, &s);
    if (hh != NULL) {
        *hh = h;
    }
    if (mm != NULL) {
        *mm = m;
    }
    if (ss != NULL) {
        *ss = s;
    }
    if (sub != NULL) {
        *sub = rtc_subsec();
    }
}

uint32_t ui_srv_uptime_ms(void) {
    return uptime_ms();
}

uint32_t ui_srv_log_seq(void) {
    return log_write_seq();
}

size_t ui_srv_log_tail(char *dst, size_t cap, uint32_t *out_seq) {
    uint32_t n = log_copy_tail(dst, (uint32_t)cap);
    if (out_seq != NULL) {
        *out_seq = log_write_seq();
    }
    return (size_t)n;
}

static void ui_sleep_display(void);

void ui_srv_sleep_display(void) {
    ui_sleep_display();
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

void ui_draw_wallpaper_band(int16_t y0, int16_t y1) {
    ensure_wallpaper(s_theme);
    if (s_wallpaper_fb != NULL) {
        gfx_copy_rows(&s_ctx, s_wallpaper_fb, y0, y1);
    } else {
        gfx_fill_rect(&s_ctx, 0, y0, UI_W, (int16_t)(y1 - y0), s_themes[s_theme].bg);
    }
}

void ui_request_render(void) {
    s_render_pending = 1U;
}

void ui_request_anim(void) {
    s_anim_req = 1U;
    sync_anim_timer();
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
    uint32_t now = uptime_ms();
    int diff = (int)pct - (int)s_hw_backlight;
    if (diff < 0) {
        diff = -diff;
    }
    if (commit || (diff >= 4 && (uint32_t)(now - s_hw_bl_ms) >= 50U)) {
        (void)lcd_set_backlight(pct);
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

/* ---------- MRU Recents & Navigation Stack ---------- */

static int is_recentable(enum ui_screen scr) {
    return (scr != UI_SCR_HOME && scr != UI_SCR_DRAWER &&
            scr != UI_SCR_RECENTS && scr != UI_SCR_LOCK &&
            scr < UI_SCR_COUNT) ? 1 : 0;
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
        s_recents[0].thumb = (uint16_t *)kmalloc_aligned(
            (size_t)UI_THUMB_W * (size_t)UI_THUMB_H * sizeof(uint16_t), 32U);
        if (s_recents[0].thumb == NULL) {
            return;
        }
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

static void start_transition(enum ui_screen bg, enum ui_screen fg, int closing) {
    s_trans_active = 1U;
    s_trans_closing = closing ? 1U : 0U;
    s_trans_bg_scr = bg;
    s_trans_fg_scr = fg;
    s_trans_start_ms = uptime_ms();
    if (fg == UI_SCR_DRAWER || fg == UI_SCR_RECENTS) {
        s_trans_ox = 0;
        s_trans_oy = closing ? 0 : (UI_H - UI_STATUSBAR_H);
    } else {
        s_trans_ox = closing ? 0 : UI_W;
        s_trans_oy = 0;
    }
    sync_anim_timer();
    ui_render_all();
}

void ui_push_screen(enum ui_screen target) {
    if (target >= UI_SCR_COUNT) {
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
    ui_shade_reset();
    s_screen = target;
    recents_record(target);
    const struct ui_screen_ops *ops = ui_get_screen_ops(target);
    if (ops->on_enter != NULL) {
        ops->on_enter();
    }
    start_transition(prev, target, 0);
}

static void ui_send_cmd(enum ui_screen scr, int cmd, int arg) {
    const struct ui_screen_ops *ops = ui_get_screen_ops(scr);
    if (ops->on_command != NULL) {
        ops->on_command(cmd, arg);
    }
}

void ui_settings_jump(int page_id) {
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
        sync_anim_timer();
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
    ui_shade_reset();
    if (s_screen == UI_SCR_LOCK || s_screen == UI_SCR_HOME) {
        return;
    }
    enum ui_screen old_scr = s_screen;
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
    sync_anim_timer();
    ui_render_all();
}

void ui_launch_app(uint8_t idx) {
    const struct ui_app_manifest *app = ui_app_manifest_at((uint32_t)idx);
    if (app != NULL) {
        ui_push_screen(ui_app_screen(app));
    }
}

void ui_launch_app_manifest(const struct ui_app_manifest *app) {
    if (app != NULL) {
        ui_push_screen(ui_app_screen(app));
    }
}

void ui_launch_app_id(const char *id) {
    ui_launch_app_manifest(ui_app_find_by_id(id));
}

/* ---------- Chrome: Status Bar, Notification Shade, Toast ---------- */

static void render_statusbar(void) {
    const struct ui_theme *t = &s_themes[s_theme];
    uint32_t hh = 0U, mm = 0U, ss = 0U;
    rtc_get_hms(&hh, &mm, &ss);
    (void)ss;
    uint8_t usb_cfg = usb_is_configured() ? 1U : 0U;
    struct pmu_state pst;
    pmu_get_state(&pst);
    uint8_t bat_ok = lcd_battery_present() ? 1U : 0U;

    s_last_min = hh * 60U + mm;
    s_last_usb = usb_cfg;
    s_last_bat_pct = pst.vbat_valid ? pst.battery_pct : 0xFFU;
    s_last_chg = pst.charging;

    gfx_fill_rect(&s_ctx, 0, 0, UI_W, UI_STATUSBAR_H - 1, t->status_bg);
    gfx_fill_rect(&s_ctx, 0, UI_STATUSBAR_H - 1, UI_W, 1, GFX_RGB(0x14, 0x14, 0x14));

    if (usb_cfg) {
        gfx_blit_a4(&s_ctx, 6, 0, &g_ic_stat_usb, t->text_pri);
    }
    gfx_blit_a4(&s_ctx, pst.vbat_valid ? 128 : 162, 0, &g_ic_stat_sig, t->accent);

    uint16_t bat_col = bat_ok ? t->accent : t->text_sec;
    if (pst.charging) {
        bat_col = GFX_RGB(0x99, 0xCC, 0x00);
    } else if (pst.vbat_valid && pst.battery_pct <= 15U) {
        bat_col = GFX_RGB(0xE0, 0x40, 0x30);
    }
    if (pst.vbat_valid) {
        char pbuf[6];
        size_t ppos = 0U;
        ui_fmt_u32(pbuf, sizeof(pbuf), &ppos, pst.battery_pct);
        ui_fmt_ch(pbuf, sizeof(pbuf), &ppos, '%');
        int16_t pw = gfx_measure_text(&g_font_ui_sm, pbuf);
        uint16_t pcol = (pst.battery_pct <= 15U && !pst.charging)
                      ? GFX_RGB(0xE0, 0x40, 0x30) : t->text_pri;
        gfx_draw_text(&s_ctx, (int16_t)(177 - pw), 4, &g_font_ui_sm, pbuf, pcol);
    }
    gfx_blit_a4(&s_ctx, 180, 0, &g_ic_stat_bat, bat_col);
    if (pst.vbat_valid && pst.battery_pct < 100U) {
        int16_t fill_h = (int16_t)((pst.battery_pct * 10U + 5U) / 100U);
        if (fill_h < 10) {
            gfx_fill_rect(&s_ctx, 182, 5, 7, (int16_t)(10 - fill_h), t->status_bg);
        }
    }
    if (pst.charging) {
        gfx_draw_line(&s_ctx, 186, 6, 184, 10, GFX_RGB(0xFF, 0xFF, 0xFF), 1);
        gfx_draw_line(&s_ctx, 184, 10, 186, 10, GFX_RGB(0xFF, 0xFF, 0xFF), 1);
        gfx_draw_line(&s_ctx, 186, 10, 184, 13, GFX_RGB(0xFF, 0xFF, 0xFF), 1);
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
    int32_t rem = (int32_t)(s_toast_until_ms - uptime_ms());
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

static void ui_render_all(void) {
    if (!s_active || s_display_off) {
        return;
    }
    int is_home = (s_screen == UI_SCR_HOME) ? 1 : 0;
    gfx_reset_clip(&s_ctx);
    render_statusbar();

    if (s_trans_active) {
        const struct ui_screen_ops *bg = ui_get_screen_ops(s_trans_bg_scr);
        const struct ui_screen_ops *fg = ui_get_screen_ops(s_trans_fg_scr);
        if ((s_trans_ox > 0 || s_trans_oy > 0) && bg->on_render != NULL) {
            bg->on_render(&s_ctx, 0, 0);
        }
        if (fg->on_render != NULL) {
            fg->on_render(&s_ctx, s_trans_ox, s_trans_oy);
        }
    } else if (!ui_shade_is_opaque(is_home)) {
        const struct ui_screen_ops *ops = ui_get_screen_ops(s_screen);
        if (ops->on_render != NULL) {
            ops->on_render(&s_ctx, 0, 0);
        }
    }

    ui_shade_render(&s_ctx, is_home);
    render_toast_if_active();
    (void)lcd_present();
    s_render_pending = 0U;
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
        int32_t rem = (int32_t)(s_toast_until_ms - uptime_ms());
        if (rem > 0 && (rem <= (int32_t)UI_TOAST_FADE_MS + 16 ||
                        rem > (int32_t)(UI_TOAST_MS - 140))) {
            return 1;
        }
    }
    return 0;
}

static void sync_anim_timer(void) {
    if (s_timer_port == IPC_PORT_NONE) {
        return;
    }
    int need = anim_needed();
    if (need && s_anim_timer_id == 0U) {
        (void)ipc_timer_add(s_timer_port, UI_ANIM_STEP_MS, 1,
                            UI_TIMER_ANIM_CK, &s_anim_timer_id);
    } else if (!need && s_anim_timer_id != 0U) {
        (void)ipc_timer_cancel(s_anim_timer_id);
        s_anim_timer_id = 0U;
    }
}

void ui_show_toast(const char *msg) {
    if (s_toast_fade_timer_id != 0U) {
        (void)ipc_timer_cancel(s_toast_fade_timer_id);
        s_toast_fade_timer_id = 0U;
    }
    if (msg == NULL) {
        s_toast[0] = '\0';
        s_toast_until_ms = 0U;
        sync_anim_timer();
        return;
    }
    size_t i = 0U;
    while (msg[i] != '\0' && i + 1U < sizeof(s_toast)) {
        s_toast[i] = msg[i];
        i++;
    }
    s_toast[i] = '\0';
    s_toast_until_ms = uptime_ms() + UI_TOAST_MS;
    if (s_toast_until_ms == 0U) {
        s_toast_until_ms = 1U;
    }
    if (s_timer_port != IPC_PORT_NONE) {
        (void)ipc_timer_add(s_timer_port, UI_TOAST_MS - UI_TOAST_FADE_MS, 0,
                            UI_TIMER_TOAST_FADE_CK, &s_toast_fade_timer_id);
    }
    sync_anim_timer();
    ui_render_all();
}

static void on_anim_tick(void) {
    uint32_t now = uptime_ms();
    int need_render = 0;

    if (s_trans_active) {
        need_render = 1;
        uint32_t el = now - s_trans_start_ms;
        uint32_t p = (el >= UI_TRANS_MS) ? 256U : ((el * 328U) >> 8);
        if (p > 256U) {
            p = 256U;
        }
        uint32_t eq = ui_ease_out_q8(p);
        if (s_trans_fg_scr == UI_SCR_DRAWER || s_trans_fg_scr == UI_SCR_RECENTS) {
            int16_t full = UI_H - UI_STATUSBAR_H;
            s_trans_oy = s_trans_closing
                       ? (int16_t)((full * (int32_t)eq) >> 8)
                       : (int16_t)(full - ((full * (int32_t)eq) >> 8));
        } else {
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
        need_render = 1;
    }

    const struct ui_screen_ops *ops = ui_get_screen_ops(s_screen);
    s_render_pending = 0U;
    s_anim_req = (ops->on_anim != NULL) ? (uint8_t)(ops->on_anim(now) ? 1U : 0U) : 0U;
    if (s_render_pending) {
        need_render = 1;
    }

    if (s_toast[0] != '\0') {
        int32_t rem = (int32_t)(s_toast_until_ms - now);
        if (rem <= 0) {
            s_toast[0] = '\0';
            s_toast_until_ms = 0U;
            need_render = 1;
        } else if (rem <= (int32_t)UI_TOAST_FADE_MS + 16 ||
                   rem > (int32_t)(UI_TOAST_MS - 140)) {
            need_render = 1;
        }
    }

    if (need_render) {
        ui_render_all();
    }
    sync_anim_timer();
}

static void on_ui_timer(const struct ipc_msg *msg, void *ctx) {
    (void)ctx;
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
    if (msg->arg[1] == UI_TIMER_TOAST_FADE_CK) {
        s_toast_fade_timer_id = 0U;
        sync_anim_timer();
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
    if (s_toast[0] != '\0' && (int32_t)(uptime_ms() - s_toast_until_ms) >= 0) {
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

    uint32_t hh = 0U, mm = 0U, ss = 0U;
    rtc_get_hms(&hh, &mm, &ss);
    (void)ss;
    uint32_t cur_min = hh * 60U + mm;
    uint8_t cur_usb = usb_is_configured() ? 1U : 0U;
    struct pmu_state pst;
    pmu_get_state(&pst);
    uint8_t cur_bat = pst.vbat_valid ? pst.battery_pct : 0xFFU;

    if (!need_full_render &&
        (cur_min != s_last_min || cur_usb != s_last_usb ||
         cur_bat != s_last_bat_pct || pst.charging != s_last_chg)) {
        gfx_set_clip(&s_ctx, 0, 0, UI_W, UI_STATUSBAR_H);
        render_statusbar();
        gfx_reset_clip(&s_ctx);
        (void)lcd_present();
    }

    if (!ui_shade_is_open()) {
        const struct ui_screen_ops *ops = ui_get_screen_ops(s_screen);
        if (ops->on_tick_1s != NULL) {
            s_render_pending = 0U;
            ops->on_tick_1s();
            if (s_render_pending) {
                need_full_render = 1;
            }
        }
    } else {
        need_full_render = 1;
    }

    if (need_full_render) {
        ui_render_all();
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
    ui_shade_reset();
    if (s_home_timer_id != 0U) {
        (void)ipc_timer_cancel(s_home_timer_id);
        s_home_timer_id = 0U;
    }
    if (s_toast_fade_timer_id != 0U) {
        (void)ipc_timer_cancel(s_toast_fade_timer_id);
        s_toast_fade_timer_id = 0U;
    }
    if (s_sec_timer_id != 0U) {
        (void)ipc_timer_cancel(s_sec_timer_id);
        s_sec_timer_id = 0U;
    }
    sync_anim_timer();
}

void ui_on_pm_wake(uint8_t *out_bl_pct) {
    s_display_off = 0;
    if (s_timer_port != IPC_PORT_NONE && s_sec_timer_id == 0U && s_active) {
        (void)ipc_timer_add(s_timer_port, 1000U, 1, UI_TIMER_SEC_CK, &s_sec_timer_id);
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
#ifndef CATFISHOS_HOST_TEST
    pm_enter_sleep();
#else
    ui_on_pm_sleep();
    tsp_irq_enable(0);
    (void)lcd_set_backlight(0U);
    (void)lcd_display_on(0);
    (void)lcd_sleep(1);
#endif
}

static void ui_wake_display(void) {
    if (!s_display_off) {
        return;
    }
#ifndef CATFISHOS_HOST_TEST
    pm_wake();
#else
    uint8_t bl = s_backlight;
    (void)lcd_sleep(0);
    ui_on_pm_wake(&bl);
    (void)lcd_display_on(1);
    (void)lcd_set_backlight(bl);
    tsp_irq_enable(1);
#endif
}

void ui_handle_input(const struct ipc_msg *msg) {
    if (!s_active || msg == NULL) {
        return;
    }

    if (msg->type == IPC_MSG_KEY_DOWN && msg->arg[0] == KPD_KEY_POWER) {
        if (s_display_off) {
            ui_wake_display();
        } else {
            ui_sleep_display();
        }
        return;
    }

    if (s_display_off) {
        if (msg->type == IPC_MSG_KEY_DOWN && msg->arg[0] == KPD_KEY_HOME) {
            ui_wake_display();
        }
        return;
    }

    if (msg->type == IPC_MSG_KEY_DOWN && msg->arg[0] == KPD_KEY_HOME) {
        s_home_key_down = 1U;
        s_home_long_fired = 0U;
        if (s_home_timer_id != 0U) {
            (void)ipc_timer_cancel(s_home_timer_id);
            s_home_timer_id = 0U;
        }
        if (s_timer_port != IPC_PORT_NONE && s_screen != UI_SCR_LOCK) {
            (void)ipc_timer_add(s_timer_port, UI_HOME_LONG_MS, 0,
                                UI_TIMER_HOME_LONG_CK, &s_home_timer_id);
        }
        return;
    }

    if (msg->type == IPC_MSG_KEY_UP && msg->arg[0] == KPD_KEY_HOME) {
        if (s_home_timer_id != 0U) {
            (void)ipc_timer_cancel(s_home_timer_id);
            s_home_timer_id = 0U;
        }
        if (s_home_key_down && !s_home_long_fired) {
            if (ui_shade_is_open()) {
                ui_shade_close(1);
                sync_anim_timer();
            } else if (s_screen != UI_SCR_LOCK) {
                ui_go_back();
            }
        }
        s_home_key_down = 0U;
        s_home_long_fired = 0U;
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
            sync_anim_timer();
        }
        return;
    }

    if (ui_shade_is_open()) {
        if (msg->type == IPC_MSG_TOUCHKEY_DOWN) {
            if (msg->arg[0] == TSP_KEY_RIGHT) {
                ui_shade_close(1);
                sync_anim_timer();
            } else if (msg->arg[0] == TSP_KEY_LEFT) {
                ui_set_theme((s_theme == UI_THEME_GINGERBREAD) ? UI_THEME_HOLO : UI_THEME_GINGERBREAD);
            }
            return;
        }
        if (msg->type == IPC_MSG_KEY_DOWN) {
            if (msg->arg[0] == KPD_KEY_VOL_UP) {
                ui_step_backlight(20);
                return;
            }
            if (msg->arg[0] == KPD_KEY_VOL_DN) {
                ui_step_backlight(-20);
                return;
            }
        }
    }

    if (msg->type == IPC_MSG_TOUCHKEY_DOWN && msg->arg[0] == TSP_KEY_RIGHT) {
        ui_close_to_home();
        return;
    }

    s_render_pending = 0U;
    s_anim_req = 0U;
    if (ui_shade_handle_input(msg)) {
        if (s_anim_req) {
            sync_anim_timer();
        }
        if (s_render_pending) {
            ui_render_all();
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
        if (msg->type == IPC_MSG_TOUCHKEY_DOWN && msg->arg[0] == TSP_KEY_LEFT) {
            if (s_screen == UI_SCR_HOME) {
                ui_push_screen(UI_SCR_SETTINGS);
                return;
            }
        } else if (msg->type == IPC_MSG_KEY_DOWN) {
            if (msg->arg[0] == KPD_KEY_VOL_UP) {
                ui_step_backlight(20);
                return;
            }
            if (msg->arg[0] == KPD_KEY_VOL_DN) {
                ui_step_backlight(-20);
                return;
            }
        }
    }

    if (s_anim_req) {
        sync_anim_timer();
    }
    if (s_render_pending) {
        ui_render_all();
    }
}

/* ---------- Public Lifecycle ---------- */

int ui_init(void) {
    uint16_t *fb = lcd_framebuffer();
    if (fb == NULL) {
        return -1;
    }
    if (s_wallpaper_fb == NULL) {
        s_wallpaper_fb = (uint16_t *)kmalloc_aligned(UI_FB_BYTES, 32U);
    }
    gfx_init(&s_ctx, fb, UI_W, UI_H, 1);
    gfx_set_dirty_cb(&s_ctx, lcd_mark_dirty);

    if (s_timer_port == IPC_PORT_NONE) {
        if (ipc_port_alloc("ui_timer", &s_timer_port) == IPC_OK) {
            (void)ipc_port_bind(s_timer_port, on_ui_timer, NULL);
            (void)ipc_timer_add(s_timer_port, 1000U, 1, UI_TIMER_SEC_CK, &s_sec_timer_id);
        }
    }

    s_ready = 1;
    s_active = 1;
    s_display_off = 0;
    s_stack[0] = UI_SCR_HOME;
    s_stack_len = 1U;
    s_screen = UI_SCR_HOME;
    ui_shade_reset();
    s_hw_backlight = s_backlight;
    for (uint32_t i = 0U; i < (uint32_t)UI_SCR_COUNT; i++) {
        const struct ui_screen_ops *ops = ui_get_screen_ops((enum ui_screen)i);
        if (ops->on_reset != NULL) {
            ops->on_reset();
        }
    }
    ui_get_screen_ops(UI_SCR_HOME)->on_enter();
    ui_render_all();
    klog_info("[UI] Modular Gingerbread/Holo compositor active (240x320, 62fps anim / 0fps idle)\n");
    return 0;
}

void ui_set_enabled(int on) {
    if (!s_ready) {
        return;
    }
    s_active = on ? 1 : 0;
    if (s_active) {
        ui_shade_close(0);
        ui_get_screen_ops(s_screen)->on_enter();
        ui_render_all();
    }
    sync_anim_timer();
}

int ui_is_active(void) {
    return s_active;
}

void ui_set_theme(enum ui_theme_id theme) {
    if ((uint32_t)theme >= (uint32_t)UI_THEME_COUNT) {
        return;
    }
    s_theme = theme;
    if (s_active) {
        ui_render_all();
    }
}

enum ui_theme_id ui_get_theme(void) {
    return s_theme;
}
