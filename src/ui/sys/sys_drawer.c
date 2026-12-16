/*
 * sys_drawer.c - CatFishOS SystemUI App Drawer with Search filter & Add-to-Home.
 */

#include "ui_priv.h"
#include "ui_kit.h"

#include <stddef.h>

#define DRAWER_HOLD_MS  420U
#define SEARCH_KBD_Y0   218

static int8_t   s_drawer_hot = -1;
static int      s_drawer_act_hot = UI_ACT_HIT_NONE;
static uint8_t  s_drawer_search;
static char     s_query[16];
static uint8_t  s_query_len;
static int8_t   s_kbd_hot = -1;
static uint8_t  s_drawer_down;
static uint8_t  s_drawer_hold_armed;
static uint32_t s_drawer_hold_ms;
static int16_t  s_drawer_down_x;
static int16_t  s_drawer_down_y;

static char lower_ch(char c) {
    return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c;
}

static int str_contains_ci(const char *hay, const char *needle) {
    if (needle == NULL || needle[0] == '\0') {
        return 1;
    }
    if (hay == NULL) {
        return 0;
    }
    for (size_t i = 0U; hay[i] != '\0'; i++) {
        size_t j = 0U;
        while (needle[j] != '\0' && hay[i + j] != '\0' &&
               lower_ch(hay[i + j]) == lower_ch(needle[j])) {
            j++;
        }
        if (needle[j] == '\0') {
            return 1;
        }
    }
    return 0;
}

static uint32_t collect_filtered(uint32_t *out_idx, uint32_t max) {
    uint32_t n = ui_app_count();
    uint32_t cnt = 0U;
    for (uint32_t i = 0U; i < n && cnt < max; i++) {
        const struct ui_app_manifest *m = ui_app_manifest_at(i);
        if (!s_drawer_search || s_query_len == 0U || str_contains_ci(m->label, s_query)) {
            out_idx[cnt++] = i;
        }
    }
    return cnt;
}

void ui_drawer_open_search(void) {
    s_drawer_search = 1U;
    s_query_len = 0U;
    s_query[0] = '\0';
    ui_push_screen(UI_SCR_DRAWER);
}

static int drawer_hit_header(int16_t x, int16_t y) {
    if (y < UI_STATUSBAR_H || y >= UI_CONTENT_Y0) {
        return UI_ACT_HIT_NONE;
    }
    if (x < 78) {
        return UI_ACT_HIT_BACK;
    }
    if (x >= 198) {
        return UI_ACT_HIT_1;
    }
    return UI_ACT_HIT_NONE;
}

static struct ui_rect drawer_slot_rect(uint32_t slot) {
    uint32_t col = slot % 3U;
    uint32_t row = slot / 3U;
    int16_t y0 = s_drawer_search ? (int16_t)(UI_CONTENT_Y0 + 34) : (int16_t)(UI_CONTENT_Y0 + 18);
    int16_t rh = s_drawer_search ? 62 : 84;
    struct ui_rect r;
    r.x = (int16_t)(6 + (int16_t)(col * 76U));
    r.y = (int16_t)(y0 + (int16_t)(row * (uint32_t)rh));
    r.w = 76;
    r.h = rh;
    return r;
}

static uint32_t drawer_visible_count(uint32_t total) {
    return (s_drawer_search && total > 6U) ? 6U : total;
}

static void drawer_clear_search(void) {
    s_drawer_search = 0U;
    s_query_len = 0U;
    s_query[0] = '\0';
}

static int drawer_hit_app(int16_t x, int16_t y) {
    int16_t y0 = s_drawer_search ? (int16_t)(UI_CONTENT_Y0 + 34) : (int16_t)(UI_CONTENT_Y0 + 18);
    int16_t ymax = s_drawer_search ? SEARCH_KBD_Y0 : UI_H;
    int16_t rh = s_drawer_search ? 62 : 84;
    if (x < 6 || y < y0 || y >= ymax) {
        return -1;
    }
    uint32_t col = (uint32_t)(x - 6) / 76U;
    uint32_t row = (uint32_t)(y - y0) / (uint32_t)rh;
    uint32_t slot = row * 3U + col;
    uint32_t vis[16];
    uint32_t cnt = drawer_visible_count(collect_filtered(vis, 16U));
    if (col < 3U && slot < cnt) {
        return (int)vis[slot];
    }
    return -1;
}

