/*
 * ipc.c - CatFishOS microkernel IPC core (ports, rings, RPC, soft timers).
 */

#include "ipc.h"
#include "cred.h"
#include "irq.h"
#include "mm.h"
#include "mmio.h"
#include "thread.h"
#include "time.h"

#include <stddef.h>

#define IPC_PORT_NAME_LEN    16U
#define IPC_PUMP_BURST_LIMIT 64U

struct ipc_port_slot {
    uint8_t       in_use;
    uint8_t       bound;
    char          name[IPC_PORT_NAME_LEN];
    ipc_handler_t handler;
    void         *ctx;
    uint32_t      head;
    uint32_t      tail;
    uint32_t      dropped;
    thread_id_t   owner_tid;
    uint32_t      req_caps;
    struct ipc_msg ring[IPC_PORT_Q_LEN];
};

struct ipc_timer_slot {
    uint8_t    active;
    uint8_t    periodic;
    ipc_port_t dst;
    uint32_t   id;
    uint32_t   period_ticks;
    uint32_t   deadline;
    uint32_t   cookie;
};

static struct ipc_port_slot  s_ports[IPC_MAX_PORTS];
static struct ipc_timer_slot s_timers[IPC_MAX_TIMERS];
static struct ipc_stats      s_stats;

static uint32_t s_bound_mask;
static uint32_t s_ready_mask;
static uint32_t s_dispatching_mask;
static uint32_t s_next_seq;
static uint32_t s_next_timer_id;
static uint8_t  s_rr_cursor;
static int      s_initialized;

static volatile uint32_t s_isr_tick_now;
static volatile uint8_t  s_isr_tick_pending;

static ipc_idle_hook_t s_idle_hook;
static void           *s_idle_ctx;

static void copy_port_name(char *dst, const char *src) {
    if (src == NULL) {
        dst[0] = '\0';
        return;
    }
    uint32_t i = 0U;
    while (i + 1U < IPC_PORT_NAME_LEN && src[i] != '\0') {
        dst[i] = src[i];
        i++;
    }
    dst[i] = '\0';
}

static void init_well_known_port(ipc_port_t port, const char *name, uint32_t req_caps) {
    s_ports[port].in_use = 1U;
    s_ports[port].owner_tid = THREAD_MAIN_ID;
    s_ports[port].req_caps = req_caps;
    copy_port_name(s_ports[port].name, name);
}

void ipc_init(void) {
    uint32_t flags = irq_save();
    mm_zero(s_ports, sizeof(s_ports));
    mm_zero(s_timers, sizeof(s_timers));
    mm_zero(&s_stats, sizeof(s_stats));

    s_bound_mask = 0U;
    s_ready_mask = 0U;
    s_dispatching_mask = 0U;
    s_next_seq = 1U;
    s_next_timer_id = 1U;
    s_rr_cursor = 1U;
    s_isr_tick_now = 0U;
    s_isr_tick_pending = 0U;
    s_idle_hook = NULL;
    s_idle_ctx = NULL;

    init_well_known_port(IPC_PORT_KERNEL, "kernel", CAP_IPC_KERNEL);
    init_well_known_port(IPC_PORT_TIMER,  "timer",  CAP_IPC_KERNEL);
    init_well_known_port(IPC_PORT_USB,    "usb",    CAP_IPC_KERNEL);
    init_well_known_port(IPC_PORT_INPUT,  "input",  CAP_IPC_INPUT);
    init_well_known_port(IPC_PORT_SHELL,  "shell",  CAP_IPC_KERNEL);
    init_well_known_port(IPC_PORT_AUDIO,  "audio",  CAP_IPC_KERNEL);

    s_initialized = 1;
    irq_restore(flags);
}

static int ipc_caller_allowed(uint32_t req_caps) {
    if (req_caps == 0U) {
        return 1;
    }
    const struct cred *c = thread_current_cred();
    if (c == NULL) {
        return 0;
    }
    return cred_has(c, req_caps);
}

static int ipc_caller_owns(const struct ipc_port_slot *slot) {
    thread_id_t tid = thread_current_id();
    if (slot->owner_tid == THREAD_INVALID_ID) {
        return 0;
    }
    if (slot->owner_tid == tid) {
        return 1;
    }
    return ipc_caller_allowed(CAP_SYS_ADMIN);
}

