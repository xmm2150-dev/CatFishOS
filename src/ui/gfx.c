/*
 * gfx.c - Lean integer-only RGB565 + packed-A4 2D renderer.
 */
#include "gfx.h"

#include <stddef.h>

static uint32_t isqrt_u32(uint32_t v) {
    uint32_t res = 0U;
    uint32_t bit = 1U << 30;
    while (bit > v) {
        bit >>= 2;
    }
    while (bit != 0U) {
        if (v >= res + bit) {
            v -= res + bit;
            res = (res >> 1) + bit;
        } else {
            res >>= 1;
        }
        bit >>= 2;
    }
    return res;
}

static inline int16_t round_inset(int16_t dy, int16_t r) {
    if (dy <= 0 || r <= 1) {
        return 0;
    }
    int32_t rr = (int32_t)r * r;
    int32_t d = (int32_t)dy * dy;
    if (d >= rr) {
        return r;
    }
    int32_t span = (int32_t)isqrt_u32((uint32_t)(rr - d));
    int16_t in = (int16_t)(r - span);
    return (in < 0) ? 0 : in;
}

static int clip_rect(const struct gfx_ctx *ctx, int16_t *x, int16_t *y,
                     int16_t *w, int16_t *h, int16_t *sx0, int16_t *sy0) {
    if (ctx == NULL || ctx->fb == NULL || *w <= 0 || *h <= 0) {
        return 0;
    }
    int32_t x0 = *x, y0 = *y + ctx->oy;
    int32_t x1 = x0 + *w, y1 = y0 + *h;
    int32_t dx = 0, dy = 0;

    if (x0 < ctx->cx0) { dx = ctx->cx0 - x0; x0 = ctx->cx0; }
    if (y0 < ctx->cy0) { dy = ctx->cy0 - y0; y0 = ctx->cy0; }
    if (x1 > ctx->cx1) { x1 = ctx->cx1; }
    if (y1 > ctx->cy1) { y1 = ctx->cy1; }
    if (x0 >= x1 || y0 >= y1) {
        return 0;
    }
    *x = (int16_t)x0;
    *y = (int16_t)y0;
    *w = (int16_t)(x1 - x0);
    *h = (int16_t)(y1 - y0);
    if (sx0 != NULL) { *sx0 = (int16_t)dx; }
    if (sy0 != NULL) { *sy0 = (int16_t)dy; }
    return 1;
}

static inline uint16_t lerp565(uint16_t c0, uint16_t c1, uint32_t t8) {
    if (t8 == 0U) { return c0; }
    if (t8 >= 256U) { return c1; }
    uint32_t it = 256U - t8;
    uint32_t r = (((c0 >> 11) & 0x1FU) * it + ((c1 >> 11) & 0x1FU) * t8) >> 8;
    uint32_t g = (((c0 >> 5) & 0x3FU) * it + ((c1 >> 5) & 0x3FU) * t8) >> 8;
    uint32_t b = ((c0 & 0x1FU) * it + (c1 & 0x1FU) * t8) >> 8;
    return (uint16_t)((r << 11) | (g << 5) | b);
}

static inline void fill_span565(uint16_t *dst, int16_t w, uint16_t color) {
    int16_t i = 0;
    if ((((uintptr_t)dst) & 2U) != 0U && i < w) {
        dst[i++] = color;
    }
    uint32_t c32 = ((uint32_t)color << 16) | color;
    while (i + 1 < w) {
        *(uint32_t *)(void *)(dst + i) = c32;
        i = (int16_t)(i + 2);
    }
    if (i < w) {
        dst[i] = color;
    }
}

static inline uint8_t get_nibble(const uint8_t *buf, uint32_t idx) {
    uint8_t b = buf[idx >> 1];
    return (uint8_t)((idx & 1U) ? (b >> 4) : (b & 0x0FU));
}

void gfx_init(struct gfx_ctx *ctx, uint16_t *fb, uint16_t w, uint16_t h) {
    if (ctx == NULL) {
        return;
    }
    ctx->fb = fb;
    ctx->w = (int16_t)w;
    ctx->h = (int16_t)h;
    ctx->oy = 0;
    ctx->dirty_valid = 0U;
    ctx->dirty_y0 = 0U;
    ctx->dirty_y1 = 0U;
    gfx_reset_clip(ctx);
}

void gfx_clear_dirty(struct gfx_ctx *ctx) {
    if (ctx != NULL) {
        ctx->dirty_valid = 0U;
    }
}

