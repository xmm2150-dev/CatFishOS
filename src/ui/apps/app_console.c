/*
 * app_console.c - Scrollable Terminal kernel log viewer.
 * Top-level app: NO back arrow (show_up = 0). Refresh icon on right.
 */
#include "ui_kit.h"

#define CON_WRAP_COLS 38
#define CON_LINE_H    15

static struct ui_abi_klog s_klog;
static uint32_t           s_klog_seq;
static struct ui_scroll   s_sc;

static int16_t count_wrapped_lines(void) {
    if (s_klog.len == 0U) {
        return 1;
    }
    int16_t lines = 0;
    int col = 0;
    for (uint32_t i = 0U; i <= s_klog.len; i++) {
        char c = (i < s_klog.len) ? s_klog.text[i] : '\0';
        if (c == '\r') continue;
        if (c == '\n' || c == '\0' || col >= CON_WRAP_COLS) {
            if (col > 0) lines++;
            col = 0;
            if (c == '\0') break;
            if (c == '\n') continue;
        }
        col++;
    }
    return (lines > 0) ? lines : 1;
}

static void console_tick(void) {
    if (ui_srv_ctl(UI_CTL_GET_KLOG, &s_klog, sizeof(s_klog)) == 0 &&
        s_klog.seq != s_klog_seq) {
        if (s_klog.len > UI_ABI_KLOG_MAX) s_klog.len = UI_ABI_KLOG_MAX;
        s_klog_seq = s_klog.seq;
        int32_t h = (int32_t)count_wrapped_lines() * CON_LINE_H + 12;
        ui_kit_scroll_set_max(&s_sc, (h > UI_BODY_H) ? (h - UI_BODY_H) : 0);
        ui_srv_invalidate_band(UI_BODY_Y, UI_H);
    }
}

static void console_enter(int32_t arg) {
    (void)arg;
    s_klog_seq = 0xFFFFFFFFU;
    ui_kit_scroll_init(&s_sc, 0);
    console_tick();
}

static void console_anim(uint32_t now_ms) {
    if (ui_kit_scroll_tick(&s_sc, now_ms)) {
        ui_srv_invalidate_band(UI_BODY_Y, UI_H);
    }
}

static void console_draw(struct gfx_ctx *ctx) {
    gfx_fill_rect(ctx, 0, UI_BODY_Y, UI_W, UI_BODY_H, CM_GREY_900);

    struct gfx_clip saved;
    gfx_clip_push(ctx, 0, UI_BODY_Y, UI_W, UI_H, &saved);
    int16_t y = (int16_t)(UI_BODY_Y + 6 - ui_kit_scroll_px(&s_sc));

    if (s_klog.len == 0U) {
        gfx_draw_text(ctx, 8, y, &g_font_sm, "(klog empty)", CM_GREEN);
    } else {
        char buf[CON_WRAP_COLS + 2];
        int col = 0;
        for (uint32_t i = 0U; i <= s_klog.len; i++) {
            char c = (i < s_klog.len) ? s_klog.text[i] : '\0';
            if (c == '\r') continue;
            if (c == '\n' || c == '\0' || col >= CON_WRAP_COLS) {
                buf[col] = '\0';
                if (col > 0) {
                    if (y + CON_LINE_H > UI_BODY_Y && y < UI_H) {
                        uint16_t lc = (buf[0] == '[') ? CM_TEAL_200 : CM_GREY_300;
                        gfx_draw_text_clipped(ctx, 6, y, UI_W - 14, &g_font_sm, buf, lc);
                    }
                    y = (int16_t)(y + CON_LINE_H);
                }
                col = 0;
                if (c == '\0') break;
                if (c == '\n') continue;
            }
            buf[col++] = c;
        }
    }

    ui_kit_scroll_draw_bar(&s_sc, ctx, UI_BODY_Y, UI_BODY_H, CM_BG_200);
    gfx_clip_pop(ctx, &saved);

    ui_kit_draw_appbar(ctx, CM_BLACK, CM_BG_800, "Terminal", 0, &g_ic_refresh);
}

static int console_touch(int ev, int16_t x, int16_t y) {
    int ab = ui_kit_appbar_touch(ev, x, y, 0, 1);
    if (ab == UI_APPBAR_ACTION) {
        s_klog_seq = 0xFFFFFFFFU;
        console_tick();
        ui_srv_toast("Log refreshed");
        return 1;
    }
    if ((s_sc.dragging || y >= UI_BODY_Y) && ui_kit_scroll_touch(&s_sc, ev, ui_srv_now_ms())) {
        ui_srv_invalidate_band(UI_BODY_Y, UI_H);
        return 1;
    }
    return 0;
}

const struct ui_app_desc g_app_console = {
    .id          = UI_SCR_CONSOLE,
    .name        = "Console",
    .icon        = &g_ic_app_console,
    .in_launcher = 1U,
    .dock_slot   = 2,
    .on_enter    = console_enter,
    .on_leave    = NULL,
    .on_tick_1s  = console_tick,
    .on_anim     = console_anim,
    .on_draw     = console_draw,
    .on_touch    = console_touch,
    .on_back     = NULL,
};
