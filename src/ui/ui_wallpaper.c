/*
 * ui_wallpaper.c - Photo-only wallpaper decoder (4-color BC1) and cache.
 *
 * X-GOLD 215 (PMB8815) targets ship with different LCD resolutions, so photos
 * store explicit dimensions and are decoded with integer aspect-fill (cover)
 * scaling into any ctx->w x ctx->h surface (no float, no per-pixel division).
 */
#include "ui_priv.h"

#include <stddef.h>

static uint16_t *s_wallpaper_fb;
static uint32_t  s_wp_idx;
static uint32_t  s_wp_built_idx = 0xFFFFFFFFU;
static int16_t   s_wp_built_w;
static int16_t   s_wp_built_h;

static uint32_t clamp_wp_idx(uint32_t idx) {
    if (g_ui_wallpaper_count == 0U) {
        return 0U;
    }
    return (idx < g_ui_wallpaper_count) ? idx : 0U;
}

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

static inline void bc1_decode_block(const uint8_t *blk, uint16_t pal[4], uint32_t *bits) {
    uint16_t c0 = bc1_rd16(blk);
    uint16_t c1 = bc1_rd16(blk + 2);
    pal[0] = c0;
    pal[1] = c1;
    pal[2] = bc1_interp_third(c0, c1);
    pal[3] = bc1_interp_third(c1, c0);
    *bits = bc1_rd32(blk + 4);
}

