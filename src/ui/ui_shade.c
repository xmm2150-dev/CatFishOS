/*
 * ui_shade.c - Notification Center & Customizable Quick Settings pull-down shade.
 *
 * Stage 0: Dynamic Notification Center (ongoing USB/Charging/Stopwatch + alerts,
 *          swipe-to-dismiss, Clear All, tap-to-open; zero static fake stubs).
 * Stage 1: Editable 2-column Quick Settings tile grid (13 tiles, Edit mode
 *          with add/remove, drag-reorder, tap-swap, reset, and Brightness SeekBar).
 */

#include "ui_shade.h"
#include "ui_kit.h"

#include <stddef.h>

#define SHADE_MAX_Y       300
#define SHADE_GRAB_TOP_Y  UI_STATUSBAR_H
#define SHADE_HANDLE_HIT  44
#define SHADE_SNAP_DELTA  32
#define SHADE_SNAP_ZONE   90

#define SHADE_HDR_H       38
#define SHADE_NOTIF_Y     42
#define SHADE_NOTIF_H     50

#define SHADE_GRID_Y      42
#define SHADE_TILE_X0     4
#define SHADE_TILE_W      114
#define SHADE_TILE_GAP    4
#define SHADE_TILE_COLS   2
#define SHADE_SLIDER_Y    256
#define SHADE_SLIDER_X0   12
#define SHADE_SLIDER_W    216

enum qs_tile_id {
    QS_BATTERY = 0,
    QS_BRIGHT,
    QS_USB,
    QS_CHG,
    QS_THEME,
    QS_DVFS,
    QS_TIMEOUT,
    QS_WALLPAPER,
    QS_CONSOLE,
    QS_CLOCK,
    QS_LOCK,
    QS_SLEEP,
    QS_WIFI,
    QS_TILE_COUNT
};

static const enum qs_tile_id s_qs_defaults[8] = {
    QS_BATTERY, QS_BRIGHT, QS_USB, QS_WIFI,
    QS_THEME,   QS_DVFS,   QS_LOCK, QS_SLEEP
};

static uint8_t s_qs_active[QS_TILE_COUNT];
static uint8_t s_qs_count;
static uint8_t s_qs_init;
static uint8_t s_qs_edit;
static int8_t  s_qs_sel = -1;
static int8_t  s_qs_drag_idx = -1;
static int8_t  s_qs_drag_over = -1;
static int16_t s_qs_scroll;
static int16_t s_qs_max_scroll;

#define SHADE_ANIM_MS 190U

static uint8_t s_shade_open;
static uint8_t s_shade_page; /* 0=Notifications, 1=Quick Settings */
static uint8_t s_shade_drag; /* 0=none, 1=pull, 2=slider, 3=body, 4=notif_swipe, 5=qs_scroll, 6=qs_drag_tile */
static int16_t s_shade_y;
static int16_t s_shade_tgt;
static uint8_t s_shade_anim_active;
static int16_t s_shade_anim_from;
static uint32_t s_shade_anim_start_ms;

static void shade_start_anim(int16_t tgt) {
    s_shade_anim_from = s_shade_y;
    s_shade_tgt = tgt;
    if (s_shade_y != tgt) {
        s_shade_anim_start_ms = ui_srv_uptime_ms();
        s_shade_anim_active = 1U;
    } else {
        s_shade_anim_active = 0U;
    }
}
static int16_t s_shade_down_x;
static int16_t s_shade_down_y;
static int16_t s_shade_start_y;
static int16_t s_qs_start_scroll;
static int16_t s_notif_scroll;
static struct ui_notification s_nlist[UI_NOTIF_MAX];
static int16_t s_notif_start_scroll;
static int16_t s_notif_max_scroll;
static int8_t  s_notif_swipe_idx = -1;
static int16_t s_notif_swipe_dx;
static int8_t  s_shade_hot = -1;

static void qs_ensure_init(void) {
    if (s_qs_init) {
        return;
    }
    s_qs_init = 1U;
    s_qs_count = 8U;
    for (uint8_t i = 0U; i < 8U; i++) {
        s_qs_active[i] = (uint8_t)s_qs_defaults[i];
    }
    s_qs_sel = -1;
    s_qs_scroll = 0;
}

static void qs_reset_defaults(void) {
    s_qs_init = 0U;
    qs_ensure_init();
    s_qs_scroll = 0;
}

static int qs_is_active_tile(enum qs_tile_id id) {
    for (uint8_t i = 0U; i < s_qs_count; i++) {
        if (s_qs_active[i] == (uint8_t)id) {
            return 1;
        }
    }
    return 0;
}

static void qs_remove_slot(uint8_t slot) {
    if (slot >= s_qs_count) {
        return;
    }
    for (uint8_t i = slot; (uint32_t)i + 1U < s_qs_count; i++) {
        s_qs_active[i] = s_qs_active[i + 1U];
    }
    s_qs_count--;
    if (s_qs_sel == (int8_t)slot) {
        s_qs_sel = -1;
    } else if (s_qs_sel > (int8_t)slot) {
        s_qs_sel--;
    }
}

static void qs_add_tile(enum qs_tile_id id) {
    if (s_qs_count >= (uint8_t)QS_TILE_COUNT || qs_is_active_tile(id)) {
        return;
    }
    s_qs_active[s_qs_count++] = (uint8_t)id;
}

static void qs_swap_slots(uint8_t a, uint8_t b) {
    if (a >= s_qs_count || b >= s_qs_count || a == b) {
        return;
    }
    uint8_t tmp = s_qs_active[a];
    s_qs_active[a] = s_qs_active[b];
    s_qs_active[b] = tmp;
}

