/*
 * app_settings_wifi.c - Settings Wi-Fi pages, AP/saved snapshots, and password UI.
 */

#include "app_settings_priv.h"

#include <stddef.h>

#define WIFI_AUTO_SCAN_MS 15000U
#define WIFI_BSS_SNAP_MAX 12U
#define WIFI_SAVED_MAX    4U

static uint8_t              s_wifi_pw_mode;
static uint8_t              s_wifi_kb_sym;
static uint8_t              s_wifi_kb_shift;
static int8_t               s_wifi_kb_hot = -1;
static uint8_t              s_wifi_want_scan;
static uint32_t             s_wifi_auto_scan_ms;
static char                 s_wifi_target_ssid[33];
static char                 s_wifi_pw_buf[64];
static uint8_t              s_wifi_pw_len;
static struct ui_wifi_bss   s_wifi_bss_snap[WIFI_BSS_SNAP_MAX];
static uint32_t             s_wifi_bss_cnt;
static struct ui_wifi_saved s_wifi_saved_snap[WIFI_SAVED_MAX];
static uint32_t             s_wifi_saved_cnt;

static const char *const k_wifi_kb_lo[3]  = { "qwertyuiop", "asdfghjkl!", "zxcvbnm-_." };
static const char *const k_wifi_kb_hi[3]  = { "QWERTYUIOP", "ASDFGHJKL@", "ZXCVBNM#?:" };
static const char *const k_wifi_kb_sym[3] = { "1234567890", "!@#$%^&*()", "-_=+.,/?:;" };

static int wifi_str_eq(const char *a, const char *b) {
    size_t i = 0U;
    while (a[i] != '\0' && b[i] != '\0') {
        if (a[i] != b[i]) {
            return 0;
        }
        i++;
    }
    return (a[i] == b[i]) ? 1 : 0;
}

static void wifi_copy_ssid(char dst[33], const char *src) {
    size_t i = 0U;
    while (src[i] != '\0' && i < 32U) {
        dst[i] = src[i];
        i++;
    }
    dst[i] = '\0';
}

static void wifi_fmt_mac_hex(char out[18], const uint8_t mac[6]) {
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
                if (raw[i].ssid[0] != '\0' && wifi_str_eq(raw[i].ssid, wst.ssid)) {
                    found = (int)i;
                    break;
                }
            }
            if (found >= 0) {
                s_wifi_bss_snap[out_n++] = raw[found];
                used[found] = 1U;
            } else {
                struct ui_wifi_bss syn;
                wifi_copy_ssid(syn.ssid, wst.ssid);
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
    if (settings_current_page() == SET_WIFI) {
        settings_sync_list_rows((uint16_t)(2U + s_wifi_bss_cnt));
    }
}

static void wifi_refresh_saved(void) {
    s_wifi_saved_cnt = ui_srv_wifi_get_saved(s_wifi_saved_snap, WIFI_SAVED_MAX);
    if (settings_current_page() == SET_WIFI_SAVED) {
        settings_sync_list_rows((uint16_t)((s_wifi_saved_cnt > 0U) ? s_wifi_saved_cnt : 1U));
    }
}

