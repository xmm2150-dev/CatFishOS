/*
 * ui_kit.c - Material 1 / CM 13.0 widget toolkit, safe string builder,
 * inertial scroll physics, declarative list engine, and cached wallpaper.
 */
#include "ui_priv.h"

static const char *const s_wdays[7] = {
    "SUN", "MON", "TUE", "WED", "THU", "FRI", "SAT"
};
static const char *const s_months[12] = {
    "JAN", "FEB", "MAR", "APR", "MAY", "JUN",
    "JUL", "AUG", "SEP", "OCT", "NOV", "DEC"
};

/* ---- String helpers & bounded builder ------------------------------------ */

void ui_strcpy(char *dst, const char *src, uint32_t cap) {
    uint32_t i = 0U;
    if (dst == NULL || cap == 0U) {
        return;
    }
    if (src != NULL) {
        while (i + 1U < cap && src[i] != '\0') {
            dst[i] = src[i];
            i++;
        }
    }
    dst[i] = '\0';
}

int ui_streq(const char *a, const char *b) {
    if (a == NULL || b == NULL) {
        return 0;
    }
    uint32_t i = 0U;
    while (a[i] != '\0' && b[i] != '\0') {
        if (a[i] != b[i]) {
            return 0;
        }
        i++;
    }
    return (a[i] == b[i]) ? 1 : 0;
}

void ui_sb_init(struct ui_strbuf *sb, char *buf, uint32_t cap) {
    if (sb == NULL) {
        return;
    }
    sb->buf = buf;
    sb->cap = cap;
    sb->len = 0U;
    if (buf != NULL && cap > 0U) {
        buf[0] = '\0';
    }
}

void ui_sb_putc(struct ui_strbuf *sb, char c) {
    if (sb == NULL || sb->buf == NULL || sb->len + 1U >= sb->cap) {
        return;
    }
    sb->buf[sb->len++] = c;
    sb->buf[sb->len] = '\0';
}

void ui_sb_puts(struct ui_strbuf *sb, const char *s) {
    if (sb == NULL || sb->buf == NULL || s == NULL) {
        return;
    }
    while (*s != '\0' && sb->len + 1U < sb->cap) {
        sb->buf[sb->len++] = *s++;
    }
    if (sb->cap > 0U) {
        sb->buf[sb->len] = '\0';
    }
}

void ui_sb_u32(struct ui_strbuf *sb, uint32_t v) {
    char tmp[12];
    uint32_t n = 0U;
    if (v == 0U) {
        tmp[n++] = '0';
    } else {
        while (v > 0U && n < 11U) {
            tmp[n++] = (char)('0' + (v % 10U));
            v /= 10U;
        }
    }
    while (n > 0U) {
        ui_sb_putc(sb, tmp[--n]);
    }
}

void ui_sb_i32(struct ui_strbuf *sb, int32_t v) {
    if (v < 0) {
        ui_sb_putc(sb, '-');
        uint32_t mag = (uint32_t)(-(v + 1)) + 1U;
        ui_sb_u32(sb, mag);
    } else {
        ui_sb_u32(sb, (uint32_t)v);
    }
}

void ui_sb_2d(struct ui_strbuf *sb, uint32_t v) {
    v %= 100U;
    ui_sb_putc(sb, (char)('0' + (v / 10U)));
    ui_sb_putc(sb, (char)('0' + (v % 10U)));
}

void ui_sb_hhmm(struct ui_strbuf *sb, uint8_t hh, uint8_t mm) {
    ui_sb_2d(sb, hh);
    ui_sb_putc(sb, ':');
    ui_sb_2d(sb, mm);
}

void ui_sb_hhmmss(struct ui_strbuf *sb, uint8_t hh, uint8_t mm, uint8_t ss) {
    ui_sb_hhmm(sb, hh, mm);
    ui_sb_putc(sb, ':');
    ui_sb_2d(sb, ss);
}

