/*
 * app_settings.c - CyanogenMod 13.0 Settings using declarative ui_kit_list_*.
 *
 * Dashboard (top-level): NO back arrow (show_up = 0).
 * Sub-pages (Wi-Fi / Display / Battery / About phone): Up arrow (show_up = 1).
 * Sound and System monitor push as child pages so they show the Up arrow.
 */
#include "app_settings_priv.h"

enum set_page {
    SET_PAGE_DASH    = 0,
    SET_PAGE_WIFI    = 1,
    SET_PAGE_DISPLAY = 2,
    SET_PAGE_BATTERY = 3,
    SET_PAGE_ABOUT   = 4
};

enum dash_id {
    DASH_WIFI    = 1,
    DASH_DISPLAY = 2,
    DASH_SOUND   = 3,
    DASH_BATTERY = 4,
    DASH_SYSMON  = 5,
    DASH_ABOUT   = 6
};

enum disp_id {
    DISP_BRIGHT    = 10,
    DISP_DARK      = 11,
    DISP_WALLPAPER = 12,
    DISP_DVFS      = 13,
    DISP_TIMEOUT   = 14,
    DISP_SLEEP     = 15
};

static uint8_t s_page;
static uint8_t s_bl_drag;
static int32_t s_hot_id = -1;
static struct ui_scroll         s_sc;
static struct ui_abi_bat_hist   s_bat_hist;
static struct ui_abi_build_info s_build;
static uint8_t s_build_ok;

static void refresh_data(void) {
    (void)ui_srv_ctl(UI_CTL_GET_BAT_HIST, &s_bat_hist, sizeof(s_bat_hist));
    if (!s_build_ok) {
        if (ui_srv_ctl(UI_CTL_GET_BUILD_INFO, &s_build, sizeof(s_build)) == 0) {
            s_build_ok = 1U;
        }
    }
    settings_wifi_tick();
}

static uint32_t build_dash_items(struct ui_list_item items[9],
                                 char wf_sub[40], char disp_sub[36], char bat_sub[32]) {
    const struct ui_theme *t = ui_srv_theme();
    struct ui_abi_stats st;
    int has_st = (ui_srv_get_stats(&st) == 0);
    struct ui_strbuf sb;

    settings_wifi_get_summary(wf_sub, 40U);

    ui_sb_init(&sb, disp_sub, 36U);
    ui_sb_u32(&sb, ui_srv_get_backlight());
    ui_sb_puts(&sb, t->is_dark ? "% - Dark theme" : "% - Light theme");

    ui_sb_init(&sb, bat_sub, 32U);
    if (has_st && st.battery_ok) {
        ui_sb_u32(&sb, st.battery_pct);
        ui_sb_puts(&sb, st.charging ? "% - Charging" : "% - Discharging");
    } else {
        ui_sb_puts(&sb, "No battery");
    }

    uint32_t n = 0U;
    items[n++] = (struct ui_list_item){ .kind = UI_ITEM_HEADER, .id = -1, .title = "WIRELESS & NETWORKS" };
    items[n++] = (struct ui_list_item){ .kind = UI_ITEM_NAV, .id = DASH_WIFI,    .icon = &g_ic_wifi,   .title = "Wi-Fi",          .sub = wf_sub };
    items[n++] = (struct ui_list_item){ .kind = UI_ITEM_HEADER, .id = -1, .title = "DEVICE" };
    items[n++] = (struct ui_list_item){ .kind = UI_ITEM_NAV, .id = DASH_DISPLAY, .icon = &g_ic_bright, .title = "Display",        .sub = disp_sub };
    items[n++] = (struct ui_list_item){ .kind = UI_ITEM_NAV, .id = DASH_SOUND,   .icon = &g_ic_vol,    .title = "Sound",          .sub = "Volume, mute, test tones" };
    items[n++] = (struct ui_list_item){ .kind = UI_ITEM_NAV, .id = DASH_BATTERY, .icon = &g_ic_bat,    .title = "Battery",        .sub = bat_sub };
    items[n++] = (struct ui_list_item){ .kind = UI_ITEM_HEADER, .id = -1, .title = "SYSTEM" };
    items[n++] = (struct ui_list_item){ .kind = UI_ITEM_NAV, .id = DASH_SYSMON,  .icon = &g_ic_dev,    .title = "System monitor", .sub = "CPU, RAM, threads" };
    items[n++] = (struct ui_list_item){ .kind = UI_ITEM_NAV, .id = DASH_ABOUT,   .icon = &g_ic_info,   .title = "About phone",    .sub = s_build_ok ? s_build.model : "GT-S5222" };
    return n;
}

