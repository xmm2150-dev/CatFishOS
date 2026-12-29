/*
 * gfx.c - RGB565 + A4 2D rendering primitives for CatFishOS.
 */

#include "gfx.h"

#include <stddef.h>

static void dirty_rows(const struct gfx_ctx *ctx, int16_t y0, int16_t y1) {
    if (ctx != NULL && ctx->track_dirty && ctx->dirty_cb != NULL && y0 < y1) {
        ctx->dirty_cb((uint16_t)y0, (uint16_t)y1);
    }
}

static int clip_rect(const struct gfx_ctx *ctx, int16_t *x, int16_t *y,
                     int16_t *w, int16_t *h, int16_t *sx0, int16_t *sy0) {
    if (ctx == NULL || ctx->fb == NULL || *w <= 0 || *h <= 0) {
        return 0;
    }
    int32_t x0 = *x;
    int32_t y0 = *y;
    int32_t x1 = x0 + *w;
    int32_t y1 = y0 + *h;
    int32_t dx = 0;
    int32_t dy = 0;

    if (x0 < ctx->cx0) {
        dx = ctx->cx0 - x0;
        x0 = ctx->cx0;
    }
    if (y0 < ctx->cy0) {
        dy = ctx->cy0 - y0;
        y0 = ctx->cy0;
    }
    if (x1 > ctx->cx1) {
        x1 = ctx->cx1;
    }
    if (y1 > ctx->cy1) {
        y1 = ctx->cy1;
    }
    if (x0 >= x1 || y0 >= y1) {
        return 0;
    }
    *x = (int16_t)x0;
    *y = (int16_t)y0;
    *w = (int16_t)(x1 - x0);
    *h = (int16_t)(y1 - y0);
    if (sx0 != NULL) {
        *sx0 = (int16_t)dx;
    }
    if (sy0 != NULL) {
        *sy0 = (int16_t)dy;
    }
    return 1;
}

static inline uint16_t lerp_rgb565_t8(uint16_t c0, uint16_t c1, uint32_t t8) {
    if (t8 == 0U) {
        return c0;
    }
    if (t8 >= 256U) {
        return c1;
    }
    uint32_t it = 256U - t8;
    uint32_t r0 = (c0 >> 11) & 0x1FU, g0 = (c0 >> 5) & 0x3FU, b0 = c0 & 0x1FU;
    uint32_t r1 = (c1 >> 11) & 0x1FU, g1 = (c1 >> 5) & 0x3FU, b1 = c1 & 0x1FU;
    uint32_t r = (r0 * it + r1 * t8) >> 8;
    uint32_t g = (g0 * it + g1 * t8) >> 8;
    uint32_t b = (b0 * it + b1 * t8) >> 8;
    return (uint16_t)((r << 11) | (g << 5) | b);
}

static inline void fill_span565(uint16_t *dst, int16_t w, uint16_t color) {
    int16_t col = 0;
    if ((((uintptr_t)dst) & 2U) != 0U && col < w) {
        dst[col++] = color;
    }
    uint32_t c32 = ((uint32_t)color << 16) | color;
    while (col + 1 < w) {
        *(uint32_t *)(void *)(dst + col) = c32;
        col = (int16_t)(col + 2);
    }
    if (col < w) {
        dst[col] = color;
    }
}

void gfx_init(struct gfx_ctx *ctx, uint16_t *fb, uint16_t w, uint16_t h, int track_dirty) {
    if (ctx == NULL) {
        return;
    }
    ctx->fb = fb;
    ctx->w = (int16_t)w;
    ctx->h = (int16_t)h;
    ctx->track_dirty = track_dirty ? 1U : 0U;
    ctx->dirty_cb = NULL;
    gfx_reset_clip(ctx);
}

void gfx_set_dirty_cb(struct gfx_ctx *ctx, gfx_dirty_cb_t cb) {
    if (ctx != NULL) {
        ctx->dirty_cb = cb;
    }
}

void gfx_set_clip(struct gfx_ctx *ctx, int16_t x0, int16_t y0, int16_t x1, int16_t y1) {
    if (ctx == NULL) {
        return;
    }
    ctx->cx0 = (x0 < 0) ? 0 : x0;
    ctx->cy0 = (y0 < 0) ? 0 : y0;
    ctx->cx1 = (x1 > ctx->w) ? ctx->w : x1;
    ctx->cy1 = (y1 > ctx->h) ? ctx->h : y1;
}

void gfx_reset_clip(struct gfx_ctx *ctx) {
    if (ctx == NULL) {
        return;
    }
    ctx->cx0 = 0;
    ctx->cy0 = 0;
    ctx->cx1 = ctx->w;
    ctx->cy1 = ctx->h;
}

void gfx_fill_rect(struct gfx_ctx *ctx, int16_t x, int16_t y, int16_t w, int16_t h, uint16_t color) {
    if (!clip_rect(ctx, &x, &y, &w, &h, NULL, NULL)) {
        return;
    }
    for (int16_t row = 0; row < h; row++) {
        uint16_t *dst = ctx->fb + ((int32_t)(y + row) * ctx->w) + x;
        fill_span565(dst, w, color);
    }
    dirty_rows(ctx, y, (int16_t)(y + h));
}

void gfx_fill_rect_a4(struct gfx_ctx *ctx, int16_t x, int16_t y, int16_t w, int16_t h,
                      uint16_t color, uint8_t a4) {
    if (a4 == 0U) {
        return;
    }
    if (a4 >= 15U) {
        gfx_fill_rect(ctx, x, y, w, h, color);
        return;
    }
    if (!clip_rect(ctx, &x, &y, &w, &h, NULL, NULL)) {
        return;
    }
    uint32_t a = (uint32_t)a4 + ((uint32_t)a4 >> 3);
    uint32_t ia = 16U - a;
    uint32_t s_rb = (uint32_t)(color & 0xF81FU) * a;
    uint32_t s_g  = (uint32_t)(color & 0x07E0U) * a;
    for (int16_t row = 0; row < h; row++) {
        uint16_t *dst = ctx->fb + ((int32_t)(y + row) * ctx->w) + x;
        for (int16_t col = 0; col < w; col++) {
            uint16_t d = dst[col];
            uint32_t rb = ((s_rb + (uint32_t)(d & 0xF81FU) * ia) >> 4) & 0xF81FU;
            uint32_t g  = ((s_g  + (uint32_t)(d & 0x07E0U) * ia) >> 4) & 0x07E0U;
            dst[col] = (uint16_t)(rb | g);
        }
    }
    dirty_rows(ctx, y, (int16_t)(y + h));
}