static void qs_describe_tile(enum qs_tile_id id, const struct ui_sys_stats *st,
                             const struct gfx_icon_a4 **out_ic, char *lbl, size_t cap,
                             uint8_t *out_active) {
    size_t pos = 0U;
    lbl[0] = '\0';
    *out_active = 0U;

    switch (id) {
    case QS_BATTERY:
        *out_ic = &g_ic_set_battery;
        if (!st->battery_ok) {
            ui_fmt_str(lbl, cap, &pos, "NO BAT");
        } else if (st->battery_valid) {
            ui_fmt_u32(lbl, cap, &pos, st->battery_pct);
            ui_fmt_str(lbl, cap, &pos, st->charging ? "% CHG" : "% BAT");
        } else {
            ui_fmt_str(lbl, cap, &pos, st->charging ? "CHARGING" : "BATTERY");
        }
        *out_active = (st->charging || st->battery_ok) ? 1U : 0U;
        break;
    case QS_BRIGHT:
        *out_ic = &g_ic_qs_brightness;
        ui_fmt_str(lbl, cap, &pos, "BL ");
        ui_fmt_u32(lbl, cap, &pos, ui_get_backlight());
        ui_fmt_ch(lbl, cap, &pos, '%');
        *out_active = 1U;
        break;
    case QS_USB:
        *out_ic = &g_ic_set_usb;
        ui_fmt_str(lbl, cap, &pos, st->usb_cfg ? "USB ON" : "USB OFF");
        *out_active = st->usb_cfg;
        break;
    case QS_CHG:
        *out_ic = &g_ic_set_battery;
        ui_fmt_str(lbl, cap, &pos, st->chg_user_off ? "CHG OFF" : "CHG ON");
        *out_active = st->chg_user_off ? 0U : 1U;
        break;
    case QS_THEME:
        *out_ic = &g_ic_set_display;
        ui_fmt_str(lbl, cap, &pos, (ui_theme_id_cur() == UI_THEME_HOLO) ? "HOLO" : "GB DARK");
        *out_active = (ui_theme_id_cur() == UI_THEME_HOLO) ? 1U : 0U;
        break;
    case QS_DVFS:
        *out_ic = &g_ic_set_about;
        ui_fmt_str(lbl, cap, &pos, st->dvfs_sched ? "26-208M" : "208M MAX");
        *out_active = st->dvfs_sched;
        break;
    case QS_TIMEOUT:
        *out_ic = &g_ic_set_time;
        ui_fmt_str(lbl, cap, &pos, "SLP ");
        if (st->auto_sleep_ms == 0U) {
            ui_fmt_str(lbl, cap, &pos, "OFF");
        } else {
            ui_fmt_u32(lbl, cap, &pos, st->auto_sleep_ms / 1000U);
            ui_fmt_ch(lbl, cap, &pos, 's');
        }
        *out_active = (st->auto_sleep_ms > 0U) ? 1U : 0U;
        break;
    case QS_WALLPAPER:
        *out_ic = &g_ic_set_display;
        ui_fmt_str(lbl, cap, &pos, "WALLPAPER");
        break;
    case QS_CONSOLE:
        *out_ic = &g_ic_qs_console;
        ui_fmt_str(lbl, cap, &pos, "CONSOLE");
        break;
    case QS_CLOCK:
        *out_ic = &g_ic_set_time;
        ui_fmt_str(lbl, cap, &pos, "CLOCK");
        break;
    case QS_LOCK:
        *out_ic = &g_ic_qs_lock;
        ui_fmt_str(lbl, cap, &pos, "LOCK");
        break;
    case QS_WIFI: {
        struct ui_wifi_stats wst;
        ui_srv_wifi_get(&wst);
        *out_ic = &g_ic_set_wifi;
        if (wst.link_state == 7U) {
            ui_fmt_str(lbl, cap, &pos, "WIFI ON");
            *out_active = 1U;
        } else if (wst.busy || wst.link_state == 5U || wst.link_state == 6U) {
            ui_fmt_str(lbl, cap, &pos, "WIFI...");
            *out_active = 1U;
        } else if (wst.link_state >= 4U) {
            ui_fmt_str(lbl, cap, &pos, "WIFI RDY");
            *out_active = 1U;
        } else {
            ui_fmt_str(lbl, cap, &pos, "WIFI OFF");
            *out_active = 0U;
        }
        break;
    }
    case QS_SLEEP:
    default:
        *out_ic = &g_ic_qs_power;
        ui_fmt_str(lbl, cap, &pos, "SLEEP");
        break;
    }
}

static void qs_exec_tile(enum qs_tile_id id) {
    if (ui_is_locked() && id != QS_BRIGHT && id != QS_THEME &&
        id != QS_LOCK && id != QS_SLEEP) {
        ui_show_toast("Unlock device first");
        return;
    }
    struct ui_sys_stats st;
    ui_srv_get_stats(&st);

    switch (id) {
    case QS_BATTERY:
        ui_settings_jump(2); /* SET_BATTERY */
        break;
    case QS_BRIGHT: {
        uint8_t cur = ui_get_backlight();
        uint8_t next = (cur < 40U) ? 40U : ((cur < 70U) ? 70U : ((cur < 100U) ? 100U : 20U));
        ui_set_backlight_live(next, 1);
        ui_request_render();
        break;
    }
    case QS_USB:
        ui_settings_jump(3); /* SET_USB */
        break;
    case QS_CHG:
        ui_srv_set_charging(st.chg_user_off ? 1 : 0);
        break;
    case QS_THEME:
        ui_set_theme((ui_theme_id_cur() == UI_THEME_GINGERBREAD)
                     ? UI_THEME_HOLO : UI_THEME_GINGERBREAD);
        break;
    case QS_DVFS:
        ui_srv_set_dvfs_sched(st.dvfs_sched ? 0 : 1);
        break;
    case QS_TIMEOUT: {
        uint32_t next_ms = (st.auto_sleep_ms == 15000U) ? 30000U
                         : ((st.auto_sleep_ms == 30000U) ? 60000U
                         : ((st.auto_sleep_ms == 60000U) ? 0U : 15000U));
        ui_srv_set_auto_sleep_ms(next_ms);
        ui_request_render();
        break;
    }
    case QS_WALLPAPER:
        ui_srv_open_wallpaper_picker();
        break;
    case QS_CONSOLE:
        ui_push_screen(UI_SCR_CONSOLE);
        break;
    case QS_CLOCK:
        ui_push_screen(UI_SCR_CLOCK);
        break;
    case QS_LOCK:
        ui_open_lockscreen();
        break;
    case QS_WIFI: {
        struct ui_wifi_stats wst;
        ui_srv_wifi_get(&wst);
        int want_on = (wst.link_state < 4U) ? 1 : 0;
        int rc = ui_srv_wifi_set_power(want_on);
        if (want_on) {
            ui_show_toast((rc == 0) ? "Starting Wi-Fi..." : "Wi-Fi busy");
        } else {
            ui_show_toast((rc == 0) ? "Stopping Wi-Fi..." : "Wi-Fi busy");
        }
        ui_request_render();
        break;
    }
    case QS_SLEEP:
        ui_shade_reset();
        ui_srv_sleep_display();
        break;
    default:
        break;
    }
}

