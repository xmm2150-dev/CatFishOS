/*
 * ui_wp_dec.c - Pure 4-color BC1 photo wallpaper decoder (zero UI state).
 *
 * Kept in kernel .rodata together with ui_wallpaper_assets.c so the USR32
 * .user image stays well inside its 256 KiB budget.
 */
#include "ui_wp_dec.h"
#include "ui_priv.h"

#include <stddef.h>

static uint32_t clamp_idx(uint32_t idx) {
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

uint32_t ui_wp_dec_count(void) {
    return g_ui_wallpaper_count;
}

int ui_wp_dec_meta(uint32_t idx, struct ui_wp_meta *out) {
    if (out == NULL || g_ui_wallpaper_count == 0U) {
        return -1;
    }
    const struct ui_wallpaper_photo *ph = &g_ui_wallpapers[clamp_idx(idx)];
    out->name = (ph->name != NULL) ? ph->name : "None";
    out->short_name = (ph->short_name != NULL) ? ph->short_name : "None";
    out->license = (ph->license != NULL && ph->license[0] != '\0')
                 ? ph->license : "CC0 1.0 (Public Domain)";
    out->swatch = ph->swatch;
    return 0;
}

void ui_wp_dec_blit(uint16_t *dst_fb, int16_t dst_w, int16_t dst_h,
                    int16_t dx, int16_t dy, int16_t dw, int16_t dh,
                    int16_t cx0, int16_t cy0, int16_t cx1, int16_t cy1,
                    uint32_t idx) {
    if (dst_fb == NULL || dst_w <= 0 || dst_h <= 0 ||
        dw <= 0 || dh <= 0 || g_ui_wallpaper_count == 0U) {
        return;
    }
    const struct ui_wallpaper_photo *ph = &g_ui_wallpapers[clamp_idx(idx)];
    if (ph->bc1 == NULL || ph->width < 4U || ph->height < 4U ||
        (ph->width & 3U) != 0U || (ph->height & 3U) != 0U) {
        return;
    }

    int16_t min_x = (cx0 > 0) ? cx0 : 0;
    int16_t min_y = (cy0 > 0) ? cy0 : 0;
    int16_t max_x = (cx1 < dst_w) ? cx1 : dst_w;
    int16_t max_y = (cy1 < dst_h) ? cy1 : dst_h;
    int16_t x0 = (dx > min_x) ? dx : min_x;
    int16_t y0 = (dy > min_y) ? dy : min_y;
    int16_t x1 = ((int32_t)dx + dw < max_x) ? (int16_t)(dx + dw) : max_x;
    int16_t y1 = ((int32_t)dy + dh < max_y) ? (int16_t)(dy + dh) : max_y;
    if (x0 >= x1 || y0 >= y1) {
        return;
    }

    uint32_t sw = (uint32_t)ph->width;
    uint32_t sh = (uint32_t)ph->height;
    uint32_t blocks_w = sw >> 2;

    if (dx == 0 && dy == 0 && dw == (int16_t)sw && dh == (int16_t)sh &&
        dst_w == dw && x0 == 0 && x1 == dw) {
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
                    uint16_t *dst = dst_fb + (uint32_t)py * (uint32_t)dst_w + px_x;
                    uint16_t p0 = pal[rbits & 3U];
                    uint16_t p1 = pal[(rbits >> 2) & 3U];
                    uint16_t p2 = pal[(rbits >> 4) & 3U];
                    uint16_t p3 = pal[(rbits >> 6) & 3U];
                    if ((((uintptr_t)dst) & 3U) == 0U) {
                        uint32_t *d32 = (uint32_t *)(void *)dst;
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
        return;
    }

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
        uint16_t *dst = dst_fb + (uint32_t)y * (uint32_t)dst_w + (uint32_t)x0;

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
}