void ui_sb_date_short(struct ui_strbuf *sb, uint8_t wday, uint8_t month, uint8_t day) {
    const char *wd = s_wdays[wday % 7U];
    const char *mo = s_months[(month >= 1U && month <= 12U) ? (month - 1U) : 0U];
    ui_sb_puts(sb, wd);
    ui_sb_puts(sb, ", ");
    ui_sb_puts(sb, mo);
    ui_sb_putc(sb, ' ');
    ui_sb_u32(sb, day);
}

void ui_sb_ip4(struct ui_strbuf *sb, const uint8_t ip[4]) {
    if (ip == NULL) {
        return;
    }
    ui_sb_u32(sb, ip[0]);
    ui_sb_putc(sb, '.');
    ui_sb_u32(sb, ip[1]);
    ui_sb_putc(sb, '.');
    ui_sb_u32(sb, ip[2]);
    ui_sb_putc(sb, '.');
    ui_sb_u32(sb, ip[3]);
}

/* ---- Inertial scroll physics (integer Q4, 60 FPS) ------------------------ */

void ui_kit_scroll_init(struct ui_scroll *sc, int32_t max_px) {
    if (sc == NULL) {
        return;
    }
    sc->off_q4 = 0;
    sc->max_px = (max_px > 0) ? max_px : 0;
    sc->vel_q4 = 0;
    sc->last_ms = 0U;
    sc->dragging = 0U;
    sc->flinging = 0U;
    sc->show_bar = 0U;
    sc->over_top = 0U;
    sc->over_bot = 0U;
}

void ui_kit_scroll_set_max(struct ui_scroll *sc, int32_t max_px) {
    if (sc == NULL) {
        return;
    }
    sc->max_px = (max_px > 0) ? max_px : 0;
    int32_t max_q4 = sc->max_px << 4;
    if (sc->off_q4 > max_q4) {
        sc->off_q4 = max_q4;
    }
    if (sc->off_q4 < 0) {
        sc->off_q4 = 0;
    }
}

int16_t ui_kit_scroll_px(const struct ui_scroll *sc) {
    return (sc != NULL) ? (int16_t)(sc->off_q4 >> 4) : 0;
}

int ui_kit_scroll_touch(struct ui_scroll *sc, int ev, uint32_t now_ms) {
    if (sc == NULL || sc->max_px <= 0) {
        return 0;
    }
    if (ev == UI_EV_DOWN) {
        sc->vel_q4 = 0;
        sc->flinging = 0U;
        sc->dragging = 0U;
        sc->last_ms = now_ms;
        return 0;
    }
    if (ev == UI_EV_MOVE) {
        if (!ui_srv_gesture_is_drag()) {
            return 0;
        }
        int16_t step_dy = ui_srv_gesture_step_dy();
        if (step_dy != 0) {
            sc->dragging = 1U;
            sc->show_bar = 1U;
            int32_t delta_q4 = (int32_t)(-step_dy) << 4;
            sc->off_q4 += delta_q4;
            int32_t max_q4 = sc->max_px << 4;
            if (sc->off_q4 < 0) {
                sc->off_q4 = 0;
                sc->over_top = 10U;
            }
            if (sc->off_q4 > max_q4) {
                sc->off_q4 = max_q4;
                sc->over_bot = 10U;
            }
            sc->vel_q4 = (sc->vel_q4 + delta_q4) >> 1;
            if (sc->vel_q4 > 480) sc->vel_q4 = 480;
            if (sc->vel_q4 < -480) sc->vel_q4 = -480;
            sc->last_ms = now_ms;
            return 1;
        }
        return sc->dragging ? 1 : 0;
    }
    if (ev == UI_EV_UP && sc->dragging) {
        sc->dragging = 0U;
        if (sc->vel_q4 > 12 || sc->vel_q4 < -12) {
            sc->flinging = 1U;
            sc->last_ms = now_ms;
            ui_srv_request_frame(UI_FRAME_MS);
        } else if (sc->over_top != 0U || sc->over_bot != 0U) {
            sc->vel_q4 = 0;
            sc->last_ms = now_ms;
            ui_srv_request_frame(UI_FRAME_MS);
        } else {
            sc->vel_q4 = 0;
            sc->show_bar = 0U;
        }
        return 1;
    }
    return 0;
}

