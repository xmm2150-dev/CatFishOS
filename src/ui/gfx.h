/*
 * gfx.h - Lean integer-only RGB565 + packed-A4 2D renderer.
 *
 * Zero heap allocation, zero floating point, zero 64-bit division.
 * Tracks a single coalesced dirty scanline band [dirty_y0, dirty_y1].
 */
#ifndef CATFISHOS_GFX_H
#define CATFISHOS_GFX_H

#include "ui_assets.h"

#include <stdint.h>

#define GFX_RGB(r, g, b) \
    ((uint16_t)(((((uint32_t)(r) >> 3) & 0x1FU) << 11) | \
                ((((uint32_t)(g) >> 2) & 0x3FU) << 5)  | \
                (((uint32_t)(b) >> 3) & 0x1FU)))

#define GFX_HEX(v) \
    GFX_RGB(((uint32_t)(v) >> 16) & 0xFFU, ((uint32_t)(v) >> 8) & 0xFFU, (uint32_t)(v) & 0xFFU)

struct gfx_ctx {
    uint16_t *fb;
    int16_t   w;
    int16_t   h;
    int16_t   oy;
    int16_t   cx0;
    int16_t   cy0;
    int16_t   cx1;
    int16_t   cy1;
    uint16_t  dirty_y0;
    uint16_t  dirty_y1;
    uint8_t   dirty_valid;
};

static inline uint16_t gfx_blend565_a4(uint16_t dst, uint16_t src, uint8_t a4) {
    if (a4 == 0U) {
        return dst;
    }
    if (a4 >= 15U) {
        return src;
    }
    uint32_t a = (uint32_t)a4 + ((uint32_t)a4 >> 3); /* 0..15 -> 0..16 */
    uint32_t ia = 16U - a;
    uint32_t rb = (((uint32_t)(src & 0xF81FU) * a + (uint32_t)(dst & 0xF81FU) * ia) >> 4) & 0xF81FU;
    uint32_t g  = (((uint32_t)(src & 0x07E0U) * a + (uint32_t)(dst & 0x07E0U) * ia) >> 4) & 0x07E0U;
    return (uint16_t)(rb | g);
}

struct gfx_clip {
    int16_t x0;
    int16_t y0;
    int16_t x1;
    int16_t y1;
};

void gfx_init(struct gfx_ctx *ctx, uint16_t *fb, uint16_t w, uint16_t h);
void gfx_clear_dirty(struct gfx_ctx *ctx);
void gfx_mark_dirty(struct gfx_ctx *ctx, int16_t y0, int16_t y1);
void gfx_set_clip(struct gfx_ctx *ctx, int16_t x0, int16_t y0, int16_t x1, int16_t y1);
void gfx_clip_push(struct gfx_ctx *ctx, int16_t x0, int16_t y0, int16_t x1, int16_t y1,
                   struct gfx_clip *saved);
void gfx_clip_pop(struct gfx_ctx *ctx, const struct gfx_clip *saved);
void gfx_reset_clip(struct gfx_ctx *ctx);

void gfx_fill_rect(struct gfx_ctx *ctx, int16_t x, int16_t y, int16_t w, int16_t h, uint16_t color);
void gfx_fill_rect_a4(struct gfx_ctx *ctx, int16_t x, int16_t y, int16_t w, int16_t h,
                      uint16_t color, uint8_t a4);
void gfx_copy_rows(struct gfx_ctx *ctx, const uint16_t *src_fb,
                   int16_t dst_y, int16_t src_y, int16_t h);
void gfx_copy_dim_rows(struct gfx_ctx *ctx, const uint16_t *src_fb,
                       int16_t dst_y, int16_t src_y, int16_t h, uint8_t dim_a4);
void gfx_copy_rect_fb(struct gfx_ctx *ctx, const uint16_t *src_fb,
                      int16_t dst_x, int16_t dst_y,
                      int16_t src_x, int16_t src_y, int16_t w, int16_t h);
void gfx_copy_rect_fb_dim(struct gfx_ctx *ctx, const uint16_t *src_fb,
                          int16_t dst_x, int16_t dst_y,
                          int16_t src_x, int16_t src_y, int16_t w, int16_t h,
                          uint8_t dim_a4);
void gfx_fill_grad_v(struct gfx_ctx *ctx, int16_t x, int16_t y, int16_t w, int16_t h,
                     uint16_t top, uint16_t bot);
void gfx_fill_grad_v_a4(struct gfx_ctx *ctx, int16_t x, int16_t y, int16_t w, int16_t h,
                        uint16_t color, uint8_t top_a4, uint8_t bot_a4);
void gfx_draw_shadow_h(struct gfx_ctx *ctx, int16_t x, int16_t y, int16_t w, int16_t h);
void gfx_rect_outline(struct gfx_ctx *ctx, int16_t x, int16_t y, int16_t w, int16_t h, uint16_t color);
void gfx_fill_round_rect(struct gfx_ctx *ctx, int16_t x, int16_t y, int16_t w, int16_t h,
                         int16_t r, uint16_t color, uint8_t a4);
void gfx_fill_circle(struct gfx_ctx *ctx, int16_t cx, int16_t cy, int16_t r, uint16_t color);
void gfx_fill_circle_a4(struct gfx_ctx *ctx, int16_t cx, int16_t cy, int16_t r,
                        uint16_t color, uint8_t a4);
void gfx_circle_outline(struct gfx_ctx *ctx, int16_t cx, int16_t cy, int16_t r,
                        uint16_t color, uint8_t a4);
void gfx_draw_line(struct gfx_ctx *ctx, int16_t x0, int16_t y0, int16_t x1, int16_t y1,
                   uint16_t color, int thick);
void gfx_fill_tri(struct gfx_ctx *ctx, int16_t x0, int16_t y0, int16_t x1, int16_t y1,
                  int16_t x2, int16_t y2, uint16_t color);

void gfx_blit_a4(struct gfx_ctx *ctx, int16_t x, int16_t y,
                 const struct gfx_icon_a4 *icon, uint16_t color);
void gfx_blit_a4_shadow(struct gfx_ctx *ctx, int16_t x, int16_t y,
                        const struct gfx_icon_a4 *icon, uint16_t color,
                        uint8_t shadow_a4);
void gfx_blit_a4_alpha(struct gfx_ctx *ctx, int16_t x, int16_t y,
                       const struct gfx_icon_a4 *icon, uint16_t color, uint8_t mul_a4);
void gfx_blit_rgb565_a4(struct gfx_ctx *ctx, int16_t x, int16_t y,
                        const struct gfx_icon_rgb565 *icon);

int16_t gfx_measure_text(const struct gfx_font *font, const char *str);
void    gfx_draw_text(struct gfx_ctx *ctx, int16_t x, int16_t y,
                      const struct gfx_font *font, const char *str, uint16_t color);
void    gfx_draw_text_shadow(struct gfx_ctx *ctx, int16_t x, int16_t y,
                             const struct gfx_font *font, const char *str,
                             uint16_t color, uint16_t shadow);
void    gfx_draw_text_clipped(struct gfx_ctx *ctx, int16_t x, int16_t y, int16_t max_w,
                              const struct gfx_font *font, const char *str, uint16_t color);

#endif /* CATFISHOS_GFX_H */
