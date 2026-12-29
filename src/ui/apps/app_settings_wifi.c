/*
 * app_settings_wifi.c - Wi-Fi sub-page for Settings.
 *
 * Uses a filtered visible index array (s_vis_idx[]) so empty SSID slots never
 * shift hit-tests away from the rendered AP rows.
 */
#include "app_settings_priv.h"

#define WIFI_TOP_H 80 /* SwitchBar (42) + status/SCAN bar (38) */
#define WIFI_ROW_H 48

static struct ui_abi_wifi_state s_st;
static struct ui_scroll         s_sc;
static uint8_t s_vis_idx[UI_ABI_MAX_WIFI];
static uint8_t s_vis_count;

static uint8_t s_modal;
static uint8_t s_shift;
static char    s_sel_ssid[33];
static char    s_pass[65];
static uint8_t s_pass_len;

static const char *const s_kb_lo[3] = {
    "qwertyuiop",
    "asdfghjkl",
    "zxcvbnm012",
};
static const char *const s_kb_hi[3] = {
    "QWERTYUIOP",
    "ASDFGHJKL",
    "ZXCVBNM345",
};
static const char *const s_kb_syms = "6789.-_@!?";

static void rebuild_vis_list(void) {
    s_vis_count = 0U;
    for (uint32_t i = 0U; i < s_st.bss_count && i < UI_ABI_MAX_WIFI; i++) {
        if (s_st.aps[i].valid && s_st.aps[i].ssid[0] != '\0') {
            s_vis_idx[s_vis_count++] = (uint8_t)i;
        }
    }
    int32_t list_h = (int32_t)s_vis_count * WIFI_ROW_H + 8;
    int32_t view_h = UI_BODY_H - WIFI_TOP_H;
    ui_kit_scroll_set_max(&s_sc, (list_h > view_h) ? (list_h - view_h) : 0);
}

void settings_wifi_get_summary(char *out, uint32_t cap) {
    if (!s_st.enabled) {
        ui_strcpy(out, "Off", cap);
    } else if (s_st.conn_ssid[0] != '\0') {
        ui_strcpy(out, s_st.conn_ssid, cap);
    } else {
        ui_strcpy(out, "On - Disconnected", cap);
    }
}

void settings_wifi_tick(void) {
    if (ui_srv_ctl(UI_CTL_WIFI_GET_STATE, &s_st, sizeof(s_st)) == 0) {
        rebuild_vis_list();
    }
}

void settings_wifi_enter(void) {
    s_modal = 0U;
    s_shift = 0U;
    ui_kit_scroll_init(&s_sc, 0);
    settings_wifi_tick();
}

void settings_wifi_anim(uint32_t now_ms) {
    if (!s_modal && ui_kit_scroll_tick(&s_sc, now_ms)) {
        ui_srv_invalidate_band((int16_t)(UI_BODY_Y + WIFI_TOP_H), UI_H);
    }
}

int settings_wifi_back(void) {
    if (s_modal) {
        s_modal = 0U;
        ui_srv_invalidate();
        return 1;
    }
    return 0;
}

int settings_wifi_is_modal(void) {
    return s_modal ? 1 : 0;
}

void settings_wifi_trigger_scan(void) {
    if (ui_srv_ctl(UI_CTL_WIFI_SCAN, NULL, 0U) == 0) {
        ui_srv_toast("Scanning...");
    } else {
        ui_srv_toast("Scan failed");
    }
}

