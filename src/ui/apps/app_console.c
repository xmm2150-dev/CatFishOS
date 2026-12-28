/*
 * app_console.c - Live Kernel Console log viewer built on ui_page.
 */

#include "ui_kit.h"

#include <stddef.h>

#define CONSOLE_BUF_BYTES 1536U
#define CONSOLE_MAX_LINES 96U
#define CONSOLE_ROW_H     16
#define CONSOLE_WRAP_COLS 38U

static struct ui_page s_con_pg;
static char           s_con_buf[CONSOLE_BUF_BYTES];
static uint16_t       s_con_off[CONSOLE_MAX_LINES];
static uint8_t        s_con_len[CONSOLE_MAX_LINES];
static uint16_t       s_con_lines;
static uint32_t       s_con_last_seq;
static uint8_t        s_con_init;

static char con_lower(char c) {
    return (c >= 'A' && c <= 'Z') ? (char)(c + ('a' - 'A')) : c;
}

static int con_match_ci(const char *s, size_t len, size_t pos, const char *kw) {
    size_t k = 0U;
    while (kw[k] != '\0') {
        if (pos + k >= len || con_lower(s[pos + k]) != kw[k]) {
            return 0;
        }
        k++;
    }
    return 1;
}

static int str_has_err(const char *s, size_t len) {
    for (size_t i = 0U; i + 2U < len; i++) {
        if (con_match_ci(s, len, i, "err") ||
            con_match_ci(s, len, i, "exc") ||
            con_match_ci(s, len, i, "fail") ||
            con_match_ci(s, len, i, "warn") ||
            con_match_ci(s, len, i, "panic")) {
            return 1;
        }
    }
    return 0;
}

static void console_reload(int force_bottom) {
    int at_bottom = force_bottom ||
                    (s_con_pg.list.max_scroll == 0) ||
                    (s_con_pg.list.scroll_y >= s_con_pg.list.max_scroll - 16);
    size_t n = ui_srv_log_tail(s_con_buf, sizeof(s_con_buf), &s_con_last_seq);
    s_con_lines = 0U;
    size_t start = 0U;
    if (n >= sizeof(s_con_buf) - 1U) {
        while (start < n && s_con_buf[start] != '\n') {
            start++;
        }
        if (start < n && s_con_buf[start] == '\n') {
            start++;
        }
    }
    size_t cur = start;
    while (cur < n && s_con_lines < CONSOLE_MAX_LINES) {
        size_t line_start = cur;
        while (cur < n && s_con_buf[cur] != '\n') {
            cur++;
        }
        size_t line_end = cur;
        if (cur < n && s_con_buf[cur] == '\n') {
            s_con_buf[cur++] = '\0';
        }
        size_t pos = line_start;
        if (pos == line_end) {
            continue;
        }
        while (pos < line_end && s_con_lines < CONSOLE_MAX_LINES) {
            size_t chunk = line_end - pos;
            if (chunk > CONSOLE_WRAP_COLS) {
                chunk = CONSOLE_WRAP_COLS;
            }
            s_con_off[s_con_lines] = (uint16_t)pos;
            s_con_len[s_con_lines] = (uint8_t)chunk;
            s_con_lines++;
            pos += chunk;
        }
    }
    ui_list_set_count(&s_con_pg.list, s_con_lines);
    if (at_bottom) {
        s_con_pg.list.scroll_y = s_con_pg.list.max_scroll;
    }
}

static void console_on_act(void *user, int hit_id) {
    (void)user;
    if (hit_id == UI_ACT_HIT_1) {
        console_reload(1);
        ui_request_render();
    }
}

static void console_on_reset(void) {
    s_con_init = 0U;
    s_con_lines = 0U;
    s_con_last_seq = 0U;
    ui_page_init(&s_con_pg, "Console", 1, NULL, &g_ic_menu_refresh);
    s_con_pg.icon = &g_ic_app_console;
    s_con_pg.on_act = console_on_act;
}

static void console_on_enter(void) {
    if (!s_con_init) {
        s_con_init = 1U;
        ui_page_set_list(&s_con_pg, UI_CONTENT_Y0 + 2,
                         UI_H - (UI_CONTENT_Y0 + 2), CONSOLE_ROW_H, 0U);
        ui_page_reset_hot(&s_con_pg);
        console_reload(1);
    } else {
        ui_page_reset_hot(&s_con_pg);
        console_reload(0);
    }
}

