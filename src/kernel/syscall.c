/*
 * syscall.c - SWI syscall dispatch, user pointer checks, and USR32 fault containment.
 */

#include "syscall.h"
#include "icu.h"
#include "ipc.h"
#include "log.h"
#include "mm.h"
#include "mmu.h"
#include "thread.h"
#include "time.h"
#include "ui_host.h"

#include <stddef.h>

#define SYSCALL_LOG_MAX      128U
#define SYSCALL_IPC_NAME_MAX 16U

int copy_from_user(void *dst, const void *user_src, uint32_t len) {
    if (dst == NULL ||
        mmu_validate_user_range_as(thread_current_user_as(), user_src, len, 0) != 0) {
        return SYSCALL_EFAULT;
    }
    mm_copy(dst, user_src, len);
    return SYSCALL_OK;
}

int copy_to_user(void *user_dst, const void *src, uint32_t len) {
    if (src == NULL ||
        mmu_validate_user_range_as(thread_current_user_as(), user_dst, len, 1) != 0) {
        return SYSCALL_EFAULT;
    }
    mm_copy(user_dst, src, len);
    return SYSCALL_OK;
}

static int sys_log_write(uint32_t ptr, uint32_t len) {
    if (!cred_has(thread_current_cred(), CAP_LOG_WRITE)) {
        return SYSCALL_EPERM;
    }
    if (len == 0U || len > SYSCALL_LOG_MAX) {
        return SYSCALL_EINVAL;
    }
    char buf[SYSCALL_LOG_MAX + 1U];
    if (copy_from_user(buf, (const void *)(uintptr_t)ptr, len) != SYSCALL_OK) {
        return SYSCALL_EFAULT;
    }
    buf[len] = '\0';
    klogf("%s", buf);
    return (int)len;
}

static int sys_ipc_alloc(uint32_t name_ptr, uint32_t name_len, uint32_t out_ptr) {
    char name[SYSCALL_IPC_NAME_MAX];
    mm_zero(name, sizeof(name));
    if (name_len > 0U) {
        uint32_t n = (name_len < sizeof(name) - 1U) ? name_len : (sizeof(name) - 1U);
        if (copy_from_user(name, (const void *)(uintptr_t)name_ptr, n) != SYSCALL_OK) {
            return SYSCALL_EFAULT;
        }
    }
    ipc_port_t port = IPC_PORT_NONE;
    int rc = ipc_port_alloc(name, &port);
    if (rc != IPC_OK) {
        return rc;
    }
    if (copy_to_user((void *)(uintptr_t)out_ptr, &port, sizeof(port)) != SYSCALL_OK) {
        (void)ipc_port_free(port);
        return SYSCALL_EFAULT;
    }
    return IPC_OK;
}

static int sys_ipc_send(uint32_t dst_port, uint32_t msg_ptr) {
    if (dst_port >= IPC_MAX_PORTS) {
        return SYSCALL_EINVAL;
    }
    struct ipc_msg kmsg;
    if (copy_from_user(&kmsg, (const void *)(uintptr_t)msg_ptr, sizeof(kmsg)) != SYSCALL_OK) {
        return SYSCALL_EFAULT;
    }
    /* Prevent user tasks from spoofing another task's or system's source port. */
    if (kmsg.src != IPC_PORT_NONE &&
        !ipc_port_is_owner(kmsg.src, thread_current_id())) {
        kmsg.src = IPC_PORT_NONE;
    }
    kmsg.flags &= ~(IPC_FLAG_FROM_ISR | IPC_FLAG_REPLY | IPC_FLAG_EXPECT_REPLY);
    return ipc_send((ipc_port_t)dst_port, &kmsg);
}