void gfx_fill_grad_v(struct gfx_ctx *ctx, int16_t x, int16_t y, int16_t w, int16_t h,
                     uint16_t top_color, uint16_t bot_color) {
    int16_t orig_h = h;
    int16_t sy0 = 0;
    if (!clip_rect(ctx, &x, &y, &w, &h, NULL, &sy0)) {
        return;
    }
    uint32_t den = (orig_h > 1) ? (uint32_t)(orig_h - 1) : 1U;
    uint32_t inv_q16 = (256U << 16) / den;
    for (int16_t row = 0; row < h; row++) {
        uint32_t t8 = ((uint32_t)(sy0 + row) * inv_q16 + 0x8000U) >> 16;
        uint16_t c = lerp_rgb565_t8(top_color, bot_color, t8);
        uint16_t *dst = ctx->fb + ((int32_t)(y + row) * ctx->w) + x;
        fill_span565(dst, w, c);
    }
    dirty_rows(ctx, y, (int16_t)(y + h));
}

void gfx_fill_grad_v_a4(struct gfx_ctx *ctx, int16_t x, int16_t y, int16_t w, int16_t h,
                        uint16_t color, uint8_t top_a4, uint8_t bot_a4) {
    int16_t orig_h = h;
    int16_t sy0 = 0;
    if (!clip_rect(ctx, &x, &y, &w, &h, NULL, &sy0)) {
        return;
    }
    uint32_t den = (orig_h > 1) ? (uint32_t)(orig_h - 1) : 1U;
    uint32_t inv_q16 = (256U << 16) / den;
    for (int16_t row = 0; row < h; row++) {
        uint32_t t8 = ((uint32_t)(sy0 + row) * inv_q16 + 0x8000U) >> 16;
        if (t8 > 256U) {
            t8 = 256U;
        }
        uint32_t a = ((uint32_t)top_a4 * (256U - t8) + (uint32_t)bot_a4 * t8 + 128U) >> 8;
        if (a > 0U) {
            uint16_t *dst = ctx->fb + ((int32_t)(y + row) * ctx->w) + x;
            for (int16_t col = 0; col < w; col++) {
                dst[col] = gfx_blend565_a4(dst[col], color, (uint8_t)a);
            }
        }
    }
    dirty_rows(ctx, y, (int16_t)(y + h));
}

static int16_t isqrt_i32(int32_t v) {
    if (v <= 0) {
        return 0;
    }
    uint32_t x = (uint32_t)v;
    uint32_t r = 0U;
    uint32_t bit = 1U << 14;
    while (bit > x) {
        bit >>= 2;
    }
    while (bit != 0U) {
        if (x >= r + bit) {
            x -= r + bit;
            r = (r >> 1) + bit;
        } else {
            r >>= 1;
        }
        bit >>= 2;
    }
    return (int16_t)r;
}

static int16_t round_inset(int16_t dy, int16_t r) {
    /* Return horizontal inset for a corner row at distance dy from inner edge. */
    int32_t rem = (int32_t)r * (int32_t)r - (int32_t)dy * (int32_t)dy;
    return (int16_t)(r - isqrt_i32(rem));
}

static void put_px(struct gfx_ctx *ctx, int16_t x, int16_t y, uint16_t color) {
    if (x >= ctx->cx0 && x < ctx->cx1 && y >= ctx->cy0 && y < ctx->cy1) {
        ctx->fb[(int32_t)y * ctx->w + x] = color;
    }
}

static void fill_clipped_hspan(struct gfx_ctx *ctx, int16_t x, int16_t y,
                               int16_t w, uint16_t color) {
    if (w <= 0 || y < ctx->cy0 || y >= ctx->cy1) {
        return;
    }
    int32_t x0 = x;
    int32_t x1 = (int32_t)x + w;
    if (x0 < ctx->cx0) {
        x0 = ctx->cx0;
    }
    if (x1 > ctx->cx1) {
        x1 = ctx->cx1;
    }
    if (x0 >= x1) {
        return;
    }
    uint16_t *dst = ctx->fb + ((int32_t)y * ctx->w) + x0;
    fill_span565(dst, (int16_t)(x1 - x0), color);
}

void gfx_fill_round_rect(struct gfx_ctx *ctx, int16_t x, int16_t y, int16_t w, int16_t h,
                         int16_t r, uint16_t color, uint8_t a4) {
    if (ctx == NULL || ctx->fb == NULL || w <= 0 || h <= 0 || a4 == 0U) {
        return;
    }
    if (r <= 1) {
        gfx_fill_rect_a4(ctx, x, y, w, h, color, a4);
        return;
    }
    if (r * 2 > w) {
        r = (int16_t)(w / 2);
    }
    if (r * 2 > h) {
        r = (int16_t)(h / 2);
    }
    int32_t ry0 = (y < ctx->cy0) ? ctx->cy0 : y;
    int32_t ry1 = ((int32_t)y + h > ctx->cy1) ? ctx->cy1 : ((int32_t)y + h);
    if (ry0 >= ry1) {
        return;
    }

    int opaque = (a4 >= 15U);
    uint32_t a = (uint32_t)a4 + ((uint32_t)a4 >> 3);
    uint32_t ia = 16U - a;
    uint32_t s_rb = (uint32_t)(color & 0xF81FU) * a;
    uint32_t s_g  = (uint32_t)(color & 0x07E0U) * a;

    for (int32_t ay = ry0; ay < ry1; ay++) {
        int16_t row = (int16_t)(ay - y);
        int16_t inset = 0;
        if (row < r) {
            inset = round_inset((int16_t)(r - 1 - row), r);
        } else if (row >= h - r) {
            inset = round_inset((int16_t)(row - (h - r)), r);
        }
        int32_t sx0 = (int32_t)x + inset;
        int32_t sx1 = (int32_t)x + w - inset;
        if (sx0 < ctx->cx0) {
            sx0 = ctx->cx0;
        }
        if (sx1 > ctx->cx1) {
            sx1 = ctx->cx1;
        }
        if (sx0 >= sx1) {
            continue;
        }
        uint16_t *dst = ctx->fb + (ay * ctx->w) + sx0;
        int16_t sw = (int16_t)(sx1 - sx0);
        if (opaque) {
            fill_span565(dst, sw, color);
        } else {
            for (int16_t col = 0; col < sw; col++) {
                uint16_t d = dst[col];
                uint32_t rb = ((s_rb + (uint32_t)(d & 0xF81FU) * ia) >> 4) & 0xF81FU;
                uint32_t g  = ((s_g  + (uint32_t)(d & 0x07E0U) * ia) >> 4) & 0x07E0U;
                dst[col] = (uint16_t)(rb | g);
            }
        }
    }
    dirty_rows(ctx, (int16_t)ry0, (int16_t)ry1);
}

