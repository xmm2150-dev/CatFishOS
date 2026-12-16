/*
 * app_calc.c - AOSP Holo Calculator app built with ui_page & ui_kit_draw_key.
 */

#include "ui_kit.h"

#include <stddef.h>

static const char s_calc_keys[16] = {
    '7', '8', '9', '/',
    '4', '5', '6', '*',
    '1', '2', '3', '-',
    'C', '0', '=', '+'
};

static struct ui_page s_calc_pg;
static int32_t        s_calc_acc;
static int32_t        s_calc_cur;
static char           s_calc_op;
static uint8_t        s_calc_fresh = 1U;
static uint8_t        s_calc_err;
static int8_t         s_calc_hot = -1;

#define CALC_LIMIT 999999999LL

static void calc_apply_op(void) {
    int64_t a = (int64_t)s_calc_acc;
    int64_t b = (int64_t)s_calc_cur;
    int64_t res = a;

    if (s_calc_op == '+') {
        res = a + b;
    } else if (s_calc_op == '-') {
        res = a - b;
    } else if (s_calc_op == '*') {
        res = a * b;
    } else if (s_calc_op == '/') {
        if (s_calc_cur == 0) {
            s_calc_err = 1U;
            return;
        }
        res = (int64_t)(s_calc_acc / s_calc_cur);
    }
    if (res > CALC_LIMIT || res < -CALC_LIMIT) {
        s_calc_err = 1U;
        return;
    }
    s_calc_acc = (int32_t)res;
}

static void calc_press_key(char k) {
    if (k == 'C') {
        s_calc_acc = 0;
        s_calc_cur = 0;
        s_calc_op = '\0';
        s_calc_fresh = 1U;
        s_calc_err = 0U;
        return;
    }
    if (s_calc_err) {
        if (k >= '0' && k <= '9') {
            s_calc_acc = 0;
            s_calc_op = '\0';
            s_calc_err = 0U;
            s_calc_cur = (int32_t)(k - '0');
            s_calc_fresh = 0U;
        }
        return;
    }
    if (k >= '0' && k <= '9') {
        int32_t d = (int32_t)(k - '0');
        if (s_calc_fresh) {
            s_calc_cur = d;
            s_calc_fresh = 0U;
        } else if (s_calc_cur <= 99999999 && s_calc_cur >= -99999999) {
            s_calc_cur = (s_calc_cur < 0) ? (s_calc_cur * 10 - d) : (s_calc_cur * 10 + d);
        }
        return;
    }
    if (k == '=') {
        if (s_calc_op != '\0') {
            calc_apply_op();
            s_calc_cur = s_calc_acc;
            s_calc_op = '\0';
            s_calc_fresh = 1U;
        }
        return;
    }
    if (s_calc_op != '\0' && !s_calc_fresh) {
        calc_apply_op();
        s_calc_cur = s_calc_acc;
    } else {
        s_calc_acc = s_calc_cur;
    }
    s_calc_op = k;
    s_calc_fresh = 1U;
}

static int calc_hit_btn(int16_t x, int16_t y) {
    if (x < 8 || y < 126) {
        return -1;
    }
    int16_t rx = (int16_t)(x - 8);
    int16_t ry = (int16_t)(y - 126);
    int16_t col = rx / 56;
    int16_t row = ry / 48;
    if (col < 0 || col >= 4 || row < 0 || row >= 4) {
        return -1;
    }
    if ((rx % 56) >= 55 || (ry % 48) >= 47) {
        return -1;
    }
    return row * 4 + col;
}

static void calc_on_reset(void) {
    s_calc_acc = 0;
    s_calc_cur = 0;
    s_calc_op = '\0';
    s_calc_fresh = 1U;
    s_calc_err = 0U;
    s_calc_hot = -1;
    ui_page_init(&s_calc_pg, "Calculator", 1, NULL, NULL);
    s_calc_pg.icon = &g_ic_app_calc;
}

static void calc_on_enter(void) {
    s_calc_hot = -1;
    ui_page_reset_hot(&s_calc_pg);
}

