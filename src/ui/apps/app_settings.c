/*
 * app_settings.c - AOSP Holo PreferenceActivity hierarchical Settings app.
 *
 * Uses `struct ui_page` so list scrolling, touch slop, ActionBar buttons,
 * and slider drags run through the single shared ui_kit input engine.
 */

#include "ui_kit.h"

#include <stddef.h>

enum settings_page {
    SET_MAIN = 0,
    SET_DISPLAY,
    SET_BATTERY,
    SET_USB,
    SET_INPUT,
    SET_MEMORY,
    SET_DATETIME,
    SET_ABOUT,
    SET_LICENSES,
    SET_SOUND,
    SET_PHOTO_LICENSES,
    SET_WIFI,
    SET_WIFI_ADV,
    SET_WIFI_SAVED,
    SET_PAGE_COUNT
};

struct settings_cat {
    enum settings_page        page;
    const char               *title;
    const struct gfx_icon_a4 *icon;
};

#define SET_MAIN_CAT_CNT 9
#define SET_DEV_CAT_CNT  6
#define WIFI_AUTO_SCAN_MS 15000U
#define WIFI_BSS_SNAP_MAX 12U
#define WIFI_SAVED_MAX    4U

static const struct settings_cat s_set_cats[SET_MAIN_CAT_CNT] = {
    { SET_WIFI,     "Wi-Fi",              &g_ic_set_wifi },
    { SET_DISPLAY,  "Display",            &g_ic_set_display },
    { SET_SOUND,    "Sound & Mic",        &g_ic_lock_sound },
    { SET_BATTERY,  "Battery",            &g_ic_set_battery },
    { SET_USB,      "USB & Connectivity", &g_ic_set_usb },
    { SET_INPUT,    "Input & Touch",      &g_ic_set_input },
    { SET_MEMORY,   "Storage & Memory",   &g_ic_set_storage },
    { SET_DATETIME, "Date & Time",        &g_ic_set_time },
    { SET_ABOUT,    "About CatFishOS",    &g_ic_set_about }
};

#define SET_HDR_H       22
#define SET_CAT_H       44
#define SET_MAIN_TOT_H  (SET_HDR_H + SET_DEV_CAT_CNT * SET_CAT_H + \
                         SET_HDR_H + (SET_MAIN_CAT_CNT - SET_DEV_CAT_CNT) * SET_CAT_H)

static struct ui_page      s_set_pg;
static uint8_t             s_set_init;
static enum settings_page  s_set_page = SET_MAIN;
static int16_t             s_set_scroll[SET_PAGE_COUNT];
static uint8_t             s_set_trans_active;
static uint8_t             s_set_trans_closing;
static enum settings_page  s_set_trans_bg = SET_MAIN;
static enum settings_page  s_set_trans_sub = SET_MAIN;
static uint32_t            s_set_trans_start_ms;
static int16_t             s_set_trans_ox;

/* Interactive Date & Time picker state */
static uint8_t             s_dt_edit; /* 0=none, 1=time, 2=date */
static int8_t              s_dt_hot = -1;
static uint16_t            s_ed_year = 2026U;
static uint8_t             s_ed_mon = 12U;
static uint8_t             s_ed_day = 16U;
static uint8_t             s_ed_hh = 12U;
static uint8_t             s_ed_mm = 0U;
static uint8_t             s_ed_ss = 0U;

/* Wi-Fi state, sorted AP cache, saved networks & touch password keyboard */
static uint8_t             s_wifi_pw_mode;
static uint8_t             s_wifi_kb_sym;
static uint8_t             s_wifi_kb_shift;
static int8_t              s_wifi_kb_hot = -1;
static uint8_t             s_wifi_want_scan;
static uint32_t            s_wifi_auto_scan_ms;
static char                s_wifi_target_ssid[33];
static char                s_wifi_pw_buf[64];
static uint8_t             s_wifi_pw_len;
static struct ui_wifi_bss   s_wifi_bss_snap[WIFI_BSS_SNAP_MAX];
static uint32_t             s_wifi_bss_cnt;
static struct ui_wifi_saved s_wifi_saved_snap[WIFI_SAVED_MAX];
static uint32_t             s_wifi_saved_cnt;

static int set_str_eq(const char *a, const char *b) {
    size_t i = 0U;
    while (a[i] != '\0' && b[i] != '\0') {
        if (a[i] != b[i]) {
            return 0;
        }
        i++;
    }
    return (a[i] == b[i]) ? 1 : 0;
}

static void set_copy_ssid(char dst[33], const char *src) {
    size_t i = 0U;
    while (src[i] != '\0' && i < 32U) {
        dst[i] = src[i];
        i++;
    }
    dst[i] = '\0';
}

static enum settings_page settings_parent_page(enum settings_page p) {
    switch (p) {
    case SET_PHOTO_LICENSES: return SET_LICENSES;
    case SET_LICENSES:       return SET_ABOUT;
    case SET_WIFI_SAVED:     return SET_WIFI_ADV;
    case SET_WIFI_ADV:       return SET_WIFI;
    default:                 return SET_MAIN;
    }
}

static void settings_sync_list_rows(uint16_t count) {
    s_set_pg.list.row_count = count;
    int16_t max_s = (int16_t)((int32_t)count * s_set_pg.list.row_h - s_set_pg.list.view_h);
    ui_list_set_max_scroll(&s_set_pg.list, (max_s > 0) ? max_s : 0);
}

static void wifi_refresh_snap(void) {
    struct ui_wifi_stats wst;
    ui_srv_wifi_get(&wst);
    if (wst.link_state < 4U) {
        s_wifi_bss_cnt = 0U;
    } else {
        struct ui_wifi_bss raw[WIFI_BSS_SNAP_MAX];
        uint32_t n = ui_srv_wifi_get_bss(raw, WIFI_BSS_SNAP_MAX);
        uint8_t used[WIFI_BSS_SNAP_MAX];
        for (uint32_t i = 0U; i < WIFI_BSS_SNAP_MAX; i++) {
            used[i] = 0U;
        }
        uint32_t out_n = 0U;
        /* Always pin the connected AP at index 0. */
        if (wst.link_state == 7U && wst.ssid[0] != '\0') {
            int found = -1;
            for (uint32_t i = 0U; i < n; i++) {
                if (raw[i].ssid[0] != '\0' && set_str_eq(raw[i].ssid, wst.ssid)) {
                    found = (int)i;
                    break;
                }
            }
            if (found >= 0) {
                s_wifi_bss_snap[out_n++] = raw[found];
                used[found] = 1U;
            } else {
                struct ui_wifi_bss syn;
                set_copy_ssid(syn.ssid, wst.ssid);
                for (uint32_t k = 0U; k < 6U; k++) {
                    syn.bssid[k] = 0U;
                }
                syn.freq_mhz = wst.freq_mhz;
                syn.rssi_dbm = wst.rssi_dbm;
                syn.sec_flags = 0U;
                syn.saved = 0U;
                s_wifi_bss_snap[out_n++] = syn;
            }
        }
        /* Append remaining APs sorted by RSSI descending. */
        while (out_n < WIFI_BSS_SNAP_MAX) {
            int best = -1;
            for (uint32_t i = 0U; i < n; i++) {
                if (used[i]) {
                    continue;
                }
                if (best < 0 || raw[i].rssi_dbm > raw[best].rssi_dbm) {
                    best = (int)i;
                }
            }
            if (best < 0) {
                break;
            }
            used[best] = 1U;
            s_wifi_bss_snap[out_n++] = raw[best];
        }
        s_wifi_bss_cnt = out_n;
    }
    if (s_set_page == SET_WIFI) {
        settings_sync_list_rows((uint16_t)(2U + s_wifi_bss_cnt));
    }
}

static void wifi_refresh_saved(void) {
    s_wifi_saved_cnt = ui_srv_wifi_get_saved(s_wifi_saved_snap, WIFI_SAVED_MAX);
    if (s_set_page == SET_WIFI_SAVED) {
        settings_sync_list_rows((uint16_t)((s_wifi_saved_cnt > 0U) ? s_wifi_saved_cnt : 1U));
    }
}

static void wifi_maybe_autoscan(int force) {
    if (s_set_page != SET_WIFI || s_wifi_pw_mode != 0U) {
        return;
    }
    struct ui_wifi_stats wst;
    ui_srv_wifi_get(&wst);
    if (wst.link_state < 4U || wst.busy || wst.scanning || wst.link_state == 6U) {
        return;
    }
    uint32_t now = ui_srv_uptime_ms();
    if (force || s_wifi_want_scan || (uint32_t)(now - s_wifi_auto_scan_ms) >= WIFI_AUTO_SCAN_MS) {
        if (ui_srv_wifi_scan() == 0) {
            s_wifi_want_scan = 0U;
            s_wifi_auto_scan_ms = now;
        }
    }
}

static int16_t set_cat_rel_y(int idx) {
    if (idx < SET_DEV_CAT_CNT) {
        return (int16_t)(SET_HDR_H + idx * SET_CAT_H);
    }
    return (int16_t)(SET_HDR_H + SET_DEV_CAT_CNT * SET_CAT_H +
                     SET_HDR_H + (idx - SET_DEV_CAT_CNT) * SET_CAT_H);
}

static uint16_t settings_sub_rows(enum settings_page p) {
    switch (p) {
    case SET_DISPLAY:        return 8U;
    case SET_SOUND:          return 7U;
    case SET_BATTERY:        return 5U;
    case SET_WIFI:           return (uint16_t)(2U + s_wifi_bss_cnt);
    case SET_WIFI_ADV:       return 7U;
    case SET_WIFI_SAVED:     return (uint16_t)((s_wifi_saved_cnt > 0U) ? s_wifi_saved_cnt : 1U);
    case SET_USB:            return 3U;
    case SET_INPUT:          return 3U;
    case SET_MEMORY:         return 4U;
    case SET_DATETIME:       return 5U;
    case SET_ABOUT:          return 10U;
    case SET_LICENSES:       return 5U;
    case SET_PHOTO_LICENSES: return (uint16_t)ui_srv_wallpaper_count();
    default:                 return (uint16_t)SET_MAIN_CAT_CNT;
    }
}

static const char *settings_page_title(enum settings_page p) {
    if (p == SET_MAIN) {
        return "Settings";
    }
    if (p == SET_LICENSES) {
        return "Open Source Licenses";
    }
    if (p == SET_PHOTO_LICENSES) {
        return "Photo Licenses";
    }
    if (p == SET_WIFI_ADV) {
        return "Advanced Wi-Fi";
    }
    if (p == SET_WIFI_SAVED) {
        return "Saved Networks";
    }
    for (size_t i = 0U; i < (size_t)SET_MAIN_CAT_CNT; i++) {
        if (s_set_cats[i].page == p) {
            return s_set_cats[i].title;
        }
    }
    return "Settings";
}

static int settings_row_at(void *user, int16_t y) {
    (void)user;
    if (y < UI_CONTENT_Y0 || y >= UI_H) {
        return -1;
    }
    if (s_set_page != SET_MAIN) {
        return ui_list_row_at(&s_set_pg.list, y);
    }
    int32_t ry = (int32_t)(y - UI_CONTENT_Y0) + s_set_pg.list.scroll_y;
    for (int i = 0; i < SET_MAIN_CAT_CNT; i++) {
        int16_t cy = set_cat_rel_y(i);
        if (ry >= cy && ry < cy + SET_CAT_H) {
            return i;
        }
    }
    return -1;
}

#define SET_BAT_LIST_Y0 172
#define SET_BAT_ROW_H   42

