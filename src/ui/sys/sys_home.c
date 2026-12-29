/*
 * sys_home.c - Modular Android-style Home Launcher with 4x4 grid, dynamic pages,
 * bundled app widgets, drag/move/remove, edge-handle widget resize, and overlays.
 */

#include "ui_priv.h"
#include "ui_kit.h"

#include <stddef.h>

#define UI_HOME_MAX_PAGES  8U
#define UI_HOME_MAX_ITEMS  48U
#define UI_HOME_MAX_WIDGS  16U
#define HOME_HOLD_MS       420U
#define HOME_SNAP_MS       190U

enum home_item_kind {
    HITEM_APP = 0,
    HITEM_WIDGET
};

enum home_mode {
    HMODE_NORMAL = 0,
    HMODE_DRAG_ITEM,
    HMODE_EDIT_ITEM,
    HMODE_RESIZE_HANDLE,
    HMODE_MENU,
    HMODE_PICK_APP,
    HMODE_PICK_WIDGET,
    HMODE_PAGES,
    HMODE_PICK_DOCK
};

struct home_item {
    uint8_t                       used;
    uint8_t                       page;
    uint8_t                       col;
    uint8_t                       row;
    uint8_t                       cols;
    uint8_t                       rows;
    uint8_t                       kind; /* enum home_item_kind */
    const struct ui_app_manifest *app;
    const struct ui_widget_desc  *widget;
};

struct home_widg_choice {
    const struct ui_app_manifest *app;
    const struct ui_widget_desc  *widget;
};

static struct home_item s_items[UI_HOME_MAX_ITEMS];
static uint8_t          s_page_count = 2U;
static uint8_t          s_cur_page;
static int16_t          s_pan_x;
static int16_t          s_pan_tgt;
static uint8_t          s_pan_anim_active;
static int16_t          s_pan_anim_from;
static uint32_t         s_pan_anim_start_ms;

static void home_start_pan_anim(int16_t tgt) {
    s_pan_anim_from = s_pan_x;
    s_pan_tgt = tgt;
    if (s_pan_x != tgt) {
        s_pan_anim_start_ms = ui_srv_uptime_ms();
        s_pan_anim_active = 1U;
    } else {
        s_pan_anim_active = 0U;
    }
}

static enum home_mode   s_mode = HMODE_NORMAL;
static int16_t          s_selected_idx = -1;
static int8_t           s_dock_hot = -1;
static int16_t          s_tap_item = -1;
static uint8_t          s_menu_hot = 0xFFU;
static uint8_t          s_pick_scroll;
static uint8_t          s_dock_edit_slot;

/* Touch & hold tracking */
static uint8_t          s_touch_down;
static uint8_t          s_panning;
static uint8_t          s_hold_armed;
static uint32_t         s_hold_start_ms;
static int16_t          s_down_x;
static int16_t          s_down_y;
static int16_t          s_start_pan_x;
static int16_t          s_drag_x;
static int16_t          s_drag_y;
static uint8_t          s_drag_target_page;
static int8_t           s_drag_target_col;
static int8_t           s_drag_target_row;
static uint8_t          s_drag_valid;
static uint8_t          s_drag_over_trash;
static uint32_t         s_edge_hover_ms;
static uint8_t          s_resize_edge; /* 0=left, 1=right, 2=top, 3=bottom */
static uint8_t          s_resize_orig_col;
static uint8_t          s_resize_orig_row;
static uint8_t          s_resize_orig_cols;
static uint8_t          s_resize_orig_rows;

/* ---------- Launcher Search Bar Widget (Page 0 default, removable) ---------- */

static void search_w_render(struct gfx_ctx *ctx, const struct ui_rect *r,
                            uint8_t cols, uint8_t rows, int pressed) {
    (void)cols;
    (void)rows;
    const struct ui_theme *t = ui_theme_cur();
    int16_t cx = (int16_t)(r->x + 2);
    int16_t cy = (int16_t)(r->y + 12);
    int16_t cw = (int16_t)(r->w - 4);
    gfx_fill_rect_a4(ctx, cx, cy, cw, 28,
                     pressed ? t->accent : GFX_RGB(0x00, 0x00, 0x00),
                     pressed ? 6U : 9U);
    gfx_fill_rect_a4(ctx, cx, (int16_t)(cy + 27), cw, 1,
                     pressed ? t->accent : GFX_RGB(0xFF, 0xFF, 0xFF),
                     pressed ? 15U : 7U);
    gfx_draw_text_clipped(ctx, (int16_t)(cx + 10), (int16_t)(cy + 8),
                          (int16_t)(cw - 36), &g_font_ui_md, "Search Apps", t->text_sec);
    gfx_blit_a4(ctx, (int16_t)(cx + cw - 24), (int16_t)(cy + 4),
                &g_ic_menu_search, pressed ? t->text_pri : t->text_sec);
}

static int search_w_tap(const struct ui_rect *r, int16_t x, int16_t y,
                        uint8_t cols, uint8_t rows) {
    (void)r;
    (void)x;
    (void)y;
    (void)cols;
    (void)rows;
    ui_drawer_open_search();
    return 1;
}

static const struct ui_widget_desc s_search_widget = {
    "org.catfishos.launcher.search", "Search Bar",
    4U, 1U, 3U, 1U, 4U, 1U,
    search_w_render, search_w_tap
};

/* ---------- Grid Helpers ---------- */

static struct ui_rect item_rect_at(const struct home_item *it, int16_t page_x0) {
    struct ui_rect r;
    r.x = (int16_t)(page_x0 + UI_HOME_GRID_X0 + (int16_t)it->col * UI_HOME_CELL_W);
    r.y = (int16_t)(UI_HOME_GRID_Y0 + (int16_t)it->row * UI_HOME_CELL_H);
    r.w = (int16_t)((int16_t)it->cols * UI_HOME_CELL_W);
    r.h = (int16_t)((int16_t)it->rows * UI_HOME_CELL_H);
    return r;
}

static int grid_can_place(uint8_t page, uint8_t col, uint8_t row,
                          uint8_t cols, uint8_t rows, int ignore_idx) {
    if (page >= s_page_count || col + cols > UI_HOME_COLS || row + rows > UI_HOME_ROWS ||
        cols == 0U || rows == 0U) {
        return 0;
    }
    for (int i = 0; i < (int)UI_HOME_MAX_ITEMS; i++) {
        if (i == ignore_idx || !s_items[i].used || s_items[i].page != page) {
            continue;
        }
        const struct home_item *o = &s_items[i];
        int ox = (col < o->col + o->cols) && (col + cols > o->col);
        int oy = (row < o->row + o->rows) && (row + rows > o->row);
        if (ox && oy) {
            return 0;
        }
    }
    return 1;
}

static int grid_find_free(uint8_t page, uint8_t cols, uint8_t rows,
                          uint8_t *out_col, uint8_t *out_row) {
    for (uint8_t r = 0U; r < UI_HOME_ROWS; r++) {
        for (uint8_t c = 0U; c < UI_HOME_COLS; c++) {
            if (grid_can_place(page, c, r, cols, rows, -1)) {
                *out_col = c;
                *out_row = r;
                return 1;
            }
        }
    }
    return 0;
}

static int add_item(uint8_t page, uint8_t col, uint8_t row, uint8_t cols, uint8_t rows,
                    enum home_item_kind kind, const struct ui_app_manifest *app,
                    const struct ui_widget_desc *widget) {
    if (!grid_can_place(page, col, row, cols, rows, -1)) {
        return -1;
    }
    for (int i = 0; i < (int)UI_HOME_MAX_ITEMS; i++) {
        if (!s_items[i].used) {
            s_items[i].used = 1U;
            s_items[i].page = page;
            s_items[i].col = col;
            s_items[i].row = row;
            s_items[i].cols = cols;
            s_items[i].rows = rows;
            s_items[i].kind = (uint8_t)kind;
            s_items[i].app = app;
            s_items[i].widget = widget;
            return i;
        }
    }
    return -1;
}