static void draw_kb_modal(struct gfx_ctx *ctx, int16_t y0) {
    const struct ui_theme *t = ui_srv_theme();
    gfx_fill_rect(ctx, 0, y0, UI_W, (int16_t)(UI_H - y0), t->bg);

    char hdr[44];
    struct ui_strbuf sb;
    ui_sb_init(&sb, hdr, sizeof(hdr));
    ui_sb_puts(&sb, "Join ");
    ui_sb_puts(&sb, s_sel_ssid);
    gfx_draw_text_clipped(ctx, 12, (int16_t)(y0 + 10), UI_W - 24, &g_font_bd, hdr, t->text);

    gfx_fill_rect(ctx, 12, (int16_t)(y0 + 36), UI_W - 24, 30, t->surface);
    ui_kit_draw_divider(ctx, 12, (int16_t)(y0 + 66), UI_W - 24, t->accent);
    gfx_draw_text_clipped(ctx, 16, (int16_t)(y0 + 43), UI_W - 32, &g_font_md,
                          s_pass_len ? s_pass : "Passphrase",
                          s_pass_len ? t->text : t->muted);

    ui_kit_draw_flat_btn(ctx, 12, (int16_t)(y0 + 78), 96, 28, "CANCEL",
                         t->surface_alt, t->text, 0, 0);
    ui_kit_draw_flat_btn(ctx, 120, (int16_t)(y0 + 78), 108, 28, "CONNECT",
                         CM_TEAL_500, CM_WHITE, 0, 1);

    int16_t ky = (int16_t)(UI_H - 132);
    gfx_fill_rect(ctx, 0, ky, UI_W, 132, CM_BG_900);
    const char *const *rows = s_shift ? s_kb_hi : s_kb_lo;
    int16_t kw = (int16_t)(UI_W / 10);
    for (int r = 0; r < 3; r++) {
        int len = 0;
        while (rows[r][len] != '\0') len++;
        int16_t x0 = (int16_t)((UI_W - len * kw) / 2);
        for (int c = 0; c < len; c++) {
            char ch[2] = { rows[r][c], '\0' };
            int16_t kx = (int16_t)(x0 + c * kw + 1);
            int16_t py = (int16_t)(ky + 4 + r * 31);
            gfx_fill_rect(ctx, kx, py, (int16_t)(kw - 2), 27, CM_BG_800);
            int16_t lw = gfx_measure_text(&g_font_sm, ch);
            gfx_draw_text(ctx, (int16_t)(kx + (kw - 2 - lw) / 2), (int16_t)(py + 6),
                          &g_font_sm, ch, CM_WHITE);
        }
    }
    int16_t by = (int16_t)(ky + 97);
    ui_kit_draw_flat_btn(ctx, 2, by, 38, 30, s_shift ? "ABC" : "abc",
                         CM_BG_SEC, CM_TEAL_200, 0, 0);
    for (int i = 0; i < 10; i++) {
        char ch[2] = { s_kb_syms[i], '\0' };
        int16_t kx = (int16_t)(42 + i * 16);
        gfx_fill_rect(ctx, kx, by, 14, 30, CM_BG_800);
        int16_t lw = gfx_measure_text(&g_font_sm, ch);
        gfx_draw_text(ctx, (int16_t)(kx + (14 - lw) / 2), (int16_t)(by + 7),
                      &g_font_sm, ch, CM_BG_100);
    }
    ui_kit_draw_flat_btn(ctx, 204, by, 34, 30, "DEL", CM_BG_SEC, CM_WHITE, 0, 0);
}

