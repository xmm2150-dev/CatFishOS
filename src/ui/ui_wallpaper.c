/*
 * ui_wallpaper.c - Procedural wallpaper renderers and cached framebuffer.
 */
#include "ui_priv.h"

#include "lcd.h"

static uint16_t             *s_wallpaper_fb;
static uint8_t               s_wp_built_eff = 0xFFU;
static enum ui_wallpaper_id  s_wallpaper = UI_WP_AUTO;

static enum ui_wallpaper_id effective_wallpaper(enum ui_wallpaper_id wp) {
    if (wp == UI_WP_AUTO || (uint32_t)wp >= (uint32_t)UI_WP_COUNT) {
        return (ui_theme_id_cur() == UI_THEME_HOLO) ? UI_WP_HOLO : UI_WP_NEXUS;
    }
    return wp;
}

void ui_wallpaper_init_fb(uint16_t *fb) {
    s_wallpaper_fb = fb;
    s_wp_built_eff = 0xFFU;
}

void ui_wallpaper_on_theme_change(void) {
    if (s_wallpaper == UI_WP_AUTO) {
        s_wp_built_eff = 0xFFU;
    }
}

const char *ui_srv_wallpaper_name(enum ui_wallpaper_id wp) {
    switch (wp) {
    case UI_WP_AUTO:  return "Theme Default";
    case UI_WP_NEXUS: return "Nexus Dark";
    case UI_WP_HOLO:  return "Holo Blue";
    case UI_WP_AMBER: return "Solar Amber";
    case UI_WP_GRID:  return "Matrix Grid";
    default:          return "Theme Default";
    }
}

void ui_render_wallpaper_id_to(struct gfx_ctx *wp, enum ui_wallpaper_id req) {
    if (wp == NULL || wp->fb == NULL) {
        return;
    }
    enum ui_wallpaper_id eff = effective_wallpaper(req);

    if (eff == UI_WP_HOLO) {
        gfx_fill_grad_v(wp, 0, 0, UI_W, 180,
                        GFX_RGB(0x0B, 0x21, 0x3E), GFX_RGB(0x1B, 0x11, 0x32));
        gfx_fill_grad_v(wp, 0, 180, UI_W, 140,
                        GFX_RGB(0x1B, 0x11, 0x32), GFX_RGB(0x07, 0x09, 0x12));
        gfx_fill_circle_soft(wp, 38,  86,  62, GFX_RGB(0x1C, 0x8A, 0xE8), 7);
        gfx_fill_circle_soft(wp, 196, 132, 54, GFX_RGB(0x74, 0x30, 0xCC), 7);
        gfx_fill_circle_soft(wp, 118, 124, 48, GFX_RGB(0x28, 0x6C, 0xC8), 5);
        gfx_fill_circle_soft(wp, 34,  214, 40, GFX_RGB(0x66, 0x2E, 0xCC), 6);
        gfx_fill_circle_soft(wp, 204, 248, 36, GFX_RGB(0x22, 0x7A, 0xD4), 5);
    } else if (eff == UI_WP_AMBER) {
        gfx_fill_grad_v(wp, 0, 0, UI_W, 170,
                        GFX_RGB(0x18, 0x0C, 0x10), GFX_RGB(0x36, 0x18, 0x0A));
        gfx_fill_grad_v(wp, 0, 170, UI_W, 150,
                        GFX_RGB(0x36, 0x18, 0x0A), GFX_RGB(0x0A, 0x06, 0x08));
        gfx_fill_circle_soft(wp, 168, 108, 66, GFX_RGB(0xFF, 0x78, 0x18), 7);
        gfx_fill_circle_soft(wp, 54,  188, 52, GFX_RGB(0xCC, 0x33, 0x22), 6);
        gfx_fill_circle_soft(wp, 134, 224, 38, GFX_RGB(0xFF, 0xB8, 0x30), 5);
        gfx_fill_rect_a4(wp, 0, 166, UI_W, 2, GFX_RGB(0xFF, 0xAA, 0x33), 6);
    } else if (eff == UI_WP_GRID) {
        gfx_fill_grad_v(wp, 0, 0, UI_W, 180,
                        GFX_RGB(0x04, 0x12, 0x12), GFX_RGB(0x0A, 0x22, 0x1C));
        gfx_fill_grad_v(wp, 0, 180, UI_W, 140,
                        GFX_RGB(0x0A, 0x22, 0x1C), GFX_RGB(0x02, 0x08, 0x08));
        gfx_fill_circle_soft(wp, 120, 150, 74, GFX_RGB(0x18, 0xAA, 0x66), 5);
        for (int16_t y = 28; y < UI_H; y += 28) {
            gfx_fill_rect_a4(wp, 0, y, UI_W, 1, GFX_RGB(0x33, 0xDD, 0x88), 3);
        }
        for (int16_t x = 24; x < UI_W; x += 28) {
            gfx_fill_rect_a4(wp, x, 20, 1, UI_H - 20, GFX_RGB(0x33, 0xDD, 0x88), 3);
        }
    } else {
        gfx_fill_grad_v(wp, 0, 0, UI_W, 160,
                        GFX_RGB(0x15, 0x18, 0x1E), GFX_RGB(0x25, 0x2A, 0x32));
        gfx_fill_grad_v(wp, 0, 160, UI_W, 160,
                        GFX_RGB(0x25, 0x2A, 0x32), GFX_RGB(0x0E, 0x10, 0x14));
        gfx_fill_circle_soft(wp, 120, 140, 72, GFX_RGB(0x3A, 0x46, 0x56), 4);
        gfx_fill_rect_a4(wp, 0,   88,  108, 4, GFX_RGB(0xE0, 0x42, 0x38), 5);
        gfx_fill_rect_a4(wp, 18,  114, 176, 4, GFX_RGB(0x7A, 0xCC, 0x18), 5);
        gfx_fill_rect_a4(wp, 18,  114, 14,  4, GFX_RGB(0xCC, 0xFF, 0x88), 11);
        gfx_fill_rect_a4(wp, 116, 120, 8,  144, GFX_RGB(0x33, 0x99, 0xFF), 5);
        gfx_fill_rect_a4(wp, 116, 120, 8,  10, GFX_RGB(0xAA, 0xEE, 0xFF), 11);
        gfx_fill_rect_a4(wp, 176, 172, 7,  96, GFX_RGB(0xE8, 0xB8, 0x30), 5);
        gfx_fill_rect_a4(wp, 176, 172, 7,  8,  GFX_RGB(0xFF, 0xF0, 0xAA), 11);
        gfx_fill_rect_a4(wp, 56,  234, 184, 5, GFX_RGB(0x66, 0xCC, 0x22), 5);
    }
}

