/*
 * ui_widgets.c - Reusable Gingerbread/Holo widgets, formatting, and list physics.
 */

#include "ui_widgets.h"

static const int16_t s_sin_q8[16] = {
    0, 27, 53, 79, 104, 128, 150, 171,
    190, 207, 222, 234, 243, 250, 254, 256
};

/* ---------- Formatting & Fixed-Point Math ---------- */

void ui_fmt_ch(char *dst, size_t cap, size_t *pos, char c) {
    if (dst == NULL || cap == 0U || pos == NULL) {
        return;
    }
    if (*pos + 1U < cap) {
        dst[(*pos)++] = c;
    }
    dst[*pos] = '\0';
}

void ui_fmt_str(char *dst, size_t cap, size_t *pos, const char *s) {
    if (dst == NULL || cap == 0U || pos == NULL || s == NULL) {
        return;
    }
    while (*s != '\0' && *pos + 1U < cap) {
        dst[(*pos)++] = *s++;
    }
    dst[*pos] = '\0';
}

void ui_fmt_u32(char *dst, size_t cap, size_t *pos, uint32_t v) {
    char tmp[12];
    size_t n = 0U;
    if (v == 0U) {
        ui_fmt_ch(dst, cap, pos, '0');
        return;
    }
    while (v != 0U && n < sizeof(tmp)) {
        tmp[n++] = (char)('0' + (v % 10U));
        v /= 10U;
    }
    while (n > 0U) {
        ui_fmt_ch(dst, cap, pos, tmp[--n]);
    }
}

void ui_fmt_i32(char *dst, size_t cap, size_t *pos, int32_t v) {
    if (v < 0) {
        ui_fmt_ch(dst, cap, pos, '-');
        ui_fmt_u32(dst, cap, pos, 0U - (uint32_t)v);
    } else {
        ui_fmt_u32(dst, cap, pos, (uint32_t)v);
    }
}

void ui_fmt_2d(char *dst, size_t cap, size_t *pos, uint32_t v) {
    ui_fmt_ch(dst, cap, pos, (char)('0' + ((v / 10U) % 10U)));
    ui_fmt_ch(dst, cap, pos, (char)('0' + (v % 10U)));
}

int16_t ui_abs16(int16_t v) {
    return (v < 0) ? (int16_t)-v : v;
}

int16_t ui_spring_step(int16_t cur, int16_t tgt, int16_t snap_dist) {
    if (cur == tgt) {
        return cur;
    }
    int16_t d = (int16_t)(tgt - cur);
    int16_t st = (ui_abs16(d) <= snap_dist) ? d : (int16_t)((d * 3) >> 3);
    if (st == 0) {
        st = (d > 0) ? 1 : -1;
    }
    return (int16_t)(cur + st);
}

uint32_t ui_ease_out_q8(uint32_t p_q8) {
    if (p_q8 >= 256U) {
        return 256U;
    }
    uint32_t inv = 256U - p_q8;
    uint32_t inv3 = ((inv * inv >> 8) * inv) >> 8;
    return 256U - inv3;
}

void ui_step_vec_q8(uint32_t step60, int16_t *dx, int16_t *dy) {
    uint32_t s = step60 % 60U;
    uint32_t q = s / 15U;
    uint32_t i = s % 15U;
    if (q == 0U) {
        *dx = s_sin_q8[i];
        *dy = (int16_t)-s_sin_q8[15U - i];
    } else if (q == 1U) {
        *dx = s_sin_q8[15U - i];
        *dy = s_sin_q8[i];
    } else if (q == 2U) {
        *dx = (int16_t)-s_sin_q8[i];
        *dy = s_sin_q8[15U - i];
    } else {
        *dx = (int16_t)-s_sin_q8[15U - i];
        *dy = (int16_t)-s_sin_q8[i];
    }
}

int16_t ui_scale_q8(int16_t len, int16_t q8) {
    int32_t p = (int32_t)len * (int32_t)q8;
    p += (p >= 0) ? 128 : -128;
    return (int16_t)(p >> 8);
}

/* ---------- Core Widgets ---------- */