static void bc1_blit_cover(struct gfx_ctx *ctx, int16_t dx, int16_t dy,
                           int16_t dw, int16_t dh,
                           const struct ui_wallpaper_photo *ph) {
    if (ctx == NULL || ctx->fb == NULL || ph == NULL || ph->bc1 == NULL ||
        dw <= 0 || dh <= 0 || ph->width < 4U || ph->height < 4U ||
        (ph->width & 3U) != 0U || (ph->height & 3U) != 0U) {
        return;
    }

    int16_t x0 = (dx > ctx->cx0) ? dx : ctx->cx0;
    int16_t y0 = (dy > ctx->cy0) ? dy : ctx->cy0;
    int16_t x1 = ((int16_t)(dx + dw) < ctx->cx1) ? (int16_t)(dx + dw) : ctx->cx1;
    int16_t y1 = ((int16_t)(dy + dh) < ctx->cy1) ? (int16_t)(dy + dh) : ctx->cy1;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > ctx->w) x1 = ctx->w;
    if (y1 > ctx->h) y1 = ctx->h;
    if (x0 >= x1 || y0 >= y1) {
        return;
    }

    uint32_t sw = (uint32_t)ph->width;
    uint32_t sh = (uint32_t)ph->height;
    uint32_t blocks_w = sw >> 2;

    /* Fast path: exact 1:1 full-width decode using 32-bit aligned pixel pairs. */
    if (dx == 0 && dy == 0 && dw == (int16_t)sw && dh == (int16_t)sh &&
        ctx->w == dw && x0 == 0 && x1 == dw) {
        uint32_t by0 = (uint32_t)y0 >> 2;
        uint32_t by1 = ((uint32_t)(y1 - 1) >> 2) + 1U;
        for (uint32_t by = by0; by < by1; by++) {
            const uint8_t *row_blk = ph->bc1 + (by * blocks_w) * 8U;
            int16_t py_base = (int16_t)(by << 2);
            for (uint32_t bx = 0U; bx < blocks_w; bx++) {
                uint16_t pal[4];
                uint32_t bits;
                bc1_decode_block(row_blk + bx * 8U, pal, &bits);
                uint32_t px_x = bx << 2;
                for (uint32_t r = 0U; r < 4U; r++) {
                    int16_t py = (int16_t)(py_base + (int16_t)r);
                    uint32_t rbits = bits >> (r * 8U);
                    if (py < y0 || py >= y1) {
                        continue;
                    }
                    uint16_t *dst = ctx->fb + (uint32_t)py * (uint32_t)ctx->w + px_x;
                    uint16_t p0 = pal[rbits & 3U];
                    uint16_t p1 = pal[(rbits >> 2) & 3U];
                    uint16_t p2 = pal[(rbits >> 4) & 3U];
                    uint16_t p3 = pal[(rbits >> 6) & 3U];
                    if ((((uintptr_t)dst) & 3U) == 0U) {
                        uint32_t *d32 = (uint32_t *)dst;
                        d32[0] = (uint32_t)p0 | ((uint32_t)p1 << 16);
                        d32[1] = (uint32_t)p2 | ((uint32_t)p3 << 16);
                    } else {
                        dst[0] = p0;
                        dst[1] = p1;
                        dst[2] = p2;
                        dst[3] = p3;
                    }
                }
            }
        }
        if (ctx->track_dirty && ctx->dirty_cb != NULL) {
            ctx->dirty_cb((uint16_t)y0, (uint16_t)(y1 - 1));
        }
        return;
    }

    /* General aspect-fill (cover) scaler for any X-GOLD 215 resolution or thumbnail. */
    uint32_t udw = (uint32_t)dw;
    uint32_t udh = (uint32_t)dh;
    uint32_t crop_x = 0U, crop_y = 0U;
    uint32_t crop_w = sw, crop_h = sh;
    uint32_t lhs = sw * udh;
    uint32_t rhs = udw * sh;
    if (lhs > rhs) {
        crop_w = (udw * sh) / udh;
        if (crop_w == 0U) crop_w = 1U;
        if (crop_w > sw) crop_w = sw;
        crop_x = (sw - crop_w) >> 1;
    } else if (rhs > lhs) {
        crop_h = (sw * udh) / udw;
        if (crop_h == 0U) crop_h = 1U;
        if (crop_h > sh) crop_h = sh;
        crop_y = (sh - crop_h) >> 1;
    }

    uint32_t step_x_q16 = (crop_w << 16) / udw;
    uint32_t step_y_q16 = (crop_h << 16) / udh;
    uint32_t sy_q16 = (crop_y << 16) + (uint32_t)(y0 - dy) * step_y_q16;
    uint32_t sx_start_q16 = (crop_x << 16) + (uint32_t)(x0 - dx) * step_x_q16;

    for (int16_t y = y0; y < y1; y++) {
        uint32_t sy = sy_q16 >> 16;
        if (sy >= sh) sy = sh - 1U;
        uint32_t by = sy >> 2;
        uint32_t ry = (sy & 3U) << 2;
        const uint8_t *row_blk = ph->bc1 + (by * blocks_w) * 8U;
        uint16_t *dst = ctx->fb + (uint32_t)y * (uint32_t)ctx->w + (uint32_t)x0;

        uint32_t sx_q16 = sx_start_q16;
        uint32_t cached_bx = 0xFFFFFFFFU;
        uint16_t pal[4] = {0};
        uint32_t bits = 0U;

        for (int16_t x = x0; x < x1; x++) {
            uint32_t sx = sx_q16 >> 16;
            if (sx >= sw) sx = sw - 1U;
            uint32_t bx = sx >> 2;
            if (bx != cached_bx) {
                bc1_decode_block(row_blk + bx * 8U, pal, &bits);
                cached_bx = bx;
            }
            uint32_t pix_idx = ry | (sx & 3U);
            *dst++ = pal[(bits >> (pix_idx << 1)) & 3U];
            sx_q16 += step_x_q16;
        }
        sy_q16 += step_y_q16;
    }

    if (ctx->track_dirty && ctx->dirty_cb != NULL) {
        ctx->dirty_cb((uint16_t)y0, (uint16_t)(y1 - 1));
    }
}

void ui_wallpaper_init_fb(uint16_t *fb) {
    s_wallpaper_fb = fb;
    s_wp_built_idx = 0xFFFFFFFFU;
    s_wp_built_w = 0;
    s_wp_built_h = 0;
}