static const char *const s_kbd_rows[3] = {
    "QWERTYUIOP",
    "ASDFGHJKL",
    "ZXCVBNM<"
};

static int kbd_hit(int16_t x, int16_t y, char *out_ch) {
    if (!s_drawer_search || y < SEARCH_KBD_Y0 || y >= UI_H) {
        return -1;
    }
    int r = (y - SEARCH_KBD_Y0) / 33;
    if (r < 0 || r > 2) {
        return -1;
    }
    const char *row = s_kbd_rows[r];
    int len = 0;
    while (row[len] != '\0') {
        len++;
    }
    int16_t kw = 23;
    int16_t sx = (int16_t)((UI_W - len * kw) / 2);
    int c = (x - sx) / kw;
    if (x < sx || c < 0 || c >= len) {
        return -1;
    }
    if (out_ch != NULL) {
        *out_ch = row[c];
    }
    return r * 16 + c;
}

static void drawer_on_enter(void) {
    s_drawer_hot = -1;
    s_drawer_act_hot = UI_ACT_HIT_NONE;
    s_kbd_hot = -1;
    s_drawer_down = 0U;
    s_drawer_hold_armed = 0U;
}

static void drawer_on_render(struct gfx_ctx *ctx, int16_t ox, int16_t oy) {
    const struct ui_theme *t = ui_theme_cur();
    gfx_set_clip(ctx, ox, (int16_t)(UI_STATUSBAR_H + oy), UI_W, UI_H);
    gfx_fill_rect_a4(ctx, ox, (int16_t)(UI_STATUSBAR_H + oy), UI_W,
                     (int16_t)(UI_H - UI_STATUSBAR_H), GFX_RGB(0x00, 0x00, 0x00), 14);

    int16_t hy = (int16_t)(UI_STATUSBAR_H + oy);
    gfx_fill_rect(ctx, ox, hy, UI_W, UI_ACTIONBAR_H, GFX_RGB(0x08, 0x08, 0x08));
    if (s_drawer_act_hot == UI_ACT_HIT_BACK) {
        gfx_fill_rect_a4(ctx, ox, hy, 78, UI_ACTIONBAR_H, t->accent, 4);
    }
    ui_draw_centered_text(ctx, (int16_t)(ox + 38), (int16_t)(hy + 12),
                          &g_font_ui_sm, "APPS", t->text_pri, t->text_pri);
    gfx_fill_rect(ctx, ox, (int16_t)(hy + UI_ACTIONBAR_H - 1), 76, 2, t->accent);
    gfx_fill_rect(ctx, (int16_t)(ox + 76), (int16_t)(hy + UI_ACTIONBAR_H),
                  UI_W - 76, 1, t->divider);

    if (s_drawer_act_hot == UI_ACT_HIT_1) {
        gfx_fill_rect_a4(ctx, (int16_t)(ox + 200), hy, 36, UI_ACTIONBAR_H, t->accent, 4);
    }
    gfx_blit_a4(ctx, (int16_t)(ox + 208), (int16_t)(hy + 8), &g_ic_menu_search,
                s_drawer_search ? t->accent : t->text_pri);

    if (s_drawer_search) {
        int16_t sy = (int16_t)(UI_CONTENT_Y0 + oy + 4);
        gfx_fill_rect(ctx, (int16_t)(ox + 10), sy, UI_W - 20, 24, GFX_RGB(0x14, 0x14, 0x16));
        gfx_fill_rect(ctx, (int16_t)(ox + 10), (int16_t)(sy + 23), UI_W - 20, 1, t->accent);
        if (s_query_len == 0U) {
            gfx_draw_text(ctx, (int16_t)(ox + 16), (int16_t)(sy + 5), &g_font_ui_sm,
                          "Type to filter apps...", t->text_sec);
        } else {
            char qbuf[20];
            size_t pos = 0U;
            ui_fmt_str(qbuf, sizeof(qbuf), &pos, s_query);
            ui_fmt_ch(qbuf, sizeof(qbuf), &pos, '_');
            gfx_draw_text(ctx, (int16_t)(ox + 16), (int16_t)(sy + 5), &g_font_ui_md,
                          qbuf, t->text_pri);
        }
    }

    uint32_t vis[16];
    uint32_t count = collect_filtered(vis, 16U);
    if (count == 0U) {
        ui_draw_centered_text(ctx, (int16_t)(ox + 120), (int16_t)(oy + 140),
                              &g_font_ui_sm, "No matching apps", t->text_sec, GFX_RGB(0, 0, 0));
    } else {
        uint32_t limit = drawer_visible_count(count);
        for (uint32_t s = 0U; s < limit; s++) {
            uint32_t app_idx = vis[s];
            struct ui_rect sr = drawer_slot_rect(s);
            ui_draw_app_shortcut(ctx, (int16_t)(ox + sr.x), (int16_t)(oy + sr.y), sr.w,
                                 ui_app_manifest_at(app_idx), s_drawer_hot == (int8_t)app_idx);
        }
    }

    if (s_drawer_search) {
        int16_t ky0 = (int16_t)(SEARCH_KBD_Y0 + oy);
        gfx_fill_rect(ctx, ox, ky0, UI_W, (int16_t)(UI_H - SEARCH_KBD_Y0), GFX_RGB(0x0B, 0x0B, 0x0E));
        gfx_fill_rect(ctx, ox, ky0, UI_W, 1, t->divider);
        for (int r = 0; r < 3; r++) {
            const char *row = s_kbd_rows[r];
            int len = 0;
            while (row[len] != '\0') {
                len++;
            }
            int16_t kw = 23;
            int16_t sx = (int16_t)(ox + (UI_W - len * kw) / 2);
            int16_t ry = (int16_t)(ky0 + 3 + r * 33);
            for (int c = 0; c < len; c++) {
                char kl[2] = { row[c], '\0' };
                int kid = r * 16 + c;
                ui_kit_draw_key(ctx, (int16_t)(sx + c * kw + 1), ry, (int16_t)(kw - 2), 29,
                                kl, (row[c] == '<') ? t->accent_dark : GFX_RGB(0x1B, 0x1B, 0x1F),
                                t->text_pri, s_kbd_hot == (int8_t)kid);
            }
        }
    }
    gfx_reset_clip(ctx);
}