static int16_t qs_tile_h(void) {
    return s_qs_edit ? 38 : 44;
}

static int qs_divmod_u16(int16_t val, int16_t stride, int16_t *out_rem) {
    int q = 0;
    while (val >= stride) {
        val = (int16_t)(val - stride);
        q++;
    }
    if (out_rem != NULL) {
        *out_rem = val;
    }
    return q;
}

static int qs_active_slot_at(int16_t x, int16_t y, int16_t base_y, int *out_is_remove_x) {
    int16_t ry = (int16_t)(y - (base_y + SHADE_GRID_Y - s_qs_scroll));
    int16_t rx = (int16_t)(x - SHADE_TILE_X0);
    int16_t th = qs_tile_h();
    if (rx < 0 || ry < 0) {
        return -1;
    }
    int16_t lx = 0, ly = 0;
    int col = qs_divmod_u16(rx, (int16_t)(SHADE_TILE_W + SHADE_TILE_GAP), &lx);
    int row = qs_divmod_u16(ry, (int16_t)(th + SHADE_TILE_GAP), &ly);
    if (col < 0 || col >= SHADE_TILE_COLS || row < 0) {
        return -1;
    }
    if (lx >= SHADE_TILE_W || ly >= th) {
        return -1;
    }
    int idx = row * SHADE_TILE_COLS + col;
    if (idx < 0 || (uint8_t)idx >= s_qs_count) {
        return -1;
    }
    if (out_is_remove_x != NULL) {
        *out_is_remove_x = (s_qs_edit && lx >= SHADE_TILE_W - 22 && ly < 18) ? 1 : 0;
    }
    return idx;
}

static int qs_avail_tile_at(int16_t x, int16_t y, int16_t base_y) {
    if (!s_qs_edit) {
        return -1;
    }
    int16_t th = qs_tile_h();
    uint8_t active_rows = (uint8_t)((s_qs_count + 1U) / 2U);
    int16_t avail_y0 = (int16_t)(base_y + SHADE_GRID_Y - s_qs_scroll +
                                 (int16_t)active_rows * (th + SHADE_TILE_GAP) + 20);
    int16_t ry = (int16_t)(y - avail_y0);
    int16_t rx = (int16_t)(x - SHADE_TILE_X0);
    if (rx < 0 || ry < 0) {
        return -1;
    }
    int16_t lx = 0, ly = 0;
    int col = qs_divmod_u16(rx, (int16_t)(SHADE_TILE_W + SHADE_TILE_GAP), &lx);
    int row = qs_divmod_u16(ry, 36, &ly);
    if (col < 0 || col >= SHADE_TILE_COLS || row < 0) {
        return -1;
    }
    if (lx >= SHADE_TILE_W || ly >= 32) {
        return -1;
    }
    int target_av = row * SHADE_TILE_COLS + col;
    int av_idx = 0;
    for (int id = 0; id < (int)QS_TILE_COUNT; id++) {
        if (!qs_is_active_tile((enum qs_tile_id)id)) {
            if (av_idx == target_av) {
                return id;
            }
            av_idx++;
        }
    }
    return -1;
}

/* ---------- Public State & Input Engine ---------- */

void ui_shade_reset(void) {
    qs_ensure_init();
    s_shade_open = 0U;
    s_shade_page = 0U;
    s_qs_edit = 0U;
    s_qs_sel = -1;
    s_qs_drag_idx = -1;
    s_qs_drag_over = -1;
    s_qs_scroll = 0;
    s_shade_drag = 0U;
    s_shade_y = 0;
    s_shade_tgt = 0;
    s_shade_anim_active = 0U;
    s_notif_scroll = 0;
    s_notif_max_scroll = 0;
    s_notif_swipe_idx = -1;
    s_notif_swipe_dx = 0;
    s_shade_hot = -1;
}

int ui_shade_is_open(void) {
    return (s_shade_open || s_shade_y > 0) ? 1 : 0;
}

int ui_shade_is_active(void) {
    return (s_shade_drag != 1U && s_shade_drag != 2U &&
            (s_shade_anim_active || s_shade_y != s_shade_tgt)) ? 1 : 0;
}

int ui_shade_is_opaque(int is_home) {
    return (!is_home && s_shade_y >= SHADE_MAX_Y) ? 1 : 0;
}

void ui_shade_close(int animate) {
    s_qs_edit = 0U;
    s_qs_sel = -1;
    s_qs_drag_idx = -1;
    if (animate) {
        s_shade_open = 0U;
        s_shade_drag = 0U;
        s_shade_hot = -1;
        shade_start_anim(0);
    } else {
        ui_shade_reset();
    }
}

