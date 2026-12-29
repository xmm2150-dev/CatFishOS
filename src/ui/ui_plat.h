/*
 * ui_plat.h - Syscall platform shim for the USR32 CatFishOS UI.
 *
 * On ARM target every call goes through SWI (usys_*).
 * Under CATFISHOS_HOST_TEST the test harness supplies mocks.
 */
#ifndef CATFISHOS_UI_PLAT_H
#define CATFISHOS_UI_PLAT_H

#include "ipc.h"
#include "ui_abi.h"

#include <stddef.h>
#include <stdint.h>

#ifdef CATFISHOS_HOST_TEST
uint32_t ui_plat_time_ms(void);
int32_t  ui_plat_get_fb(struct ui_abi_fb_info *out);
int32_t  ui_plat_present(uint32_t y0, uint32_t y1);
int32_t  ui_plat_set_bl(uint32_t pct);
int32_t  ui_plat_ctl(uint32_t cmd, void *buf, uint32_t len);
int32_t  ui_plat_ipc_alloc(const char *name, uint32_t len, ipc_port_t *out);
int32_t  ui_plat_ipc_recv(ipc_port_t port, struct ipc_msg *out, uint32_t timeout_ms);
void     ui_plat_log(const char *s);
#else
#include "syscall.h"

static inline uint32_t ui_plat_time_ms(void) {
    return usys_time_ms();
}
static inline int32_t ui_plat_get_fb(struct ui_abi_fb_info *out) {
    return usys_lcd_get_fb(out);
}
static inline int32_t ui_plat_present(uint32_t y0, uint32_t y1) {
    return usys_lcd_present(y0, y1);
}
static inline int32_t ui_plat_set_bl(uint32_t pct) {
    return usys_lcd_set_bl(pct);
}
static inline int32_t ui_plat_ctl(uint32_t cmd, void *buf, uint32_t len) {
    return usys_ui_ctl(cmd, buf, len);
}
static inline int32_t ui_plat_ipc_alloc(const char *name, uint32_t len, ipc_port_t *out) {
    return usys_ipc_alloc(name, len, out);
}
static inline int32_t ui_plat_ipc_recv(ipc_port_t port, struct ipc_msg *out, uint32_t timeout_ms) {
    return usys_ipc_recv(port, out, timeout_ms);
}
static inline void ui_plat_log(const char *s) {
    if (s == NULL) {
        return;
    }
    uint32_t n = 0U;
    while (n < 120U && s[n] != '\0') {
        n++;
    }
    if (n > 0U) {
        (void)usys_log_write(s, n);
    }
}
#endif

#endif /* CATFISHOS_UI_PLAT_H */
