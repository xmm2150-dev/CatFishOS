/*
 * ui_host.h - SVC32 host managing the isolated USR32 UI display server.
 */
#ifndef CATFISHOS_UI_HOST_H
#define CATFISHOS_UI_HOST_H

#include "ipc.h"
#include "thread.h"
#include "ui.h"

#include <stdint.h>

/* Snapshot .user.data and spawn the isolated USR32 ui_srv thread. */
int ui_host_init(void);

/* Kill/reap any existing ui_srv, reset .user.data/.user.bss, and respawn. */
int ui_host_restart(void);

/* Called from syscall.c when a USR32 thread faults. */
void ui_host_on_user_fault(thread_id_t tid);

/* SYS_UI_CTL dispatcher invoked from syscall_trap(). */
int32_t ui_host_ctl(uint32_t op, uint32_t user_ptr, uint32_t user_len);

/* Forward input IPC events to ui_srv. */
void ui_host_handle_input(const struct ipc_msg *msg);

/* Control UI enable/disable and theme from kernel shell. */
void ui_host_set_enabled(int on);
int  ui_host_is_active(void);
void ui_host_set_theme(enum ui_theme_id theme);
enum ui_theme_id ui_host_get_theme(void);

/* Trigger an intentional USR32 fault inside ui_srv (shell: ui crash). */
int ui_host_crash_test(void);

/* Display power-state hooks invoked by kernel power management (pm.c). */
void ui_host_on_pm_dim(uint8_t *out_bl_pct);
void ui_host_on_pm_undim(uint8_t *out_bl_pct);
void ui_host_on_pm_sleep(void);
void ui_host_on_pm_wake(uint8_t *out_bl_pct);

#endif /* CATFISHOS_UI_HOST_H */