static void console_on_render(struct gfx_ctx *ctx, int16_t ox, int16_t oy) {
    (void)oy;
    const struct ui_theme *t = ui_theme_cur();
    ui_page_begin(&s_con_pg, ctx, ox, GFX_RGB(0x06, 0x07, 0x09));

    if (s_con_lines == 0U) {
        ui_draw_centered_text(ctx, (int16_t)(ox + 120), 170, &g_font_ui_sm,
                              "(log empty)", t->text_sec, t->text_sec);
    } else {
        for (uint16_t i = 0U; i < s_con_lines; i++) {
            int16_t y = (int16_t)(s_con_pg.list.y0 - s_con_pg.list.scroll_y + (int32_t)i * CONSOLE_ROW_H);
            if (y + CONSOLE_ROW_H <= s_con_pg.list.y0 || y >= UI_H) {
                continue;
            }
            const char *src = &s_con_buf[s_con_off[i]];
            uint8_t slen = s_con_len[i];
            char line[CONSOLE_WRAP_COLS + 1U];
            for (uint8_t k = 0U; k < slen; k++) {
                line[k] = src[k];
            }
            line[slen] = '\0';

            uint16_t col = t->text_pri;
            if (str_has_err(line, slen)) {
                col = GFX_RGB(0xEE, 0x55, 0x44);
            } else if (line[0] == '[' && (line[1] == 'B' || line[1] == 'U' ||
                                          line[1] == 'L' || line[1] == 'P')) {
                col = t->accent;
            }
            gfx_draw_text_clipped(ctx, (int16_t)(ox + 6), (int16_t)(y + 2), UI_W - 12,
                                  &g_font_ui_sm, line, col);
        }
    }
    ui_page_end(&s_con_pg, ctx, ox);
}

static int console_on_input(const struct ipc_msg *msg) {
    return ui_page_handle_input(&s_con_pg, msg);
}

static int console_on_anim(uint32_t now_ms) {
    (void)now_ms;
    return ui_page_anim(&s_con_pg);
}

static void console_on_tick_1s(void) {
    if (ui_srv_log_seq() != s_con_last_seq) {
        console_reload(0);
        ui_request_render();
    }
}

static void console_w_render(struct gfx_ctx *ctx, const struct ui_rect *r,
                             uint8_t cols, uint8_t rows, int pressed) {
    (void)cols;
    const struct ui_theme *t = ui_theme_cur();
    int16_t cx = (int16_t)(r->x + 2);
    int16_t cy = (int16_t)(r->y + 2);
    int16_t cw = (int16_t)(r->w - 4);
    int16_t ch = (int16_t)(r->h - 4);

    gfx_fill_round_rect(ctx, cx, cy, cw, ch, 4,
                        pressed ? t->accent_dark : GFX_RGB(0x06, 0x07, 0x09), 13U);
    gfx_fill_rect(ctx, cx, cy, cw, 1, t->accent);
    gfx_draw_text(ctx, (int16_t)(cx + 8), (int16_t)(cy + 6), &g_font_ui_sm, "KERNEL LOG", t->accent);

    char tail[256];
    size_t n = ui_srv_log_tail(tail, sizeof(tail), NULL);
    int want = (rows >= 2U) ? 3 : 1;
    int shown = 0;
    size_t end = n;
    while (end > 0U && tail[end - 1U] == '\n') {
        end--;
    }
    int16_t ly = (int16_t)(cy + ch - 18);
    while (end > 0U && shown < want && ly >= cy + 20) {
        size_t start = end;
        while (start > 0U && tail[start - 1U] != '\n') {
            start--;
        }
        tail[end] = '\0';
        gfx_draw_text_clipped(ctx, (int16_t)(cx + 8), ly, (int16_t)(cw - 16),
                              &g_font_ui_sm, &tail[start], t->text_pri);
        shown++;
        ly = (int16_t)(ly - 16);
        end = (start > 0U) ? (start - 1U) : 0U;
    }
}

static const struct ui_widget_desc s_console_widgets[1] = {
    {
        "org.catfishos.console.log", "Kernel Log",
        4U, 1U, 2U, 1U, 4U, 2U,
        console_w_render, NULL
    }
};

static const struct ui_screen_ops s_console_ops = {
    "Console", console_on_enter, console_on_reset, console_on_render,
    console_on_input, NULL, console_on_anim, console_on_tick_1s, NULL
};

const struct ui_app_manifest g_app_console = {
    "org.catfishos.console", "Console", UI_APP_CAT_DIAGNOSTIC, &g_ic_app_console, &s_console_ops,
    s_console_widgets, 1U
};