void ui_draw_centered_text(struct gfx_ctx *ctx, int16_t cx, int16_t y,
                           const struct gfx_font *f, const char *str,
                           uint16_t col, uint16_t shadow) {
    int16_t tw = gfx_measure_text(f, str);
    int16_t x = (int16_t)(cx - tw / 2);
    if (shadow != col) {
        gfx_draw_text_shadow(ctx, x, y, f, str, col, shadow);
    } else {
        gfx_draw_text(ctx, x, y, f, str, col);
    }
}

void ui_draw_actionbar(struct gfx_ctx *ctx, int16_t ox, int16_t oy,
                       const char *title, const struct gfx_icon_rgb565 *icon,
                       int show_back,
                       const struct gfx_icon_a4 *act0,
                       const struct gfx_icon_a4 *act1,
                       int hot_act) {
    const struct ui_theme *t = ui_theme_cur();
    int16_t y0 = (int16_t)(UI_STATUSBAR_H + oy);
    gfx_fill_grad_v(ctx, ox, y0, UI_W, UI_ACTIONBAR_H, t->act_top, t->act_bot);

    int16_t tx = (int16_t)(ox + 12);
    if (show_back) {
        if (hot_act == UI_ACT_HIT_BACK) {
            gfx_fill_rect_a4(ctx, ox, y0, 30, UI_ACTIONBAR_H, t->accent, 4);
        }
        int16_t cy = (int16_t)(y0 + 18);
        gfx_draw_line(ctx, (int16_t)(ox + 14), (int16_t)(cy - 5),
                      (int16_t)(ox + 9), cy, t->text_sec, 1);
        gfx_draw_line(ctx, (int16_t)(ox + 9), cy,
                      (int16_t)(ox + 14), (int16_t)(cy + 5), t->text_sec, 1);
        tx = (int16_t)(ox + 24);
    }
    if (icon != NULL) {
        if (icon->w <= 28U) {
            gfx_blit_rgb565_a4(ctx, tx, (int16_t)(y0 + (UI_ACTIONBAR_H - (int16_t)icon->h) / 2), icon);
            tx = (int16_t)(tx + (int16_t)icon->w + 6);
        } else {
            int16_t hw = (int16_t)(icon->w >> 1);
            int16_t hh = (int16_t)(icon->h >> 1);
            gfx_blit_rgb565_a4_half(ctx, tx, (int16_t)(y0 + (UI_ACTIONBAR_H - hh) / 2), icon);
            tx = (int16_t)(tx + hw + 6);
        }
    }
    int16_t right_edge = (act0 != NULL) ? (int16_t)(ox + 164)
                       : ((act1 != NULL) ? (int16_t)(ox + 200) : (int16_t)(ox + UI_W - 8));
    gfx_draw_text_clipped(ctx, tx, (int16_t)(y0 + 11), (int16_t)(right_edge - tx),
                          &g_font_ui_md, title, t->text_pri);

    if (act0 != NULL) {
        if (hot_act == UI_ACT_HIT_0) {
            gfx_fill_rect_a4(ctx, (int16_t)(ox + 168), y0, 34, UI_ACTIONBAR_H, t->accent, 4);
        }
        gfx_blit_a4(ctx, (int16_t)(ox + 175), (int16_t)(y0 + 8), act0, t->text_pri);
    }
    if (act1 != NULL) {
        if (hot_act == UI_ACT_HIT_1) {
            gfx_fill_rect_a4(ctx, (int16_t)(ox + 204), y0, 36, UI_ACTIONBAR_H, t->accent, 4);
        }
        gfx_blit_a4(ctx, (int16_t)(ox + 211), (int16_t)(y0 + 8), act1, t->text_pri);
    }

    /* Subtle AOSP Holo 1 px divider + dark accent hairline */
    gfx_fill_rect(ctx, ox, (int16_t)(y0 + UI_ACTIONBAR_H), UI_W, 1, t->divider);
    gfx_fill_rect(ctx, ox, (int16_t)(y0 + UI_ACTIONBAR_H + 1), UI_W, 1, t->bg);
}

int ui_actionbar_hit(int16_t x, int16_t y, int show_back, int has_act0, int has_act1) {
    if (y < UI_STATUSBAR_H || y >= UI_CONTENT_Y0) {
        return UI_ACT_HIT_NONE;
    }
    if (show_back && x < 34) {
        return UI_ACT_HIT_BACK;
    }
    if (has_act0 && x >= 168 && x < 204) {
        return UI_ACT_HIT_0;
    }
    if (has_act1 && x >= 204) {
        return UI_ACT_HIT_1;
    }
    return UI_ACT_HIT_NONE;
}