static int place_item_auto(enum home_item_kind kind, const struct ui_app_manifest *app,
                           const struct ui_widget_desc *widget, uint8_t cols, uint8_t rows) {
    uint8_t c = 0U, r = 0U;
    if (grid_find_free(s_cur_page, cols, rows, &c, &r)) {
        return add_item(s_cur_page, c, r, cols, rows, kind, app, widget);
    }
    for (uint8_t p = 0U; p < s_page_count; p++) {
        if (grid_find_free(p, cols, rows, &c, &r)) {
            s_cur_page = p;
            s_pan_tgt = (int16_t)(-(int16_t)p * UI_W);
            s_pan_x = s_pan_tgt;
            s_pan_anim_active = 0U;
            return add_item(p, c, r, cols, rows, kind, app, widget);
        }
    }
    if (s_page_count < UI_HOME_MAX_PAGES) {
        uint8_t np = s_page_count++;
        s_cur_page = np;
        s_pan_tgt = (int16_t)(-(int16_t)np * UI_W);
        s_pan_x = s_pan_tgt;
        s_pan_anim_active = 0U;
        if (grid_find_free(np, cols, rows, &c, &r)) {
            return add_item(np, c, r, cols, rows, kind, app, widget);
        }
    }
    return -1;
}

static uint32_t collect_all_widgets(struct home_widg_choice *out, uint32_t max) {
    uint32_t cnt = 0U;
    if (cnt < max) {
        out[cnt].app = NULL;
        out[cnt].widget = &s_search_widget;
        cnt++;
    }
    uint32_t n_apps = ui_app_count();
    for (uint32_t a = 0U; a < n_apps && cnt < max; a++) {
        const struct ui_app_manifest *m = ui_app_manifest_at(a);
        if (m == NULL || m->widgets == NULL) {
            continue;
        }
        for (uint8_t w = 0U; w < m->widget_count && cnt < max; w++) {
            out[cnt].app = m;
            out[cnt].widget = &m->widgets[w];
            cnt++;
        }
    }
    return cnt;
}

static const struct ui_widget_desc *find_app_widget(const char *app_id, uint8_t widx) {
    const struct ui_app_manifest *m = ui_app_find_by_id(app_id);
    if (m != NULL && m->widgets != NULL && widx < m->widget_count) {
        return &m->widgets[widx];
    }
    return NULL;
}

int ui_home_add_app_shortcut(const struct ui_app_manifest *app) {
    if (app == NULL) {
        return -1;
    }
    return (place_item_auto(HITEM_APP, app, NULL, 1U, 1U) >= 0) ? 0 : -1;
}

int ui_home_is_on_p0(void) {
    return (s_cur_page == 0U && s_pan_x == 0) ? 1 : 0;
}

/* ---------- Lifecycle & Default Layout ---------- */

static void home_on_reset(void) {
    for (uint32_t i = 0U; i < UI_HOME_MAX_ITEMS; i++) {
        s_items[i].used = 0U;
    }
    s_page_count = 2U;
    s_cur_page = 0U;
    s_pan_x = 0;
    s_pan_tgt = 0;
    s_pan_anim_active = 0U;
    s_mode = HMODE_NORMAL;
    s_selected_idx = -1;
    s_dock_hot = -1;
    s_tap_item = -1;
    s_touch_down = 0U;

    const struct ui_app_manifest *m_set = ui_app_find_by_id("org.catfishos.settings");
    const struct ui_app_manifest *m_clk = ui_app_find_by_id("org.catfishos.clock");
    const struct ui_app_manifest *m_sys = ui_app_find_by_id("org.catfishos.sysmon");
    const struct ui_app_manifest *m_tch = ui_app_find_by_id("org.catfishos.touch");

    /* Page 0: Removable Search bar + Clock Analog Widget + 2 Shortcuts */
    (void)add_item(0U, 0U, 0U, 4U, 1U, HITEM_WIDGET, NULL, &s_search_widget);
    if (m_clk != NULL) {
        (void)add_item(0U, 0U, 1U, 4U, 2U, HITEM_WIDGET, m_clk,
                       find_app_widget("org.catfishos.clock", 0U));
    }
    if (m_set != NULL) {
        (void)add_item(0U, 1U, 3U, 1U, 1U, HITEM_APP, m_set, NULL);
    }
    if (m_clk != NULL) {
        (void)add_item(0U, 2U, 3U, 1U, 1U, HITEM_APP, m_clk, NULL);
    }

    /* Page 1: System Status Widget + Power Control Widget + 2 Shortcuts */
    if (m_sys != NULL) {
        (void)add_item(1U, 0U, 0U, 4U, 2U, HITEM_WIDGET, m_sys,
                       find_app_widget("org.catfishos.sysmon", 0U));
    }
    if (m_set != NULL) {
        (void)add_item(1U, 0U, 2U, 4U, 1U, HITEM_WIDGET, m_set,
                       find_app_widget("org.catfishos.settings", 0U));
    }
    if (m_sys != NULL) {
        (void)add_item(1U, 0U, 3U, 1U, 1U, HITEM_APP, m_sys, NULL);
    }
    if (m_tch != NULL) {
        (void)add_item(1U, 3U, 3U, 1U, 1U, HITEM_APP, m_tch, NULL);
    }
}

static void home_on_enter(void) {
    s_panning = 0U;
    s_touch_down = 0U;
    s_hold_armed = 0U;
    s_dock_hot = -1;
    s_tap_item = -1;
    s_menu_hot = 0xFFU;
    if (s_cur_page >= s_page_count) {
        s_cur_page = (uint8_t)(s_page_count - 1U);
    }
    s_pan_tgt = (int16_t)(-(int16_t)s_cur_page * UI_W);
    s_pan_x = s_pan_tgt;
    s_pan_anim_active = 0U;
    if (s_mode != HMODE_EDIT_ITEM) {
        s_mode = HMODE_NORMAL;
        s_selected_idx = -1;
    }
}

/* ---------- Hit Testing ---------- */

static int home_item_at(uint8_t page, int16_t x, int16_t y) {
    if (x < UI_HOME_GRID_X0 || y < UI_HOME_GRID_Y0) {
        return -1;
    }
    int16_t rx = (int16_t)(x - UI_HOME_GRID_X0);
    int16_t ry = (int16_t)(y - UI_HOME_GRID_Y0);
    if (rx >= (int16_t)(UI_HOME_COLS * UI_HOME_CELL_W) ||
        ry >= (int16_t)(UI_HOME_ROWS * UI_HOME_CELL_H)) {
        return -1;
    }
    uint8_t col = (uint8_t)(rx / UI_HOME_CELL_W);
    uint8_t row = (uint8_t)(ry / UI_HOME_CELL_H);
    for (int i = 0; i < (int)UI_HOME_MAX_ITEMS; i++) {
        if (!s_items[i].used || s_items[i].page != page) {
            continue;
        }
        const struct home_item *it = &s_items[i];
        if (col >= it->col && col < it->col + it->cols &&
            row >= it->row && row < it->row + it->rows) {
            return i;
        }
    }
    return -1;
}

static int resize_handle_hit(const struct home_item *it, int16_t x, int16_t y) {
    if (it == NULL || it->kind != (uint8_t)HITEM_WIDGET || it->widget == NULL) {
        return -1;
    }
    int resizable = (it->widget->min_cols < it->widget->max_cols) ||
                    (it->widget->min_rows < it->widget->max_rows);
    if (!resizable) {
        return -1;
    }
    struct ui_rect r = item_rect_at(it, 0);
    int can_w = (it->widget->min_cols < it->widget->max_cols);
    int can_h = (it->widget->min_rows < it->widget->max_rows);
    if (can_w) {
        if (ui_kit_pt_in(x, y, (int16_t)(r.x - 10), (int16_t)(r.y + r.h / 2 - 12), 20, 24)) {
            return 0; /* Left */
        }
        if (ui_kit_pt_in(x, y, (int16_t)(r.x + r.w - 10), (int16_t)(r.y + r.h / 2 - 12), 20, 24)) {
            return 1; /* Right */
        }
    }
    if (can_h) {
        if (ui_kit_pt_in(x, y, (int16_t)(r.x + r.w / 2 - 12), (int16_t)(r.y - 10), 24, 20)) {
            return 2; /* Top */
        }
        if (ui_kit_pt_in(x, y, (int16_t)(r.x + r.w / 2 - 12), (int16_t)(r.y + r.h - 10), 24, 20)) {
            return 3; /* Bottom */
        }
    }
    return -1;
}

/* ---------- Rendering ---------- */