void gfx_round_rect_outline(struct gfx_ctx *ctx, int16_t x, int16_t y, int16_t w, int16_t h,
                            int16_t r, uint16_t color) {
    if (ctx == NULL || ctx->fb == NULL || w <= 0 || h <= 0) {
        return;
    }
    if (r <= 1) {
        gfx_rect_outline(ctx, x, y, w, h, color);
        return;
    }
    if (r * 2 > w) {
        r = (int16_t)(w / 2);
    }
    if (r * 2 > h) {
        r = (int16_t)(h / 2);
    }
    int32_t ry0 = (y < ctx->cy0) ? ctx->cy0 : y;
    int32_t ry1 = ((int32_t)y + h > ctx->cy1) ? ctx->cy1 : ((int32_t)y + h);
    if (ry0 >= ry1) {
        return;
    }
    for (int32_t ay = ry0; ay < ry1; ay++) {
        int16_t row = (int16_t)(ay - y);
        int16_t ry = (int16_t)ay;
        if (row >= r && row < h - r) {
            put_px(ctx, x, ry, color);
            put_px(ctx, (int16_t)(x + w - 1), ry, color);
            continue;
        }
        int16_t dy = (row < r) ? (int16_t)(r - 1 - row) : (int16_t)(row - (h - r));
        int16_t in = round_inset(dy, r);
        if (row == 0 || row == h - 1) {
            int16_t sw = (int16_t)(w - 2 * in);
            fill_clipped_hspan(ctx, (int16_t)(x + in), ry, sw, color);
        } else {
            int16_t next_in = round_inset((int16_t)(dy + 1), r);
            int16_t span = (next_in > in) ? (int16_t)(next_in - in) : 1;
            fill_clipped_hspan(ctx, (int16_t)(x + in), ry, span, color);
            fill_clipped_hspan(ctx, (int16_t)(x + w - in - span), ry, span, color);
        }
    }
    dirty_rows(ctx, (int16_t)ry0, (int16_t)ry1);
}

void gfx_rect_outline(struct gfx_ctx *ctx, int16_t x, int16_t y, int16_t w, int16_t h, uint16_t color) {
    if (w <= 0 || h <= 0) {
        return;
    }
    gfx_fill_rect(ctx, x, y, w, 1, color);
    gfx_fill_rect(ctx, x, (int16_t)(y + h - 1), w, 1, color);
    if (h > 2) {
        gfx_fill_rect(ctx, x, (int16_t)(y + 1), 1, (int16_t)(h - 2), color);
        gfx_fill_rect(ctx, (int16_t)(x + w - 1), (int16_t)(y + 1), 1, (int16_t)(h - 2), color);
    }
}

void gfx_draw_line(struct gfx_ctx *ctx, int16_t x0, int16_t y0, int16_t x1, int16_t y1,
                   uint16_t color, int thick) {
    if (ctx == NULL || ctx->fb == NULL) {
        return;
    }
    int32_t dx = (x1 >= x0) ? (x1 - x0) : (x0 - x1);
    int32_t sx = (x0 < x1) ? 1 : -1;
    int32_t dy = -((y1 >= y0) ? (y1 - y0) : (y0 - y1));
    int32_t sy = (y0 < y1) ? 1 : -1;
    int32_t err = dx + dy;
    int16_t ymin = (y0 < y1) ? y0 : y1;
    int16_t ymax = (y0 > y1) ? y0 : y1;

    for (;;) {
        put_px(ctx, x0, y0, color);
        if (thick > 1) {
            put_px(ctx, (int16_t)(x0 + 1), y0, color);
            put_px(ctx, x0, (int16_t)(y0 + 1), color);
        }
        if (x0 == x1 && y0 == y1) {
            break;
        }
        int32_t e2 = 2 * err;
        if (e2 >= dy) {
            err += dy;
            x0 = (int16_t)(x0 + sx);
        }
        if (e2 <= dx) {
            err += dx;
            y0 = (int16_t)(y0 + sy);
        }
    }
    int16_t d0 = (ymin - 1 < ctx->cy0) ? ctx->cy0 : (int16_t)(ymin - 1);
    int16_t d1 = (ymax + 2 > ctx->cy1) ? ctx->cy1 : (int16_t)(ymax + 2);
    dirty_rows(ctx, d0, d1);
}