static void wifi_maybe_autoscan(int force) {
    if (settings_current_page() != SET_WIFI || s_wifi_pw_mode != 0U) {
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

static void wifi_render_pw(struct gfx_ctx *ctx, int16_t ox) {
    const struct ui_theme *t = ui_theme_cur();
    gfx_draw_text(ctx, (int16_t)(ox + 10), 66, &g_font_ui_bd, s_wifi_target_ssid, t->accent);
    gfx_draw_text(ctx, (int16_t)(ox + 10), 86, &g_font_ui_sm, "Enter WPA2-PSK password (8..63):", t->text_sec);

    gfx_fill_rect(ctx, (int16_t)(ox + 8), 106, 224, 30, GFX_RGB(0x10, 0x12, 0x16));
    gfx_rect_outline(ctx, (int16_t)(ox + 8), 106, 224, 30, t->accent_dark);
    const char *disp = (s_wifi_pw_len > 0U)
                     ? ((s_wifi_pw_len > 28U) ? (s_wifi_pw_buf + s_wifi_pw_len - 28U) : s_wifi_pw_buf)
                     : "(empty)";
    gfx_draw_text_clipped(ctx, (int16_t)(ox + 14), 114, 212, &g_font_ui_md, disp,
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

static void wifi_render_list(struct gfx_ctx *ctx, int16_t ox,
                             const struct ui_list_state *list) {
    if (s_wifi_pw_mode != 0U) {
        wifi_render_pw(ctx, ox);
        return;
    }
    struct ui_wifi_stats wst;
    ui_srv_wifi_get(&wst);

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
                      wifi_str_eq(b->ssid, wst.ssid));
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

static void wifi_render_adv(struct gfx_ctx *ctx, int16_t ox,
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

    wifi_fmt_mac_hex(smac, wst.mac);
    ui_draw_list_row(ctx, list, ox, 5U, "MAC Address", smac, NULL, 0, UI_ROW_PLAIN, 0);

    pos = 0U;
    ui_fmt_str(sub, sizeof(sub), &pos, "RX ");
    ui_fmt_u32(sub, sizeof(sub), &pos, wst.rx_pkts);
    ui_fmt_str(sub, sizeof(sub), &pos, " / TX ");
    ui_fmt_u32(sub, sizeof(sub), &pos, wst.tx_pkts);
    ui_fmt_str(sub, sizeof(sub), &pos, " pkts");
    ui_draw_list_row(ctx, list, ox, 6U, "IPv4 Traffic", sub, NULL, 0, UI_ROW_PLAIN, 0);
}

static void wifi_render_saved(struct gfx_ctx *ctx, int16_t ox,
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

void settings_wifi_on_reset(void) {
    s_wifi_pw_mode = 0U;
    s_wifi_kb_hot = -1;
    s_wifi_want_scan = 0U;
}

void settings_wifi_reset_modal(void) {
    s_wifi_pw_mode = 0U;
    s_wifi_kb_hot = -1;
}

int settings_wifi_in_pw_mode(void) {
    return (s_wifi_pw_mode != 0U) ? 1 : 0;
}

uint16_t settings_wifi_row_count(enum settings_page p) {
    if (p == SET_WIFI) {
        return (uint16_t)(2U + s_wifi_bss_cnt);
    }
    if (p == SET_WIFI_ADV) {
        return 7U;
    }
    if (p == SET_WIFI_SAVED) {
        return (uint16_t)((s_wifi_saved_cnt > 0U) ? s_wifi_saved_cnt : 1U);
    }
    return 0U;
}

void settings_wifi_on_enter(void) {
    if (settings_current_page() == SET_WIFI) {
        s_wifi_want_scan = 1U;
        wifi_refresh_snap();
        wifi_maybe_autoscan(1);
    }
}

void settings_wifi_on_open_page(enum settings_page p) {
    if (p == SET_WIFI) {
        wifi_refresh_snap();
        s_wifi_want_scan = 1U;
    } else if (p == SET_WIFI_ADV || p == SET_WIFI_SAVED) {
        wifi_refresh_saved();
    }
}

void settings_wifi_on_open_post_list(enum settings_page p) {
    if (p == SET_WIFI) {
        wifi_maybe_autoscan(1);
    }
}

void settings_wifi_on_tick_1s(enum settings_page p) {
    if (p == SET_WIFI) {
        wifi_refresh_snap();
        wifi_maybe_autoscan(0);
    } else if (p == SET_WIFI_ADV || p == SET_WIFI_SAVED) {
        wifi_refresh_saved();
    }
}

void settings_wifi_on_act(enum settings_page p) {
    if (p == SET_WIFI) {
        wifi_refresh_snap();
        wifi_maybe_autoscan(1);
    } else if (p == SET_WIFI_SAVED) {
        wifi_refresh_saved();
    }
}

int settings_wifi_on_back(enum settings_page p) {
    if (p == SET_WIFI && s_wifi_pw_mode != 0U) {
        s_wifi_pw_mode = 0U;
        ui_request_render();
        return 1;
    }
    return 0;
}

int settings_wifi_on_input(enum settings_page p, const struct ipc_msg *msg) {
    if (p != SET_WIFI || s_wifi_pw_mode == 0U || msg == NULL) {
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
        if (y >= UI_STATUSBAR_H && y < UI_CONTENT_Y0 && x < 34) {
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

int settings_wifi_on_row_tap(enum settings_page p, int row) {
    if (p == SET_WIFI) {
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
            return 1;
        } else if (row >= 1 && (uint32_t)(row - 1) < s_wifi_bss_cnt) {
            const struct ui_wifi_bss *b = &s_wifi_bss_snap[row - 1];
            int is_cur = (wst.link_state == 7U && b->ssid[0] != '\0' &&
                          wifi_str_eq(b->ssid, wst.ssid));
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
                wifi_copy_ssid(s_wifi_target_ssid, b->ssid);
                s_wifi_pw_buf[0] = '\0';
                s_wifi_pw_len = 0U;
                s_wifi_kb_sym = 0U;
                s_wifi_kb_shift = 0U;
                s_wifi_kb_hot = -1;
                s_wifi_pw_mode = 1U;
            }
        }
        ui_request_render();
        return 1;
    }
    if (p == SET_WIFI_ADV) {
        struct ui_wifi_stats wst;
        ui_srv_wifi_get(&wst);
        if (row == 0) {
            settings_open_page(SET_WIFI_SAVED, 1);
            return 1;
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
        return 1;
    }
    if (p == SET_WIFI_SAVED) {
        if (row >= 0 && (uint32_t)row < s_wifi_saved_cnt) {
            if (ui_srv_wifi_forget(s_wifi_saved_snap[row].ssid) == 0) {
                ui_show_toast("Network forgotten");
                wifi_refresh_saved();
            }
        }
        ui_request_render();
        return 1;
    }
    return 0;
}

void settings_wifi_render_main_sub(char *sub, size_t cap) {
    struct ui_wifi_stats wst;
    size_t pos = 0U;
    ui_srv_wifi_get(&wst);
    if (wst.link_state == 7U && wst.ssid[0] != '\0') {
        ui_fmt_str(sub, cap, &pos, wst.ssid);
    } else if (wst.scanning) {
        ui_fmt_str(sub, cap, &pos, "Scanning...");
    } else if (wst.link_state >= 4U) {
        ui_fmt_str(sub, cap, &pos, wst.busy ? "Working..." : "On");
    } else {
        ui_fmt_str(sub, cap, &pos, "Off");
    }
}

void settings_wifi_render_page(enum settings_page p, struct gfx_ctx *ctx,
                               int16_t ox, const struct ui_list_state *list) {
    if (p == SET_WIFI) {
        wifi_render_list(ctx, ox, list);
    } else if (p == SET_WIFI_ADV) {
        wifi_render_adv(ctx, ox, list);
    } else if (p == SET_WIFI_SAVED) {
        wifi_render_saved(ctx, ox, list);
    }
}