static int sys_ipc_recv(uint32_t port, uint32_t out_ptr, uint32_t timeout_ms) {
    if (port >= IPC_MAX_PORTS) {
        return SYSCALL_EINVAL;
    }
    if (mmu_validate_user_range_as(thread_current_user_as(),
                                   (void *)(uintptr_t)out_ptr,
                                   sizeof(struct ipc_msg), 1) != 0) {
        return SYSCALL_EFAULT;
    }
    struct ipc_msg kmsg;
    int rc = ipc_recv((ipc_port_t)port, &kmsg, timeout_ms);
    if (rc != IPC_OK) {
        return rc;
    }
    if (copy_to_user((void *)(uintptr_t)out_ptr, &kmsg, sizeof(kmsg)) != SYSCALL_OK) {
        return SYSCALL_EFAULT;
    }
    return IPC_OK;
}

void syscall_trap(uint32_t *frame) {
    if (frame == NULL || (frame[0] & 0x1FU) != 0x10U) {
        return;
    }
    /* Unified 18-word frame: [3]=r0, [4]=r1, [5]=r2, [6]=r3, [10]=r7. */
    uint32_t nr = frame[10];
    uint32_t a0 = frame[3];
    uint32_t a1 = frame[4];
    uint32_t a2 = frame[5];
    int32_t ret = SYSCALL_ENOSYS;
    thread_syscall_enter();

    switch (nr) {
    case SYS_EXIT:
        thread_exit((int32_t)a0);
    case SYS_YIELD:
        thread_yield();
        ret = SYSCALL_OK;
        break;
    case SYS_SLEEP_MS:
        thread_sleep_ms(a0);
        ret = SYSCALL_OK;
        break;
    case SYS_GETPID:
        ret = (int32_t)thread_current_id();
        break;
    case SYS_GETCRED: {
        const struct cred *c = thread_current_cred();
        ret = (c != NULL) ? copy_to_user((void *)(uintptr_t)a0, c, sizeof(*c))
                          : SYSCALL_EINVAL;
        break;
    }
    case SYS_DROP_CAPS:
        ret = (thread_drop_caps(a0) == 0) ? SYSCALL_OK : SYSCALL_EINVAL;
        break;
    case SYS_LOG_WRITE:
        ret = sys_log_write(a0, a1);
        break;
    case SYS_IPC_ALLOC:
        ret = sys_ipc_alloc(a0, a1, a2);
        break;
    case SYS_IPC_FREE:
        ret = (a0 < IPC_MAX_PORTS) ? ipc_port_free((ipc_port_t)a0) : SYSCALL_EINVAL;
        break;
    case SYS_IPC_SEND:
        ret = sys_ipc_send(a0, a1);
        break;
    case SYS_IPC_RECV:
        ret = sys_ipc_recv(a0, a1, a2);
        break;
    case SYS_TIME_MS:
        ret = (int32_t)uptime_ms();
        break;
    case SYS_LCD_GET_FB:
        ret = ui_host_sys_get_fb(a0);
        break;
    case SYS_LCD_PRESENT:
        ret = ui_host_sys_present(a0, a1);
        break;
    case SYS_LCD_SET_BL:
        ret = ui_host_sys_set_bl(a0);
        break;
    case SYS_UI_CTL:
        ret = ui_host_sys_ctl(a0, a1, a2);
        break;
    default:
        ret = SYSCALL_ENOSYS;
        break;
    }

    frame[3] = (uint32_t)ret;
    thread_syscall_exit();
}

static void __attribute__((noreturn)) on_user_fault(const struct icu_fault_ctx *ctx) {
    mmu_switch_as(0U);
    thread_id_t tid = thread_current_id();
    ui_host_on_user_fault(tid);
    if (ctx != NULL) {
        klog_err("[EXC] user fault tid=%u kind=%u lr=%x far=%x dfsr=%x ifsr=%x\n",
                 (unsigned)tid, (unsigned)ctx->kind,
                 (unsigned)ctx->lr, (unsigned)ctx->far,
                 (unsigned)ctx->dfsr, (unsigned)ctx->ifsr);
    }
    thread_kill_current_user();
}

void syscall_init(void) {
    icu_set_usr_fault_handler(on_user_fault, thread_current_kstack_top);
}
