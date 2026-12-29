/*
 * ui.h - CatFishOS Android 2.3 (Gingerbread) / 3.x (Holo Dark) UI compositor.
 *
 * Runs strictly event-driven in SVC32 over IPC_PORT_INPUT and a 1 s RTC timer,
 * maintaining 0 FPS on the DBI bus during static scenes.
 */
#ifndef CATFISHOS_UI_H
#define CATFISHOS_UI_H

#include "ipc.h"

#include <stdint.h>

enum ui_theme_id {
    UI_THEME_GINGERBREAD = 0, /* Android 2.3 dark slate + #99CC00 green accent */
    UI_THEME_HOLO        = 1, /* Android 3.x/4.x dark navy + #33B5E5 cyan accent */
    UI_THEME_COUNT       = 2
};

/* Initialize UI compositor on lcd_framebuffer(), render Home, and arm 1 s timer.
 * Returns 0 on success, -1 if LCD or framebuffer memory is unavailable. */
int ui_init(void);

/* Enable or disable UI rendering (ui_set_enabled(0) yields screen to fbcon). */
void ui_set_enabled(int on);
int ui_is_active(void);

/* Switch UI theme and redraw immediately when active. */
void ui_set_theme(enum ui_theme_id theme);
enum ui_theme_id ui_get_theme(void);

/* Handle input IPC events (KEY_*, TOUCH_*, TOUCHKEY_*). */
void ui_handle_input(const struct ipc_msg *msg);

/* Display power-state hooks invoked by kernel power management (pm.c). */
void ui_on_pm_dim(uint8_t *out_bl_pct);
void ui_on_pm_undim(uint8_t *out_bl_pct);
void ui_on_pm_sleep(void);
void ui_on_pm_wake(uint8_t *out_bl_pct);

#endif /* CATFISHOS_UI_H */