static void settings_list_for_page(enum settings_page p, struct ui_list_state *out,
                                   int16_t scroll_y) {
    int16_t vh = (int16_t)(UI_H - UI_CONTENT_Y0);
    if (p == SET_MAIN) {
        ui_list_init(out, UI_CONTENT_Y0, vh, SET_CAT_H, (uint16_t)SET_MAIN_CAT_CNT);
        ui_list_set_max_scroll(out, (int16_t)(SET_MAIN_TOT_H - vh));
    } else if (p == SET_BATTERY) {
        ui_list_init(out, SET_BAT_LIST_Y0, (int16_t)(UI_H - SET_BAT_LIST_Y0),
                     SET_BAT_ROW_H, settings_sub_rows(p));
    } else {
        ui_list_init(out, UI_CONTENT_Y0, vh, UI_ROW_H, settings_sub_rows(p));
    }
    if (scroll_y > out->max_scroll) {
        scroll_y = out->max_scroll;
    }
    if (scroll_y < 0) {
        scroll_y = 0;
    }
    out->scroll_y = scroll_y;
}

static void settings_init_list(enum settings_page p, int16_t restore_scroll) {
    int16_t vh = (int16_t)(UI_H - UI_CONTENT_Y0);
    if (p == SET_MAIN) {
        ui_page_set_list(&s_set_pg, UI_CONTENT_Y0, vh, SET_CAT_H, (uint16_t)SET_MAIN_CAT_CNT);
        ui_list_set_max_scroll(&s_set_pg.list, (int16_t)(SET_MAIN_TOT_H - vh));
        s_set_pg.slider_row = -1;
    } else if (p == SET_BATTERY) {
        ui_page_set_list(&s_set_pg, SET_BAT_LIST_Y0, (int16_t)(UI_H - SET_BAT_LIST_Y0),
                         SET_BAT_ROW_H, settings_sub_rows(p));
        s_set_pg.slider_row = -1;
    } else {
        ui_page_set_list(&s_set_pg, UI_CONTENT_Y0, vh, UI_ROW_H, settings_sub_rows(p));
        s_set_pg.slider_row = (p == SET_DISPLAY) ? 2 : ((p == SET_SOUND) ? 0 : -1);
        s_set_pg.slider_x0 = 12;
        s_set_pg.slider_w = 160;
    }
    if (restore_scroll > s_set_pg.list.max_scroll) {
        restore_scroll = s_set_pg.list.max_scroll;
    }
    if (restore_scroll < 0) {
        restore_scroll = 0;
    }
    s_set_pg.list.scroll_y = restore_scroll;
}

static void settings_open_page(enum settings_page p, int animate) {
    enum settings_page prev = s_set_page;
    s_set_scroll[prev] = s_set_pg.list.scroll_y;
    int closing = (settings_parent_page(prev) == p) ? 1 : 0;
    int16_t target_scroll = (closing || p == prev) ? s_set_scroll[p] : 0;

    s_set_page = p;
    s_dt_edit = 0U;
    s_wifi_pw_mode = 0U;
    s_wifi_kb_hot = -1;
    if (p == SET_WIFI) {
        wifi_refresh_snap();
        s_wifi_want_scan = 1U;
    } else if (p == SET_WIFI_ADV || p == SET_WIFI_SAVED) {
        wifi_refresh_saved();
    }
    s_set_pg.title = settings_page_title(p);
    ui_page_reset_hot(&s_set_pg);
    settings_init_list(p, target_scroll);
    if (p == SET_WIFI) {
        wifi_maybe_autoscan(1);
    }

    if (animate && prev != p) {
        s_set_trans_active = 1U;
        s_set_trans_closing = (uint8_t)closing;
        s_set_trans_bg = closing ? p : prev;
        s_set_trans_sub = closing ? prev : p;
        s_set_trans_start_ms = ui_srv_uptime_ms();
        s_set_trans_ox = s_set_trans_closing ? 0 : UI_W;
        ui_request_anim();
    } else {
        s_set_trans_active = 0U;
        s_set_trans_ox = 0;
    }
    ui_request_render();
}

static void settings_on_row_tap(void *user, int row) {
    (void)user;
    if (s_set_page == SET_MAIN) {
        if (row >= 0 && row < SET_MAIN_CAT_CNT) {
            settings_open_page(s_set_cats[row].page, 1);
        }
        return;
    }
    if (s_set_page == SET_WIFI) {
        struct ui_wifi_stats wst;
        ui_srv_wifi_get(&wst);
        wifi_refresh_snap();
        if (row == 0) {
            int on = (wst.link_state < 4U) ? 1 : 0;
            int rc = ui_srv_wifi_set_power(on);
            if (rc == 0 && on) {
                s_wifi_want_scan = 1U;
                wifi_refresh_snap();
                wifi_maybe_autoscan(1);
            } else if (rc == 0) {
                s_wifi_want_scan = 0U;
                s_wifi_bss_cnt = 0U;
                settings_sync_list_rows(2U);
            }
            ui_show_toast((rc == 0) ? (on ? "Starting Wi-Fi..." : "Stopping Wi-Fi...") : "Wi-Fi busy");
        } else if (row == (int)(1U + s_wifi_bss_cnt)) {
            settings_open_page(SET_WIFI_ADV, 1);
            return;
        } else if (row >= 1 && (uint32_t)(row - 1) < s_wifi_bss_cnt) {
            const struct ui_wifi_bss *b = &s_wifi_bss_snap[row - 1];
            int is_cur = (wst.link_state == 7U && b->ssid[0] != '\0' &&
                          set_str_eq(b->ssid, wst.ssid));
            if (is_cur) {
                int rc = ui_srv_wifi_disconnect();
                ui_show_toast((rc == 0) ? "Disconnecting..." : "Wi-Fi busy");
            } else if (b->ssid[0] == '\0') {
                ui_show_toast("Hidden SSID");
            } else if ((b->sec_flags & (UI_WIFI_SEC_WPA | UI_WIFI_SEC_WPA2)) == 0U &&
                       (b->sec_flags & UI_WIFI_SEC_WPA3) != 0U) {
                ui_show_toast("WPA3-only unsupported");
            } else if ((b->sec_flags & (UI_WIFI_SEC_WPA | UI_WIFI_SEC_WPA2)) == 0U || b->saved) {
                int rc = ui_srv_wifi_connect(b->ssid, NULL);
                ui_show_toast((rc == 0) ? "Connecting..." : "Wi-Fi busy");
            } else {
                set_copy_ssid(s_wifi_target_ssid, b->ssid);
                s_wifi_pw_buf[0] = '\0';
                s_wifi_pw_len = 0U;
                s_wifi_kb_sym = 0U;
                s_wifi_kb_shift = 0U;
                s_wifi_kb_hot = -1;
                s_wifi_pw_mode = 1U;
            }
        }
        ui_request_render();
        return;
    }
    if (s_set_page == SET_WIFI_ADV) {
        struct ui_wifi_stats wst;
        ui_srv_wifi_get(&wst);
        if (row == 0) {
            settings_open_page(SET_WIFI_SAVED, 1);
            return;
        } else if (row == 1) {
            if (wst.link_state == 7U) {
                int rc = ui_srv_wifi_dhcp_renew();
                ui_show_toast((rc == 0) ? "Renewing DHCP..." : "Wi-Fi busy");
            } else {
                ui_show_toast("Not connected");
            }
        } else if (row == 3) {
            if (wst.gw != 0U) {
                int rc = ui_srv_wifi_ping_gw();
                ui_show_toast((rc == 0) ? "Pinging gateway..." : "Wi-Fi busy");
            } else {
                ui_show_toast("No IP / gateway");
            }
        }
        ui_request_render();
        return;
    }
    if (s_set_page == SET_WIFI_SAVED) {
        if (row >= 0 && (uint32_t)row < s_wifi_saved_cnt) {
            if (ui_srv_wifi_forget(s_wifi_saved_snap[row].ssid) == 0) {
                ui_show_toast("Network forgotten");
                wifi_refresh_saved();
            }
        }
        ui_request_render();
        return;
    }
    if (s_set_page == SET_SOUND) {
        struct ui_audio_stats aud;
        ui_srv_audio_get(&aud);
        if (row == 1) {
            (void)ui_srv_audio_set_mute(aud.muted ? 0 : 1);
        } else if (row == 2) {
            uint8_t next_r = (aud.route == 1U) ? 2U : ((aud.route == 2U) ? 3U : 1U);
            (void)ui_srv_audio_set_route(next_r);
        } else if (row == 3) {
            int rc = ui_srv_audio_beep();
            ui_show_toast((rc == 0) ? "Playing test tone" : ui_srv_audio_err_str(rc));
        } else if (row == 4) {
            uint8_t next_m = (!aud.pcm_rx_active) ? 1U : ((aud.mic == 1U) ? 2U : 0U);
            int rc = ui_srv_audio_mic_toggle(next_m);
            if (rc != 0 && next_m != 0U) {
                ui_show_toast(ui_srv_audio_err_str(rc));
            }
        } else if (row == 5) {
            int rc = ui_srv_audio_set_loopback(aud.loopback ? 0 : 1);
            if (rc != 0 && !aud.loopback) {
                ui_show_toast(ui_srv_audio_err_str(rc));
            }
        }
        ui_request_render();
        return;
    }
    if (s_set_page == SET_DISPLAY) {
        if (row == 0) {
            ui_set_theme(UI_THEME_GINGERBREAD);
        } else if (row == 1) {
            ui_set_theme(UI_THEME_HOLO);
        } else if (row == 3) {
            struct ui_sys_stats st;
            ui_srv_get_stats(&st);
            static const uint32_t k_dim_opts[5] = { 10000U, 15000U, 20000U, 30000U, 0U };
            uint32_t next_dim = 0U;
            int found = -1;
            for (int i = 0; i < 5; i++) {
                if (st.auto_dim_ms == k_dim_opts[i]) {
                    found = i;
                    break;
                }
            }
            for (int step = 1; step <= 5; step++) {
                uint32_t cand = k_dim_opts[(found + step) % 5];
                if (cand == 0U || st.auto_sleep_ms == 0U || cand < st.auto_sleep_ms) {
                    next_dim = cand;
                    break;
                }
            }
            ui_srv_set_auto_dim_ms(next_dim);
        } else if (row == 4) {
            struct ui_sys_stats st;
            ui_srv_get_stats(&st);
            uint32_t next_ms = (st.auto_sleep_ms == 15000U) ? 30000U
                             : ((st.auto_sleep_ms == 30000U) ? 60000U
                             : ((st.auto_sleep_ms == 60000U) ? 0U : 15000U));
            ui_srv_set_auto_sleep_ms(next_ms);
        } else if (row == 5) {
            ui_srv_open_wallpaper_picker();
            return;
        } else if (row == 6) {
            struct ui_sys_stats st;
            ui_srv_get_stats(&st);
            ui_srv_set_dvfs_sched(st.dvfs_sched ? 0 : 1);
        }
    } else if (s_set_page == SET_BATTERY && row == 1) {
        struct ui_sys_stats st;
        ui_srv_get_stats(&st);
        ui_srv_set_charging(st.chg_user_off ? 1 : 0);
    } else if (s_set_page == SET_DATETIME && (row == 0 || row == 1)) {
        uint8_t wd = 0U;
        ui_srv_get_datetime(&s_ed_year, &s_ed_mon, &s_ed_day, &wd,
                            &s_ed_hh, &s_ed_mm, &s_ed_ss);
        s_dt_edit = (row == 0) ? 1U : 2U;
        s_dt_hot = -1;
    } else if (s_set_page == SET_ABOUT && row == 5) {
        settings_open_page(SET_LICENSES, 1);
        return;
    } else if (s_set_page == SET_LICENSES && row == 4) {
        settings_open_page(SET_PHOTO_LICENSES, 1);
        return;
    }
    ui_request_render();
}

