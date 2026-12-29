/*
 * ui_shell.c - CyanogenMod 13.0 SystemUI shell:
 *   - 100% transparent status bar on Home/Lock/Wallpaper (shadowed icons/text)
 *   - Smooth two-stage shade (Notifications <-> Quick Settings #263238)
 *     where QS tiles glide smoothly down behind the pinned header
 *   - Interactive floating volume overlay with smooth level interpolation
 *   - Lockscreen with live active wallpaper preview & toast pill
 */
#include "ui_priv.h"

#define SHADE_CARD_H   46
#define SHADE_CARD_GAP 6
#define NOTIF_MAX      3

struct shade_notif_card {
    uint16_t                  badge_col;
    const struct gfx_icon_a4 *icon;
    char                      title[28];
    char                      sub[44];
    enum ui_screen_id         target_scr;
    int32_t                   target_arg;
};

static enum ui_shade_mode s_shade_mode = UI_SHADE_CLOSED;
static uint8_t s_shade_bl_drag;
static uint8_t s_shade_drag_active;
static int16_t s_shade_drag_h;
static int16_t s_shade_drag_start_h;
static int16_t s_lock_down_y = -1;
static int16_t s_lock_drag_dy;
static int8_t  s_qs_hot = -1;
static uint8_t s_vol_drag;

static uint8_t s_wifi_on_cache;
static uint8_t s_wifi_conn_cache;
static uint8_t s_wifi_rssi_bars;
static char    s_wifi_ssid_cache[33];
static uint8_t s_aud_avail_cache;
static uint8_t s_aud_muted_cache;

int ui_shell_shade_panel_h(enum ui_shade_mode mode) {
    if (mode == UI_SHADE_QS) {
        return UI_SHADE_QS_H;
    }
    if (mode == UI_SHADE_NOTIF) {
        return UI_SHADE_NOTIF_H;
    }
    return 0;
}

static uint8_t rssi_to_bars(int16_t r) {
    if (r >= -55) return 4U;
    if (r >= -67) return 3U;
    if (r >= -78) return 2U;
    return 1U;
}

int ui_shell_sync_quick_state(void) {
    static struct ui_abi_wifi_state ws;
    uint8_t prev_on = s_wifi_on_cache, prev_conn = s_wifi_conn_cache, prev_bars = s_wifi_rssi_bars;
    uint8_t prev_aud_avail = s_aud_avail_cache, prev_aud_muted = s_aud_muted_cache;
    if (ui_srv_ctl(UI_CTL_WIFI_GET_STATE, &ws, sizeof(ws)) == 0) {
        s_wifi_on_cache = ws.enabled;
        s_wifi_conn_cache = (ws.conn_ssid[0] != '\0') ? 1U : 0U;
        ui_strcpy(s_wifi_ssid_cache, ws.conn_ssid, sizeof(s_wifi_ssid_cache));
        if (s_wifi_conn_cache) {
            int matched = 0;
            for (uint32_t i = 0U; i < ws.bss_count && i < UI_ABI_MAX_WIFI; i++) {
                if (ws.aps[i].valid && ui_streq(ws.aps[i].ssid, ws.conn_ssid)) {
                    s_wifi_rssi_bars = rssi_to_bars(ws.aps[i].rssi_dbm);
                    matched = 1;
                    break;
                }
            }
            if (!matched) s_wifi_rssi_bars = 3U;
        } else {
            s_wifi_rssi_bars = 0U;
        }
    }
    struct ui_abi_audio_state as;
    if (ui_srv_ctl(UI_CTL_AUDIO_GET_STATE, &as, sizeof(as)) == 0) {
        s_aud_avail_cache = as.available;
        s_aud_muted_cache = as.muted ? 1U : 0U;
    }
    return (prev_on != s_wifi_on_cache || prev_conn != s_wifi_conn_cache ||
            prev_bars != s_wifi_rssi_bars || prev_aud_avail != s_aud_avail_cache ||
            prev_aud_muted != s_aud_muted_cache) ? 1 : 0;
}

uint32_t ui_shell_status_sig(void) {
    return ((uint32_t)s_wifi_on_cache << 0) |
           ((uint32_t)s_wifi_conn_cache << 1) |
           ((uint32_t)(s_wifi_rssi_bars & 7U) << 2);
}

void ui_shell_reset_drag(void) {
    s_qs_hot = -1;
    s_shade_bl_drag = 0U;
    s_shade_drag_active = 0U;
    s_vol_drag = 0U;
    s_lock_down_y = -1;
    s_lock_drag_dy = 0;
}

void ui_shell_set_shade_mode(enum ui_shade_mode mode) {
    s_shade_mode = mode;
    s_qs_hot = -1;
    s_shade_bl_drag = 0U;
    s_shade_drag_active = 0U;
    s_shade_drag_start_h = (int16_t)ui_shell_shade_panel_h(mode);
    s_shade_drag_h = s_shade_drag_start_h;
    if (mode != UI_SHADE_CLOSED) {
        ui_shell_sync_quick_state();
    }
}