void ui_draw_tabbar(struct gfx_ctx *ctx, int16_t ox, int16_t oy,
                    uint32_t count, const char *const *names,
                    uint8_t active_tab, int16_t ind_x, int hot_tab) {
    const struct ui_theme *t = ui_theme_cur();
    int16_t y0 = (int16_t)(UI_CONTENT_Y0 + oy);
    int16_t tw = (count == 2U) ? 120 : 80;

    for (uint32_t i = 0U; i < count; i++) {
        int16_t tx = (int16_t)(ox + (int16_t)(i * (uint32_t)tw));
        int hot = (hot_tab == (int)i);
        gfx_fill_rect(ctx, tx, y0, tw, UI_TABBAR_H, hot ? t->sel_bot : t->tab_bg);
        uint16_t col = (active_tab == (uint8_t)i) ? t->text_pri : t->text_sec;
        ui_draw_centered_text(ctx, (int16_t)(tx + tw / 2), (int16_t)(y0 + 8),
                              &g_font_ui_sm, names[i], col, col);
        gfx_fill_rect(ctx, tx, (int16_t)(y0 + UI_TABBAR_H - 1), tw, 1, t->divider);
        if (i > 0U) {
            gfx_fill_rect(ctx, tx, (int16_t)(y0 + 5), 1, UI_TABBAR_H - 10, t->divider);
        }
    }
    gfx_fill_rect(ctx, (int16_t)(ox + ind_x), (int16_t)(y0 + UI_TABBAR_H - 2),
                  tw, 2, t->accent);
}

void ui_draw_toggle_pill(struct gfx_ctx *ctx, int16_t x, int16_t y, int on) {
    const struct ui_theme *t = ui_theme_cur();
    /* Crisp AOSP Holo Switch: flat dark track + bevelled rectangular thumb */
    gfx_fill_rect(ctx, x, y, 44, 18, GFX_RGB(0x1E, 0x1E, 0x1E));
    gfx_rect_outline(ctx, x, y, 44, 18, t->divider);
    int16_t kx = on ? (int16_t)(x + 22) : (int16_t)(x + 1);
    uint16_t kcol = on ? t->accent : GFX_RGB(0x4C, 0x4C, 0x4C);
    gfx_fill_rect(ctx, kx, (int16_t)(y + 1), 21, 16, kcol);
    gfx_fill_rect(ctx, kx, (int16_t)(y + 1), 21, 1,
                  on ? GFX_RGB(0x88, 0xDC, 0xF8) : GFX_RGB(0x6E, 0x6E, 0x6E));
    ui_draw_centered_text(ctx, (int16_t)(kx + 10), (int16_t)(y + 3), &g_font_ui_sm,
                          on ? "ON" : "OFF", GFX_RGB(0xFF, 0xFF, 0xFF),
                          GFX_RGB(0xFF, 0xFF, 0xFF));
}

void ui_draw_radio_dot(struct gfx_ctx *ctx, int16_t cx, int16_t cy, int selected) {
    const struct ui_theme *t = ui_theme_cur();
    gfx_fill_circle(ctx, cx, cy, 8, selected ? t->accent : GFX_RGB(0x55, 0x55, 0x55));
    gfx_fill_circle(ctx, cx, cy, 6, t->bg);
    if (selected) {
        gfx_fill_circle(ctx, cx, cy, 4, t->accent);
    }
}