void gfx_fill_circle_soft(struct gfx_ctx *ctx, int16_t cx, int16_t cy, int16_t r,
                          uint16_t color, uint8_t peak_a4) {
    if (r <= 0 || peak_a4 == 0U) {
        return;
    }
    int16_t x = (int16_t)(cx - r);
    int16_t y = (int16_t)(cy - r);
    int16_t w = (int16_t)(2 * r + 1);
    int16_t h = (int16_t)(2 * r + 1);
    int16_t sx0 = 0, sy0 = 0;
    if (!clip_rect(ctx, &x, &y, &w, &h, &sx0, &sy0)) {
        return;
    }
    uint32_t r2 = (uint32_t)r * (uint32_t)r;
    uint32_t inv_r2_q16 = ((uint32_t)peak_a4 << 16) / r2;
    for (int16_t row = 0; row < h; row++) {
        int32_t dy = (int32_t)(y + row) - cy;
        uint32_t dy2 = (uint32_t)(dy * dy);
        if (dy2 >= r2) {
            continue;
        }
        uint16_t *dst = ctx->fb + ((int32_t)(y + row) * ctx->w) + x;
        for (int16_t col = 0; col < w; col++) {
            int32_t dx = (int32_t)(x + col) - cx;
            uint32_t d2 = (uint32_t)(dx * dx) + dy2;
            if (d2 < r2) {
                /* Quadratic falloff using hoisted reciprocal (0 divs inside loop). */
                uint32_t a = ((r2 - d2) * inv_r2_q16 + 0x8000U) >> 16;
                if (a > peak_a4) {
                    a = peak_a4;
                }
                if (a > 0U) {
                    dst[col] = gfx_blend565_a4(dst[col], color, (uint8_t)a);
                }
            }
        }
    }
    dirty_rows(ctx, y, (int16_t)(y + h));
}

void gfx_fill_circle(struct gfx_ctx *ctx, int16_t cx, int16_t cy, int16_t r, uint16_t color) {
    if (r <= 0) {
        return;
    }
    int16_t x = (int16_t)(cx - r);
    int16_t y = (int16_t)(cy - r);
    int16_t w = (int16_t)(2 * r + 1);
    int16_t h = (int16_t)(2 * r + 1);
    if (!clip_rect(ctx, &x, &y, &w, &h, NULL, NULL)) {
        return;
    }
    int32_t r2 = (int32_t)r * (int32_t)r;
    for (int16_t row = 0; row < h; row++) {
        int32_t dy = (int32_t)(y + row) - cy;
        int16_t half = isqrt_i32(r2 - dy * dy);
        int32_t x0 = (int32_t)cx - half;
        int32_t x1 = (int32_t)cx + half + 1;
        if (x0 < x) x0 = x;
        if (x1 > x + w) x1 = x + w;
        if (x1 > x0) {
            uint16_t *dst = ctx->fb + ((int32_t)(y + row) * ctx->w) + x0;
            fill_span565(dst, (int16_t)(x1 - x0), color);
        }
    }
    dirty_rows(ctx, y, (int16_t)(y + h));
}

void gfx_copy_rows(struct gfx_ctx *ctx, const uint16_t *src_fb, int16_t y0, int16_t y1) {
    if (ctx == NULL || ctx->fb == NULL || src_fb == NULL) {
        return;
    }
    if (y0 < ctx->cy0) {
        y0 = ctx->cy0;
    }
    if (y1 > ctx->cy1) {
        y1 = ctx->cy1;
    }
    if (y0 >= y1) {
        return;
    }
    uint32_t off = (uint32_t)y0 * (uint32_t)ctx->w;
    uint32_t words = ((uint32_t)(y1 - y0) * (uint32_t)ctx->w) >> 1;
    const uint32_t *s32 = (const uint32_t *)(const void *)(src_fb + off);
    uint32_t *d32 = (uint32_t *)(void *)(ctx->fb + off);
    for (uint32_t i = 0U; i < words; i++) {
        d32[i] = s32[i];
    }
    dirty_rows(ctx, y0, y1);
}

static void blit_a4_buf(struct gfx_ctx *ctx, int16_t x, int16_t y,
                        uint16_t iw, uint16_t ih, const uint8_t *a4_packed,
                        uint16_t fg_color) {
    int16_t w = (int16_t)iw;
    int16_t h = (int16_t)ih;
    int16_t sx0 = 0, sy0 = 0;
    if (!clip_rect(ctx, &x, &y, &w, &h, &sx0, &sy0) || a4_packed == NULL) {
        return;
    }
    for (int16_t row = 0; row < h; row++) {
        uint16_t *dst = ctx->fb + ((int32_t)(y + row) * ctx->w) + x;
        uint32_t src_row = (uint32_t)(sy0 + row) * iw + (uint32_t)sx0;
        for (int16_t col = 0; col < w; col++) {
            uint32_t idx = src_row + (uint32_t)col;
            uint8_t b = a4_packed[idx >> 1];
            uint8_t a4 = ((idx & 1U) == 0U) ? (b & 0x0FU) : ((b >> 4) & 0x0FU);
            if (a4 != 0U) {
                dst[col] = gfx_blend565_a4(dst[col], fg_color, a4);
            }
        }
    }
    dirty_rows(ctx, y, (int16_t)(y + h));
}

void gfx_blit_a4(struct gfx_ctx *ctx, int16_t x, int16_t y,
                 const struct gfx_icon_a4 *icon, uint16_t color) {
    if (icon == NULL) {
        return;
    }
    blit_a4_buf(ctx, x, y, icon->w, icon->h, icon->a4, color);
}

static inline uint16_t gray4_to_rgb565(uint8_t l4) {
    static const uint16_t k_g565[16] = {
        0x0000U, 0x1082U, 0x2104U, 0x3186U, 0x4228U, 0x52AAU, 0x632CU, 0x73AEU,
        0x8C51U, 0x9CD3U, 0xAD55U, 0xBDD7U, 0xCE79U, 0xDEFBU, 0xEF7DU, 0xFFFFU
    };
    return k_g565[l4 & 0x0FU];
}