int ui_shade_handle_input(const struct ipc_msg *msg) {
    qs_ensure_init();
    int16_t oy = (int16_t)(s_shade_y - SHADE_MAX_Y);
    int16_t base_y = (int16_t)(UI_STATUSBAR_H + oy);

    if (msg->type == IPC_MSG_TOUCH_DOWN) {
        int16_t x = (int16_t)msg->arg[0];
        int16_t y = (int16_t)msg->arg[1];
        if (!s_shade_open && s_shade_y == 0) {
            if (y < SHADE_GRAB_TOP_Y) {
                s_shade_page = 0U;
                s_qs_edit = 0U;
                s_shade_drag = 1U;
                s_shade_anim_active = 0U;
                s_shade_down_y = y;
                s_shade_start_y = 0;
                s_shade_y = y;
                s_shade_tgt = y;
                ui_request_render();
                return 1;
            }
            return 0;
        }
        int16_t bot = (int16_t)(UI_STATUSBAR_H + s_shade_y);
        if (y >= bot) {
            ui_shade_close(1);
            ui_request_anim();
            return 1;
        }

        /* Header actions */
        if (y >= base_y && y < base_y + SHADE_HDR_H) {
            if (s_shade_page == 1U && s_qs_edit) {
                if (x >= 114 && x < 166) {
                    qs_reset_defaults();
                    ui_show_toast("Tiles reset");
                } else if (x >= 170) {
                    s_qs_edit = 0U;
                    s_qs_sel = -1;
                    s_qs_scroll = 0;
                }
                ui_request_render();
                return 1;
            }
            if (x >= 198) {
                s_shade_page ^= 1U;
                s_qs_edit = 0U;
                s_qs_scroll = 0;
                ui_request_render();
                return 1;
            }
            if (s_shade_page == 1U && x >= 152 && x < 196) {
                if (ui_is_locked()) {
                    ui_show_toast("Unlock device first");
                    return 1;
                }
                s_qs_edit = 1U;
                s_qs_sel = -1;
                s_qs_scroll = 0;
                ui_request_render();
                return 1;
            }
            if (s_shade_page == 0U && x >= 146 && x < 194) {
                if (ui_is_locked()) {
                    ui_show_toast("Unlock device first");
                    return 1;
                }
                ui_notify_clear_all();
                ui_request_render();
                return 1;
            }
        }

        if (s_shade_page == 1U && s_qs_edit && y >= base_y + 244 && y < bot - 14) {
            if (s_qs_sel >= 0 && (uint8_t)s_qs_sel < s_qs_count) {
                if (x < 81) {
                    if (s_qs_sel > 0) {
                        qs_swap_slots((uint8_t)s_qs_sel, (uint8_t)(s_qs_sel - 1));
                        s_qs_sel--;
                    }
                } else if (x < 157) {
                    if ((uint8_t)(s_qs_sel + 1) < s_qs_count) {
                        qs_swap_slots((uint8_t)s_qs_sel, (uint8_t)(s_qs_sel + 1));
                        s_qs_sel++;
                    }
                } else {
                    qs_remove_slot((uint8_t)s_qs_sel);
                }
                ui_request_render();
            }
            return 1;
        }

        if (s_shade_page == 1U && !s_qs_edit) {
            int16_t sy = (int16_t)(base_y + SHADE_SLIDER_Y);
            if (y >= sy - 10 && y <= sy + 18 && x >= 4 && x <= UI_W - 4) {
                s_shade_drag = 2U;
                ui_set_backlight_live(ui_slider_pct_from_x(x, SHADE_SLIDER_X0, SHADE_SLIDER_W), 0);
                ui_request_render();
                return 1;
            }
        }

        if (y >= bot - 24) {
            s_shade_drag = 1U;
            s_shade_anim_active = 0U;
            s_shade_down_y = y;
            s_shade_start_y = s_shade_y;
            return 1;
        }

        s_shade_drag = 3U;
        s_shade_down_x = x;
        s_shade_down_y = y;
        s_qs_start_scroll = s_qs_scroll;
        s_notif_start_scroll = s_notif_scroll;
        s_notif_swipe_idx = -1;
        s_notif_swipe_dx = 0;

        if (s_shade_page == 0U) {
            if (y >= base_y + 244) {
                s_shade_hot = -2;
            } else {
                int16_t ny = (int16_t)(y - (base_y + SHADE_NOTIF_Y - s_notif_scroll));
                if (y >= base_y + SHADE_NOTIF_Y && ny >= 0) {
                    int idx = (int)(ny / SHADE_NOTIF_H);
                    uint32_t ncnt = ui_notify_list(s_nlist, UI_NOTIF_MAX);
                    if (idx >= 0 && (uint32_t)idx < ncnt) {
                        s_shade_hot = (int8_t)idx;
                    }
                }
            }
        } else {
            int is_x = 0;
            int slot = qs_active_slot_at(x, y, base_y, &is_x);
            if (slot >= 0) {
                s_shade_hot = (int8_t)slot;
            } else if (s_qs_edit) {
                int av = qs_avail_tile_at(x, y, base_y);
                if (av >= 0) {
                    s_shade_hot = (int8_t)(64 + av);
                }
            }
        }
        if (s_shade_hot >= 0) {
            ui_request_render();
        }
        return 1;
    }

    if (msg->type == IPC_MSG_TOUCH_MOVE && s_shade_drag != 0U) {
        int16_t x = (int16_t)msg->arg[0];
        int16_t y = (int16_t)msg->arg[1];
        if (s_shade_drag == 2U) {
            ui_set_backlight_live(ui_slider_pct_from_x(x, SHADE_SLIDER_X0, SHADE_SLIDER_W), 0);
            ui_request_render();
            return 1;
        }
        if (s_shade_drag == 4U) {
            s_notif_swipe_dx = (int16_t)(x - s_shade_down_x);
            ui_request_render();
            return 1;
        }
        if (s_shade_drag == 6U) {
            int slot = qs_active_slot_at(x, y, base_y, NULL);
            if (slot >= 0 && slot != (int)s_qs_drag_over) {
                s_qs_drag_over = (int8_t)slot;
                ui_request_render();
            }
            return 1;
        }
        if (s_shade_drag == 5U) {
            if (s_shade_page == 0U) {
                int32_t ns = (int32_t)s_notif_start_scroll - (y - s_shade_down_y);
                if (ns < 0) {
                    ns = 0;
                }
                if (ns > s_notif_max_scroll) {
                    ns = s_notif_max_scroll;
                }
                s_notif_scroll = (int16_t)ns;
            } else {
                int32_t ns = (int32_t)s_qs_start_scroll - (y - s_shade_down_y);
                if (ns < 0) {
                    ns = 0;
                }
                if (ns > s_qs_max_scroll) {
                    ns = s_qs_max_scroll;
                }
                s_qs_scroll = (int16_t)ns;
            }
            ui_request_render();
            return 1;
        }
        if (s_shade_drag == 3U) {
            int16_t dx = (int16_t)(x - s_shade_down_x);
            int16_t dy = (int16_t)(y - s_shade_down_y);
            if (ui_abs16(dx) > UI_DRAG_SLOP || ui_abs16(dy) > UI_DRAG_SLOP) {
                if (s_shade_page == 0U && s_shade_hot >= 0 && !ui_is_locked() &&
                    ui_abs16(dx) >= ui_abs16(dy)) {
                    uint32_t ncnt = ui_notify_list(s_nlist, UI_NOTIF_MAX);
                    if ((uint32_t)s_shade_hot < ncnt) {
                        s_shade_drag = 4U;
                        s_notif_swipe_idx = s_shade_hot;
                        s_notif_swipe_dx = dx;
                        s_shade_hot = -1;
                        ui_request_render();
                        return 1;
                    }
                }
                if (s_shade_page == 0U && s_notif_max_scroll > 0 && s_shade_hot >= 0 &&
                    ui_abs16(dy) >= ui_abs16(dx)) {
                    s_shade_drag = 5U;
                    s_shade_hot = -1;
                    return 1;
                }
                if (s_shade_page == 1U && s_qs_edit && s_shade_hot >= 0 && s_shade_hot < 64 &&
                    ui_abs16(dx) > ui_abs16(dy)) {
                    s_shade_drag = 6U;
                    s_qs_drag_idx = s_shade_hot;
                    s_qs_drag_over = s_shade_hot;
                    s_shade_hot = -1;
                    ui_request_render();
                    return 1;
                }
                if (s_shade_page == 1U && s_qs_max_scroll > 0 && ui_abs16(dy) >= ui_abs16(dx)) {
                    s_shade_drag = 5U;
                    s_shade_hot = -1;
                    return 1;
                }
                s_shade_hot = -1;
                if (s_shade_page == 0U && dy >= SHADE_SNAP_DELTA) {
                    s_shade_page = 1U;
                    s_shade_drag = 0U;
                    ui_request_render();
                } else if (s_shade_page == 1U && !s_qs_edit && dy <= -SHADE_SNAP_DELTA) {
                    s_shade_page = 0U;
                    s_shade_drag = 0U;
                    ui_request_render();
                }
            }
            return 1;
        }
        int32_t ny = (int32_t)s_shade_start_y + (y - s_shade_down_y);
        if (ny < 0) {
            ny = 0;
        }
        if (ny > SHADE_MAX_Y) {
            ny = SHADE_MAX_Y;
        }
        s_shade_y = (int16_t)ny;
        s_shade_tgt = s_shade_y;
        ui_request_render();
        return 1;
    }

    if (msg->type == IPC_MSG_TOUCH_UP && (s_shade_drag != 0U || s_shade_open)) {
        int16_t x = (int16_t)msg->arg[0];
        int16_t y = (int16_t)msg->arg[1];
        uint8_t drag = s_shade_drag;
        int8_t hot = s_shade_hot;
        s_shade_drag = 0U;
        s_shade_hot = -1;

        if (drag == 2U) {
            ui_set_backlight_live(ui_slider_pct_from_x(x, SHADE_SLIDER_X0, SHADE_SLIDER_W), 1);
            ui_request_render();
            return 1;
        }
        if (drag == 4U) {
            if (ui_abs16(s_notif_swipe_dx) >= 48 && s_notif_swipe_idx >= 0) {
                ui_notify_dismiss_idx((uint32_t)s_notif_swipe_idx);
            }
            s_notif_swipe_idx = -1;
            s_notif_swipe_dx = 0;
            ui_request_render();
            return 1;
        }
        if (drag == 6U) {
            if (s_qs_drag_idx >= 0 && s_qs_drag_over >= 0) {
                qs_swap_slots((uint8_t)s_qs_drag_idx, (uint8_t)s_qs_drag_over);
                s_qs_sel = s_qs_drag_over;
            }
            s_qs_drag_idx = -1;
            s_qs_drag_over = -1;
            ui_request_render();
            return 1;
        }
        if (drag == 5U) {
            ui_request_render();
            return 1;
        }
        if (drag == 1U) {
            int32_t delta = (int32_t)s_shade_y - (int32_t)s_shade_start_y;
            int open_it;
            if (s_shade_start_y < (SHADE_MAX_Y / 2)) {
                open_it = (delta >= SHADE_SNAP_DELTA || s_shade_y >= SHADE_SNAP_ZONE);
            } else {
                open_it = !(delta <= -SHADE_SNAP_DELTA || s_shade_y <= SHADE_MAX_Y - SHADE_SNAP_ZONE);
            }
            if (open_it) {
                s_shade_open = 1U;
                shade_start_anim(SHADE_MAX_Y);
            } else {
                s_shade_open = 0U;
                s_qs_edit = 0U;
                shade_start_anim(0);
            }
            ui_request_anim();
            return 1;
        }

        if (s_shade_page == 0U && hot == -2) {
            s_shade_page = 1U;
            s_qs_scroll = 0;
            ui_request_render();
            return 1;
        }
        if (s_shade_page == 0U && hot >= 0) {
            uint32_t ncnt = ui_notify_list(s_nlist, UI_NOTIF_MAX);
            if ((uint32_t)hot < ncnt) {
                ui_notify_activate(&s_nlist[hot]);
                return 1;
            }
        } else if (s_shade_page == 1U && hot >= 0) {
            if (!s_qs_edit) {
                int slot = qs_active_slot_at(x, y, base_y, NULL);
                if (slot == (int)hot && (uint8_t)slot < s_qs_count) {
                    qs_exec_tile((enum qs_tile_id)s_qs_active[slot]);
                    return 1;
                }
            } else if (hot >= 64) {
                int av = qs_avail_tile_at(x, y, base_y);
                if (av >= 0 && (64 + av) == (int)hot) {
                    qs_add_tile((enum qs_tile_id)av);
                }
            } else {
                int is_x = 0;
                int slot = qs_active_slot_at(x, y, base_y, &is_x);
                if (slot == (int)hot && (uint8_t)slot < s_qs_count) {
                    if (is_x) {
                        qs_remove_slot((uint8_t)slot);
                    } else if (s_qs_sel >= 0 && s_qs_sel != (int8_t)slot &&
                               (uint8_t)s_qs_sel < s_qs_count) {
                        qs_swap_slots((uint8_t)s_qs_sel, (uint8_t)slot);
                        s_qs_sel = -1;
                    } else {
                        s_qs_sel = (s_qs_sel == (int8_t)slot) ? -1 : (int8_t)slot;
                    }
                }
            }
        }
        ui_request_render();
        return 1;
    }
    return s_shade_open ? 1 : 0;
}

