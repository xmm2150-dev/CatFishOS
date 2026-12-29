/*
 * ui_launcher.c - Multi-page Trebuchet Home launcher, All Apps Drawer,
 * Widget Picker, Drag/Move/Resize editor, Overview mode, and Wallpaper Picker.
 */
#include "ui_priv.h"

#define HITEM_NONE   0U
#define HITEM_APP    1U
#define HITEM_WIDGET 2U

#define DOCK_SLOTS   5
#define DOCK_SLOT_W  (UI_W / DOCK_SLOTS) /* 48 px */

#define ANIM_SNAP_MS    200U
#define ANIM_OVERLAY_MS 200U

struct home_item {
    uint8_t kind;   /* HITEM_APP / HITEM_WIDGET */
    uint8_t page;
    int8_t  cx;
    int8_t  cy;
    uint8_t cw;
    uint8_t ch;
    uint8_t id;     /* enum ui_screen_id or enum ui_widget_id */
};

static struct home_item s_items[HOME_MAX_ITEMS];
static uint8_t s_item_count;
static uint8_t s_page_count = 2U;
static uint8_t s_cur_page;
static uint8_t s_init_done;

static enum ui_launcher_mode s_mode = LMODE_NORMAL;
static int8_t  s_hot_item = -1;
static int8_t  s_hot_dock = -1;
static int8_t  s_drag_idx = -1;
static int16_t s_drag_x;
static int16_t s_drag_y;
static uint8_t s_drag_del;
static int8_t  s_edit_idx = -1;
static uint8_t s_edit_drag;
static int16_t s_edit_orig_cx;
static int16_t s_edit_orig_cy;

/* Horizontal page swipe & snap animation */
static uint8_t  s_swipe_active;
static uint8_t  s_swipe_snapping;
static int16_t  s_swipe_ox;       /* px offset (negative = scrolling right to page+1) */
static int16_t  s_swipe_from_ox;
static int16_t  s_swipe_to_ox;
static int8_t   s_swipe_dir;      /* +1 = page+1, -1 = page-1, 0 = none */
static uint32_t s_swipe_start_ms;
static uint8_t  s_swipe_target_page;
static uint8_t  s_swipe_bufs_ready;

/* Overlay slide-up/down animation (Drawer / Widget Picker) */
static enum ui_launcher_mode s_ov_target = LMODE_NORMAL;
static uint8_t  s_ov_anim;
static uint8_t  s_ov_closing;
static uint32_t s_ov_start_ms;
static struct ui_scroll s_ov_sc;

/* Wallpaper Picker state */
static uint32_t s_wp_pick_idx;

/* ---- Grid helpers -------------------------------------------------------- */

static int rect_overlaps(int8_t ax, int8_t ay, uint8_t aw, uint8_t ah,
                         int8_t bx, int8_t by, uint8_t bw, uint8_t bh) {
    return (ax < bx + (int8_t)bw && ax + (int8_t)aw > bx &&
            ay < by + (int8_t)bh && ay + (int8_t)ah > by) ? 1 : 0;
}

static int cell_free(uint8_t page, int8_t cx, int8_t cy,
                     uint8_t cw, uint8_t ch, int8_t ignore_idx) {
    if (cx < 0 || cy < 0 || cx + (int8_t)cw > HOME_COLS || cy + (int8_t)ch > HOME_ROWS) {
        return 0;
    }
    for (uint8_t i = 0U; i < s_item_count; i++) {
        if ((int8_t)i == ignore_idx) continue;
        const struct home_item *it = &s_items[i];
        if (it->page != page) continue;
        if (rect_overlaps(cx, cy, cw, ch, it->cx, it->cy, it->cw, it->ch)) {
            return 0;
        }
    }
    return 1;
}

static int find_free_slot(uint8_t page, uint8_t cw, uint8_t ch, int8_t *ox, int8_t *oy) {
    for (int8_t r = 0; r <= HOME_ROWS - (int8_t)ch; r++) {
        for (int8_t c = 0; c <= HOME_COLS - (int8_t)cw; c++) {
            if (cell_free(page, c, r, cw, ch, -1)) {
                *ox = c;
                *oy = r;
                return 1;
            }
        }
    }
    return 0;
}

static int add_item(uint8_t kind, uint8_t page, int8_t cx, int8_t cy,
                    uint8_t cw, uint8_t ch, uint8_t id) {
    if (s_item_count >= HOME_MAX_ITEMS) {
        return -1;
    }
    s_items[s_item_count++] = (struct home_item){
        .kind = kind, .page = page, .cx = cx, .cy = cy,
        .cw = cw, .ch = ch, .id = id
    };
    return (int)(s_item_count - 1U);
}

static void remove_item(int8_t idx) {
    if (idx < 0 || (uint8_t)idx >= s_item_count) return;
    for (uint8_t i = (uint8_t)idx; i + 1U < s_item_count; i++) {
        s_items[i] = s_items[i + 1U];
    }
    s_item_count--;
}

static int hit_item_on_page(uint8_t page, int16_t x, int16_t y) {
    for (uint8_t i = 0U; i < s_item_count; i++) {
        const struct home_item *it = &s_items[i];
        if (it->page != page) continue;
        int16_t rx = (int16_t)(HOME_GRID_X0 + it->cx * HOME_CELL_W);
        int16_t ry = (int16_t)(HOME_GRID_Y0 + it->cy * HOME_CELL_H);
        int16_t rw = (int16_t)(it->cw * HOME_CELL_W);
        int16_t rh = (int16_t)(it->ch * HOME_CELL_H);
        if (ui_pt_in(x, y, rx, ry, rw, rh)) {
            return (int)i;
        }
    }
    return -1;
}

static const struct ui_app_desc *find_app_by_id(uint8_t id) {
    uint32_t n = ui_srv_app_count();
    for (uint32_t i = 0U; i < n; i++) {
        const struct ui_app_desc *a = ui_srv_app_at(i);
        if (a != NULL && (uint8_t)a->id == id) {
            return a;
        }
    }
    return NULL;
}

static const struct ui_app_desc *dock_app(int slot) {
    /* Dock slots: [0]=Settings, [1]=Clock, [2]=All Apps, [3]=Console, [4]=FM Radio */
    static const enum ui_screen_id s_map[5] = {
        UI_SCR_SETTINGS, UI_SCR_CLOCK, UI_SCR_HOME, UI_SCR_CONSOLE, UI_SCR_FMRADIO
    };
    if (slot < 0 || slot >= 5 || slot == 2) return NULL;
    return find_app_by_id((uint8_t)s_map[slot]);
}