enum ui_shade_mode ui_shell_get_shade_mode(void) { return s_shade_mode; }
int ui_shell_shade_drag_active(void) { return s_shade_drag_active ? 1 : 0; }
int16_t ui_shell_shade_drag_h(void) { return s_shade_drag_h; }

void ui_shell_draw_statusbar(struct gfx_ctx *ctx, int translucent,
                             int hide_clock, uint16_t bg) {
    /* 100% transparent on Home / Lock / Wallpaper — NO filled dark bar! */
    if (!translucent) {
        gfx_fill_rect(ctx, 0, 0, UI_W, UI_STATUS_H, bg);
    }

    struct ui_abi_stats st;
    struct ui_abi_rtc r;
    int has_st = (ui_srv_get_stats(&st) == 0);
    int has_r = (ui_srv_get_rtc(&r) == 0);

    if (!hide_clock) {
        char tbuf[8];
        if (has_r) {
            struct ui_strbuf sb;
            ui_sb_init(&sb, tbuf, sizeof(sb));
            ui_sb_hhmm(&sb, r.hh, r.mm);
        } else {
            ui_strcpy(tbuf, "--:--", sizeof(tbuf));
        }
        if (translucent) {
            gfx_draw_text_shadow(ctx, 8, 3, &g_font_sm, tbuf, CM_WHITE, CM_BLACK);
        } else {
            gfx_draw_text(ctx, 8, 3, &g_font_sm, tbuf, CM_WHITE);
        }
    } else {
        if (translucent) {
            gfx_draw_text_shadow(ctx, 8, 3, &g_font_sm, "CatFishOS", CM_GREY_200, CM_BLACK);
        } else {
            gfx_draw_text(ctx, 8, 3, &g_font_sm, "CatFishOS", CM_GREY_300);
        }
    }

    int16_t rx = UI_W - 6;
    if (has_st) {
        char pbuf[8];
        uint32_t pct = st.battery_valid ? st.battery_pct : 0U;
        struct ui_strbuf sb;
        ui_sb_init(&sb, pbuf, sizeof(pbuf));
        ui_sb_u32(&sb, pct);
        ui_sb_putc(&sb, '%');
        int16_t pw = gfx_measure_text(&g_font_sm, pbuf);
        rx = (int16_t)(rx - pw);
        if (translucent) {
            gfx_draw_text_shadow(ctx, rx, 3, &g_font_sm, pbuf, CM_WHITE, CM_BLACK);
        } else {
            gfx_draw_text(ctx, rx, 3, &g_font_sm, pbuf, CM_WHITE);
        }
        rx = (int16_t)(rx - 12);
        if (translucent && !st.charging) {
            gfx_fill_rect_a4(ctx, (int16_t)(rx + 1), 5, 8, 11, CM_BLACK, 6U);
        }
        ui_kit_draw_battery_icon(ctx, rx, 4, (uint8_t)pct,
                                 st.charging, st.battery_ok, CM_WHITE);
    }

    if (s_wifi_on_cache) {
        static const struct gfx_icon_a4 *const s_wf[5] = {
            &g_ic_stat_wifi_0, &g_ic_stat_wifi_1, &g_ic_stat_wifi_2,
            &g_ic_stat_wifi_3, &g_ic_stat_wifi_4
        };
        uint8_t idx = s_wifi_conn_cache
                    ? (s_wifi_rssi_bars > 4U ? 4U : s_wifi_rssi_bars)
                    : 0U;
        rx = (int16_t)(rx - 17);
        if (translucent) {
            gfx_blit_a4_shadow(ctx, rx, 3, s_wf[idx],
                               s_wifi_conn_cache ? CM_WHITE : CM_BG_200, 8U);
        } else {
            gfx_blit_a4(ctx, rx, 3, s_wf[idx],
                        s_wifi_conn_cache ? CM_WHITE : CM_BG_200);
        }
    }

    if (has_st && st.usb_cfg) {
        rx = (int16_t)(rx - 15);
        if (translucent) {
            gfx_blit_a4_shadow(ctx, rx, 4, &g_ic_usb, CM_WHITE, 8U);
        } else {
            gfx_blit_a4(ctx, rx, 4, &g_ic_usb, CM_WHITE);
        }
    }
}

/* ---- Two-stage CM 13.0 Shade (smooth sliding QS panel) ------------------- */

struct qs_def {
    const struct gfx_icon_a4 *ic_on;
    const struct gfx_icon_a4 *ic_off;
    const char               *label;
};

static const struct qs_def s_qs_defs[6] = {
    { &g_ic_wifi,  &g_ic_wifi_off, "Wi-Fi"  },
    { &g_ic_theme, &g_ic_theme,    "Dark"   },
    { &g_ic_mute,  &g_ic_vol,      "Mute"   },
    { &g_ic_cpu,   &g_ic_cpu,      "DVFS"   },
    { &g_ic_flash, &g_ic_flash,    "Charge" },
    { &g_ic_power, &g_ic_power,    "Sleep"  },
};