void gfx_mark_dirty(struct gfx_ctx *ctx, int16_t y0, int16_t y1) {
    if (ctx == NULL || y0 >= y1) {
        return;
    }
    if (y0 < 0) { y0 = 0; }
    if (y1 > ctx->h) { y1 = ctx->h; }
    if (y0 >= y1) {
        return;
    }
    uint16_t uy0 = (uint16_t)y0;
    uint16_t uy1 = (uint16_t)(y1 - 1);
    if (!ctx->dirty_valid) {
        ctx->dirty_y0 = uy0;
        ctx->dirty_y1 = uy1;
        ctx->dirty_valid = 1U;
    } else {
        if (uy0 < ctx->dirty_y0) { ctx->dirty_y0 = uy0; }
        if (uy1 > ctx->dirty_y1) { ctx->dirty_y1 = uy1; }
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

void gfx_clip_push(struct gfx_ctx *ctx, int16_t x0, int16_t y0, int16_t x1, int16_t y1,
                   struct gfx_clip *saved) {
    if (ctx == NULL || saved == NULL) {
        return;
    }
    saved->x0 = ctx->cx0;
    saved->y0 = ctx->cy0;
    saved->x1 = ctx->cx1;
    saved->y1 = ctx->cy1;
    y0 = (int16_t)(y0 + ctx->oy);
    y1 = (int16_t)(y1 + ctx->oy);
    if (x0 > ctx->cx0) { ctx->cx0 = x0; }
    if (y0 > ctx->cy0) { ctx->cy0 = y0; }
    if (x1 < ctx->cx1) { ctx->cx1 = x1; }
    if (y1 < ctx->cy1) { ctx->cy1 = y1; }
    if (ctx->cx0 > ctx->cx1) { ctx->cx1 = ctx->cx0; }
    if (ctx->cy0 > ctx->cy1) { ctx->cy1 = ctx->cy0; }
}

void gfx_clip_pop(struct gfx_ctx *ctx, const struct gfx_clip *saved) {
    if (ctx == NULL || saved == NULL) {
        return;
    }
    ctx->cx0 = saved->x0;
    ctx->cy0 = saved->y0;
    ctx->cx1 = saved->x1;
    ctx->cy1 = saved->y1;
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
    for (int16_t r = 0; r < h; r++) {
        fill_span565(ctx->fb + (int32_t)(y + r) * ctx->w + x, w, color);
    }
    gfx_mark_dirty(ctx, y, (int16_t)(y + h));
}

static inline uint32_t dim_pair565(uint32_t p32, uint32_t ia) {
    uint32_t lo = p32 & 0xFFFFU;
    uint32_t hi = p32 >> 16;
    uint32_t l_rb = (((lo & 0xF81FU) * ia) >> 4) & 0xF81FU;
    uint32_t l_g  = (((lo & 0x07E0U) * ia) >> 4) & 0x07E0U;
    uint32_t h_rb = (((hi & 0xF81FU) * ia) >> 4) & 0xF81FU;
    uint32_t h_g  = (((hi & 0x07E0U) * ia) >> 4) & 0x07E0U;
    return (l_rb | l_g) | ((h_rb | h_g) << 16);
}

static inline uint16_t blend_pre_a4(uint16_t dst, uint32_t src_rb_a, uint32_t src_g_a, uint32_t ia) {
    uint32_t rb = ((src_rb_a + (uint32_t)(dst & 0xF81FU) * ia) >> 4) & 0xF81FU;
    uint32_t g  = ((src_g_a  + (uint32_t)(dst & 0x07E0U) * ia) >> 4) & 0x07E0U;
    return (uint16_t)(rb | g);
}

static inline void blend_span_black_a4(uint16_t *dst, int16_t w, uint32_t ia) {
    int16_t i = 0;
    if ((((uintptr_t)dst) & 2U) != 0U && i < w) {
        uint16_t d = dst[i];
        dst[i] = (uint16_t)(((((uint32_t)(d & 0xF81FU) * ia) >> 4) & 0xF81FU) |
                            ((((uint32_t)(d & 0x07E0U) * ia) >> 4) & 0x07E0U));
        i++;
    }
    while (i + 1 < w) {
        uint32_t *p = (uint32_t *)(void *)(dst + i);
        *p = dim_pair565(*p, ia);
        i = (int16_t)(i + 2);
    }
    if (i < w) {
        uint16_t d = dst[i];
        dst[i] = (uint16_t)(((((uint32_t)(d & 0xF81FU) * ia) >> 4) & 0xF81FU) |
                            ((((uint32_t)(d & 0x07E0U) * ia) >> 4) & 0x07E0U));
    }
}

static inline void copy_span565(uint16_t *dst, const uint16_t *src, int16_t count) {
    int16_t i = 0;
    if (((((uintptr_t)dst) | ((uintptr_t)src)) & 2U) == 0U) {
        uint32_t *d32 = (uint32_t *)(void *)dst;
        const uint32_t *s32 = (const uint32_t *)(const void *)src;
        int16_t n32 = (int16_t)(count >> 1);
        int16_t k = 0;
        while (k + 3 < n32) {
            d32[k]     = s32[k];
            d32[k + 1] = s32[k + 1];
            d32[k + 2] = s32[k + 2];
            d32[k + 3] = s32[k + 3];
            k = (int16_t)(k + 4);
        }
        while (k < n32) {
            d32[k] = s32[k];
            k++;
        }
        i = (int16_t)(n32 << 1);
    }
    while (i < count) {
        dst[i] = src[i];
        i++;
    }
}

static int clip_band_copy(const struct gfx_ctx *ctx, int16_t *dst_y, int16_t *src_y, int16_t *h) {
    if (ctx == NULL || ctx->fb == NULL || *h <= 0) {
        return 0;
    }
    int32_t dy0 = (int32_t)*dst_y + ctx->oy;
    int32_t sy0 = (int32_t)*src_y;
    int32_t dy1 = dy0 + *h;
    if (dy0 < ctx->cy0) {
        int32_t skip = ctx->cy0 - dy0;
        dy0 += skip;
        sy0 += skip;
    }
    if (dy1 > ctx->cy1) {
        dy1 = ctx->cy1;
    }
    if (sy0 < 0) {
        int32_t skip = -sy0;
        dy0 += skip;
        sy0 = 0;
    }
    int32_t max_h = dy1 - dy0;
    if (sy0 + max_h > ctx->h) {
        max_h = ctx->h - sy0;
    }
    if (max_h <= 0 || ctx->cx0 >= ctx->cx1) {
        return 0;
    }
    *dst_y = (int16_t)dy0;
    *src_y = (int16_t)sy0;
    *h = (int16_t)max_h;
    return 1;
}

void gfx_fill_rect_a4(struct gfx_ctx *ctx, int16_t x, int16_t y, int16_t w, int16_t h,
                      uint16_t color, uint8_t a4) {
    if (a4 == 0U) { return; }
    if (a4 >= 15U) { gfx_fill_rect(ctx, x, y, w, h, color); return; }
    if (!clip_rect(ctx, &x, &y, &w, &h, NULL, NULL)) {
        return;
    }
    uint32_t a = (uint32_t)a4 + ((uint32_t)a4 >> 3);
    uint32_t ia = 16U - a;
    if (color == 0x0000U) {
        for (int16_t r = 0; r < h; r++) {
            blend_span_black_a4(ctx->fb + (int32_t)(y + r) * ctx->w + x, w, ia);
        }
    } else {
        uint32_t src_rb_a = (uint32_t)(color & 0xF81FU) * a;
        uint32_t src_g_a  = (uint32_t)(color & 0x07E0U) * a;
        for (int16_t r = 0; r < h; r++) {
            uint16_t *dst = ctx->fb + (int32_t)(y + r) * ctx->w + x;
            for (int16_t c = 0; c < w; c++) {
                dst[c] = blend_pre_a4(dst[c], src_rb_a, src_g_a, ia);
            }
        }
    }
    gfx_mark_dirty(ctx, y, (int16_t)(y + h));
}

void gfx_copy_rows(struct gfx_ctx *ctx, const uint16_t *src_fb,
                   int16_t dst_y, int16_t src_y, int16_t h) {
    if (src_fb == NULL || !clip_band_copy(ctx, &dst_y, &src_y, &h)) {
        return;
    }
    int16_t x0 = ctx->cx0;
    int16_t w = (int16_t)(ctx->cx1 - x0);
    for (int16_t r = 0; r < h; r++) {
        uint16_t *dst = ctx->fb + (int32_t)(dst_y + r) * ctx->w + x0;
        const uint16_t *src = src_fb + (int32_t)(src_y + r) * ctx->w + x0;
        copy_span565(dst, src, w);
    }
    gfx_mark_dirty(ctx, dst_y, (int16_t)(dst_y + h));
}

void gfx_copy_dim_rows(struct gfx_ctx *ctx, const uint16_t *src_fb,
                       int16_t dst_y, int16_t src_y, int16_t h, uint8_t dim_a4) {
    if (src_fb == NULL) {
        return;
    }
    if (dim_a4 == 0U) {
        gfx_copy_rows(ctx, src_fb, dst_y, src_y, h);
        return;
    }
    if (dim_a4 >= 15U) {
        gfx_fill_rect(ctx, 0, dst_y, ctx->w, h, 0x0000U);
        return;
    }
    if (!clip_band_copy(ctx, &dst_y, &src_y, &h)) {
        return;
    }
    uint32_t a = (uint32_t)dim_a4 + ((uint32_t)dim_a4 >> 3);
    uint32_t ia = 16U - a;
    int16_t x0 = ctx->cx0;
    int16_t w = (int16_t)(ctx->cx1 - x0);
    for (int16_t r = 0; r < h; r++) {
        uint16_t *dst = ctx->fb + (int32_t)(dst_y + r) * ctx->w + x0;
        const uint16_t *src = src_fb + (int32_t)(src_y + r) * ctx->w + x0;
        int16_t i = 0;
        if (((((uintptr_t)dst) | ((uintptr_t)src)) & 2U) == 0U) {
            uint32_t *d32 = (uint32_t *)(void *)dst;
            const uint32_t *s32 = (const uint32_t *)(const void *)src;
            int16_t n32 = (int16_t)(w >> 1);
            for (int16_t k = 0; k < n32; k++) {
                d32[k] = dim_pair565(s32[k], ia);
            }
            i = (int16_t)(n32 << 1);
        }
        while (i < w) {
            uint16_t s = src[i];
            dst[i] = (uint16_t)(((((uint32_t)(s & 0xF81FU) * ia) >> 4) & 0xF81FU) |
                                ((((uint32_t)(s & 0x07E0U) * ia) >> 4) & 0x07E0U));
            i++;
        }
    }
    gfx_mark_dirty(ctx, dst_y, (int16_t)(dst_y + h));
}

static int clip_rect_fb(const struct gfx_ctx *ctx,
                        int16_t *dst_x, int16_t *dst_y,
                        int16_t *src_x, int16_t *src_y,
                        int16_t *w, int16_t *h) {
    if (ctx == NULL || ctx->fb == NULL || *w <= 0 || *h <= 0) {
        return 0;
    }
    int32_t dx = *dst_x;
    int32_t dy = (int32_t)*dst_y + ctx->oy;
    int32_t sx = *src_x;
    int32_t sy = *src_y;
    int32_t rw = *w;
    int32_t rh = *h;

    if (dx < ctx->cx0) { int32_t s = ctx->cx0 - dx; dx += s; sx += s; rw -= s; }
    if (dy < ctx->cy0) { int32_t s = ctx->cy0 - dy; dy += s; sy += s; rh -= s; }
    if (sx < 0)        { int32_t s = -sx;           dx += s; sx = 0;  rw -= s; }
    if (sy < 0)        { int32_t s = -sy;           dy += s; sy = 0;  rh -= s; }
    if (dx + rw > ctx->cx1) { rw = ctx->cx1 - dx; }
    if (dy + rh > ctx->cy1) { rh = ctx->cy1 - dy; }
    if (sx + rw > ctx->w)   { rw = ctx->w - sx; }
    if (sy + rh > ctx->h)   { rh = ctx->h - sy; }
    if (rw <= 0 || rh <= 0) {
        return 0;
    }
    *dst_x = (int16_t)dx;
    *dst_y = (int16_t)dy;
    *src_x = (int16_t)sx;
    *src_y = (int16_t)sy;
    *w = (int16_t)rw;
    *h = (int16_t)rh;
    return 1;
}

void gfx_copy_rect_fb(struct gfx_ctx *ctx, const uint16_t *src_fb,
                      int16_t dst_x, int16_t dst_y,
                      int16_t src_x, int16_t src_y, int16_t w, int16_t h) {
    if (src_fb == NULL || !clip_rect_fb(ctx, &dst_x, &dst_y, &src_x, &src_y, &w, &h)) {
        return;
    }
    for (int16_t r = 0; r < h; r++) {
        uint16_t *dst = ctx->fb + (int32_t)(dst_y + r) * ctx->w + dst_x;
        const uint16_t *src = src_fb + (int32_t)(src_y + r) * ctx->w + src_x;
        copy_span565(dst, src, w);
    }
    gfx_mark_dirty(ctx, dst_y, (int16_t)(dst_y + h));
}

void gfx_copy_rect_fb_dim(struct gfx_ctx *ctx, const uint16_t *src_fb,
                          int16_t dst_x, int16_t dst_y,
                          int16_t src_x, int16_t src_y, int16_t w, int16_t h,
                          uint8_t dim_a4) {
    if (src_fb == NULL) {
        return;
    }
    if (dim_a4 == 0U) {
        gfx_copy_rect_fb(ctx, src_fb, dst_x, dst_y, src_x, src_y, w, h);
        return;
    }
    if (dim_a4 >= 15U) {
        gfx_fill_rect(ctx, dst_x, dst_y, w, h, 0x0000U);
        return;
    }
    if (!clip_rect_fb(ctx, &dst_x, &dst_y, &src_x, &src_y, &w, &h)) {
        return;
    }
    uint32_t a = (uint32_t)dim_a4 + ((uint32_t)dim_a4 >> 3);
    uint32_t ia = 16U - a;
    for (int16_t r = 0; r < h; r++) {
        uint16_t *dst = ctx->fb + (int32_t)(dst_y + r) * ctx->w + dst_x;
        const uint16_t *src = src_fb + (int32_t)(src_y + r) * ctx->w + src_x;
        int16_t i = 0;
        if (((((uintptr_t)dst) | ((uintptr_t)src)) & 2U) == 0U) {
            uint32_t *d32 = (uint32_t *)(void *)dst;
            const uint32_t *s32 = (const uint32_t *)(const void *)src;
            int16_t n32 = (int16_t)(w >> 1);
            for (int16_t k = 0; k < n32; k++) {
                d32[k] = dim_pair565(s32[k], ia);
            }
            i = (int16_t)(n32 << 1);
        }
        while (i < w) {
            uint16_t s = src[i];
            dst[i] = (uint16_t)(((((uint32_t)(s & 0xF81FU) * ia) >> 4) & 0xF81FU) |
                                ((((uint32_t)(s & 0x07E0U) * ia) >> 4) & 0x07E0U));
            i++;
        }
    }
    gfx_mark_dirty(ctx, dst_y, (int16_t)(dst_y + h));
}

void gfx_fill_grad_v(struct gfx_ctx *ctx, int16_t x, int16_t y, int16_t w, int16_t h,
                     uint16_t top, uint16_t bot) {
    int16_t sy0 = 0;
    int16_t orig_h = h;
    if (!clip_rect(ctx, &x, &y, &w, &h, NULL, &sy0)) {
        return;
    }
    int32_t denom = (orig_h > 1) ? (orig_h - 1) : 1;
    int32_t step_q16 = (256 * 65536) / denom;
    int32_t t_q16 = sy0 * step_q16;
    for (int16_t r = 0; r < h; r++) {
        uint32_t t8 = (t_q16 <= 0) ? 0U : (uint32_t)(t_q16 >> 16);
        fill_span565(ctx->fb + (int32_t)(y + r) * ctx->w + x, w, lerp565(top, bot, t8));
        t_q16 += step_q16;
    }
    gfx_mark_dirty(ctx, y, (int16_t)(y + h));
}

void gfx_fill_grad_v_a4(struct gfx_ctx *ctx, int16_t x, int16_t y, int16_t w, int16_t h,
                        uint16_t color, uint8_t top_a4, uint8_t bot_a4) {
    int16_t sy0 = 0;
    int16_t orig_h = h;
    if (!clip_rect(ctx, &x, &y, &w, &h, NULL, &sy0)) {
        return;
    }
    int32_t denom = (orig_h > 1) ? (orig_h - 1) : 1;
    int32_t step_q16 = (((int32_t)bot_a4 - (int32_t)top_a4) * 65536) / denom;
    int32_t a_q16 = ((int32_t)top_a4 * 65536) + sy0 * step_q16;
    for (int16_t r = 0; r < h; r++) {
        int32_t a4 = (a_q16 + 32768) >> 16;
        a_q16 += step_q16;
        if (a4 <= 0) { continue; }
        if (a4 > 15) { a4 = 15; }
        uint16_t *dst = ctx->fb + (int32_t)(y + r) * ctx->w + x;
        if (a4 >= 15) {
            fill_span565(dst, w, color);
        } else {
            uint32_t a = (uint32_t)a4 + ((uint32_t)a4 >> 3);
            uint32_t ia = 16U - a;
            if (color == 0x0000U) {
                blend_span_black_a4(dst, w, ia);
            } else {
                uint32_t src_rb_a = (uint32_t)(color & 0xF81FU) * a;
                uint32_t src_g_a  = (uint32_t)(color & 0x07E0U) * a;
                for (int16_t c = 0; c < w; c++) {
                    dst[c] = blend_pre_a4(dst[c], src_rb_a, src_g_a, ia);
                }
            }
        }
    }
    gfx_mark_dirty(ctx, y, (int16_t)(y + h));
}

void gfx_draw_shadow_h(struct gfx_ctx *ctx, int16_t x, int16_t y, int16_t w, int16_t h) {
    static const uint8_t s_a[4] = { 5U, 3U, 1U, 1U };
    for (int16_t i = 0; i < h; i++) {
        uint8_t a = (i < 4) ? s_a[i] : 1U;
        gfx_fill_rect_a4(ctx, x, (int16_t)(y + i), w, 1, 0x0000U, a);
    }
}

void gfx_rect_outline(struct gfx_ctx *ctx, int16_t x, int16_t y, int16_t w, int16_t h, uint16_t color) {
    if (w <= 0 || h <= 0) { return; }
    gfx_fill_rect(ctx, x, y, w, 1, color);
    if (h > 1) { gfx_fill_rect(ctx, x, (int16_t)(y + h - 1), w, 1, color); }
    if (h > 2) {
        gfx_fill_rect(ctx, x, (int16_t)(y + 1), 1, (int16_t)(h - 2), color);
        if (w > 1) {
            gfx_fill_rect(ctx, (int16_t)(x + w - 1), (int16_t)(y + 1), 1, (int16_t)(h - 2), color);
        }
    }
}

void gfx_fill_round_rect(struct gfx_ctx *ctx, int16_t x, int16_t y, int16_t w, int16_t h,
                         int16_t r, uint16_t color, uint8_t a4) {
    if (w <= 0 || h <= 0 || a4 == 0U) { return; }
    if (r < 0) { r = 0; }
    if (r * 2 > w) { r = (int16_t)(w / 2); }
    if (r * 2 > h) { r = (int16_t)(h / 2); }
    if (r <= 1) {
        if (a4 >= 15U) {
            gfx_fill_rect(ctx, x, y, w, h, color);
        } else {
            gfx_fill_rect_a4(ctx, x, y, w, h, color, a4);
        }
        return;
    }
    for (int16_t i = 0; i < r; i++) {
        int16_t inset = round_inset((int16_t)(r - 1 - i), r);
        int16_t sw = (int16_t)(w - inset * 2);
        if (sw > 0) {
            if (a4 >= 15U) {
                gfx_fill_rect(ctx, (int16_t)(x + inset), (int16_t)(y + i), sw, 1, color);
                gfx_fill_rect(ctx, (int16_t)(x + inset), (int16_t)(y + h - 1 - i), sw, 1, color);
            } else {
                gfx_fill_rect_a4(ctx, (int16_t)(x + inset), (int16_t)(y + i), sw, 1, color, a4);
                gfx_fill_rect_a4(ctx, (int16_t)(x + inset), (int16_t)(y + h - 1 - i), sw, 1, color, a4);
            }
        }
    }
    int16_t mid_h = (int16_t)(h - r * 2);
    if (mid_h > 0) {
        if (a4 >= 15U) {
            gfx_fill_rect(ctx, x, (int16_t)(y + r), w, mid_h, color);
        } else {
            gfx_fill_rect_a4(ctx, x, (int16_t)(y + r), w, mid_h, color, a4);
        }
    }
}

void gfx_fill_circle(struct gfx_ctx *ctx, int16_t cx, int16_t cy, int16_t r, uint16_t color) {
    gfx_fill_circle_a4(ctx, cx, cy, r, color, 15U);
}

void gfx_fill_circle_a4(struct gfx_ctx *ctx, int16_t cx, int16_t cy, int16_t r,
                        uint16_t color, uint8_t a4) {
    if (ctx == NULL || ctx->fb == NULL || r <= 0 || a4 == 0U) {
        return;
    }
    cy = (int16_t)(cy + ctx->oy);
    int32_t y0 = (cy - r < ctx->cy0) ? ctx->cy0 : (cy - r);
    int32_t y1 = (cy + r >= ctx->cy1) ? (ctx->cy1 - 1) : (cy + r);
    if (y0 > y1) { return; }
    int32_t rr = (int32_t)r * r;
    for (int32_t py = y0; py <= y1; py++) {
        int32_t dy = py - cy;
        int32_t rem = rr - dy * dy;
        if (rem < 0) { continue; }
        int32_t half = (int32_t)isqrt_u32((uint32_t)rem);
        int32_t x0 = cx - half;
        int32_t x1 = cx + half;
        if (x0 < ctx->cx0) { x0 = ctx->cx0; }
        if (x1 >= ctx->cx1) { x1 = ctx->cx1 - 1; }
        if (x0 > x1) { continue; }
        int16_t span = (int16_t)(x1 - x0 + 1);
        uint16_t *dst = ctx->fb + py * ctx->w + x0;
        if (a4 >= 15U) {
            fill_span565(dst, span, color);
        } else {
            for (int16_t i = 0; i < span; i++) {
                dst[i] = gfx_blend565_a4(dst[i], color, a4);
            }
        }
    }
    gfx_mark_dirty(ctx, (int16_t)y0, (int16_t)(y1 + 1));
}

void gfx_circle_outline(struct gfx_ctx *ctx, int16_t cx, int16_t cy, int16_t r,
                        uint16_t color, uint8_t a4) {
    if (ctx == NULL || ctx->fb == NULL || r <= 0 || a4 == 0U) {
        return;
    }
    cy = (int16_t)(cy + ctx->oy);
    int32_t x = r;
    int32_t y = 0;
    int32_t err = 1 - x;
    while (x >= y) {
        int16_t pts[8][2] = {
            { (int16_t)(cx + x), (int16_t)(cy + y) },
            { (int16_t)(cx + y), (int16_t)(cy + x) },
            { (int16_t)(cx - y), (int16_t)(cy + x) },
            { (int16_t)(cx - x), (int16_t)(cy + y) },
            { (int16_t)(cx - x), (int16_t)(cy - y) },
            { (int16_t)(cx - y), (int16_t)(cy - x) },
            { (int16_t)(cx + y), (int16_t)(cy - x) },
            { (int16_t)(cx + x), (int16_t)(cy - y) },
        };
        for (int i = 0; i < 8; i++) {
            int16_t px = pts[i][0];
            int16_t py = pts[i][1];
            if (px >= ctx->cx0 && px < ctx->cx1 && py >= ctx->cy0 && py < ctx->cy1) {
                uint16_t *p = &ctx->fb[(int32_t)py * ctx->w + px];
                *p = (a4 >= 15U) ? color : gfx_blend565_a4(*p, color, a4);
            }
        }
        y++;
        if (err < 0) {
            err += 2 * y + 1;
        } else {
            x--;
            err += 2 * (y - x + 1);
        }
    }
    int16_t dy0 = (int16_t)(cy - r);
    int16_t dy1 = (int16_t)(cy + r + 1);
    if (dy0 < ctx->cy0) { dy0 = ctx->cy0; }
    if (dy1 > ctx->cy1) { dy1 = ctx->cy1; }
    if (dy0 < dy1) {
        gfx_mark_dirty(ctx, dy0, dy1);
    }
}

void gfx_draw_line(struct gfx_ctx *ctx, int16_t x0, int16_t y0, int16_t x1, int16_t y1,
                   uint16_t color, int thick) {
    if (ctx == NULL || ctx->fb == NULL) {
        return;
    }
    if (thick < 1) { thick = 1; }
    int32_t dx = (x1 > x0) ? (x1 - x0) : (x0 - x1);
    int32_t dy = (y1 > y0) ? (y1 - y0) : (y0 - y1);
    int32_t sx = (x0 < x1) ? 1 : -1;
    int32_t sy = (y0 < y1) ? 1 : -1;
    int32_t err = dx - dy;
    int16_t half = (int16_t)(thick / 2);

    for (;;) {
        if (thick == 1) {
            int16_t py = (int16_t)(y0 + ctx->oy);
            if (x0 >= ctx->cx0 && x0 < ctx->cx1 && py >= ctx->cy0 && py < ctx->cy1) {
                ctx->fb[(int32_t)py * ctx->w + x0] = color;
                gfx_mark_dirty(ctx, py, (int16_t)(py + 1));
            }
        } else {
            gfx_fill_rect(ctx, (int16_t)(x0 - half), (int16_t)(y0 - half),
                          (int16_t)thick, (int16_t)thick, color);
        }
        if (x0 == x1 && y0 == y1) {
            break;
        }
        int32_t e2 = err * 2;
        if (e2 > -dy) { err -= dy; x0 = (int16_t)(x0 + sx); }
        if (e2 < dx)  { err += dx; y0 = (int16_t)(y0 + sy); }
    }
}

void gfx_fill_tri(struct gfx_ctx *ctx, int16_t x0, int16_t y0, int16_t x1, int16_t y1,
                  int16_t x2, int16_t y2, uint16_t color) {
    if (ctx == NULL || ctx->fb == NULL) {
        return;
    }
    y0 = (int16_t)(y0 + ctx->oy);
    y1 = (int16_t)(y1 + ctx->oy);
    y2 = (int16_t)(y2 + ctx->oy);
    int16_t tx, ty;
    if (y0 > y1) { tx = x0; x0 = x1; x1 = tx; ty = y0; y0 = y1; y1 = ty; }
    if (y1 > y2) { tx = x1; x1 = x2; x2 = tx; ty = y1; y1 = y2; y2 = ty; }
    if (y0 > y1) { tx = x0; x0 = x1; x1 = tx; ty = y0; y0 = y1; y1 = ty; }
    if (y0 == y2) {
        return;
    }
    int32_t sy_min = (y0 < ctx->cy0) ? ctx->cy0 : y0;
    int32_t sy_max = (y2 > ctx->cy1) ? ctx->cy1 : y2;
    if (sy_min >= sy_max) {
        return;
    }
    int32_t dx_long = (((int32_t)x2 - x0) * 65536) / (y2 - y0);
    int32_t dx_top  = (y1 != y0) ? ((((int32_t)x1 - x0) * 65536) / (y1 - y0)) : 0;
    int32_t dx_bot  = (y2 != y1) ? ((((int32_t)x2 - x1) * 65536) / (y2 - y1)) : 0;
    int32_t ax_q16  = ((int32_t)x0 * 65536) + (sy_min - y0) * dx_long;

    if (sy_min < y1 && y1 != y0) {
        int32_t mid_end = (y1 < sy_max) ? y1 : sy_max;
        int32_t bx_q16 = ((int32_t)x0 * 65536) + (sy_min - y0) * dx_top;
        for (int32_t py = sy_min; py < mid_end; py++) {
            int32_t ax = ax_q16 >> 16;
            int32_t bx = bx_q16 >> 16;
            if (ax > bx) { int32_t tmp = ax; ax = bx; bx = tmp; }
            if (ax < ctx->cx0) { ax = ctx->cx0; }
            if (bx >= ctx->cx1) { bx = ctx->cx1 - 1; }
            if (ax <= bx) {
                fill_span565(ctx->fb + py * ctx->w + ax, (int16_t)(bx - ax + 1), color);
            }
            ax_q16 += dx_long;
            bx_q16 += dx_top;
        }
        sy_min = mid_end;
    }
    if (sy_min < sy_max) {
        int32_t bx_q16 = (y2 != y1)
                       ? (((int32_t)x1 * 65536) + (sy_min - y1) * dx_bot)
                       : ((int32_t)x1 * 65536);
        for (int32_t py = sy_min; py < sy_max; py++) {
            int32_t ax = ax_q16 >> 16;
            int32_t bx = bx_q16 >> 16;
            if (ax > bx) { int32_t tmp = ax; ax = bx; bx = tmp; }
            if (ax < ctx->cx0) { ax = ctx->cx0; }
            if (bx >= ctx->cx1) { bx = ctx->cx1 - 1; }
            if (ax <= bx) {
                fill_span565(ctx->fb + py * ctx->w + ax, (int16_t)(bx - ax + 1), color);
            }
            ax_q16 += dx_long;
            bx_q16 += dx_bot;
        }
    }
    gfx_mark_dirty(ctx, (int16_t)((y0 < ctx->cy0) ? ctx->cy0 : y0), (int16_t)sy_max);
}

static void blit_a4_packed(struct gfx_ctx *ctx, int16_t x, int16_t y,
                           uint16_t iw, uint16_t ih, const uint8_t *a4,
                           uint16_t color, uint8_t mul_a4) {
    int16_t w = (int16_t)iw, h = (int16_t)ih;
    int16_t sx0 = 0, sy0 = 0;
    if (a4 == NULL || mul_a4 == 0U || !clip_rect(ctx, &x, &y, &w, &h, &sx0, &sy0)) {
        return;
    }
    for (int16_t r = 0; r < h; r++) {
        uint16_t *dst = ctx->fb + (int32_t)(y + r) * ctx->w + x;
        uint32_t row_off = (uint32_t)(sy0 + r) * iw + (uint32_t)sx0;
        for (int16_t c = 0; c < w; c++) {
            uint8_t a = get_nibble(a4, row_off + (uint32_t)c);
            if (a != 0U) {
                if (mul_a4 < 15U) {
                    a = (uint8_t)(((uint32_t)a * mul_a4 + 7U) / 15U);
                }
                if (a != 0U) {
                    dst[c] = gfx_blend565_a4(dst[c], color, a);
                }
            }
        }
    }
    gfx_mark_dirty(ctx, y, (int16_t)(y + h));
}

void gfx_blit_a4(struct gfx_ctx *ctx, int16_t x, int16_t y,
                 const struct gfx_icon_a4 *icon, uint16_t color) {
    if (icon != NULL) {
        blit_a4_packed(ctx, x, y, icon->w, icon->h, icon->a4, color, 15U);
    }
}

void gfx_blit_a4_shadow(struct gfx_ctx *ctx, int16_t x, int16_t y,
                        const struct gfx_icon_a4 *icon, uint16_t color,
                        uint8_t shadow_a4) {
    if (icon != NULL) {
        if (shadow_a4 > 0U) {
            blit_a4_packed(ctx, (int16_t)(x + 1), (int16_t)(y + 1),
                           icon->w, icon->h, icon->a4, 0x0000U, shadow_a4);
        }
        blit_a4_packed(ctx, x, y, icon->w, icon->h, icon->a4, color, 15U);
    }
}

void gfx_blit_a4_alpha(struct gfx_ctx *ctx, int16_t x, int16_t y,
                       const struct gfx_icon_a4 *icon, uint16_t color, uint8_t mul_a4) {
    if (icon != NULL) {
        blit_a4_packed(ctx, x, y, icon->w, icon->h, icon->a4, color, mul_a4);
    }
}

void gfx_blit_rgb565_a4(struct gfx_ctx *ctx, int16_t x, int16_t y,
                        const struct gfx_icon_rgb565 *icon) {
    if (icon == NULL || icon->rgb565 == NULL || icon->a4 == NULL) {
        return;
    }
    int16_t w = (int16_t)icon->w, h = (int16_t)icon->h;
    int16_t sx0 = 0, sy0 = 0;
    if (!clip_rect(ctx, &x, &y, &w, &h, &sx0, &sy0)) {
        return;
    }
    for (int16_t r = 0; r < h; r++) {
        uint16_t *dst = ctx->fb + (int32_t)(y + r) * ctx->w + x;
        uint32_t row_off = (uint32_t)(sy0 + r) * icon->w + (uint32_t)sx0;
        const uint16_t *src = icon->rgb565 + row_off;
        for (int16_t c = 0; c < w; c++) {
            uint8_t a = get_nibble(icon->a4, row_off + (uint32_t)c);
            if (a != 0U) {
                dst[c] = gfx_blend565_a4(dst[c], src[c], a);
            }
        }
    }
    gfx_mark_dirty(ctx, y, (int16_t)(y + h));
}

static const struct gfx_glyph *find_glyph(const struct gfx_font *font, unsigned char ch) {
    if (font->ascii_fast) {
        if (ch < 0x20U || ch >= 0x20U + font->count) {
            if (((uint32_t)'?' - 0x20U) >= font->count) {
                return NULL;
            }
            ch = '?';
        }
        return &font->glyphs[ch - 0x20U];
    }
    for (uint8_t i = 0U; i < font->count; i++) {
        if (font->glyphs[i].code == ch) {
            return &font->glyphs[i];
        }
    }
    return NULL;
}

int16_t gfx_measure_text(const struct gfx_font *font, const char *str) {
    if (font == NULL || str == NULL) {
        return 0;
    }
    int32_t w = 0;
    for (const char *p = str; *p != '\0'; p++) {
        const struct gfx_glyph *g = find_glyph(font, (unsigned char)*p);
        if (g != NULL) {
            w += g->x_adv;
        }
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
        const struct gfx_glyph *g = find_glyph(font, (unsigned char)*p);
        if (g == NULL) {
            continue;
        }
        if (g->w > 0U && g->h > 0U) {
            blit_a4_packed(ctx, (int16_t)(pen_x + g->x_off), (int16_t)(y + g->y_off),
                           g->w, g->h, font->bitmap + g->offset, color, 15U);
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
        const struct gfx_glyph *g = find_glyph(font, (unsigned char)*p);
        if (g == NULL) {
            continue;
        }
        if (used + (int16_t)g->x_adv > limit) {
            break;
        }
        if (g->w > 0U && g->h > 0U) {
            blit_a4_packed(ctx, (int16_t)(pen_x + g->x_off), (int16_t)(y + g->y_off),
                           g->w, g->h, font->bitmap + g->offset, color, 15U);
        }
        pen_x = (int16_t)(pen_x + g->x_adv);
        used = (int16_t)(used + g->x_adv);
    }
    if (max_w > ell_w) {
        gfx_draw_text(ctx, pen_x, y, font, "...", color);
    }
}
