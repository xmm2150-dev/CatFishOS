/*
 * ui_host.h - Privileged SVC32 host & syscall backend for the USR32 CM13 UI.
 */
#ifndef CATFISHOS_UI_HOST_H
#define CATFISHOS_UI_HOST_H

#include "ipc.h"

#include <stdint.h>

int  ui_host_init(void);
int  ui_host_restart(void);
void ui_host_set_enabled(int on);
int  ui_host_is_active(void);
void ui_host_set_theme(uint32_t theme);
uint32_t ui_host_get_theme(void);
void ui_host_on_user_fault(uint32_t tid);

void ui_host_handle_input(const struct ipc_msg *msg);
void ui_host_on_pm_dim(uint8_t *out_bl_pct);
void ui_host_on_pm_undim(uint8_t *out_bl_pct);
void ui_host_on_pm_sleep(void);
void ui_host_on_pm_wake(uint8_t *out_bl_pct);

/* Syscall handlers (called from syscall.c under SVC32). */
int ui_host_sys_get_fb(uint32_t out_ptr);
int ui_host_sys_present(uint32_t y0, uint32_t y1);
int ui_host_sys_set_bl(uint32_t pct);
int ui_host_sys_ctl(uint32_t cmd, uint32_t buf_ptr, uint32_t len);

#endif /* CATFISHOS_UI_HOST_H */