static void calc_on_render(struct gfx_ctx *ctx, int16_t ox, int16_t oy) {
    (void)oy;
    const struct ui_theme *t = ui_theme_cur();
    ui_page_begin(&s_calc_pg, ctx, ox, GFX_RGB(0x00, 0x00, 0x00));

    /* AOSP Holo borderless numeric display + cyan hairline */
    gfx_fill_rect(ctx, ox, UI_CONTENT_Y0, UI_W, 66, GFX_RGB(0x06, 0x06, 0x06));
    gfx_fill_rect(ctx, ox, 123, UI_W, 1, t->accent);

    if (s_calc_op != '\0' && !s_calc_err) {
        char sub[20];
        size_t pos = 0U;
        ui_fmt_i32(sub, sizeof(sub), &pos, s_calc_acc);
        ui_fmt_ch(sub, sizeof(sub), &pos, ' ');
        ui_fmt_ch(sub, sizeof(sub), &pos, s_calc_op);
        int16_t sw = gfx_measure_text(&g_font_ui_sm, sub);
        gfx_draw_text(ctx, (int16_t)(ox + 226 - sw), 68, &g_font_ui_sm, sub, t->text_sec);
    }

    char val[20];
    if (s_calc_err) {
        val[0] = 'E'; val[1] = 'r'; val[2] = 'r'; val[3] = '\0';
    } else {
        size_t pos = 0U;
        ui_fmt_i32(val, sizeof(val), &pos, s_calc_cur);
    }
    int16_t vw = gfx_measure_text(&g_font_ui_xl, val);
    gfx_draw_text(ctx, (int16_t)(ox + 226 - vw), 88, &g_font_ui_xl, val,
                  s_calc_err ? GFX_RGB(0xEE, 0x44, 0x44) : GFX_RGB(0xFF, 0xFF, 0xFF));

    /* Flush AOSP Holo 4x4 grid */
    for (int i = 0; i < 16; i++) {
        int col = i % 4;
        int row = i / 4;
        int16_t bx = (int16_t)(ox + 8 + col * 56);
        int16_t by = (int16_t)(126 + row * 48);
        char kc = s_calc_keys[i];
        int is_op = (kc == '/' || kc == '*' || kc == '-' || kc == '+' || kc == '=' || kc == 'C');
        uint16_t bg = (kc == '=') ? t->accent_dark
                    : (is_op ? GFX_RGB(0x22, 0x22, 0x22) : GFX_RGB(0x13, 0x13, 0x13));
        char lbl[2] = { kc, '\0' };
        uint16_t fg = (kc == 'C') ? t->accent : GFX_RGB(0xF0, 0xF0, 0xF0);
        ui_kit_draw_key(ctx, bx, by, 55, 47, lbl, bg, fg, s_calc_hot == (int8_t)i);
    }
    ui_page_end(&s_calc_pg, ctx, ox);
}

static int calc_on_input(const struct ipc_msg *msg) {
    if (msg->type == IPC_MSG_TOUCH_DOWN) {
        int16_t x = (int16_t)msg->arg[0];
        int16_t y = (int16_t)msg->arg[1];
        if (y >= UI_CONTENT_Y0) {
            s_calc_hot = (int8_t)calc_hit_btn(x, y);
            if (s_calc_hot >= 0) {
                ui_request_render();
            }
            return 1;
        }
    } else if (msg->type == IPC_MSG_TOUCH_MOVE && s_calc_hot >= 0) {
        int16_t x = (int16_t)msg->arg[0];
        int16_t y = (int16_t)msg->arg[1];
        if (calc_hit_btn(x, y) != (int)s_calc_hot) {
            s_calc_hot = -1;
            ui_request_render();
        }
        return 1;
    } else if (msg->type == IPC_MSG_TOUCH_UP && s_calc_hot >= 0) {
        int16_t x = (int16_t)msg->arg[0];
        int16_t y = (int16_t)msg->arg[1];
        int8_t hb = s_calc_hot;
        s_calc_hot = -1;
        if (calc_hit_btn(x, y) == (int)hb) {
            calc_press_key(s_calc_keys[hb]);
        }
        ui_request_render();
        return 1;
    }
    return ui_page_handle_input(&s_calc_pg, msg);
}

static const struct ui_screen_ops s_calc_ops = {
    "Calculator", calc_on_enter, calc_on_reset, calc_on_render,
    calc_on_input, NULL, NULL, NULL, NULL
};

const struct ui_app_manifest g_app_calc = {
    "org.catfishos.calc", "Calc", UI_APP_CAT_UTILITY, &g_ic_app_calc, &s_calc_ops
};