int ui_kit_scroll_tick(struct ui_scroll *sc, uint32_t now_ms) {
    if (sc == NULL) {
        return 0;
    }
    if (!sc->flinging && sc->over_top == 0U && sc->over_bot == 0U) {
        return 0;
    }
    uint32_t dt = now_ms - sc->last_ms;
    if (dt < UI_FRAME_MS) {
        ui_srv_request_frame(UI_FRAME_MS - dt);
        return 0;
    }
    sc->last_ms = now_ms;
    uint32_t steps = dt / UI_FRAME_MS;
    if (steps > 4U) {
        steps = 4U;
    }
    int32_t max_q4 = sc->max_px << 4;
    if (sc->flinging) {
        for (uint32_t i = 0U; i < steps; i++) {
            sc->off_q4 += sc->vel_q4;
            sc->vel_q4 = (sc->vel_q4 * 7) >> 3;
            if (sc->off_q4 <= 0) {
                sc->off_q4 = 0;
                sc->over_top = 11U;
                sc->vel_q4 = 0;
                break;
            }
            if (sc->off_q4 >= max_q4) {
                sc->off_q4 = max_q4;
                sc->over_bot = 11U;
                sc->vel_q4 = 0;
                break;
            }
        }
        if (sc->vel_q4 > -6 && sc->vel_q4 < 6) {
            sc->vel_q4 = 0;
            sc->flinging = 0U;
            sc->show_bar = 0U;
        }
    }
    if (sc->over_top > 0U) {
        sc->over_top = (sc->over_top > steps) ? (uint8_t)(sc->over_top - steps) : 0U;
    }
    if (sc->over_bot > 0U) {
        sc->over_bot = (sc->over_bot > steps) ? (uint8_t)(sc->over_bot - steps) : 0U;
    }
    if (sc->flinging || sc->over_top > 0U || sc->over_bot > 0U) {
        ui_srv_request_frame(UI_FRAME_MS);
    }
    return 1;
}

void ui_kit_scroll_draw_bar(const struct ui_scroll *sc, struct gfx_ctx *ctx,
                            int16_t y0, int16_t view_h, uint16_t col) {
    if (sc == NULL) {
        return;
    }
    if (sc->over_top > 0U) {
        gfx_fill_grad_v_a4(ctx, 0, y0, UI_W, 18, CM_TEAL_500, sc->over_top, 0U);
    }
    if (sc->over_bot > 0U) {
        gfx_fill_grad_v_a4(ctx, 0, (int16_t)(y0 + view_h - 18), UI_W, 18,
                           CM_TEAL_500, 0U, sc->over_bot);
    }
    if (sc->max_px <= 0 || view_h <= 16) {
        return;
    }
    int32_t total = view_h + sc->max_px;
    int16_t bh = (int16_t)((view_h * view_h) / total);
    if (bh < 20) bh = 20;
    if (bh >= view_h) return;
    int16_t by = (int16_t)(y0 + ((ui_kit_scroll_px(sc) * (view_h - bh)) / sc->max_px));
    gfx_fill_round_rect(ctx, UI_W - 4, by, 3, bh, 1, col, sc->show_bar ? 11U : 4U);
}

/* ---- Declarative scrollable list engine ---------------------------------- */

static int16_t list_item_h(enum ui_list_kind kind) {
    switch (kind) {
    case UI_ITEM_HEADER:  return 26;
    case UI_ITEM_NAV:     return 50;
    case UI_ITEM_KV:      return 48;
    case UI_ITEM_SWITCH:  return 50;
    case UI_ITEM_SEEKBAR: return 58;
    case UI_ITEM_BUTTON:  return 48;
    default:              return 48;
    }
}

