/*
 * ui_wallpaper.c - Wallpaper subsystem combining procedural Material paper
 * designs and BC1-compressed user photos (Scottish Fold, Dusk Field).
 *
 * Integer-only decoder with zero float and zero per-pixel division.
 * Caches the active 240x320 RGB565 surface in .user.bss so Home/Lock blit
 * wallpaper rows via aligned 32-bit copies.
 */
#include "ui_priv.h"

#define WP_PROC_MATERIAL 0U
#define WP_PROC_MIDNIGHT 3U

/* Cached active wallpaper surface (150 KiB NOLOAD in .user.bss). */
static uint16_t s_wp_cache[UI_W * UI_H];
static uint32_t s_wp_idx;
static uint32_t s_wp_built = 0xFFFFFFFFU;

static inline uint16_t bc1_rd16(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static inline uint32_t bc1_rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline uint16_t bc1_interp_third(uint16_t ca, uint16_t cb) {
    uint32_t ra = (ca >> 11) & 0x1FU;
    uint32_t ga = (ca >> 5)  & 0x3FU;
    uint32_t ba = ca & 0x1FU;
    uint32_t rb = (cb >> 11) & 0x1FU;
    uint32_t gb = (cb >> 5)  & 0x3FU;
    uint32_t bb = cb & 0x1FU;
    uint32_t r = ((ra * 2U + rb + 1U) * 21846U) >> 16;
    uint32_t g = ((ga * 2U + gb + 1U) * 21846U) >> 16;
    uint32_t b = ((ba * 2U + bb + 1U) * 21846U) >> 16;
    return (uint16_t)((r << 11) | (g << 5) | b);
}

static void bc1_blit_cover(struct gfx_ctx *ctx, int16_t dx, int16_t dy,
                           int16_t dw, int16_t dh,
                           const struct ui_wallpaper_photo *ph) {
    if (ctx == NULL || ctx->fb == NULL || ph == NULL || ph->bc1 == NULL ||
        dw <= 0 || dh <= 0 || ph->width < 4U || ph->height < 4U) {
        return;
    }

    int16_t x0 = (dx > ctx->cx0) ? dx : ctx->cx0;
    int16_t y0 = (int16_t)(dy + ctx->oy);
    int16_t y1 = (int16_t)(y0 + dh);
    int16_t x1 = (int16_t)(dx + dw);
    if (y0 < ctx->cy0) y0 = ctx->cy0;
    if (x1 > ctx->cx1) x1 = ctx->cx1;
    if (y1 > ctx->cy1) y1 = ctx->cy1;
    if (x0 >= x1 || y0 >= y1) {
        return;
    }

    uint32_t sw = ph->width;
    uint32_t sh = ph->height;
    uint32_t bw = sw >> 2;
    uint32_t u_dw = (uint32_t)dw;
    uint32_t u_dh = (uint32_t)dh;

    /* Aspect-fill (cover) crop in Q16 fixed-point with zero per-pixel div. */
    uint32_t crop_x = 0U, crop_y = 0U, crop_w = sw, crop_h = sh;
    if (sw * u_dh > sh * u_dw) {
        crop_w = (sh * u_dw) / u_dh;
        if (crop_w < 1U) crop_w = 1U;
        crop_x = (sw - crop_w) >> 1;
    } else if (sh * u_dw > sw * u_dh) {
        crop_h = (sw * u_dh) / u_dw;
        if (crop_h < 1U) crop_h = 1U;
        crop_y = (sh - crop_h) >> 1;
    }

    /* Fast exact 1:1 path when target matches BC1 source dimensions. */
    if (dx == 0 && (int16_t)(dy + ctx->oy) == 0 && u_dw == sw && u_dh == sh) {
        for (int16_t py = y0; py < y1; py++) {
            uint32_t by = (uint32_t)py >> 2;
            uint32_t ly = (uint32_t)py & 3U;
            uint16_t *row_dst = ctx->fb + (int32_t)py * ctx->w;
            for (int16_t px = x0; px < x1; px++) {
                uint32_t bx = (uint32_t)px >> 2;
                uint32_t lx = (uint32_t)px & 3U;
                const uint8_t *blk = ph->bc1 + (by * bw + bx) * 8U;
                uint16_t c0 = bc1_rd16(blk);
                uint16_t c1 = bc1_rd16(blk + 2);
                uint32_t bits = bc1_rd32(blk + 4);
                uint32_t idx = (bits >> ((ly * 4U + lx) * 2U)) & 3U;
                uint16_t col;
                if (idx == 0U) col = c0;
                else if (idx == 1U) col = c1;
                else if (idx == 2U) col = bc1_interp_third(c0, c1);
                else col = bc1_interp_third(c1, c0);
                row_dst[px] = col;
            }
        }
        gfx_mark_dirty(ctx, y0, y1);
        return;
    }

    uint32_t step_x_q16 = (crop_w << 16) / u_dw;
    uint32_t step_y_q16 = (crop_h << 16) / u_dh;
    int32_t base_dy = (int32_t)dy + ctx->oy;

    static uint16_t s_sx_lut[UI_W];
    if (x1 - x0 <= UI_W) {
        uint32_t fx = (crop_x << 16) + (uint32_t)(x0 - dx) * step_x_q16;
        for (int16_t i = 0; i < (int16_t)(x1 - x0); i++) {
            uint32_t sxi = fx >> 16;
            if (sxi >= sw) sxi = sw - 1U;
            s_sx_lut[i] = (uint16_t)sxi;
            fx += step_x_q16;
        }
        uint32_t fy = (crop_y << 16) + (uint32_t)(y0 - base_dy) * step_y_q16;
        for (int16_t py = y0; py < y1; py++) {
            uint32_t syi = fy >> 16;
            if (syi >= sh) syi = sh - 1U;
            uint32_t by = syi >> 2;
            uint32_t ly = syi & 3U;
            uint16_t *row_dst = ctx->fb + (int32_t)py * ctx->w + x0;
            int16_t span = (int16_t)(x1 - x0);
            for (int16_t i = 0; i < span; i++) {
                uint32_t sxi = s_sx_lut[i];
                const uint8_t *blk = ph->bc1 + (by * bw + (sxi >> 2)) * 8U;
                uint16_t c0 = bc1_rd16(blk);
                uint16_t c1 = bc1_rd16(blk + 2);
                uint32_t bits = bc1_rd32(blk + 4);
                uint32_t idx = (bits >> ((ly * 4U + (sxi & 3U)) * 2U)) & 3U;
                if (idx == 0U) row_dst[i] = c0;
                else if (idx == 1U) row_dst[i] = c1;
                else if (idx == 2U) row_dst[i] = bc1_interp_third(c0, c1);
                else row_dst[i] = bc1_interp_third(c1, c0);
            }
            fy += step_y_q16;
        }
        gfx_mark_dirty(ctx, y0, y1);
    }
}

static void draw_proc_material(struct gfx_ctx *ctx) {
    gfx_fill_grad_v(ctx, 0, 0, UI_W, UI_H, GFX_HEX(0x162936U), GFX_HEX(0x0D3B46U));
    gfx_fill_tri(ctx, 0, 0, UI_W, 0, UI_W, 138, GFX_HEX(0x1E3A5FU));
    gfx_fill_tri(ctx, 0, 0, 0, 62, UI_W, 138, GFX_HEX(0x1E3A5FU));
    gfx_fill_tri(ctx, -4, 152, UI_W + 4, 48, UI_W + 4, 210, GFX_HEX(0x0A2530U));
    gfx_fill_tri(ctx, -4, 148, UI_W + 4, 44, UI_W + 4, 206, GFX_HEX(0x00695CU));
    gfx_fill_tri(ctx, -4, 148, -4, 286, UI_W + 4, 206, GFX_HEX(0x00796BU));
    gfx_fill_tri(ctx, 0, 82, 168, 224, 0, 320, GFX_HEX(0x0B3D3DU));
    gfx_fill_tri(ctx, 0, 86, 164, 226, 0, 320, GFX_HEX(0x00897BU));
    gfx_fill_tri(ctx, 132, 320, UI_W, 184, UI_W, 320, GFX_HEX(0x162930U));
    gfx_fill_tri(ctx, 136, 320, UI_W, 188, UI_W, 320, GFX_HEX(0x263238U));
    gfx_fill_tri(ctx, 180, 320, UI_W, 240, UI_W, 320, GFX_HEX(0xD84315U));
    gfx_fill_tri(ctx, 96, 0, UI_W, 0, UI_W, 92, GFX_HEX(0x0097A7U));
    gfx_draw_line(ctx, 96, 0, UI_W, 92, GFX_HEX(0x4DD0E1U), 1);
    gfx_fill_grad_v_a4(ctx, 0, 0, UI_W, 32, CM_BLACK, 5U, 0U);
    gfx_fill_grad_v_a4(ctx, 0, 240, UI_W, 80, CM_BLACK, 0U, 6U);
}

static void draw_proc_midnight(struct gfx_ctx *ctx) {
    gfx_fill_grad_v(ctx, 0, 0, UI_W, UI_H, GFX_HEX(0x0D1321U), GFX_HEX(0x1D2D44U));
    gfx_fill_tri(ctx, 0, 0, UI_W, 0, UI_W, 110, GFX_HEX(0x16203AU));
    gfx_fill_tri(ctx, 0, 120, UI_W, 40, UI_W, 220, GFX_HEX(0x0B1528U));
    gfx_fill_tri(ctx, 0, 116, UI_W, 36, UI_W, 216, GFX_HEX(0x283593U));
    gfx_fill_tri(ctx, 0, 116, 0, 270, UI_W, 216, GFX_HEX(0x303F9FU));
    gfx_fill_tri(ctx, 60, 320, UI_W, 150, UI_W, 320, GFX_HEX(0x101829U));
    gfx_fill_tri(ctx, 70, 320, UI_W, 158, UI_W, 320, GFX_HEX(0x006064U));
    gfx_fill_tri(ctx, 165, 320, UI_W, 235, UI_W, 320, GFX_HEX(0x5E35B1U));
    gfx_draw_line(ctx, 0, 116, UI_W, 36, GFX_HEX(0x7986CBU), 1);
    gfx_fill_grad_v_a4(ctx, 0, 240, UI_W, 80, CM_BLACK, 0U, 6U);
}

uint32_t ui_wp_count(void) {
    return 2U + g_ui_wallpaper_count;
}

const char *ui_wp_name(uint32_t idx) {
    if (idx == 0U) return "Material Paper";
    if (idx >= 1U && idx <= g_ui_wallpaper_count) {
        return g_ui_wallpapers[idx - 1U].name;
    }
    if (idx == 1U + g_ui_wallpaper_count) return "Midnight Paper";
    return "Material Paper";
}

uint32_t ui_wp_get(void) {
    uint32_t cnt = ui_wp_count();
    return (s_wp_idx < cnt) ? s_wp_idx : 0U;
}

void ui_wp_render_id(struct gfx_ctx *ctx, uint32_t idx) {
    if (ctx == NULL || ctx->fb == NULL) {
        return;
    }
    if (idx == 0U) {
        draw_proc_material(ctx);
    } else if (idx >= 1U && idx <= g_ui_wallpaper_count) {
        bc1_blit_cover(ctx, 0, 0, ctx->w, ctx->h, &g_ui_wallpapers[idx - 1U]);
        /* Very soft edge gradients keep transparent status icons & dock readable. */
        gfx_fill_grad_v_a4(ctx, 0, 0, ctx->w, 28, CM_BLACK, 4U, 0U);
        gfx_fill_grad_v_a4(ctx, 0, (int16_t)(ctx->h - 68), ctx->w, 68, CM_BLACK, 0U, 6U);
    } else if (idx == 1U + g_ui_wallpaper_count) {
        draw_proc_midnight(ctx);
    } else {
        draw_proc_material(ctx);
    }
}

static void ensure_cache(void) {
    uint32_t eff = ui_wp_get();
    if (s_wp_built == eff) {
        return;
    }
    struct gfx_ctx wp;
    gfx_init(&wp, s_wp_cache, UI_W, UI_H);
    ui_wp_render_id(&wp, eff);
    s_wp_built = eff;
}

void ui_wp_init(void) {
    s_wp_built = 0xFFFFFFFFU;
    ensure_cache();
}

void ui_wp_set(uint32_t idx) {
    uint32_t cnt = ui_wp_count();
    if (idx >= cnt) {
        return;
    }
    s_wp_idx = idx;
    s_wp_built = 0xFFFFFFFFU;
    ensure_cache();
    ui_srv_invalidate();
}

void ui_wp_draw_band(struct gfx_ctx *ctx, int16_t y0, int16_t y1) {
    if (ctx == NULL || y1 <= y0) {
        return;
    }
    ensure_cache();
    if (y0 < 0) y0 = 0;
    if (y1 > UI_H) y1 = UI_H;
    gfx_copy_rows(ctx, s_wp_cache, y0, y0, (int16_t)(y1 - y0));
}

void ui_wp_draw_thumb(struct gfx_ctx *ctx, int16_t x, int16_t y,
                      int16_t w, int16_t h, uint32_t idx) {
    if (ctx == NULL || w <= 0 || h <= 0) {
        return;
    }
    if (idx >= 1U && idx <= g_ui_wallpaper_count) {
        bc1_blit_cover(ctx, x, y, w, h, &g_ui_wallpapers[idx - 1U]);
        return;
    }
    struct gfx_clip saved;
    gfx_clip_push(ctx, x, y, (int16_t)(x + w), (int16_t)(y + h), &saved);
    if (idx == 0U) {
        gfx_fill_grad_v(ctx, x, y, w, h, GFX_HEX(0x162936U), GFX_HEX(0x0D3B46U));
        gfx_fill_tri(ctx, x, (int16_t)(y + h / 2), (int16_t)(x + w), (int16_t)(y + h / 6),
                     (int16_t)(x + w), (int16_t)(y + h * 2 / 3), GFX_HEX(0x00796BU));
        gfx_fill_tri(ctx, x, (int16_t)(y + h / 3), (int16_t)(x + w * 2 / 3),
                     (int16_t)(y + h * 2 / 3), x, (int16_t)(y + h), GFX_HEX(0x00897BU));
        gfx_fill_tri(ctx, (int16_t)(x + w * 2 / 3), (int16_t)(y + h), (int16_t)(x + w),
                     (int16_t)(y + h * 3 / 4), (int16_t)(x + w), (int16_t)(y + h),
                     GFX_HEX(0xD84315U));
    } else {
        gfx_fill_grad_v(ctx, x, y, w, h, GFX_HEX(0x0D1321U), GFX_HEX(0x1D2D44U));
        gfx_fill_tri(ctx, x, (int16_t)(y + h / 3), (int16_t)(x + w), (int16_t)(y + h / 6),
                     (int16_t)(x + w), (int16_t)(y + h * 2 / 3), GFX_HEX(0x303F9FU));
        gfx_fill_tri(ctx, (int16_t)(x + w / 3), (int16_t)(y + h), (int16_t)(x + w),
                     (int16_t)(y + h / 2), (int16_t)(x + w), (int16_t)(y + h),
                     GFX_HEX(0x006064U));
    }
    gfx_clip_pop(ctx, &saved);
}