static int drawer_on_input(const struct ipc_msg *msg) {
    if (msg->type == IPC_MSG_TOUCH_DOWN) {
        int16_t x = (int16_t)msg->arg[0];
        int16_t y = (int16_t)msg->arg[1];
        s_drawer_down = 1U;
        s_drawer_down_x = x;
        s_drawer_down_y = y;
        s_drawer_act_hot = drawer_hit_header(x, y);
        s_kbd_hot = (int8_t)kbd_hit(x, y, NULL);
        s_drawer_hot = (s_drawer_act_hot == UI_ACT_HIT_NONE && s_kbd_hot < 0)
                     ? (int8_t)drawer_hit_app(x, y) : -1;
        if (s_drawer_hot >= 0) {
            s_drawer_hold_armed = 1U;
            s_drawer_hold_ms = ui_srv_uptime_ms();
            ui_request_anim();
        }
        if (s_drawer_act_hot != UI_ACT_HIT_NONE || s_drawer_hot >= 0 || s_kbd_hot >= 0) {
            ui_request_render();
        }
        return 1;
    }
    if (msg->type == IPC_MSG_TOUCH_MOVE && s_drawer_down) {
        int16_t x = (int16_t)msg->arg[0];
        int16_t y = (int16_t)msg->arg[1];
        if (s_drawer_hold_armed &&
            (ui_abs16((int16_t)(x - s_drawer_down_x)) > UI_DRAG_SLOP ||
             ui_abs16((int16_t)(y - s_drawer_down_y)) > UI_DRAG_SLOP)) {
            s_drawer_hold_armed = 0U;
        }
        if (s_drawer_act_hot != UI_ACT_HIT_NONE && drawer_hit_header(x, y) != s_drawer_act_hot) {
            s_drawer_act_hot = UI_ACT_HIT_NONE;
            ui_request_render();
        } else if (s_kbd_hot >= 0 && kbd_hit(x, y, NULL) != (int)s_kbd_hot) {
            s_kbd_hot = -1;
            ui_request_render();
        } else if (s_drawer_hot >= 0 && drawer_hit_app(x, y) != (int)s_drawer_hot) {
            s_drawer_hot = -1;
            ui_request_render();
        }
        return 1;
    }
    if (msg->type == IPC_MSG_TOUCH_UP && s_drawer_down) {
        int16_t x = (int16_t)msg->arg[0];
        int16_t y = (int16_t)msg->arg[1];
        int ah = s_drawer_act_hot;
        int8_t kh = s_kbd_hot;
        int8_t app = s_drawer_hot;
        s_drawer_down = 0U;
        s_drawer_hold_armed = 0U;
        s_drawer_act_hot = UI_ACT_HIT_NONE;
        s_kbd_hot = -1;
        s_drawer_hot = -1;

        if (ah == UI_ACT_HIT_BACK && drawer_hit_header(x, y) == UI_ACT_HIT_BACK) {
            s_drawer_search = 0U;
            s_query_len = 0U;
            s_query[0] = '\0';
            ui_go_back();
        } else if (ah == UI_ACT_HIT_1 && drawer_hit_header(x, y) == UI_ACT_HIT_1) {
            s_drawer_search ^= 1U;
            s_query_len = 0U;
            s_query[0] = '\0';
            ui_request_render();
        } else if (kh >= 0) {
            char kc = '\0';
            if (kbd_hit(x, y, &kc) == (int)kh) {
                if (kc == '<') {
                    if (s_query_len > 0U) {
                        s_query[--s_query_len] = '\0';
                    }
                } else if ((size_t)s_query_len + 1U < sizeof(s_query)) {
                    s_query[s_query_len++] = kc;
                    s_query[s_query_len] = '\0';
                }
            }
            ui_request_render();
        } else if (app >= 0 && drawer_hit_app(x, y) == (int)app) {
            const struct ui_app_manifest *m = ui_app_manifest_at((uint32_t)app);
            uint32_t vis[16];
            uint32_t cnt = collect_filtered(vis, 16U);
            struct ui_rect sr = { 96, 120, 48, 48 };
            for (uint32_t s = 0U; s < cnt; s++) {
                if (vis[s] == (uint32_t)app) {
                    sr = drawer_slot_rect(s);
                    break;
                }
            }
            drawer_clear_search();
            ui_launch_app_from_rect(m, &sr);
        } else {
            ui_request_render();
        }
        return 1;
    }
    return 0;
}

static int drawer_on_back(void) {
    if (s_drawer_search) {
        drawer_clear_search();
        ui_request_render();
        return 1;
    }
    return 0;
}

static int drawer_on_anim(uint32_t now_ms) {
    if (s_drawer_down && s_drawer_hold_armed && s_drawer_hot >= 0) {
        if ((now_ms - s_drawer_hold_ms) >= DRAWER_HOLD_MS) {
            const struct ui_app_manifest *m = ui_app_manifest_at((uint32_t)s_drawer_hot);
            s_drawer_down = 0U;
            s_drawer_hold_armed = 0U;
            s_drawer_hot = -1;
            if (ui_home_add_app_shortcut(m) == 0) {
                drawer_clear_search();
                ui_show_toast("Added to Home");
                ui_go_home();
            } else {
                ui_show_toast("No space on Home");
                ui_request_render();
            }
            return 0;
        }
        return 1;
    }
    return 0;
}

const struct ui_screen_ops g_ui_scr_drawer = {
    "Apps", drawer_on_enter, NULL, drawer_on_render, drawer_on_input,
    drawer_on_back, drawer_on_anim, NULL, NULL
};