static void settings_on_act(void *user, int hit_id) {
    (void)user;
    if (hit_id == UI_ACT_HIT_1) {
        if (s_set_page == SET_WIFI) {
            wifi_maybe_autoscan(1);
        } else if (s_set_page == SET_WIFI_SAVED) {
            wifi_refresh_saved();
        }
        ui_request_render();
    }
}

static int settings_on_back_cb(void *user) {
    (void)user;
    if (s_set_page == SET_WIFI && s_wifi_pw_mode != 0U) {
        s_wifi_pw_mode = 0U;
        ui_request_render();
        return 1;
    }
    if (s_set_page == SET_DATETIME && s_dt_edit != 0U) {
        s_dt_edit = 0U;
        ui_request_render();
        return 1;
    }
    if (s_set_page != SET_MAIN) {
        settings_open_page(settings_parent_page(s_set_page), 1);
        return 1;
    }
    return 0;
}

static void settings_on_slider(void *user, int row, uint8_t pct, int commit) {
    (void)user;
    (void)row;
    if (s_set_page == SET_SOUND) {
        (void)ui_srv_audio_set_volume(pct);
        ui_request_render();
        return;
    }
    ui_set_backlight_live(pct, commit);
}

static void settings_on_reset(void) {
    s_set_init = 0U;
    for (int i = 0; i < (int)SET_PAGE_COUNT; i++) {
        s_set_scroll[i] = 0;
    }
    s_set_trans_active = 0U;
    s_set_trans_ox = 0;
    s_dt_edit = 0U;
    s_wifi_pw_mode = 0U;
    s_wifi_want_scan = 0U;
    s_set_page = SET_MAIN;
    ui_page_init(&s_set_pg, "Settings", 1, NULL, &g_ic_menu_refresh);
    s_set_pg.icon = &g_ic_app_settings;
    s_set_pg.on_row_at = settings_row_at;
    s_set_pg.on_row_tap = settings_on_row_tap;
    s_set_pg.on_act = settings_on_act;
    s_set_pg.on_back = settings_on_back_cb;
    s_set_pg.on_slider = settings_on_slider;
    settings_init_list(SET_MAIN, 0);
}

static void settings_on_enter(void) {
    if (!s_set_init) {
        s_set_init = 1U;
        for (int i = 0; i < (int)SET_PAGE_COUNT; i++) {
            s_set_scroll[i] = 0;
        }
        settings_open_page(SET_MAIN, 0);
    } else {
        s_set_trans_active = 0U;
        s_set_trans_ox = 0;
        ui_page_reset_hot(&s_set_pg);
        if (s_set_page == SET_WIFI) {
            s_wifi_want_scan = 1U;
            wifi_refresh_snap();
            wifi_maybe_autoscan(1);
        }
    }
}

static void settings_on_command(int cmd, int arg) {
    if (cmd == UI_CMD_SETTINGS_JUMP &&
        arg >= (int)SET_MAIN && arg < (int)SET_PAGE_COUNT) {
        s_set_init = 1U;
        settings_open_page((enum settings_page)arg, 0);
    }
}

static const char *settings_audio_route_lbl(uint8_t r) {
    switch (r) {
    case 1U:  return "Speaker";
    case 2U:  return "Earpiece";
    case 3U:  return "Headset";
    default:  return "Off";
    }
}

static void settings_render_main(struct gfx_ctx *ctx, int16_t ox,
                                 const struct ui_list_state *list) {
    struct ui_sys_stats st;
    ui_srv_get_stats(&st);
    struct ui_audio_stats aud;
    ui_srv_audio_get(&aud);
    uint32_t hh = 0U, mm = 0U, ss = 0U;
    ui_srv_get_hms(&hh, &mm, &ss, NULL);

    int16_t ybase = (int16_t)(UI_CONTENT_Y0 - list->scroll_y);
    ui_draw_section_header(ctx, ox, ybase, "DEVICE");

    char sub[40];
    size_t pos;
    for (int i = 0; i < SET_MAIN_CAT_CNT; i++) {
        if (i == SET_DEV_CAT_CNT) {
            ui_draw_section_header(ctx, ox,
                                   (int16_t)(ybase + SET_HDR_H + SET_DEV_CAT_CNT * SET_CAT_H),
                                   "SYSTEM");
        }
        int16_t ry = (int16_t)(ybase + set_cat_rel_y(i));
        if (ry + SET_CAT_H <= UI_CONTENT_Y0 || ry >= UI_H) {
            continue;
        }
        pos = 0U;
        sub[0] = '\0';
        switch (s_set_cats[i].page) {
        case SET_WIFI: {
            struct ui_wifi_stats wst;
            ui_srv_wifi_get(&wst);
            if (wst.link_state == 7U && wst.ssid[0] != '\0') {
                ui_fmt_str(sub, sizeof(sub), &pos, wst.ssid);
            } else if (wst.scanning) {
                ui_fmt_str(sub, sizeof(sub), &pos, "Scanning...");
            } else if (wst.link_state >= 4U) {
                ui_fmt_str(sub, sizeof(sub), &pos, wst.busy ? "Working..." : "On");
            } else {
                ui_fmt_str(sub, sizeof(sub), &pos, "Off");
            }
            break;
        }
        case SET_DISPLAY:
            ui_fmt_str(sub, sizeof(sub), &pos,
                       (ui_theme_id_cur() == UI_THEME_HOLO) ? "Holo Dark, " : "Gingerbread, ");
            ui_fmt_u32(sub, sizeof(sub), &pos, ui_get_backlight());
            ui_fmt_ch(sub, sizeof(sub), &pos, '%');
            break;
        case SET_SOUND:
            if (aud.muted) {
                ui_fmt_str(sub, sizeof(sub), &pos, "Muted | ");
            } else {
                ui_fmt_str(sub, sizeof(sub), &pos, settings_audio_route_lbl(aud.route));
                ui_fmt_str(sub, sizeof(sub), &pos, ", ");
                ui_fmt_u32(sub, sizeof(sub), &pos, aud.volume);
                ui_fmt_str(sub, sizeof(sub), &pos, "% | ");
            }
            ui_fmt_str(sub, sizeof(sub), &pos, aud.dsp_booted ? "DSP ON" : "DSP OFF");
            break;
        case SET_BATTERY:
            if (st.battery_valid) {
                ui_fmt_u32(sub, sizeof(sub), &pos, st.battery_pct);
                ui_fmt_str(sub, sizeof(sub), &pos, "% | ");
                ui_fmt_u32(sub, sizeof(sub), &pos, st.battery_mv);
                ui_fmt_str(sub, sizeof(sub), &pos, " mV");
                if (st.charging) {
                    ui_fmt_str(sub, sizeof(sub), &pos, " | Charging");
                }
            } else {
                ui_fmt_str(sub, sizeof(sub), &pos,
                           st.battery_ok ? "Battery --%" : "No battery");
            }
            break;
        case SET_USB:
            ui_fmt_str(sub, sizeof(sub), &pos,
                       st.usb_cfg ? "USB connected" : "Disconnected");
            break;
        case SET_INPUT:
            ui_fmt_str(sub, sizeof(sub), &pos, "Touchscreen & keys");
            break;
        case SET_MEMORY:
            ui_fmt_u32(sub, sizeof(sub), &pos, st.mm_free_bytes >> 20);
            ui_fmt_str(sub, sizeof(sub), &pos, " MiB RAM free");
            break;
        case SET_DATETIME:
            ui_fmt_2d(sub, sizeof(sub), &pos, hh);
            ui_fmt_ch(sub, sizeof(sub), &pos, ':');
            ui_fmt_2d(sub, sizeof(sub), &pos, mm);
            ui_fmt_ch(sub, sizeof(sub), &pos, ':');
            ui_fmt_2d(sub, sizeof(sub), &pos, ss);
            break;
        default:
            ui_fmt_str(sub, sizeof(sub), &pos, "CatFishOS 0.2 | GT-S5222");
            break;
        }
        ui_draw_icon_row(ctx, ox, ry, SET_CAT_H, s_set_cats[i].icon,
                         s_set_cats[i].title, sub, list->hot_row == i, 1);
    }
}

static void draw_dt_stepper(struct gfx_ctx *ctx, int16_t cx, int16_t w,
                            const char *val, const char *lbl, int hot_p, int hot_m) {
    const struct ui_theme *t = ui_theme_cur();
    ui_kit_draw_key(ctx, cx, 92, w, 34, "+", GFX_RGB(0x1E, 0x20, 0x24), t->accent, hot_p);
    gfx_fill_rect(ctx, cx, 132, w, 44, GFX_RGB(0x10, 0x10, 0x12));
    gfx_rect_outline(ctx, cx, 132, w, 44, t->divider);
    ui_draw_centered_text(ctx, (int16_t)(cx + w / 2), 144, &g_font_ui_xl, val, t->text_pri, t->text_pri);
    ui_kit_draw_key(ctx, cx, 182, w, 34, "-", GFX_RGB(0x1E, 0x20, 0x24), t->accent, hot_m);
    ui_draw_centered_text(ctx, (int16_t)(cx + w / 2), 222, &g_font_ui_sm, lbl, t->text_sec, t->text_sec);
}

static void settings_render_dt_editor(struct gfx_ctx *ctx, int16_t ox) {
    const struct ui_theme *t = ui_theme_cur();
    static const char *const k_mon[12] = {
        "Jan", "Feb", "Mar", "Apr", "May", "Jun",
        "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"
    };
    char b0[12], b1[12], b2[12];
    size_t pos;

    if (s_dt_edit == 1U) {
        pos = 0U; ui_fmt_2d(b0, sizeof(b0), &pos, s_ed_hh);
        pos = 0U; ui_fmt_2d(b1, sizeof(b1), &pos, s_ed_mm);
        draw_dt_stepper(ctx, (int16_t)(ox + 32),  72, b0, "HOUR", s_dt_hot == 0, s_dt_hot == 1);
        ui_draw_centered_text(ctx, (int16_t)(ox + 120), 144, &g_font_ui_xl, ":", t->accent, t->accent);
        draw_dt_stepper(ctx, (int16_t)(ox + 136), 72, b1, "MIN",  s_dt_hot == 2, s_dt_hot == 3);
    } else {
        pos = 0U; ui_fmt_2d(b0, sizeof(b0), &pos, s_ed_day);
        pos = 0U; ui_fmt_str(b1, sizeof(b1), &pos, k_mon[(s_ed_mon >= 1U && s_ed_mon <= 12U) ? (s_ed_mon - 1U) : 0U]);
        pos = 0U; ui_fmt_u32(b2, sizeof(b2), &pos, s_ed_year);
        draw_dt_stepper(ctx, (int16_t)(ox + 14),  66, b0, "DAY",   s_dt_hot == 0, s_dt_hot == 1);
        draw_dt_stepper(ctx, (int16_t)(ox + 86),  66, b1, "MONTH", s_dt_hot == 2, s_dt_hot == 3);
        draw_dt_stepper(ctx, (int16_t)(ox + 158), 66, b2, "YEAR",  s_dt_hot == 4, s_dt_hot == 5);
    }

    ui_kit_draw_key(ctx, (int16_t)(ox + 16),  260, 98, 38, "CANCEL",
                    GFX_RGB(0x1E, 0x1E, 0x22), t->text_sec, s_dt_hot == 10);
    ui_kit_draw_key(ctx, (int16_t)(ox + 126), 260, 98, 38, "SET",
                    t->accent_dark, GFX_RGB(0xFF, 0xFF, 0xFF), s_dt_hot == 11);
}