void gfx_blit_la4(struct gfx_ctx *ctx, int16_t x, int16_t y,
                  const struct gfx_icon_la4 *icon) {
    if (icon == NULL || icon->la4 == NULL) {
        return;
    }
    int16_t w = (int16_t)icon->w;
    int16_t h = (int16_t)icon->h;
    int16_t sx0 = 0, sy0 = 0;
    if (!clip_rect(ctx, &x, &y, &w, &h, &sx0, &sy0)) {
        return;
    }
    for (int16_t row = 0; row < h; row++) {
        uint16_t *dst = ctx->fb + ((int32_t)(y + row) * ctx->w) + x;
        const uint8_t *src = icon->la4 + ((uint32_t)(sy0 + row) * icon->w) + (uint32_t)sx0;
        for (int16_t col = 0; col < w; col++) {
            uint8_t la = src[col];
            uint8_t a4 = (uint8_t)(la >> 4);
            if (a4 != 0U) {
                dst[col] = gfx_blend565_a4(dst[col], gray4_to_rgb565(la), a4);
            }
        }
    }
    dirty_rows(ctx, y, (int16_t)(y + h));
}

void gfx_blit_la4_scaled(struct gfx_ctx *ctx, int16_t dx, int16_t dy,
                         int16_t dw, int16_t dh, const struct gfx_icon_la4 *icon) {
    if (ctx == NULL || ctx->fb == NULL || icon == NULL || icon->la4 == NULL ||
        dw <= 0 || dh <= 0) {
        return;
    }
    int16_t orig_w = dw;
    int16_t orig_h = dh;
    int16_t sx0 = 0, sy0 = 0;
    if (!clip_rect(ctx, &dx, &dy, &dw, &dh, &sx0, &sy0)) {
        return;
    }
    uint32_t step_x = ((uint32_t)icon->w << 8) / (uint32_t)orig_w;
    uint32_t step_y = ((uint32_t)icon->h << 8) / (uint32_t)orig_h;
    int16_t iw = (int16_t)icon->w;
    int16_t ih = (int16_t)icon->h;
    for (int16_t row = 0; row < dh; row++) {
        uint32_t uy = (uint32_t)(sy0 + row) * step_y;
        int16_t r0 = (int16_t)(uy >> 8);
        int16_t fy = (int16_t)(uy & 0xFFU);
        int16_t r1 = (r0 + 1 < ih) ? (int16_t)(r0 + 1) : r0;
        const uint8_t *sr0 = icon->la4 + (int32_t)r0 * iw;
        const uint8_t *sr1 = icon->la4 + (int32_t)r1 * iw;
        uint16_t *dst = ctx->fb + ((int32_t)(dy + row) * ctx->w) + dx;
        uint32_t ux = (uint32_t)sx0 * step_x;
        for (int16_t col = 0; col < dw; col++) {
            int16_t c0 = (int16_t)(ux >> 8);
            int16_t fx = (int16_t)(ux & 0xFFU);
            int16_t c1 = (c0 + 1 < iw) ? (int16_t)(c0 + 1) : c0;
            uint8_t p00 = sr0[c0], p10 = sr0[c1], p01 = sr1[c0], p11 = sr1[c1];
            uint32_t a0 = ((uint32_t)(p00 >> 4) * (256U - (uint32_t)fx) + (uint32_t)(p10 >> 4) * (uint32_t)fx) >> 8;
            uint32_t a1 = ((uint32_t)(p01 >> 4) * (256U - (uint32_t)fx) + (uint32_t)(p11 >> 4) * (uint32_t)fx) >> 8;
            uint8_t a4 = (uint8_t)((a0 * (256U - (uint32_t)fy) + a1 * (uint32_t)fy + 128U) >> 8);
            if (a4 != 0U) {
                uint32_t l0 = ((uint32_t)(p00 & 0x0FU) * (256U - (uint32_t)fx) + (uint32_t)(p10 & 0x0FU) * (uint32_t)fx) >> 8;
                uint32_t l1 = ((uint32_t)(p01 & 0x0FU) * (256U - (uint32_t)fx) + (uint32_t)(p11 & 0x0FU) * (uint32_t)fx) >> 8;
                uint8_t l4 = (uint8_t)((l0 * (256U - (uint32_t)fy) + l1 * (uint32_t)fy + 128U) >> 8);
                dst[col] = gfx_blend565_a4(dst[col], gray4_to_rgb565(l4), a4);
            }
            ux += step_x;
        }
    }
    dirty_rows(ctx, dy, (int16_t)(dy + dh));
}

