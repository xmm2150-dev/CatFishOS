/*
 * usrtest.c - Unprivileged USR32 verification tasks (placed in .user.text/.user.rodata)
 * and kernel-side runner invoked by shell `usrtest`.
 */

#include "usrtest.h"
#include "cred.h"
#include "ipc.h"
#include "log.h"
#include "mm.h"
#include "mmu.h"
#include "syscall.h"
#include "thread.h"

#include <stddef.h>

#define USER_TEXT __attribute__((section(".user.text"), noinline))
#define USER_RO   __attribute__((section(".user.rodata")))

#ifndef CATFISHOS_HOST_TEST
static const char s_usr_tag[] USER_RO = "ut_ok";

static USER_TEXT void user_zero_msg(struct ipc_msg *m) {
    m->type = 0U;
    m->src = IPC_PORT_NONE;
    m->dst = IPC_PORT_NONE;
    m->seq = 0U;
    m->flags = 0U;
    for (uint32_t i = 0U; i < IPC_MSG_ARGS; i++) {
        m->arg[i] = 0U;
    }
}

static USER_TEXT void ut_ipc_entry(void *arg) {
    ipc_port_t reply_port = (ipc_port_t)(uintptr_t)arg;
    struct cred c;
    c.uid = 0U;
    c.gid = 0U;
    c.caps = 0U;
    if (usys_getcred(&c) != 0 || c.uid != 1000U || c.gid != 1000U ||
        c.caps != CAP_LOG_WRITE) {
        usys_exit(-1);
    }

    struct ipc_msg msg;
    user_zero_msg(&msg);
    msg.type = IPC_MSG_USER_BASE;
    if (usys_ipc_send(IPC_PORT_KERNEL, &msg) != IPC_ERR_PERM) {
        usys_exit(-2);
    }
    if (usys_log_write((const char *)(uintptr_t)0x60000000U, 4U) != SYSCALL_EFAULT) {
        usys_exit(-3);
    }

    ipc_port_t dyn_port = IPC_PORT_NONE;
    if (usys_ipc_alloc(s_usr_tag, 5U, &dyn_port) != IPC_OK ||
        dyn_port < IPC_PORT_DYN_BASE) {
        usys_exit(-4);
    }
    (void)usys_ipc_free(dyn_port);

    user_zero_msg(&msg);
    msg.type = IPC_MSG_USER_BASE + 1U;
    msg.arg[0] = usys_getpid();
    msg.arg[1] = c.uid;
    msg.arg[2] = c.caps;
    if (usys_ipc_send(reply_port, &msg) != IPC_OK) {
        usys_exit(-5);
    }

    if (usys_drop_caps(0U) != 0 ||
        usys_log_write(s_usr_tag, 5U) != SYSCALL_EPERM) {
        usys_exit(-6);
    }
    usys_exit(77);
}

static USER_TEXT void ut_fault_mmio_entry(void *arg) {
    (void)arg;
    volatile uint32_t *mmio = (volatile uint32_t *)(uintptr_t)0xE0400000U;
    uint32_t v = *mmio;
    usys_exit((int32_t)v);
}

static USER_TEXT void ut_fault_kern_entry(void *arg) {
    (void)arg;
    volatile uint32_t *kern = (volatile uint32_t *)(uintptr_t)0x60000000U;
    uint32_t v = *kern;
    usys_exit((int32_t)v);
}

static USER_TEXT void ut_fault_guard_entry(void *arg) {
    (void)arg;
    volatile uint32_t *guard = (volatile uint32_t *)(uintptr_t)(MMU_USER_STACK_GUARD_VA + 0x800U);
    *guard = 0xDEADU;
    usys_exit(0);
}