int32_t ui_kit_list_content_h(const struct ui_list_item *items, uint32_t count) {
    int32_t h = 0;
    if (items == NULL) {
        return 0;
    }
    for (uint32_t i = 0U; i < count; i++) {
        h += list_item_h(items[i].kind);
    }
    return h + 10;
}

int32_t ui_kit_list_max_scroll(const struct ui_list_item *items, uint32_t count,
                               int16_t view_h) {
    int32_t total = ui_kit_list_content_h(items, count);
    return (total > view_h) ? (total - view_h) : 0;
}

void ui_kit_list_draw(struct gfx_ctx *ctx, int16_t y0, int16_t view_h,
                      const struct ui_scroll *sc,
                      const struct ui_list_item *items, uint32_t count,
                      int32_t hot_id) {
    if (ctx == NULL || items == NULL || view_h <= 0) {
        return;
    }
    const struct ui_theme *t = ui_srv_theme();
    uint16_t hdr_col = t->is_dark ? CM_TEAL_200 : CM_TEAL_700;
    int16_t view_end = (int16_t)(y0 + view_h);
    int16_t ry = (int16_t)(y0 - ui_kit_scroll_px(sc));

    struct gfx_clip saved;
    gfx_clip_push(ctx, 0, y0, UI_W, view_end, &saved);

    for (uint32_t i = 0U; i < count; i++) {
        const struct ui_list_item *it = &items[i];
        int16_t rh = list_item_h(it->kind);
        int16_t r_end = (int16_t)(ry + rh);

        if (r_end > y0 && ry < view_end) {
            int next_hdr = (i + 1U < count && items[i + 1U].kind == UI_ITEM_HEADER) ? 1 : 0;
            if (it->kind != UI_ITEM_HEADER && it->kind != UI_ITEM_BUTTON &&
                it->id >= 0 && it->id == hot_id) {
                gfx_fill_rect_a4(ctx, 0, ry, UI_W, rh, t->is_dark ? CM_WHITE : CM_BLACK, 2U);
            }

            switch (it->kind) {
            case UI_ITEM_HEADER:
                ui_kit_draw_section_hdr(ctx, 16, (int16_t)(ry + 9), it->title, hdr_col);
                break;

            case UI_ITEM_NAV: {
                int16_t tx = (it->icon != NULL) ? 48 : 16;
                if (it->icon != NULL) {
                    gfx_blit_a4(ctx, 16, (int16_t)(ry + (rh - it->icon->h) / 2),
                                it->icon, hdr_col);
                }
                if (it->sub != NULL && it->sub[0] != '\0') {
                    gfx_draw_text_clipped(ctx, tx, (int16_t)(ry + 9),
                                          (int16_t)(UI_W - tx - 28), &g_font_md,
                                          it->title, t->text);
                    gfx_draw_text_clipped(ctx, tx, (int16_t)(ry + 27),
                                          (int16_t)(UI_W - tx - 28), &g_font_sm,
                                          it->sub, t->muted);
                } else {
                    gfx_draw_text_clipped(ctx, tx,
                                          (int16_t)(ry + (rh - g_font_md.line_h) / 2),
                                          (int16_t)(UI_W - tx - 28), &g_font_md,
                                          it->title, t->text);
                }
                gfx_blit_a4(ctx, UI_W - 22, (int16_t)(ry + (rh - g_ic_chevron.h) / 2),
                            &g_ic_chevron, t->muted);
                ui_kit_draw_divider(ctx, next_hdr ? 0 : tx, (int16_t)(r_end - 1),
                                    next_hdr ? UI_W : (int16_t)(UI_W - tx), t->divider);
                break;
            }

            case UI_ITEM_KV:
                gfx_draw_text_clipped(ctx, 16, (int16_t)(ry + 8), UI_W - 32,
                                      &g_font_md, it->title, t->text);
                if (it->sub != NULL && it->sub[0] != '\0') {
                    gfx_draw_text_clipped(ctx, 16, (int16_t)(ry + 26), UI_W - 32,
                                          &g_font_sm, it->sub, t->muted);
                }
                ui_kit_draw_divider(ctx, next_hdr ? 0 : 16, (int16_t)(r_end - 1),
                                    next_hdr ? UI_W : (UI_W - 32), t->divider);
                break;

            case UI_ITEM_SWITCH:
                gfx_draw_text_clipped(ctx, 16, (int16_t)(ry + 9), UI_W - 68,
                                      &g_font_md, it->title, t->text);
                if (it->sub != NULL && it->sub[0] != '\0') {
                    gfx_draw_text_clipped(ctx, 16, (int16_t)(ry + 27), UI_W - 68,
                                          &g_font_sm, it->sub, t->muted);
                }
                ui_kit_draw_switch(ctx, UI_W - 44, (int16_t)(ry + (rh - 18) / 2),
                                   it->checked, t->is_dark);
                ui_kit_draw_divider(ctx, next_hdr ? 0 : 16, (int16_t)(r_end - 1),
                                    next_hdr ? UI_W : (UI_W - 32), t->divider);
                break;

            case UI_ITEM_SEEKBAR:
                gfx_draw_text(ctx, 16, (int16_t)(ry + 8), &g_font_md, it->title, t->text);
                if (it->sub != NULL && it->sub[0] != '\0') {
                    int16_t sw = gfx_measure_text(&g_font_sm, it->sub);
                    gfx_draw_text(ctx, (int16_t)(UI_W - 16 - sw), (int16_t)(ry + 10),
                                  &g_font_sm, it->sub, t->muted);
                }
                ui_kit_draw_seekbar(ctx, 16, (int16_t)(ry + 28), UI_W - 32,
                                    it->val, it->min_v, it->max_v,
                                    t->divider, t->accent, t->accent);
                ui_kit_draw_divider(ctx, next_hdr ? 0 : 16, (int16_t)(r_end - 1),
                                    next_hdr ? UI_W : (UI_W - 32), t->divider);
                break;

            case UI_ITEM_BUTTON: {
                int16_t bw = (it->btn_w > 0) ? it->btn_w : 108;
                ui_kit_draw_flat_btn(ctx, 16, (int16_t)(ry + 8), bw, 32, it->title,
                                     t->is_dark ? CM_BG_SEC : CM_GREY_200,
                                     hdr_col, (it->id >= 0 && it->id == hot_id), 1);
                break;
            }
            }
        }
        ry = r_end;
    }

    ui_kit_scroll_draw_bar(sc, ctx, y0, view_h, t->muted);
    gfx_clip_pop(ctx, &saved);
}