static void qs_states(uint8_t active[6], const struct ui_abi_stats *st) {
    active[0] = s_wifi_on_cache;
    active[1] = ui_srv_theme_idx() ? 1U : 0U;
    active[2] = (s_aud_avail_cache && s_aud_muted_cache) ? 1U : 0U;
    active[3] = (st != NULL && st->dvfs_sched) ? 1U : 0U;
    active[4] = (st != NULL && st->chg_user_off == 0U) ? 1U : 0U;
    active[5] = 0U;
}

static int build_notif_cards(struct shade_notif_card out[NOTIF_MAX],
                             const struct ui_abi_stats *st, int has_st) {
    int n = 0;
    struct ui_strbuf sb;

    out[n].badge_col = CM_TEAL_500;
    out[n].icon = &g_ic_notif;
    ui_strcpy(out[n].title, "CatFishOS System", sizeof(out[n].title));
    ui_sb_init(&sb, out[n].sub, sizeof(out[n].sub));
    if (has_st && st->battery_ok) {
        ui_sb_puts(&sb, st->charging ? "Charging " : "Battery ");
        ui_sb_u32(&sb, st->battery_pct);
        ui_sb_puts(&sb, "% (");
        ui_sb_u32(&sb, st->battery_mv);
        ui_sb_puts(&sb, " mV)");
    } else {
        ui_sb_puts(&sb, "System running");
    }
    out[n].target_scr = UI_SCR_SYSMON;
    out[n].target_arg = 0;
    n++;

    if (s_wifi_on_cache && n < NOTIF_MAX) {
        out[n].badge_col = CM_BG_700;
        out[n].icon = &g_ic_wifi;
        ui_strcpy(out[n].title, "Wi-Fi", sizeof(out[n].title));
        ui_strcpy(out[n].sub,
                  s_wifi_conn_cache ? s_wifi_ssid_cache : "Not connected",
                  sizeof(out[n].sub));
        out[n].target_scr = UI_SCR_SETTINGS;
        out[n].target_arg = 1;
        n++;
    }

    if (has_st && st->usb_cfg && n < NOTIF_MAX) {
        out[n].badge_col = CM_BG_800;
        out[n].icon = &g_ic_usb;
        ui_strcpy(out[n].title, "USB connected", sizeof(out[n].title));
        ui_strcpy(out[n].sub, "Shell console ready", sizeof(out[n].sub));
        out[n].target_scr = UI_SCR_CONSOLE;
        out[n].target_arg = 0;
        n++;
    }
    return n;
}

static void draw_notif_card(struct gfx_ctx *ctx, int16_t y,
                            uint16_t badge_col, const struct gfx_icon_a4 *ic,
                            const char *title, const char *sub) {
    if (y >= UI_H - 18 || y + SHADE_CARD_H <= 0) {
        return;
    }
    gfx_fill_round_rect(ctx, 8, (int16_t)(y + 1), UI_W - 16, SHADE_CARD_H, 2, CM_BLACK, 5U);
    gfx_fill_round_rect(ctx, 8, y, UI_W - 16, SHADE_CARD_H, 2, CM_GREY_50, 15U);
    gfx_fill_circle(ctx, 27, (int16_t)(y + SHADE_CARD_H / 2), 12, badge_col);
    gfx_blit_a4(ctx, (int16_t)(27 - ic->w / 2),
                (int16_t)(y + SHADE_CARD_H / 2 - ic->h / 2), ic, CM_WHITE);
    gfx_draw_text_clipped(ctx, 46, (int16_t)(y + 7), UI_W - 60,
                          &g_font_md, title, CM_TEXT_LIGHT_PRI);
    gfx_draw_text_clipped(ctx, 46, (int16_t)(y + 25), UI_W - 60,
                          &g_font_sm, sub, CM_TEXT_LIGHT_SEC);
}