int ui_shade_anim(void) {
    if (s_shade_drag != 1U && s_shade_drag != 2U &&
        (s_shade_anim_active || s_shade_y != s_shade_tgt)) {
        if (!s_shade_anim_active) {
            shade_start_anim(s_shade_tgt);
        }
        uint32_t el = ui_srv_uptime_ms() - s_shade_anim_start_ms;
        uint32_t p = (el >= SHADE_ANIM_MS) ? 256U : ((el * 256U) / SHADE_ANIM_MS);
        uint32_t eq = ui_ease_out_q8(p);
        int32_t diff = (int32_t)s_shade_tgt - (int32_t)s_shade_anim_from;
        int32_t step = (diff >= 0)
                     ? (((diff * (int32_t)eq) + 128) >> 8)
                     : -((((-diff) * (int32_t)eq) + 128) >> 8);
        s_shade_y = (int16_t)(s_shade_anim_from + step);
        if (p >= 256U || s_shade_y == s_shade_tgt) {
            s_shade_y = s_shade_tgt;
            s_shade_anim_active = 0U;
            if (s_shade_y == 0) {
                s_shade_page = 0U;
                s_qs_edit = 0U;
            }
            return 0;
        }
        return 1;
    }
    return 0;
}

/* ---------- Rendering ---------- */