static uint32_t build_display_items(struct ui_list_item items[8], char bl_sub[8]) {
    const struct ui_theme *t = ui_srv_theme();
    struct ui_abi_stats st;
    if (ui_srv_get_stats(&st) != 0) {
        st.auto_sleep_ms = 0U;
        st.dvfs_sched = 0U;
    }
    struct ui_strbuf sb;

    ui_sb_init(&sb, bl_sub, 8U);
    ui_sb_u32(&sb, ui_srv_get_backlight());
    ui_sb_putc(&sb, '%');

    const char *to_s = (st.auto_sleep_ms == 0U) ? "Never" :
                       (st.auto_sleep_ms <= 15000U ? "After 15 seconds" :
                        (st.auto_sleep_ms <= 30000U ? "After 30 seconds" : "After 1 minute"));

    uint32_t n = 0U;
    items[n++] = (struct ui_list_item){ .kind = UI_ITEM_HEADER,  .id = -1,             .title = "SCREEN" };
    items[n++] = (struct ui_list_item){ .kind = UI_ITEM_SEEKBAR, .id = DISP_BRIGHT,    .title = "Brightness level", .sub = bl_sub,
                                        .val = ui_srv_get_backlight(), .min_v = 10U, .max_v = 100U };
    items[n++] = (struct ui_list_item){ .kind = UI_ITEM_NAV,     .id = DISP_WALLPAPER, .title = "Wallpaper",
                                        .sub = ui_srv_wp_name(ui_srv_wp_get()) };
    items[n++] = (struct ui_list_item){ .kind = UI_ITEM_SWITCH,  .id = DISP_DARK,      .title = "Dark theme",
                                        .sub = t->is_dark ? "Material Dark" : "Material Light", .checked = t->is_dark };
    items[n++] = (struct ui_list_item){ .kind = UI_ITEM_HEADER,  .id = -1,             .title = "POWER" };
    items[n++] = (struct ui_list_item){ .kind = UI_ITEM_SWITCH,  .id = DISP_DVFS,      .title = "DVFS scaling",
                                        .sub = st.dvfs_sched ? "Dynamic CPU clock" : "Fixed CPU clock", .checked = st.dvfs_sched };
    items[n++] = (struct ui_list_item){ .kind = UI_ITEM_KV,      .id = DISP_TIMEOUT,   .title = "Sleep timeout", .sub = to_s };
    items[n++] = (struct ui_list_item){ .kind = UI_ITEM_BUTTON,  .id = DISP_SLEEP,     .title = "SLEEP NOW", .btn_w = 104 };
    return n;
}

static uint32_t build_about_items(struct ui_list_item items[6]) {
    uint32_t n = 0U;
    items[n++] = (struct ui_list_item){ .kind = UI_ITEM_KV, .id = -1, .title = "Model",             .sub = s_build_ok ? s_build.model : "GT-S5222" };
    items[n++] = (struct ui_list_item){ .kind = UI_ITEM_KV, .id = -1, .title = "CatFishOS version", .sub = "1.0" };
    items[n++] = (struct ui_list_item){ .kind = UI_ITEM_KV, .id = -1, .title = "Build",             .sub = s_build_ok ? s_build.build_type : "Release" };
    items[n++] = (struct ui_list_item){ .kind = UI_ITEM_KV, .id = -1, .title = "Build date",        .sub = s_build_ok ? s_build.timestamp : "Unknown" };
    items[n++] = (struct ui_list_item){ .kind = UI_ITEM_KV, .id = -1, .title = "Display",           .sub = "240x320 RGB565" };
    items[n++] = (struct ui_list_item){ .kind = UI_ITEM_KV, .id = -1, .title = "Platform",          .sub = "XMM2150" };
    return n;
}

static struct ui_list_item s_items_scratch[9];