int32_t ui_kit_list_hit_y(int16_t touch_y, int16_t y0, const struct ui_scroll *sc,
                          const struct ui_list_item *items, uint32_t count,
                          int16_t *out_item_y, int16_t *out_item_h) {
    if (items == NULL || touch_y < y0) {
        return -1;
    }
    int16_t ry = (int16_t)(y0 - ui_kit_scroll_px(sc));
    for (uint32_t i = 0U; i < count; i++) {
        int16_t rh = list_item_h(items[i].kind);
        if (touch_y >= ry && touch_y < (int16_t)(ry + rh)) {
            if (items[i].kind == UI_ITEM_HEADER) {
                return -1;
            }
            if (out_item_y != NULL) *out_item_y = ry;
            if (out_item_h != NULL) *out_item_h = rh;
            return items[i].id;
        }
        ry = (int16_t)(ry + rh);
    }
    return -1;
}

/* ---- Cached wallpaper bridge (ui_wallpaper.c) ---------------------------- */

void ui_kit_draw_wallpaper(struct gfx_ctx *ctx, int16_t y0, int16_t y1) {
    ui_wp_draw_band(ctx, y0, y1);
}

/* ---- Material 1 widgets -------------------------------------------------- */

void ui_kit_draw_statusbar(struct gfx_ctx *ctx, uint16_t status_bg) {
    ui_shell_draw_statusbar(ctx, 0, 0, status_bg);
}

