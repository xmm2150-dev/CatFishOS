/*
 * ui_notify.c - Dynamic notification store & system notification sync.
 */
#include "ui_priv.h"
#include "ui_shade.h"

static struct ui_notification s_notifs[UI_NOTIF_MAX];
static uint8_t                s_notif_count;
static uint8_t                s_low_bat_dismissed;
static uint8_t                s_usb_notif_dismissed;
static uint8_t                s_chg_notif_dismissed;

static int str_eq(const char *a, const char *b) {
    if (a == NULL || b == NULL) {
        return 0;
    }
    while (*a != '\0' && *b != '\0') {
        if (*a++ != *b++) {
            return 0;
        }
    }
    return (*a == '\0' && *b == '\0') ? 1 : 0;
}

static void str_copy_safe(char *dst, size_t cap, const char *src) {
    if (dst == NULL || cap == 0U) {
        return;
    }
    size_t i = 0U;
    if (src != NULL) {
        while (src[i] != '\0' && i + 1U < cap) {
            dst[i] = src[i];
            i++;
        }
    }
    dst[i] = '\0';
}

void ui_srv_notify_post(const struct ui_notification *n) {
    if (n == NULL || n->id[0] == '\0') {
        return;
    }
    int idx = -1;
    for (uint8_t i = 0U; i < s_notif_count; i++) {
        if (str_eq(s_notifs[i].id, n->id)) {
            idx = (int)i;
            break;
        }
    }
    if (idx < 0) {
        if (s_notif_count < UI_NOTIF_MAX) {
            idx = (int)s_notif_count++;
        } else {
            /* Evict oldest non-ongoing notification, or last slot */
            idx = (int)(UI_NOTIF_MAX - 1U);
            for (int i = (int)UI_NOTIF_MAX - 1; i >= 0; i--) {
                if ((s_notifs[i].flags & UI_NOTIF_ONGOING) == 0U) {
                    idx = i;
                    break;
                }
            }
        }
    }
    s_notifs[idx] = *n;
    if (s_notifs[idx].hh == 0U && s_notifs[idx].mm == 0U) {
        uint32_t hh = 0U, mm = 0U, ss = 0U;
        ui_srv_get_hms(&hh, &mm, &ss, NULL);
        s_notifs[idx].hh = (uint8_t)hh;
        s_notifs[idx].mm = (uint8_t)mm;
    }
    if (ui_is_active()) {
        ui_request_render();
    }
}

void ui_srv_notify_clear(const char *id) {
    if (id == NULL || id[0] == '\0') {
        return;
    }
    for (uint8_t i = 0U; i < s_notif_count; i++) {
        if (str_eq(s_notifs[i].id, id)) {
            for (uint8_t j = i; (uint32_t)j + 1U < s_notif_count; j++) {
                s_notifs[j] = s_notifs[j + 1U];
            }
            s_notif_count--;
            if (ui_is_active()) {
                ui_request_render();
            }
            return;
        }
    }
}

uint32_t ui_notify_count(void) {
    return (uint32_t)s_notif_count;
}

void ui_notify_reset(void) {
    s_notif_count = 0U;
    s_low_bat_dismissed = 0U;
    s_usb_notif_dismissed = 0U;
    s_chg_notif_dismissed = 0U;
}