int ipc_is_initialized(void) {
    return s_initialized;
}

static int port_valid_active(ipc_port_t port) {
    return (port >= 1U && port < IPC_MAX_PORTS && s_ports[port].in_use != 0U);
}

int ipc_port_alloc(const char *name, ipc_port_t *out_port) {
    if (out_port == NULL) {
        return IPC_ERR_ARG;
    }
    thread_id_t owner = thread_current_id();
    uint32_t flags = irq_save();
    for (uint32_t p = IPC_PORT_DYN_BASE; p < IPC_MAX_PORTS; p++) {
        if (s_ports[p].in_use == 0U) {
            mm_zero(&s_ports[p], sizeof(s_ports[p]));
            s_ports[p].in_use = 1U;
            s_ports[p].owner_tid = owner;
            copy_port_name(s_ports[p].name, name);
            *out_port = (ipc_port_t)p;
            irq_restore(flags);
            return IPC_OK;
        }
    }
    irq_restore(flags);
    return IPC_ERR_NO_PORT;
}

static void ipc_cancel_port_timers_locked(ipc_port_t port) {
    for (uint32_t i = 0U; i < IPC_MAX_TIMERS; i++) {
        if (s_timers[i].active != 0U && s_timers[i].dst == port) {
            mm_zero(&s_timers[i], sizeof(s_timers[i]));
        }
    }
}

int ipc_port_free(ipc_port_t port) {
    if (port < IPC_PORT_DYN_BASE || port >= IPC_MAX_PORTS) {
        return IPC_ERR_ARG;
    }
    uint32_t flags = irq_save();
    if (s_ports[port].in_use == 0U) {
        irq_restore(flags);
        return IPC_ERR_ARG;
    }
    if (!ipc_caller_owns(&s_ports[port])) {
        irq_restore(flags);
        return IPC_ERR_PERM;
    }
    ipc_cancel_port_timers_locked(port);
    s_bound_mask &= ~(1U << port);
    s_ready_mask &= ~(1U << port);
    mm_zero(&s_ports[port], sizeof(s_ports[port]));
    irq_restore(flags);
    sched_wake_ipc_port(port);
    return IPC_OK;
}

int ipc_port_bind(ipc_port_t port, ipc_handler_t handler, void *ctx) {
    if (handler == NULL) {
        return IPC_ERR_ARG;
    }
    if (port < IPC_PORT_DYN_BASE && !ipc_caller_allowed(CAP_IPC_BIND_SYS)) {
        return IPC_ERR_PERM;
    }
    uint32_t flags = irq_save();
    if (!port_valid_active(port)) {
        irq_restore(flags);
        return IPC_ERR_ARG;
    }
    if (!ipc_caller_owns(&s_ports[port])) {
        irq_restore(flags);
        return IPC_ERR_PERM;
    }
    s_ports[port].handler = handler;
    s_ports[port].ctx = ctx;
    s_ports[port].bound = 1U;
    s_bound_mask |= (1U << port);
    irq_restore(flags);
    return IPC_OK;
}

int ipc_port_unbind(ipc_port_t port) {
    if (port < IPC_PORT_DYN_BASE && !ipc_caller_allowed(CAP_IPC_BIND_SYS)) {
        return IPC_ERR_PERM;
    }
    uint32_t flags = irq_save();
    if (!port_valid_active(port)) {
        irq_restore(flags);
        return IPC_ERR_ARG;
    }
    if (!ipc_caller_owns(&s_ports[port])) {
        irq_restore(flags);
        return IPC_ERR_PERM;
    }
    s_ports[port].handler = NULL;
    s_ports[port].ctx = NULL;
    s_ports[port].bound = 0U;
    s_bound_mask &= ~(1U << port);
    irq_restore(flags);
    return IPC_OK;
}

