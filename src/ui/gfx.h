/*
 * gfx.h - Minimal RGB565 + 4-bit alpha (A4) 2D rendering library for CatFishOS.
 *
 * Clamps all primitives to the active clip rectangle and marks touched
 * scanline bands via lcd_mark_dirty() without per-frame heap allocations.
 */
#ifndef CATFISHOS_GFX_H
#define CATFISHOS_GFX_H

#include "ui_assets.h"
#include "ui_assets_aosp4.h"

#include <stdint.h>

#define GFX_RGB(r, g, b) \
    ((uint16_t)(((((uint32_t)(r) >> 3) & 0x1FU) << 11) | \
                ((((uint32_t)(g) >> 2) & 0x3FU) << 5)  | \
                (((uint32_t)(b) >> 3) & 0x1FU)))

typedef void (*gfx_dirty_cb_t)(uint16_t y0, uint16_t y1);

struct gfx_ctx {
    uint16_t       *fb;
    int16_t         w;
    int16_t         h;
    int16_t         cx0;
    int16_t         cy0;
    int16_t         cx1;
    int16_t         cy1;
    uint8_t         track_dirty;
    gfx_dirty_cb_t  dirty_cb;
};

static inline uint16_t gfx_blend565_a4(uint16_t dst, uint16_t src, uint8_t a4) {
    if (a4 == 0U) {
        return dst;
    }
    if (a4 >= 15U) {
        return src;
    }
    uint32_t a = (uint32_t)a4 + ((uint32_t)a4 >> 3); /* 0..15 -> 0..16 exact at endpoints */
    uint32_t ia = 16U - a;
    uint32_t rb = (((uint32_t)(src & 0xF81FU) * a + (uint32_t)(dst & 0xF81FU) * ia) >> 4) & 0xF81FU;
    uint32_t g  = (((uint32_t)(src & 0x07E0U) * a + (uint32_t)(dst & 0x07E0U) * ia) >> 4) & 0x07E0U;
    return (uint16_t)(rb | g);
}

void gfx_init(struct gfx_ctx *ctx, uint16_t *fb, uint16_t w, uint16_t h, int track_dirty);
void gfx_set_dirty_cb(struct gfx_ctx *ctx, gfx_dirty_cb_t cb);
void gfx_set_clip(struct gfx_ctx *ctx, int16_t x0, int16_t y0, int16_t x1, int16_t y1);
void gfx_reset_clip(struct gfx_ctx *ctx);

void gfx_fill_rect(struct gfx_ctx *ctx, int16_t x, int16_t y, int16_t w, int16_t h, uint16_t color);
void gfx_fill_rect_a4(struct gfx_ctx *ctx, int16_t x, int16_t y, int16_t w, int16_t h,
                      uint16_t color, uint8_t a4);
void gfx_fill_grad_v(struct gfx_ctx *ctx, int16_t x, int16_t y, int16_t w, int16_t h,
                     uint16_t top_color, uint16_t bot_color);
void gfx_fill_grad_v_a4(struct gfx_ctx *ctx, int16_t x, int16_t y, int16_t w, int16_t h,
                        uint16_t color, uint8_t top_a4, uint8_t bot_a4);
void gfx_fill_round_rect(struct gfx_ctx *ctx, int16_t x, int16_t y, int16_t w, int16_t h,
                         int16_t r, uint16_t color, uint8_t a4);
void gfx_round_rect_outline(struct gfx_ctx *ctx, int16_t x, int16_t y, int16_t w, int16_t h,
                            int16_t r, uint16_t color);
void gfx_rect_outline(struct gfx_ctx *ctx, int16_t x, int16_t y, int16_t w, int16_t h, uint16_t color);
void gfx_draw_line(struct gfx_ctx *ctx, int16_t x0, int16_t y0, int16_t x1, int16_t y1,
                   uint16_t color, int thick);
void gfx_fill_circle_soft(struct gfx_ctx *ctx, int16_t cx, int16_t cy, int16_t r,
                          uint16_t color, uint8_t peak_a4);
void gfx_fill_circle(struct gfx_ctx *ctx, int16_t cx, int16_t cy, int16_t r, uint16_t color);
void gfx_copy_rows(struct gfx_ctx *ctx, const uint16_t *src_fb, int16_t y0, int16_t y1);

void gfx_blit_a4(struct gfx_ctx *ctx, int16_t x, int16_t y,
                 const struct gfx_icon_a4 *icon, uint16_t color);
void gfx_blit_la4(struct gfx_ctx *ctx, int16_t x, int16_t y,
                  const struct gfx_icon_la4 *icon);
void gfx_blit_la4_scaled(struct gfx_ctx *ctx, int16_t dx, int16_t dy,
                         int16_t dw, int16_t dh, const struct gfx_icon_la4 *icon);
void gfx_blit_la4_rot_q8(struct gfx_ctx *ctx, int16_t cx, int16_t cy,
                         int16_t vx_q8, int16_t vy_q8, uint16_t inv_scale_q8,
                         const struct gfx_icon_la4 *icon);
void gfx_blit_rgb565(struct gfx_ctx *ctx, int16_t x, int16_t y,
                     uint16_t iw, uint16_t ih, const uint16_t *rgb565);
void gfx_blit_rgb565_a4(struct gfx_ctx *ctx, int16_t x, int16_t y,
                        const struct gfx_icon_rgb565 *icon);
void gfx_blit_rgb565_a4_half(struct gfx_ctx *ctx, int16_t x, int16_t y,
                             const struct gfx_icon_rgb565 *icon);
void gfx_blit_rgb565_scaled(struct gfx_ctx *ctx, int16_t dx, int16_t dy,
                            int16_t dw, int16_t dh, int16_t corner_r,
                            const uint16_t *src, int16_t src_stride,
                            int16_t sw, int16_t sh, uint8_t a4);

int16_t gfx_measure_text(const struct gfx_font *font, const char *str);
void gfx_draw_text(struct gfx_ctx *ctx, int16_t x, int16_t y,
                   const struct gfx_font *font, const char *str, uint16_t color);
void gfx_draw_text_shadow(struct gfx_ctx *ctx, int16_t x, int16_t y,
                          const struct gfx_font *font, const char *str,
                          uint16_t color, uint16_t shadow);
void gfx_draw_text_clipped(struct gfx_ctx *ctx, int16_t x, int16_t y, int16_t max_w,
                           const struct gfx_font *font, const char *str, uint16_t color);
void gfx_draw_text_2x_shadow(struct gfx_ctx *ctx, int16_t x, int16_t y,
                             const struct gfx_font *font, const char *str,
                             uint16_t color, uint16_t shadow);

#endif /* CATFISHOS_GFX_H */