void ui_draw_slider_bar_min(struct gfx_ctx *ctx, int16_t x, int16_t y, int16_t w,
                            uint8_t val_pct, uint8_t min_pct) {
    const struct ui_theme *t = ui_theme_cur();
    uint32_t lo = (min_pct >= 100U) ? 0U : (uint32_t)min_pct;
    uint32_t range = 100U - lo;
    uint32_t pct = (val_pct < lo) ? lo : ((val_pct > 100U) ? 100U : (uint32_t)val_pct);
    uint32_t span = pct - lo;
    int16_t fill = (int16_t)((span * (uint32_t)w + (range >> 1)) / range);
    if (fill > w) {
        fill = w;
    }
    gfx_fill_rect(ctx, x, (int16_t)(y + 7), w, 2, t->divider);
    if (fill > 0) {
        gfx_fill_rect(ctx, x, (int16_t)(y + 7), fill, 2, t->accent);
    }
    int16_t kx = (int16_t)(x + fill);
    if (ui_theme_id_cur() == UI_THEME_HOLO) {
        gfx_blit_rgb565_a4(ctx,
                           (int16_t)(kx - (int16_t)(g_ic_holo_scrubber.w / 2)),
                           (int16_t)(y + 8 - (int16_t)(g_ic_holo_scrubber.h / 2)),
                           &g_ic_holo_scrubber);
    } else {
        gfx_fill_circle_soft(ctx, kx, (int16_t)(y + 8), 10, t->accent, 5);
        gfx_fill_circle(ctx, kx, (int16_t)(y + 8), 5, t->accent);
        gfx_fill_circle(ctx, kx, (int16_t)(y + 8), 2, GFX_RGB(0xFF, 0xFF, 0xFF));
    }
}

void ui_draw_slider_bar(struct gfx_ctx *ctx, int16_t x, int16_t y, int16_t w, uint8_t val_pct) {
    ui_draw_slider_bar_min(ctx, x, y, w, val_pct, 20U);
}

uint8_t ui_slider_pct_from_x_min(int16_t x, int16_t bx, int16_t bw, uint8_t min_pct) {
    uint32_t lo = (min_pct >= 100U) ? 0U : (uint32_t)min_pct;
    uint32_t range = 100U - lo;
    int32_t rel = x - bx;
    if (rel < 0) {
        rel = 0;
    }
    if (rel > bw) {
        rel = bw;
    }
    uint32_t delta = ((uint32_t)rel * range) / (uint32_t)((bw > 0) ? bw : 1);
    if (delta > range) {
        delta = range;
    }
    return (uint8_t)(lo + delta);
}

uint8_t ui_slider_pct_from_x(int16_t x, int16_t bx, int16_t bw) {
    return ui_slider_pct_from_x_min(x, bx, bw, 20U);
}

void ui_draw_analog_dial(struct gfx_ctx *ctx, int16_t cx, int16_t cy, int16_t r) {
    uint32_t hh = 0U, mm = 0U, ss = 0U;
    ui_srv_get_hms(&hh, &mm, &ss, NULL);

    int16_t d = (int16_t)(r * 2);
    if (d == (int16_t)g_ic_aosp_clock_dial.w) {
        gfx_blit_la4(ctx, (int16_t)(cx - r), (int16_t)(cy - r), &g_ic_aosp_clock_dial);
    } else {
        gfx_blit_la4_scaled(ctx, (int16_t)(cx - r), (int16_t)(cy - r), d, d,
                            &g_ic_aosp_clock_dial);
    }
    uint16_t inv_scale_q8 = (uint16_t)(((uint32_t)g_ic_aosp_clock_dial.w << 8) /
                                       (uint32_t)((d > 0) ? d : 1));

    /* Authentic AOSP 4.0.4 hour & minute hands rotated around exact pivot. */
    int16_t vx = 0, vy = 0;
    uint32_t h12 = (hh % 12U) * 5U + (mm / 12U);
    ui_step_vec_q8(h12, &vx, &vy);
    gfx_blit_la4_rot_q8(ctx, cx, cy, vx, vy, inv_scale_q8, &g_ic_aosp_clock_hour);

    ui_step_vec_q8(mm, &vx, &vy);
    gfx_blit_la4_rot_q8(ctx, cx, cy, vx, vy, inv_scale_q8, &g_ic_aosp_clock_min);

    /* Subtle live second hand in theme accent + tiny center pin. */
    ui_step_vec_q8(ss, &vx, &vy);
    int16_t x0 = (int16_t)(cx - ui_scale_q8((int16_t)(r * 16 / 100), vx));
    int16_t y0 = (int16_t)(cy - ui_scale_q8((int16_t)(r * 16 / 100), vy));
    int16_t x1 = (int16_t)(cx + ui_scale_q8((int16_t)(r * 80 / 100), vx));
    int16_t y1 = (int16_t)(cy + ui_scale_q8((int16_t)(r * 80 / 100), vy));
    gfx_draw_line(ctx, x0, y0, x1, y1, ui_theme_cur()->accent, 1);
    gfx_fill_circle(ctx, cx, cy, 2, ui_theme_cur()->accent);
}