static int ipc_enqueue_ex(ipc_port_t dst, const struct ipc_msg *msg,
                          uint32_t extra_flags, uint32_t *out_seq) {
    if (msg == NULL) {
        return IPC_ERR_ARG;
    }
    uint32_t flags = irq_save();
    if (!port_valid_active(dst)) {
        irq_restore(flags);
        return IPC_ERR_ARG;
    }
    struct ipc_port_slot *slot = &s_ports[dst];
    if ((extra_flags & IPC_FLAG_FROM_ISR) == 0U && !ipc_caller_allowed(slot->req_caps)) {
        irq_restore(flags);
        return IPC_ERR_PERM;
    }
    if ((slot->head - slot->tail) >= IPC_PORT_Q_LEN) {
        slot->dropped++;
        s_stats.dropped++;
        irq_restore(flags);
        return IPC_ERR_FULL;
    }

    struct ipc_msg *entry = &slot->ring[slot->head & (IPC_PORT_Q_LEN - 1U)];
    *entry = *msg;
    entry->dst = dst;
    entry->flags |= extra_flags;
    if ((entry->flags & IPC_FLAG_REPLY) == 0U || entry->seq == 0U) {
        entry->seq = s_next_seq++;
        if (s_next_seq == 0U) {
            s_next_seq = 1U;
        }
    }
    if (out_seq != NULL) {
        *out_seq = entry->seq;
    }
    slot->head++;
    s_ready_mask |= (1U << dst);
    s_stats.sent++;
    if ((extra_flags & IPC_FLAG_FROM_ISR) != 0U) {
        s_stats.isr_sent++;
    }
    uint8_t is_bound = slot->bound;
    irq_restore(flags);

    sched_wake_ipc_port(dst);
    if (is_bound != 0U) {
        sched_wake_thread(THREAD_MAIN_ID);
    }
    return IPC_OK;
}

static int ipc_enqueue(ipc_port_t dst, const struct ipc_msg *msg, uint32_t extra_flags) {
    return ipc_enqueue_ex(dst, msg, extra_flags, NULL);
}

int ipc_send(ipc_port_t dst, const struct ipc_msg *msg) {
    return ipc_enqueue(dst, msg, 0U);
}

int ipc_send_from_isr(ipc_port_t dst, const struct ipc_msg *msg) {
    return ipc_enqueue(dst, msg, IPC_FLAG_FROM_ISR);
}

int ipc_reply(const struct ipc_msg *req, const struct ipc_msg *reply) {
    if (req == NULL || reply == NULL || req->src == IPC_PORT_NONE) {
        return IPC_ERR_ARG;
    }
    struct ipc_msg out = *reply;
    out.src = req->dst;
    out.dst = req->src;
    out.seq = req->seq;
    out.flags |= IPC_FLAG_REPLY;
    return ipc_enqueue(req->src, &out, 0U);
}

static int ipc_try_recv_locked(ipc_port_t port, struct ipc_msg *out) {
    if (!port_valid_active(port)) {
        return IPC_ERR_ARG;
    }
    struct ipc_port_slot *slot = &s_ports[port];
    if (!ipc_caller_owns(slot)) {
        return IPC_ERR_PERM;
    }
    if (slot->head == slot->tail) {
        return IPC_ERR_EMPTY;
    }
    *out = slot->ring[slot->tail & (IPC_PORT_Q_LEN - 1U)];
    slot->tail++;
    if (slot->head == slot->tail) {
        s_ready_mask &= ~(1U << port);
    }
    return IPC_OK;
}

int ipc_try_recv(ipc_port_t port, struct ipc_msg *out) {
    if (out == NULL) {
        return IPC_ERR_ARG;
    }
    uint32_t flags = irq_save();
    int rc = ipc_try_recv_locked(port, out);
    irq_restore(flags);
    return rc;
}