void ui_shell_draw_shade_panel(struct gfx_ctx *ctx, int16_t panel_h, uint8_t scrim_a4,
                               const uint16_t *under_fb) {
    if (panel_h < 0) panel_h = 0;
    if (panel_h > UI_SHADE_QS_H) panel_h = UI_SHADE_QS_H;

    struct ui_abi_stats st;
    struct ui_abi_rtc r;
    int has_st = (ui_srv_get_stats(&st) == 0);
    int has_r = (ui_srv_get_rtc(&r) == 0);

    if (under_fb != NULL && panel_h < UI_H) {
        gfx_copy_dim_rows(ctx, under_fb, panel_h, panel_h,
                          (int16_t)(UI_H - panel_h), scrim_a4);
    }

    if (panel_h > 0) {
        gfx_fill_rect(ctx, 0, 0, UI_W, panel_h, CM_BG_900);
        gfx_draw_shadow_h(ctx, 0, panel_h, UI_W, 4);

        /* Smoothly glide Quick Settings out from behind the pinned 44 px header! */
        if (panel_h > UI_SHADE_NOTIF_H) {
            struct gfx_clip qs_saved;
            gfx_clip_push(ctx, 0, UI_SHADE_NOTIF_H, UI_W, panel_h, &qs_saved);
            int16_t qs_oy = (int16_t)(panel_h - UI_SHADE_QS_H);

            gfx_blit_a4(ctx, 12, (int16_t)(UI_SHADE_BL_Y + qs_oy + 2),
                        &g_ic_bright, CM_TEAL_200);
            ui_kit_draw_seekbar(ctx, 34, (int16_t)(UI_SHADE_BL_Y + qs_oy), UI_W - 46,
                                ui_srv_get_backlight(), 10U, 100U,
                                CM_BG_SEC, CM_TEAL_200, CM_TEAL_200);

            uint8_t active[6];
            qs_states(active, has_st ? &st : NULL);
            for (int i = 0; i < 6; i++) {
                int col = i % 3;
                int row = i / 3;
                int16_t tx = (int16_t)(9 + col * UI_SHADE_TILE_W);
                int16_t ty = (int16_t)(UI_SHADE_GRID_Y + qs_oy + row * UI_SHADE_TILE_H);
                if (s_qs_hot == i) {
                    gfx_fill_circle_a4(ctx, (int16_t)(tx + UI_SHADE_TILE_W / 2),
                                       (int16_t)(ty + 20), 20, CM_WHITE, 3U);
                }
                const struct gfx_icon_a4 *ic = active[i] ? s_qs_defs[i].ic_on
                                                         : s_qs_defs[i].ic_off;
                uint16_t ic_col = active[i] ? CM_WHITE : CM_BG_200;
                uint16_t tx_col = active[i] ? CM_WHITE : GFX_HEX(0x90A4AEU);
                if (i == 5) {
                    ic_col = CM_WARN;
                    tx_col = CM_BG_100;
                }
                gfx_blit_a4(ctx, (int16_t)(tx + (UI_SHADE_TILE_W - ic->w) / 2),
                            (int16_t)(ty + 6), ic, ic_col);
                int16_t lw = gfx_measure_text(&g_font_sm, s_qs_defs[i].label);
                gfx_draw_text(ctx, (int16_t)(tx + (UI_SHADE_TILE_W - lw) / 2),
                              (int16_t)(ty + 27), &g_font_sm, s_qs_defs[i].label, tx_col);
            }
            gfx_clip_pop(ctx, &qs_saved);
        }

        /* Header stays pinned cleanly on top of sliding QS content. */
        int16_t hdr_clip_h = (panel_h < UI_SHADE_NOTIF_H) ? panel_h : UI_SHADE_NOTIF_H;
        struct gfx_clip hdr_saved;
        gfx_clip_push(ctx, 0, 0, UI_W, hdr_clip_h, &hdr_saved);
        gfx_fill_rect(ctx, 0, 0, UI_W, UI_SHADE_NOTIF_H, CM_BG_900);

        char tbuf[8], dbuf[20];
        struct ui_strbuf sb;
        if (has_r) {
            ui_sb_init(&sb, tbuf, sizeof(tbuf));
            ui_sb_hhmm(&sb, r.hh, r.mm);
            ui_sb_init(&sb, dbuf, sizeof(dbuf));
            ui_sb_date_short(&sb, r.wday, r.month, r.day);
        } else {
            ui_strcpy(tbuf, "--:--", sizeof(tbuf));
            ui_strcpy(dbuf, "CATFISHOS", sizeof(dbuf));
        }

        int16_t hdr_y = (panel_h < UI_SHADE_NOTIF_H)
                      ? (int16_t)(panel_h - UI_SHADE_NOTIF_H) : 0;
        gfx_draw_text(ctx, 12, (int16_t)(hdr_y + 6), &g_font_lg, tbuf, CM_WHITE);
        int16_t tw = gfx_measure_text(&g_font_lg, tbuf);
        gfx_draw_text(ctx, (int16_t)(18 + tw), (int16_t)(hdr_y + 14),
                      &g_font_sm, dbuf, CM_BG_100);
        gfx_blit_a4(ctx, UI_W - 58, (int16_t)(hdr_y + 13), &g_ic_settings, CM_WHITE);
        gfx_blit_a4(ctx, UI_W - 28, (int16_t)(hdr_y + 13),
                    (s_shade_mode == UI_SHADE_QS) ? &g_ic_expand_less : &g_ic_expand_more,
                    CM_TEAL_200);
        if (panel_h > UI_SHADE_NOTIF_H) {
            ui_kit_draw_divider(ctx, 0, (int16_t)(UI_SHADE_NOTIF_H - 1), UI_W, CM_BG_SEC);
        }
        gfx_clip_pop(ctx, &hdr_saved);
    }

    if (panel_h >= UI_SHADE_NOTIF_H - 16) {
        static struct shade_notif_card cards[NOTIF_MAX];
        int n = build_notif_cards(cards, &st, has_st);
        int16_t cy = (int16_t)(panel_h + 8);
        int16_t limit_y = UI_H - 22;
        for (int i = 0; i < n && cy + SHADE_CARD_H <= limit_y; i++) {
            draw_notif_card(ctx, cy, cards[i].badge_col, cards[i].icon,
                            cards[i].title, cards[i].sub);
            cy = (int16_t)(cy + SHADE_CARD_H + SHADE_CARD_GAP);
        }
    }

    if (panel_h >= 12) {
        gfx_fill_round_rect(ctx, UI_W / 2 - 20, UI_H - 12, 40, 3, 2, CM_WHITE, 7U);
    }
}