void gfx_blit_la4_rot_q8(struct gfx_ctx *ctx, int16_t cx, int16_t cy,
                         int16_t vx_q8, int16_t vy_q8, uint16_t inv_scale_q8,
                         const struct gfx_icon_la4 *icon) {
    if (ctx == NULL || ctx->fb == NULL || icon == NULL || icon->la4 == NULL) {
        return;
    }
    /* Map clockwise unit vector (vx, vy) with source pivot (px, py) and
     * inv_scale_q8 (256 = 1:1, >256 = shrink destination). */
    int32_t rx = ((int32_t)(-vy_q8) * (int32_t)inv_scale_q8) >> 8;
    int32_t ry = ((int32_t)(vx_q8) * (int32_t)inv_scale_q8) >> 8;
    int32_t ux = -ry;
    int32_t uy = rx;
    int32_t iw = (int32_t)icon->w;
    int32_t ih = (int32_t)icon->h;
    int32_t bound = (ih > iw) ? ih : iw;
    if (inv_scale_q8 > 0U && inv_scale_q8 < 256U) {
        bound = (bound * 256) / (int32_t)inv_scale_q8;
    } else if (inv_scale_q8 > 256U) {
        bound = (bound * 256 + (int32_t)inv_scale_q8 - 1) / (int32_t)inv_scale_q8;
    }
    bound += 2;
    int16_t x0 = (int16_t)(cx - bound);
    int16_t x1 = (int16_t)(cx + bound);
    int16_t y0 = (int16_t)(cy - bound);
    int16_t y1 = (int16_t)(cy + bound);
    if (x0 < ctx->cx0) { x0 = ctx->cx0; }
    if (x1 > ctx->cx1) { x1 = ctx->cx1; }
    if (y0 < ctx->cy0) { y0 = ctx->cy0; }
    if (y1 > ctx->cy1) { y1 = ctx->cy1; }
    if (x0 >= x1 || y0 >= y1) {
        return;
    }
    int32_t pxs = (int32_t)icon->pivot_x << 8;
    int32_t pys = (int32_t)icon->pivot_y << 8;
    for (int16_t y = y0; y < y1; y++) {
        int32_t dy = (int32_t)(y - cy);
        int32_t dx0 = (int32_t)(x0 - cx);
        int32_t su = pxs + dx0 * rx + dy * ry;
        int32_t sv = pys + dx0 * ux + dy * uy;
        uint16_t *dst = ctx->fb + ((int32_t)y * ctx->w) + x0;
        int16_t span = (int16_t)(x1 - x0);
        for (int16_t c = 0; c < span; c++) {
            int32_t sxi = su >> 8;
            int32_t syi = sv >> 8;
            if (sxi >= 0 && syi >= 0 && sxi < iw - 1 && syi < ih - 1) {
                uint32_t fx = (uint32_t)(su & 0xFF);
                uint32_t fy = (uint32_t)(sv & 0xFF);
                const uint8_t *sr0 = icon->la4 + syi * iw + sxi;
                const uint8_t *sr1 = sr0 + iw;
                uint8_t p00 = sr0[0], p10 = sr0[1], p01 = sr1[0], p11 = sr1[1];
                uint32_t a0 = ((uint32_t)(p00 >> 4) * (256U - fx) + (uint32_t)(p10 >> 4) * fx) >> 8;
                uint32_t a1 = ((uint32_t)(p01 >> 4) * (256U - fx) + (uint32_t)(p11 >> 4) * fx) >> 8;
                uint8_t a4 = (uint8_t)((a0 * (256U - fy) + a1 * fy + 128U) >> 8);
                if (a4 != 0U) {
                    uint32_t l0 = ((uint32_t)(p00 & 0x0FU) * (256U - fx) + (uint32_t)(p10 & 0x0FU) * fx) >> 8;
                    uint32_t l1 = ((uint32_t)(p01 & 0x0FU) * (256U - fx) + (uint32_t)(p11 & 0x0FU) * fx) >> 8;
                    uint8_t l4 = (uint8_t)((l0 * (256U - fy) + l1 * fy + 128U) >> 8);
                    dst[c] = gfx_blend565_a4(dst[c], gray4_to_rgb565(l4), a4);
                }
            }
            su += rx;
            sv += ux;
        }
    }
    dirty_rows(ctx, y0, y1);
}

void gfx_blit_rgb565(struct gfx_ctx *ctx, int16_t x, int16_t y,
                     uint16_t iw, uint16_t ih, const uint16_t *rgb565) {
    if (rgb565 == NULL) {
        return;
    }
    int16_t w = (int16_t)iw;
    int16_t h = (int16_t)ih;
    int16_t sx0 = 0, sy0 = 0;
    if (!clip_rect(ctx, &x, &y, &w, &h, &sx0, &sy0)) {
        return;
    }
    for (int16_t row = 0; row < h; row++) {
        uint16_t *dst = ctx->fb + ((int32_t)(y + row) * ctx->w) + x;
        const uint16_t *src = rgb565 + ((uint32_t)(sy0 + row) * iw) + (uint32_t)sx0;
        int16_t rem = w;
        if (rem >= 2 && ((((uintptr_t)dst) | ((uintptr_t)src)) & 3U) == 0U) {
            uint32_t *d32 = (uint32_t *)dst;
            const uint32_t *s32 = (const uint32_t *)src;
            while (rem >= 2) {
                *d32++ = *s32++;
                rem -= 2;
            }
            dst = (uint16_t *)d32;
            src = (const uint16_t *)s32;
        }
        while (rem-- > 0) {
            *dst++ = *src++;
        }
    }
    dirty_rows(ctx, y, (int16_t)(y + h));
}

void gfx_blit_rgb565_a4(struct gfx_ctx *ctx, int16_t x, int16_t y,
                        const struct gfx_icon_rgb565 *icon) {
    if (icon == NULL || icon->rgb565 == NULL || icon->a4 == NULL) {
        return;
    }
    int16_t w = (int16_t)icon->w;
    int16_t h = (int16_t)icon->h;
    int16_t sx0 = 0, sy0 = 0;
    if (!clip_rect(ctx, &x, &y, &w, &h, &sx0, &sy0)) {
        return;
    }
    for (int16_t row = 0; row < h; row++) {
        uint16_t *dst = ctx->fb + ((int32_t)(y + row) * ctx->w) + x;
        uint32_t src_row = (uint32_t)(sy0 + row) * icon->w + (uint32_t)sx0;
        for (int16_t col = 0; col < w; col++) {
            uint32_t idx = src_row + (uint32_t)col;
            uint8_t b = icon->a4[idx >> 1];
            uint8_t a4 = ((idx & 1U) == 0U) ? (b & 0x0FU) : ((b >> 4) & 0x0FU);
            if (a4 != 0U) {
                dst[col] = gfx_blend565_a4(dst[col], icon->rgb565[idx], a4);
            }
        }
    }
    dirty_rows(ctx, y, (int16_t)(y + h));
}