static int dt_editor_hit(int16_t x, int16_t y) {
    if (y >= 260 && y < 298) {
        if (x >= 16 && x < 114) return 10;
        if (x >= 126 && x < 224) return 11;
        return -1;
    }
    if (s_dt_edit == 1U) {
        int col = (x >= 32 && x < 104) ? 0 : ((x >= 136 && x < 208) ? 1 : -1);
        if (col < 0) return -1;
        if (y >= 92 && y < 126) return col * 2;
        if (y >= 182 && y < 216) return col * 2 + 1;
        return -1;
    }
    int col = (x >= 14 && x < 80) ? 0 : ((x >= 86 && x < 152) ? 1 : ((x >= 158 && x < 224) ? 2 : -1));
    if (col < 0) return -1;
    if (y >= 92 && y < 126) return col * 2;
    if (y >= 182 && y < 216) return col * 2 + 1;
    return -1;
}

static int dt_editor_input(const struct ipc_msg *msg) {
    if (msg->type == IPC_MSG_TOUCH_DOWN) {
        int16_t x = (int16_t)msg->arg[0];
        int16_t y = (int16_t)msg->arg[1];
        if (ui_actionbar_hit(x, y, 1, 0, 0) == UI_ACT_HIT_BACK) {
            s_dt_edit = 0U;
            ui_request_render();
            return 1;
        }
        s_dt_hot = (int8_t)dt_editor_hit(x, y);
        if (s_dt_hot >= 0) {
            ui_request_render();
        }
        return 1;
    }
    if (msg->type == IPC_MSG_TOUCH_UP) {
        int16_t x = (int16_t)msg->arg[0];
        int16_t y = (int16_t)msg->arg[1];
        int8_t hot = s_dt_hot;
        s_dt_hot = -1;
        if (hot >= 0 && dt_editor_hit(x, y) == (int)hot) {
            if (hot == 10) {
                s_dt_edit = 0U;
            } else if (hot == 11) {
                if (s_dt_edit == 1U) {
                    s_ed_ss = 0U;
                }
                if (ui_srv_set_datetime(s_ed_year, s_ed_mon, s_ed_day, s_ed_hh, s_ed_mm, s_ed_ss) == 0) {
                    ui_show_toast((s_dt_edit == 1U) ? "Time updated" : "Date updated");
                } else {
                    ui_show_toast("RTC sync failed");
                }
                s_dt_edit = 0U;
            } else if (s_dt_edit == 1U) {
                if (hot == 0) s_ed_hh = (uint8_t)((s_ed_hh + 1U) % 24U);
                else if (hot == 1) s_ed_hh = (s_ed_hh == 0U) ? 23U : (uint8_t)(s_ed_hh - 1U);
                else if (hot == 2) s_ed_mm = (uint8_t)((s_ed_mm + 1U) % 60U);
                else if (hot == 3) s_ed_mm = (s_ed_mm == 0U) ? 59U : (uint8_t)(s_ed_mm - 1U);
            } else {
                uint8_t dim = ui_srv_days_in_month(s_ed_year, s_ed_mon);
                if (hot == 0) s_ed_day = (s_ed_day >= dim) ? 1U : (uint8_t)(s_ed_day + 1U);
                else if (hot == 1) s_ed_day = (s_ed_day <= 1U) ? dim : (uint8_t)(s_ed_day - 1U);
                else if (hot == 2) s_ed_mon = (s_ed_mon >= 12U) ? 1U : (uint8_t)(s_ed_mon + 1U);
                else if (hot == 3) s_ed_mon = (s_ed_mon <= 1U) ? 12U : (uint8_t)(s_ed_mon - 1U);
                else if (hot == 4 && s_ed_year < 2099U) s_ed_year++;
                else if (hot == 5 && s_ed_year > 2000U) s_ed_year--;
                dim = ui_srv_days_in_month(s_ed_year, s_ed_mon);
                if (s_ed_day > dim) {
                    s_ed_day = dim;
                }
            }
        }
        ui_request_render();
        return 1;
    }
    return 0;
}

static void settings_render_battery_chart(struct gfx_ctx *ctx, int16_t ox,
                                        const struct ui_sys_stats *st) {
    const struct ui_theme *t = ui_theme_cur();
    char hdr[32], mv[16];
    size_t pos = 0U;
    if (st->battery_valid) {
        ui_fmt_u32(hdr, sizeof(hdr), &pos, st->battery_pct);
        ui_fmt_str(hdr, sizeof(hdr), &pos, "% - ");
        ui_fmt_str(hdr, sizeof(hdr), &pos,
                   st->charge_full ? "Charged" : (st->charging ? "Charging" : "Discharging"));
    } else {
        ui_fmt_str(hdr, sizeof(hdr), &pos, st->battery_ok ? "--% - Measuring" : "No battery");
    }

    gfx_fill_rect(ctx, ox, UI_CONTENT_Y0, UI_W, 24, GFX_RGB(0x0D, 0x0D, 0x0D));
    gfx_draw_text_clipped(ctx, (int16_t)(ox + 10), (int16_t)(UI_CONTENT_Y0 + 5), 160,
                          &g_font_ui_md, hdr, t->text_pri);
    if (st->battery_valid) {
        pos = 0U;
        ui_fmt_u32(mv, sizeof(mv), &pos, st->battery_mv);
        ui_fmt_str(mv, sizeof(mv), &pos, " mV");
        int16_t mvw = gfx_measure_text(&g_font_ui_sm, mv);
        gfx_draw_text(ctx, (int16_t)(ox + UI_W - 10 - mvw), (int16_t)(UI_CONTENT_Y0 + 7),
                      &g_font_ui_sm, mv, t->text_sec);
    }
    gfx_fill_rect(ctx, ox, (int16_t)(UI_CONTENT_Y0 + 24), UI_W, 1, t->divider);

    /* ICS 4.0.3 Battery History Chart box */
    int16_t gx = (int16_t)(ox + 8);
    int16_t gy = 85;
    int16_t gw = UI_W - 16; /* 224 px */
    int16_t gh = 68;        /* 85..153 */
    gfx_fill_rect(ctx, gx, gy, gw, gh, GFX_RGB(0x08, 0x09, 0x0B));
    for (int i = 1; i <= 3; i++) {
        int16_t ly = (int16_t)(gy + ((gh * i) >> 2));
        gfx_fill_rect(ctx, gx, ly, gw, 1, GFX_RGB(0x1A, 0x1C, 0x20));
    }
    gfx_rect_outline(ctx, gx, gy, gw, gh, GFX_RGB(0x28, 0x2A, 0x30));

    /* Single UI thread, non-reentrant: keep 2.25 KiB history buffer off SVC stack */
    static struct ui_bat_sample s_bat_hist[UI_BAT_HIST_MAX];
    struct ui_bat_hist_meta meta;
    uint32_t n = ui_srv_get_bat_history(s_bat_hist, UI_BAT_HIST_MAX, &meta);

    int16_t inner_x = (int16_t)(gx + 1);
    int16_t inner_w = (int16_t)(gw - 2);
    int16_t bot_y = (int16_t)(gy + gh - 2);
    int16_t span_y = (int16_t)(gh - 6);

    uint32_t t0 = meta.span_start_s;
    uint32_t t1 = meta.span_end_s;
    uint32_t span_s = (t1 > t0) ? (t1 - t0) : 1U;
    if (span_s > UI_BAT_HIST_WINDOW_S) {
        span_s = UI_BAT_HIST_WINDOW_S;
        t0 = t1 - span_s;
    }

    /* Hoist fixed-point reciprocals outside the per-column loop */
    uint32_t dt_q12 = (inner_w > 1) ? ((span_s << 12) / (uint32_t)(inner_w - 1)) : 0U;
    uint32_t rel_t_q12 = 0U;
    uint32_t si = 0U;
    uint32_t seg_inv_q20 = 0U;
    uint32_t seg_dt = 0U;
    if (n >= 2U) {
        seg_dt = (s_bat_hist[1].uptime_s > s_bat_hist[0].uptime_s) ? (s_bat_hist[1].uptime_s - s_bat_hist[0].uptime_s) : 0U;
        seg_inv_q20 = (seg_dt > 0U) ? ((1U << 20) / seg_dt) : 0U;
    }

    int16_t prev_yc = -1;
    uint16_t y_mul_q16 = (uint16_t)(((uint32_t)span_y << 16) / 100U);

    /* State indicator tracks under chart (y=155..167) */
    gfx_fill_rect(ctx, gx, 155, gw, 13, GFX_RGB(0x06, 0x06, 0x06));
    gfx_fill_rect(ctx, gx, 170, gw, 1, t->divider);

    for (int16_t px = 0; px < inner_w; px++) {
        uint32_t ts_s = t0 + (rel_t_q12 >> 12);
        uint8_t pct = st->battery_valid ? st->battery_pct : 0U;
        uint8_t fl = st->charging ? UI_BAT_F_CHARGING : 0U;

        if (n == 1U) {
            pct = s_bat_hist[0].pct;
            fl = s_bat_hist[0].flags;
        } else if (n >= 2U) {
            while (si + 1U < n - 1U && s_bat_hist[si + 1U].uptime_s <= ts_s) {
                si++;
                seg_dt = (s_bat_hist[si + 1U].uptime_s > s_bat_hist[si].uptime_s)
                       ? (s_bat_hist[si + 1U].uptime_s - s_bat_hist[si].uptime_s) : 0U;
                seg_inv_q20 = (seg_dt > 0U) ? ((1U << 20) / seg_dt) : 0U;
            }
            if (ts_s <= s_bat_hist[0].uptime_s) {
                pct = s_bat_hist[0].pct;
                fl = s_bat_hist[0].flags;
            } else if (ts_s >= s_bat_hist[n - 1U].uptime_s) {
                pct = s_bat_hist[n - 1U].pct;
                fl = s_bat_hist[n - 1U].flags;
            } else {
                fl = s_bat_hist[si].flags;
                int32_t p0 = (int32_t)s_bat_hist[si].pct;
                int32_t p1 = (int32_t)s_bat_hist[si + 1U].pct;
                if (seg_dt > 0U && p0 != p1) {
                    uint32_t off_s = ts_s - s_bat_hist[si].uptime_s;
                    uint32_t frac_q12 = (off_s * seg_inv_q20) >> 8;
                    if (frac_q12 > 4096U) {
                        frac_q12 = 4096U;
                    }
                    pct = (uint8_t)(p0 + (((p1 - p0) * (int32_t)frac_q12) >> 12));
                } else {
                    pct = (uint8_t)p0;
                }
            }
        }
        if (pct > 100U) {
            pct = 100U;
        }

        int16_t dy = (int16_t)(((uint32_t)pct * (uint32_t)y_mul_q16 + 0x8000U) >> 16);
        int16_t yc = (int16_t)(bot_y - dy);
        if (yc <= gy + 1) {
            yc = (int16_t)(gy + 2);
        }

        int16_t ax = (int16_t)(inner_x + px);
        if (bot_y > yc) {
            gfx_fill_rect(ctx, ax, yc, 1, (int16_t)(bot_y - yc + 1), GFX_RGB(0x52, 0x56, 0x5E));
        }

        uint16_t line_col = GFX_RGB(0x7A, 0xCC, 0x18);
        if ((fl & UI_BAT_F_CHARGING) != 0U) {
            line_col = GFX_RGB(0x44, 0xDD, 0x66);
        } else if (pct <= 10U) {
            line_col = GFX_RGB(0xEE, 0x33, 0x22);
        } else if (pct <= 25U) {
            line_col = GFX_RGB(0xFF, 0xBB, 0x33);
        }

        if (prev_yc >= 0 && ui_abs16((int16_t)(yc - prev_yc)) > 1) {
            int16_t sy0 = (prev_yc < yc) ? prev_yc : yc;
            int16_t sy1 = (prev_yc > yc) ? prev_yc : yc;
            gfx_fill_rect(ctx, ax, sy0, 1, (int16_t)(sy1 - sy0 + 1), line_col);
        }
        gfx_fill_rect(ctx, ax, (int16_t)(yc - 1), 1, 2, line_col);
        prev_yc = yc;

        /* State bars: Charging (top), Screen On (mid), CPU 208MHz Awake (bottom) */
        if ((fl & UI_BAT_F_CHARGING) != 0U) {
            gfx_fill_rect(ctx, ax, 156, 1, 3, GFX_RGB(0x55, 0xCC, 0x22));
        }
        if ((fl & UI_BAT_F_SCREEN_ON) != 0U) {
            gfx_fill_rect(ctx, ax, 160, 1, 3, t->accent);
        }
        if ((fl & UI_BAT_F_CPU_FAST) != 0U) {
            gfx_fill_rect(ctx, ax, 164, 1, 2, GFX_RGB(0xE8, 0x99, 0x22));
        }
        rel_t_q12 += dt_q12;
    }

    uint32_t sec = meta.session_s;
    uint32_t h = sec / 3600U;
    uint32_t m = (sec % 3600U) / 60U;
    uint32_t s = sec % 60U;
    char olbl[36];
    pos = 0U;
    ui_fmt_str(olbl, sizeof(olbl), &pos,
               meta.charging_now ? "Charging: " : "On battery: ");
    ui_fmt_u32(olbl, sizeof(olbl), &pos, h);
    ui_fmt_str(olbl, sizeof(olbl), &pos, "h ");
    ui_fmt_2d(olbl, sizeof(olbl), &pos, m);
    ui_fmt_str(olbl, sizeof(olbl), &pos, "m ");
    ui_fmt_2d(olbl, sizeof(olbl), &pos, s);
    ui_fmt_ch(olbl, sizeof(olbl), &pos, 's');
    ui_draw_centered_text(ctx, (int16_t)(ox + UI_W / 2), (int16_t)(gy + 28), &g_font_ui_sm,
                          olbl, GFX_RGB(0xFF, 0xFF, 0xFF), GFX_RGB(0x00, 0x00, 0x00));
}