void ui_launcher_init(void) {
    if (s_init_done) return;
    s_init_done = 1U;
    s_item_count = 0U;
    s_page_count = 2U;
    s_cur_page = 0U;
    s_mode = LMODE_NORMAL;
    s_drag_idx = -1;
    s_edit_idx = -1;
    s_hot_item = -1;
    s_hot_dock = -1;
    s_swipe_active = 0U;
    s_swipe_snapping = 0U;
    s_ov_anim = 0U;

    /* Page 0: Clean CM13 cLock (no CPU MHz!) + 4 popular app shortcuts. */
    (void)add_item(HITEM_WIDGET, 0U, 0, 0, 4, 2, HW_CLOCK);
    (void)add_item(HITEM_APP,    0U, 0, 3, 1, 1, UI_SCR_SETTINGS);
    (void)add_item(HITEM_APP,    0U, 1, 3, 1, 1, UI_SCR_FMRADIO);
    (void)add_item(HITEM_APP,    0U, 2, 3, 1, 1, UI_SCR_AUDIO);
    (void)add_item(HITEM_APP,    0U, 3, 3, 1, 1, UI_SCR_CALC);

    /* Page 1: Interactive stock widgets + remaining shortcuts. */
    (void)add_item(HITEM_WIDGET, 1U, 0, 0, 4, 1, HW_SETTINGS);
    (void)add_item(HITEM_WIDGET, 1U, 0, 1, 2, 1, HW_BATTERY);
    (void)add_item(HITEM_WIDGET, 1U, 2, 1, 2, 1, HW_SYSMON);
    (void)add_item(HITEM_WIDGET, 1U, 0, 2, 4, 1, HW_FMRADIO);
    (void)add_item(HITEM_APP,    1U, 0, 3, 1, 1, UI_SCR_CLOCK);
    (void)add_item(HITEM_APP,    1U, 1, 3, 1, 1, UI_SCR_CONSOLE);
    (void)add_item(HITEM_APP,    1U, 2, 3, 1, 1, UI_SCR_SYSMON);
    (void)add_item(HITEM_APP,    1U, 3, 3, 1, 1, UI_SCR_TOUCH);
}

/* ---- Public query helpers for tests -------------------------------------- */

uint8_t ui_launcher_page_count(void) { return s_page_count; }
uint8_t ui_launcher_cur_page(void)   { return s_cur_page; }
uint8_t ui_launcher_item_count(void) { return s_item_count; }
enum ui_launcher_mode ui_launcher_mode(void) { return s_mode; }

void ui_launcher_set_page(uint8_t p) {
    if (p < s_page_count) {
        s_cur_page = p;
        ui_srv_invalidate();
    }
}

int ui_launcher_add_page(void) {
    if (s_page_count >= HOME_MAX_PAGES) {
        ui_srv_toast("Max pages reached");
        return -1;
    }
    s_page_count++;
    s_cur_page = (uint8_t)(s_page_count - 1U);
    ui_srv_invalidate();
    return (int)s_cur_page;
}

int ui_launcher_is_overlay(void) {
    return (s_mode != LMODE_NORMAL || s_ov_anim || s_drag_idx >= 0) ? 1 : 0;
}

int ui_launcher_find_widget(enum ui_widget_id wid, uint8_t *out_page,
                            int16_t *out_cx, int16_t *out_cy,
                            uint8_t *out_cw, uint8_t *out_ch) {
    for (uint8_t i = 0U; i < s_item_count; i++) {
        if (s_items[i].kind == HITEM_WIDGET && s_items[i].id == (uint8_t)wid) {
            if (out_page) *out_page = s_items[i].page;
            if (out_cx) *out_cx = s_items[i].cx;
            if (out_cy) *out_cy = s_items[i].cy;
            if (out_cw) *out_cw = s_items[i].cw;
            if (out_ch) *out_ch = s_items[i].ch;
            return (int)i;
        }
    }
    return -1;
}

int ui_launcher_has_shortcut(enum ui_screen_id app_id) {
    for (uint8_t i = 0U; i < s_item_count; i++) {
        if (s_items[i].kind == HITEM_APP && s_items[i].id == (uint8_t)app_id) {
            return 1;
        }
    }
    return 0;
}

/* ---- Rendering helpers --------------------------------------------------- */

static void draw_app_shortcut(struct gfx_ctx *ctx, const struct ui_app_desc *app,
                              int16_t x, int16_t y, int hot) {
    if (app == NULL || app->icon == NULL) return;
    int16_t ix = (int16_t)(x + (HOME_CELL_W - app->icon->w) / 2);
    int16_t iy = (int16_t)(y + 4);
    if (hot) {
        gfx_fill_circle_a4(ctx, (int16_t)(x + HOME_CELL_W / 2),
                           (int16_t)(iy + 18), 21, CM_WHITE, 5U);
    }
    gfx_blit_rgb565_a4(ctx, ix, iy, app->icon);
    int16_t lw = gfx_measure_text(&g_font_sm, app->name);
    gfx_draw_text_shadow(ctx, (int16_t)(x + (HOME_CELL_W - lw) / 2),
                         (int16_t)(iy + 37), &g_font_sm,
                         app->name, CM_WHITE, CM_BLACK);
}

static void draw_page_items(struct gfx_ctx *ctx, uint8_t page) {
    for (uint8_t i = 0U; i < s_item_count; i++) {
        if ((int8_t)i == s_drag_idx) continue;
        const struct home_item *it = &s_items[i];
        if (it->page != page) continue;
        int16_t rx = (int16_t)(HOME_GRID_X0 + it->cx * HOME_CELL_W);
        int16_t ry = (int16_t)(HOME_GRID_Y0 + it->cy * HOME_CELL_H);
        int16_t rw = (int16_t)(it->cw * HOME_CELL_W);
        int16_t rh = (int16_t)(it->ch * HOME_CELL_H);

        if (it->kind == HITEM_APP) {
            draw_app_shortcut(ctx, find_app_by_id(it->id), rx, ry, (s_hot_item == (int8_t)i));
        } else if (it->kind == HITEM_WIDGET) {
            ui_hwidget_draw(ctx, (enum ui_widget_id)it->id, rx, ry, rw, rh, it->cw, it->ch);
            if (s_mode == LMODE_RESIZE && s_edit_idx == (int8_t)i) {
                gfx_rect_outline(ctx, rx, ry, rw, rh, CM_TEAL_A400);
                gfx_rect_outline(ctx, (int16_t)(rx + 1), (int16_t)(ry + 1),
                                 (int16_t)(rw - 2), (int16_t)(rh - 2), CM_TEAL_A400);
                /* 4 resize corner handles */
                gfx_fill_circle(ctx, rx, ry, 4, CM_WHITE);
                gfx_fill_circle(ctx, (int16_t)(rx + rw - 1), ry, 4, CM_WHITE);
                gfx_fill_circle(ctx, rx, (int16_t)(ry + rh - 1), 4, CM_WHITE);
                gfx_fill_circle(ctx, (int16_t)(rx + rw - 1), (int16_t)(ry + rh - 1), 4, CM_WHITE);
            }
        }
    }
}