static void toggle_qs_tile(int idx) {
    if (ui_srv_is_locked()) {
        ui_srv_toast("Unlock to change settings");
        return;
    }
    struct ui_abi_stats st;
    int has_st = (ui_srv_get_stats(&st) == 0);
    switch (idx) {
    case 0: {
        uint32_t next = s_wifi_on_cache ? 0U : 1U;
        if (ui_srv_ctl(UI_CTL_WIFI_SET_POWER, (void *)(uintptr_t)next, 0U) == 0) {
            s_wifi_on_cache = (uint8_t)next;
            ui_srv_notify_wifi_changed();
            ui_srv_toast(next ? "Wi-Fi starting..." : "Wi-Fi off");
        } else {
            ui_srv_toast("Wi-Fi unavailable");
        }
        break;
    }
    case 1:
        ui_srv_set_theme(ui_srv_theme_idx() ? 0U : 1U);
        ui_srv_toast(ui_srv_theme_idx() ? "Material Dark" : "Material Light");
        break;
    case 2: {
        struct ui_abi_audio_state as;
        if (ui_srv_ctl(UI_CTL_AUDIO_GET_STATE, &as, sizeof(as)) == 0 && as.available) {
            uint32_t nm = as.muted ? 0U : 1U;
            if (ui_srv_ctl(UI_CTL_AUDIO_SET_MUTE, (void *)(uintptr_t)nm, 0U) == 0) {
                s_aud_muted_cache = (uint8_t)nm;
                ui_srv_toast(nm ? "Audio muted" : "Audio unmuted");
            } else {
                ui_srv_toast("Audio error");
            }
        } else {
            ui_srv_toast("Audio unavailable");
        }
        break;
    }
    case 3: {
        if (!has_st) {
            ui_srv_toast("DVFS unavailable");
            break;
        }
        uint32_t next = st.dvfs_sched ? 0U : 1U;
        if (ui_srv_ctl(UI_CTL_SET_DVFS, (void *)(uintptr_t)next, 0U) == 0) {
            ui_srv_refresh_caches();
            ui_srv_toast(next ? "DVFS scaling on" : "DVFS fixed");
        } else {
            ui_srv_toast("DVFS error");
        }
        break;
    }
    case 4: {
        if (!has_st) {
            ui_srv_toast("Charge control unavailable");
            break;
        }
        uint32_t next = st.chg_user_off ? 1U : 0U;
        if (ui_srv_ctl(UI_CTL_SET_CHG_ENABLE, (void *)(uintptr_t)next, 0U) == 0) {
            ui_srv_refresh_caches();
            ui_srv_toast(next ? "Charging enabled" : "Charging disabled");
        } else {
            ui_srv_toast("Charge control failed");
        }
        break;
    }
    case 5:
        ui_srv_close_shade();
        ui_srv_set_locked(1);
        (void)ui_srv_ctl(UI_CTL_PM_SLEEP, NULL, 0U);
        break;
    default:
        break;
    }
    ui_srv_invalidate_band(UI_SHADE_GRID_Y, UI_SHADE_QS_H);
}

static int handle_notif_card_tap(int16_t y, int16_t panel_h) {
    if (ui_srv_is_locked()) return 0;
    struct ui_abi_stats st;
    int has_st = (ui_srv_get_stats(&st) == 0);
    struct shade_notif_card cards[NOTIF_MAX];
    int n = build_notif_cards(cards, &st, has_st);
    int16_t cy = (int16_t)(panel_h + 8);
    int16_t limit_y = UI_H - 22;
    for (int i = 0; i < n && cy + SHADE_CARD_H <= limit_y; i++) {
        if (y >= cy && y < (int16_t)(cy + SHADE_CARD_H)) {
            enum ui_screen_id scr = cards[i].target_scr;
            int32_t arg = cards[i].target_arg;
            ui_srv_close_shade();
            ui_srv_open(scr, arg);
            return 1;
        }
        cy = (int16_t)(cy + SHADE_CARD_H + SHADE_CARD_GAP);
    }
    return 0;
}