static void settings_render_display(struct gfx_ctx *ctx, int16_t ox,
                                    const struct ui_list_state *list,
                                    const struct ui_sys_stats *st) {
    char r0[16];
    size_t pos;
    uint8_t bl = ui_get_backlight();
    enum ui_theme_id tid = ui_theme_id_cur();

    ui_draw_list_row(ctx, list, ox, 0U, "Gingerbread",
                     "Android 2.3 green accent", NULL,
                     tid == UI_THEME_GINGERBREAD, UI_ROW_RADIO, tid == UI_THEME_GINGERBREAD);
    ui_draw_list_row(ctx, list, ox, 1U, "Holo Dark",
                     "Android 4.x cyan accent", NULL,
                     tid == UI_THEME_HOLO, UI_ROW_RADIO, tid == UI_THEME_HOLO);
    pos = 0U;
    ui_fmt_u32(r0, sizeof(r0), &pos, bl);
    ui_fmt_ch(r0, sizeof(r0), &pos, '%');
    ui_draw_list_row(ctx, list, ox, 2U, "Brightness", NULL, r0, 0, UI_ROW_SLIDER, bl);

    pos = 0U;
    if (st->auto_dim_ms == 0U) {
        ui_fmt_str(r0, sizeof(r0), &pos, "OFF");
    } else {
        ui_fmt_u32(r0, sizeof(r0), &pos, st->auto_dim_ms / 1000U);
        ui_fmt_ch(r0, sizeof(r0), &pos, 's');
    }
    ui_draw_list_row(ctx, list, ox, 3U, "Screen Dim Timeout",
                     "Dim backlight before sleep", r0, st->auto_dim_ms > 0U, UI_ROW_PLAIN, 0);

    pos = 0U;
    if (st->auto_sleep_ms == 0U) {
        ui_fmt_str(r0, sizeof(r0), &pos, "OFF");
    } else {
        ui_fmt_u32(r0, sizeof(r0), &pos, st->auto_sleep_ms / 1000U);
        ui_fmt_ch(r0, sizeof(r0), &pos, 's');
    }
    ui_draw_list_row(ctx, list, ox, 4U, "Screen Sleep Timeout",
                     "Auto-sleep on inactivity", r0, st->auto_sleep_ms > 0U, UI_ROW_PLAIN, 0);
    ui_draw_list_row(ctx, list, ox, 5U, "Wallpaper",
                     ui_srv_wallpaper_name(ui_srv_get_wallpaper()),
                     ">", 0, UI_ROW_PLAIN, 0);
    ui_draw_list_row(ctx, list, ox, 6U, "CPU Frequency Scaling",
                     st->dvfs_sched ? "Auto 26-208 MHz (Sched)" : "Fixed 208 MHz",
                     st->dvfs_sched ? "AUTO" : "MAX", st->dvfs_sched, UI_ROW_TOGGLE, st->dvfs_sched);
    ui_draw_list_row(ctx, list, ox, 7U, "Display Panel",
                     "240x320 QVGA LCD", NULL, 0, UI_ROW_PLAIN, 0);
}

static void settings_render_sound(struct gfx_ctx *ctx, int16_t ox,
                                  const struct ui_list_state *list) {
    struct ui_audio_stats aud;
    char l0[48], r0[16];
    size_t pos;

    ui_srv_audio_get(&aud);
    pos = 0U;
    ui_fmt_u32(r0, sizeof(r0), &pos, aud.volume);
    ui_fmt_ch(r0, sizeof(r0), &pos, '%');
    ui_draw_list_row(ctx, list, ox, 0U, "Master Volume", NULL, r0,
                     0, UI_ROW_SLIDER, aud.volume);
    ui_draw_list_row(ctx, list, ox, 1U, "Mute Audio",
                     aud.muted ? "Output silenced" : "Audio active", NULL,
                     aud.muted, UI_ROW_TOGGLE, aud.muted);
    ui_draw_list_row(ctx, list, ox, 2U, "Output Path",
                     "Tap to switch SPK / RCV / HS",
                     settings_audio_route_lbl(aud.route), 1, UI_ROW_PLAIN, 0);
    ui_draw_list_row(ctx, list, ox, 3U, "Test Sound",
                     "Play 8 kHz Q15 PCM chime",
                     aud.pcm_tx_active ? "PLAY" : "BEEP",
                     aud.pcm_tx_active || aud.tone_active, UI_ROW_PLAIN, 0);

    const char *mic_lbl = aud.pcm_rx_active
                        ? ((aud.mic == 2U) ? "Headset MIC2" : "Main MIC1")
                        : "Mic off (tap to capture)";
    pos = 0U;
    if (aud.pcm_rx_active) {
        ui_fmt_str(l0, sizeof(l0), &pos, mic_lbl);
        ui_fmt_str(l0, sizeof(l0), &pos, " | RMS ");
        ui_fmt_u32(l0, sizeof(l0), &pos, aud.mic_rms_pct);
        ui_fmt_str(l0, sizeof(l0), &pos, "% PK ");
        ui_fmt_u32(l0, sizeof(l0), &pos, aud.mic_peak_pct);
        ui_fmt_ch(l0, sizeof(l0), &pos, '%');
        pos = 0U;
        ui_fmt_u32(r0, sizeof(r0), &pos, aud.mic_rms_pct);
        ui_fmt_ch(r0, sizeof(r0), &pos, '%');
    } else {
        ui_fmt_str(l0, sizeof(l0), &pos, mic_lbl);
        pos = 0U;
        ui_fmt_str(r0, sizeof(r0), &pos, "OFF");
    }
    ui_draw_list_row(ctx, list, ox, 4U, "Microphone Capture", l0, r0,
                     aud.pcm_rx_active, UI_ROW_PLAIN, 0);
    ui_draw_list_row(ctx, list, ox, 5U, "Mic Loopback",
                     "Route mic live to output", NULL,
                     aud.loopback, UI_ROW_TOGGLE, aud.loopback);
    pos = 0U;
    ui_fmt_str(l0, sizeof(l0), &pos,
               aud.dsp_booted ? "TeakLite DSP online" : "Waiting for part_3 FW");
    ui_fmt_str(l0, sizeof(l0), &pos, " (irqs ");
    ui_fmt_u32(l0, sizeof(l0), &pos, aud.dsp_irqs);
    ui_fmt_ch(l0, sizeof(l0), &pos, ')');
    ui_draw_list_row(ctx, list, ox, 6U, "Audio DSP", l0,
                     aud.dsp_booted ? "ON" : "OFF", aud.dsp_booted, UI_ROW_PLAIN, 0);
}

static void settings_render_battery(struct gfx_ctx *ctx, int16_t ox,
                                    const struct ui_list_state *list,
                                    const struct ui_sys_stats *st) {
    static const char *const k_chg_src[5] = {
        "Not connected", "USB", "AC Adapter", "Accessory", "Car Kit"
    };
    const char *chg_src = (st->charger_type < 5U) ? k_chg_src[st->charger_type] : "Not connected";
    const char *chg_badge = st->charge_full ? "FULL" : (st->charging ? "CHG" : "OFF");

    ui_draw_list_row(ctx, list, ox, 0U, "Charger Status",
                     chg_src, chg_badge,
                     (st->charging || st->charge_full) ? 1 : 0, UI_ROW_PLAIN, 0);
    ui_draw_list_row(ctx, list, ox, 1U, "USB Charging",
                     st->chg_user_off ? "Paused by user" : "Charging enabled",
                     NULL, st->charging, UI_ROW_TOGGLE, st->chg_user_off ? 0 : 1);
    ui_draw_list_row(ctx, list, ox, 2U, "Battery Health",
                     st->battery_ok ? "Good (Li-Ion)" : "No battery detected",
                     st->battery_ok ? "GOOD" : "NONE",
                     st->battery_ok, UI_ROW_PLAIN, 0);
    ui_draw_list_row(ctx, list, ox, 3U, "Power Management",
                     st->pmu_present ? "MAX8985 PMIC" : "Not detected",
                     st->pmu_present ? "ON" : "OFF",
                     st->pmu_present, UI_ROW_PLAIN, 0);

    struct ui_bat_hist_meta bmeta;
    (void)ui_srv_get_bat_history(NULL, 0U, &bmeta);
    char l0[48];
    size_t pos = 0U;
    ui_fmt_u32(l0, sizeof(l0), &pos, bmeta.count);
    ui_fmt_str(l0, sizeof(l0), &pos, " samples (24h window)");
    ui_draw_list_row(ctx, list, ox, 4U, "History Log", l0, "24H", 0, UI_ROW_PLAIN, 0);

    settings_render_battery_chart(ctx, ox, st);
}