int ipc_recv(ipc_port_t port, struct ipc_msg *out, uint32_t timeout_ms) {
    if (out == NULL || !port_valid_active(port)) {
        return IPC_ERR_ARG;
    }
    uint32_t flags = irq_save();
    int self_dispatching = ((s_dispatching_mask & (1U << port)) != 0U) ? 1 : 0;
    irq_restore(flags);
    if (self_dispatching != 0) {
        return IPC_ERR_BUSY;
    }
    int first_rc = ipc_try_recv(port, out);
    if (first_rc != IPC_ERR_EMPTY) {
        return first_rc;
    }
    if (timeout_ms == 0U) {
        return IPC_ERR_TIMEOUT;
    }

    uint32_t wait_ticks = time_ms_to_ticks(timeout_ms);
    uint32_t start = time_ticks();

    /* Worker threads block directly on the destination port until enqueued or
     * timed out; only boot/main dispatcher thread pumps bound ports here. */
    if (sched_is_running() && thread_current_id() != THREAD_MAIN_ID && irq_enabled()) {
        for (;;) {
            uint32_t flags = irq_save();
            int rc = ipc_try_recv_locked(port, out);
            if (rc == IPC_OK) {
                irq_restore(flags);
                return IPC_OK;
            }
            if (rc != IPC_ERR_EMPTY) {
                irq_restore(flags);
                return rc;
            }
            uint32_t elapsed = time_ticks() - start;
            if (elapsed >= wait_ticks) {
                irq_restore(flags);
                return IPC_ERR_TIMEOUT;
            }
#ifndef CATFISHOS_HOST_TEST
            if (thread_is_kill_pending() || sched_is_preempt_locked()) {
                irq_restore(flags);
                return IPC_ERR_TIMEOUT;
            }
#endif
            sched_commit_block_ipc_locked(port, wait_ticks - elapsed, flags);
        }
    }

    for (;;) {
        (void)ipc_pump();
        if (ipc_try_recv(port, out) == IPC_OK) {
            return IPC_OK;
        }
        if ((uint32_t)(time_ticks() - start) >= wait_ticks) {
            return IPC_ERR_TIMEOUT;
        }
        if (!irq_enabled()) {
            /* With IRQs masked time_ticks() will not advance; avoid deadlock. */
            return IPC_ERR_TIMEOUT;
        }
        ipc_step_or_wfi();
    }
}

int ipc_call(ipc_port_t dst, const struct ipc_msg *req,
             struct ipc_msg *reply_out, uint32_t timeout_ms) {
    if (req == NULL || reply_out == NULL || !port_valid_active(dst)) {
        return IPC_ERR_ARG;
    }
    uint32_t flags = irq_save();
    int busy = ((s_dispatching_mask & (1U << dst)) != 0U) ? 1 : 0;
    irq_restore(flags);
    if (busy != 0) {
        /* Guard against both direct self-RPC and A -> B -> A cycles on the
         * single call stack (run-to-completion handlers are non-reentrant). */
        return IPC_ERR_BUSY;
    }

    ipc_port_t reply_port = req->src;
    int own_reply_port = 0;
    if (reply_port == IPC_PORT_NONE) {
        int rc = ipc_port_alloc("rpc_tmp", &reply_port);
        if (rc != IPC_OK) {
            return rc;
        }
        own_reply_port = 1;
    }

    struct ipc_msg outgoing = *req;
    outgoing.src = reply_port;
    outgoing.dst = dst;
    outgoing.flags |= IPC_FLAG_EXPECT_REPLY;

    uint32_t expected_seq = 0U;
    int rc = ipc_enqueue_ex(dst, &outgoing, 0U, &expected_seq);
    if (rc == IPC_OK) {
        uint32_t start_ms = uptime_ms();
        for (;;) {
            uint32_t elapsed = uptime_ms() - start_ms;
            if (elapsed >= timeout_ms) {
                rc = IPC_ERR_TIMEOUT;
                break;
            }
            rc = ipc_recv(reply_port, reply_out, timeout_ms - elapsed);
            if (rc != IPC_OK) {
                break;
            }
            if ((reply_out->flags & IPC_FLAG_REPLY) != 0U &&
                reply_out->seq == expected_seq) {
                break;
            }
        }
    }

    if (own_reply_port) {
        (void)ipc_port_free(reply_port);
    }
    return rc;
}