static int32_t current_max_scroll(void) {
    if (s_page == SET_PAGE_DASH) {
        char a[40], b[36], c[32];
        return ui_kit_list_max_scroll(s_items_scratch, build_dash_items(s_items_scratch, a, b, c), UI_BODY_H);
    }
    if (s_page == SET_PAGE_DISPLAY) {
        char a[8];
        return ui_kit_list_max_scroll(s_items_scratch, build_display_items(s_items_scratch, a), UI_BODY_H);
    }
    if (s_page == SET_PAGE_ABOUT) {
        return ui_kit_list_max_scroll(s_items_scratch, build_about_items(s_items_scratch), UI_BODY_H);
    }
    return 0;
}

static void open_page(enum set_page p, int animate_dir) {
    if (animate_dir != 0) {
        ui_srv_capture_slide_from();
    }
    s_page = (uint8_t)p;
    s_bl_drag = 0U;
    s_hot_id = -1;
    if (p == SET_PAGE_WIFI) {
        settings_wifi_enter();
    } else {
        refresh_data();
        ui_kit_scroll_init(&s_sc, current_max_scroll());
    }
    if (animate_dir != 0) {
        ui_srv_commit_slide(animate_dir);
    } else {
        ui_srv_invalidate();
    }
}

static void settings_enter(int32_t arg) {
    if (arg < 0) {
        /* Resumed from back stack: keep current page and refresh data. */
        refresh_data();
        ui_kit_scroll_set_max(&s_sc, current_max_scroll());
        return;
    }
    if (arg >= SET_PAGE_DASH && arg <= SET_PAGE_ABOUT) {
        open_page((enum set_page)arg, 0);
    } else {
        open_page(SET_PAGE_DASH, 0);
    }
}

static void settings_leave(void) {
    s_bl_drag = 0U;
    s_hot_id = -1;
}

static void settings_tick(void) {
    refresh_data();
    ui_kit_scroll_set_max(&s_sc, current_max_scroll());
    ui_srv_invalidate_band(UI_BODY_Y, UI_H);
}

static void settings_anim(uint32_t now_ms) {
    if (s_page == SET_PAGE_WIFI) {
        settings_wifi_anim(now_ms);
    } else if (ui_kit_scroll_tick(&s_sc, now_ms)) {
        ui_srv_invalidate_band(UI_BODY_Y, UI_H);
    }
}

static int settings_back(void) {
    if (s_page == SET_PAGE_WIFI && settings_wifi_back()) {
        return 1;
    }
    if (s_page != SET_PAGE_DASH) {
        open_page(SET_PAGE_DASH, -1);
        return 1;
    }
    return 0;
}