void ui_draw_analog_clock(struct gfx_ctx *ctx, int16_t cx, int16_t cy, int16_t r) {
    const struct ui_theme *t = ui_theme_cur();
    ui_draw_analog_dial(ctx, cx, cy, r);
    uint32_t hh = 0U, mm = 0U, ss = 0U;
    ui_srv_get_hms(&hh, &mm, &ss, NULL);
    char hm[9];
    size_t pos = 0U;
    ui_fmt_2d(hm, sizeof(hm), &pos, hh);
    ui_fmt_ch(hm, sizeof(hm), &pos, ':');
    ui_fmt_2d(hm, sizeof(hm), &pos, mm);
    ui_fmt_ch(hm, sizeof(hm), &pos, ':');
    ui_fmt_2d(hm, sizeof(hm), &pos, ss);
    ui_draw_centered_text(ctx, cx, (int16_t)(cy + r + 5), &g_font_ui_sm, hm,
                          t->text_pri, GFX_RGB(0, 0, 0));
}

void ui_draw_app_shortcut(struct gfx_ctx *ctx, int16_t bx, int16_t by, int16_t bw,
                          const struct ui_app_manifest *app, int pressed) {
    const struct ui_theme *t = ui_theme_cur();
    if (pressed) {
        gfx_fill_circle_soft(ctx, (int16_t)(bx + bw / 2), (int16_t)(by + 24),
                             30, t->accent, 9);
    }
    int16_t ix = (int16_t)(bx + (bw - (int16_t)app->icon->w) / 2);
    int16_t iy = (int16_t)(by + 4);
    gfx_blit_rgb565_a4(ctx, ix, iy, app->icon);
    ui_draw_centered_text(ctx, (int16_t)(bx + bw / 2), (int16_t)(iy + app->icon->h + 4),
                          &g_font_ui_sm, app->label, t->text_pri, GFX_RGB(0, 0, 0));
}