static void ensure_wallpaper(enum ui_wallpaper_id wp_req) {
    enum ui_wallpaper_id eff = effective_wallpaper(wp_req);
    if (s_wallpaper_fb == NULL || s_wp_built_eff == (uint8_t)eff) {
        return;
    }
    struct gfx_ctx wp;
    gfx_init(&wp, s_wallpaper_fb, LCD_WIDTH, LCD_HEIGHT, 0);
    gfx_reset_clip(&wp);
    ui_render_wallpaper_id_to(&wp, eff);
    s_wp_built_eff = (uint8_t)eff;
}

enum ui_wallpaper_id ui_srv_get_wallpaper(void) {
    return s_wallpaper;
}

void ui_srv_set_wallpaper(enum ui_wallpaper_id wp) {
    if ((uint32_t)wp >= (uint32_t)UI_WP_COUNT) {
        return;
    }
    s_wallpaper = wp;
    s_wp_built_eff = 0xFFU;
    if (ui_is_active()) {
        ui_render_all();
    }
}

void ui_srv_open_wallpaper_picker(void) {
    ui_push_screen(UI_SCR_WALLPAPER);
}

void ui_draw_wallpaper_band(int16_t y0, int16_t y1) {
    ensure_wallpaper(s_wallpaper);
    struct gfx_ctx *ctx = ui_ctx();
    if (s_wallpaper_fb != NULL) {
        gfx_copy_rows(ctx, s_wallpaper_fb, y0, y1);
    } else {
        gfx_fill_rect(ctx, 0, y0, UI_W, (int16_t)(y1 - y0), ui_theme_cur()->bg);
    }
}
