/*
 * app_clock.c - AOSP ICS/JB DeskClock & Stopwatch app.
 */

#include "ui_kit.h"

#include <stddef.h>

static uint8_t  s_clk_tab;
static int16_t  s_clk_tab_ind_x;
static int8_t   s_clk_hot_tab = -1;
static int      s_clk_act_hot = UI_ACT_HIT_NONE;
static int8_t   s_clk_hot_btn = -1; /* 0=start/stop, 1=lap/reset */
static uint8_t  s_sw_running;
static uint32_t s_sw_start_ms;
static uint32_t s_sw_accum_ms;
static uint32_t s_sw_laps[3];
static uint8_t  s_sw_lap_cnt;
static uint32_t s_sw_last_tenth;

static uint32_t sw_elapsed_ms(void) {
    return s_sw_running ? (s_sw_accum_ms + (ui_srv_uptime_ms() - s_sw_start_ms))
                        : s_sw_accum_ms;
}

static void format_sw_ms(char *buf, size_t cap, uint32_t ms) {
    uint32_t tenths = (ms / 100U) % 10U;
    uint32_t sec = (ms / 1000U) % 60U;
    uint32_t min = (ms / 60000U) % 100U;
    size_t pos = 0U;
    ui_fmt_2d(buf, cap, &pos, min);
    ui_fmt_ch(buf, cap, &pos, ':');
    ui_fmt_2d(buf, cap, &pos, sec);
    ui_fmt_ch(buf, cap, &pos, '.');
    ui_fmt_u32(buf, cap, &pos, tenths);
}

static void clock_sync_notif(void) {
    if (!s_sw_running) {
        ui_srv_notify_clear("clk.sw");
        return;
    }
    struct ui_notification n = {0};
    size_t pos = 0U;
    ui_fmt_str(n.id, sizeof(n.id), &pos, "clk.sw");
    pos = 0U;
    ui_fmt_str(n.app_id, sizeof(n.app_id), &pos, "org.catfishos.clock");
    n.app_cmd = UI_CMD_CLOCK_OPEN_SW;
    n.icon = &g_ic_set_time;
    n.accent = ui_theme_cur()->accent;
    pos = 0U;
    ui_fmt_str(n.title, sizeof(n.title), &pos, "Stopwatch running");
    format_sw_ms(n.sub, sizeof(n.sub), sw_elapsed_ms());
    pos = 0U;
    while (n.sub[pos] != '\0') {
        pos++;
    }
    ui_fmt_str(n.sub, sizeof(n.sub), &pos, " | Tap to open");
    n.flags = 0U;
    ui_srv_notify_post(&n);
}

static void clock_on_reset(void) {
    s_clk_tab = 0U;
    s_clk_tab_ind_x = 0;
    s_clk_hot_tab = -1;
    s_clk_act_hot = UI_ACT_HIT_NONE;
    s_clk_hot_btn = -1;
    s_sw_running = 0U;
    s_sw_start_ms = 0U;
    s_sw_accum_ms = 0U;
    s_sw_lap_cnt = 0U;
    s_sw_last_tenth = 0xFFFFFFFFU;
    ui_srv_notify_clear("clk.sw");
}

static void clock_on_enter(void) {
    s_clk_hot_tab = -1;
    s_clk_act_hot = UI_ACT_HIT_NONE;
    s_clk_hot_btn = -1;
    s_clk_tab_ind_x = (int16_t)(s_clk_tab * 120U);
}