void ui_draw_list_row(struct gfx_ctx *ctx, const struct ui_list_state *ls,
                      int16_t ox, uint32_t idx,
                      const char *title, const char *sub,
                      const char *badge, int highlight,
                      enum ui_row_widget wtype, int wval) {
    const struct ui_theme *t = ui_theme_cur();
    int16_t y = (int16_t)(ls->y0 - ls->scroll_y + (int32_t)idx * ls->row_h);
    if (y + ls->row_h <= ls->y0 || y >= ls->y0 + ls->view_h) {
        return;
    }
    gfx_fill_rect(ctx, ox, y, UI_W, (int16_t)(ls->row_h - 1), t->bg);
    if (ls->hot_row == (int16_t)idx) {
        gfx_fill_rect_a4(ctx, ox, y, UI_W, (int16_t)(ls->row_h - 1), t->accent, 4);
    }
    gfx_fill_rect(ctx, ox, (int16_t)(y + ls->row_h - 1), UI_W, 1, t->divider);

    int16_t badge_w = 0;
    if (wtype == UI_ROW_TOGGLE) {
        badge_w = 56;
    } else if (wtype == UI_ROW_RADIO) {
        badge_w = 32;
    } else if (badge != NULL && badge[0] != '\0') {
        badge_w = (int16_t)(gfx_measure_text(&g_font_ui_sm, badge) + 12);
    }

    int16_t text_max_w = (int16_t)(UI_W - 24 - badge_w);
    gfx_draw_text_clipped(ctx, (int16_t)(ox + 12), (int16_t)(y + 7), text_max_w,
                          &g_font_ui_md, title, t->text_pri);

    if (wtype == UI_ROW_SLIDER) {
        ui_draw_slider_bar(ctx, (int16_t)(ox + 12), (int16_t)(y + 24), 160, (uint8_t)wval);
    } else if (wtype == UI_ROW_SLIDER_FULL) {
        ui_draw_slider_bar_min(ctx, (int16_t)(ox + 12), (int16_t)(y + 24), 160, (uint8_t)wval, 0U);
    } else if (wtype == UI_ROW_PROGRESS) {
        uint32_t pct = (wval < 0) ? 0U : ((wval > 100) ? 100U : (uint32_t)wval);
        int16_t bar_y = (sub != NULL) ? (int16_t)(y + 23) : (int16_t)(y + 30);
        int16_t bar_w = (sub != NULL) ? (int16_t)(UI_W - 24) : 148;
        gfx_fill_rect(ctx, (int16_t)(ox + 12), bar_y, bar_w, 2, t->divider);
        int16_t fill = (int16_t)(((pct * 656U) * (uint32_t)bar_w) >> 16);
        if (fill > bar_w) {
            fill = bar_w;
        }
        if (fill < 3 && pct > 0U) {
            fill = 3;
        }
        if (fill > 0) {
            gfx_fill_rect(ctx, (int16_t)(ox + 12), bar_y, fill, 2, t->accent);
        }
        if (sub != NULL) {
            gfx_draw_text_clipped(ctx, (int16_t)(ox + 12), (int16_t)(y + 29),
                                  (int16_t)(UI_W - 24), &g_font_ui_sm, sub, t->text_sec);
        }
    } else if (sub != NULL) {
        gfx_draw_text_clipped(ctx, (int16_t)(ox + 12), (int16_t)(y + 26),
                              (int16_t)(UI_W - 24 - ((wtype == UI_ROW_TOGGLE || wtype == UI_ROW_RADIO) ? badge_w : 0)),
                              &g_font_ui_sm, sub, t->text_sec);
    }

    if (wtype == UI_ROW_TOGGLE) {
        ui_draw_toggle_pill(ctx, (int16_t)(ox + UI_W - 56), (int16_t)(y + 13), wval);
    } else if (wtype == UI_ROW_RADIO) {
        ui_draw_radio_dot(ctx, (int16_t)(ox + UI_W - 22), (int16_t)(y + 22), wval);
    } else if (badge != NULL && badge[0] != '\0') {
        int16_t bw = gfx_measure_text(&g_font_ui_sm, badge);
        gfx_draw_text(ctx, (int16_t)(ox + UI_W - 12 - bw), (int16_t)(y + 9),
                      &g_font_ui_sm, badge, highlight ? t->accent : t->text_sec);
    }
}

void ui_draw_section_header(struct gfx_ctx *ctx, int16_t ox, int16_t y, const char *title) {
    const struct ui_theme *t = ui_theme_cur();
    gfx_fill_rect(ctx, ox, y, UI_W, 22, t->bg);
    gfx_draw_text(ctx, (int16_t)(ox + 12), (int16_t)(y + 6), &g_font_ui_sm, title, t->accent);
    gfx_fill_rect(ctx, (int16_t)(ox + 12), (int16_t)(y + 20), UI_W - 24, 1, t->accent);
}

void ui_draw_icon_row(struct gfx_ctx *ctx, int16_t ox, int16_t y, int16_t row_h,
                      const struct gfx_icon_a4 *icon, const char *title,
                      const char *sub, int hot, int show_chevron) {
    const struct ui_theme *t = ui_theme_cur();
    gfx_fill_rect(ctx, ox, y, UI_W, (int16_t)(row_h - 1), t->bg);
    if (hot) {
        gfx_fill_rect_a4(ctx, ox, y, UI_W, (int16_t)(row_h - 1), t->accent, 4);
    }
    gfx_fill_rect(ctx, ox, (int16_t)(y + row_h - 1), UI_W, 1, t->divider);

    int16_t tx = (int16_t)(ox + 12);
    if (icon != NULL) {
        int16_t iy = (int16_t)(y + (row_h - 1 - (int16_t)icon->h) / 2);
        gfx_blit_a4(ctx, (int16_t)(ox + 12), iy, icon, hot ? t->text_pri : t->accent);
        tx = (int16_t)(ox + 44);
    }
    int16_t right_pad = show_chevron ? 22 : 12;
    int16_t max_w = (int16_t)(ox + UI_W - right_pad - tx);
    gfx_draw_text_clipped(ctx, tx, (int16_t)(y + 6), max_w, &g_font_ui_md, title, t->text_pri);
    if (sub != NULL) {
        gfx_draw_text_clipped(ctx, tx, (int16_t)(y + 24), max_w, &g_font_ui_sm, sub, t->text_sec);
    }
    if (show_chevron) {
        int16_t cy = (int16_t)(y + row_h / 2);
        int16_t cx = (int16_t)(ox + UI_W - 14);
        gfx_draw_line(ctx, (int16_t)(cx - 4), (int16_t)(cy - 4), cx, cy, t->text_sec, 1);
        gfx_draw_line(ctx, cx, cy, (int16_t)(cx - 4), (int16_t)(cy + 4), t->text_sec, 1);
    }
}