int ui_shell_shade_touch(int ev, int16_t x, int16_t y) {
    int is_qs = (s_shade_mode == UI_SHADE_QS);
    int16_t panel_h = (int16_t)ui_shell_shade_panel_h(s_shade_mode);

    if (ev == UI_EV_DOWN) {
        s_qs_hot = -1;
        s_shade_bl_drag = 0U;
        s_shade_drag_active = 0U;
        s_shade_drag_start_h = panel_h;
        s_shade_drag_h = panel_h;
        if (is_qs && ui_pt_in(x, y, 30, UI_SHADE_BL_Y - 4, UI_W - 40, 28)) {
            if (ui_srv_is_locked()) {
                ui_srv_toast("Unlock to change brightness");
                return 1;
            }
            s_shade_bl_drag = 1U;
            ui_srv_set_backlight((uint8_t)ui_kit_seekbar_hit(x, 34, UI_W - 46, 10U, 100U));
            ui_srv_invalidate_band(UI_SHADE_BL_Y - 4, UI_SHADE_BL_Y + 24);
            return 1;
        }
        if (is_qs) {
            for (int i = 0; i < 6; i++) {
                int16_t tx = (int16_t)(9 + (i % 3) * UI_SHADE_TILE_W);
                int16_t ty = (int16_t)(UI_SHADE_GRID_Y + (i / 3) * UI_SHADE_TILE_H);
                if (ui_pt_in(x, y, tx, ty, UI_SHADE_TILE_W, UI_SHADE_TILE_H)) {
                    s_qs_hot = (int8_t)i;
                    ui_srv_invalidate_band(UI_SHADE_GRID_Y, UI_SHADE_QS_H);
                    return 1;
                }
            }
        }
        return 1;
    }

    if (ev == UI_EV_MOVE) {
        if (s_shade_bl_drag) {
            ui_srv_set_backlight((uint8_t)ui_kit_seekbar_hit(x, 34, UI_W - 46, 10U, 100U));
            ui_srv_invalidate_band(UI_SHADE_BL_Y - 4, UI_SHADE_BL_Y + 24);
            return 1;
        }
        if (ui_srv_gesture_is_drag()) {
            s_qs_hot = -1;
            int16_t nh = (int16_t)(s_shade_drag_start_h + ui_srv_gesture_dy());
            if (nh < 0) nh = 0;
            if (nh > UI_SHADE_QS_H) nh = UI_SHADE_QS_H;
            s_shade_drag_active = 1U;
            s_shade_drag_h = nh;
            ui_srv_invalidate();
        }
        return 1;
    }

    if (ev == UI_EV_UP) {
        if (s_shade_bl_drag) {
            s_shade_bl_drag = 0U;
            return 1;
        }
        if (s_shade_drag_active) {
            int16_t dy = ui_srv_gesture_dy();
            int16_t final_h = s_shade_drag_h;
            if (!is_qs && (dy > 28 || final_h >= 112)) {
                ui_srv_open_shade(UI_SHADE_QS);
            } else if (is_qs && (dy < -32 || final_h < 120)) {
                ui_srv_open_shade((final_h < 24) ? UI_SHADE_CLOSED : UI_SHADE_NOTIF);
            } else if (!is_qs && (dy < -24 || final_h < 26)) {
                ui_srv_open_shade(UI_SHADE_CLOSED);
            } else {
                ui_srv_open_shade(s_shade_mode);
            }
            s_shade_drag_active = 0U;
            return 1;
        }
        if (!ui_srv_gesture_is_tap()) {
            s_qs_hot = -1;
            return 1;
        }
        if (ui_pt_in(x, y, UI_W - 68, 0, 34, UI_SHADE_NOTIF_H)) {
            ui_srv_close_shade();
            if (!ui_srv_is_locked()) ui_srv_open(UI_SCR_SETTINGS, 0);
            return 1;
        }
        if (y < UI_SHADE_NOTIF_H) {
            ui_srv_open_shade(is_qs ? UI_SHADE_NOTIF : UI_SHADE_QS);
            return 1;
        }
        if (s_qs_hot >= 0) {
            int idx = s_qs_hot;
            s_qs_hot = -1;
            toggle_qs_tile(idx);
            return 1;
        }
        if (handle_notif_card_tap(y, panel_h)) {
            return 1;
        }
        if (y > panel_h) {
            ui_srv_close_shade();
        }
        return 1;
    }
    return 1;
}

/* ---- Interactive Floating Volume Overlay (smooth glide level) ------------ */