static void clock_on_render(struct gfx_ctx *ctx, int16_t ox, int16_t oy) {
    (void)oy;
    const struct ui_theme *t = ui_theme_cur();
    gfx_set_clip(ctx, ox, UI_STATUSBAR_H, UI_W, UI_H);
    ui_draw_actionbar(ctx, ox, 0, "Clock", &g_ic_app_clock, 1, NULL, NULL, s_clk_act_hot);

    static const char *const tab_names[2] = { "CLOCK", "STOPWATCH" };
    ui_draw_tabbar(ctx, ox, 0, 2U, tab_names, s_clk_tab, s_clk_tab_ind_x, s_clk_hot_tab);

    gfx_fill_rect(ctx, ox, UI_ROWS_Y0, UI_W, (int16_t)(UI_H - UI_ROWS_Y0), t->bg);

    if (s_clk_tab == 0U) {
        ui_draw_analog_dial(ctx, (int16_t)(ox + UI_W / 2), 160, 56);
        uint32_t hh = 0U, mm = 0U, ss = 0U;
        ui_srv_get_hms(&hh, &mm, &ss, NULL);
        char buf[16];
        size_t pos = 0U;
        ui_fmt_2d(buf, sizeof(buf), &pos, hh);
        ui_fmt_ch(buf, sizeof(buf), &pos, ':');
        ui_fmt_2d(buf, sizeof(buf), &pos, mm);
        ui_fmt_ch(buf, sizeof(buf), &pos, ':');
        ui_fmt_2d(buf, sizeof(buf), &pos, ss);
        ui_draw_centered_text(ctx, (int16_t)(ox + 120), 254, &g_font_ui_xl, buf,
                              t->text_pri, t->text_pri);
    } else {
        uint32_t el = sw_elapsed_ms();
        char tbuf[16];
        format_sw_ms(tbuf, sizeof(tbuf), el);

        gfx_fill_rect(ctx, ox, 94, UI_W, 60, GFX_RGB(0x06, 0x06, 0x06));
        gfx_fill_rect(ctx, ox, 153, UI_W, 1,
                      s_sw_running ? t->accent : t->divider);
        ui_draw_centered_text(ctx, (int16_t)(ox + 120), 112, &g_font_ui_xl, tbuf,
                              s_sw_running ? t->accent : GFX_RGB(0xFF, 0xFF, 0xFF),
                              s_sw_running ? t->accent : GFX_RGB(0xFF, 0xFF, 0xFF));

        /* Flush AOSP Holo Start/Stop & Lap/Reset buttons */
        ui_kit_draw_key(ctx, (int16_t)(ox + 12), 166, 106, 42,
                        s_sw_running ? "STOP" : "START",
                        s_sw_running ? t->accent_dark : GFX_RGB(0x18, 0x18, 0x18),
                        GFX_RGB(0xF0, 0xF0, 0xF0), s_clk_hot_btn == 0);
        ui_kit_draw_key(ctx, (int16_t)(ox + 122), 166, 106, 42,
                        s_sw_running ? "LAP" : "RESET",
                        GFX_RGB(0x18, 0x18, 0x18),
                        GFX_RGB(0xC8, 0xC8, 0xC8), s_clk_hot_btn == 1);

        for (uint8_t i = 0U; i < s_sw_lap_cnt && i < 3U; i++) {
            int16_t ly = (int16_t)(224 + (int16_t)i * 28);
            char lstr[24];
            size_t pos = 0U;
            ui_fmt_str(lstr, sizeof(lstr), &pos, "Lap ");
            ui_fmt_u32(lstr, sizeof(lstr), &pos, (uint32_t)(i + 1U));
            gfx_draw_text(ctx, (int16_t)(ox + 16), ly, &g_font_ui_sm, lstr, t->text_sec);
            format_sw_ms(tbuf, sizeof(tbuf), s_sw_laps[i]);
            int16_t tw = gfx_measure_text(&g_font_ui_sm, tbuf);
            gfx_draw_text(ctx, (int16_t)(ox + UI_W - 16 - tw), ly, &g_font_ui_sm, tbuf, t->text_pri);
            gfx_fill_rect(ctx, (int16_t)(ox + 12), (int16_t)(ly + 20), UI_W - 24, 1, t->divider);
        }
    }
    gfx_reset_clip(ctx);
}

