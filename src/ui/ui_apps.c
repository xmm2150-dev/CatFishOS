/*
 * ui_apps.c - CatFishOS manifest-driven application registry.
 */

#include "ui_priv.h"

#include <stddef.h>

struct app_reg_entry {
    const struct ui_app_manifest *manifest;
    enum ui_screen                screen;
};

static const struct app_reg_entry s_app_reg[] = {
    { &g_app_settings, UI_SCR_SETTINGS },
    { &g_app_clock,    UI_SCR_CLOCK },
    { &g_app_sysmon,   UI_SCR_SYSMON },
    { &g_app_console,  UI_SCR_CONSOLE },
    { &g_app_calc,     UI_SCR_CALC },
    { &g_app_touch,    UI_SCR_TOUCH },
};

#define APP_REG_COUNT ((uint32_t)(sizeof(s_app_reg) / sizeof(s_app_reg[0])))

static int id_eq(const char *a, const char *b) {
    if (a == NULL || b == NULL) {
        return 0;
    }
    while (*a != '\0' && *b != '\0') {
        if (*a != *b) {
            return 0;
        }
        a++;
        b++;
    }
    return (*a == '\0' && *b == '\0') ? 1 : 0;
}

uint32_t ui_app_count(void) {
    return APP_REG_COUNT;
}

const struct ui_app_manifest *ui_app_manifest_at(uint32_t idx) {
    if (idx >= APP_REG_COUNT) {
        return NULL;
    }
    return s_app_reg[idx].manifest;
}

const struct ui_app_manifest *ui_app_find_by_id(const char *id) {
    for (uint32_t i = 0U; i < APP_REG_COUNT; i++) {
        if (id_eq(s_app_reg[i].manifest->id, id)) {
            return s_app_reg[i].manifest;
        }
    }
    return NULL;
}

const struct ui_app_manifest *ui_app_for_screen(enum ui_screen scr) {
    for (uint32_t i = 0U; i < APP_REG_COUNT; i++) {
        if (s_app_reg[i].screen == scr) {
            return s_app_reg[i].manifest;
        }
    }
    return NULL;
}

enum ui_screen ui_app_screen(const struct ui_app_manifest *app) {
    if (app == NULL) {
        return UI_SCR_HOME;
    }
    for (uint32_t i = 0U; i < APP_REG_COUNT; i++) {
        if (s_app_reg[i].manifest == app) {
            return s_app_reg[i].screen;
        }
    }
    return UI_SCR_HOME;
}

const struct ui_app_manifest *ui_dock_manifest_at(uint32_t slot) {
    static const char *const s_dock_ids[5] = {
        "org.catfishos.sysmon",
        "org.catfishos.console",
        NULL, /* Center All-Apps drawer slot */
        "org.catfishos.calc",
        "org.catfishos.settings"
    };
    if (slot >= 5U || s_dock_ids[slot] == NULL) {
        return NULL;
    }
    return ui_app_find_by_id(s_dock_ids[slot]);
}

const struct ui_screen_ops *ui_get_screen_ops(enum ui_screen scr) {
    switch (scr) {
    case UI_SCR_HOME:      return &g_ui_scr_home;
    case UI_SCR_DRAWER:    return &g_ui_scr_drawer;
    case UI_SCR_RECENTS:   return &g_ui_scr_recents;
    case UI_SCR_LOCK:      return &g_ui_scr_lock;
    case UI_SCR_WALLPAPER: return &g_ui_scr_wallpaper;
    default: {
        const struct ui_app_manifest *m = ui_app_for_screen(scr);
        if (m != NULL && m->ops != NULL) {
            return m->ops;
        }
        return &g_ui_scr_home;
    }
    }
}