static void settings_render_usb(struct gfx_ctx *ctx, int16_t ox,
                                const struct ui_list_state *list,
                                const struct ui_sys_stats *st) {
    ui_draw_list_row(ctx, list, ox, 0U, "USB Connection",
                     st->usb_cfg ? "USB cable connected" : "Disconnected",
                     st->usb_cfg ? "ON" : "OFF", st->usb_cfg, UI_ROW_PLAIN, 0);
    ui_draw_list_row(ctx, list, ox, 1U, "USB Role",
                     st->usb_cfg ? "Data & Charging" : "Standby",
                     st->usb_cfg ? "ACTIVE" : "IDLE", st->usb_cfg, UI_ROW_PLAIN, 0);
    ui_draw_list_row(ctx, list, ox, 2U, "USB Controller",
                     "USB 2.0 OTG",
                     st->dwc2_irq_on ? "ON" : "OFF", st->dwc2_irq_on, UI_ROW_PLAIN, 0);
}

static void settings_render_input(struct gfx_ctx *ctx, int16_t ox,
                                  const struct ui_list_state *list,
                                  const struct ui_sys_stats *st) {
    ui_draw_list_row(ctx, list, ox, 0U, "Touchscreen",
                     st->tsp_present ? "Capacitive multi-touch" : "Unavailable",
                     st->tsp_present ? "ON" : "OFF", st->tsp_present, UI_ROW_PLAIN, 0);
    ui_draw_list_row(ctx, list, ox, 1U, "Hardware Keys",
                     "Home, Power, Volume Up/Down", "ON", 1, UI_ROW_PLAIN, 0);
    ui_draw_list_row(ctx, list, ox, 2U, "Touch Keys",
                     "Menu (Left), Back (Right)", "ON", 1, UI_ROW_PLAIN, 0);
}

static void settings_render_memory(struct gfx_ctx *ctx, int16_t ox,
                                   const struct ui_list_state *list,
                                   const struct ui_sys_stats *st) {
    char l0[48], r0[16];
    size_t pos;

    uint32_t tot_k = st->mm_total_bytes >> 10;
    int ram_pct = (tot_k > 0U)
                ? (int)(((st->mm_used_bytes >> 10) * 100U) / tot_k) : 0;
    pos = 0U;
    ui_fmt_u32(r0, sizeof(r0), &pos, st->mm_free_bytes >> 20);
    ui_fmt_str(r0, sizeof(r0), &pos, " MiB");
    ui_draw_list_row(ctx, list, ox, 0U, "Heap RAM Free", NULL, r0, 0,
                     UI_ROW_PROGRESS, ram_pct);

    int dma_pct = (st->dma_total_bytes > 0U)
                ? (int)((st->dma_used_bytes * 100U) / st->dma_total_bytes) : 0;
    pos = 0U;
    ui_fmt_u32(r0, sizeof(r0), &pos, st->dma_free_bytes >> 10);
    ui_fmt_str(r0, sizeof(r0), &pos, " KiB");
    ui_draw_list_row(ctx, list, ox, 1U, "DMA Pool Free", NULL, r0, 0,
                     UI_ROW_PROGRESS, dma_pct);

    pos = 0U;
    ui_fmt_u32(l0, sizeof(l0), &pos, st->mm_allocs);
    ui_fmt_str(l0, sizeof(l0), &pos, " live allocations");
    ui_draw_list_row(ctx, list, ox, 2U, "Kernel Memory",
                     l0, "OK", 1, UI_ROW_PLAIN, 0);
    ui_draw_list_row(ctx, list, ox, 3U, "NVRAM Protection",
                     "Calibration & IMEI locked", "LOCKED", 1, UI_ROW_PLAIN, 0);
}

static void settings_render_datetime(struct gfx_ctx *ctx, int16_t ox,
                                     const struct ui_list_state *list,
                                     const struct ui_sys_stats *st) {
    if (s_dt_edit != 0U) {
        settings_render_dt_editor(ctx, ox);
        return;
    }
    uint16_t yr = 2026U;
    uint8_t mo = 12U, dy = 16U, wd = 3U, bh = 0U, bm = 0U, bs = 0U;
    char l0[48];
    size_t pos = 0U;

    ui_srv_get_datetime(&yr, &mo, &dy, &wd, &bh, &bm, &bs);
    ui_fmt_2d(l0, sizeof(l0), &pos, bh);
    ui_fmt_ch(l0, sizeof(l0), &pos, ':');
    ui_fmt_2d(l0, sizeof(l0), &pos, bm);
    ui_fmt_ch(l0, sizeof(l0), &pos, ':');
    ui_fmt_2d(l0, sizeof(l0), &pos, bs);
    ui_draw_list_row(ctx, list, ox, 0U, "Set Time", l0, "EDIT", 1, UI_ROW_PLAIN, 0);

    ui_srv_fmt_date(l0, sizeof(l0), yr, mo, dy, wd);
    ui_draw_list_row(ctx, list, ox, 1U, "Set Date", l0, "EDIT", 1, UI_ROW_PLAIN, 0);
    ui_draw_list_row(ctx, list, ox, 2U, "Clock Source", "32.768 kHz RTC",
                     NULL, 0, UI_ROW_PLAIN, 0);
    pos = 0U;
    ui_fmt_u32(l0, sizeof(l0), &pos, st->uptime_ms / 1000U);
    ui_fmt_str(l0, sizeof(l0), &pos, " s");
    ui_draw_list_row(ctx, list, ox, 3U, "System Uptime", l0, NULL, 0, UI_ROW_PLAIN, 0);
    ui_draw_list_row(ctx, list, ox, 4U, "System Tick", "250 Hz (4 ms)",
                     NULL, 0, UI_ROW_PLAIN, 0);
}

static void settings_render_about(struct gfx_ctx *ctx, int16_t ox,
                                  const struct ui_list_state *list,
                                  const struct ui_sys_stats *st) {
    struct ui_thread_snap th[UI_THREAD_MAX_SNAP];
    uint32_t nth = ui_srv_get_threads(th, UI_THREAD_MAX_SNAP);
    struct ui_build_info bi;
    char l0[48], cpu_line[40];
    size_t pos = 0U;

    ui_srv_get_build_info(&bi);
    ui_fmt_str(cpu_line, sizeof(cpu_line), &pos, "ARM1176JZF-S (");
    ui_fmt_u32(cpu_line, sizeof(cpu_line), &pos, st->cpu_mhz);
    ui_fmt_str(cpu_line, sizeof(cpu_line), &pos, " MHz)");
    ui_draw_list_row(ctx, list, ox, 0U, "OS Version",
                     "CatFishOS 0.2", NULL, 1, UI_ROW_PLAIN, 0);
    ui_draw_list_row(ctx, list, ox, 1U, "Model",
                     "Samsung GT-S5222", NULL, 0, UI_ROW_PLAIN, 0);
    ui_draw_list_row(ctx, list, ox, 2U, "Processor",
                     cpu_line, NULL, 0, UI_ROW_PLAIN, 0);
    ui_draw_list_row(ctx, list, ox, 3U, "Memory Protection",
                     "MMU SVC32 / USR32", NULL, 0, UI_ROW_PLAIN, 0);
    pos = 0U;
    ui_fmt_u32(l0, sizeof(l0), &pos, nth);
    ui_fmt_str(l0, sizeof(l0), &pos, " active threads");
    ui_draw_list_row(ctx, list, ox, 4U, "Kernel Scheduler", l0, NULL, 0, UI_ROW_PLAIN, 0);
    ui_draw_list_row(ctx, list, ox, 5U, "Open Source Licenses",
                     "GPLv3, Apache 2.0, CC0", ">", 0, UI_ROW_PLAIN, 0);
    ui_draw_list_row(ctx, list, ox, 6U, "Build Type",
                     bi.build_type, NULL, 0, UI_ROW_PLAIN, 0);
    ui_draw_list_row(ctx, list, ox, 7U, "Build Timestamp",
                     bi.build_datetime, NULL, 0, UI_ROW_PLAIN, 0);
    ui_draw_list_row(ctx, list, ox, 8U, "Compiler",
                     bi.compiler, NULL, 0, UI_ROW_PLAIN, 0);
    ui_draw_list_row(ctx, list, ox, 9U, "Optimization Flags",
                     bi.opt_flags, NULL, 0, UI_ROW_PLAIN, 0);
}

static void settings_render_licenses(struct gfx_ctx *ctx, int16_t ox,
                                     const struct ui_list_state *list) {
    char sub[32];
    size_t pos = 0U;
    uint32_t wp_cnt = ui_srv_wallpaper_count();
    ui_fmt_u32(sub, sizeof(sub), &pos, wp_cnt);
    ui_fmt_str(sub, sizeof(sub), &pos, (wp_cnt == 1U) ? " wallpaper photo" : " wallpaper photos");

    ui_draw_list_row(ctx, list, ox, 0U, "CatFishOS Kernel & Drivers",
                     "GNU GPLv3", NULL, 1, UI_ROW_PLAIN, 0);
    ui_draw_list_row(ctx, list, ox, 1U, "System Apps & UI Toolkit",
                     "GNU GPLv3", NULL, 0, UI_ROW_PLAIN, 0);
    ui_draw_list_row(ctx, list, ox, 2U, "AOSP Icons & Drawables",
                     "Apache License 2.0 (AOSP)", NULL, 0, UI_ROW_PLAIN, 0);
    ui_draw_list_row(ctx, list, ox, 3U, "Roboto Font Family",
                     "Apache License 2.0 (AOSP)", NULL, 0, UI_ROW_PLAIN, 0);
    ui_draw_list_row(ctx, list, ox, 4U, "Photos",
                     sub, ">", 0, UI_ROW_PLAIN, 0);
}

static void settings_render_photo_licenses(struct gfx_ctx *ctx, int16_t ox,
                                           const struct ui_list_state *list) {
    uint32_t wp_cnt = ui_srv_wallpaper_count();
    for (uint32_t i = 0U; i < wp_cnt; i++) {
        ui_draw_list_row(ctx, list, ox, (uint16_t)i,
                         ui_srv_wallpaper_name(i),
                         ui_srv_wallpaper_license(i), NULL, i == 0U, UI_ROW_PLAIN, 0);
    }
}

static const char *const k_wifi_kb_lo[3]  = { "qwertyuiop", "asdfghjkl!", "zxcvbnm-_." };
static const char *const k_wifi_kb_hi[3]  = { "QWERTYUIOP", "ASDFGHJKL@", "ZXCVBNM#?:" };
static const char *const k_wifi_kb_sym[3] = { "1234567890", "!@#$%^&*()", "-_=+.,/?:;" };

static const char *wifi_kb_row_str(int row) {
    if (s_wifi_kb_sym) {
        return k_wifi_kb_sym[row];
    }
    return s_wifi_kb_shift ? k_wifi_kb_hi[row] : k_wifi_kb_lo[row];
}

static const char *wifi_sec_badge(uint8_t sec) {
    if ((sec & (UI_WIFI_SEC_WPA2 | UI_WIFI_SEC_WPA3)) == (UI_WIFI_SEC_WPA2 | UI_WIFI_SEC_WPA3)) {
        return "WPA2/3";
    }
    if ((sec & UI_WIFI_SEC_WPA3) != 0U) {
        return "WPA3";
    }
    if ((sec & UI_WIFI_SEC_WPA2) != 0U) {
        return "WPA2";
    }
    if ((sec & UI_WIFI_SEC_WPA) != 0U) {
        return "WPA";
    }
    if ((sec & UI_WIFI_SEC_PRIV) != 0U) {
        return "WEP";
    }
    return "OPEN";
}