static int clock_on_input(const struct ipc_msg *msg) {
    if (msg->type == IPC_MSG_TOUCHKEY_DOWN && msg->arg[0] == UI_BEZEL_MENU) {
        s_clk_tab = (uint8_t)((s_clk_tab + 1U) & 1U);
        ui_request_anim();
        ui_request_render();
        return 1;
    }
    if (msg->type == IPC_MSG_TOUCH_DOWN) {
        int16_t x = (int16_t)msg->arg[0];
        int16_t y = (int16_t)msg->arg[1];
        s_clk_act_hot = ui_actionbar_hit(x, y, 1, 0, 0);
        s_clk_hot_tab = -1;
        s_clk_hot_btn = -1;
        if (s_clk_act_hot == UI_ACT_HIT_NONE) {
            if (y >= UI_CONTENT_Y0 && y < UI_ROWS_Y0) {
                s_clk_hot_tab = (x < 120) ? 0 : 1;
            } else if (s_clk_tab == 1U && y >= 166 && y < 208) {
                if (x >= 12 && x < 118) {
                    s_clk_hot_btn = 0;
                } else if (x >= 122 && x < 228) {
                    s_clk_hot_btn = 1;
                }
            }
        }
        if (s_clk_act_hot != UI_ACT_HIT_NONE || s_clk_hot_tab >= 0 || s_clk_hot_btn >= 0) {
            ui_request_render();
        }
        return 1;
    }
    if (msg->type == IPC_MSG_TOUCH_MOVE) {
        int16_t x = (int16_t)msg->arg[0];
        int16_t y = (int16_t)msg->arg[1];
        if (s_clk_act_hot == UI_ACT_HIT_BACK &&
            ui_actionbar_hit(x, y, 1, 0, 0) != UI_ACT_HIT_BACK) {
            s_clk_act_hot = UI_ACT_HIT_NONE;
            ui_request_render();
        } else if (s_clk_hot_tab >= 0 &&
                   (y < UI_CONTENT_Y0 || y >= UI_ROWS_Y0 || ((x < 120) ? 0 : 1) != s_clk_hot_tab)) {
            s_clk_hot_tab = -1;
            ui_request_render();
        } else if (s_clk_hot_btn == 0 && (y < 166 || y >= 208 || x < 12 || x >= 118)) {
            s_clk_hot_btn = -1;
            ui_request_render();
        } else if (s_clk_hot_btn == 1 && (y < 166 || y >= 208 || x < 122 || x >= 228)) {
            s_clk_hot_btn = -1;
            ui_request_render();
        }
        return 1;
    }
    if (msg->type == IPC_MSG_TOUCH_UP) {
        int16_t x = (int16_t)msg->arg[0];
        int16_t y = (int16_t)msg->arg[1];
        int ah = s_clk_act_hot;
        int8_t htab = s_clk_hot_tab;
        int8_t hbtn = s_clk_hot_btn;
        s_clk_act_hot = UI_ACT_HIT_NONE;
        s_clk_hot_tab = -1;
        s_clk_hot_btn = -1;
        if (ah == UI_ACT_HIT_BACK && ui_actionbar_hit(x, y, 1, 0, 0) == UI_ACT_HIT_BACK) {
            ui_go_back();
        } else if (htab >= 0 && y >= UI_CONTENT_Y0 && y < UI_ROWS_Y0 && ((x < 120) ? 0 : 1) == htab) {
            s_clk_tab = (uint8_t)htab;
            ui_request_anim();
            ui_request_render();
        } else if (hbtn == 0 && y >= 166 && y < 208 && x >= 12 && x < 118) {
            uint32_t now = ui_srv_uptime_ms();
            if (s_sw_running) {
                s_sw_accum_ms += now - s_sw_start_ms;
                s_sw_running = 0U;
            } else {
                s_sw_start_ms = now;
                s_sw_running = 1U;
                ui_request_anim();
            }
            clock_sync_notif();
            ui_request_render();
        } else if (hbtn == 1 && y >= 166 && y < 208 && x >= 122 && x < 228) {
            if (s_sw_running) {
                if (s_sw_lap_cnt < 3U) {
                    s_sw_laps[s_sw_lap_cnt++] = sw_elapsed_ms();
                }
            } else {
                s_sw_accum_ms = 0U;
                s_sw_lap_cnt = 0U;
                clock_sync_notif();
            }
            ui_request_render();
        } else if (ah != UI_ACT_HIT_NONE || htab >= 0 || hbtn >= 0) {
            ui_request_render();
        }
        return 1;
    }
    return 0;
}

