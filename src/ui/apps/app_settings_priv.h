/*
 * app_settings_priv.h - Private handoff between Settings and Wi-Fi sub-page.
 */
#ifndef CATFISHOS_APP_SETTINGS_PRIV_H
#define CATFISHOS_APP_SETTINGS_PRIV_H

#include "ui_kit.h"

void settings_wifi_enter(void);
void settings_wifi_tick(void);
void settings_wifi_anim(uint32_t now_ms);
int  settings_wifi_back(void);
int  settings_wifi_is_modal(void);
void settings_wifi_draw_body(struct gfx_ctx *ctx, int16_t y0);
int  settings_wifi_touch(int ev, int16_t x, int16_t y, int16_t y0);
void settings_wifi_trigger_scan(void);
void settings_wifi_get_summary(char *out, uint32_t cap);

#endif /* CATFISHOS_APP_SETTINGS_PRIV_H */