static void render_edit_frame(struct gfx_ctx *ctx, const struct home_item *it, int16_t ox) {
    const struct ui_theme *t = ui_theme_cur();
    struct ui_rect r = item_rect_at(it, ox);
    gfx_rect_outline(ctx, r.x, r.y, r.w, r.h, t->accent);
    gfx_rect_outline(ctx, (int16_t)(r.x + 1), (int16_t)(r.y + 1),
                     (int16_t)(r.w - 2), (int16_t)(r.h - 2), t->accent);

    if (it->kind == (uint8_t)HITEM_WIDGET && it->widget != NULL) {
        int can_w = (it->widget->min_cols < it->widget->max_cols);
        int can_h = (it->widget->min_rows < it->widget->max_rows);
        int16_t mx = (int16_t)(r.x + r.w / 2);
        int16_t my = (int16_t)(r.y + r.h / 2);
        if (can_w) {
            gfx_fill_circle(ctx, r.x, my, 5, t->accent);
            gfx_fill_circle(ctx, (int16_t)(r.x + r.w), my, 5, t->accent);
        }
        if (can_h) {
            gfx_fill_circle(ctx, mx, r.y, 5, t->accent);
            gfx_fill_circle(ctx, mx, (int16_t)(r.y + r.h), 5, t->accent);
        }
    }
}

static void render_home_items(struct gfx_ctx *ctx, int16_t ox) {
    const struct ui_theme *t = ui_theme_cur();
    gfx_set_clip(ctx, ox, (int16_t)(UI_HOME_GRID_Y0 - 6), UI_W, (int16_t)(UI_DOCK_Y0 - 16));

    for (uint8_t p = 0U; p < s_page_count; p++) {
        int16_t px = (int16_t)(ox + s_pan_x + (int16_t)p * UI_W);
        if (px + UI_W <= 0 || px >= UI_W) {
            continue;
        }
        for (int i = 0; i < (int)UI_HOME_MAX_ITEMS; i++) {
            if (!s_items[i].used || s_items[i].page != p) {
                continue;
            }
            if ((s_mode == HMODE_DRAG_ITEM) && i == (int)s_selected_idx) {
                continue;
            }
            const struct home_item *it = &s_items[i];
            struct ui_rect r = item_rect_at(it, px);
            int pressed = (s_tap_item == i) ? 1 : 0;
            if (it->kind == (uint8_t)HITEM_APP && it->app != NULL) {
                ui_draw_app_shortcut(ctx, r.x, r.y, r.w, it->app, pressed);
            } else if (it->kind == (uint8_t)HITEM_WIDGET && it->widget != NULL &&
                       it->widget->render != NULL) {
                int16_t cx0 = (r.x < ox) ? ox : r.x;
                int16_t cx1 = (r.x + r.w > ox + UI_W) ? (int16_t)(ox + UI_W) : (int16_t)(r.x + r.w);
                gfx_set_clip(ctx, cx0, r.y, cx1, (int16_t)(r.y + r.h));
                it->widget->render(ctx, &r, it->cols, it->rows, pressed);
                gfx_set_clip(ctx, ox, (int16_t)(UI_HOME_GRID_Y0 - 6), UI_W, (int16_t)(UI_DOCK_Y0 - 16));
            }
            if ((s_mode == HMODE_EDIT_ITEM || s_mode == HMODE_RESIZE_HANDLE) &&
                i == (int)s_selected_idx && p == s_cur_page && s_pan_x == s_pan_tgt) {
                render_edit_frame(ctx, it, (int16_t)(ox + s_pan_x + (int16_t)p * UI_W));
            }
        }
    }

    if (s_mode == HMODE_DRAG_ITEM && s_selected_idx >= 0 &&
        s_items[s_selected_idx].used) {
        const struct home_item *it = &s_items[s_selected_idx];
        if (!s_drag_over_trash && s_drag_target_page == s_cur_page) {
            struct ui_rect tr;
            tr.x = (int16_t)(UI_HOME_GRID_X0 + (int16_t)s_drag_target_col * UI_HOME_CELL_W);
            tr.y = (int16_t)(UI_HOME_GRID_Y0 + (int16_t)s_drag_target_row * UI_HOME_CELL_H);
            tr.w = (int16_t)((int16_t)it->cols * UI_HOME_CELL_W);
            tr.h = (int16_t)((int16_t)it->rows * UI_HOME_CELL_H);
            uint16_t pcol = s_drag_valid ? t->accent : GFX_RGB(0xEE, 0x33, 0x22);
            gfx_fill_rect_a4(ctx, tr.x, tr.y, tr.w, tr.h, pcol, 4U);
            gfx_rect_outline(ctx, tr.x, tr.y, tr.w, tr.h, pcol);
        }

        struct ui_rect dr;
        dr.w = (int16_t)((int16_t)it->cols * UI_HOME_CELL_W);
        dr.h = (int16_t)((int16_t)it->rows * UI_HOME_CELL_H);
        dr.x = (int16_t)(s_drag_x - dr.w / 2);
        dr.y = (int16_t)(s_drag_y - dr.h / 2);
        gfx_fill_round_rect(ctx, dr.x, dr.y, dr.w, dr.h, 6, GFX_RGB(0x14, 0x18, 0x1E), 11U);
        if (it->kind == (uint8_t)HITEM_APP && it->app != NULL) {
            ui_draw_app_shortcut(ctx, dr.x, dr.y, dr.w, it->app, 1);
        } else if (it->widget != NULL && it->widget->render != NULL) {
            it->widget->render(ctx, &dr, it->cols, it->rows, 1);
        }
        gfx_rect_outline(ctx, dr.x, dr.y, dr.w, dr.h, t->accent);
    }

    gfx_set_clip(ctx, ox, UI_STATUSBAR_H, UI_W, UI_H);
}

static void render_edit_top_bar(struct gfx_ctx *ctx, int16_t ox) {
    const struct ui_theme *t = ui_theme_cur();
    gfx_fill_rect_a4(ctx, ox, UI_STATUSBAR_H, UI_W, 24, GFX_RGB(0x0A, 0x0A, 0x0A), 14U);
    gfx_fill_rect(ctx, ox, (int16_t)(UI_STATUSBAR_H + 24), UI_W, 1, t->divider);

    if (s_mode == HMODE_DRAG_ITEM) {
        uint16_t tcol = s_drag_over_trash ? GFX_RGB(0xEE, 0x33, 0x22) : GFX_RGB(0x28, 0x28, 0x28);
        gfx_fill_rect(ctx, ox, UI_STATUSBAR_H, UI_W, 24, tcol);
        ui_draw_centered_text(ctx, (int16_t)(ox + 120), (int16_t)(UI_STATUSBAR_H + 6),
                              &g_font_ui_sm, "DROP HERE TO REMOVE",
                              GFX_RGB(0xFF, 0xFF, 0xFF), GFX_RGB(0x00, 0x00, 0x00));
    } else {
        ui_kit_draw_key(ctx, (int16_t)(ox + 6), (int16_t)(UI_STATUSBAR_H + 2), 84, 20,
                        "REMOVE", GFX_RGB(0x44, 0x18, 0x18), GFX_RGB(0xFF, 0xAA, 0xAA), 0);
        ui_draw_centered_text(ctx, (int16_t)(ox + 124), (int16_t)(UI_STATUSBAR_H + 6),
                              &g_font_ui_sm, "DRAG / RESIZE", t->text_sec, GFX_RGB(0, 0, 0));
        ui_kit_draw_key(ctx, (int16_t)(ox + 168), (int16_t)(UI_STATUSBAR_H + 2), 66, 20,
                        "DONE", t->accent_dark, GFX_RGB(0xFF, 0xFF, 0xFF), 0);
    }
}