static USER_TEXT void ut_iso_entry(void *arg) {
    uint32_t tag = (uint32_t)(uintptr_t)arg;
    volatile uint32_t *priv = (volatile uint32_t *)(uintptr_t)MMU_USER_DATA_VA;
    uint32_t magic = (tag == 1U) ? 0xAAAA1111U : 0xBBBB2222U;
    *priv = magic;
    usys_sleep_ms(30U);
    if (*priv != magic) {
        usys_exit(-10);
    }
    usys_exit((tag == 1U) ? 11 : 22);
}

static int run_fault_probe(const char *name, thread_fn_t fn, uint32_t uid) {
    thread_id_t tid = THREAD_INVALID_ID;
    if (thread_create_user(name, fn, NULL, THREAD_PRIO_HIGH, uid, uid, 0U, &tid) != 0) {
        return -1;
    }
    int32_t code = 0;
    if (thread_join(tid, &code, 1000U) != 0) {
        return -1;
    }
    return (int)code;
}
#endif

int usrtest_run(void) {
#ifdef CATFISHOS_HOST_TEST
    return 0;
#else
    uint32_t allocs_before = mm_alloc_count();
    ipc_port_t reply_port = IPC_PORT_NONE;
    if (ipc_port_alloc("usrtest", &reply_port) != IPC_OK) {
        klogf("[SHELL] usrtest: ipc_port_alloc failed\n");
        return -1;
    }

    thread_id_t tid_ipc = THREAD_INVALID_ID;
    int32_t code_ipc = -999;
    struct ipc_msg rx;
    mm_zero(&rx, sizeof(rx));
    int rx_ok = 0;
    if (thread_create_user("ut_ipc", ut_ipc_entry, (void *)(uintptr_t)reply_port,
                           THREAD_PRIO_HIGH, 1000U, 1000U, CAP_LOG_WRITE,
                           &tid_ipc) == 0 &&
        thread_join(tid_ipc, &code_ipc, 1000U) == 0) {
        rx_ok = (ipc_try_recv(reply_port, &rx) == IPC_OK &&
                 rx.type == IPC_MSG_USER_BASE + 1U &&
                 rx.arg[0] == tid_ipc &&
                 rx.arg[1] == 1000U &&
                 rx.arg[2] == CAP_LOG_WRITE) ? 1 : 0;
    }
    (void)ipc_port_free(reply_port);

    int code_mmio = run_fault_probe("ut_mmio", ut_fault_mmio_entry, 1001U);
    int code_kern = run_fault_probe("ut_kern", ut_fault_kern_entry, 1002U);
    int code_guard = run_fault_probe("ut_guard", ut_fault_guard_entry, 1003U);

    thread_id_t tid_a = THREAD_INVALID_ID, tid_b = THREAD_INVALID_ID;
    int32_t code_a = -999, code_b = -999;
    if (thread_create_user("ut_isoA", ut_iso_entry, (void *)(uintptr_t)1U,
                           THREAD_PRIO_HIGH, 1004U, 1004U, 0U, &tid_a) == 0 &&
        thread_create_user("ut_isoB", ut_iso_entry, (void *)(uintptr_t)2U,
                           THREAD_PRIO_HIGH, 1005U, 1005U, 0U, &tid_b) == 0) {
        (void)thread_join(tid_a, &code_a, 1000U);
        (void)thread_join(tid_b, &code_b, 1000U);
    }

    (void)thread_reap();
    uint32_t allocs_after = mm_alloc_count();
    klogf("[SHELL] usrtest: ipc=%d rx=%d mmio=%d kern=%d guard=%d iso=(%d,%d) allocs=%u->%u\n",
          (int)code_ipc, rx_ok, code_mmio, code_kern, code_guard,
          (int)code_a, (int)code_b,
          (unsigned)allocs_before, (unsigned)allocs_after);

    return (code_ipc == 77 && rx_ok == 1 &&
            code_mmio == -11 && code_kern == -11 && code_guard == -11 &&
            code_a == 11 && code_b == 22 &&
            allocs_before == allocs_after) ? 0 : -1;
#endif
}