static void draw_page_dots(struct gfx_ctx *ctx, int16_t cy) {
    int16_t step = 10;
    int16_t total = (int16_t)((s_page_count - 1U) * step);
    int16_t x0 = (int16_t)(UI_W / 2 - total / 2);
    for (uint8_t i = 0U; i < s_page_count; i++) {
        int16_t dx = (int16_t)(x0 + i * step);
        if (i == s_cur_page) {
            gfx_fill_circle(ctx, dx, cy, 3, CM_WHITE);
        } else {
            gfx_fill_circle_a4(ctx, dx, cy, 2, CM_WHITE, 6U);
        }
    }
}

static void draw_dock(struct gfx_ctx *ctx) {
    gfx_fill_rect_a4(ctx, 16, HOME_DOCK_Y - 1, UI_W - 32, 1, CM_WHITE, 4U);
    for (int i = 0; i < DOCK_SLOTS; i++) {
        int16_t sx = (int16_t)(i * DOCK_SLOT_W);
        int16_t cx = (int16_t)(sx + DOCK_SLOT_W / 2);
        int16_t cy = (int16_t)(HOME_DOCK_Y + 28);
        if (s_hot_dock == i) {
            gfx_fill_circle_a4(ctx, cx, cy, 20, CM_WHITE, 5U);
        }
        if (i == 2) {
            /* Authentic CM 13.0 Trebuchet All Apps circle button (6 dots). */
            gfx_fill_circle_a4(ctx, cx, cy, 18, CM_WHITE, 14U);
            for (int r = 0; r < 2; r++) {
                for (int c = 0; c < 3; c++) {
                    gfx_fill_rect(ctx, (int16_t)(cx - 7 + c * 6),
                                  (int16_t)(cy - 4 + r * 6), 3, 3, CM_BG_800);
                }
            }
        } else {
            const struct ui_app_desc *a = dock_app(i);
            if (a != NULL && a->icon != NULL) {
                gfx_blit_rgb565_a4(ctx, (int16_t)(cx - a->icon->w / 2),
                                   (int16_t)(cy - a->icon->h / 2), a->icon);
            }
        }
    }
}

static void draw_top_action_bar(struct gfx_ctx *ctx) {
    if (s_drag_idx >= 0) {
        uint16_t bg = s_drag_del ? CM_CLK_ACCENT : CM_BG_900;
        gfx_fill_rect_a4(ctx, 0, 0, UI_W, 42, bg, 14U);
        const char *lbl = s_drag_del ? "DROP TO REMOVE" : "REMOVE";
        int16_t lw = gfx_measure_text(&g_font_bd, lbl);
        gfx_draw_text(ctx, (int16_t)((UI_W - lw) / 2), 13, &g_font_bd, lbl, CM_WHITE);
        return;
    }
    if (s_mode == LMODE_RESIZE) {
        gfx_fill_rect(ctx, 0, 0, UI_W, 38, CM_BG_900);
        ui_kit_draw_flat_btn(ctx, 4,   6, 38, 26, "DEL",  CM_CLK_ACCENT, CM_WHITE, 0, 0);
        ui_kit_draw_flat_btn(ctx, 46,  6, 32, 26, "W-",   CM_BG_700,     CM_WHITE, 0, 0);
        ui_kit_draw_flat_btn(ctx, 82,  6, 32, 26, "W+",   CM_BG_700,     CM_WHITE, 0, 0);
        ui_kit_draw_flat_btn(ctx, 118, 6, 32, 26, "H-",   CM_BG_700,     CM_WHITE, 0, 0);
        ui_kit_draw_flat_btn(ctx, 154, 6, 32, 26, "H+",   CM_BG_700,     CM_WHITE, 0, 0);
        ui_kit_draw_flat_btn(ctx, 190, 6, 46, 26, "DONE", CM_TEAL_500,   CM_WHITE, 0, 1);
    }
}

static void draw_drawer(struct gfx_ctx *ctx, int16_t oy) {
    struct gfx_clip saved;
    gfx_clip_push(ctx, 0, 0, UI_W, UI_H, &saved);
    gfx_fill_rect_a4(ctx, 0, 0, UI_W, UI_H, CM_BLACK, 7U);

    int16_t py = (int16_t)(24 + oy);
    int16_t ph = UI_H - 24;
    gfx_fill_round_rect(ctx, 6, py, UI_W - 12, ph, 6, CM_GREY_50, 15U);

    gfx_draw_text(ctx, 18, (int16_t)(py + 12), &g_font_bd, "All Apps", CM_TEXT_LIGHT_PRI);
    gfx_draw_text(ctx, 18, (int16_t)(py + 28), &g_font_sm, "Hold icon to add to Home", CM_TEXT_LIGHT_SEC);
    ui_kit_draw_flat_btn(ctx, UI_W - 56, (int16_t)(py + 10), 42, 24, "CLOSE",
                         CM_GREY_200, CM_TEAL_700, 0, 0);
    ui_kit_draw_divider(ctx, 12, (int16_t)(py + 44), UI_W - 24, CM_GREY_300);

    uint32_t total = ui_srv_app_count();
    struct gfx_clip gsaved;
    gfx_clip_push(ctx, 6, (int16_t)(py + 46), UI_W - 6, UI_H, &gsaved);
    int16_t sy = (int16_t)(py + 52 - ui_kit_scroll_px(&s_ov_sc));
    for (uint32_t i = 0U; i < total; i++) {
        const struct ui_app_desc *a = ui_srv_app_at(i);
        if (a == NULL || a->icon == NULL) continue;
        int col = (int)(i % 4U);
        int row = (int)(i / 4U);
        int16_t cx = (int16_t)(8 + col * HOME_CELL_W);
        int16_t cy = (int16_t)(sy + row * 66);
        if (cy + 66 > py + 46 && cy < UI_H) {
            gfx_blit_rgb565_a4(ctx, (int16_t)(cx + (HOME_CELL_W - a->icon->w) / 2),
                               (int16_t)(cy + 6), a->icon);
            int16_t lw = gfx_measure_text(&g_font_sm, a->name);
            gfx_draw_text(ctx, (int16_t)(cx + (HOME_CELL_W - lw) / 2),
                          (int16_t)(cy + 44), &g_font_sm, a->name, CM_TEXT_LIGHT_PRI);
        }
    }
    gfx_clip_pop(ctx, &gsaved);
    gfx_clip_pop(ctx, &saved);
}