static void draw_battery_page(struct gfx_ctx *ctx, int16_t y0) {
    const struct ui_theme *t = ui_srv_theme();
    struct ui_abi_stats st;
    int has_st = (ui_srv_get_stats(&st) == 0);
    struct ui_strbuf sb;

    char big[16];
    ui_sb_init(&sb, big, sizeof(big));
    if (has_st && st.battery_ok) {
        ui_sb_u32(&sb, st.battery_pct);
        ui_sb_putc(&sb, '%');
    } else {
        ui_sb_puts(&sb, "--");
    }
    gfx_draw_text(ctx, 16, (int16_t)(y0 + 10), &g_font_lg, big, t->text);

    char sub[40];
    ui_sb_init(&sb, sub, sizeof(sub));
    if (has_st && st.battery_ok) {
        ui_sb_u32(&sb, st.battery_mv);
        ui_sb_puts(&sb, " mV  ");
        ui_sb_puts(&sb, st.charging ? "Charging" : "Discharging");
    } else {
        ui_sb_puts(&sb, "No battery detected");
    }
    gfx_draw_text(ctx, 16, (int16_t)(y0 + 38), &g_font_sm, sub,
                  (has_st && st.charging) ? (t->is_dark ? CM_TEAL_200 : CM_TEAL_700) : t->muted);

    ui_kit_draw_battery_icon(ctx, UI_W - 28, (int16_t)(y0 + 16),
                             has_st ? st.battery_pct : 0U,
                             has_st ? st.charging : 0U,
                             has_st ? st.battery_ok : 0U, t->text);

    int16_t gx = 16, gy = (int16_t)(y0 + 62), gw = UI_W - 32, gh = 116;
    gfx_fill_rect(ctx, gx, gy, gw, gh, t->surface);
    gfx_rect_outline(ctx, gx, gy, gw, gh, t->divider);
    for (int i = 1; i < 4; i++) {
        ui_kit_draw_divider(ctx, gx, (int16_t)(gy + (gh * i) / 4), gw, t->divider);
    }
    gfx_draw_text(ctx, (int16_t)(gx + 4), (int16_t)(gy + 2), &g_font_sm, "100%", t->muted);
    gfx_draw_text(ctx, (int16_t)(gx + 4), (int16_t)(gy + gh - 14), &g_font_sm, "0%", t->muted);

    if (s_bat_hist.count >= 2U) {
        struct gfx_clip csaved;
        gfx_clip_push(ctx, (int16_t)(gx + 1), (int16_t)(gy + 1),
                      (int16_t)(gx + gw - 1), (int16_t)(gy + gh - 1), &csaved);
        uint16_t n = s_bat_hist.count;
        if (n > UI_ABI_BAT_HIST_MAX) n = UI_ABI_BAT_HIST_MAX;
        uint8_t p0 = s_bat_hist.pct[0];
        if (p0 > 100U) p0 = 100U;
        int16_t px = (int16_t)(gx + 1);
        int16_t py = (int16_t)(gy + gh - 2 - ((int32_t)p0 * (gh - 6)) / 100);
        for (uint16_t i = 1U; i < n; i++) {
            uint8_t pi = s_bat_hist.pct[i];
            if (pi > 100U) pi = 100U;
            int16_t nx = (int16_t)(gx + 1 + ((int32_t)i * (gw - 3)) / (n - 1U));
            int16_t ny = (int16_t)(gy + gh - 2 - ((int32_t)pi * (gh - 6)) / 100);
            int16_t span = (int16_t)(nx - px);
            for (int16_t cx = px; cx < nx; cx++) {
                int16_t iy = (span > 0)
                           ? (int16_t)(py + ((int32_t)(ny - py) * (cx - px)) / span)
                           : ny;
                int16_t fh = (int16_t)(gy + gh - 1 - iy);
                if (fh > 0) gfx_fill_rect_a4(ctx, cx, iy, 1, fh, t->accent, 4U);
            }
            gfx_draw_line(ctx, px, py, nx, ny, t->accent, 2);
            px = nx;
            py = ny;
        }
        gfx_clip_pop(ctx, &csaved);
    } else {
        const char *nh = "Collecting samples...";
        int16_t nw = gfx_measure_text(&g_font_sm, nh);
        gfx_draw_text(ctx, (int16_t)(gx + (gw - nw) / 2), (int16_t)(gy + gh / 2 - 6),
                      &g_font_sm, nh, t->muted);
    }

    ui_kit_draw_divider(ctx, 0, (int16_t)(y0 + 192), UI_W, t->divider);
    gfx_draw_text(ctx, 16, (int16_t)(y0 + 203), &g_font_md, "USB charging", t->text);
    gfx_draw_text(ctx, 16, (int16_t)(y0 + 221), &g_font_sm,
                  st.chg_user_off ? "Disabled" : "Enabled", t->muted);
    ui_kit_draw_switch(ctx, UI_W - 44, (int16_t)(y0 + 210),
                       st.chg_user_off == 0U, t->is_dark);
}

static void settings_draw(struct gfx_ctx *ctx) {
    const struct ui_theme *t = ui_srv_theme();
    static const char *const s_titles[5] = {
        "Settings", "Wi-Fi", "Display", "Battery", "About phone"
    };
    int show_up = (s_page != SET_PAGE_DASH) ? 1 : 0;
    const struct gfx_icon_a4 *act =
        (s_page == SET_PAGE_WIFI && !settings_wifi_is_modal()) ? &g_ic_refresh : NULL;

    gfx_fill_rect(ctx, 0, UI_BODY_Y, UI_W, UI_BODY_H, t->bg);

    switch (s_page) {
    case SET_PAGE_DASH: {
        char a[40], b[36], c[32];
        ui_kit_list_draw(ctx, UI_BODY_Y, UI_BODY_H, &s_sc,
                         s_items_scratch, build_dash_items(s_items_scratch, a, b, c), s_hot_id);
        break;
    }
    case SET_PAGE_WIFI:
        settings_wifi_draw_body(ctx, UI_BODY_Y);
        break;
    case SET_PAGE_DISPLAY: {
        char a[8];
        ui_kit_list_draw(ctx, UI_BODY_Y, UI_BODY_H, &s_sc,
                         s_items_scratch, build_display_items(s_items_scratch, a), s_hot_id);
        break;
    }
    case SET_PAGE_BATTERY:
        draw_battery_page(ctx, UI_BODY_Y);
        break;
    case SET_PAGE_ABOUT: {
        ui_kit_list_draw(ctx, UI_BODY_Y, UI_BODY_H, &s_sc,
                         s_items_scratch, build_about_items(s_items_scratch), -1);
        break;
    }
    default:
        break;
    }

    ui_kit_draw_appbar(ctx, t->status_bg, t->primary,
                       s_titles[s_page <= SET_PAGE_ABOUT ? s_page : 0], show_up, act);
}

