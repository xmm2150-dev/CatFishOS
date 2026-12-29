/*
 * app_calc.c - CyanogenMod 13.0 ExactCalculator (integer-only, overflow-safe).
 * Top-level app: NO back arrow in the display area.
 */
#include "ui_kit.h"

#include <limits.h>

static int32_t s_acc;
static int32_t s_cur;
static char    s_op;
static uint8_t s_fresh = 1U;
static uint8_t s_err;
static int8_t  s_hot = -1;

static const char *const s_num_keys[12] = {
    "7", "8", "9",
    "4", "5", "6",
    "1", "2", "3",
    "C", "0", "=",
};
static const char *const s_op_keys[5] = { "DEL", "/", "x", "-", "+" };

#define CALC_DISP_Y  UI_STATUS_H
#define CALC_DISP_H  86
#define CALC_PAD_Y   (CALC_DISP_Y + CALC_DISP_H)
#define CALC_PAD_H   (UI_H - CALC_PAD_Y)
#define CALC_NUM_W   174
#define CALC_OP_X    CALC_NUM_W
#define CALC_OP_W    56
#define CALC_EDGE_X  (CALC_OP_X + CALC_OP_W)

static void calc_enter(int32_t arg) {
    (void)arg;
    s_hot = -1;
}

static void calc_draw(struct gfx_ctx *ctx) {
    ui_kit_draw_statusbar(ctx, CM_CYAN_500);
    gfx_fill_rect(ctx, 0, CALC_DISP_Y, UI_W, CALC_DISP_H, CM_WHITE);

    struct ui_strbuf sb;
    if (s_op != 0) {
        char expr[24];
        ui_sb_init(&sb, expr, sizeof(expr));
        ui_sb_i32(&sb, s_acc);
        ui_sb_putc(&sb, ' ');
        ui_sb_putc(&sb, s_op);
        int16_t ew = gfx_measure_text(&g_font_md, expr);
        gfx_draw_text(ctx, (int16_t)(UI_W - 14 - ew), CALC_DISP_Y + 12,
                      &g_font_md, expr, CM_TEXT_LIGHT_SEC);
    }

    char disp[16];
    if (s_err) {
        ui_strcpy(disp, "Error", sizeof(disp));
        int16_t sw = gfx_measure_text(&g_font_lg, disp);
        gfx_draw_text(ctx, (int16_t)(UI_W - 12 - sw), CALC_DISP_Y + 46,
                      &g_font_lg, disp, CM_CALC_ERR);
    } else {
        ui_sb_init(&sb, disp, sizeof(disp));
        ui_sb_i32(&sb, s_cur);
        int16_t dw = gfx_measure_text(&g_font_clock, disp);
        if (dw <= UI_W - 24) {
            gfx_draw_text(ctx, (int16_t)(UI_W - 12 - dw), CALC_DISP_Y + 30,
                          &g_font_clock, disp, CM_TEXT_LIGHT_PRI);
        } else {
            int16_t sw = gfx_measure_text(&g_font_lg, disp);
            gfx_draw_text(ctx, (int16_t)(UI_W - 12 - sw), CALC_DISP_Y + 46,
                          &g_font_lg, disp, CM_TEXT_LIGHT_PRI);
        }
    }

    gfx_fill_rect(ctx, 0, CALC_PAD_Y, CALC_NUM_W, CALC_PAD_H, CM_CALC_NUM);
    int16_t cw = CALC_NUM_W / 3;
    int16_t ch = CALC_PAD_H / 4;
    for (int i = 0; i < 12; i++) {
        int16_t kx = (int16_t)((i % 3) * cw);
        int16_t ky = (int16_t)(CALC_PAD_Y + (i / 3) * ch);
        if (s_hot == i) {
            gfx_fill_rect_a4(ctx, kx, ky, cw, ch, CM_WHITE, 3U);
        }
        int16_t lw = gfx_measure_text(&g_font_lg, s_num_keys[i]);
        gfx_draw_text(ctx, (int16_t)(kx + (cw - lw) / 2),
                      (int16_t)(ky + (ch - g_font_lg.line_h) / 2 + 2),
                      &g_font_lg, s_num_keys[i], CM_WHITE);
    }

    gfx_fill_rect(ctx, CALC_OP_X, CALC_PAD_Y, CALC_OP_W, CALC_PAD_H, CM_CALC_OP);
    int16_t oh = CALC_PAD_H / 5;
    for (int i = 0; i < 5; i++) {
        int16_t ky = (int16_t)(CALC_PAD_Y + i * oh);
        if (s_hot == 20 + i) {
            gfx_fill_rect_a4(ctx, CALC_OP_X, ky, CALC_OP_W, oh, CM_WHITE, 3U);
        }
        const struct gfx_font *f = (i == 0) ? &g_font_sm : &g_font_lg;
        int16_t lw = gfx_measure_text(f, s_op_keys[i]);
        gfx_draw_text(ctx, (int16_t)(CALC_OP_X + (CALC_OP_W - lw) / 2),
                      (int16_t)(ky + (oh - f->line_h) / 2 + 1),
                      f, s_op_keys[i], CM_WHITE);
    }

    gfx_fill_rect(ctx, CALC_EDGE_X, CALC_PAD_Y, (int16_t)(UI_W - CALC_EDGE_X),
                  CALC_PAD_H, CM_TEAL_A400);
    gfx_draw_shadow_h(ctx, 0, CALC_PAD_Y, UI_W, 3);
}