void ui_shell_draw_volume(struct gfx_ctx *ctx, uint32_t disp_vol_q4, int muted,
                          int is_fm, int16_t slide_y) {
    int16_t y = (int16_t)(UI_STATUS_H + 6 + slide_y);
    int16_t h = 42;
    gfx_fill_round_rect(ctx, 10, (int16_t)(y + 2), UI_W - 20, h, 3, CM_BLACK, 6U);
    gfx_fill_round_rect(ctx, 10, y, UI_W - 20, h, 3, CM_BG_SEC, 15U);

    gfx_blit_a4(ctx, 20, (int16_t)(y + 13),
                muted ? &g_ic_mute : (is_fm ? &g_ic_radio : &g_ic_vol), CM_TEAL_200);
    uint32_t bar_q4 = muted ? 0U : disp_vol_q4;
    if (bar_q4 > 1600U) bar_q4 = 1600U;
    ui_kit_draw_seekbar(ctx, 42, (int16_t)(y + 11), UI_W - 92,
                        bar_q4, 0U, 1600U,
                        CM_BG_900, CM_TEAL_200, CM_TEAL_200);
    uint32_t shown = (bar_q4 + 8U) >> 4;
    char vb[6];
    struct ui_strbuf sb;
    ui_sb_init(&sb, vb, sizeof(vb));
    ui_sb_u32(&sb, shown);
    int16_t vw = gfx_measure_text(&g_font_sm, vb);
    gfx_draw_text(ctx, (int16_t)(UI_W - 18 - vw), (int16_t)(y + 14),
                  &g_font_sm, vb, CM_WHITE);
}

int ui_shell_volume_touch(int ev, int16_t x, int16_t y, uint8_t *vol,
                          uint8_t *muted, int is_fm, uint32_t *until_ms) {
    if (ui_srv_is_locked()) {
        s_vol_drag = 0U;
        return 0;
    }
    int16_t py = UI_STATUS_H + 6;
    if (!s_vol_drag && !ui_pt_in(x, y, 10, py, UI_W - 20, 42)) {
        return 0;
    }
    if (ev == UI_EV_DOWN) {
        if (x < 44) return 1;
        s_vol_drag = 1U;
        uint32_t nv = ui_kit_seekbar_hit(x, 42, UI_W - 92, 0U, 100U);
        *vol = (uint8_t)nv;
        *muted = 0U;
        (void)ui_srv_ctl(is_fm ? UI_CTL_FMR_SET_VOL : UI_CTL_AUDIO_SET_VOL,
                         (void *)(uintptr_t)nv, 0U);
        (void)ui_srv_ctl(is_fm ? UI_CTL_FMR_SET_MUTE : UI_CTL_AUDIO_SET_MUTE,
                         (void *)(uintptr_t)0U, 0U);
        *until_ms = ui_srv_now_ms() + 2000U;
        ui_srv_request_frame(UI_FRAME_MS);
        ui_srv_invalidate_band(UI_STATUS_H, UI_STATUS_H + 56);
        return 1;
    }
    if (ev == UI_EV_MOVE && s_vol_drag) {
        uint32_t nv = ui_kit_seekbar_hit(x, 42, UI_W - 92, 0U, 100U);
        *vol = (uint8_t)nv;
        *muted = 0U;
        (void)ui_srv_ctl(is_fm ? UI_CTL_FMR_SET_VOL : UI_CTL_AUDIO_SET_VOL,
                         (void *)(uintptr_t)nv, 0U);
        (void)ui_srv_ctl(is_fm ? UI_CTL_FMR_SET_MUTE : UI_CTL_AUDIO_SET_MUTE,
                         (void *)(uintptr_t)0U, 0U);
        *until_ms = ui_srv_now_ms() + 2000U;
        ui_srv_request_frame(UI_FRAME_MS);
        ui_srv_invalidate_band(UI_STATUS_H, UI_STATUS_H + 56);
        return 1;
    }
    if (ev == UI_EV_UP) {
        if (s_vol_drag) {
            s_vol_drag = 0U;
            *until_ms = ui_srv_now_ms() + 2000U;
            return 1;
        }
        if (ui_srv_gesture_is_tap() && x < 44) {
            uint32_t nm = (*muted) ? 0U : 1U;
            uint32_t cmd = is_fm ? UI_CTL_FMR_SET_MUTE : UI_CTL_AUDIO_SET_MUTE;
            if (ui_srv_ctl(cmd, (void *)(uintptr_t)nm, 0U) == 0) {
                *muted = (uint8_t)nm;
                if (!is_fm) s_aud_muted_cache = (uint8_t)nm;
            }
            *until_ms = ui_srv_now_ms() + 2000U;
            ui_srv_request_frame(UI_FRAME_MS);
            ui_srv_invalidate_band(UI_STATUS_H, UI_STATUS_H + 56);
            return 1;
        }
    }
    return 1;
}

void ui_shell_draw_toast(struct gfx_ctx *ctx, const char *msg) {
    if (msg == NULL || msg[0] == '\0') return;
    int16_t mw = gfx_measure_text(&g_font_sm, msg);
    int16_t tw = (int16_t)(mw + 24);
    if (tw > UI_W - 24) tw = UI_W - 24;
    int16_t tx = (int16_t)((UI_W - tw) / 2);
    int16_t ty = UI_H - 40;
    gfx_fill_round_rect(ctx, tx, (int16_t)(ty + 2), tw, 24, 12, CM_BLACK, 6U);
    gfx_fill_round_rect(ctx, tx, ty, tw, 24, 12, GFX_HEX(0x323232U), 14U);
    gfx_draw_text_clipped(ctx, (int16_t)(tx + 12), (int16_t)(ty + 5),
                          (int16_t)(tw - 24), &g_font_sm, msg, CM_WHITE);
}