void settings_wifi_draw_body(struct gfx_ctx *ctx, int16_t y0) {
    if (s_modal) {
        draw_kb_modal(ctx, y0);
        return;
    }
    const struct ui_theme *t = ui_srv_theme();
    struct ui_strbuf sb;

    gfx_fill_rect(ctx, 0, y0, UI_W, 42, CM_BG_800);
    gfx_draw_text(ctx, 16, (int16_t)(y0 + 12), &g_font_bd,
                  s_st.enabled ? "On" : "Off", CM_WHITE);
    ui_kit_draw_switch(ctx, UI_W - 44, (int16_t)(y0 + 12), s_st.enabled, 1);

    char sline[48];
    ui_sb_init(&sb, sline, sizeof(sline));
    if (!s_st.enabled) {
        ui_sb_puts(&sb, "Wi-Fi is turned off");
    } else if (s_st.conn_ssid[0] != '\0') {
        ui_sb_puts(&sb, s_st.conn_ssid);
        ui_sb_puts(&sb, " (");
        ui_sb_ip4(&sb, s_st.ip_addr);
        ui_sb_putc(&sb, ')');
    } else if (s_st.busy) {
        ui_sb_puts(&sb, "Scanning...");
    } else {
        ui_sb_puts(&sb, "Ready (");
        ui_sb_u32(&sb, s_vis_count);
        ui_sb_puts(&sb, " networks)");
    }
    gfx_draw_text_clipped(ctx, 16, (int16_t)(y0 + 53), UI_W - 86, &g_font_sm, sline, t->muted);
    ui_kit_draw_flat_btn(ctx, UI_W - 64, (int16_t)(y0 + 48), 54, 24, "SCAN",
                         CM_TEAL_500, CM_WHITE, 0, 1);
    ui_kit_draw_divider(ctx, 0, (int16_t)(y0 + WIFI_TOP_H - 1), UI_W, t->divider);

    int16_t list_y0 = (int16_t)(y0 + WIFI_TOP_H);
    struct gfx_clip saved;
    gfx_clip_push(ctx, 0, list_y0, UI_W, UI_H, &saved);
    int16_t ry = (int16_t)(list_y0 - ui_kit_scroll_px(&s_sc));

    for (uint8_t v = 0U; v < s_vis_count; v++) {
        const struct ui_abi_wifi_ap *ap = &s_st.aps[s_vis_idx[v]];
        int is_conn = (s_st.conn_ssid[0] != '\0' && ui_streq(ap->ssid, s_st.conn_ssid));
        if (ry + WIFI_ROW_H > list_y0 && ry < UI_H) {
            uint16_t ic_col = is_conn ? (t->is_dark ? CM_TEAL_200 : CM_TEAL_500) : t->muted;
            gfx_blit_a4(ctx, 16, (int16_t)(ry + 16), &g_ic_wifi, ic_col);
            gfx_draw_text_clipped(ctx, 44, (int16_t)(ry + 8), UI_W - 60,
                                  &g_font_md, ap->ssid, t->text);
            char sec[32];
            ui_sb_init(&sb, sec, sizeof(sec));
            ui_sb_puts(&sb, is_conn ? "Connected  " : (ap->sec_flags ? "Secured  " : "Open  "));
            ui_sb_i32(&sb, ap->rssi_dbm);
            ui_sb_puts(&sb, " dBm");
            gfx_draw_text(ctx, 44, (int16_t)(ry + 26), &g_font_sm, sec,
                          is_conn ? ic_col : t->muted);
            ui_kit_draw_divider(ctx, 44, (int16_t)(ry + WIFI_ROW_H - 1),
                                UI_W - 44, t->divider);
        }
        ry = (int16_t)(ry + WIFI_ROW_H);
    }
    ui_kit_scroll_draw_bar(&s_sc, ctx, list_y0, (int16_t)(UI_H - list_y0), t->muted);
    gfx_clip_pop(ctx, &saved);
}

static void wipe_pass(void) {
    volatile uint8_t *p = (volatile uint8_t *)s_pass;
    for (size_t i = 0U; i < sizeof(s_pass); i++) {
        p[i] = 0U;
    }
    s_pass_len = 0U;
}

static int kb_modal_touch(int ev, int16_t x, int16_t y, int16_t y0) {
    if (ev != UI_EV_UP || !ui_srv_gesture_is_tap()) {
        return 1;
    }
    if (ui_pt_in(x, y, 12, (int16_t)(y0 + 78), 96, 28)) {
        wipe_pass();
        s_modal = 0U;
        ui_srv_invalidate();
        return 1;
    }
    if (ui_pt_in(x, y, 120, (int16_t)(y0 + 78), 108, 28)) {
        struct ui_abi_wifi_connect c;
        ui_strcpy(c.ssid, s_sel_ssid, sizeof(c.ssid));
        ui_strcpy(c.pass, s_pass, sizeof(c.pass));
        int rc = ui_srv_ctl(UI_CTL_WIFI_CONNECT, &c, sizeof(c));
        volatile uint8_t *cp = (volatile uint8_t *)c.pass;
        for (size_t i = 0U; i < sizeof(c.pass); i++) cp[i] = 0U;
        wipe_pass();
        s_modal = 0U;
        ui_srv_toast((rc == 0) ? "Connecting..." : "Connect failed");
        ui_srv_invalidate();
        return 1;
    }
    int16_t ky = (int16_t)(UI_H - 132);
    if (y >= ky && y < ky + 93) {
        int r = (y - ky - 4) / 31;
        if (r >= 0 && r < 3) {
            const char *row = s_shift ? s_kb_hi[r] : s_kb_lo[r];
            int len = 0;
            while (row[len] != '\0') len++;
            int16_t kw = (int16_t)(UI_W / 10);
            int16_t x0 = (int16_t)((UI_W - len * kw) / 2);
            if (x >= x0) {
                int col = (x - x0) / kw;
                if (col >= 0 && col < len && s_pass_len + 1U < sizeof(s_pass)) {
                    s_pass[s_pass_len++] = row[col];
                    s_pass[s_pass_len] = '\0';
                    ui_srv_invalidate_band((int16_t)(y0 + 34), (int16_t)(y0 + 70));
                }
            }
        }
        return 1;
    }
    int16_t by = (int16_t)(ky + 97);
    if (y >= by) {
        if (x < 40) {
            s_shift = s_shift ? 0U : 1U;
            ui_srv_invalidate_band(ky, UI_H);
        } else if (x >= 204) {
            if (s_pass_len > 0U) {
                s_pass[--s_pass_len] = '\0';
                ui_srv_invalidate_band((int16_t)(y0 + 34), (int16_t)(y0 + 70));
            }
        } else {
            int i = (x - 42) / 16;
            if (i >= 0 && i < 10 && s_pass_len + 1U < sizeof(s_pass)) {
                s_pass[s_pass_len++] = s_kb_syms[i];
                s_pass[s_pass_len] = '\0';
                ui_srv_invalidate_band((int16_t)(y0 + 34), (int16_t)(y0 + 70));
            }
        }
    }
    return 1;
}