void gfx_blit_rgb565_a4_half(struct gfx_ctx *ctx, int16_t x, int16_t y,
                             const struct gfx_icon_rgb565 *icon) {
    if (icon == NULL || icon->rgb565 == NULL || icon->a4 == NULL ||
        icon->w < 2U || icon->h < 2U) {
        return;
    }
    int16_t w = (int16_t)(icon->w >> 1);
    int16_t h = (int16_t)(icon->h >> 1);
    int16_t sx0 = 0, sy0 = 0;
    if (!clip_rect(ctx, &x, &y, &w, &h, &sx0, &sy0)) {
        return;
    }
    for (int16_t row = 0; row < h; row++) {
        uint16_t *dst = ctx->fb + ((int32_t)(y + row) * ctx->w) + x;
        uint32_t src_y = (uint32_t)(sy0 + row) << 1;
        for (int16_t col = 0; col < w; col++) {
            uint32_t src_x = (uint32_t)(sx0 + col) << 1;
            uint32_t i00 = src_y * icon->w + src_x;
            uint32_t i01 = i00 + 1U;
            uint32_t i10 = i00 + icon->w;
            uint32_t i11 = i10 + 1U;

            uint8_t a00 = ((i00 & 1U) == 0U) ? (icon->a4[i00 >> 1] & 0x0FU)
                                             : ((icon->a4[i00 >> 1] >> 4) & 0x0FU);
            uint8_t a01 = ((i01 & 1U) == 0U) ? (icon->a4[i01 >> 1] & 0x0FU)
                                             : ((icon->a4[i01 >> 1] >> 4) & 0x0FU);
            uint8_t a10 = ((i10 & 1U) == 0U) ? (icon->a4[i10 >> 1] & 0x0FU)
                                             : ((icon->a4[i10 >> 1] >> 4) & 0x0FU);
            uint8_t a11 = ((i11 & 1U) == 0U) ? (icon->a4[i11 >> 1] & 0x0FU)
                                             : ((icon->a4[i11 >> 1] >> 4) & 0x0FU);
            uint8_t a4 = (uint8_t)(((uint32_t)a00 + a01 + a10 + a11 + 2U) >> 2);
            if (a4 == 0U) {
                continue;
            }
            uint32_t c00 = icon->rgb565[i00];
            uint32_t c01 = icon->rgb565[i01];
            uint32_t c10 = icon->rgb565[i10];
            uint32_t c11 = icon->rgb565[i11];
            uint32_t r = (((c00 >> 11) & 0x1FU) + ((c01 >> 11) & 0x1FU) +
                          ((c10 >> 11) & 0x1FU) + ((c11 >> 11) & 0x1FU) + 2U) >> 2;
            uint32_t g = (((c00 >> 5) & 0x3FU) + ((c01 >> 5) & 0x3FU) +
                          ((c10 >> 5) & 0x3FU) + ((c11 >> 5) & 0x3FU) + 2U) >> 2;
            uint32_t b = ((c00 & 0x1FU) + (c01 & 0x1FU) +
                          (c10 & 0x1FU) + (c11 & 0x1FU) + 2U) >> 2;
            uint16_t avg = (uint16_t)((r << 11) | (g << 5) | b);
            dst[col] = gfx_blend565_a4(dst[col], avg, a4);
        }
    }
    dirty_rows(ctx, y, (int16_t)(y + h));
}

void gfx_blit_rgb565_scaled(struct gfx_ctx *ctx, int16_t dx, int16_t dy,
                            int16_t dw, int16_t dh, int16_t corner_r,
                            const uint16_t *src, int16_t src_stride,
                            int16_t sw, int16_t sh, uint8_t a4) {
    if (ctx == NULL || ctx->fb == NULL || src == NULL ||
        dw <= 0 || dh <= 0 || sw <= 0 || sh <= 0 || a4 == 0U) {
        return;
    }
    if (corner_r * 2 > dw) {
        corner_r = (int16_t)(dw / 2);
    }
    if (corner_r * 2 > dh) {
        corner_r = (int16_t)(dh / 2);
    }
    int32_t ry0 = (dy < ctx->cy0) ? ctx->cy0 : dy;
    int32_t ry1 = ((int32_t)dy + dh > ctx->cy1) ? ctx->cy1 : ((int32_t)dy + dh);
    if (ry0 >= ry1) {
        return;
    }

    uint32_t step_x = ((uint32_t)sw << 16) / (uint32_t)dw;
    uint32_t step_y = ((uint32_t)sh << 16) / (uint32_t)dh;
    int opaque = (a4 >= 15U);

    for (int32_t ay = ry0; ay < ry1; ay++) {
        int16_t row = (int16_t)(ay - dy);
        int16_t inset = 0;
        if (corner_r > 1) {
            if (row < corner_r) {
                inset = round_inset((int16_t)(corner_r - 1 - row), corner_r);
            } else if (row >= dh - corner_r) {
                inset = round_inset((int16_t)(row - (dh - corner_r)), corner_r);
            }
        }
        int32_t sx0 = (int32_t)dx + inset;
        int32_t sx1 = (int32_t)dx + dw - inset;
        if (sx0 < ctx->cx0) {
            sx0 = ctx->cx0;
        }
        if (sx1 > ctx->cx1) {
            sx1 = ctx->cx1;
        }
        if (sx0 >= sx1) {
            continue;
        }
        int16_t sy = (int16_t)(((uint32_t)row * step_y) >> 16);
        if (sy >= sh) {
            sy = (int16_t)(sh - 1);
        }
        const uint16_t *srow = src + (int32_t)sy * src_stride;
        uint16_t *dst = ctx->fb + ay * ctx->w + sx0;
        uint32_t ux_q16 = (uint32_t)(sx0 - dx) * step_x;
        int16_t span = (int16_t)(sx1 - sx0);
        if (opaque) {
            for (int16_t c = 0; c < span; c++) {
                dst[c] = srow[ux_q16 >> 16];
                ux_q16 += step_x;
            }
        } else {
            for (int16_t c = 0; c < span; c++) {
                dst[c] = gfx_blend565_a4(dst[c], srow[ux_q16 >> 16], a4);
                ux_q16 += step_x;
            }
        }
    }
    dirty_rows(ctx, (int16_t)ry0, (int16_t)ry1);
}

int16_t gfx_measure_text(const struct gfx_font *font, const char *str) {
    if (font == NULL || str == NULL) {
        return 0;
    }
    int32_t w = 0;
    for (const char *p = str; *p != '\0'; p++) {
        unsigned char c = (unsigned char)*p;
        if (c < 0x20U || c > 0x7EU) {
            c = '?';
        }
        w += font->glyphs[c - 0x20U].x_adv;
    }
    return (int16_t)w;
}

void gfx_draw_text(struct gfx_ctx *ctx, int16_t x, int16_t y,
                   const struct gfx_font *font, const char *str, uint16_t color) {
    if (ctx == NULL || font == NULL || str == NULL) {
        return;
    }
    int16_t pen_x = x;
    for (const char *p = str; *p != '\0'; p++) {
        unsigned char c = (unsigned char)*p;
        if (c < 0x20U || c > 0x7EU) {
            c = '?';
        }
        const struct gfx_glyph *g = &font->glyphs[c - 0x20U];
        if (g->w > 0U && g->h > 0U) {
            blit_a4_buf(ctx, (int16_t)(pen_x + g->x_off), (int16_t)(y + g->y_off),
                        g->w, g->h, font->bitmap + g->offset, color);
        }
        pen_x = (int16_t)(pen_x + g->x_adv);
    }
}