static void draw_notif_card(struct gfx_ctx *ctx, int16_t ox, int16_t y,
                            const struct ui_notification *n, int hot, int translucent) {
    const struct ui_theme *t = ui_theme_cur();
    uint16_t row_bg = hot ? GFX_RGB(0x18, 0x22, 0x28) : GFX_RGB(0x0B, 0x0B, 0x0B);
    if (translucent) {
        gfx_fill_rect_a4(ctx, ox, y, UI_W, SHADE_NOTIF_H - 1, row_bg, hot ? 10U : 7U);
        gfx_fill_rect_a4(ctx, (int16_t)(ox + 6), (int16_t)(y + 7), 36, 36,
                         GFX_RGB(0x16, 0x16, 0x16), 9U);
    } else {
        gfx_fill_rect(ctx, ox, y, UI_W, SHADE_NOTIF_H - 1, row_bg);
        gfx_fill_rect(ctx, (int16_t)(ox + 6), (int16_t)(y + 7), 36, 36, GFX_RGB(0x16, 0x16, 0x16));
    }
    if (n->icon != NULL) {
        gfx_blit_a4(ctx, (int16_t)(ox + 14), (int16_t)(y + 15), n->icon,
                    n->accent ? n->accent : t->accent);
    }
    gfx_draw_text_clipped(ctx, (int16_t)(ox + 48), (int16_t)(y + 8), 144,
                          &g_font_ui_bd, n->title, GFX_RGB(0xF0, 0xF0, 0xF0));
    gfx_draw_text_clipped(ctx, (int16_t)(ox + 48), (int16_t)(y + 26), 182,
                          &g_font_ui_sm, n->sub, GFX_RGB(0x9A, 0x9A, 0x9A));

    char ts[8];
    size_t pos = 0U;
    ui_fmt_2d(ts, sizeof(ts), &pos, n->hh);
    ui_fmt_ch(ts, sizeof(ts), &pos, ':');
    ui_fmt_2d(ts, sizeof(ts), &pos, n->mm);
    int16_t tw = gfx_measure_text(&g_font_ui_sm, ts);
    gfx_draw_text(ctx, (int16_t)(ox + UI_W - 8 - tw), (int16_t)(y + 9), &g_font_ui_sm,
                  ts, GFX_RGB(0x78, 0x78, 0x78));
    gfx_fill_rect(ctx, ox, (int16_t)(y + SHADE_NOTIF_H - 1), UI_W, 1,
                  hot ? t->accent : GFX_RGB(0x1C, 0x1C, 0x1C));
}

static void render_notifications(struct gfx_ctx *ctx, int16_t base_y, int translucent) {
    uint32_t cnt = ui_notify_list(s_nlist, UI_NOTIF_MAX);
    int16_t view_y0 = (int16_t)(base_y + SHADE_NOTIF_Y);
    int16_t view_h = 200;
    s_notif_max_scroll = (cnt > 4U) ? (int16_t)((cnt - 4U) * SHADE_NOTIF_H) : 0;
    if (s_notif_scroll > s_notif_max_scroll) {
        s_notif_scroll = s_notif_max_scroll;
    }
    if (s_notif_scroll < 0) {
        s_notif_scroll = 0;
    }

    int16_t shade_y1 = (int16_t)(UI_STATUSBAR_H + s_shade_y);
    if (shade_y1 > UI_H) {
        shade_y1 = UI_H;
    }

    if (cnt == 0U) {
        ui_draw_centered_text(ctx, UI_W / 2, (int16_t)(base_y + 124), &g_font_ui_md,
                              "No notifications", GFX_RGB(0xAA, 0xAA, 0xAA), GFX_RGB(0, 0, 0));
    } else {
        int16_t clip_y0 = (view_y0 < UI_STATUSBAR_H) ? UI_STATUSBAR_H : view_y0;
        int16_t clip_y1 = (int16_t)(view_y0 + view_h);
        if (clip_y1 > shade_y1) {
            clip_y1 = shade_y1;
        }
        if (clip_y0 < clip_y1) {
            gfx_set_clip(ctx, 0, clip_y0, UI_W, clip_y1);
            for (uint32_t i = 0U; i < cnt; i++) {
                int16_t ox = (s_notif_swipe_idx == (int8_t)i) ? s_notif_swipe_dx : 0;
                int16_t ry = (int16_t)(view_y0 + (int16_t)i * SHADE_NOTIF_H - s_notif_scroll);
                if (ry + SHADE_NOTIF_H <= clip_y0 || ry >= clip_y1) {
                    continue;
                }
                draw_notif_card(ctx, ox, ry, &s_nlist[i], s_shade_hot == (int8_t)i, translucent);
            }
        }
        gfx_set_clip(ctx, 0, UI_STATUSBAR_H, UI_W, shade_y1);
    }

    ui_draw_centered_text(ctx, UI_W / 2, (int16_t)(base_y + 252), &g_font_ui_sm,
                          "Pull or tap for Quick Settings",
                          translucent ? GFX_RGB(0xA4, 0xA4, 0xA4) : GFX_RGB(0x68, 0x68, 0x68),
                          GFX_RGB(0x00, 0x00, 0x00));
}