uint32_t ui_srv_wallpaper_count(void) {
    return g_ui_wallpaper_count;
}

const char *ui_srv_wallpaper_name(uint32_t idx) {
    if (g_ui_wallpaper_count == 0U) {
        return "None";
    }
    return g_ui_wallpapers[clamp_wp_idx(idx)].name;
}

const char *ui_srv_wallpaper_license(uint32_t idx) {
    if (g_ui_wallpaper_count == 0U) {
        return "N/A";
    }
    const char *lic = g_ui_wallpapers[clamp_wp_idx(idx)].license;
    return (lic != NULL && lic[0] != '\0') ? lic : "CC0 1.0 (Public Domain)";
}

const char *ui_wallpaper_short_name(uint32_t idx) {
    if (g_ui_wallpaper_count == 0U) {
        return "None";
    }
    return g_ui_wallpapers[clamp_wp_idx(idx)].short_name;
}

void ui_draw_wallpaper_thumb(struct gfx_ctx *ctx, int16_t x, int16_t y,
                             int16_t w, int16_t h, uint32_t idx) {
    if (ctx == NULL || g_ui_wallpaper_count == 0U) {
        return;
    }
    bc1_blit_cover(ctx, x, y, w, h, &g_ui_wallpapers[clamp_wp_idx(idx)]);
}

void ui_render_wallpaper_id_to(struct gfx_ctx *wp, uint32_t idx) {
    if (wp == NULL || wp->fb == NULL) {
        return;
    }
    if (g_ui_wallpaper_count == 0U) {
        gfx_fill_rect(wp, 0, 0, wp->w, wp->h, ui_theme_cur()->bg);
        return;
    }
    bc1_blit_cover(wp, 0, 0, wp->w, wp->h, &g_ui_wallpapers[clamp_wp_idx(idx)]);
}

static void ensure_wallpaper(uint32_t idx) {
    uint32_t eff = clamp_wp_idx(idx);
    if (s_wallpaper_fb == NULL ||
        (s_wp_built_idx == eff && s_wp_built_w == UI_W && s_wp_built_h == UI_H)) {
        return;
    }
    struct gfx_ctx wp;
    gfx_init(&wp, s_wallpaper_fb, UI_W, UI_H, 0);
    gfx_reset_clip(&wp);
    ui_render_wallpaper_id_to(&wp, eff);
    s_wp_built_idx = eff;
    s_wp_built_w = UI_W;
    s_wp_built_h = UI_H;
}

uint32_t ui_srv_get_wallpaper(void) {
    return clamp_wp_idx(s_wp_idx);
}

void ui_srv_set_wallpaper(uint32_t idx) {
    if (g_ui_wallpaper_count == 0U || idx >= g_ui_wallpaper_count) {
        return;
    }
    s_wp_idx = idx;
    s_wp_built_idx = 0xFFFFFFFFU;
    if (ui_is_active()) {
        ui_render_all();
    }
}

void ui_srv_open_wallpaper_picker(void) {
    ui_push_screen(UI_SCR_WALLPAPER);
}

void ui_draw_wallpaper_band(int16_t y0, int16_t y1) {
    ensure_wallpaper(s_wp_idx);
    struct gfx_ctx *ctx = ui_ctx();
    if (s_wallpaper_fb != NULL) {
        gfx_copy_rows(ctx, s_wallpaper_fb, y0, y1);
    } else if (g_ui_wallpaper_count > 0U) {
        gfx_fill_rect(ctx, 0, y0, UI_W, (int16_t)(y1 - y0),
                      g_ui_wallpapers[clamp_wp_idx(s_wp_idx)].swatch);
    } else {
        gfx_fill_rect(ctx, 0, y0, UI_W, (int16_t)(y1 - y0), ui_theme_cur()->bg);
    }
}