/* ---------- Kinetic Variable-Height List State ---------- */

void ui_list_set_max_scroll(struct ui_list_state *ls, int16_t max_scroll) {
    if (ls == NULL) {
        return;
    }
    ls->max_scroll = (max_scroll > 0) ? max_scroll : 0;
    if (ls->scroll_y > ls->max_scroll) {
        ls->scroll_y = ls->max_scroll;
    }
    if (ls->scroll_y < 0) {
        ls->scroll_y = 0;
    }
    if (ls->max_scroll > 0) {
        uint32_t total_h = (uint32_t)ls->view_h + (uint32_t)ls->max_scroll;
        uint32_t bh = ((uint32_t)ls->view_h * (uint32_t)ls->view_h) / total_h;
        if (bh < 16U) {
            bh = 16U;
        }
        ls->bar_h = (uint16_t)bh;
        uint32_t track = (uint32_t)ls->view_h - bh;
        ls->inv_max_q16 = (uint16_t)((track << 16) / (uint32_t)ls->max_scroll);
    } else {
        ls->bar_h = (uint16_t)ls->view_h;
        ls->inv_max_q16 = 0U;
    }
}

void ui_list_init(struct ui_list_state *ls, int16_t y0, int16_t view_h,
                  int16_t row_h, uint16_t row_count) {
    if (ls == NULL) {
        return;
    }
    ls->y0 = y0;
    ls->view_h = view_h;
    ls->row_h = (row_h > 0) ? row_h : 1;
    ls->inv_row_q16 = (uint16_t)((65536U + (uint32_t)ls->row_h - 1U) / (uint32_t)ls->row_h);
    ls->scroll_y = 0;
    ls->vel = 0;
    ls->over_top = 0U;
    ls->over_bot = 0U;
    ls->dragging = 0U;
    ls->hot_row = -1;
    ui_list_set_count(ls, row_count);
}

void ui_list_set_count(struct ui_list_state *ls, uint16_t row_count) {
    if (ls == NULL) {
        return;
    }
    ls->row_count = row_count;
    int32_t total = (int32_t)row_count * (int32_t)ls->row_h;
    int16_t ms = (total > ls->view_h) ? (int16_t)(total - ls->view_h) : 0;
    ui_list_set_max_scroll(ls, ms);
}

int ui_list_anim(struct ui_list_state *ls) {
    if (ls == NULL) {
        return 0;
    }
    int changed = 0;
    if (ls->vel != 0 && !ls->dragging) {
        int32_t next = (int32_t)ls->scroll_y + ls->vel;
        if (next < 0) {
            ls->scroll_y = 0;
            ls->over_top = 12U;
            ls->vel = 0;
        } else if (next > ls->max_scroll) {
            ls->scroll_y = ls->max_scroll;
            ls->over_bot = 12U;
            ls->vel = 0;
        } else {
            ls->scroll_y = (int16_t)next;
            ls->vel = (int16_t)((ls->vel * 7) >> 3);
            if (ui_abs16(ls->vel) < 2) {
                ls->vel = 0;
            }
        }
        changed = 1;
    }
    if (ls->over_top > 0U) {
        ls->over_top--;
        changed = 1;
    }
    if (ls->over_bot > 0U) {
        ls->over_bot--;
        changed = 1;
    }
    if (changed) {
        ui_request_render();
    }
    return (ls->vel != 0 || ls->over_top > 0U || ls->over_bot > 0U) ? 1 : 0;
}