static void render_quick_settings(struct gfx_ctx *ctx, int16_t base_y,
                                  const struct ui_sys_stats *st, int translucent) {
    const struct ui_theme *t = ui_theme_cur();
    int16_t th = qs_tile_h();
    int16_t body_y0 = (int16_t)(base_y + SHADE_GRID_Y);
    int16_t body_y1 = (int16_t)(base_y + 242);

    uint8_t active_rows = (uint8_t)((s_qs_count + 1U) / 2U);
    int32_t content_h = (int32_t)active_rows * (th + SHADE_TILE_GAP);
    if (s_qs_edit) {
        uint8_t av_cnt = (uint8_t)QS_TILE_COUNT - s_qs_count;
        uint8_t av_rows = (uint8_t)((av_cnt + 1U) / 2U);
        content_h += 24 + (int32_t)av_rows * 36;
    }
    int32_t max_sc = content_h - (body_y1 - body_y0);
    s_qs_max_scroll = (max_sc > 0) ? (int16_t)max_sc : 0;
    if (s_qs_scroll > s_qs_max_scroll) {
        s_qs_scroll = s_qs_max_scroll;
    }

    int16_t shade_y1 = (int16_t)(UI_STATUSBAR_H + s_shade_y);
    if (shade_y1 > UI_H) {
        shade_y1 = UI_H;
    }
    int16_t clip_y0 = (body_y0 < UI_STATUSBAR_H) ? UI_STATUSBAR_H : body_y0;
    int16_t clip_y1 = (body_y1 > shade_y1) ? shade_y1 : body_y1;
    if (clip_y0 < clip_y1) {
        gfx_set_clip(ctx, 0, clip_y0, UI_W, clip_y1);

        for (uint8_t i = 0U; i < s_qs_count; i++) {
            int row = i / SHADE_TILE_COLS;
            int col = i % SHADE_TILE_COLS;
            int16_t tx = (int16_t)(SHADE_TILE_X0 + col * (SHADE_TILE_W + SHADE_TILE_GAP));
            int16_t ty = (int16_t)(body_y0 - s_qs_scroll + row * (th + SHADE_TILE_GAP));
            if (ty + th <= clip_y0 || ty >= clip_y1) {
                continue;
            }
            const struct gfx_icon_a4 *ic = NULL;
            char lbl[16];
            uint8_t act = 0U;
            qs_describe_tile((enum qs_tile_id)s_qs_active[i], st, &ic, lbl, sizeof(lbl), &act);

            int pressed = (s_shade_hot == (int8_t)i ||
                           (s_qs_edit && (s_qs_sel == (int8_t)i || s_qs_drag_over == (int8_t)i)));
            ui_kit_draw_tile(ctx, tx, ty, SHADE_TILE_W, th, ic, lbl, act, pressed);

            if (s_qs_edit) {
                uint16_t bcol = (s_qs_sel == (int8_t)i) ? t->accent
                              : ((s_qs_drag_over == (int8_t)i) ? GFX_RGB(0x99, 0xCC, 0x00) : t->divider);
                gfx_rect_outline(ctx, tx, ty, SHADE_TILE_W, th, bcol);
                gfx_draw_text(ctx, (int16_t)(tx + SHADE_TILE_W - 14), (int16_t)(ty + 2),
                              &g_font_ui_sm, "x", GFX_RGB(0xEE, 0x55, 0x44));
            }
        }

        if (s_qs_edit) {
            int16_t hdr_y = (int16_t)(body_y0 - s_qs_scroll + (int16_t)active_rows * (th + SHADE_TILE_GAP) + 4);
            gfx_draw_text(ctx, 8, hdr_y, &g_font_ui_sm, "AVAILABLE TILES (TAP TO ADD)", t->accent);
            int16_t av_y0 = (int16_t)(hdr_y + 16);
            int av_idx = 0;
            for (int id = 0; id < (int)QS_TILE_COUNT; id++) {
                if (qs_is_active_tile((enum qs_tile_id)id)) {
                    continue;
                }
                int col = av_idx % SHADE_TILE_COLS;
                int row = av_idx / SHADE_TILE_COLS;
                int16_t tx = (int16_t)(SHADE_TILE_X0 + col * (SHADE_TILE_W + SHADE_TILE_GAP));
                int16_t ty = (int16_t)(av_y0 + row * 36);
                if (ty + 32 > clip_y0 && ty < clip_y1) {
                    const struct gfx_icon_a4 *ic = NULL;
                    char lbl[16];
                    uint8_t act = 0U;
                    qs_describe_tile((enum qs_tile_id)id, st, &ic, lbl, sizeof(lbl), &act);
                    int hot = (s_shade_hot == (int8_t)(64 + id));
                    gfx_fill_rect(ctx, tx, ty, SHADE_TILE_W, 32,
                                  hot ? GFX_RGB(0x28, 0x28, 0x28) : GFX_RGB(0x12, 0x12, 0x14));
                    gfx_rect_outline(ctx, tx, ty, SHADE_TILE_W, 32, hot ? t->accent : t->divider);
                    gfx_draw_text(ctx, (int16_t)(tx + 8), (int16_t)(ty + 9), &g_font_ui_sm,
                                  "+", t->accent);
                    gfx_draw_text_clipped(ctx, (int16_t)(tx + 20), (int16_t)(ty + 9),
                                          SHADE_TILE_W - 24, &g_font_ui_sm, lbl, t->text_pri);
                }
                av_idx++;
            }
        }
    }

    gfx_set_clip(ctx, 0, UI_STATUSBAR_H, UI_W, shade_y1);

    if (s_qs_edit) {
        gfx_fill_rect(ctx, 4, (int16_t)(base_y + 244), UI_W - 8, 36, GFX_RGB(0x10, 0x10, 0x12));
        if (s_qs_sel >= 0 && (uint8_t)s_qs_sel < s_qs_count) {
            ui_kit_draw_key(ctx, 8,  (int16_t)(base_y + 248), 70, 28, "< MOVE",
                            GFX_RGB(0x1E, 0x1E, 0x22), t->text_pri, 0);
            ui_kit_draw_key(ctx, 84, (int16_t)(base_y + 248), 70, 28, "MOVE >",
                            GFX_RGB(0x1E, 0x1E, 0x22), t->text_pri, 0);
            ui_kit_draw_key(ctx, 160, (int16_t)(base_y + 248), 72, 28, "REMOVE",
                            GFX_RGB(0x40, 0x16, 0x16), GFX_RGB(0xFF, 0xAA, 0xAA), 0);
        } else {
            ui_draw_centered_text(ctx, UI_W / 2, (int16_t)(base_y + 256), &g_font_ui_sm,
                                  "Drag or tap two tiles to swap order",
                                  t->text_sec, GFX_RGB(0, 0, 0));
        }
        return;
    }

    if (translucent) {
        gfx_fill_rect_a4(ctx, 4, (int16_t)(base_y + 244), UI_W - 8, 36,
                         GFX_RGB(0x10, 0x10, 0x10), 11U);
    } else {
        gfx_fill_rect(ctx, 4, (int16_t)(base_y + 244), UI_W - 8, 36, GFX_RGB(0x10, 0x10, 0x10));
    }
    gfx_draw_text(ctx, 12, (int16_t)(base_y + 246), &g_font_ui_sm, "BRIGHTNESS",
                  GFX_RGB(0x9E, 0x9E, 0x9E));
    ui_draw_slider_bar(ctx, SHADE_SLIDER_X0, (int16_t)(base_y + SHADE_SLIDER_Y),
                       SHADE_SLIDER_W, ui_get_backlight());
}

