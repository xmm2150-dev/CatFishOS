/*
 * app_touch.c - Touchscreen live digitizer test built with ui_page & ui_srv.
 */

#include "ui_kit.h"

#include <stddef.h>

#define TOUCH_SEG_MAX 64U

struct touch_seg {
    int16_t x0, y0, x1, y1;
};

static struct ui_page    s_t_pg;
static struct touch_seg  s_tseg[TOUCH_SEG_MAX];
static uint16_t          s_tseg_head;
static uint16_t          s_tseg_cnt;
static uint8_t           s_t_down;
static int16_t           s_t_x;
static int16_t           s_t_y;

static void touch_on_act(void *user, int hit_id) {
    (void)user;
    if (hit_id == UI_ACT_HIT_1) {
        s_tseg_head = 0U;
        s_tseg_cnt = 0U;
        ui_request_render();
    }
}

static void touch_on_reset(void) {
    s_tseg_head = 0U;
    s_tseg_cnt = 0U;
    s_t_down = 0U;
    ui_page_init(&s_t_pg, "Touch Test", 1, NULL, &g_ic_menu_refresh);
    s_t_pg.icon = &g_ic_app_touch;
    s_t_pg.on_act = touch_on_act;
}

static void touch_on_enter(void) {
    s_t_down = 0U;
    ui_page_reset_hot(&s_t_pg);
}

static void touch_on_render(struct gfx_ctx *ctx, int16_t ox, int16_t oy) {
    (void)oy;
    const struct ui_theme *t = ui_theme_cur();
    ui_page_begin(&s_t_pg, ctx, ox, t->bg);

    gfx_fill_rect(ctx, ox, UI_CONTENT_Y0, UI_W, 24, t->card_bg);
    gfx_fill_rect(ctx, ox, UI_CONTENT_Y0 + 24, UI_W, 1, t->divider);

    struct ui_sys_stats st;
    ui_srv_get_stats(&st);
    char info[40];
    size_t pos = 0U;
    ui_fmt_str(info, sizeof(info), &pos, "X=");
    ui_fmt_i32(info, sizeof(info), &pos, (int32_t)(s_t_down ? s_t_x : st.tsp_x));
    ui_fmt_str(info, sizeof(info), &pos, " Y=");
    ui_fmt_i32(info, sizeof(info), &pos, (int32_t)(s_t_down ? s_t_y : st.tsp_y));
    ui_fmt_str(info, sizeof(info), &pos, " | samples=");
    ui_fmt_u32(info, sizeof(info), &pos, st.tsp_samples);
    gfx_draw_text(ctx, (int16_t)(ox + 10), UI_CONTENT_Y0 + 6, &g_font_ui_sm, info, t->text_pri);

    int16_t cy0 = UI_CONTENT_Y0 + 25;
    gfx_set_clip(ctx, ox, cy0, UI_W, UI_H);
    gfx_fill_rect(ctx, ox, cy0, UI_W, (int16_t)(UI_H - cy0), t->bg);

    for (int16_t gx = 24; gx < UI_W; gx = (int16_t)(gx + 24)) {
        gfx_fill_rect(ctx, (int16_t)(ox + gx), cy0, 1, (int16_t)(UI_H - cy0),
                      GFX_RGB(0x16, 0x18, 0x1C));
    }
    for (int16_t gy = cy0 + 24; gy < UI_H; gy = (int16_t)(gy + 24)) {
        gfx_fill_rect(ctx, ox, gy, UI_W, 1, GFX_RGB(0x16, 0x18, 0x1C));
    }

    uint16_t start = (s_tseg_cnt < TOUCH_SEG_MAX) ? 0U : s_tseg_head;
    for (uint16_t i = 0U; i < s_tseg_cnt; i++) {
        uint16_t idx = (uint16_t)((start + i) % TOUCH_SEG_MAX);
        gfx_draw_line(ctx, (int16_t)(ox + s_tseg[idx].x0), s_tseg[idx].y0,
                      (int16_t)(ox + s_tseg[idx].x1), s_tseg[idx].y1, t->accent, 2);
    }

    if (s_t_down && s_t_y >= cy0) {
        gfx_fill_rect(ctx, ox, s_t_y, UI_W, 1, t->text_sec);
        gfx_fill_rect(ctx, (int16_t)(ox + s_t_x), cy0, 1, (int16_t)(UI_H - cy0), t->text_sec);
        gfx_fill_circle(ctx, (int16_t)(ox + s_t_x), s_t_y, 5, t->accent);
    } else if (s_tseg_cnt == 0U) {
        ui_draw_centered_text(ctx, (int16_t)(ox + 120), 192, &g_font_ui_sm,
                              "Draw here to test touch", t->text_sec, t->text_sec);
    }
    ui_page_end(&s_t_pg, ctx, ox);
}

static int touch_on_input(const struct ipc_msg *msg) {
    if (msg->type == IPC_MSG_TOUCH_DOWN) {
        int16_t x = (int16_t)msg->arg[0];
        int16_t y = (int16_t)msg->arg[1];
        if (y >= UI_CONTENT_Y0 + 25) {
            s_t_down = 1U;
            s_t_x = x;
            s_t_y = y;
            ui_request_render();
            return 1;
        }
        if (y >= UI_CONTENT_Y0) {
            return 1;
        }
    } else if (msg->type == IPC_MSG_TOUCH_MOVE && s_t_down) {
        int16_t x = (int16_t)msg->arg[0];
        int16_t y = (int16_t)msg->arg[1];
        if (y >= UI_CONTENT_Y0 + 25) {
            s_tseg[s_tseg_head].x0 = s_t_x;
            s_tseg[s_tseg_head].y0 = s_t_y;
            s_tseg[s_tseg_head].x1 = x;
            s_tseg[s_tseg_head].y1 = y;
            s_tseg_head = (uint16_t)((s_tseg_head + 1U) % TOUCH_SEG_MAX);
            if (s_tseg_cnt < TOUCH_SEG_MAX) {
                s_tseg_cnt++;
            }
            s_t_x = x;
            s_t_y = y;
            ui_request_render();
        } else {
            s_t_down = 0U;
        }
        return 1;
    } else if (msg->type == IPC_MSG_TOUCH_UP && s_t_down) {
        s_t_down = 0U;
        ui_request_render();
        return 1;
    }
    return ui_page_handle_input(&s_t_pg, msg);
}

static const struct ui_screen_ops s_touch_ops = {
    "Touch Test", touch_on_enter, touch_on_reset, touch_on_render,
    touch_on_input, NULL, NULL, NULL, NULL
};

const struct ui_app_manifest g_app_touch = {
    "org.catfishos.touch", "Touch", UI_APP_CAT_DIAGNOSTIC, &g_ic_app_touch, &s_touch_ops,
    NULL, 0U
};