int ipc_timer_add(ipc_port_t dst, uint32_t interval_ms, int periodic,
                  uint32_t cookie, uint32_t *out_id) {
    if (interval_ms == 0U) {
        return IPC_ERR_ARG;
    }
    uint32_t period_ticks = time_ms_to_ticks(interval_ms);

    uint32_t flags = irq_save();
    if (!port_valid_active(dst)) {
        irq_restore(flags);
        return IPC_ERR_ARG;
    }
    for (uint32_t i = 0U; i < IPC_MAX_TIMERS; i++) {
        if (s_timers[i].active == 0U) {
            uint32_t id = s_next_timer_id++;
            if (id == 0U) {
                id = s_next_timer_id++;
            }
            s_timers[i].active = 1U;
            s_timers[i].periodic = periodic ? 1U : 0U;
            s_timers[i].dst = dst;
            s_timers[i].id = id;
            s_timers[i].period_ticks = period_ticks;
            s_timers[i].deadline = time_ticks() + period_ticks;
            s_timers[i].cookie = cookie;
            if (out_id != NULL) {
                *out_id = id;
            }
            irq_restore(flags);
            return IPC_OK;
        }
    }
    irq_restore(flags);
    return IPC_ERR_FULL;
}

int ipc_timer_cancel(uint32_t timer_id) {
    if (timer_id == 0U) {
        return IPC_ERR_ARG;
    }
    uint32_t flags = irq_save();
    for (uint32_t i = 0U; i < IPC_MAX_TIMERS; i++) {
        if (s_timers[i].active != 0U && s_timers[i].id == timer_id) {
            mm_zero(&s_timers[i], sizeof(s_timers[i]));
            irq_restore(flags);
            return IPC_OK;
        }
    }
    irq_restore(flags);
    return IPC_ERR_ARG;
}

void ipc_on_tick_from_isr(uint32_t ticks) {
    if (!s_initialized) {
        return;
    }
    s_isr_tick_now = ticks;
    s_isr_tick_pending = 1U;
}

static uint32_t ipc_service_timers(void) {
    uint32_t flags = irq_save();
    if (s_isr_tick_pending == 0U) {
        irq_restore(flags);
        return 0U;
    }
    uint32_t now = s_isr_tick_now;
    s_isr_tick_pending = 0U;
    irq_restore(flags);

    uint32_t fired = 0U;
    for (uint32_t i = 0U; i < IPC_MAX_TIMERS; i++) {
        struct ipc_msg alarm;
        ipc_port_t dst = IPC_PORT_NONE;

        flags = irq_save();
        struct ipc_timer_slot *t = &s_timers[i];
        if (t->active != 0U && (int32_t)(now - t->deadline) >= 0) {
            dst = t->dst;
            mm_zero(&alarm, sizeof(alarm));
            alarm.type = IPC_MSG_TIMER_ALARM;
            alarm.src = IPC_PORT_TIMER;
            alarm.dst = dst;
            alarm.arg[0] = t->id;
            alarm.arg[1] = t->cookie;
            alarm.arg[2] = now;
            if (t->periodic != 0U) {
                t->deadline += t->period_ticks;
                if ((int32_t)(now - t->deadline) >= 0) {
                    t->deadline = now + t->period_ticks;
                }
            } else {
                t->active = 0U;
            }
            s_stats.timers_fired++;
        }
        irq_restore(flags);

        if (dst != IPC_PORT_NONE) {
            (void)ipc_send(dst, &alarm);
            fired++;
        }
    }
    return fired;
}

void ipc_set_idle_hook(ipc_idle_hook_t hook, void *ctx) {
    uint32_t flags = irq_save();
    s_idle_hook = hook;
    s_idle_ctx = ctx;
    irq_restore(flags);
}

uint32_t ipc_pump(void) {
    if (!s_initialized) {
        return 0U;
    }
    uint32_t total = ipc_service_timers();
    uint32_t burst = 0U;

    while (burst < IPC_PUMP_BURST_LIMIT) {
        struct ipc_msg msg;
        ipc_handler_t handler = NULL;
        void *ctx = NULL;
        ipc_port_t port = IPC_PORT_NONE;

        uint32_t flags = irq_save();
        uint32_t runnable = (s_ready_mask & s_bound_mask) & ~s_dispatching_mask;
        if (runnable == 0U) {
            irq_restore(flags);
            break;
        }
        uint32_t hi_mask = runnable & (~0U << s_rr_cursor);
        uint32_t pick_mask = (hi_mask != 0U) ? hi_mask : runnable;
        port = (ipc_port_t)__builtin_ctz(pick_mask);
        s_rr_cursor = (uint8_t)((port + 1U) % IPC_MAX_PORTS);

        struct ipc_port_slot *slot = &s_ports[port];
        if (slot->head != slot->tail && slot->bound != 0U && slot->handler != NULL) {
            msg = slot->ring[slot->tail & (IPC_PORT_Q_LEN - 1U)];
            slot->tail++;
            if (slot->head == slot->tail) {
                s_ready_mask &= ~(1U << port);
            }
            handler = slot->handler;
            ctx = slot->ctx;
            s_dispatching_mask |= (1U << port);
            s_stats.dispatched++;
        } else {
            s_ready_mask &= ~(1U << port);
        }
        irq_restore(flags);

        if (handler != NULL) {
            handler(&msg, ctx);
            flags = irq_save();
            s_dispatching_mask &= ~(1U << port);
            irq_restore(flags);
            total++;
            burst++;
        }
    }

    return total;
}