void ui_kit_draw_appbar(struct gfx_ctx *ctx, uint16_t status_bg, uint16_t bar_bg,
                        const char *title, int show_up,
                        const struct gfx_icon_a4 *act_ic) {
    ui_shell_draw_statusbar(ctx, 0, 0, status_bg);
    gfx_fill_rect(ctx, 0, UI_STATUS_H, UI_W, UI_APPBAR_H, bar_bg);

    int16_t tx = 16;
    if (show_up) {
        gfx_blit_a4(ctx, 10, (int16_t)(UI_STATUS_H + (UI_APPBAR_H - g_ic_back.h) / 2),
                    &g_ic_back, CM_WHITE);
        tx = 42;
    }

    int16_t right_pad = (act_ic != NULL) ? 40 : 12;
    int16_t ty = (int16_t)(UI_STATUS_H + (UI_APPBAR_H - g_font_bd.line_h) / 2 + 1);
    gfx_draw_text_clipped(ctx, tx, ty, (int16_t)(UI_W - tx - right_pad),
                          &g_font_bd, title, CM_WHITE);

    if (act_ic != NULL) {
        gfx_blit_a4(ctx, (int16_t)(UI_W - 28),
                    (int16_t)(UI_STATUS_H + (UI_APPBAR_H - act_ic->h) / 2),
                    act_ic, CM_WHITE);
    }

    gfx_draw_shadow_h(ctx, 0, (int16_t)(UI_STATUS_H + UI_APPBAR_H), UI_W, 3);
}

int ui_kit_appbar_touch(int ev, int16_t x, int16_t y, int show_up, int has_action) {
    if (ev != UI_EV_UP || !ui_srv_gesture_is_tap()) {
        return UI_APPBAR_NONE;
    }
    if (show_up && ui_pt_in(x, y, 0, UI_STATUS_H, 44, UI_APPBAR_H)) {
        return UI_APPBAR_UP;
    }
    if (has_action && ui_pt_in(x, y, UI_W - 44, UI_STATUS_H, 44, UI_APPBAR_H)) {
        return UI_APPBAR_ACTION;
    }
    return UI_APPBAR_NONE;
}

void ui_kit_draw_tabs(struct gfx_ctx *ctx, int16_t y, uint16_t bar_bg,
                      uint16_t ind_color, const char *const *labels,
                      int count, int active) {
    gfx_fill_rect(ctx, 0, y, UI_W, UI_TABBAR_H, bar_bg);
    if (count <= 0) {
        return;
    }
    int16_t tw = (int16_t)(UI_W / count);
    int16_t ty = (int16_t)(y + (UI_TABBAR_H - g_font_sm.line_h) / 2);
    for (int i = 0; i < count; i++) {
        int16_t tx0 = (int16_t)(i * tw);
        int16_t w = (i == count - 1) ? (int16_t)(UI_W - tx0) : tw;
        int16_t lw = gfx_measure_text(&g_font_sm, labels[i]);
        uint16_t fg = (i == active) ? CM_WHITE : gfx_blend565_a4(bar_bg, CM_WHITE, 10U);
        gfx_draw_text(ctx, (int16_t)(tx0 + (w - lw) / 2), ty, &g_font_sm, labels[i], fg);
        if (i == active) {
            gfx_fill_rect(ctx, tx0, (int16_t)(y + UI_TABBAR_H - 3), w, 3, ind_color);
        }
    }
    gfx_draw_shadow_h(ctx, 0, (int16_t)(y + UI_TABBAR_H), UI_W, 3);
}