static void calc_apply(void) {
    int32_t res = s_acc;
    if (s_op == '+') {
        if ((s_cur > 0 && s_acc > INT32_MAX - s_cur) ||
            (s_cur < 0 && s_acc < INT32_MIN - s_cur)) {
            s_err = 1U;
            s_op = 0;
            return;
        }
        res = s_acc + s_cur;
    } else if (s_op == '-') {
        if ((s_cur < 0 && s_acc > INT32_MAX + s_cur) ||
            (s_cur > 0 && s_acc < INT32_MIN + s_cur)) {
            s_err = 1U;
            s_op = 0;
            return;
        }
        res = s_acc - s_cur;
    } else if (s_op == 'x') {
        if (s_acc != 0 && s_cur != 0) {
            int neg = (s_acc < 0) ^ (s_cur < 0);
            uint32_t ua = (s_acc < 0) ? ((uint32_t)(-(s_acc + 1)) + 1U) : (uint32_t)s_acc;
            uint32_t ub = (s_cur < 0) ? ((uint32_t)(-(s_cur + 1)) + 1U) : (uint32_t)s_cur;
            uint32_t lim = neg ? ((uint32_t)INT32_MAX + 1U) : (uint32_t)INT32_MAX;
            if (ua > lim / ub) {
                s_err = 1U;
                s_op = 0;
                return;
            }
            uint32_t p = ua * ub;
            res = neg ? ((p == ((uint32_t)INT32_MAX + 1U)) ? INT32_MIN : -(int32_t)p)
                      : (int32_t)p;
        } else {
            res = 0;
        }
    } else if (s_op == '/') {
        if (s_cur == 0 || (s_acc == INT32_MIN && s_cur == -1)) {
            s_err = 1U;
            s_op = 0;
            return;
        }
        res = s_acc / s_cur;
    } else {
        res = s_cur;
    }
    s_acc = res;
    s_cur = res;
}

static int calc_touch(int ev, int16_t x, int16_t y) {
    if (ev == UI_EV_DOWN && y >= CALC_PAD_Y) {
        if (x < CALC_NUM_W) {
            int col = x / (CALC_NUM_W / 3);
            int row = (y - CALC_PAD_Y) / (CALC_PAD_H / 4);
            if (col >= 0 && col < 3 && row >= 0 && row < 4) {
                s_hot = (int8_t)(row * 3 + col);
                ui_srv_invalidate_band(CALC_PAD_Y, UI_H);
            }
        } else if (x < CALC_EDGE_X) {
            int row = (y - CALC_PAD_Y) / (CALC_PAD_H / 5);
            if (row >= 0 && row < 5) {
                s_hot = (int8_t)(20 + row);
                ui_srv_invalidate_band(CALC_PAD_Y, UI_H);
            }
        }
        return 1;
    }
    if (ev == UI_EV_UP && s_hot >= 0) {
        int hot = s_hot;
        s_hot = -1;
        if (!ui_srv_gesture_is_tap()) {
            ui_srv_invalidate_band(CALC_PAD_Y, UI_H);
            return 1;
        }
        if (hot < 12) {
            char c = s_num_keys[hot][0];
            if (c == 'C') {
                s_acc = 0;
                s_cur = 0;
                s_op = 0;
                s_err = 0U;
                s_fresh = 1U;
            } else if (c == '=') {
                s_err = 0U;
                calc_apply();
                s_op = 0;
                s_fresh = 1U;
            } else {
                if (s_fresh) {
                    s_cur = 0;
                    s_fresh = 0U;
                    s_err = 0U;
                }
                if (s_cur < 200000000 && s_cur > -200000000) {
                    s_cur = s_cur * 10 + (c - '0');
                }
            }
        } else if (hot >= 20 && hot < 25) {
            int op_i = hot - 20;
            if (op_i == 0) {
                s_cur /= 10;
                s_err = 0U;
                s_fresh = 0U;
            } else {
                if (!s_fresh && !s_err) calc_apply();
                if (!s_err) {
                    s_op = s_op_keys[op_i][0];
                    s_acc = s_cur;
                    s_fresh = 1U;
                }
            }
        }
        ui_srv_invalidate_band(CALC_DISP_Y, UI_H);
        return 1;
    }
    return 0;
}

const struct ui_app_desc g_app_calc = {
    .id          = UI_SCR_CALC,
    .name        = "Calc",
    .icon        = &g_ic_app_calc,
    .in_launcher = 1U,
    .dock_slot   = -1,
    .on_enter    = calc_enter,
    .on_leave    = NULL,
    .on_tick_1s  = NULL,
    .on_anim     = NULL,
    .on_draw     = calc_draw,
    .on_touch    = calc_touch,
    .on_back     = NULL,
};