static int ipc_can_sleep_locked(void) {
    return (s_isr_tick_pending == 0U &&
            ((s_ready_mask & s_bound_mask) & ~s_dispatching_mask) == 0U) ? 1 : 0;
}

static int ipc_has_dispatchable(void) {
    uint32_t flags = irq_save();
    int pending = !ipc_can_sleep_locked();
    irq_restore(flags);
    return pending;
}

void ipc_step_or_wfi(void) {
    uint32_t did = ipc_pump();
    int more_work = 0;
    if (s_idle_hook != NULL) {
        more_work = s_idle_hook(s_idle_ctx);
    }
    if (did == 0U && more_work == 0 && !ipc_has_dispatchable()) {
        if (sched_is_running()) {
            (void)thread_reap();
            if (sched_has_runnable_other()) {
                thread_sleep_ms(TIME_TICK_MS);
                return;
            }
        }
#ifdef CATFISHOS_HOST_TEST
        uint32_t flags = irq_save();
        if (ipc_can_sleep_locked()) {
            s_stats.wfi_sleeps++;
            cpu_wfi();
        }
        irq_restore(flags);
#else
        if (time_cpu_idle_wfi_if(ipc_can_sleep_locked)) {
            s_stats.wfi_sleeps++;
        }
#endif
    }
}

void __attribute__((noreturn)) ipc_run(void) {
    for (;;) {
        ipc_step_or_wfi();
    }
}

void ipc_get_stats(struct ipc_stats *out) {
    if (out == NULL) {
        return;
    }
    uint32_t flags = irq_save();
    *out = s_stats;
    irq_restore(flags);
}

int ipc_port_set_req_caps(ipc_port_t port, uint32_t req_caps) {
    uint32_t flags = irq_save();
    if (!port_valid_active(port)) {
        irq_restore(flags);
        return IPC_ERR_ARG;
    }
    if (!ipc_caller_owns(&s_ports[port])) {
        irq_restore(flags);
        return IPC_ERR_PERM;
    }
    s_ports[port].req_caps = req_caps;
    irq_restore(flags);
    return IPC_OK;
}

int ipc_port_is_owner(ipc_port_t port, uint32_t tid) {
    uint32_t flags = irq_save();
    int owns = (port_valid_active(port) && s_ports[port].owner_tid == tid) ? 1 : 0;
    irq_restore(flags);
    return owns;
}

void ipc_ports_cleanup_tid(uint32_t tid) {
    if (tid == THREAD_INVALID_ID || tid == THREAD_MAIN_ID) {
        return;
    }
    uint32_t wake_mask = 0U;
    uint32_t flags = irq_save();
    for (uint32_t p = IPC_PORT_DYN_BASE; p < IPC_MAX_PORTS; p++) {
        if (s_ports[p].in_use != 0U && s_ports[p].owner_tid == tid) {
            ipc_cancel_port_timers_locked((ipc_port_t)p);
            s_bound_mask &= ~(1U << p);
            s_ready_mask &= ~(1U << p);
            wake_mask |= (1U << p);
            mm_zero(&s_ports[p], sizeof(s_ports[p]));
        }
    }
    irq_restore(flags);
    while (wake_mask != 0U) {
        uint32_t p = (uint32_t)__builtin_ctz(wake_mask);
        wake_mask &= ~(1U << p);
        sched_wake_ipc_port((ipc_port_t)p);
    }
}