int ui_kit_tabs_hit(int ev, int16_t x, int16_t y, int16_t tab_y, int count) {
    if (ev != UI_EV_UP || !ui_srv_gesture_is_tap() || count <= 0) {
        return -1;
    }
    if (!ui_pt_in(x, y, 0, tab_y, UI_W, UI_TABBAR_H)) {
        return -1;
    }
    int idx = (x * count) / UI_W;
    if (idx < 0) idx = 0;
    if (idx >= count) idx = count - 1;
    return idx;
}

void ui_kit_draw_switch(struct gfx_ctx *ctx, int16_t x, int16_t y, int on, int dark_bg) {
    uint16_t track_off = dark_bg ? GFX_HEX(0x616161U) : CM_GREY_400;
    uint16_t thumb_off = dark_bg ? CM_GREY_400 : GFX_HEX(0xF1F1F1U);
    uint16_t track_on  = dark_bg ? CM_TEAL_700 : CM_SWITCH_ACCENT;
    uint16_t thumb_on  = dark_bg ? CM_TEAL_200 : CM_TEAL_500;

    gfx_fill_round_rect(ctx, x, (int16_t)(y + 4), 28, 10, 5,
                        on ? track_on : track_off, 15U);
    int16_t cx = on ? (int16_t)(x + 21) : (int16_t)(x + 7);
    int16_t cy = (int16_t)(y + 9);
    gfx_fill_circle_a4(ctx, cx, (int16_t)(cy + 1), 8, CM_BLACK, 4U);
    gfx_fill_circle(ctx, cx, cy, 7, on ? thumb_on : thumb_off);
}

void ui_kit_draw_seekbar(struct gfx_ctx *ctx, int16_t x, int16_t y, int16_t w,
                         uint32_t val, uint32_t min_v, uint32_t max_v,
                         uint16_t track_col, uint16_t active_col, uint16_t thumb_col) {
    if (w < 16) {
        return;
    }
    if (val < min_v) val = min_v;
    if (val > max_v) val = max_v;
    uint32_t range = (max_v > min_v) ? (max_v - min_v) : 1U;
    int16_t fill = (int16_t)(((val - min_v) * (uint32_t)(w - 12)) / range);
    int16_t ty = (int16_t)(y + 9);
    gfx_fill_rect(ctx, (int16_t)(x + 6), ty, (int16_t)(w - 12), 2, track_col);
    if (fill > 0) {
        gfx_fill_rect(ctx, (int16_t)(x + 6), ty, fill, 2, active_col);
    }
    int16_t cx = (int16_t)(x + 6 + fill);
    gfx_fill_circle_a4(ctx, cx, (int16_t)(ty + 2), 7, CM_BLACK, 4U);
    gfx_fill_circle(ctx, cx, (int16_t)(ty + 1), 6, thumb_col);
}

uint32_t ui_kit_seekbar_hit(int16_t px, int16_t x, int16_t w,
                            uint32_t min_v, uint32_t max_v) {
    if (max_v <= min_v) return min_v;
    int32_t rel = (int32_t)px - (int32_t)(x + 6);
    int32_t span = (w > 12) ? (w - 12) : 1;
    if (rel <= 0) return min_v;
    if (rel >= span) return max_v;
    return min_v + ((uint32_t)rel * (max_v - min_v)) / (uint32_t)span;
}

void ui_kit_draw_progress(struct gfx_ctx *ctx, int16_t x, int16_t y,
                          int16_t w, int16_t h, uint32_t val, uint32_t max_v,
                          uint16_t track_col, uint16_t fill_col) {
    if (w <= 0 || h <= 0) return;
    gfx_fill_rect(ctx, x, y, w, h, track_col);
    if (max_v == 0U) return;
    if (val > max_v) val = max_v;
    int16_t fw = (int16_t)((val * (uint32_t)w) / max_v);
    if (fw > 0) {
        gfx_fill_rect(ctx, x, y, fw, h, fill_col);
    }
}