static void draw_widget_picker(struct gfx_ctx *ctx, int16_t oy) {
    gfx_fill_rect_a4(ctx, 0, 0, UI_W, UI_H, CM_BLACK, 8U);
    int16_t py = (int16_t)(24 + oy);
    gfx_fill_round_rect(ctx, 6, py, UI_W - 12, UI_H - 24, 6, CM_BG_900, 15U);
    gfx_draw_text(ctx, 18, (int16_t)(py + 12), &g_font_bd, "Widgets", CM_WHITE);
    gfx_draw_text(ctx, 18, (int16_t)(py + 28), &g_font_sm, "Tap to add to Home", CM_BG_200);
    ui_kit_draw_flat_btn(ctx, UI_W - 56, (int16_t)(py + 10), 42, 24, "CLOSE",
                         CM_BG_700, CM_WHITE, 0, 0);
    ui_kit_draw_divider(ctx, 12, (int16_t)(py + 44), UI_W - 24, CM_BG_700);

    int16_t list_y0 = (int16_t)(py + 46);
    struct gfx_clip saved;
    gfx_clip_push(ctx, 6, list_y0, UI_W - 6, UI_H, &saved);
    int16_t ry = (int16_t)(list_y0 + 4 - ui_kit_scroll_px(&s_ov_sc));
    uint32_t cnt = ui_hwidget_count();
    for (uint32_t i = 0U; i < cnt; i++) {
        const struct ui_widget_desc *d = ui_hwidget_get((enum ui_widget_id)i);
        if (d == NULL) continue;
        if (ry + 48 > list_y0 && ry < UI_H) {
            gfx_fill_round_rect(ctx, 14, ry, UI_W - 28, 42, 3, CM_BG_800, 15U);
            gfx_fill_circle(ctx, 32, (int16_t)(ry + 21), 11, CM_TEAL_700);
            gfx_blit_a4(ctx, (int16_t)(32 - d->icon->w / 2),
                        (int16_t)(ry + 21 - d->icon->h / 2), d->icon, CM_WHITE);
            gfx_draw_text(ctx, 50, (int16_t)(ry + 6), &g_font_md, d->name, CM_WHITE);
            gfx_draw_text_clipped(ctx, 50, (int16_t)(ry + 24), UI_W - 108,
                                  &g_font_sm, d->desc, CM_BG_200);
            char sz[8];
            struct ui_strbuf sb;
            ui_sb_init(&sb, sz, sizeof(sz));
            ui_sb_u32(&sb, d->def_cw);
            ui_sb_putc(&sb, 'x');
            ui_sb_u32(&sb, d->def_ch);
            gfx_draw_text(ctx, UI_W - 44, (int16_t)(ry + 14), &g_font_sm, sz, CM_TEAL_A400);
        }
        ry = (int16_t)(ry + 48);
    }
    ui_kit_scroll_draw_bar(&s_ov_sc, ctx, list_y0, (int16_t)(UI_H - list_y0), CM_BG_200);
    gfx_clip_pop(ctx, &saved);
}

static void draw_overview(struct gfx_ctx *ctx) {
    gfx_fill_rect_a4(ctx, 0, 0, UI_W, UI_H, CM_BLACK, 8U);

    /* Centered page preview card */
    gfx_fill_round_rect(ctx, 28, 36, UI_W - 56, 178, 4, CM_BG_900, 12U);
    gfx_rect_outline(ctx, 28, 36, UI_W - 56, 178, CM_TEAL_A400);
    ui_wp_draw_thumb(ctx, 30, 38, UI_W - 60, 174, ui_wp_get());

    char plbl[24];
    struct ui_strbuf sb;
    ui_sb_init(&sb, plbl, sizeof(plbl));
    ui_sb_puts(&sb, "Page ");
    ui_sb_u32(&sb, s_cur_page + 1U);
    ui_sb_puts(&sb, " / ");
    ui_sb_u32(&sb, s_page_count);
    int16_t pw = gfx_measure_text(&g_font_bd, plbl);
    gfx_draw_text_shadow(ctx, (int16_t)(UI_W / 2 - pw / 2), 112,
                         &g_font_bd, plbl, CM_WHITE, CM_BLACK);

    /* Prev / Next page controls */
    if (s_cur_page > 0U) {
        ui_kit_draw_flat_btn(ctx, 4, 108, 22, 34, "<", CM_BG_800, CM_WHITE, 0, 1);
    }
    if (s_cur_page + 1U < s_page_count) {
        ui_kit_draw_flat_btn(ctx, UI_W - 26, 108, 22, 34, ">", CM_BG_800, CM_WHITE, 0, 1);
    }

    /* + PAGE / - PAGE buttons */
    ui_kit_draw_flat_btn(ctx, 28, 222, 86, 26, "+ PAGE", CM_TEAL_700, CM_WHITE, 0, 1);
    ui_kit_draw_flat_btn(ctx, 126, 222, 86, 26, "- PAGE",
                         (s_page_count > 1U) ? CM_BG_700 : CM_BG_800,
                         (s_page_count > 1U) ? CM_WHITE : CM_BG_200, 0, 1);

    /* Bottom customization tray: WALLPAPERS | WIDGETS | DONE */
    gfx_fill_rect(ctx, 0, 260, UI_W, 60, CM_BG_900);
    ui_kit_draw_flat_btn(ctx, 8, 272, 74, 34, "WALLPAPER", CM_BG_700, CM_WHITE, 0, 1);
    ui_kit_draw_flat_btn(ctx, 88, 272, 70, 34, "WIDGETS", CM_TEAL_500, CM_WHITE, 0, 1);
    ui_kit_draw_flat_btn(ctx, 164, 272, 68, 34, "DONE", CM_BG_SEC, CM_TEAL_200, 0, 0);
}

static void prepare_swipe_buffers(int8_t dir) {
    uint16_t *b0 = ui_priv_layer_prev();
    uint16_t *b1 = ui_priv_layer_next();
    if (b0 == NULL || b1 == NULL) return;
    struct gfx_ctx c;
    gfx_init(&c, b0, UI_W, UI_H);
    ui_wp_draw_band(&c, 0, UI_H);
    draw_page_items(&c, s_cur_page);

    uint8_t next_p = (dir > 0) ? (uint8_t)(s_cur_page + 1U) : (uint8_t)(s_cur_page - 1U);
    gfx_init(&c, b1, UI_W, UI_H);
    ui_wp_draw_band(&c, 0, UI_H);
    draw_page_items(&c, next_p);

    s_swipe_dir = dir;
    s_swipe_bufs_ready = 1U;
}

static int16_t overlay_anim_oy(uint32_t now_ms) {
    if (!s_ov_anim) return 0;
    uint32_t el = now_ms - s_ov_start_ms;
    if (el >= ANIM_OVERLAY_MS) return 0;
    uint32_t t = (el * 256U) / ANIM_OVERLAY_MS;
    if (!s_ov_closing) {
        uint32_t e = ui_ease_out_quint_q8(t);
        return (int16_t)(((UI_H - 24) * (256U - e)) >> 8);
    }
    uint32_t e = ui_ease_in_quart_q8(t);
    return (int16_t)(((UI_H - 24) * e) >> 8);
}

/* ---- Launcher entry points ----------------------------------------------- */