static void settings_render_wifi_pw(struct gfx_ctx *ctx, int16_t ox) {
    const struct ui_theme *t = ui_theme_cur();
    gfx_draw_text(ctx, (int16_t)(ox + 10), 66, &g_font_ui_bd, s_wifi_target_ssid, t->accent);
    gfx_draw_text(ctx, (int16_t)(ox + 10), 86, &g_font_ui_sm, "Enter WPA2-PSK password (8..63):", t->text_sec);

    gfx_fill_rect(ctx, (int16_t)(ox + 8), 106, 224, 30, GFX_RGB(0x10, 0x12, 0x16));
    gfx_rect_outline(ctx, (int16_t)(ox + 8), 106, 224, 30, t->accent_dark);
    const char *disp = (s_wifi_pw_len > 0U)
                     ? ((s_wifi_pw_len > 28U) ? (s_wifi_pw_buf + s_wifi_pw_len - 28U) : s_wifi_pw_buf)
                     : "(empty)";
    gfx_draw_text(ctx, (int16_t)(ox + 14), 114, &g_font_ui_md, disp,
                  (s_wifi_pw_len > 0U) ? t->text_pri : t->text_sec);

    /* 3 x 10 char rows (y = 148, 190, 232) + bottom action row (y = 274) */
    for (int r = 0; r < 3; r++) {
        const char *rs = wifi_kb_row_str(r);
        int16_t ky = (int16_t)(148 + r * 42);
        for (int c = 0; c < 10; c++) {
            int16_t kx = (int16_t)(ox + c * 24 + 1);
            char lbl[2] = { rs[c], '\0' };
            int kid = r * 10 + c;
            ui_kit_draw_key(ctx, kx, ky, 22, 36, lbl,
                            GFX_RGB(0x1E, 0x20, 0x26), t->text_pri, s_wifi_kb_hot == kid);
        }
    }
    ui_kit_draw_key(ctx, (int16_t)(ox + 2),   274, 56, 38, s_wifi_kb_sym ? "ABC" : "123",
                    GFX_RGB(0x20, 0x24, 0x2C), t->text_pri, s_wifi_kb_hot == 30);
    ui_kit_draw_key(ctx, (int16_t)(ox + 61),  274, 56, 38, s_wifi_kb_shift ? "low" : "UP",
                    s_wifi_kb_shift ? t->accent_dark : GFX_RGB(0x20, 0x24, 0x2C),
                    t->text_pri, s_wifi_kb_hot == 31);
    ui_kit_draw_key(ctx, (int16_t)(ox + 120), 274, 56, 38, "DEL",
                    GFX_RGB(0x2A, 0x1E, 0x20), t->text_pri, s_wifi_kb_hot == 32);
    ui_kit_draw_key(ctx, (int16_t)(ox + 179), 274, 59, 38, "JOIN",
                    t->accent_dark, GFX_RGB(0xFF, 0xFF, 0xFF), s_wifi_kb_hot == 33);
}

static int wifi_pw_hit(int16_t x, int16_t y) {
    if (y >= 148 && y < 274) {
        int r = (y - 148) / 42;
        int c = x / 24;
        if (r >= 0 && r < 3 && c >= 0 && c < 10) {
            return r * 10 + c;
        }
        return -1;
    }
    if (y >= 274 && y < 316) {
        if (x < 59)  return 30;
        if (x < 118) return 31;
        if (x < 177) return 32;
        return 33;
    }
    return -1;
}

static int settings_wifi_pw_input(const struct ipc_msg *msg) {
    if (msg == NULL) {
        return 0;
    }
    if (msg->type == IPC_MSG_TOUCHKEY_DOWN && msg->arg[0] == UI_BEZEL_BACK) {
        s_wifi_pw_mode = 0U;
        ui_request_render();
        return 1;
    }
    int16_t x = (int16_t)msg->arg[0];
    int16_t y = (int16_t)msg->arg[1];
    if (msg->type == IPC_MSG_TOUCH_DOWN) {
        if (y >= UI_STATUSBAR_H && y < UI_CONTENT_Y0 && x < 72) {
            s_wifi_pw_mode = 0U;
            ui_request_render();
            return 1;
        }
        s_wifi_kb_hot = (int8_t)wifi_pw_hit(x, y);
        ui_request_render();
        return 1;
    }
    if (msg->type == IPC_MSG_TOUCH_UP) {
        int kid = wifi_pw_hit(x, y);
        int hot = s_wifi_kb_hot;
        s_wifi_kb_hot = -1;
        if (kid >= 0 && kid == hot) {
            if (kid < 30) {
                int r = kid / 10;
                int c = kid % 10;
                if (s_wifi_pw_len < 63U) {
                    s_wifi_pw_buf[s_wifi_pw_len++] = wifi_kb_row_str(r)[c];
                    s_wifi_pw_buf[s_wifi_pw_len] = '\0';
                }
            } else if (kid == 30) {
                s_wifi_kb_sym = s_wifi_kb_sym ? 0U : 1U;
            } else if (kid == 31) {
                s_wifi_kb_shift = s_wifi_kb_shift ? 0U : 1U;
            } else if (kid == 32) {
                if (s_wifi_pw_len > 0U) {
                    s_wifi_pw_buf[--s_wifi_pw_len] = '\0';
                }
            } else if (kid == 33) {
                if (s_wifi_pw_len < 8U) {
                    ui_show_toast("Min 8 characters");
                } else {
                    int rc = ui_srv_wifi_connect(s_wifi_target_ssid, s_wifi_pw_buf);
                    s_wifi_pw_mode = 0U;
                    ui_show_toast((rc == 0) ? "Connecting..." : "Wi-Fi busy");
                }
            }
        }
        ui_request_render();
        return 1;
    }
    return 0;
}

static void fmt_mac_hex(char out[18], const uint8_t mac[6]) {
    static const char k_hex[] = "0123456789abcdef";
    size_t p = 0U;
    for (int i = 0; i < 6; i++) {
        if (i > 0) {
            out[p++] = ':';
        }
        out[p++] = k_hex[(mac[i] >> 4) & 0x0FU];
        out[p++] = k_hex[mac[i] & 0x0FU];
    }
    out[p] = '\0';
}

static void settings_render_wifi(struct gfx_ctx *ctx, int16_t ox,
                                 const struct ui_list_state *list) {
    if (s_wifi_pw_mode != 0U) {
        settings_render_wifi_pw(ctx, ox);
        return;
    }
    struct ui_wifi_stats wst;
    ui_srv_wifi_get(&wst);
    if (list == &s_set_pg.list) {
        wifi_refresh_snap();
    }

    char sub[56];
    size_t pos = 0U;
    if (wst.scanning) {
        ui_fmt_str(sub, sizeof(sub), &pos, "Scanning...");
    } else if (wst.link_state == 6U) {
        ui_fmt_str(sub, sizeof(sub), &pos, "Connecting...");
    } else if (wst.link_state == 7U && wst.ssid[0] != '\0') {
        ui_fmt_str(sub, sizeof(sub), &pos, "Connected to ");
        ui_fmt_str(sub, sizeof(sub), &pos, wst.ssid);
    } else if (wst.link_state >= 4U) {
        ui_fmt_str(sub, sizeof(sub), &pos, wst.busy ? "Working..." : "On");
    } else {
        ui_fmt_str(sub, sizeof(sub), &pos, "Off");
    }
    ui_draw_list_row(ctx, list, ox, 0U, "Wi-Fi", sub, NULL,
                     wst.link_state == 7U, UI_ROW_TOGGLE, wst.link_state >= 4U);

    for (uint32_t i = 0U; i < s_wifi_bss_cnt; i++) {
        const struct ui_wifi_bss *b = &s_wifi_bss_snap[i];
        const char *title = (b->ssid[0] != '\0') ? b->ssid : "<hidden>";
        int is_cur = (wst.link_state == 7U && b->ssid[0] != '\0' &&
                      set_str_eq(b->ssid, wst.ssid));
        pos = 0U;
        if (is_cur) {
            ui_fmt_str(sub, sizeof(sub), &pos, "Connected | ");
        }
        ui_fmt_u32(sub, sizeof(sub), &pos, b->freq_mhz);
        ui_fmt_str(sub, sizeof(sub), &pos, "MHz ");
        ui_fmt_i32(sub, sizeof(sub), &pos, (int32_t)b->rssi_dbm);
        ui_fmt_str(sub, sizeof(sub), &pos, "dBm");
        if (b->saved && !is_cur) {
            ui_fmt_str(sub, sizeof(sub), &pos, " | Saved");
        }
        ui_draw_list_row(ctx, list, ox, (uint16_t)(1U + i), title, sub,
                         is_cur ? "CONN" : wifi_sec_badge(b->sec_flags),
                         is_cur, UI_ROW_PLAIN, 0);
    }

    ui_draw_list_row(ctx, list, ox, (uint16_t)(1U + s_wifi_bss_cnt), "Advanced",
                     "IP, ping, saved networks", ">", 0, UI_ROW_PLAIN, 0);
}

static void settings_render_wifi_adv(struct gfx_ctx *ctx, int16_t ox,
                                     const struct ui_list_state *list) {
    struct ui_wifi_stats wst;
    ui_srv_wifi_get(&wst);
    char sub[56], r0[20], sip[16], sgw[16], sdns[16], smask[16], smac[18];
    size_t pos;

    pos = 0U;
    ui_fmt_u32(sub, sizeof(sub), &pos, s_wifi_saved_cnt);
    ui_fmt_str(sub, sizeof(sub), &pos, (s_wifi_saved_cnt == 1U) ? " saved network" : " saved networks");
    ui_draw_list_row(ctx, list, ox, 0U, "Saved networks", sub, ">",
                     s_wifi_saved_cnt > 0U, UI_ROW_PLAIN, 0);

    if (wst.ip != 0U) {
        ui_srv_fmt_ip4(wst.ip, sip, sizeof(sip));
        ui_draw_list_row(ctx, list, ox, 1U, "IP Address", sip, "DHCP", 1, UI_ROW_PLAIN, 0);
    } else if (wst.dhcp_state == 1U || wst.dhcp_state == 2U) {
        ui_draw_list_row(ctx, list, ox, 1U, "IP Address", "Obtaining IP...", "...", 0, UI_ROW_PLAIN, 0);
    } else {
        ui_draw_list_row(ctx, list, ox, 1U, "IP Address",
                         (wst.link_state == 7U) ? "Tap to renew DHCP" : "Unavailable",
                         "NONE", 0, UI_ROW_PLAIN, 0);
    }

    pos = 0U;
    if (wst.gw != 0U) {
        ui_srv_fmt_ip4(wst.gw, sgw, sizeof(sgw));
        ui_srv_fmt_ip4(wst.dns, sdns, sizeof(sdns));
        ui_fmt_str(sub, sizeof(sub), &pos, "GW ");
        ui_fmt_str(sub, sizeof(sub), &pos, sgw);
        ui_fmt_str(sub, sizeof(sub), &pos, " | DNS ");
        ui_fmt_str(sub, sizeof(sub), &pos, sdns);
    } else {
        ui_fmt_str(sub, sizeof(sub), &pos, "Unavailable");
    }
    ui_draw_list_row(ctx, list, ox, 2U, "Gateway & DNS", sub, NULL, 0, UI_ROW_PLAIN, 0);

    pos = 0U;
    if (wst.ping_ok) {
        ui_fmt_u32(r0, sizeof(r0), &pos, wst.ping_rtt_ms);
        ui_fmt_str(r0, sizeof(r0), &pos, "ms");
    } else {
        ui_fmt_str(r0, sizeof(r0), &pos, (wst.gw != 0U) ? "PING" : "--");
    }
    ui_draw_list_row(ctx, list, ox, 3U, "Ping Gateway",
                     (wst.gw != 0U) ? "Tap to send ICMP echo" : "Connect to Wi-Fi first",
                     r0, wst.ping_ok, UI_ROW_PLAIN, 0);

    if (wst.mask != 0U) {
        ui_srv_fmt_ip4(wst.mask, smask, sizeof(smask));
    } else {
        smask[0] = '-'; smask[1] = '-'; smask[2] = '\0';
    }
    ui_draw_list_row(ctx, list, ox, 4U, "Subnet Mask", smask, NULL, 0, UI_ROW_PLAIN, 0);

    fmt_mac_hex(smac, wst.mac);
    ui_draw_list_row(ctx, list, ox, 5U, "MAC Address", smac, NULL, 0, UI_ROW_PLAIN, 0);

    pos = 0U;
    ui_fmt_str(sub, sizeof(sub), &pos, "RX ");
    ui_fmt_u32(sub, sizeof(sub), &pos, wst.rx_pkts);
    ui_fmt_str(sub, sizeof(sub), &pos, " / TX ");
    ui_fmt_u32(sub, sizeof(sub), &pos, wst.tx_pkts);
    ui_fmt_str(sub, sizeof(sub), &pos, " pkts");
    ui_draw_list_row(ctx, list, ox, 6U, "IPv4 Traffic", sub, NULL, 0, UI_ROW_PLAIN, 0);
}