static int clock_on_anim(uint32_t now_ms) {
    (void)now_ms;
    int more = 0;
    int16_t tgt = (int16_t)(s_clk_tab * 120U);
    if (s_clk_tab_ind_x != tgt) {
        s_clk_tab_ind_x = ui_spring_step(s_clk_tab_ind_x, tgt, 4);
        ui_request_render();
        if (s_clk_tab_ind_x != tgt) {
            more = 1;
        }
    }
    if (s_clk_tab == 1U && s_sw_running) {
        uint32_t cur_tenth = sw_elapsed_ms() / 100U;
        if (cur_tenth != s_sw_last_tenth) {
            s_sw_last_tenth = cur_tenth;
            ui_request_render();
        }
        more = 1;
    }
    return more;
}

static void clock_on_tick_1s(void) {
    if (s_clk_tab == 0U) {
        ui_request_render();
    }
}

static void clock_on_command(int cmd, int arg) {
    (void)arg;
    if (cmd == UI_CMD_CLOCK_OPEN_SW) {
        s_clk_tab = 1U;
        s_clk_tab_ind_x = 120;
    }
}

static void clock_w_analog_render(struct gfx_ctx *ctx, const struct ui_rect *r,
                                  uint8_t cols, uint8_t rows, int pressed) {
    const struct ui_theme *t = ui_theme_cur();
    if (pressed) {
        gfx_fill_round_rect(ctx, r->x, r->y, r->w, r->h, 6, t->accent, 4U);
    }
    int16_t min_dim = (r->w < r->h) ? r->w : r->h;
    int16_t rad = (int16_t)((min_dim / 2) - 6);
    if (rad < 20) {
        rad = 20;
    }
    if (rad > 54) {
        rad = 54;
    }
    if (cols >= 3U) {
        int16_t cx = (int16_t)(r->x + (r->w / 4) + 6);
        int16_t cy = (int16_t)(r->y + (r->h / 2));
        if (cx - rad < r->x + 2) {
            cx = (int16_t)(r->x + rad + 2);
        }
        ui_draw_analog_dial(ctx, cx, cy, rad);

        uint16_t yr = 2026U;
        uint8_t mo = 12U, dy = 16U, wd = 3U, bh = 0U, bm = 0U, bs = 0U;
        ui_srv_get_datetime(&yr, &mo, &dy, &wd, &bh, &bm, &bs);
        uint32_t hh = bh, mm = bm, ss = bs;
        char hm[10];
        size_t pos = 0U;
        ui_fmt_2d(hm, sizeof(hm), &pos, hh);
        ui_fmt_ch(hm, sizeof(hm), &pos, ':');
        ui_fmt_2d(hm, sizeof(hm), &pos, mm);
        int16_t tx = (int16_t)(cx + rad + 10);
        int16_t pw = (int16_t)(r->x + r->w - tx - 4);
        if (pw > 20) {
            gfx_fill_round_rect(ctx, (int16_t)(tx - 6), (int16_t)(cy - 23),
                                (int16_t)(pw + 6), 47, 6,
                                GFX_RGB(0x0A, 0x0C, 0x10), 9U);
        }
        gfx_draw_text_shadow(ctx, tx, (int16_t)(cy - 17), &g_font_ui_xl, hm,
                             GFX_RGB(0xFF, 0xFF, 0xFF), GFX_RGB(0, 0, 0));
        if (rows >= 2U) {
            char sub[24];
            pos = 0U;
            if (s_sw_running || s_sw_accum_ms > 0U) {
                ui_fmt_str(sub, sizeof(sub), &pos, "SW ");
                format_sw_ms(&sub[pos], sizeof(sub) - pos, sw_elapsed_ms());
            } else {
                static const char *const k_wd[7] = { "SUN", "MON", "TUE", "WED", "THU", "FRI", "SAT" };
                static const char *const k_mn[12] = {
                    "JAN", "FEB", "MAR", "APR", "MAY", "JUN",
                    "JUL", "AUG", "SEP", "OCT", "NOV", "DEC"
                };
                ui_fmt_str(sub, sizeof(sub), &pos, k_wd[(wd < 7U) ? wd : 0U]);
                ui_fmt_ch(sub, sizeof(sub), &pos, ' ');
                ui_fmt_str(sub, sizeof(sub), &pos, k_mn[(mo >= 1U && mo <= 12U) ? (mo - 1U) : 0U]);
                ui_fmt_ch(sub, sizeof(sub), &pos, ' ');
                ui_fmt_u32(sub, sizeof(sub), &pos, dy);
                ui_fmt_str(sub, sizeof(sub), &pos, "  :");
                ui_fmt_2d(sub, sizeof(sub), &pos, ss);
            }
            gfx_draw_text_shadow(ctx, tx, (int16_t)(cy + 8),
                                 &g_font_ui_sm, sub,
                                 s_sw_running ? t->accent : GFX_RGB(0xD8, 0xE0, 0xE8),
                                 GFX_RGB(0, 0, 0));
        }
    } else {
        int16_t cr = (int16_t)((min_dim - 22) / 2);
        if (cr < 18) {
            cr = 18;
        }
        ui_draw_analog_clock(ctx, (int16_t)(r->x + r->w / 2),
                             (int16_t)(r->y + cr + 4), cr);
    }
}