static void handle_dash_tap(int32_t id) {
    switch (id) {
    case DASH_WIFI:    open_page(SET_PAGE_WIFI, 1);           break;
    case DASH_DISPLAY: open_page(SET_PAGE_DISPLAY, 1);        break;
    case DASH_SOUND:   ui_srv_open_child(UI_SCR_AUDIO, 0);    break;
    case DASH_BATTERY: open_page(SET_PAGE_BATTERY, 1);        break;
    case DASH_SYSMON:  ui_srv_open_child(UI_SCR_SYSMON, 0);   break;
    case DASH_ABOUT:   open_page(SET_PAGE_ABOUT, 1);          break;
    default: break;
    }
}

static void handle_display_tap(int32_t id, int16_t x) {
    if (id == DISP_WALLPAPER) {
        ui_srv_open_wallpaper_picker();
    } else if (id == DISP_DARK) {
        ui_srv_set_theme(ui_srv_theme_idx() ? 0U : 1U);
    } else if (id == DISP_DVFS) {
        struct ui_abi_stats st;
        if (ui_srv_get_stats(&st) != 0) { ui_srv_toast("DVFS error"); return; }
        uint32_t next = st.dvfs_sched ? 0U : 1U;
        if (ui_srv_ctl(UI_CTL_SET_DVFS, (void *)(uintptr_t)next, 0U) == 0) {
            ui_srv_refresh_caches();
            ui_srv_invalidate_band(UI_BODY_Y, UI_H);
        } else {
            ui_srv_toast("DVFS error");
        }
    } else if (id == DISP_TIMEOUT) {
        struct ui_abi_stats st;
        if (ui_srv_get_stats(&st) != 0) { ui_srv_toast("Timeout error"); return; }
        struct ui_abi_auto_timeout t;
        if (st.auto_sleep_ms == 0U) t.sleep_ms = 15000U;
        else if (st.auto_sleep_ms <= 15000U) t.sleep_ms = 30000U;
        else if (st.auto_sleep_ms <= 30000U) t.sleep_ms = 60000U;
        else t.sleep_ms = 0U;
        t.dim_ms = (t.sleep_ms > 10000U) ? (t.sleep_ms - 10000U) : 0U;
        if (ui_srv_ctl(UI_CTL_SET_AUTO_TIMEOUT, &t, sizeof(t)) == 0) {
            ui_srv_refresh_caches();
            ui_srv_invalidate_band(UI_BODY_Y, UI_H);
        } else {
            ui_srv_toast("Timeout error");
        }
    } else if (id == DISP_SLEEP && x >= 16 && x < 120) {
        ui_srv_set_locked(1);
        (void)ui_srv_ctl(UI_CTL_PM_SLEEP, NULL, 0U);
    }
}