static void settings_render_wifi_saved(struct gfx_ctx *ctx, int16_t ox,
                                       const struct ui_list_state *list) {
    if (s_wifi_saved_cnt == 0U) {
        ui_draw_list_row(ctx, list, ox, 0U, "No saved networks",
                         "Connect to a Wi-Fi network", NULL, 0, UI_ROW_PLAIN, 0);
        return;
    }
    for (uint32_t i = 0U; i < s_wifi_saved_cnt; i++) {
        ui_draw_list_row(ctx, list, ox, (uint16_t)i,
                         s_wifi_saved_snap[i].ssid,
                         s_wifi_saved_snap[i].has_pass ? "WPA2-PSK | Tap to forget" : "Open | Tap to forget",
                         "FORGET", i == 0U, UI_ROW_PLAIN, 0);
    }
}

static void settings_render_page(struct gfx_ctx *ctx, enum settings_page page, int16_t ox) {
    const struct ui_theme *t = ui_theme_cur();
    gfx_set_clip(ctx, ox, UI_STATUSBAR_H, UI_W, UI_H);
    ui_draw_actionbar(ctx, ox, 0, settings_page_title(page),
                      (page == SET_MAIN) ? &g_ic_app_settings : NULL,
                      1, NULL, (s_dt_edit != 0U || s_wifi_pw_mode != 0U) ? NULL : &g_ic_menu_refresh,
                      (page == s_set_page) ? s_set_pg.act_hot : UI_ACT_HIT_NONE);

    gfx_set_clip(ctx, ox, UI_CONTENT_Y0, UI_W, UI_H);
    gfx_fill_rect(ctx, ox, UI_CONTENT_Y0, UI_W, (int16_t)(UI_H - UI_CONTENT_Y0), t->bg);

    struct ui_list_state tmp_list;
    const struct ui_list_state *list = &s_set_pg.list;
    if (page != s_set_page) {
        settings_list_for_page(page, &tmp_list, s_set_scroll[page]);
        list = &tmp_list;
    }

    struct ui_sys_stats st;
    ui_srv_get_stats(&st);

    switch (page) {
    case SET_MAIN:           settings_render_main(ctx, ox, list);           break;
    case SET_DISPLAY:        settings_render_display(ctx, ox, list, &st);   break;
    case SET_SOUND:          settings_render_sound(ctx, ox, list);          break;
    case SET_BATTERY:        settings_render_battery(ctx, ox, list, &st);   break;
    case SET_WIFI:           settings_render_wifi(ctx, ox, list);           break;
    case SET_WIFI_ADV:       settings_render_wifi_adv(ctx, ox, list);       break;
    case SET_WIFI_SAVED:     settings_render_wifi_saved(ctx, ox, list);     break;
    case SET_USB:            settings_render_usb(ctx, ox, list, &st);       break;
    case SET_INPUT:          settings_render_input(ctx, ox, list, &st);     break;
    case SET_MEMORY:         settings_render_memory(ctx, ox, list, &st);    break;
    case SET_DATETIME:       settings_render_datetime(ctx, ox, list, &st);  break;
    case SET_ABOUT:          settings_render_about(ctx, ox, list, &st);     break;
    case SET_PHOTO_LICENSES: settings_render_photo_licenses(ctx, ox, list); break;
    default:                 settings_render_licenses(ctx, ox, list);       break;
    }

    if (page == s_set_page &&
        !(page == SET_DATETIME && s_dt_edit != 0U) &&
        !(page == SET_WIFI && s_wifi_pw_mode != 0U)) {
        ui_list_draw_chrome(ctx, ox, &s_set_pg.list);
    }
    gfx_reset_clip(ctx);
}

static void settings_on_render(struct gfx_ctx *ctx, int16_t ox, int16_t oy) {
    (void)oy;
    if (s_set_trans_active) {
        if (s_set_trans_ox > 0) {
            settings_render_page(ctx, s_set_trans_bg, ox);
        }
        settings_render_page(ctx, s_set_trans_sub, (int16_t)(ox + s_set_trans_ox));
    } else {
        settings_render_page(ctx, s_set_page, ox);
    }
}

static int settings_on_input(const struct ipc_msg *msg) {
    if (s_set_page == SET_WIFI && s_wifi_pw_mode != 0U) {
        return settings_wifi_pw_input(msg);
    }
    if (s_set_page == SET_DATETIME && s_dt_edit != 0U) {
        return dt_editor_input(msg);
    }
    return ui_page_handle_input(&s_set_pg, msg);
}

static int settings_on_back(void) {
    return settings_on_back_cb(NULL);
}

static int settings_on_anim(uint32_t now_ms) {
    int more = ui_page_anim(&s_set_pg);
    if (s_set_trans_active) {
        uint32_t el = now_ms - s_set_trans_start_ms;
        uint32_t p = (el >= UI_TRANS_MS) ? 256U : ((el * 328U) >> 8);
        if (p > 256U) {
            p = 256U;
        }
        uint32_t eq = ui_ease_out_q8(p);
        s_set_trans_ox = s_set_trans_closing
                       ? (int16_t)((UI_W * (int32_t)eq) >> 8)
                       : (int16_t)(UI_W - ((UI_W * (int32_t)eq) >> 8));
        if (p >= 256U) {
            s_set_trans_active = 0U;
            s_set_trans_ox = 0;
        } else {
            more = 1;
        }
        ui_request_render();
    }
    return more;
}

static void settings_on_tick_1s(void) {
    if (s_set_page == SET_WIFI) {
        wifi_maybe_autoscan(0);
    }
    if (s_set_page == SET_MAIN || s_set_page == SET_SOUND ||
        s_set_page == SET_BATTERY || s_set_page == SET_WIFI ||
        s_set_page == SET_WIFI_ADV || s_set_page == SET_WIFI_SAVED ||
        s_set_page == SET_USB ||
        s_set_page == SET_INPUT || s_set_page == SET_DATETIME ||
        s_set_page == SET_MEMORY || s_set_page == SET_ABOUT) {
        ui_request_render();
    }
}

static void settings_w_power_render(struct gfx_ctx *ctx, const struct ui_rect *r,
                                    uint8_t cols, uint8_t rows, int pressed) {
    (void)cols;
    (void)rows;
    const struct ui_theme *t = ui_theme_cur();
    struct ui_sys_stats st;
    ui_srv_get_stats(&st);

    int16_t cx = (int16_t)(r->x + 2);
    int16_t cy = (int16_t)(r->y + 2);
    int16_t cw = (int16_t)(r->w - 4);
    int16_t ch = (int16_t)(r->h - 4);
    gfx_fill_round_rect(ctx, cx, cy, cw, ch, 4,
                        pressed ? GFX_RGB(0x18, 0x1E, 0x24) : GFX_RGB(0x0B, 0x0B, 0x0B), 13U);

    int16_t seg_w = (int16_t)(cw / 4);
    const struct gfx_icon_a4 *icons[4] = {
        &g_ic_qs_brightness,
        &g_ic_set_battery,
        &g_ic_set_display,
        &g_ic_set_about
    };
    uint8_t on_flags[4] = {
        (uint8_t)(ui_get_backlight() >= 70U ? 1U : 0U),
        (uint8_t)(st.chg_user_off ? 0U : 1U),
        (uint8_t)(ui_theme_id_cur() == UI_THEME_HOLO ? 1U : 0U),
        st.dvfs_sched
    };
    const char *labels[4] = {
        "BL", "CHG", (ui_theme_id_cur() == UI_THEME_HOLO) ? "HOLO" : "GB",
        st.dvfs_sched ? "DVFS" : "208M"
    };

    for (int i = 0; i < 4; i++) {
        int16_t sx = (int16_t)(cx + i * seg_w);
        if (i > 0) {
            gfx_fill_rect(ctx, sx, (int16_t)(cy + 6), 1, (int16_t)(ch - 12), t->divider);
        }
        uint16_t col = on_flags[i] ? t->accent : t->text_sec;
        gfx_blit_a4(ctx, (int16_t)(sx + (seg_w - (int16_t)icons[i]->w) / 2),
                    (int16_t)(cy + 4), icons[i], col);
        ui_draw_centered_text(ctx, (int16_t)(sx + seg_w / 2), (int16_t)(cy + 28),
                              &g_font_ui_sm, labels[i], col, GFX_RGB(0, 0, 0));
        gfx_fill_rect(ctx, (int16_t)(sx + 4), (int16_t)(cy + ch - 4), (int16_t)(seg_w - 8), 2,
                      on_flags[i] ? t->accent : t->divider);
    }
}

static int settings_w_power_tap(const struct ui_rect *r, int16_t x, int16_t y,
                                uint8_t cols, uint8_t rows) {
    (void)y;
    (void)cols;
    (void)rows;
    int16_t rel = (int16_t)(x - r->x);
    if (rel < 0) {
        rel = 0;
    }
    int seg = (rel * 4) / (r->w > 0 ? r->w : 1);
    if (seg < 0) {
        seg = 0;
    } else if (seg > 3) {
        seg = 3;
    }
    struct ui_sys_stats st;
    ui_srv_get_stats(&st);
    if (seg == 0) {
        uint8_t cur = ui_get_backlight();
        uint8_t next = (cur < 40U) ? 40U : ((cur < 70U) ? 70U : ((cur < 100U) ? 100U : 20U));
        ui_set_backlight_live(next, 1);
    } else if (seg == 1) {
        ui_srv_set_charging(st.chg_user_off ? 1 : 0);
    } else if (seg == 2) {
        ui_set_theme((ui_theme_id_cur() == UI_THEME_GINGERBREAD)
                     ? UI_THEME_HOLO : UI_THEME_GINGERBREAD);
    } else {
        ui_srv_set_dvfs_sched(st.dvfs_sched ? 0 : 1);
    }
    ui_request_render();
    return 1;
}

static const struct ui_widget_desc s_settings_widgets[1] = {
    {
        "org.catfishos.settings.power", "Power Control",
        4U, 1U, 3U, 1U, 4U, 1U,
        settings_w_power_render, settings_w_power_tap
    }
};

static const struct ui_screen_ops s_settings_ops = {
    "Settings", settings_on_enter, settings_on_reset, settings_on_render,
    settings_on_input, settings_on_back, settings_on_anim, settings_on_tick_1s,
    settings_on_command
};

const struct ui_app_manifest g_app_settings = {
    "org.catfishos.settings", "Settings", UI_APP_CAT_SYSTEM, &g_ic_app_settings,
    &s_settings_ops, s_settings_widgets, 1U
};