void ui_list_draw_chrome(struct gfx_ctx *ctx, int16_t ox, const struct ui_list_state *ls) {
    const struct ui_theme *t = ui_theme_cur();
    if (ls == NULL) {
        return;
    }
    if (ls->max_scroll > 0 &&
        (ls->vel != 0 || ls->dragging || ls->over_top > 0U || ls->over_bot > 0U)) {
        uint32_t bar_h = ls->bar_h;
        uint32_t bar_y = (uint32_t)ls->y0 +
                         (((uint32_t)ls->scroll_y * (uint32_t)ls->inv_max_q16) >> 16);
        gfx_fill_rect(ctx, (int16_t)(ox + UI_W - 3), (int16_t)bar_y,
                      2, (int16_t)bar_h, t->accent);
    }
    if (ls->over_top > 0U) {
        gfx_fill_grad_v_a4(ctx, ox, ls->y0, UI_W, 18, t->accent, ls->over_top, 0);
    }
    if (ls->over_bot > 0U) {
        gfx_fill_grad_v_a4(ctx, ox, (int16_t)(ls->y0 + ls->view_h - 18),
                           UI_W, 18, t->accent, 0, ls->over_bot);
    }
}

int ui_list_handle_key(struct ui_list_state *ls, uint32_t key) {
    if (ls == NULL || ls->max_scroll <= 0) {
        return 0;
    }
    if (key == UI_KEY_VOL_UP) {
        if (ls->scroll_y > 0) {
            int32_t next = (int32_t)ls->scroll_y - ls->row_h;
            ls->scroll_y = (next < 0) ? 0 : (int16_t)next;
        } else {
            ls->over_top = 10U;
            ui_request_anim();
        }
        ui_request_render();
        return 1;
    }
    if (key == UI_KEY_VOL_DN) {
        if (ls->scroll_y < ls->max_scroll) {
            int32_t next = (int32_t)ls->scroll_y + ls->row_h;
            ls->scroll_y = (next > ls->max_scroll) ? ls->max_scroll : (int16_t)next;
        } else {
            ls->over_bot = 10U;
            ui_request_anim();
        }
        ui_request_render();
        return 1;
    }
    return 0;
}

int ui_list_row_at(const struct ui_list_state *ls, int16_t y) {
    if (ls == NULL || y < ls->y0 || y >= ls->y0 + ls->view_h) {
        return -1;
    }
    uint32_t off = (uint32_t)(y - ls->y0 + ls->scroll_y);
    uint32_t r = (off * (uint32_t)ls->inv_row_q16) >> 16;
    if (r >= (uint32_t)ls->row_count) {
        return -1;
    }
    return (int)r;
}

void ui_list_begin_drag(struct ui_list_state *ls, int16_t y) {
    if (ls == NULL) {
        return;
    }
    ls->dragging = 1U;
    ls->down_y = y;
    ls->last_y = y;
    ls->start_scroll = ls->scroll_y;
    ls->vel = 0;
    ls->hot_row = -1;
}

void ui_list_move_drag(struct ui_list_state *ls, int16_t y) {
    if (ls == NULL || !ls->dragging) {
        return;
    }
    int32_t next = (int32_t)ls->start_scroll - (y - ls->down_y);
    ls->vel = (int16_t)(ls->last_y - y);
    if (next < 0) {
        ls->scroll_y = 0;
        uint32_t ov = (uint32_t)(-next) >> 3;
        ls->over_top = (ov > 13U) ? 13U : (uint8_t)ov;
    } else if (next > ls->max_scroll) {
        ls->scroll_y = ls->max_scroll;
        uint32_t ov = (uint32_t)(next - ls->max_scroll) >> 3;
        ls->over_bot = (ov > 13U) ? 13U : (uint8_t)ov;
    } else {
        ls->scroll_y = (int16_t)next;
        ls->over_top = 0U;
        ls->over_bot = 0U;
    }
    ls->last_y = y;
}

void ui_list_end_drag(struct ui_list_state *ls) {
    if (ls == NULL) {
        return;
    }
    ls->dragging = 0U;
    if (ui_abs16(ls->vel) < 3) {
        ls->vel = 0;
    } else if (ls->vel > 24) {
        ls->vel = 24;
    } else if (ls->vel < -24) {
        ls->vel = -24;
    }
    if (ls->vel != 0 || ls->over_top > 0U || ls->over_bot > 0U) {
        ui_request_anim();
    }
    ui_request_render();
}
