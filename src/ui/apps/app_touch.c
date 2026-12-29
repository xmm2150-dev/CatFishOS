/*
 * app_touch.c - AOSP PointerLocation touch diagnostic overlay.
 * Top-level app: NO back arrow; CLEAR button on the right of readout bar.
 */
#include "ui_kit.h"

#define TRAIL_MAX 64

static int16_t s_tr_x[TRAIL_MAX];
static int16_t s_tr_y[TRAIL_MAX];
static uint8_t s_tr_len;
static int16_t s_pt_x = -1;
static int16_t s_pt_y = -1;
static uint8_t s_pt_down;

static void touch_enter(int32_t arg) {
    (void)arg;
    s_tr_len = 0U;
    s_pt_x = -1;
    s_pt_y = -1;
    s_pt_down = 0U;
}

static void touch_draw(struct gfx_ctx *ctx) {
    gfx_fill_rect(ctx, 0, 0, UI_W, UI_H, CM_BLACK);
    gfx_fill_rect(ctx, 0, 0, UI_W, 24, CM_BG_900);

    char info[36];
    struct ui_strbuf sb;
    ui_sb_init(&sb, info, sizeof(info));
    if (s_pt_x >= 0) {
        ui_sb_puts(&sb, "X:");
        ui_sb_i32(&sb, s_pt_x);
        ui_sb_puts(&sb, "  Y:");
        ui_sb_i32(&sb, s_pt_y);
        ui_sb_puts(&sb, s_pt_down ? "  DOWN" : "  UP");
    } else {
        ui_sb_puts(&sb, "PointerLocation - drag");
    }
    gfx_draw_text(ctx, 8, 5, &g_font_sm, info, CM_TEAL_200);
    ui_kit_draw_flat_btn(ctx, UI_W - 44, 3, 40, 18, "CLR", CM_BG_SEC, CM_WHITE, 0, 0);

    for (int16_t gx = 40; gx < UI_W; gx += 40) {
        gfx_fill_rect(ctx, gx, 24, 1, UI_H - 24, GFX_HEX(0x1A1A1AU));
    }
    for (int16_t gy = 60; gy < UI_H; gy += 40) {
        gfx_fill_rect(ctx, 0, gy, UI_W, 1, GFX_HEX(0x1A1A1AU));
    }

    struct gfx_clip saved;
    gfx_clip_push(ctx, 0, 24, UI_W, UI_H, &saved);
    for (uint8_t i = 1U; i < s_tr_len; i++) {
        gfx_draw_line(ctx, s_tr_x[i - 1U], s_tr_y[i - 1U],
                      s_tr_x[i], s_tr_y[i], CM_CYAN_500, 2);
    }

    if (s_pt_x >= 0 && s_pt_y >= 24) {
        gfx_fill_rect(ctx, 0, s_pt_y, UI_W, 1, CM_CYAN_500);
        gfx_fill_rect(ctx, s_pt_x, 24, 1, (int16_t)(UI_H - 24), CM_CYAN_500);
        gfx_circle_outline(ctx, s_pt_x, s_pt_y, 10, CM_CALC_ERR, 15U);
    }
    gfx_clip_pop(ctx, &saved);
}

static int touch_touch(int ev, int16_t x, int16_t y) {
    if (ev == UI_EV_UP && ui_srv_gesture_is_tap() && ui_pt_in(x, y, UI_W - 46, 0, 46, 24)) {
        touch_enter(0);
        ui_srv_invalidate();
        return 1;
    }
    s_pt_x = x;
    s_pt_y = y;
    s_pt_down = (ev != UI_EV_UP) ? 1U : 0U;
    if (ev == UI_EV_DOWN) {
        s_tr_len = 1U;
        s_tr_x[0] = x;
        s_tr_y[0] = y;
    } else if (ev == UI_EV_MOVE && s_tr_len < TRAIL_MAX) {
        s_tr_x[s_tr_len] = x;
        s_tr_y[s_tr_len] = y;
        s_tr_len++;
    }
    ui_srv_invalidate();
    return 1;
}

const struct ui_app_desc g_app_touch = {
    .id          = UI_SCR_TOUCH,
    .name        = "Touch",
    .icon        = &g_ic_app_touch,
    .in_launcher = 1U,
    .dock_slot   = -1,
    .on_enter    = touch_enter,
    .on_leave    = NULL,
    .on_tick_1s  = NULL,
    .on_anim     = NULL,
    .on_draw     = touch_draw,
    .on_touch    = touch_touch,
    .on_back     = NULL,
};
