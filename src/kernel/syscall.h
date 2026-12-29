/*
 * syscall.h - ARM EABI SWI syscall interface between USR32 and SVC32 kernel.
 */
#ifndef CATFISHOS_SYSCALL_H
#define CATFISHOS_SYSCALL_H

#include "cred.h"
#include "ipc.h"

#include <stdint.h>

#define SYS_EXIT        0U
#define SYS_YIELD       1U
#define SYS_SLEEP_MS    2U
#define SYS_GETPID      3U
#define SYS_GETCRED     4U
#define SYS_DROP_CAPS   5U
#define SYS_LOG_WRITE   6U
#define SYS_IPC_ALLOC   7U
#define SYS_IPC_FREE    8U
#define SYS_IPC_SEND    9U
#define SYS_IPC_RECV    10U
#define SYS_TIME_MS     11U
#define SYS_LCD_GET_FB  12U
#define SYS_LCD_PRESENT 13U
#define SYS_LCD_SET_BL  14U
#define SYS_UI_CTL      15U

#define SYSCALL_OK      0
#define SYSCALL_EPERM   (-1)
#define SYSCALL_EFAULT  (-2)
#define SYSCALL_EINVAL  (-3)
#define SYSCALL_ENOSYS  (-4)

/* Register USR32 abort handler with ICU and expose kernel trap entrypoint. */
void syscall_init(void);
void syscall_trap(uint32_t *frame);

/* Kernel-side validated copy helpers (accessible from unit tests too). */
int copy_from_user(void *dst, const void *user_src, uint32_t len);
int copy_to_user(void *user_dst, const void *src, uint32_t len);

#ifndef CATFISHOS_HOST_TEST
static inline __attribute__((always_inline)) int32_t usys_call4(
        uint32_t nr, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3) {
    register uint32_t r0 __asm__("r0") = a0;
    register uint32_t r1 __asm__("r1") = a1;
    register uint32_t r2 __asm__("r2") = a2;
    register uint32_t r3 __asm__("r3") = a3;
    register uint32_t r7 __asm__("r7") = nr;
    __asm__ volatile ("swi #0"
                      : "+r" (r0)
                      : "r" (r1), "r" (r2), "r" (r3), "r" (r7)
                      : "memory", "cc");
    return (int32_t)r0;
}

static inline __attribute__((always_inline, noreturn)) void usys_exit(int32_t code) {
    (void)usys_call4(SYS_EXIT, (uint32_t)code, 0U, 0U, 0U);
    for (;;) {
    }
}

static inline __attribute__((always_inline)) void usys_yield(void) {
    (void)usys_call4(SYS_YIELD, 0U, 0U, 0U, 0U);
}

static inline __attribute__((always_inline)) int32_t usys_sleep_ms(uint32_t ms) {
    return usys_call4(SYS_SLEEP_MS, ms, 0U, 0U, 0U);
}

static inline __attribute__((always_inline)) uint32_t usys_getpid(void) {
    return (uint32_t)usys_call4(SYS_GETPID, 0U, 0U, 0U, 0U);
}

static inline __attribute__((always_inline)) int32_t usys_getcred(struct cred *out) {
    return usys_call4(SYS_GETCRED, (uint32_t)(uintptr_t)out, 0U, 0U, 0U);
}

static inline __attribute__((always_inline)) int32_t usys_drop_caps(uint32_t keep_mask) {
    return usys_call4(SYS_DROP_CAPS, keep_mask, 0U, 0U, 0U);
}

static inline __attribute__((always_inline)) int32_t usys_log_write(
        const char *buf, uint32_t len) {
    return usys_call4(SYS_LOG_WRITE, (uint32_t)(uintptr_t)buf, len, 0U, 0U);
}

static inline __attribute__((always_inline)) int32_t usys_ipc_alloc(
        const char *name, uint32_t name_len, ipc_port_t *out_port) {
    return usys_call4(SYS_IPC_ALLOC, (uint32_t)(uintptr_t)name, name_len,
                      (uint32_t)(uintptr_t)out_port, 0U);
}

static inline __attribute__((always_inline)) int32_t usys_ipc_free(ipc_port_t port) {
    return usys_call4(SYS_IPC_FREE, (uint32_t)port, 0U, 0U, 0U);
}

static inline __attribute__((always_inline)) int32_t usys_ipc_send(
        ipc_port_t dst, const struct ipc_msg *msg) {
    return usys_call4(SYS_IPC_SEND, (uint32_t)dst, (uint32_t)(uintptr_t)msg, 0U, 0U);
}

static inline __attribute__((always_inline)) int32_t usys_ipc_recv(
        ipc_port_t port, struct ipc_msg *out_msg, uint32_t timeout_ms) {
    return usys_call4(SYS_IPC_RECV, (uint32_t)port, (uint32_t)(uintptr_t)out_msg,
                      timeout_ms, 0U);
}

static inline __attribute__((always_inline)) uint32_t usys_time_ms(void) {
    return (uint32_t)usys_call4(SYS_TIME_MS, 0U, 0U, 0U, 0U);
}

static inline __attribute__((always_inline)) int32_t usys_lcd_get_fb(void *out_info) {
    return usys_call4(SYS_LCD_GET_FB, (uint32_t)(uintptr_t)out_info, 0U, 0U, 0U);
}

static inline __attribute__((always_inline)) int32_t usys_lcd_present(
        uint32_t y0, uint32_t y1) {
    return usys_call4(SYS_LCD_PRESENT, y0, y1, 0U, 0U);
}

static inline __attribute__((always_inline)) int32_t usys_lcd_set_bl(uint32_t pct) {
    return usys_call4(SYS_LCD_SET_BL, pct, 0U, 0U, 0U);
}

static inline __attribute__((always_inline)) int32_t usys_ui_ctl(
        uint32_t cmd, void *buf, uint32_t len) {
    return usys_call4(SYS_UI_CTL, cmd, (uint32_t)(uintptr_t)buf, len, 0U);
}
#endif

#endif /* CATFISHOS_SYSCALL_H */