static void render_modal_overlay(struct gfx_ctx *ctx, int16_t ox) {
    const struct ui_theme *t = ui_theme_cur();
    gfx_fill_rect_a4(ctx, ox, UI_STATUSBAR_H, UI_W, UI_H - UI_STATUSBAR_H,
                     GFX_RGB(0x00, 0x00, 0x00), 12U);

    int16_t mx = (int16_t)(ox + 12);
    int16_t mw = UI_W - 24;
    if (s_mode == HMODE_MENU) {
        int16_t my = 68;
        int16_t mh = 198;
        gfx_fill_rect(ctx, mx, my, mw, mh, GFX_RGB(0x14, 0x14, 0x16));
        gfx_rect_outline(ctx, mx, my, mw, mh, t->accent);
        gfx_draw_text(ctx, (int16_t)(mx + 12), (int16_t)(my + 8), &g_font_ui_md,
                      "Customize Home", t->accent);
        gfx_fill_rect(ctx, mx, (int16_t)(my + 28), mw, 1, t->divider);

        static const char *const opts[4] = {
            "Add App Shortcut", "Add Widget", "Screens (+ / -)", "Wallpaper"
        };
        for (int i = 0; i < 4; i++) {
            int16_t ry = (int16_t)(my + 30 + i * 40);
            if (s_menu_hot == (uint8_t)i) {
                gfx_fill_rect_a4(ctx, mx, ry, mw, 39, t->accent, 4U);
            }
            gfx_draw_text(ctx, (int16_t)(mx + 14), (int16_t)(ry + 12), &g_font_ui_md,
                          opts[i], t->text_pri);
            gfx_fill_rect(ctx, (int16_t)(mx + 8), (int16_t)(ry + 39), (int16_t)(mw - 16), 1, t->divider);
        }
        return;
    }

    int16_t my = 40;
    int16_t mh = 264;
    gfx_fill_rect(ctx, mx, my, mw, mh, GFX_RGB(0x12, 0x12, 0x14));
    gfx_rect_outline(ctx, mx, my, mw, mh, t->accent);

    if (s_mode == HMODE_PICK_APP) {
        gfx_draw_text(ctx, (int16_t)(mx + 12), (int16_t)(my + 8), &g_font_ui_md,
                      "Add App Shortcut", t->accent);
        gfx_fill_rect(ctx, mx, (int16_t)(my + 28), mw, 1, t->divider);
        uint32_t cnt = ui_app_count();
        int16_t rh = (cnt > 0U) ? (int16_t)(232U / cnt) : 38;
        if (rh > 38) rh = 38;
        if (rh < 22) rh = 22;
        for (uint32_t i = 0U; i < cnt && i < 10U; i++) {
            int16_t ry = (int16_t)(my + 30 + (int16_t)(i * (uint32_t)rh));
            const struct ui_app_manifest *m = ui_app_manifest_at(i);
            if (s_menu_hot == (uint8_t)i) {
                gfx_fill_rect_a4(ctx, mx, ry, mw, (int16_t)(rh - 1), t->accent, 4U);
            }
            if (m->icon != NULL) {
                gfx_blit_rgb565_a4_half(ctx, (int16_t)(mx + 10), (int16_t)(ry + (rh - 18) / 2), m->icon);
            }
            gfx_draw_text(ctx, (int16_t)(mx + 36), (int16_t)(ry + (rh - 14) / 2), &g_font_ui_md,
                          m->label, t->text_pri);
            gfx_fill_rect(ctx, (int16_t)(mx + 8), (int16_t)(ry + rh - 1), (int16_t)(mw - 16), 1, t->divider);
        }
    } else if (s_mode == HMODE_PICK_WIDGET) {
        gfx_draw_text(ctx, (int16_t)(mx + 12), (int16_t)(my + 8), &g_font_ui_md,
                      "Add Widget", t->accent);
        gfx_fill_rect(ctx, mx, (int16_t)(my + 28), mw, 1, t->divider);
        struct home_widg_choice wlist[UI_HOME_MAX_WIDGS];
        uint32_t n = collect_all_widgets(wlist, UI_HOME_MAX_WIDGS);
        if (s_pick_scroll + 5U < n) {
            ui_kit_draw_key(ctx, (int16_t)(mx + mw - 54), (int16_t)(my + 4), 48, 20,
                            "MORE", GFX_RGB(0x20, 0x20, 0x20), t->accent, 0);
        } else if (s_pick_scroll > 0U) {
            ui_kit_draw_key(ctx, (int16_t)(mx + mw - 54), (int16_t)(my + 4), 48, 20,
                            "PREV", GFX_RGB(0x20, 0x20, 0x20), t->accent, 0);
        }
        for (uint32_t r = 0U; r < 5U && (s_pick_scroll + r) < n; r++) {
            uint32_t idx = s_pick_scroll + r;
            int16_t ry = (int16_t)(my + 32 + (int16_t)r * 45);
            if (s_menu_hot == (uint8_t)r) {
                gfx_fill_rect_a4(ctx, mx, ry, mw, 44, t->accent, 4U);
            }
            const struct ui_widget_desc *w = wlist[idx].widget;
            const char *owner = (wlist[idx].app != NULL) ? wlist[idx].app->label : "Launcher";
            char sub[32];
            size_t pos = 0U;
            ui_fmt_str(sub, sizeof(sub), &pos, owner);
            ui_fmt_str(sub, sizeof(sub), &pos, " | ");
            ui_fmt_u32(sub, sizeof(sub), &pos, w->def_cols);
            ui_fmt_ch(sub, sizeof(sub), &pos, 'x');
            ui_fmt_u32(sub, sizeof(sub), &pos, w->def_rows);
            gfx_draw_text_clipped(ctx, (int16_t)(mx + 12), (int16_t)(ry + 6), (int16_t)(mw - 24),
                                  &g_font_ui_md, w->title, t->text_pri);
            gfx_draw_text_clipped(ctx, (int16_t)(mx + 12), (int16_t)(ry + 24), (int16_t)(mw - 24),
                                  &g_font_ui_sm, sub, t->text_sec);
            gfx_fill_rect(ctx, (int16_t)(mx + 8), (int16_t)(ry + 44), (int16_t)(mw - 16), 1, t->divider);
        }
        } else if (s_mode == HMODE_PICK_DOCK) {
        char dtit[20];
        size_t pos = 0U;
        ui_fmt_str(dtit, sizeof(dtit), &pos, "Dock Slot ");
        ui_fmt_u32(dtit, sizeof(dtit), &pos, (uint32_t)(s_dock_edit_slot + 1U));
        gfx_draw_text(ctx, (int16_t)(mx + 12), (int16_t)(my + 8), &g_font_ui_md,
                      dtit, t->accent);
        gfx_fill_rect(ctx, mx, (int16_t)(my + 28), mw, 1, t->divider);

        const struct ui_app_manifest *cur_d = ui_dock_manifest_at(s_dock_edit_slot);
        uint32_t cnt = ui_app_count();
        uint32_t rows = cnt + 1U;
        int16_t rh = (int16_t)(232U / rows);
        if (rh > 33) rh = 33;
        if (rh < 22) rh = 22;
        for (uint32_t i = 0U; i <= cnt && i < 10U; i++) {
            int16_t ry = (int16_t)(my + 30 + (int16_t)(i * (uint32_t)rh));
            const struct ui_app_manifest *m = (i < cnt) ? ui_app_manifest_at(i) : NULL;
            int is_cur = (m == cur_d);
            if (s_menu_hot == (uint8_t)i) {
                gfx_fill_rect_a4(ctx, mx, ry, mw, (int16_t)(rh - 1), t->accent, 4U);
            }
            if (m != NULL) {
                if (m->icon != NULL) {
                    gfx_blit_rgb565_a4_half(ctx, (int16_t)(mx + 10), (int16_t)(ry + (rh - 18) / 2), m->icon);
                }
                gfx_draw_text(ctx, (int16_t)(mx + 36), (int16_t)(ry + (rh - 14) / 2), &g_font_ui_md,
                              m->label, is_cur ? t->accent : t->text_pri);
            } else {
                gfx_draw_text(ctx, (int16_t)(mx + 14), (int16_t)(ry + (rh - 14) / 2), &g_font_ui_md,
                              "Empty (Clear slot)", GFX_RGB(0xEE, 0x77, 0x66));
            }
            gfx_fill_rect(ctx, (int16_t)(mx + 8), (int16_t)(ry + rh - 1), (int16_t)(mw - 16), 1, t->divider);
        }
    } else if (s_mode == HMODE_PAGES) {
        gfx_draw_text(ctx, (int16_t)(mx + 12), (int16_t)(my + 8), &g_font_ui_md,
                      "Home Screens", t->accent);
        if (s_page_count < UI_HOME_MAX_PAGES) {
            ui_kit_draw_key(ctx, (int16_t)(mx + mw - 68), (int16_t)(my + 4), 62, 22,
                            "+ ADD", t->accent_dark, GFX_RGB(0xFF, 0xFF, 0xFF), 0);
        }
        gfx_fill_rect(ctx, mx, (int16_t)(my + 30), mw, 1, t->divider);

        for (uint8_t p = 0U; p < s_page_count; p++) {
            int col = p & 1;
            int row = p >> 1;
            int16_t cx = (int16_t)(mx + 10 + col * 99);
            int16_t cy = (int16_t)(my + 38 + row * 54);
            uint16_t bg = (p == s_cur_page) ? GFX_RGB(0x18, 0x26, 0x30) : GFX_RGB(0x1B, 0x1B, 0x1D);
            gfx_fill_rect(ctx, cx, cy, 94, 46, bg);
            gfx_rect_outline(ctx, cx, cy, 94, 46, (p == s_cur_page) ? t->accent : t->divider);

            char lbl[12];
            size_t pos = 0U;
            ui_fmt_str(lbl, sizeof(lbl), &pos, "Screen ");
            ui_fmt_u32(lbl, sizeof(lbl), &pos, (uint32_t)(p + 1U));
            gfx_draw_text(ctx, (int16_t)(cx + 8), (int16_t)(cy + 8), &g_font_ui_sm,
                          lbl, t->text_pri);

            uint32_t icnt = 0U;
            for (int k = 0; k < (int)UI_HOME_MAX_ITEMS; k++) {
                if (s_items[k].used && s_items[k].page == p) {
                    icnt++;
                }
            }
            pos = 0U;
            ui_fmt_u32(lbl, sizeof(lbl), &pos, icnt);
            ui_fmt_str(lbl, sizeof(lbl), &pos, " items");
            gfx_draw_text(ctx, (int16_t)(cx + 8), (int16_t)(cy + 24), &g_font_ui_sm,
                          lbl, t->text_sec);

            if (s_page_count > 1U) {
                ui_draw_centered_text(ctx, (int16_t)(cx + 82), (int16_t)(cy + 6),
                                      &g_font_ui_sm, "X", GFX_RGB(0xEE, 0x55, 0x44), GFX_RGB(0, 0, 0));
            }
        }
    }
}