int settings_wifi_touch(int ev, int16_t x, int16_t y, int16_t y0) {
    if (s_modal) {
        return kb_modal_touch(ev, x, y, y0);
    }
    int16_t list_y0 = (int16_t)(y0 + WIFI_TOP_H);
    if ((s_sc.dragging || y >= list_y0) && ui_kit_scroll_touch(&s_sc, ev, ui_srv_now_ms())) {
        ui_srv_invalidate_band(list_y0, UI_H);
        return 1;
    }
    if (ev != UI_EV_UP || !ui_srv_gesture_is_tap()) {
        return 0;
    }
    if (ui_pt_in(x, y, 0, y0, UI_W, 42)) {
        uint32_t next = s_st.enabled ? 0U : 1U;
        if (ui_srv_ctl(UI_CTL_WIFI_SET_POWER, (void *)(uintptr_t)next, 0U) == 0) {
            settings_wifi_tick();
            ui_srv_notify_wifi_changed();
            ui_srv_toast(next ? "Wi-Fi starting..." : "Wi-Fi off");
        } else {
            ui_srv_toast("Wi-Fi unavailable");
        }
        ui_srv_invalidate();
        return 1;
    }
    if (ui_pt_in(x, y, UI_W - 68, (int16_t)(y0 + 44), 60, 30)) {
        settings_wifi_trigger_scan();
        return 1;
    }
    if (y >= list_y0) {
        int32_t rel = (y - list_y0) + ui_kit_scroll_px(&s_sc);
        int idx = rel / WIFI_ROW_H;
        if (idx >= 0 && idx < (int)s_vis_count) {
            const struct ui_abi_wifi_ap *ap = &s_st.aps[s_vis_idx[idx]];
            if (s_st.conn_ssid[0] != '\0' && ui_streq(ap->ssid, s_st.conn_ssid)) {
                int rc = ui_srv_ctl(UI_CTL_WIFI_DISCONNECT, NULL, 0U);
                ui_srv_toast((rc == 0) ? "Disconnecting..." : "Disconnect failed");
                settings_wifi_tick();
                ui_srv_notify_wifi_changed();
                ui_srv_invalidate();
            } else if (!ap->sec_flags) {
                struct ui_abi_wifi_connect c;
                ui_strcpy(c.ssid, ap->ssid, sizeof(c.ssid));
                c.pass[0] = '\0';
                int rc = ui_srv_ctl(UI_CTL_WIFI_CONNECT, &c, sizeof(c));
                ui_srv_toast((rc == 0) ? "Connecting..." : "Connect failed");
            } else {
                ui_strcpy(s_sel_ssid, ap->ssid, sizeof(s_sel_ssid));
                s_pass[0] = '\0';
                s_pass_len = 0U;
                s_shift = 0U;
                s_modal = 1U;
                ui_srv_invalidate();
            }
            return 1;
        }
    }
    return 0;
}