void ui_shade_render(struct gfx_ctx *ctx, int translucent) {
    if (s_shade_y <= 0) {
        return;
    }
    qs_ensure_init();
    const struct ui_theme *t = ui_theme_cur();
    int16_t y0 = UI_STATUSBAR_H;
    int16_t y1 = (int16_t)(y0 + s_shade_y);
    if (y1 > UI_H) {
        y1 = UI_H;
    }
    int16_t oy = (int16_t)(s_shade_y - SHADE_MAX_Y);
    int16_t base_y = (int16_t)(y0 + oy);

    gfx_set_clip(ctx, 0, y0, UI_W, y1);
    if (translucent) {
        gfx_fill_rect_a4(ctx, 0, y0, UI_W, (int16_t)(y1 - y0), GFX_RGB(0x00, 0x00, 0x00), 10U);
    } else {
        gfx_fill_rect(ctx, 0, y0, UI_W, (int16_t)(y1 - y0), GFX_RGB(0x00, 0x00, 0x00));
    }

    uint32_t hh = 0U, mm = 0U, ss = 0U;
    ui_srv_get_hms(&hh, &mm, &ss, NULL);
    struct ui_sys_stats st;
    ui_srv_get_stats(&st);

    if (s_shade_page == 1U && s_qs_edit) {
        gfx_draw_text(ctx, 10, (int16_t)(base_y + 12), &g_font_ui_md, "EDIT TILES", t->accent);
        ui_kit_draw_key(ctx, 114, (int16_t)(base_y + 6), 52, 26, "RESET",
                        GFX_RGB(0x20, 0x20, 0x22), t->text_sec, 0);
        ui_kit_draw_key(ctx, 170, (int16_t)(base_y + 6), 64, 26, "DONE",
                        t->accent_dark, GFX_RGB(0xFF, 0xFF, 0xFF), 0);
    } else {
        char tbuf[8];
        size_t pos = 0U;
        ui_fmt_2d(tbuf, sizeof(tbuf), &pos, hh);
        ui_fmt_ch(tbuf, sizeof(tbuf), &pos, ':');
        ui_fmt_2d(tbuf, sizeof(tbuf), &pos, mm);
        gfx_draw_text(ctx, 10, (int16_t)(base_y + 7), &g_font_ui_xl, tbuf,
                      GFX_RGB(0xFF, 0xFF, 0xFF));

        int16_t cw = gfx_measure_text(&g_font_ui_xl, tbuf);
        int16_t sx = (int16_t)(18 + cw);
        char bat_hdr[24];
        pos = 0U;
        if (st.charging) {
            ui_fmt_str(bat_hdr, sizeof(bat_hdr), &pos, "CHG");
            if (st.battery_valid) {
                ui_fmt_ch(bat_hdr, sizeof(bat_hdr), &pos, ' ');
                ui_fmt_u32(bat_hdr, sizeof(bat_hdr), &pos, st.battery_pct);
                ui_fmt_ch(bat_hdr, sizeof(bat_hdr), &pos, '%');
            }
        } else if (st.charge_full) {
            ui_fmt_str(bat_hdr, sizeof(bat_hdr), &pos, "FULL");
            if (st.battery_valid) {
                ui_fmt_ch(bat_hdr, sizeof(bat_hdr), &pos, ' ');
                ui_fmt_u32(bat_hdr, sizeof(bat_hdr), &pos, st.battery_pct);
                ui_fmt_ch(bat_hdr, sizeof(bat_hdr), &pos, '%');
            }
        } else if (st.battery_valid) {
            ui_fmt_str(bat_hdr, sizeof(bat_hdr), &pos, "BAT ");
            ui_fmt_u32(bat_hdr, sizeof(bat_hdr), &pos, st.battery_pct);
            ui_fmt_ch(bat_hdr, sizeof(bat_hdr), &pos, '%');
        } else {
            ui_fmt_str(bat_hdr, sizeof(bat_hdr), &pos,
                       st.battery_ok ? "BAT --%" : "NO BAT");
        }
        int16_t hdr_lim = (int16_t)(143 - sx);
        if (hdr_lim < 16) {
            hdr_lim = 16;
        }
        gfx_draw_text_clipped(ctx, sx, (int16_t)(base_y + 8), hdr_lim, &g_font_ui_sm,
                              bat_hdr, GFX_RGB(0xCC, 0xCC, 0xCC));

        gfx_draw_text_clipped(ctx, sx, (int16_t)(base_y + 20), hdr_lim, &g_font_ui_sm,
                              (s_shade_page == 0U) ? "NOTIFS" : "TILES",
                              GFX_RGB(0x88, 0x88, 0x88));

        if (s_shade_page == 0U) {
            uint32_t cnt = ui_notify_list(s_nlist, UI_NOTIF_MAX);
            if (cnt > 0U) {
                ui_kit_draw_key(ctx, 146, (int16_t)(base_y + 8), 48, 22, "CLEAR",
                                GFX_RGB(0x20, 0x20, 0x24), t->text_pri, 0);
            }
        } else {
            ui_kit_draw_key(ctx, 152, (int16_t)(base_y + 8), 44, 22, "EDIT",
                            GFX_RGB(0x1C, 0x20, 0x24), t->accent, 0);
        }

        gfx_blit_a4(ctx, 208, (int16_t)(base_y + 9), &g_ic_notify_qs,
                    (s_shade_page == 1U) ? t->accent : GFX_RGB(0xEE, 0xEE, 0xEE));
    }

    gfx_fill_rect(ctx, 0, (int16_t)(base_y + SHADE_HDR_H), UI_W, 1,
                  GFX_RGB(0x1C, 0x1C, 0x1C));

    if (s_shade_page == 0U) {
        render_notifications(ctx, base_y, translucent);
    } else {
        render_quick_settings(ctx, base_y, &st, translucent);
    }

    gfx_set_clip(ctx, 0, UI_STATUSBAR_H, UI_W, UI_H);

    if (translucent) {
        gfx_fill_rect_a4(ctx, 0, (int16_t)(y1 - 14), UI_W, 13, GFX_RGB(0x0A, 0x0A, 0x0A), 12U);
    } else {
        gfx_fill_rect(ctx, 0, (int16_t)(y1 - 14), UI_W, 13, GFX_RGB(0x0A, 0x0A, 0x0A));
    }
    gfx_fill_rect(ctx, 96, (int16_t)(y1 - 8), 48, 2, t->accent);
    gfx_fill_rect(ctx, 0, (int16_t)(y1 - 1), UI_W, 1, t->accent);
}