static void home_on_render(struct gfx_ctx *ctx, int16_t ox, int16_t oy) {
    (void)oy;
    const struct ui_theme *t = ui_theme_cur();
    gfx_set_clip(ctx, ox, UI_STATUSBAR_H, UI_W, UI_H);
    ui_draw_wallpaper_band_to(ctx, UI_STATUSBAR_H, UI_H);

    render_home_items(ctx, ox);

    /* Dynamic page indicator + Customize "+" pill above dock */
    int16_t bar_x0 = (int16_t)(ox + 12);
    int16_t bar_w = UI_W - 44; /* Reserve 24 px on right for '+' customize button */
    gfx_fill_rect_a4(ctx, bar_x0, 260, bar_w, 1, GFX_RGB(0xFF, 0xFF, 0xFF), 4U);
    if (s_page_count > 0U) {
        int16_t seg_w = (int16_t)(bar_w / (int16_t)s_page_count);
        if (seg_w < 8) {
            seg_w = 8;
        }
        int16_t ind_x = (int16_t)(bar_x0 + ((-s_pan_x * seg_w) / UI_W));
        if (ind_x < bar_x0) {
            ind_x = bar_x0;
        }
        if (ind_x + seg_w > bar_x0 + bar_w) {
            ind_x = (int16_t)(bar_x0 + bar_w - seg_w);
        }
        gfx_fill_rect(ctx, ind_x, 259, seg_w, 3, t->accent);
    }
    gfx_draw_text_shadow(ctx, (int16_t)(ox + UI_W - 22), 253, &g_font_ui_md, "+",
                         t->accent, GFX_RGB(0, 0, 0));

    /* Translucent AOSP Holo Dock */
    gfx_fill_grad_v_a4(ctx, ox, UI_DOCK_Y0, UI_W, UI_DOCK_H,
                       GFX_RGB(0x00, 0x00, 0x00), 8, 14);
    gfx_fill_rect_a4(ctx, ox, UI_DOCK_Y0, UI_W, 1, GFX_RGB(0xFF, 0xFF, 0xFF), 2);

    for (uint32_t i = 0U; i < 5U; i++) {
        int16_t dx = (int16_t)(ox + (int16_t)(i * 48U));
        if (s_dock_hot == (int8_t)i) {
            gfx_fill_circle_soft(ctx, (int16_t)(dx + 24), (int16_t)(UI_DOCK_Y0 + 24),
                                 22, t->accent, 9);
        }
        const struct ui_app_manifest *dapp = ui_dock_manifest_at(i);
        if (i == 2U) {
            gfx_blit_a4(ctx, (int16_t)(dx + (48 - (int16_t)g_ic_all_apps.w) / 2),
                        (int16_t)(UI_DOCK_Y0 + (UI_DOCK_H - (int16_t)g_ic_all_apps.h) / 2),
                        &g_ic_all_apps, t->text_pri);
        } else if (dapp != NULL && dapp->icon != NULL) {
            const struct gfx_icon_rgb565 *ic = dapp->icon;
            gfx_blit_rgb565_a4(ctx, (int16_t)(dx + (48 - (int16_t)ic->w) / 2),
                               (int16_t)(UI_DOCK_Y0 + (UI_DOCK_H - (int16_t)ic->h) / 2), ic);
        } else {
            gfx_round_rect_outline(ctx, (int16_t)(dx + 10), (int16_t)(UI_DOCK_Y0 + 10),
                                   28, 28, 6, t->divider);
            ui_draw_centered_text(ctx, (int16_t)(dx + 24), (int16_t)(UI_DOCK_Y0 + 16),
                                  &g_font_ui_md, "+", t->text_sec, GFX_RGB(0, 0, 0));
        }
    }

    if (s_mode == HMODE_DRAG_ITEM || s_mode == HMODE_EDIT_ITEM || s_mode == HMODE_RESIZE_HANDLE) {
        render_edit_top_bar(ctx, ox);
    } else if (s_mode >= HMODE_MENU) {
        render_modal_overlay(ctx, ox);
    }
    gfx_reset_clip(ctx);
}

/* ---------- Drag & Resize State Helpers ---------- */

static void update_drag_target(int16_t x, int16_t y) {
    s_drag_x = x;
    s_drag_y = y;
    s_drag_over_trash = (y < UI_STATUSBAR_H + 28) ? 1U : 0U;

    if (s_selected_idx < 0 || !s_items[s_selected_idx].used) {
        s_drag_valid = 0U;
        return;
    }
    const struct home_item *it = &s_items[s_selected_idx];
    int16_t cx = (int16_t)(x - ((int16_t)it->cols * UI_HOME_CELL_W) / 2 + (UI_HOME_CELL_W / 2));
    int16_t cy = (int16_t)(y - ((int16_t)it->rows * UI_HOME_CELL_H) / 2 + (UI_HOME_CELL_H / 2));
    int32_t col = ((int32_t)cx - UI_HOME_GRID_X0) / UI_HOME_CELL_W;
    int32_t row = ((int32_t)cy - UI_HOME_GRID_Y0) / UI_HOME_CELL_H;
    if (col < 0) {
        col = 0;
    }
    if (col + (int32_t)it->cols > (int32_t)UI_HOME_COLS) {
        col = (int32_t)UI_HOME_COLS - (int32_t)it->cols;
    }
    if (row < 0) {
        row = 0;
    }
    if (row + (int32_t)it->rows > (int32_t)UI_HOME_ROWS) {
        row = (int32_t)UI_HOME_ROWS - (int32_t)it->rows;
    }

    s_drag_target_page = s_cur_page;
    s_drag_target_col = (int8_t)col;
    s_drag_target_row = (int8_t)row;
    s_drag_valid = (uint8_t)grid_can_place(s_cur_page, (uint8_t)col, (uint8_t)row,
                                           it->cols, it->rows, s_selected_idx);

    uint32_t now = ui_srv_uptime_ms();
    if (x < 14 && s_cur_page > 0U) {
        if (s_edge_hover_ms == 0U) {
            s_edge_hover_ms = now;
        } else if ((now - s_edge_hover_ms) >= 350U) {
            s_cur_page--;
            s_pan_tgt = (int16_t)(-(int16_t)s_cur_page * UI_W);
            s_pan_x = s_pan_tgt;
            s_pan_anim_active = 0U;
            s_edge_hover_ms = now;
        }
    } else if (x >= UI_W - 14 && (s_cur_page + 1U < s_page_count || s_page_count < UI_HOME_MAX_PAGES)) {
        if (s_edge_hover_ms == 0U) {
            s_edge_hover_ms = now;
        } else if ((now - s_edge_hover_ms) >= 350U) {
            if (s_cur_page + 1U >= s_page_count) {
                s_page_count++;
            }
            s_cur_page++;
            s_pan_tgt = (int16_t)(-(int16_t)s_cur_page * UI_W);
            s_pan_x = s_pan_tgt;
            s_pan_anim_active = 0U;
            s_edge_hover_ms = now;
        }
    } else {
        s_edge_hover_ms = 0U;
    }
}

