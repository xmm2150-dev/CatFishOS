/*
 * app_settings_priv.h - Internal shared interfaces for Settings sub-modules.
 *
 * Keeps app_settings.c and app_settings_wifi.c cohesive while preserving the
 * strict app-layer rule (ui_kit.h / ui_srv_* only, no ui_priv.h or drivers).
 */
#ifndef CATFISHOS_APP_SETTINGS_PRIV_H
#define CATFISHOS_APP_SETTINGS_PRIV_H

#include "ui_kit.h"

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

/* Shared navigation helpers provided by app_settings.c */
enum settings_page settings_current_page(void);
void               settings_open_page(enum settings_page p, int animate);
void               settings_sync_list_rows(uint16_t count);

/* Wi-Fi sub-module (app_settings_wifi.c) */
void     settings_wifi_on_reset(void);
void     settings_wifi_reset_modal(void);
int      settings_wifi_in_pw_mode(void);
uint16_t settings_wifi_row_count(enum settings_page p);
void     settings_wifi_on_enter(void);
void     settings_wifi_on_open_page(enum settings_page p);
void     settings_wifi_on_open_post_list(enum settings_page p);
void     settings_wifi_on_tick_1s(enum settings_page p);
void     settings_wifi_on_act(enum settings_page p);
int      settings_wifi_on_back(enum settings_page p);
int      settings_wifi_on_input(enum settings_page p, const struct ipc_msg *msg);
int      settings_wifi_on_row_tap(enum settings_page p, int row);
void     settings_wifi_render_main_sub(char *sub, size_t cap);
void     settings_wifi_render_page(enum settings_page p, struct gfx_ctx *ctx,
                                   int16_t ox, const struct ui_list_state *list);

#endif /* CATFISHOS_APP_SETTINGS_PRIV_H */