static void clock_w_digital_render(struct gfx_ctx *ctx, const struct ui_rect *r,
                                   uint8_t cols, uint8_t rows, int pressed) {
    (void)rows;
    const struct ui_theme *t = ui_theme_cur();
    gfx_fill_round_rect(ctx, (int16_t)(r->x + 2), (int16_t)(r->y + 2),
                        (int16_t)(r->w - 4), (int16_t)(r->h - 4), 4,
                        pressed ? t->accent_dark : GFX_RGB(0x00, 0x00, 0x00),
                        pressed ? 13U : 11U);
    gfx_fill_rect(ctx, (int16_t)(r->x + 2), (int16_t)(r->y + 2),
                  (int16_t)(r->w - 4), 1, t->accent);

    uint32_t hh = 0U, mm = 0U, ss = 0U;
    ui_srv_get_hms(&hh, &mm, &ss, NULL);
    char buf[12];
    size_t pos = 0U;
    ui_fmt_2d(buf, sizeof(buf), &pos, hh);
    ui_fmt_ch(buf, sizeof(buf), &pos, ':');
    ui_fmt_2d(buf, sizeof(buf), &pos, mm);
    if (cols >= 3U) {
        ui_fmt_ch(buf, sizeof(buf), &pos, ':');
        ui_fmt_2d(buf, sizeof(buf), &pos, ss);
    }
    int16_t clk_cx = (cols == 3U && s_sw_running)
                   ? (int16_t)(r->x + 56) : (int16_t)(r->x + r->w / 2);
    ui_draw_centered_text(ctx, clk_cx, (int16_t)(r->y + 12),
                          &g_font_ui_xl, buf, t->text_pri, GFX_RGB(0, 0, 0));
    if (cols >= 3U && s_sw_running) {
        char sw[12];
        format_sw_ms(sw, sizeof(sw), sw_elapsed_ms());
        gfx_draw_text(ctx, (int16_t)(r->x + r->w - 48), (int16_t)(r->y + 20),
                      &g_font_ui_sm, sw, t->accent);
    }
}

static const struct ui_widget_desc s_clock_widgets[2] = {
    {
        "org.catfishos.clock.analog", "Analog Clock",
        4U, 2U, 2U, 2U, 4U, 3U,
        clock_w_analog_render, NULL
    },
    {
        "org.catfishos.clock.digital", "Digital Clock",
        2U, 1U, 2U, 1U, 4U, 1U,
        clock_w_digital_render, NULL
    }
};

static const struct ui_screen_ops s_clock_ops = {
    "Clock", clock_on_enter, clock_on_reset, clock_on_render,
    clock_on_input, NULL, clock_on_anim, clock_on_tick_1s, clock_on_command
};

const struct ui_app_manifest g_app_clock = {
    "org.catfishos.clock", "Clock", UI_APP_CAT_UTILITY, &g_ic_app_clock, &s_clock_ops,
    s_clock_widgets, 2U
};