static void apply_resize_drag(int16_t x, int16_t y) {
    if (s_selected_idx < 0 || !s_items[s_selected_idx].used) {
        return;
    }
    struct home_item *it = &s_items[s_selected_idx];
    if (it->widget == NULL) {
        return;
    }
    const struct ui_widget_desc *w = it->widget;
    int32_t dx_cells = (x - s_down_x) / (UI_HOME_CELL_W / 2);
    int32_t dy_cells = (y - s_down_y) / (UI_HOME_CELL_H / 2);
    /* Step full cell when half+ moved */
    dx_cells = (dx_cells > 0) ? ((dx_cells + 1) / 2) : ((dx_cells - 1) / 2);
    dy_cells = (dy_cells > 0) ? ((dy_cells + 1) / 2) : ((dy_cells - 1) / 2);

    int32_t nc = s_resize_orig_col;
    int32_t nr = s_resize_orig_row;
    int32_t ncw = s_resize_orig_cols;
    int32_t nrh = s_resize_orig_rows;

    if (s_resize_edge == 1U) {
        ncw += dx_cells;
    } else if (s_resize_edge == 0U) {
        nc += dx_cells;
        ncw -= dx_cells;
    } else if (s_resize_edge == 3U) {
        nrh += dy_cells;
    } else if (s_resize_edge == 2U) {
        nr += dy_cells;
        nrh -= dy_cells;
    }

    if (ncw < (int32_t)w->min_cols) {
        if (s_resize_edge == 0U) {
            nc -= ((int32_t)w->min_cols - ncw);
        }
        ncw = w->min_cols;
    }
    if (ncw > (int32_t)w->max_cols) {
        if (s_resize_edge == 0U) {
            nc += (ncw - (int32_t)w->max_cols);
        }
        ncw = w->max_cols;
    }
    if (nrh < (int32_t)w->min_rows) {
        if (s_resize_edge == 2U) {
            nr -= ((int32_t)w->min_rows - nrh);
        }
        nrh = w->min_rows;
    }
    if (nrh > (int32_t)w->max_rows) {
        if (s_resize_edge == 2U) {
            nr += (nrh - (int32_t)w->max_rows);
        }
        nrh = w->max_rows;
    }
    if (nc >= 0 && nr >= 0 &&
        grid_can_place(it->page, (uint8_t)nc, (uint8_t)nr,
                       (uint8_t)ncw, (uint8_t)nrh, s_selected_idx)) {
        if (it->col != (uint8_t)nc || it->row != (uint8_t)nr ||
            it->cols != (uint8_t)ncw || it->rows != (uint8_t)nrh) {
            it->col = (uint8_t)nc;
            it->row = (uint8_t)nr;
            it->cols = (uint8_t)ncw;
            it->rows = (uint8_t)nrh;
            ui_request_render();
        }
    }
}

/* ---------- Modal Input Handling ---------- */

static int modal_on_input(const struct ipc_msg *msg) {
    if (msg->type == IPC_MSG_TOUCH_DOWN) {
        int16_t x = (int16_t)msg->arg[0];
        int16_t y = (int16_t)msg->arg[1];
        s_menu_hot = 0xFFU;
        if (s_mode == HMODE_MENU) {
            if (x >= 12 && x < UI_W - 12 && y >= 98 && y < 258) {
                s_menu_hot = (uint8_t)((y - 98) / 40);
                ui_request_render();
            }
        } else if (s_mode == HMODE_PICK_APP) {
            uint32_t cnt = ui_app_count();
            int16_t rh = (cnt > 0U) ? (int16_t)(232U / cnt) : 38;
            if (rh > 38) rh = 38;
            if (rh < 22) rh = 22;
            if (x >= 12 && x < UI_W - 12 && y >= 70 && y < 302) {
                uint8_t r = (uint8_t)((y - 70) / rh);
                if (r < cnt && r < 10U) {
                    s_menu_hot = r;
                    ui_request_render();
                }
            }
        } else if (s_mode == HMODE_PICK_DOCK) {
            uint32_t cnt = ui_app_count();
            int16_t rh = (int16_t)(232U / (cnt + 1U));
            if (rh > 33) rh = 33;
            if (rh < 22) rh = 22;
            if (x >= 12 && x < UI_W - 12 && y >= 70 && y < 302) {
                uint8_t r = (uint8_t)((y - 70) / rh);
                if (r <= cnt && r < 10U) {
                    s_menu_hot = r;
                    ui_request_render();
                }
            }
        } else if (s_mode == HMODE_PICK_WIDGET) {
            if (x >= 12 && x < UI_W - 12 && y >= 72 && y < 297) {
                s_menu_hot = (uint8_t)((y - 72) / 45);
                ui_request_render();
            }
        }
        return 1;
    }

    if (msg->type == IPC_MSG_TOUCH_UP) {
        int16_t x = (int16_t)msg->arg[0];
        int16_t y = (int16_t)msg->arg[1];
        uint8_t hot = s_menu_hot;
        s_menu_hot = 0xFFU;

        if (s_mode == HMODE_MENU) {
            if (x < 12 || x >= UI_W - 12 || y < 68 || y >= 266) {
                s_mode = HMODE_NORMAL;
            } else if (hot < 4U && y >= 98 && (uint8_t)((y - 98) / 40) == hot) {
                if (hot == 0U) {
                    s_mode = HMODE_PICK_APP;
                } else if (hot == 1U) {
                    s_pick_scroll = 0U;
                    s_mode = HMODE_PICK_WIDGET;
                } else if (hot == 2U) {
                    s_mode = HMODE_PAGES;
                } else {
                    s_mode = HMODE_NORMAL;
                    ui_srv_open_wallpaper_picker();
                    return 1;
                }
            }
            ui_request_render();
            return 1;
        }

        if (s_mode == HMODE_PICK_APP) {
            uint32_t cnt = ui_app_count();
            int16_t rh = (cnt > 0U) ? (int16_t)(232U / cnt) : 38;
            if (rh > 38) rh = 38;
            if (rh < 22) rh = 22;
            if (x < 12 || x >= UI_W - 12 || y < 40 || y >= 304) {
                s_mode = HMODE_MENU;
            } else if (hot < cnt && hot < 10U && y >= 70 &&
                       (uint8_t)((y - 70) / rh) == hot) {
                const struct ui_app_manifest *app = ui_app_manifest_at(hot);
                if (ui_home_add_app_shortcut(app) == 0) {
                    ui_show_toast("Shortcut added");
                } else {
                    ui_show_toast("No space on screens");
                }
                s_mode = HMODE_NORMAL;
            }
            ui_request_render();
            return 1;
        }

        if (s_mode == HMODE_PICK_DOCK) {
            uint32_t cnt = ui_app_count();
            int16_t rh = (int16_t)(232U / (cnt + 1U));
            if (rh > 33) rh = 33;
            if (rh < 22) rh = 22;
            if (x < 12 || x >= UI_W - 12 || y < 40 || y >= 304) {
                s_mode = HMODE_NORMAL;
            } else if (hot <= cnt && hot < 10U && y >= 70 &&
                       (uint8_t)((y - 70) / rh) == hot) {
                if (hot < cnt) {
                    const struct ui_app_manifest *m = ui_app_manifest_at(hot);
                    ui_dock_set_slot(s_dock_edit_slot, m);
                    ui_show_toast("Dock updated");
                } else {
                    ui_dock_set_slot(s_dock_edit_slot, NULL);
                    ui_show_toast("Dock slot cleared");
                }
                s_mode = HMODE_NORMAL;
            }
            ui_request_render();
            return 1;
        }

        if (s_mode == HMODE_PICK_WIDGET) {
            struct home_widg_choice wlist[UI_HOME_MAX_WIDGS];
            uint32_t n = collect_all_widgets(wlist, UI_HOME_MAX_WIDGS);
            if (x >= UI_W - 70 && y >= 42 && y < 68) {
                if (s_pick_scroll + 5U < n) {
                    s_pick_scroll = (uint8_t)(s_pick_scroll + 5U);
                } else {
                    s_pick_scroll = 0U;
                }
            } else if (x < 12 || x >= UI_W - 12 || y < 40 || y >= 304) {
                s_mode = HMODE_MENU;
            } else if (hot < 5U && (uint32_t)(s_pick_scroll + hot) < n &&
                       y >= 72 && (uint8_t)((y - 72) / 45) == hot) {
                const struct home_widg_choice *wc = &wlist[s_pick_scroll + hot];
                if (place_item_auto(HITEM_WIDGET, wc->app, wc->widget,
                                    wc->widget->def_cols, wc->widget->def_rows) >= 0) {
                    ui_show_toast("Widget added");
                } else {
                    ui_show_toast("No space for widget");
                }
                s_mode = HMODE_NORMAL;
            }
            ui_request_render();
            return 1;
        }

        if (s_mode == HMODE_PAGES) {
            if (x >= UI_W - 84 && y >= 42 && y < 68) {
                if (s_page_count < UI_HOME_MAX_PAGES) {
                    s_cur_page = s_page_count++;
                    s_pan_tgt = (int16_t)(-(int16_t)s_cur_page * UI_W);
                    s_pan_x = s_pan_tgt;
                    s_pan_anim_active = 0U;
                    ui_show_toast("Screen added");
                }
                ui_request_render();
                return 1;
            }
            if (x < 12 || x >= UI_W - 12 || y < 40 || y >= 304) {
                s_mode = HMODE_MENU;
                ui_request_render();
                return 1;
            }
            for (uint8_t p = 0U; p < s_page_count; p++) {
                int col = p & 1;
                int row = p >> 1;
                int16_t cx = (int16_t)(22 + col * 99);
                int16_t cy = (int16_t)(78 + row * 54);
                if (ui_kit_pt_in(x, y, cx, cy, 94, 46)) {
                    if (s_page_count > 1U && x >= cx + 70 && y < cy + 22) {
                        for (int k = 0; k < (int)UI_HOME_MAX_ITEMS; k++) {
                            if (!s_items[k].used) {
                                continue;
                            }
                            if (s_items[k].page == p) {
                                s_items[k].used = 0U;
                            } else if (s_items[k].page > p) {
                                s_items[k].page--;
                            }
                        }
                        s_page_count--;
                        if (s_cur_page >= s_page_count) {
                            s_cur_page = (uint8_t)(s_page_count - 1U);
                        }
                        s_pan_tgt = (int16_t)(-(int16_t)s_cur_page * UI_W);
                        s_pan_x = s_pan_tgt;
                        s_pan_anim_active = 0U;
                        ui_show_toast("Screen removed");
                    } else {
                        s_cur_page = p;
                        s_pan_tgt = (int16_t)(-(int16_t)p * UI_W);
                        s_pan_x = s_pan_tgt;
                        s_pan_anim_active = 0U;
                        s_mode = HMODE_NORMAL;
                    }
                    ui_request_render();
                    return 1;
                }
            }
        }
        return 1;
    }
    return 1;
}