void ui_launcher_enter(void) {
    ui_launcher_init();
    ui_hwidget_refresh_cache();
    s_mode = LMODE_NORMAL;
    s_hot_item = -1;
    s_hot_dock = -1;
    s_drag_idx = -1;
    s_drag_del = 0U;
    s_edit_idx = -1;
    s_edit_drag = 0U;
    s_ov_anim = 0U;
    s_ov_closing = 0U;
    s_swipe_active = 0U;
    s_swipe_snapping = 0U;
    s_swipe_ox = 0;
    s_swipe_bufs_ready = 0U;
}

int ui_launcher_cancel_swipe(void) {
    int was_active = (s_swipe_active || s_swipe_snapping) ? 1 : 0;
    s_swipe_active = 0U;
    s_swipe_snapping = 0U;
    s_swipe_ox = 0;
    s_swipe_bufs_ready = 0U;
    return was_active;
}

void ui_launcher_tick_1s(void) {
    uint32_t mask = 0U;
    for (uint8_t i = 0U; i < s_item_count; i++) {
        if (s_items[i].page == s_cur_page && s_items[i].kind == HITEM_WIDGET &&
            s_items[i].id < HW_COUNT) {
            mask |= (1U << s_items[i].id);
        }
    }
    int chg = ui_hwidget_refresh_cache_mask(mask);
    if (chg && s_mode == LMODE_NORMAL && !s_swipe_active && s_drag_idx < 0) {
        ui_srv_invalidate_band(HOME_GRID_Y0, HOME_DOCK_Y);
    }
}

void ui_launcher_anim(uint32_t now_ms) {
    if (s_swipe_snapping) {
        uint32_t el = now_ms - s_swipe_start_ms;
        if (el >= ANIM_SNAP_MS) {
            s_swipe_snapping = 0U;
            s_swipe_active = 0U;
            s_swipe_bufs_ready = 0U;
            s_swipe_ox = 0;
            s_cur_page = s_swipe_target_page;
        } else {
            uint32_t e = ui_ease_out_quint_q8((el * 256U) / ANIM_SNAP_MS);
            s_swipe_ox = (int16_t)(s_swipe_from_ox +
                                   (((int32_t)(s_swipe_to_ox - s_swipe_from_ox) * (int32_t)e) >> 8));
            ui_srv_request_frame(UI_FRAME_MS);
        }
        ui_srv_invalidate_band(UI_STATUS_H, HOME_DOCK_Y);
    }
    if (s_ov_anim) {
        if ((uint32_t)(now_ms - s_ov_start_ms) >= ANIM_OVERLAY_MS) {
            s_ov_anim = 0U;
            if (s_ov_closing) {
                s_mode = LMODE_NORMAL;
            } else {
                s_mode = s_ov_target;
            }
        } else {
            ui_srv_request_frame(UI_FRAME_MS);
        }
        ui_srv_invalidate();
    }
    if ((s_mode == LMODE_DRAWER || s_mode == LMODE_WIDGETS) &&
        ui_kit_scroll_tick(&s_ov_sc, now_ms)) {
        ui_srv_invalidate();
    }
}

void ui_launcher_draw(struct gfx_ctx *ctx) {
    ui_launcher_init();

    if (s_swipe_active && s_swipe_bufs_ready && !ui_priv_is_transitioning()) {
        uint16_t *b0 = ui_priv_layer_prev();
        uint16_t *b1 = ui_priv_layer_next();
        int16_t ox = s_swipe_ox;
        int16_t body_h = HOME_DOCK_Y - UI_STATUS_H;
        ui_wp_draw_band(ctx, 0, UI_STATUS_H);
        ui_wp_draw_band(ctx, HOME_DOCK_Y, UI_H);
        if (s_swipe_dir > 0 && ox <= 0) {
            int16_t w0 = (int16_t)(UI_W + ox);
            if (w0 > 0) gfx_copy_rect_fb(ctx, b0, 0, UI_STATUS_H, (int16_t)(-ox), UI_STATUS_H, w0, body_h);
            int16_t w1 = (int16_t)(-ox);
            if (w1 > 0) gfx_copy_rect_fb(ctx, b1, w0, UI_STATUS_H, 0, UI_STATUS_H, w1, body_h);
        } else if (s_swipe_dir < 0 && ox >= 0) {
            int16_t w1 = ox;
            if (w1 > 0) gfx_copy_rect_fb(ctx, b1, 0, UI_STATUS_H, (int16_t)(UI_W - w1), UI_STATUS_H, w1, body_h);
            int16_t w0 = (int16_t)(UI_W - ox);
            if (w0 > 0) gfx_copy_rect_fb(ctx, b0, ox, UI_STATUS_H, 0, UI_STATUS_H, w0, body_h);
        } else {
            gfx_copy_rows(ctx, b0, UI_STATUS_H, UI_STATUS_H, body_h);
        }
        ui_shell_draw_statusbar(ctx, 1, 0, CM_BLACK);
        draw_page_dots(ctx, 256);
        draw_dock(ctx);
        return;
    }

    ui_wp_draw_band(ctx, 0, UI_H);
    draw_page_items(ctx, s_cur_page);
    draw_page_dots(ctx, 256);
    draw_dock(ctx);

    if (s_drag_idx >= 0 && (uint8_t)s_drag_idx < s_item_count) {
        const struct home_item *it = &s_items[s_drag_idx];
        if (it->kind == HITEM_APP) {
            draw_app_shortcut(ctx, find_app_by_id(it->id),
                              (int16_t)(s_drag_x - HOME_CELL_W / 2),
                              (int16_t)(s_drag_y - HOME_CELL_H / 2), 1);
        }
        draw_top_action_bar(ctx);
    } else if (s_mode == LMODE_RESIZE) {
        draw_top_action_bar(ctx);
    } else {
        /* 100% transparent status bar directly over wallpaper! */
        ui_shell_draw_statusbar(ctx, 1, 0, CM_BLACK);
    }

    if (s_mode == LMODE_OVERVIEW) {
        draw_overview(ctx);
    }
    if (s_mode == LMODE_DRAWER || (s_ov_anim && s_ov_target == LMODE_DRAWER)) {
        draw_drawer(ctx, overlay_anim_oy(ui_srv_frame_now_ms()));
    } else if (s_mode == LMODE_WIDGETS || (s_ov_anim && s_ov_target == LMODE_WIDGETS)) {
        draw_widget_picker(ctx, overlay_anim_oy(ui_srv_frame_now_ms()));
    }
}

static void open_overlay(enum ui_launcher_mode target) {
    s_ov_target = target;
    s_ov_closing = 0U;
    s_ov_anim = 1U;
    s_ov_start_ms = ui_srv_now_ms();
    int32_t max_px = 0;
    if (target == LMODE_DRAWER) {
        int rows = (int)((ui_srv_app_count() + 3U) / 4U);
        int32_t ch = rows * 66 + 16;
        int32_t vh = UI_H - 76;
        max_px = (ch > vh) ? (ch - vh) : 0;
    } else if (target == LMODE_WIDGETS) {
        int32_t ch = (int32_t)ui_hwidget_count() * 48 + 16;
        int32_t vh = UI_H - 76;
        max_px = (ch > vh) ? (ch - vh) : 0;
    }
    ui_kit_scroll_init(&s_ov_sc, max_px);
    ui_srv_request_frame(UI_FRAME_MS);
    ui_srv_invalidate();
}