static int settings_touch(int ev, int16_t x, int16_t y) {
    int show_up = (s_page != SET_PAGE_DASH) ? 1 : 0;
    int has_act = (s_page == SET_PAGE_WIFI && !settings_wifi_is_modal()) ? 1 : 0;
    int ab = ui_kit_appbar_touch(ev, x, y, show_up, has_act);
    if (ab == UI_APPBAR_UP) {
        ui_srv_go_back();
        return 1;
    }
    if (ab == UI_APPBAR_ACTION) {
        settings_wifi_trigger_scan();
        return 1;
    }

    if (s_page == SET_PAGE_WIFI) {
        return settings_wifi_touch(ev, x, y, UI_BODY_Y);
    }

    if (s_page == SET_PAGE_BATTERY) {
        if (ev == UI_EV_UP && ui_srv_gesture_is_tap() &&
            ui_pt_in(x, y, 0, UI_BODY_Y + 192, UI_W, 52)) {
            struct ui_abi_stats st;
            if (ui_srv_get_stats(&st) != 0) { ui_srv_toast("Charge control failed"); return 1; }
            uint32_t next = st.chg_user_off ? 1U : 0U;
            if (ui_srv_ctl(UI_CTL_SET_CHG_ENABLE, (void *)(uintptr_t)next, 0U) == 0) {
                ui_srv_refresh_caches();
                ui_srv_invalidate_band(UI_BODY_Y + 192, UI_H);
            } else {
                ui_srv_toast("Charge control failed");
            }
            return 1;
        }
        return 0;
    }

    /* Brightness seekbar drag takes priority over vertical scroll on Display. */
    if (s_page == SET_PAGE_DISPLAY) {
        char a[8];
        uint32_t cnt = build_display_items(s_items_scratch, a);
        int16_t iy = 0, ih = 0;
        if (ev == UI_EV_DOWN &&
            ui_kit_list_hit_y(y, UI_BODY_Y, &s_sc, s_items_scratch, cnt, &iy, &ih) == DISP_BRIGHT &&
            y >= iy + 20) {
            s_bl_drag = 1U;
            ui_srv_set_backlight((uint8_t)ui_kit_seekbar_hit(x, 16, UI_W - 32, 10U, 100U));
            ui_srv_invalidate_band(iy, (int16_t)(iy + ih));
            return 1;
        }
        if (ev == UI_EV_MOVE && s_bl_drag) {
            ui_srv_set_backlight((uint8_t)ui_kit_seekbar_hit(x, 16, UI_W - 32, 10U, 100U));
            ui_srv_invalidate_band(UI_BODY_Y, UI_H);
            return 1;
        }
        if (ev == UI_EV_UP && s_bl_drag) {
            s_bl_drag = 0U;
            return 1;
        }
    }

    if (ev == UI_EV_DOWN && y >= UI_BODY_Y) {
        if (s_page == SET_PAGE_DASH) {
            char a[40], b[36], c[32];
            int16_t iy = 0, ih = 0;
            int32_t id = ui_kit_list_hit_y(y, UI_BODY_Y, &s_sc, s_items_scratch,
                                           build_dash_items(s_items_scratch, a, b, c), &iy, &ih);
            if (id >= 0) {
                s_hot_id = id;
                ui_srv_invalidate_band(iy, (int16_t)(iy + ih));
            }
        }
    }

    if ((s_sc.dragging || y >= UI_BODY_Y) && ui_kit_scroll_touch(&s_sc, ev, ui_srv_now_ms())) {
        if (s_hot_id >= 0) {
            s_hot_id = -1;
        }
        ui_srv_invalidate_band(UI_BODY_Y, UI_H);
        return 1;
    }

    if (ev == UI_EV_UP) {
        int32_t prev_hot = s_hot_id;
        s_hot_id = -1;
        if (!ui_srv_gesture_is_tap()) {
            if (prev_hot >= 0) ui_srv_invalidate_band(UI_BODY_Y, UI_H);
            return 0;
        }
        if (s_page == SET_PAGE_DASH) {
            char a[40], b[36], c[32];
            int32_t id = ui_kit_list_hit_y(y, UI_BODY_Y, &s_sc, s_items_scratch,
                                           build_dash_items(s_items_scratch, a, b, c), NULL, NULL);
            if (id >= 0) {
                handle_dash_tap(id);
                return 1;
            }
        } else if (s_page == SET_PAGE_DISPLAY) {
            char a[8];
            int32_t id = ui_kit_list_hit_y(y, UI_BODY_Y, &s_sc, s_items_scratch,
                                           build_display_items(s_items_scratch, a), NULL, NULL);
            if (id >= 0) {
                handle_display_tap(id, x);
                return 1;
            }
        }
        if (prev_hot >= 0) {
            ui_srv_invalidate_band(UI_BODY_Y, UI_H);
        }
    }
    return 0;
}

const struct ui_app_desc g_app_settings = {
    .id          = UI_SCR_SETTINGS,
    .name        = "Settings",
    .icon        = &g_ic_app_settings,
    .in_launcher = 1U,
    .dock_slot   = 0,
    .on_enter    = settings_enter,
    .on_leave    = settings_leave,
    .on_tick_1s  = settings_tick,
    .on_anim     = settings_anim,
    .on_draw     = settings_draw,
    .on_touch    = settings_touch,
    .on_back     = settings_back,
};