/* ---------- Main Input Handler ---------- */

static int home_on_input(const struct ipc_msg *msg) {
    if (msg->type == IPC_MSG_TOUCHKEY_DOWN && msg->arg[0] == UI_BEZEL_MENU) {
        if (s_mode == HMODE_NORMAL) {
            s_mode = HMODE_MENU;
        } else {
            s_mode = HMODE_NORMAL;
            s_selected_idx = -1;
        }
        ui_request_render();
        return 1;
    }

    if (s_mode >= HMODE_MENU) {
        return modal_on_input(msg);
    }

    if (msg->type == IPC_MSG_TOUCH_DOWN) {
        int16_t x = (int16_t)msg->arg[0];
        int16_t y = (int16_t)msg->arg[1];
        s_touch_down = 1U;
        s_panning = 0U;
        s_down_x = x;
        s_down_y = y;
        s_start_pan_x = s_pan_x;
        s_pan_anim_active = 0U;

        if (s_mode == HMODE_EDIT_ITEM && s_selected_idx >= 0 &&
            s_items[s_selected_idx].used) {
            if (y < UI_STATUSBAR_H + 26) {
                if (x < 96) {
                    s_items[s_selected_idx].used = 0U;
                    s_selected_idx = -1;
                    s_mode = HMODE_NORMAL;
                    s_touch_down = 0U;
                    ui_show_toast("Removed");
                    ui_request_render();
                    return 1;
                }
                if (x >= 164) {
                    s_selected_idx = -1;
                    s_mode = HMODE_NORMAL;
                    s_touch_down = 0U;
                    ui_request_render();
                    return 1;
                }
                return 1;
            }
            int rh = resize_handle_hit(&s_items[s_selected_idx], x, y);
            if (rh >= 0) {
                s_mode = HMODE_RESIZE_HANDLE;
                s_resize_edge = (uint8_t)rh;
                s_resize_orig_col = s_items[s_selected_idx].col;
                s_resize_orig_row = s_items[s_selected_idx].row;
                s_resize_orig_cols = s_items[s_selected_idx].cols;
                s_resize_orig_rows = s_items[s_selected_idx].rows;
                return 1;
            }
            if (home_item_at(s_cur_page, x, y) == (int)s_selected_idx) {
                s_hold_armed = 1U;
                s_hold_start_ms = ui_srv_uptime_ms() - HOME_HOLD_MS; /* Ready to drag immediately */
                update_drag_target(x, y);
                return 1;
            }
            s_selected_idx = -1;
            s_mode = HMODE_NORMAL;
        }

        if (y >= UI_DOCK_Y0) {
            uint32_t slot = (uint32_t)x / 48U;
            s_dock_hot = (slot < 5U) ? (int8_t)slot : -1;
            if (slot != 2U && slot < 5U) {
                s_hold_armed = 1U;
                s_hold_start_ms = ui_srv_uptime_ms();
                ui_request_anim();
            }
            if (s_dock_hot >= 0) {
                ui_request_render();
            }
            return 1;
        }

        s_tap_item = (int16_t)home_item_at(s_cur_page, x, y);
        s_hold_armed = 1U;
        s_hold_start_ms = ui_srv_uptime_ms();
        ui_request_anim();
        if (s_tap_item >= 0) {
            ui_request_render();
        }
        return 1;
    }

    if (msg->type == IPC_MSG_TOUCH_MOVE && s_touch_down) {
        int16_t x = (int16_t)msg->arg[0];
        int16_t y = (int16_t)msg->arg[1];

        if (s_mode == HMODE_RESIZE_HANDLE) {
            apply_resize_drag(x, y);
            return 1;
        }

        if (s_mode == HMODE_EDIT_ITEM && s_hold_armed &&
            (ui_abs16((int16_t)(x - s_down_x)) > UI_DRAG_SLOP ||
             ui_abs16((int16_t)(y - s_down_y)) > UI_DRAG_SLOP)) {
            s_hold_armed = 0U;
            s_mode = HMODE_DRAG_ITEM;
        }

        if (s_mode == HMODE_DRAG_ITEM) {
            update_drag_target(x, y);
            ui_request_render();
            return 1;
        }

        int16_t dx = (int16_t)(x - s_down_x);
        int16_t dy = (int16_t)(y - s_down_y);
        if (!s_panning) {
            if (ui_abs16(dx) > UI_DRAG_SLOP || ui_abs16(dy) > UI_DRAG_SLOP) {
                s_hold_armed = 0U;
                s_tap_item = -1;
                s_dock_hot = -1;
                if (s_down_y >= UI_HOME_GRID_Y0 - 4 && s_down_y < UI_DOCK_Y0 &&
                    ui_abs16(dx) >= ui_abs16(dy)) {
                    s_panning = 1U;
                } else {
                    s_touch_down = 0U;
                    ui_request_render();
                    return 1;
                }
            }
        }
        if (s_panning) {
            int32_t min_pan = -(int32_t)(s_page_count - 1U) * UI_W - 24;
            int32_t pan = (int32_t)s_start_pan_x + dx;
            if (pan > 24) {
                pan = 24;
            }
            if (pan < min_pan) {
                pan = min_pan;
            }
            s_pan_x = (int16_t)pan;
            ui_request_render();
        }
        return 1;
    }

    if (msg->type == IPC_MSG_TOUCH_UP && s_touch_down) {
        int16_t x = (int16_t)msg->arg[0];
        int16_t y = (int16_t)msg->arg[1];
        s_touch_down = 0U;
        s_hold_armed = 0U;

        if (s_mode == HMODE_RESIZE_HANDLE) {
            s_mode = HMODE_EDIT_ITEM;
            ui_request_render();
            return 1;
        }

        if (s_mode == HMODE_DRAG_ITEM) {
            if (s_selected_idx >= 0 && s_items[s_selected_idx].used) {
                if (s_drag_over_trash) {
                    s_items[s_selected_idx].used = 0U;
                    s_selected_idx = -1;
                    s_mode = HMODE_NORMAL;
                    ui_show_toast("Removed");
                } else {
                    if (s_drag_valid) {
                        s_items[s_selected_idx].page = s_drag_target_page;
                        s_items[s_selected_idx].col = (uint8_t)s_drag_target_col;
                        s_items[s_selected_idx].row = (uint8_t)s_drag_target_row;
                    } else if (s_cur_page != s_items[s_selected_idx].page) {
                        s_cur_page = s_items[s_selected_idx].page;
                        s_pan_tgt = (int16_t)(-(int16_t)s_cur_page * UI_W);
                        s_pan_x = s_pan_tgt;
                        s_pan_anim_active = 0U;
                    }
                    s_mode = HMODE_EDIT_ITEM;
                }
                while (s_page_count > 1U) {
                    int has_item = 0;
                    uint8_t last = (uint8_t)(s_page_count - 1U);
                    for (int k = 0; k < (int)UI_HOME_MAX_ITEMS; k++) {
                        if (s_items[k].used && s_items[k].page == last) {
                            has_item = 1;
                            break;
                        }
                    }
                    if (has_item) {
                        break;
                    }
                    s_page_count--;
                }
                if (s_cur_page >= s_page_count) {
                    s_cur_page = (uint8_t)(s_page_count - 1U);
                    s_pan_tgt = (int16_t)(-(int16_t)s_cur_page * UI_W);
                    s_pan_x = s_pan_tgt;
                    s_pan_anim_active = 0U;
                }
            } else {
                s_mode = HMODE_NORMAL;
            }
            ui_request_render();
            return 1;
        }

        int8_t dhot = s_dock_hot;
        int16_t titem = s_tap_item;
        uint8_t was_pan = s_panning;
        s_dock_hot = -1;
        s_tap_item = -1;
        s_panning = 0U;

        if (was_pan) {
            int16_t dx = (int16_t)(x - s_down_x);
            if (dx < -32 && s_cur_page + 1U < s_page_count) {
                s_cur_page++;
            } else if (dx > 32 && s_cur_page > 0U) {
                s_cur_page--;
            } else {
                int32_t nearest = (-s_pan_x + UI_W / 2) / UI_W;
                if (nearest < 0) {
                    nearest = 0;
                }
                if (nearest >= (int32_t)s_page_count) {
                    nearest = (int32_t)s_page_count - 1;
                }
                s_cur_page = (uint8_t)nearest;
            }
            home_start_pan_anim((int16_t)(-(int16_t)s_cur_page * UI_W));
            ui_request_anim();
            return 1;
        }

        if (dhot >= 0 && y >= UI_DOCK_Y0 && (int)(x / 48) == (int)dhot) {
            struct ui_rect dr = { (int16_t)(dhot * 48), UI_DOCK_Y0, 48, UI_DOCK_H };
            const struct ui_app_manifest *dapp = ui_dock_manifest_at((uint32_t)dhot);
            if (dhot == 2) {
                ui_push_screen(UI_SCR_DRAWER);
            } else if (dapp != NULL) {
                ui_launch_app_from_rect(dapp, &dr);
            } else {
                s_dock_edit_slot = (uint8_t)dhot;
                s_mode = HMODE_PICK_DOCK;
                ui_request_render();
            }
            return 1;
        }

        if (y >= 250 && y < UI_DOCK_Y0 && x >= UI_W - 36) {
            s_mode = HMODE_MENU;
            ui_request_render();
            return 1;
        }

        if (titem >= 0 && home_item_at(s_cur_page, x, y) == (int)titem) {
            const struct home_item *it = &s_items[titem];
            struct ui_rect ir = item_rect_at(it, 0);
            if (it->kind == (uint8_t)HITEM_WIDGET && it->widget != NULL) {
                if (it->widget->on_tap != NULL &&
                    it->widget->on_tap(&ir, x, y, it->cols, it->rows)) {
                    ui_request_render();
                    return 1;
                }
            }
            if (it->app != NULL) {
                ui_launch_app_from_rect(it->app, &ir);
                return 1;
            }
        }
        ui_request_render();
        return 1;
    }
    return 0;
}