static void close_overlay(void) {
    if (s_mode == LMODE_DRAWER || s_mode == LMODE_WIDGETS) {
        s_ov_target = s_mode;
        s_ov_closing = 1U;
        s_ov_anim = 1U;
        s_ov_start_ms = ui_srv_now_ms();
        ui_srv_request_frame(UI_FRAME_MS);
        ui_srv_invalidate();
    } else {
        s_mode = LMODE_NORMAL;
        s_edit_idx = -1;
        s_drag_idx = -1;
        ui_srv_invalidate();
    }
}

int ui_launcher_back(void) {
    if (s_drag_idx >= 0) {
        s_drag_idx = -1;
        ui_srv_invalidate();
        return 1;
    }
    if (s_mode != LMODE_NORMAL) {
        close_overlay();
        return 1;
    }
    if (s_cur_page > 0U) {
        s_cur_page = 0U;
        ui_srv_invalidate();
        return 1;
    }
    return 0;
}

static void place_widget_or_app(uint8_t kind, uint8_t id, uint8_t cw, uint8_t ch) {
    int8_t cx = 0, cy = 0;
    if (!find_free_slot(s_cur_page, cw, ch, &cx, &cy)) {
        if (s_page_count < HOME_MAX_PAGES) {
            s_page_count++;
            s_cur_page = (uint8_t)(s_page_count - 1U);
            cx = 0; cy = 0;
        } else {
            ui_srv_toast("No free space on Home");
            return;
        }
    }
    if (add_item(kind, s_cur_page, cx, cy, cw, ch, id) >= 0) {
        ui_srv_toast((kind == HITEM_WIDGET) ? "Widget added" : "Added to Home");
    } else {
        ui_srv_toast("Home full");
    }
}

static int touch_drawer(int ev, int16_t x, int16_t y) {
    if ((s_ov_sc.dragging || y >= 70) && ui_kit_scroll_touch(&s_ov_sc, ev, ui_srv_now_ms())) {
        ui_srv_invalidate();
        return 1;
    }
    if (ev == UI_EV_LONG_PRESS && y >= 76) {
        int col = (x - 8) / HOME_CELL_W;
        int row = (y - 76 + ui_kit_scroll_px(&s_ov_sc)) / 66;
        if (col >= 0 && col < 4 && row >= 0) {
            uint32_t idx = (uint32_t)(row * 4 + col);
            const struct ui_app_desc *a = ui_srv_app_at(idx);
            if (a != NULL) {
                place_widget_or_app(HITEM_APP, (uint8_t)a->id, 1, 1);
                close_overlay();
            }
        }
        return 1;
    }
    if (ev != UI_EV_UP || !ui_srv_gesture_is_tap()) return 1;
    if (y < 24 || ui_pt_in(x, y, UI_W - 60, 30, 50, 32)) {
        close_overlay();
        return 1;
    }
    if (y >= 76) {
        int col = (x - 8) / HOME_CELL_W;
        int row = (y - 76 + ui_kit_scroll_px(&s_ov_sc)) / 66;
        if (col >= 0 && col < 4 && row >= 0) {
            uint32_t idx = (uint32_t)(row * 4 + col);
            const struct ui_app_desc *a = ui_srv_app_at(idx);
            if (a != NULL) {
                s_mode = LMODE_NORMAL;
                s_ov_anim = 0U;
                ui_srv_open(a->id, 0);
            }
        }
    }
    return 1;
}

static int touch_widget_picker(int ev, int16_t x, int16_t y) {
    if ((s_ov_sc.dragging || y >= 70) && ui_kit_scroll_touch(&s_ov_sc, ev, ui_srv_now_ms())) {
        ui_srv_invalidate();
        return 1;
    }
    if (ev != UI_EV_UP || !ui_srv_gesture_is_tap()) return 1;
    if (y < 24 || ui_pt_in(x, y, UI_W - 60, 30, 50, 32)) {
        close_overlay();
        return 1;
    }
    if (y >= 74) {
        int idx = (y - 74 + ui_kit_scroll_px(&s_ov_sc)) / 48;
        if (idx >= 0 && (uint32_t)idx < ui_hwidget_count()) {
            const struct ui_widget_desc *d = ui_hwidget_get((enum ui_widget_id)idx);
            if (d != NULL) {
                place_widget_or_app(HITEM_WIDGET, (uint8_t)d->id, d->def_cw, d->def_ch);
                close_overlay();
            }
        }
    }
    return 1;
}

static int touch_overview(int ev, int16_t x, int16_t y) {
    if (ev != UI_EV_UP || !ui_srv_gesture_is_tap()) return 1;
    if (x < 28 && y >= 96 && y <= 156 && s_cur_page > 0U) {
        s_cur_page--;
        ui_srv_invalidate();
        return 1;
    }
    if (x >= UI_W - 28 && y >= 96 && y <= 156 && s_cur_page + 1U < s_page_count) {
        s_cur_page++;
        ui_srv_invalidate();
        return 1;
    }
    if (ui_pt_in(x, y, 28, 222, 86, 28)) {
        (void)ui_launcher_add_page();
        return 1;
    }
    if (ui_pt_in(x, y, 126, 222, 86, 28)) {
        if (s_page_count > 1U) {
            uint8_t del_p = s_cur_page;
            /* Delete items on removed page and shift later pages down. */
            uint8_t wr = 0U;
            for (uint8_t i = 0U; i < s_item_count; i++) {
                if (s_items[i].page == del_p) continue;
                s_items[wr] = s_items[i];
                if (s_items[wr].page > del_p) s_items[wr].page--;
                wr++;
            }
            s_item_count = wr;
            s_page_count--;
            if (s_cur_page >= s_page_count) s_cur_page = (uint8_t)(s_page_count - 1U);
            ui_srv_toast("Page removed");
            ui_srv_invalidate();
        }
        return 1;
    }
    if (ui_pt_in(x, y, 8, 272, 74, 34)) {
        s_mode = LMODE_NORMAL;
        ui_srv_open_wallpaper_picker();
        return 1;
    }
    if (ui_pt_in(x, y, 88, 272, 70, 34)) {
        open_overlay(LMODE_WIDGETS);
        return 1;
    }
    if (ui_pt_in(x, y, 164, 272, 68, 34) || y < 36) {
        s_mode = LMODE_NORMAL;
        ui_srv_invalidate();
        return 1;
    }
    return 1;
}