void gfx_draw_text_shadow(struct gfx_ctx *ctx, int16_t x, int16_t y,
                          const struct gfx_font *font, const char *str,
                          uint16_t color, uint16_t shadow) {
    gfx_draw_text(ctx, (int16_t)(x + 1), (int16_t)(y + 1), font, str, shadow);
    gfx_draw_text(ctx, x, y, font, str, color);
}

void gfx_draw_text_clipped(struct gfx_ctx *ctx, int16_t x, int16_t y, int16_t max_w,
                           const struct gfx_font *font, const char *str, uint16_t color) {
    if (ctx == NULL || font == NULL || str == NULL || max_w <= 0) {
        return;
    }
    if (gfx_measure_text(font, str) <= max_w) {
        gfx_draw_text(ctx, x, y, font, str, color);
        return;
    }
    int16_t ell_w = gfx_measure_text(font, "...");
    int16_t limit = (max_w > ell_w) ? (int16_t)(max_w - ell_w) : max_w;
    int16_t pen_x = x;
    int16_t used = 0;
    for (const char *p = str; *p != '\0'; p++) {
        unsigned char c = (unsigned char)*p;
        if (c < 0x20U || c > 0x7EU) {
            c = '?';
        }
        const struct gfx_glyph *g = &font->glyphs[c - 0x20U];
        if (used + (int16_t)g->x_adv > limit) {
            break;
        }
        if (g->w > 0U && g->h > 0U) {
            blit_a4_buf(ctx, (int16_t)(pen_x + g->x_off), (int16_t)(y + g->y_off),
                        g->w, g->h, font->bitmap + g->offset, color);
        }
        pen_x = (int16_t)(pen_x + g->x_adv);
        used = (int16_t)(used + g->x_adv);
    }
    if (max_w > ell_w) {
        gfx_draw_text(ctx, pen_x, y, font, "...", color);
    }
}

static uint8_t sample_a4_px(const uint8_t *buf, uint16_t iw, uint16_t ih,
                            int16_t sx, int16_t sy) {
    if (sx < 0 || sy < 0 || sx >= (int16_t)iw || sy >= (int16_t)ih) {
        return 0U;
    }
    uint32_t idx = (uint32_t)sy * iw + (uint32_t)sx;
    uint8_t b = buf[idx >> 1];
    return ((idx & 1U) == 0U) ? (uint8_t)(b & 0x0FU) : (uint8_t)((b >> 4) & 0x0FU);
}

static void blit_a4_buf_2x(struct gfx_ctx *ctx, int16_t x, int16_t y,
                           uint16_t iw, uint16_t ih, const uint8_t *a4_packed,
                           uint16_t fg_color) {
    if (ctx == NULL || ctx->fb == NULL || a4_packed == NULL || iw == 0U || ih == 0U) {
        return;
    }
    int16_t dw = (int16_t)(iw * 2U);
    int16_t dh = (int16_t)(ih * 2U);
    int16_t sx0 = 0, sy0 = 0;
    if (!clip_rect(ctx, &x, &y, &dw, &dh, &sx0, &sy0)) {
        return;
    }
    for (int16_t row = 0; row < dh; row++) {
        int16_t py = (int16_t)(sy0 + row);
        int16_t r0 = (int16_t)(py >> 1);
        int16_t r1 = ((py & 1) != 0) ? (int16_t)(r0 + 1) : r0;
        uint16_t *dst = ctx->fb + ((int32_t)(y + row) * ctx->w) + x;
        for (int16_t col = 0; col < dw; col++) {
            int16_t px = (int16_t)(sx0 + col);
            int16_t c0 = (int16_t)(px >> 1);
            int16_t c1 = ((px & 1) != 0) ? (int16_t)(c0 + 1) : c0;
            uint32_t a00 = sample_a4_px(a4_packed, iw, ih, c0, r0);
            uint32_t a10 = sample_a4_px(a4_packed, iw, ih, c1, r0);
            uint32_t a01 = sample_a4_px(a4_packed, iw, ih, c0, r1);
            uint32_t a11 = sample_a4_px(a4_packed, iw, ih, c1, r1);
            uint8_t a4 = (uint8_t)((a00 + a10 + a01 + a11 + 2U) >> 2);
            if (a4 != 0U) {
                dst[col] = gfx_blend565_a4(dst[col], fg_color, a4);
            }
        }
    }
    dirty_rows(ctx, y, (int16_t)(y + dh));
}

static void draw_text_2x(struct gfx_ctx *ctx, int16_t x, int16_t y,
                         const struct gfx_font *font, const char *str, uint16_t color) {
    int16_t pen_x = x;
    for (const char *p = str; *p != '\0'; p++) {
        unsigned char c = (unsigned char)*p;
        if (c < 0x20U || c > 0x7EU) {
            c = '?';
        }
        const struct gfx_glyph *g = &font->glyphs[c - 0x20U];
        if (g->w > 0U && g->h > 0U) {
            blit_a4_buf_2x(ctx, (int16_t)(pen_x + (int16_t)g->x_off * 2),
                           (int16_t)(y + (int16_t)g->y_off * 2),
                           g->w, g->h, font->bitmap + g->offset, color);
        }
        pen_x = (int16_t)(pen_x + (int16_t)g->x_adv * 2);
    }
}

void gfx_draw_text_2x_shadow(struct gfx_ctx *ctx, int16_t x, int16_t y,
                             const struct gfx_font *font, const char *str,
                             uint16_t color, uint16_t shadow) {
    if (ctx == NULL || font == NULL || str == NULL) {
        return;
    }
    draw_text_2x(ctx, (int16_t)(x + 2), (int16_t)(y + 2), font, str, shadow);
    draw_text_2x(ctx, x, y, font, str, color);
}