void ui_kit_draw_flat_btn(struct gfx_ctx *ctx, int16_t x, int16_t y,
                          int16_t w, int16_t h, const char *label,
                          uint16_t bg, uint16_t fg, int pressed, int raised) {
    if (raised) {
        gfx_fill_round_rect(ctx, x, (int16_t)(y + 1), w, h, 2, CM_BLACK, 4U);
        gfx_fill_round_rect(ctx, x, y, w, h, 2, bg, 15U);
    } else if (bg != 0U) {
        gfx_fill_round_rect(ctx, x, y, w, h, 2, bg, 15U);
    }
    if (pressed) {
        gfx_fill_round_rect(ctx, x, y, w, h, 2, CM_WHITE, 4U);
    }
    if (label != NULL && label[0] != '\0') {
        int16_t lw = gfx_measure_text(&g_font_sm, label);
        int16_t ly = (int16_t)(y + (h - g_font_sm.line_h) / 2 + 1);
        gfx_draw_text(ctx, (int16_t)(x + (w - lw) / 2), ly, &g_font_sm, label, fg);
    }
}

void ui_kit_draw_fab(struct gfx_ctx *ctx, int16_t cx, int16_t cy, int16_t r,
                     uint16_t bg, const struct gfx_icon_a4 *ic, const char *txt,
                     uint16_t fg, int pressed) {
    gfx_fill_circle_a4(ctx, cx, (int16_t)(cy + 3), (int16_t)(r + 1), CM_BLACK, 3U);
    gfx_fill_circle_a4(ctx, cx, (int16_t)(cy + 2), r, CM_BLACK, 5U);
    gfx_fill_circle(ctx, cx, cy, r, bg);
    if (pressed) {
        gfx_fill_circle_a4(ctx, cx, cy, r, CM_WHITE, 4U);
    }
    if (ic != NULL) {
        gfx_blit_a4(ctx, (int16_t)(cx - ic->w / 2), (int16_t)(cy - ic->h / 2), ic, fg);
    } else if (txt != NULL) {
        int16_t lw = gfx_measure_text(&g_font_bd, txt);
        gfx_draw_text(ctx, (int16_t)(cx - lw / 2),
                      (int16_t)(cy - g_font_bd.line_h / 2 + 1), &g_font_bd, txt, fg);
    }
}

void ui_kit_draw_divider(struct gfx_ctx *ctx, int16_t x, int16_t y,
                         int16_t w, uint16_t col) {
    gfx_fill_rect(ctx, x, y, w, 1, col);
}

void ui_kit_draw_section_hdr(struct gfx_ctx *ctx, int16_t x, int16_t y,
                             const char *text, uint16_t color) {
    gfx_draw_text(ctx, x, y, &g_font_sm, text, color);
}

void ui_kit_draw_battery_icon(struct gfx_ctx *ctx, int16_t x, int16_t y,
                              uint8_t pct, int charging, int present, uint16_t fg) {
    if (charging && present) {
        gfx_blit_a4(ctx, (int16_t)(x - 2), (int16_t)(y - 1), &g_ic_stat_bat_chg, fg);
        return;
    }
    gfx_fill_rect_a4(ctx, (int16_t)(x + 2), y, 4, 1, fg, 6U);
    gfx_fill_rect_a4(ctx, x, (int16_t)(y + 1), 8, 11, fg, 5U);
    if (present) {
        uint8_t p = (pct > 100U) ? 100U : pct;
        int16_t fh = (int16_t)((p * 11U + 50U) / 100U);
        if (p >= 95U) {
            gfx_fill_rect(ctx, (int16_t)(x + 2), y, 4, 1, fg);
        }
        if (fh > 0) {
            uint16_t col = (p <= 15U) ? CM_WARN : fg;
            gfx_fill_rect(ctx, x, (int16_t)(y + 12 - fh), 8, fh, col);
        }
    } else {
        gfx_fill_rect_a4(ctx, (int16_t)(x + 3), (int16_t)(y + 3), 2, 4, fg, 15U);
        gfx_fill_rect_a4(ctx, (int16_t)(x + 3), (int16_t)(y + 8), 2, 2, fg, 15U);
    }
}