static int touch_resize(int ev, int16_t x, int16_t y) {
    if (s_edit_idx < 0 || (uint8_t)s_edit_idx >= s_item_count) {
        s_mode = LMODE_NORMAL;
        ui_srv_invalidate();
        return 1;
    }
    struct home_item *it = &s_items[s_edit_idx];
    const struct ui_widget_desc *d = ui_hwidget_get((enum ui_widget_id)it->id);

    if (ev == UI_EV_DOWN && y >= 38) {
        int16_t rx = (int16_t)(HOME_GRID_X0 + it->cx * HOME_CELL_W);
        int16_t ry = (int16_t)(HOME_GRID_Y0 + it->cy * HOME_CELL_H);
        if (ui_pt_in(x, y, rx, ry, (int16_t)(it->cw * HOME_CELL_W), (int16_t)(it->ch * HOME_CELL_H))) {
            s_edit_drag = 1U;
            s_edit_orig_cx = it->cx;
            s_edit_orig_cy = it->cy;
        }
        return 1;
    }
    if (ev == UI_EV_MOVE && s_edit_drag && ui_srv_gesture_is_drag()) {
        int8_t ncx = (int8_t)((x - HOME_GRID_X0) / HOME_CELL_W);
        int8_t ncy = (int8_t)((y - HOME_GRID_Y0) / HOME_CELL_H);
        if (cell_free(it->page, ncx, ncy, it->cw, it->ch, s_edit_idx)) {
            it->cx = ncx;
            it->cy = ncy;
            ui_srv_invalidate();
        }
        return 1;
    }
    if (ev != UI_EV_UP) return 1;
    if (s_edit_drag) {
        s_edit_drag = 0U;
        if (!cell_free(it->page, it->cx, it->cy, it->cw, it->ch, s_edit_idx)) {
            it->cx = (int8_t)s_edit_orig_cx;
            it->cy = (int8_t)s_edit_orig_cy;
        }
        ui_srv_invalidate();
        return 1;
    }
    if (!ui_srv_gesture_is_tap()) return 1;
    if (y < 38 && d != NULL) {
        if (x < 44) {
            remove_item(s_edit_idx);
            s_edit_idx = -1;
            s_mode = LMODE_NORMAL;
            ui_srv_toast("Widget removed");
        } else if (x < 80) {
            if (it->cw > d->min_cw) it->cw--;
        } else if (x < 116) {
            if (it->cw < d->max_cw && cell_free(it->page, it->cx, it->cy, (uint8_t)(it->cw + 1U), it->ch, s_edit_idx)) {
                it->cw++;
            }
        } else if (x < 152) {
            if (it->ch > d->min_ch) it->ch--;
        } else if (x < 188) {
            if (it->ch < d->max_ch && cell_free(it->page, it->cx, it->cy, it->cw, (uint8_t)(it->ch + 1U), s_edit_idx)) {
                it->ch++;
            }
        } else {
            s_edit_idx = -1;
            s_mode = LMODE_NORMAL;
        }
        ui_srv_invalidate();
    } else if (y >= 38) {
        s_edit_idx = -1;
        s_mode = LMODE_NORMAL;
        ui_srv_invalidate();
    }
    return 1;
}

int ui_launcher_touch(int ev, int16_t x, int16_t y) {
    ui_launcher_init();
    if (s_ov_anim) {
        return 1;
    }
    if (s_mode == LMODE_DRAWER)   return touch_drawer(ev, x, y);
    if (s_mode == LMODE_WIDGETS)  return touch_widget_picker(ev, x, y);
    if (s_mode == LMODE_OVERVIEW) return touch_overview(ev, x, y);
    if (s_mode == LMODE_RESIZE)   return touch_resize(ev, x, y);

    if (s_drag_idx >= 0) {
        if (ev == UI_EV_MOVE) {
            s_drag_x = x;
            s_drag_y = y;
            s_drag_del = (y < 42) ? 1U : 0U;
            ui_srv_invalidate();
            return 1;
        }
        if (ev == UI_EV_UP) {
            int8_t idx = s_drag_idx;
            s_drag_idx = -1;
            if (s_drag_del) {
                remove_item(idx);
                ui_srv_toast("Removed");
            } else if ((uint8_t)idx < s_item_count) {
                int8_t ncx = (int8_t)((x - HOME_GRID_X0) / HOME_CELL_W);
                int8_t ncy = (int8_t)((y - HOME_GRID_Y0) / HOME_CELL_H);
                if (ncx >= 0 && ncx < HOME_COLS && ncy >= 0 && ncy < HOME_ROWS &&
                    cell_free(s_cur_page, ncx, ncy, s_items[idx].cw, s_items[idx].ch, idx)) {
                    s_items[idx].cx = ncx;
                    s_items[idx].cy = ncy;
                    s_items[idx].page = s_cur_page;
                }
            }
            s_drag_del = 0U;
            ui_srv_invalidate();
            return 1;
        }
        return 1;
    }

    if (ev == UI_EV_DOWN) {
        s_hot_item = -1;
        s_hot_dock = -1;
        if (y >= HOME_DOCK_Y) {
            int slot = x / DOCK_SLOT_W;
            if (slot >= 0 && slot < DOCK_SLOTS) {
                s_hot_dock = (int8_t)slot;
                ui_srv_invalidate_band(HOME_DOCK_Y, UI_H);
                return 1;
            }
        }
        int hit = hit_item_on_page(s_cur_page, x, y);
        if (hit >= 0) {
            s_hot_item = (int8_t)hit;
            ui_srv_invalidate_band(HOME_GRID_Y0, HOME_DOCK_Y);
            return 1;
        }
        return 0;
    }

    if (ev == UI_EV_LONG_PRESS) {
        if (y >= HOME_DOCK_Y) return 1;
        int hit = hit_item_on_page(s_cur_page, x, y);
        if (hit >= 0) {
            if (s_items[hit].kind == HITEM_APP) {
                s_drag_idx = (int8_t)hit;
                s_drag_x = x;
                s_drag_y = y;
                s_drag_del = 0U;
            } else {
                s_edit_idx = (int8_t)hit;
                s_mode = LMODE_RESIZE;
            }
            s_hot_item = -1;
        } else {
            s_mode = LMODE_OVERVIEW;
        }
        ui_srv_invalidate();
        return 1;
    }

    if (ev == UI_EV_MOVE && ui_srv_gesture_is_drag()) {
        int16_t dx = ui_srv_gesture_dx();
        int16_t dy = ui_srv_gesture_dy();
        int16_t ax = (dx < 0) ? (int16_t)(-dx) : dx;
        int16_t ay = (dy < 0) ? (int16_t)(-dy) : dy;
        s_hot_item = -1;
        s_hot_dock = -1;

        if (!s_swipe_active && ay > ax && dy > 36) {
            ui_srv_open_shade(UI_SHADE_NOTIF);
            return 1;
        }
        if (ax >= ay || s_swipe_active) {
            int8_t dir = (dx < 0) ? 1 : -1;
            int can = (dir > 0 && s_cur_page + 1U < s_page_count) ||
                      (dir < 0 && s_cur_page > 0U);
            if (!can) {
                s_swipe_ox = 0;
                return 1;
            }
            if (!s_swipe_bufs_ready || s_swipe_dir != dir) {
                prepare_swipe_buffers(dir);
            }
            s_swipe_active = 1U;
            s_swipe_snapping = 0U;
            s_swipe_ox = (dx < -UI_W) ? -UI_W : ((dx > UI_W) ? UI_W : dx);
            ui_srv_invalidate_band(UI_STATUS_H, HOME_DOCK_Y);
            return 1;
        }
        return 0;
    }

    if (ev == UI_EV_UP) {
        if (s_swipe_active) {
            int16_t ox = s_swipe_ox;
            int16_t thr = UI_W / 4;
            s_swipe_from_ox = ox;
            s_swipe_start_ms = ui_srv_now_ms();
            s_swipe_snapping = 1U;
            if (s_swipe_dir > 0 && ox < -thr) {
                s_swipe_to_ox = -UI_W;
                s_swipe_target_page = (uint8_t)(s_cur_page + 1U);
            } else if (s_swipe_dir < 0 && ox > thr) {
                s_swipe_to_ox = UI_W;
                s_swipe_target_page = (uint8_t)(s_cur_page - 1U);
            } else {
                s_swipe_to_ox = 0;
                s_swipe_target_page = s_cur_page;
            }
            ui_srv_request_frame(UI_FRAME_MS);
            return 1;
        }
        int8_t hi = s_hot_item;
        int8_t hd = s_hot_dock;
        s_hot_item = -1;
        s_hot_dock = -1;
        if (!ui_srv_gesture_is_tap()) {
            ui_srv_invalidate_band(HOME_GRID_Y0, UI_H);
            return 1;
        }
        if (hd >= 0) {
            if (hd == 2) {
                open_overlay(LMODE_DRAWER);
            } else {
                const struct ui_app_desc *a = dock_app(hd);
                if (a != NULL) ui_srv_open(a->id, 0);
            }
            return 1;
        }
        if (hi >= 0 && (uint8_t)hi < s_item_count) {
            const struct home_item *it = &s_items[hi];
            if (it->kind == HITEM_APP) {
                ui_srv_open((enum ui_screen_id)it->id, 0);
            } else {
                int16_t rx = (int16_t)(HOME_GRID_X0 + it->cx * HOME_CELL_W);
                int16_t ry = (int16_t)(HOME_GRID_Y0 + it->cy * HOME_CELL_H);
                int16_t rw = (int16_t)(it->cw * HOME_CELL_W);
                int16_t rh = (int16_t)(it->ch * HOME_CELL_H);
                (void)ui_hwidget_touch((enum ui_widget_id)it->id,
                                       (int16_t)(x - rx), (int16_t)(y - ry),
                                       rw, rh, it->cw, it->ch);
                ui_hwidget_refresh_cache();
                ui_srv_invalidate_band(HOME_GRID_Y0, HOME_DOCK_Y);
            }
            return 1;
        }
    }
    return 0;
}