static int home_on_back(void) {
    if (s_mode == HMODE_PICK_APP || s_mode == HMODE_PICK_WIDGET || s_mode == HMODE_PAGES) {
        s_mode = HMODE_MENU;
        ui_request_render();
        return 1;
    }
    if (s_mode != HMODE_NORMAL) {
        s_mode = HMODE_NORMAL;
        s_selected_idx = -1;
        ui_request_render();
        return 1;
    }
    return 0;
}

static int home_on_anim(uint32_t now_ms) {
    int more = 0;
    if (s_touch_down && s_hold_armed && s_mode == HMODE_NORMAL) {
        if ((now_ms - s_hold_start_ms) >= HOME_HOLD_MS) {
            s_hold_armed = 0U;
            s_tap_item = -1;
            s_dock_hot = -1;
            int hit = home_item_at(s_cur_page, s_down_x, s_down_y);
            if (s_down_y >= UI_DOCK_Y0) {
                uint32_t dslot = (uint32_t)s_down_x / 48U;
                s_touch_down = 0U;
                if (dslot < 5U && dslot != 2U) {
                    s_dock_edit_slot = (uint8_t)dslot;
                    s_mode = HMODE_PICK_DOCK;
                }
            } else if (hit >= 0) {
                s_selected_idx = (int16_t)hit;
                s_mode = HMODE_DRAG_ITEM;
                update_drag_target(s_down_x, s_down_y);
            } else if (s_down_y >= UI_STATUSBAR_H && s_down_y < UI_DOCK_Y0) {
                s_touch_down = 0U;
                s_mode = HMODE_MENU;
            }
            ui_request_render();
        } else {
            more = 1;
        }
    }
    if (!s_panning && (s_pan_anim_active || s_pan_x != s_pan_tgt)) {
        if (!s_pan_anim_active) {
            home_start_pan_anim(s_pan_tgt);
        }
        uint32_t el = now_ms - s_pan_anim_start_ms;
        uint32_t p = (el >= HOME_SNAP_MS) ? 256U : ((el * 256U) / HOME_SNAP_MS);
        uint32_t eq = ui_ease_out_q8(p);
        int32_t diff = (int32_t)s_pan_tgt - (int32_t)s_pan_anim_from;
        int32_t step = (diff >= 0)
                     ? (((diff * (int32_t)eq) + 128) >> 8)
                     : -((((-diff) * (int32_t)eq) + 128) >> 8);
        s_pan_x = (int16_t)(s_pan_anim_from + step);
        if (p >= 256U || s_pan_x == s_pan_tgt) {
            s_pan_x = s_pan_tgt;
            s_pan_anim_active = 0U;
        }
        ui_request_render();
        if (s_pan_anim_active || s_pan_x != s_pan_tgt) {
            more = 1;
        }
    }
    return more;
}

static void home_on_tick_1s(void) {
    if (s_mode == HMODE_NORMAL && !s_panning) {
        ui_request_render();
    }
}

static void home_on_command(int cmd, int arg) {
    (void)arg;
    if (cmd == UI_CMD_HOME_RESET_PAGE) {
        if (s_mode != HMODE_NORMAL) {
            s_mode = HMODE_NORMAL;
            s_selected_idx = -1;
            ui_request_render();
        }
        if (s_cur_page != 0U || s_pan_tgt != 0) {
            s_cur_page = 0U;
            home_start_pan_anim(0);
            ui_request_anim();
        }
    }
}

const struct ui_screen_ops g_ui_scr_home = {
    "Home", home_on_enter, home_on_reset, home_on_render, home_on_input,
    home_on_back, home_on_anim, home_on_tick_1s, home_on_command
};
