/*
 * ui_wallpaper.c - Photo wallpaper cache & metadata client.
 *
 * Delegates BC1 decoding and metadata lookups to ui_srv_wp_* so the large
 * BC1 asset table stays in kernel .rodata while UI runs in USR32.
 */
#include "ui_priv.h"

#include <stddef.h>

#define UI_WP_META_CACHE_MAX 8U

struct ui_wp_meta_entry {
    uint8_t  valid;
    uint16_t swatch;
    char     name[32];
    char     short_name[16];
    char     license[32];
};

static uint16_t                *s_wallpaper_fb;
static uint32_t                 s_wp_idx;
static uint32_t                 s_wp_built_idx = 0xFFFFFFFFU;
static int16_t                  s_wp_built_w;
static int16_t                  s_wp_built_h;
static uint32_t                 s_wp_count;
static uint8_t                  s_wp_count_loaded;
static struct ui_wp_meta_entry  s_wp_meta[UI_WP_META_CACHE_MAX];

static uint32_t wp_count_cached(void) {
    if (!s_wp_count_loaded) {
        s_wp_count_loaded = 1U;
        s_wp_count = ui_srv_wp_count();
    }
    return s_wp_count;
}

static uint32_t clamp_wp_idx(uint32_t idx) {
    uint32_t cnt = wp_count_cached();
    if (cnt == 0U) {
        return 0U;
    }
    return (idx < cnt) ? idx : 0U;
}

static const struct ui_wp_meta_entry *wp_meta_cached(uint32_t idx) {
    uint32_t eff = clamp_wp_idx(idx);
    if (eff >= UI_WP_META_CACHE_MAX) {
        eff = 0U;
    }
    struct ui_wp_meta_entry *e = &s_wp_meta[eff];
    if (!e->valid) {
        if (ui_srv_wp_info(eff, e->name, e->short_name, e->license, &e->swatch) == 0) {
            e->valid = 1U;
        }
    }
    return e->valid ? e : NULL;
}

void ui_wallpaper_init_fb(uint16_t *fb) {
    s_wallpaper_fb = fb;
    s_wp_built_idx = 0xFFFFFFFFU;
    s_wp_built_w = 0;
    s_wp_built_h = 0;
}

uint32_t ui_srv_wallpaper_count(void) {
    return wp_count_cached();
}

const char *ui_srv_wallpaper_name(uint32_t idx) {
    const struct ui_wp_meta_entry *e = wp_meta_cached(idx);
    return (e != NULL && e->name[0] != '\0') ? e->name : "None";
}

const char *ui_srv_wallpaper_license(uint32_t idx) {
    const struct ui_wp_meta_entry *e = wp_meta_cached(idx);
    return (e != NULL && e->license[0] != '\0') ? e->license : "N/A";
}

const char *ui_wallpaper_short_name(uint32_t idx) {
    const struct ui_wp_meta_entry *e = wp_meta_cached(idx);
    return (e != NULL && e->short_name[0] != '\0') ? e->short_name : "None";
}

void ui_draw_wallpaper_thumb(struct gfx_ctx *ctx, int16_t x, int16_t y,
                             int16_t w, int16_t h, uint32_t idx) {
    if (ctx == NULL || ctx->fb == NULL || wp_count_cached() == 0U) {
        return;
    }
    ui_srv_wp_decode(clamp_wp_idx(idx), ctx->fb, ctx->w, ctx->h, x, y, w, h,
                     ctx->cx0, ctx->cy0, ctx->cx1, ctx->cy1);
    if (ctx->track_dirty && ctx->dirty_cb != NULL) {
        int16_t y0 = (y < ctx->cy0) ? ctx->cy0 : y;
        int16_t y1 = ((int32_t)y + h > ctx->cy1) ? ctx->cy1 : (int16_t)(y + h);
        if (y0 < y1) {
            ctx->dirty_cb((uint16_t)y0, (uint16_t)y1);
        }
    }
}

void ui_render_wallpaper_id_to(struct gfx_ctx *wp, uint32_t idx) {
    if (wp == NULL || wp->fb == NULL) {
        return;
    }
    if (wp_count_cached() == 0U) {
        gfx_fill_rect(wp, 0, 0, wp->w, wp->h, ui_theme_cur()->bg);
        return;
    }
    ui_srv_wp_decode(clamp_wp_idx(idx), wp->fb, wp->w, wp->h, 0, 0, wp->w, wp->h,
                     wp->cx0, wp->cy0, wp->cx1, wp->cy1);
    if (wp->track_dirty && wp->dirty_cb != NULL) {
        wp->dirty_cb(0U, (uint16_t)wp->h);
    }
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
    uint32_t cnt = wp_count_cached();
    if (cnt == 0U || idx >= cnt) {
        return;
    }
    s_wp_idx = idx;
    s_wp_built_idx = 0xFFFFFFFFU;
    ui_invalidate_shade_bg();
    if (ui_is_active()) {
        ui_render_all();
    }
}

void ui_srv_open_wallpaper_picker(void) {
    ui_push_screen(UI_SCR_WALLPAPER);
}

void ui_draw_wallpaper_band_to(struct gfx_ctx *ctx, int16_t y0, int16_t y1) {
    if (ctx == NULL) {
        ctx = ui_ctx();
    }
    ensure_wallpaper(s_wp_idx);
    if (s_wallpaper_fb != NULL) {
        gfx_copy_rows(ctx, s_wallpaper_fb, y0, y1);
    } else {
        const struct ui_wp_meta_entry *e = wp_meta_cached(s_wp_idx);
        gfx_fill_rect(ctx, 0, y0, UI_W, (int16_t)(y1 - y0),
                      (e != NULL) ? e->swatch : ui_theme_cur()->bg);
    }
}

void ui_draw_wallpaper_band(int16_t y0, int16_t y1) {
    ui_draw_wallpaper_band_to(ui_ctx(), y0, y1);
}