/* ---- Full-screen Wallpaper Picker (UI_SCR_WALLPAPER) --------------------- */

void ui_wp_picker_enter(int32_t arg) {
    (void)arg;
    s_wp_pick_idx = ui_wp_get();
}

void ui_wp_picker_draw(struct gfx_ctx *ctx) {
    ui_wp_render_id(ctx, s_wp_pick_idx);
    ui_shell_draw_statusbar(ctx, 1, 0, CM_BLACK);

    /* Subtle top Back pill so users can cancel easily. */
    gfx_blit_a4_shadow(ctx, 10, (int16_t)(UI_STATUS_H + 8), &g_ic_back, CM_WHITE, 8U);

    int16_t tray_y = 204;
    gfx_fill_rect_a4(ctx, 0, tray_y, UI_W, (int16_t)(UI_H - tray_y), CM_BG_900, 14U);

    uint32_t cnt = ui_wp_count();
    if (cnt == 0U) return;
    int16_t tw = 50, th = 56, gap = 8;
    int16_t total_w = (int16_t)(cnt * tw + (cnt - 1U) * gap);
    int16_t tx0 = (int16_t)((UI_W - total_w) / 2);
    for (uint32_t i = 0U; i < cnt; i++) {
        int16_t tx = (int16_t)(tx0 + (int16_t)i * (tw + gap));
        int16_t ty = (int16_t)(tray_y + 10);
        ui_wp_draw_thumb(ctx, tx, ty, tw, th, i);
        if (i == s_wp_pick_idx) {
            gfx_rect_outline(ctx, (int16_t)(tx - 2), (int16_t)(ty - 2),
                             (int16_t)(tw + 4), (int16_t)(th + 4), CM_TEAL_A400);
            gfx_rect_outline(ctx, (int16_t)(tx - 1), (int16_t)(ty - 1),
                             (int16_t)(tw + 2), (int16_t)(th + 2), CM_TEAL_A400);
        }
    }

    const char *nm = ui_wp_name(s_wp_pick_idx);
    int16_t nw = gfx_measure_text(&g_font_sm, nm);
    gfx_draw_text(ctx, (int16_t)(UI_W / 2 - nw / 2), (int16_t)(tray_y + 72),
                  &g_font_sm, nm, CM_WHITE);
    ui_kit_draw_flat_btn(ctx, 48, (int16_t)(tray_y + 88), 144, 24,
                         "SET WALLPAPER", CM_TEAL_500, CM_WHITE, 0, 1);
}

int ui_wp_picker_touch(int ev, int16_t x, int16_t y) {
    if (ev != UI_EV_UP || !ui_srv_gesture_is_tap()) {
        return 1;
    }
    if (ui_pt_in(x, y, 0, UI_STATUS_H, 44, 38)) {
        ui_srv_go_back();
        return 1;
    }
    int16_t tray_y = 204;
    uint32_t cnt = ui_wp_count();
    if (cnt == 0U) return 1;
    int16_t tw = 50, th = 56, gap = 8;
    int16_t total_w = (int16_t)(cnt * tw + (cnt - 1U) * gap);
    int16_t tx0 = (int16_t)((UI_W - total_w) / 2);
    for (uint32_t i = 0U; i < cnt; i++) {
        int16_t tx = (int16_t)(tx0 + (int16_t)i * (tw + gap));
        if (ui_pt_in(x, y, tx, (int16_t)(tray_y + 8), tw, (int16_t)(th + 4))) {
            s_wp_pick_idx = i;
            ui_srv_invalidate();
            return 1;
        }
    }
    if (ui_pt_in(x, y, 48, (int16_t)(tray_y + 86), 144, 28)) {
        ui_wp_set(s_wp_pick_idx);
        ui_srv_toast("Wallpaper updated");
        ui_srv_go_back();
        return 1;
    }
    return 1;
}