void ui_notify_sync_system(void) {
    const struct ui_theme *t = ui_theme_cur();
    struct ui_status_snap sb;
    ui_srv_get_status_bar(&sb);
    uint8_t usb_cfg = sb.usb_cfg;

    if (usb_cfg) {
        if (!s_usb_notif_dismissed) {
            struct ui_notification un = {0};
            str_copy_safe(un.id, sizeof(un.id), "sys.usb");
            str_copy_safe(un.app_id, sizeof(un.app_id), "org.catfishos.settings");
            un.app_cmd = UI_CMD_SETTINGS_JUMP;
            un.app_arg = 3; /* SET_USB */
            un.icon = &g_ic_set_usb;
            un.accent = t->accent;
            str_copy_safe(un.title, sizeof(un.title), "USB connected");
            str_copy_safe(un.sub, sizeof(un.sub), "Tap for USB settings");
            un.flags = 0U;
            ui_srv_notify_post(&un);
        }
    } else {
        s_usb_notif_dismissed = 0U;
        ui_srv_notify_clear("sys.usb");
    }

    if (sb.charging || sb.charge_full) {
        s_low_bat_dismissed = 0U;
        ui_srv_notify_clear("sys.batlow");
        if (!s_chg_notif_dismissed) {
            struct ui_notification bn = {0};
            str_copy_safe(bn.id, sizeof(bn.id), "sys.chg");
            str_copy_safe(bn.app_id, sizeof(bn.app_id), "org.catfishos.settings");
            bn.app_cmd = UI_CMD_SETTINGS_JUMP;
            bn.app_arg = 2; /* SET_BATTERY */
            bn.icon = &g_ic_set_battery;
            bn.accent = GFX_RGB(0x99, 0xCC, 0x00);
            size_t pos = 0U;
            if (sb.charge_full) {
                ui_fmt_str(bn.title, sizeof(bn.title), &pos, "Battery full");
                if (sb.bat_valid) {
                    ui_fmt_str(bn.title, sizeof(bn.title), &pos, " (");
                    ui_fmt_u32(bn.title, sizeof(bn.title), &pos, sb.bat_pct);
                    ui_fmt_str(bn.title, sizeof(bn.title), &pos, "%)");
                }
            } else {
                ui_fmt_str(bn.title, sizeof(bn.title), &pos, "Charging");
                if (sb.bat_valid) {
                    ui_fmt_str(bn.title, sizeof(bn.title), &pos, " (");
                    ui_fmt_u32(bn.title, sizeof(bn.title), &pos, sb.bat_pct);
                    ui_fmt_str(bn.title, sizeof(bn.title), &pos, "%)");
                }
            }
            pos = 0U;
            if (sb.bat_valid) {
                ui_fmt_u32(bn.sub, sizeof(bn.sub), &pos, sb.bat_mv);
                ui_fmt_str(bn.sub, sizeof(bn.sub), &pos, " mV | ");
            }
            ui_fmt_str(bn.sub, sizeof(bn.sub), &pos,
                       (sb.charger_type == UI_CHG_TA) ? "AC Adapter" : "USB Charger");
            bn.flags = 0U;
            ui_srv_notify_post(&bn);
        }
    } else {
        s_chg_notif_dismissed = 0U;
        ui_srv_notify_clear("sys.chg");
        if (sb.bat_valid && sb.bat_pct <= 15U && !s_low_bat_dismissed) {
            struct ui_notification ln = {0};
            str_copy_safe(ln.id, sizeof(ln.id), "sys.batlow");
            str_copy_safe(ln.app_id, sizeof(ln.app_id), "org.catfishos.settings");
            ln.app_cmd = UI_CMD_SETTINGS_JUMP;
            ln.app_arg = 2;
            ln.icon = &g_ic_set_battery;
            ln.accent = GFX_RGB(0xE0, 0x40, 0x30);
            size_t pos = 0U;
            ui_fmt_str(ln.title, sizeof(ln.title), &pos, "Battery low (");
            ui_fmt_u32(ln.title, sizeof(ln.title), &pos, sb.bat_pct);
            ui_fmt_str(ln.title, sizeof(ln.title), &pos, "%)");
            pos = 0U;
            ui_fmt_u32(ln.sub, sizeof(ln.sub), &pos, sb.bat_mv);
            ui_fmt_str(ln.sub, sizeof(ln.sub), &pos, " mV | Connect charger");
            ln.flags = 0U;
            ui_srv_notify_post(&ln);
        } else if (!sb.bat_valid || sb.bat_pct > 18U) {
            s_low_bat_dismissed = 0U;
            ui_srv_notify_clear("sys.batlow");
        }
    }
}

uint32_t ui_notify_list(struct ui_notification *out, uint32_t max) {
    ui_notify_sync_system();
    uint32_t n = (s_notif_count < max) ? (uint32_t)s_notif_count : max;
    if (out != NULL) {
        for (uint32_t i = 0U; i < n; i++) {
            out[i] = s_notifs[i];
        }
    }
    return n;
}

static void mark_notif_dismissed(const char *id) {
    if (str_eq(id, "sys.batlow")) {
        s_low_bat_dismissed = 1U;
    } else if (str_eq(id, "sys.usb")) {
        s_usb_notif_dismissed = 1U;
    } else if (str_eq(id, "sys.chg")) {
        s_chg_notif_dismissed = 1U;
    }
}

void ui_notify_dismiss_idx(uint32_t idx) {
    if (idx >= s_notif_count) {
        return;
    }
    mark_notif_dismissed(s_notifs[idx].id);
    for (uint32_t j = idx; j + 1U < s_notif_count; j++) {
        s_notifs[j] = s_notifs[j + 1U];
    }
    s_notif_count--;
    ui_request_render();
}

void ui_notify_clear_all(void) {
    for (uint8_t i = 0U; i < s_notif_count; i++) {
        mark_notif_dismissed(s_notifs[i].id);
    }
    s_notif_count = 0U;
    ui_request_render();
}

void ui_notify_activate(const struct ui_notification *n) {
    if (n == NULL) {
        return;
    }
    if (ui_is_locked()) {
        ui_show_toast("Unlock device first");
        return;
    }
    char id[28];
    char app_id[28];
    int cmd = n->app_cmd;
    int arg = n->app_arg;
    str_copy_safe(id, sizeof(id), n->id);
    str_copy_safe(app_id, sizeof(app_id), n->app_id);

    if ((n->flags & UI_NOTIF_ONGOING) == 0U) {
        ui_srv_notify_clear(id);
    }
    if (app_id[0] != '\0') {
        const struct ui_app_manifest *app = ui_app_find_by_id(app_id);
        if (app != NULL) {
            enum ui_screen scr = ui_app_screen(app);
            if (cmd != 0) {
                const struct ui_screen_ops *ops = ui_get_screen_ops(scr);
                if (ops->on_command != NULL) {
                    ops->on_command(cmd, arg);
                }
            }
            if (scr == UI_SCR_SETTINGS && cmd == UI_CMD_SETTINGS_JUMP) {
                ui_settings_jump(arg);
            } else {
                ui_push_screen(scr);
            }
            return;
        }
    }
    ui_shade_close(1);
    ui_sync_anim_timer();
}