/* ---- Lockscreen (100% transparent status bar + active wallpaper) --------- */

void ui_lock_draw(struct gfx_ctx *ctx) {
    ui_wp_draw_band(ctx, 0, UI_H);
    ui_shell_draw_statusbar(ctx, 1, 1, CM_BLACK);

    struct ui_abi_rtc r;
    struct ui_abi_stats st;
    int has_r = (ui_srv_get_rtc(&r) == 0);
    int has_st = (ui_srv_get_stats(&st) == 0);

    char tbuf[8], dbuf[20];
    struct ui_strbuf sb;
    if (has_r) {
        ui_sb_init(&sb, tbuf, sizeof(tbuf));
        ui_sb_hhmm(&sb, r.hh, r.mm);
        ui_sb_init(&sb, dbuf, sizeof(dbuf));
        ui_sb_date_short(&sb, r.wday, r.month, r.day);
    } else {
        ui_strcpy(tbuf, "--:--", sizeof(tbuf));
        ui_strcpy(dbuf, "MON, DEC 28", sizeof(dbuf));
    }

    int16_t cw = gfx_measure_text(&g_font_clock, tbuf);
    gfx_draw_text_shadow(ctx, (int16_t)((UI_W - cw) / 2), 50, &g_font_clock, tbuf,
                         CM_WHITE, GFX_HEX(0x0A1A20U));
    int16_t dw = gfx_measure_text(&g_font_bd, dbuf);
    gfx_draw_text_shadow(ctx, (int16_t)((UI_W - dw) / 2), 110, &g_font_bd, dbuf,
                         GFX_HEX(0xECEFF1U), GFX_HEX(0x0A1A20U));

    char info[44];
    ui_sb_init(&sb, info, sizeof(info));
    if (has_st && st.battery_ok) {
        ui_sb_puts(&sb, st.charging ? "Charging " : "Battery ");
        ui_sb_u32(&sb, st.battery_pct);
        ui_sb_puts(&sb, "% (");
        ui_sb_u32(&sb, st.battery_mv);
        ui_sb_puts(&sb, " mV)");
    } else if (has_st) {
        ui_sb_puts(&sb, "No battery");
    } else {
        ui_sb_puts(&sb, "Ready");
    }
    draw_notif_card(ctx, 170, CM_TEAL_500, &g_ic_phone, "CatFishOS", info);

    int16_t ly = (int16_t)(266 + s_lock_drag_dy);
    if (ly < 220) ly = 220;
    if (ly > 274) ly = 274;
    if (s_lock_down_y >= 0) {
        gfx_fill_circle_a4(ctx, UI_W / 2, ly, 24, CM_WHITE, 4U);
    }
    gfx_circle_outline(ctx, UI_W / 2, ly, 18, CM_WHITE, 8U);
    gfx_blit_a4(ctx, UI_W / 2 - g_ic_lock.w / 2, (int16_t)(ly - g_ic_lock.h / 2),
                (s_lock_drag_dy < -24) ? &g_ic_lock_open : &g_ic_lock, CM_WHITE);

    const char *hint = "Swipe up or tap lock";
    int16_t hw = gfx_measure_text(&g_font_sm, hint);
    gfx_draw_text_shadow(ctx, (int16_t)((UI_W - hw) / 2), 296, &g_font_sm, hint,
                         CM_BG_100, CM_BLACK);
}

int ui_lock_touch(int ev, int16_t x, int16_t y) {
    if (ev == UI_EV_DOWN) {
        s_lock_down_y = y;
        s_lock_drag_dy = 0;
        ui_srv_invalidate_band(215, UI_H);
        return 1;
    }
    if (ev == UI_EV_MOVE && s_lock_down_y >= 0) {
        int16_t dy = (int16_t)(y - s_lock_down_y);
        if (dy > 0) dy = 0;
        if (dy < -50) dy = -50;
        s_lock_drag_dy = dy;
        ui_srv_invalidate_band(215, UI_H);
        return 1;
    }
    if (ev == UI_EV_UP && s_lock_down_y >= 0) {
        int unlock = (s_lock_drag_dy <= -28) ||
                     (ui_srv_gesture_is_tap() &&
                      ui_pt_in(x, y, UI_W / 2 - 36, 236, 72, 72));
        s_lock_down_y = -1;
        s_lock_drag_dy = 0;
        if (unlock) ui_srv_set_locked(0);
        else ui_srv_invalidate_band(215, UI_H);
        return 1;
    }
    return 0;
}
