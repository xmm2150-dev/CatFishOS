/*
 * thread.c - Preemptive kernel threads and priority round-robin scheduler.
 */

#include "thread.h"
#include "ipc.h"
#include "irq.h"
#include "log.h"
#include "mm.h"
#include "mmio.h"
#include "panic.h"
#include "time.h"

#include <stddef.h>

#define THREAD_KSTACK_NONE 0xFFFFFFFFU

struct thread_tcb {
    uint32_t   *sp;
    uint8_t    *stack_base;
    uint32_t    stack_size;
    uint32_t    kstack_slot;
    thread_id_t id;
    uint8_t     state;
    uint8_t     prio;
    uint8_t     has_timeout;
    uint8_t     detached;
    uint8_t     is_user;
    uint8_t     in_syscall;
    uint8_t     kill_pending;
    uint32_t    preempt_cnt;
    uint32_t    ticks_left;
    uint32_t    wakeup_tick;
    uint16_t    wait_port;
    uint16_t    reserved16;
    thread_id_t wait_join_id;
    int32_t     exit_code;
    uint32_t    switches;
    struct cred cred;
    struct mmu_user_as user_as;
    char        name[THREAD_NAME_LEN];
};

static struct thread_tcb s_threads[THREAD_MAX];
static struct thread_tcb *s_current;
static struct thread_tcb *s_idle_thread;
static uint8_t s_rr_cursor[THREAD_PRIO_COUNT];
static uint32_t s_reserved_mask;
static uint32_t s_next_tid = 1U;
static int s_initialized;
static volatile int s_running;
static volatile uint32_t s_isr_ticks;
static volatile uint32_t s_preempt_boot;
static volatile int s_deferred_resched;

static inline uint32_t sched_cur_preempt_cnt(void) {
    return (s_current != NULL) ? s_current->preempt_cnt : s_preempt_boot;
}

volatile uint32_t sched_need_resched;

#ifdef CATFISHOS_HOST_TEST
static uint32_t s_host_switches;
static void (*s_host_hook)(uint32_t cur_id, uint32_t next_id);

void ctx_switch(uint32_t **old_sp, uint32_t *new_sp, uint32_t saved_cpsr) {
    (void)saved_cpsr;
    if (old_sp != NULL) {
        *old_sp = new_sp;
    }
    s_host_switches++;
}

uint32_t sched_host_switch_count(void) {
    return s_host_switches;
}

void sched_host_set_preempt_hook(void (*fn)(uint32_t cur_id, uint32_t next_id)) {
    s_host_hook = fn;
}
#else
extern void ctx_switch(uint32_t **old_sp, uint32_t *new_sp, uint32_t saved_cpsr);
#endif

static void copy_name(char *dst, const char *src) {
    if (src == NULL) {
        dst[0] = '\0';
        return;
    }
    uint32_t i = 0U;
    while (i + 1U < THREAD_NAME_LEN && src[i] != '\0') {
        dst[i] = src[i];
        i++;
    }
    dst[i] = '\0';
}

static struct thread_tcb *find_by_id(thread_id_t id) {
    if (id == THREAD_INVALID_ID) {
        return NULL;
    }
    for (uint32_t i = 0U; i < THREAD_MAX; i++) {
        if (s_threads[i].state != THREAD_UNUSED && s_threads[i].id == id) {
            return &s_threads[i];
        }
    }
    return NULL;
}

static uint32_t *init_thread_frame(uintptr_t stack_top, thread_fn_t entry,
                                   void *arg, uintptr_t user_sp,
                                   uint32_t cpsr, void (*exit_fn)(void)) {
    uint32_t *sp = (uint32_t *)(stack_top & ~(uintptr_t)7U);
    sp -= 18U;
    sp[0]  = cpsr;                                     /* CPSR (0x10 USR32, 0x13 SVC32) */
    sp[1]  = (uint32_t)user_sp;                        /* SP_usr */
    sp[2]  = 0U;                                       /* LR_usr (faults at 0 if unexited) */
    sp[3]  = (uint32_t)(uintptr_t)arg;                 /* r0 */
    for (uint32_t i = 4U; i <= 15U; i++) {
        sp[i] = 0U;                                    /* r1..r12 */
    }
    sp[16] = (uint32_t)(uintptr_t)exit_fn;             /* LR_svc */
    sp[17] = (uint32_t)(uintptr_t)entry;               /* PC */
    return sp;
}

static void thread_entry_exit_trampoline(void) {
    thread_exit(0);
}

static void idle_thread_fn(void *arg) {
    (void)arg;
    for (;;) {
        (void)thread_reap();
#ifndef CATFISHOS_HOST_TEST
        /* Keep USB EP0/EP1-IN/EP2-OUT serviced even while worker/main
         * threads sleep inside msleep() (e.g. LCD reset/sleep delays). */
        if (log_ipc_idle_step(NULL) != 0) {
            continue;
        }
        time_cpu_idle_wfi();
#else
        cpu_wfi();
#endif
    }
}

static struct thread_tcb *pick_next_thread(struct thread_tcb *cur, int rotate_cur) {
    /* Candidate threads at each priority level: any READY thread, or `cur`
     * if it remains runnable (RUNNING).  When `rotate_cur` is set (quantum
     * expired or explicit yield), other READY peers at `cur->prio` run first. */
    for (uint32_t p = 0U; p < THREAD_PRIO_COUNT; p++) {
        uint32_t start = ((uint32_t)s_rr_cursor[p] + 1U) % THREAD_MAX;
        struct thread_tcb *fallback = NULL;

        for (uint32_t n = 0U; n < THREAD_MAX; n++) {
            uint32_t idx = (start + n) % THREAD_MAX;
            struct thread_tcb *t = &s_threads[idx];
            if (t->prio != p) {
                continue;
            }
            if (t->state == THREAD_READY) {
                s_rr_cursor[p] = (uint8_t)idx;
                return t;
            }
            if (t == cur && t->state == THREAD_RUNNING) {
                if (!rotate_cur) {
                    return cur;
                }
                fallback = cur;
            }
        }
        if (fallback != NULL) {
            for (uint32_t idx = 0U; idx < THREAD_MAX; idx++) {
                if (&s_threads[idx] == fallback) {
                    s_rr_cursor[p] = (uint8_t)idx;
                    break;
                }
            }
            return fallback;
        }
    }
    return s_idle_thread;
}

static void sched_switch_locked(uint32_t saved_flags, int rotate_cur) {
    if (!s_running || s_current == NULL) {
        return;
    }
    if (s_current->preempt_cnt != 0U && s_current->state != THREAD_ZOMBIE) {
        s_deferred_resched = 1;
        return;
    }

    struct thread_tcb *prev = s_current;
    struct thread_tcb *next = pick_next_thread(prev, rotate_cur);
    if (next == NULL || next == prev) {
        if (prev->state == THREAD_READY) {
            prev->state = THREAD_RUNNING;
        }
        return;
    }

    if (prev->state == THREAD_RUNNING) {
        prev->state = THREAD_READY;
    }
    next->state = THREAD_RUNNING;
    next->ticks_left = THREAD_QUANTUM_TICKS;
    next->switches++;
    s_current = next;
    sched_need_resched = 0U;

#ifdef CATFISHOS_HOST_TEST
    if (s_host_hook != NULL) {
        s_host_hook(prev->id, next->id);
    }
#endif

#ifndef CATFISHOS_HOST_TEST
    time_dvfs_on_sched(next == s_idle_thread);
    mmu_switch_as(next->is_user ? next->user_as.ttbr0_pa : 0U);
#endif
    ctx_switch(&prev->sp, next->sp, saved_flags);
}

void sched_init(void) {
    uint32_t flags = irq_save();
    mm_zero(s_threads, sizeof(s_threads));
    mm_zero(s_rr_cursor, sizeof(s_rr_cursor));
    s_reserved_mask = 0U;
    s_next_tid = THREAD_MAIN_ID;
    s_running = 0;
    s_isr_ticks = 0U;
    s_preempt_boot = 0U;
    s_deferred_resched = 0;
    sched_need_resched = 0U;

    struct thread_tcb *t0 = &s_threads[0];
    t0->id = s_next_tid++;
    t0->kstack_slot = THREAD_KSTACK_NONE;
    t0->state = THREAD_RUNNING;
    t0->prio = THREAD_PRIO_NORMAL;
    t0->ticks_left = THREAD_QUANTUM_TICKS;
    t0->cred.uid = CRED_UID_ROOT;
    t0->cred.gid = CRED_GID_ROOT;
    t0->cred.caps = CAP_ALL;
    copy_name(t0->name, "main");
    s_current = t0;
    s_idle_thread = NULL;
    s_initialized = 1;
    irq_restore(flags);
}

void sched_start(void) {
    if (!s_initialized || s_running) {
        return;
    }
    thread_id_t idle_id = THREAD_INVALID_ID;
    if (thread_create("idle", idle_thread_fn, NULL, THREAD_PRIO_IDLE,
                      THREAD_DEFAULT_STACK, &idle_id) != 0) {
        panic("sched_start: failed to create idle thread\n");
    }
    uint32_t flags = irq_save();
    s_idle_thread = find_by_id(idle_id);
    s_running = 1;
    irq_restore(flags);
}

int sched_is_running(void) {
    return s_running;
}

static void release_thread_resources(thread_id_t tid, uint8_t *stack_base,
                                     uint32_t kstack_slot, uint8_t is_user,
                                     struct mmu_user_as *as) {
    ipc_ports_cleanup_tid(tid);
#ifndef CATFISHOS_HOST_TEST
    if (is_user != 0U && as != NULL) {
        mmu_user_as_destroy(as);
    }
    if (kstack_slot != THREAD_KSTACK_NONE) {
        mmu_kstack_unmap(kstack_slot);
    } else {
        kfree(stack_base);
    }
#else
    (void)kstack_slot;
    (void)is_user;
    (void)as;
    kfree(stack_base);
#endif
}

static int thread_create_common(const char *name, thread_fn_t entry, void *arg,
                                enum thread_prio prio, uint32_t stack_size,
                                int is_user, int is_ui, void *fb_pa,
                                uint32_t fb_bytes, uint32_t uid, uint32_t gid,
                                uint32_t caps, thread_id_t *out_id) {
    if (!s_initialized || entry == NULL || (uint32_t)prio >= THREAD_PRIO_COUNT) {
        return -1;
    }
    if (stack_size == 0U) {
        stack_size = THREAD_DEFAULT_STACK;
    }
    if (stack_size < 1024U) {
        stack_size = 1024U;
    }

    uint32_t flags = irq_save();
    uint32_t slot_idx = THREAD_MAX;
    for (uint32_t i = 0U; i < THREAD_MAX; i++) {
        if (s_threads[i].state == THREAD_UNUSED &&
            (s_reserved_mask & (1U << i)) == 0U) {
            slot_idx = i;
            s_reserved_mask |= (1U << i);
            break;
        }
    }
    irq_restore(flags);
    if (slot_idx >= THREAD_MAX) {
        return -1;
    }

    uint32_t kstack_slot = THREAD_KSTACK_NONE;
    uint8_t *stack = NULL;
    uint32_t mapped_size = stack_size;
#ifndef CATFISHOS_HOST_TEST
    uint32_t pages = (stack_size + 4095U) >> 12;
    if (pages == 0U || pages > MMU_KSTACK_MAX_PAGES) {
        flags = irq_save();
        s_reserved_mask &= ~(1U << slot_idx);
        irq_restore(flags);
        return -1;
    }
    uint32_t va = mmu_kstack_map(slot_idx, pages);
    if (va == 0U) {
        flags = irq_save();
        s_reserved_mask &= ~(1U << slot_idx);
        irq_restore(flags);
        return -1;
    }
    kstack_slot = slot_idx;
    mapped_size = pages * 4096U;
    stack = (uint8_t *)(uintptr_t)va;
#else
    stack = (uint8_t *)kmalloc_aligned(mapped_size, 16U);
    if (stack == NULL) {
        flags = irq_save();
        s_reserved_mask &= ~(1U << slot_idx);
        irq_restore(flags);
        return -1;
    }
#endif
    mm_zero(stack, mapped_size);

    struct mmu_user_as user_as;
    mm_zero(&user_as, sizeof(user_as));
#ifndef CATFISHOS_HOST_TEST
    if (is_user) {
        int as_rc = is_ui
                    ? mmu_user_as_create_ui(&user_as, fb_pa, fb_bytes)
                    : mmu_user_as_create(&user_as);
        if (as_rc != 0) {
            release_thread_resources(THREAD_INVALID_ID, stack, kstack_slot, 0U, NULL);
            flags = irq_save();
            s_reserved_mask &= ~(1U << slot_idx);
            irq_restore(flags);
            return -1;
        }
    }
#else
    (void)is_ui;
    (void)fb_pa;
    (void)fb_bytes;
#endif

    flags = irq_save();
    struct thread_tcb *slot = &s_threads[slot_idx];
    thread_id_t tid = s_next_tid++;
    if (tid == THREAD_INVALID_ID) {
        tid = s_next_tid++;
    }
    mm_zero(slot, sizeof(*slot));
    slot->id = tid;
    slot->stack_base = stack;
    slot->stack_size = mapped_size;
    slot->kstack_slot = kstack_slot;
    slot->state = THREAD_READY;
    slot->prio = (uint8_t)prio;
    slot->detached = (out_id == NULL) ? 1U : 0U;
    slot->is_user = is_user ? 1U : 0U;
    slot->ticks_left = THREAD_QUANTUM_TICKS;
    slot->cred.uid = is_user ? uid : CRED_UID_ROOT;
    slot->cred.gid = is_user ? gid : CRED_GID_ROOT;
    slot->cred.caps = is_user ? caps : CAP_ALL;
    slot->user_as = user_as;
    copy_name(slot->name, name);
    slot->sp = init_thread_frame((uintptr_t)stack + mapped_size, entry, arg,
                                 is_user ? (is_ui ? MMU_UI_STACK_TOP_VA : MMU_USER_STACK_TOP_VA) : 0U,
                                 is_user ? 0x10U : 0x13U,
                                 is_user ? NULL : thread_entry_exit_trampoline);
    s_reserved_mask &= ~(1U << slot_idx);

    if (out_id != NULL) {
        *out_id = tid;
    }
    if (s_running && s_current != NULL && slot->prio < s_current->prio) {
        if (sched_cur_preempt_cnt() != 0U) {
            s_deferred_resched = 1;
        } else {
            sched_switch_locked(flags, 0);
        }
    }
    irq_restore(flags);
    return 0;
}

int thread_create(const char *name, thread_fn_t entry, void *arg,
                  enum thread_prio prio, uint32_t stack_size,
                  thread_id_t *out_id) {
    return thread_create_common(name, entry, arg, prio, stack_size, 0, 0,
                                NULL, 0U, CRED_UID_ROOT, CRED_GID_ROOT,
                                CAP_ALL, out_id);
}

int thread_create_user(const char *name, thread_fn_t entry, void *arg,
                       enum thread_prio prio, uint32_t uid, uint32_t gid,
                       uint32_t caps, thread_id_t *out_id) {
    return thread_create_common(name, entry, arg, prio, THREAD_DEFAULT_STACK,
                                1, 0, NULL, 0U, uid, gid, caps & CAP_ALL, out_id);
}

int thread_create_ui_user(const char *name, thread_fn_t entry, void *arg,
                          enum thread_prio prio, uint32_t uid, uint32_t gid,
                          uint32_t caps, void *fb_pa, uint32_t fb_bytes,
                          thread_id_t *out_id) {
    return thread_create_common(name, entry, arg, prio, 16384U,
                                1, 1, fb_pa, fb_bytes, uid, gid,
                                caps & CAP_ALL, out_id);
}

void __attribute__((noreturn)) thread_exit(int32_t code) {
    if (!s_running || s_current == NULL || s_current->id == THREAD_MAIN_ID) {
        panic("thread_exit called outside worker thread\n");
    }
    uint32_t flags = irq_save();
    thread_id_t self_id = s_current->id;
    s_current->exit_code = code;
    s_current->state = THREAD_ZOMBIE;

    /* Wake any threads waiting in thread_join(self_id). */
    for (uint32_t i = 0U; i < THREAD_MAX; i++) {
        struct thread_tcb *t = &s_threads[i];
        if (t->state == THREAD_BLOCKED_JOIN && t->wait_join_id == self_id) {
            t->state = THREAD_READY;
            t->wait_join_id = THREAD_INVALID_ID;
            t->has_timeout = 0U;
        }
    }
    sched_switch_locked(flags, 1);
    panic("thread_exit resumed\n");
}

void thread_detach(thread_id_t id) {
    if (id == THREAD_INVALID_ID || id == THREAD_MAIN_ID) {
        return;
    }
    uint32_t flags = irq_save();
    struct thread_tcb *t = find_by_id(id);
    if (t != NULL) {
        t->detached = 1U;
    }
    irq_restore(flags);
}

int thread_is_alive(thread_id_t id) {
    if (id == THREAD_INVALID_ID) {
        return 0;
    }
    uint32_t flags = irq_save();
    int alive = (find_by_id(id) != NULL) ? 1 : 0;
    irq_restore(flags);
    return alive;
}

int thread_kill(thread_id_t id) {
    if (!s_running || id == THREAD_INVALID_ID || id == THREAD_MAIN_ID) {
        return -1;
    }
    uint32_t flags = irq_save();
    struct thread_tcb *t = find_by_id(id);
    if (t == NULL || t == s_current || t == s_idle_thread) {
        irq_restore(flags);
        return -1;
    }
    /* Safe-point kill for USR32 threads inside an SVC32 syscall so in-flight
     * kernel work (e.g. lcd_present / pm_enter_sleep) unwinds cleanly. */
    if (t->is_user != 0U && t->in_syscall != 0U && t->state != THREAD_ZOMBIE) {
        t->kill_pending = 1U;
        t->detached = 1U;
        if (t->state == THREAD_BLOCKED_IPC || t->state == THREAD_BLOCKED_SLEEP ||
            t->state == THREAD_BLOCKED_JOIN) {
            t->state = THREAD_READY;
            t->wait_port = 0U;
            t->wait_join_id = THREAD_INVALID_ID;
            t->has_timeout = 0U;
        }
        irq_restore(flags);

        uint32_t start_ms = uptime_ms();
        uint32_t iter = 0U;
        while ((uint32_t)(uptime_ms() - start_ms) < 2000U) {
            (void)thread_reap();
            flags = irq_save();
            t = find_by_id(id);
            if (t == NULL) {
                irq_restore(flags);
                return 0;
            }
            int is_zombie = (t->state == THREAD_ZOMBIE);
            irq_restore(flags);
            if (is_zombie) {
                (void)thread_reap();
                continue;
            }
            if (irq_enabled() && s_current != NULL && s_current->preempt_cnt == 0U) {
                if (iter == 0U) {
                    thread_yield();
                } else {
                    thread_sleep_ms(4U);
                }
                iter++;
            } else {
                break;
            }
        }
        flags = irq_save();
        t = find_by_id(id);
        if (t == NULL) {
            irq_restore(flags);
            return 0;
        }
        if (t->state != THREAD_ZOMBIE && t->in_syscall != 0U) {
            /* Do not force-kill mid-syscall (would leak kernel locks/state). */
            t->kill_pending = 1U;
            irq_restore(flags);
            return -1;
        }
    }
    if (t->state != THREAD_ZOMBIE) {
        t->exit_code = -9;
        t->state = THREAD_ZOMBIE;
    }
    t->detached = 1U;
    t->wait_port = 0U;
    t->has_timeout = 0U;
    for (uint32_t i = 0U; i < THREAD_MAX; i++) {
        struct thread_tcb *w = &s_threads[i];
        if (w->state == THREAD_BLOCKED_JOIN && w->wait_join_id == id) {
            w->state = THREAD_READY;
            w->wait_join_id = THREAD_INVALID_ID;
            w->has_timeout = 0U;
        }
    }
    irq_restore(flags);
    (void)thread_reap();
    return 0;
}

uint32_t thread_reap(void) {
    uint32_t reaped = 0U;
    for (;;) {
        thread_id_t tid = THREAD_INVALID_ID;
        uint8_t *stack_to_free = NULL;
        uint32_t kstack_slot = THREAD_KSTACK_NONE;
        uint8_t is_user = 0U;
        struct mmu_user_as as_copy;
        uint32_t slot_idx = THREAD_MAX;
        uint32_t flags = irq_save();
        for (uint32_t i = 0U; i < THREAD_MAX; i++) {
            struct thread_tcb *t = &s_threads[i];
            if (t->state == THREAD_ZOMBIE && t->detached != 0U && t != s_current &&
                (s_reserved_mask & (1U << i)) == 0U) {
                tid = t->id;
                stack_to_free = t->stack_base;
                kstack_slot = t->kstack_slot;
                is_user = t->is_user;
                as_copy = t->user_as;
                slot_idx = i;
                /* Hold slot reservation until kstack/AS teardown completes so
                 * a concurrent thread_create cannot reuse and lose its stack. */
                s_reserved_mask |= (1U << i);
                mm_zero(t, sizeof(*t));
                break;
            }
        }
        irq_restore(flags);
        if (tid == THREAD_INVALID_ID) {
            break;
        }
        release_thread_resources(tid, stack_to_free, kstack_slot, is_user, &as_copy);
        if (slot_idx < THREAD_MAX) {
            flags = irq_save();
            s_reserved_mask &= ~(1U << slot_idx);
            irq_restore(flags);
        }
        reaped++;
    }
    return reaped;
}

int thread_join(thread_id_t id, int32_t *out_code, uint32_t timeout_ms) {
    if (!s_running || id == THREAD_INVALID_ID || id == THREAD_MAIN_ID) {
        return -1;
    }
    if (sched_cur_preempt_cnt() != 0U) {
        return -1;
    }

    uint32_t start = time_ticks();
    uint32_t wait_ticks = time_ms_to_ticks(timeout_ms);

    for (;;) {
        uint32_t flags = irq_save();
        struct thread_tcb *t = find_by_id(id);
        if (t == NULL) {
            irq_restore(flags);
            return -1;
        }
        if (t->state == THREAD_ZOMBIE) {
            uint32_t slot_idx = (uint32_t)(t - s_threads);
            if ((s_reserved_mask & (1U << slot_idx)) != 0U) {
                irq_restore(flags);
                return -1;
            }
            if (out_code != NULL) {
                *out_code = t->exit_code;
            }
            thread_id_t tid = t->id;
            uint8_t *stack_to_free = t->stack_base;
            uint32_t kstack_slot = t->kstack_slot;
            uint8_t is_user = t->is_user;
            struct mmu_user_as as_copy = t->user_as;
            s_reserved_mask |= (1U << slot_idx);
            mm_zero(t, sizeof(*t));
            irq_restore(flags);
            release_thread_resources(tid, stack_to_free, kstack_slot, is_user, &as_copy);
            flags = irq_save();
            s_reserved_mask &= ~(1U << slot_idx);
            irq_restore(flags);
            return 0;
        }
        if (s_current == NULL || s_current->id == id) {
            irq_restore(flags);
            return -1;
        }
        if (wait_ticks != 0U) {
            uint32_t elapsed = time_ticks() - start;
            if (elapsed >= wait_ticks) {
                irq_restore(flags);
                return -1;
            }
            s_current->has_timeout = 1U;
            s_current->wakeup_tick = start + wait_ticks;
        } else {
            s_current->has_timeout = 0U;
        }
        s_current->state = THREAD_BLOCKED_JOIN;
        s_current->wait_join_id = id;
        sched_switch_locked(flags, 1);
        irq_restore(flags);

#ifdef CATFISHOS_HOST_TEST
        /* Host test does not execute asm context switch; stop spinning. */
        return -1;
#endif
    }
}

void thread_yield(void) {
    if (!s_running || s_current == NULL) {
        return;
    }
    uint32_t flags = irq_save();
    if (s_current->preempt_cnt == 0U) {
        sched_switch_locked(flags, 1);
    }
    irq_restore(flags);
}

void sched_preempt_disable(void) {
    uint32_t flags = irq_save();
    if (s_current != NULL) {
        s_current->preempt_cnt++;
    } else {
        s_preempt_boot++;
    }
    irq_restore(flags);
}

void sched_preempt_enable(void) {
    uint32_t flags = irq_save();
    uint32_t cnt;
    if (s_current != NULL) {
        if (s_current->preempt_cnt > 0U) {
            s_current->preempt_cnt--;
        }
        cnt = s_current->preempt_cnt;
    } else {
        if (s_preempt_boot > 0U) {
            s_preempt_boot--;
        }
        cnt = s_preempt_boot;
    }
    if (cnt == 0U && s_deferred_resched != 0) {
        s_deferred_resched = 0;
        if (s_running && s_current != NULL) {
            sched_switch_locked(flags, 1);
        }
    }
    irq_restore(flags);
}

int sched_is_preempt_locked(void) {
    return (sched_cur_preempt_cnt() != 0U) ? 1 : 0;
}

void thread_syscall_enter(void) {
    uint32_t flags = irq_save();
    if (s_current != NULL) {
        s_current->in_syscall = 1U;
    }
    irq_restore(flags);
}

void thread_syscall_exit(void) {
    uint32_t flags = irq_save();
    int should_exit = 0;
    if (s_current != NULL) {
        s_current->in_syscall = 0U;
        if (s_current->kill_pending != 0U && s_current->id != THREAD_MAIN_ID) {
            should_exit = 1;
        }
    }
    irq_restore(flags);
    if (should_exit) {
        thread_exit(-9);
    }
}

int thread_is_kill_pending(void) {
    return (s_current != NULL && s_current->kill_pending != 0U) ? 1 : 0;
}

void thread_sleep_ms(uint32_t ms) {
    if (ms == 0U || !s_running || s_current == NULL || !irq_enabled() ||
        s_current->preempt_cnt != 0U || s_current->kill_pending != 0U) {
        return;
    }
    uint32_t wait_ticks = time_ms_to_ticks(ms);
    uint32_t flags = irq_save();
    s_current->wakeup_tick = time_ticks() + wait_ticks;
    s_current->has_timeout = 1U;
    s_current->state = THREAD_BLOCKED_SLEEP;
    sched_switch_locked(flags, 1);
    irq_restore(flags);
}

thread_id_t thread_current_id(void) {
    return (s_current != NULL) ? s_current->id : THREAD_INVALID_ID;
}

const char *thread_state_name(uint8_t state) {
    switch (state) {
    case THREAD_READY:         return "READY";
    case THREAD_RUNNING:       return "RUN";
    case THREAD_BLOCKED_SLEEP: return "SLEEP";
    case THREAD_BLOCKED_IPC:   return "IPC";
    case THREAD_BLOCKED_JOIN:  return "JOIN";
    case THREAD_ZOMBIE:        return "ZOMBIE";
    default:                   return "UNUSED";
    }
}

uint32_t thread_list(struct thread_info *out, uint32_t max_entries) {
    if (out == NULL || max_entries == 0U) {
        return 0U;
    }
    uint32_t count = 0U;
    uint32_t flags = irq_save();
    for (uint32_t i = 0U; i < THREAD_MAX && count < max_entries; i++) {
        const struct thread_tcb *t = &s_threads[i];
        if (t->state == THREAD_UNUSED) {
            continue;
        }
        out[count].id = t->id;
        out[count].state = t->state;
        out[count].prio = t->prio;
        out[count].is_user = t->is_user;
        out[count].stack_size = t->stack_size;
        out[count].switches = t->switches;
        out[count].uid = t->cred.uid;
        out[count].gid = t->cred.gid;
        out[count].caps = t->cred.caps;
        out[count].exit_code = t->exit_code;
        copy_name(out[count].name, t->name);
        count++;
    }
    irq_restore(flags);
    return count;
}

const struct cred *thread_current_cred(void) {
    return (s_current != NULL) ? &s_current->cred : NULL;
}

const struct mmu_user_as *thread_current_user_as(void) {
    return (s_current != NULL && s_current->is_user != 0U) ? &s_current->user_as : NULL;
}

int thread_drop_caps(uint32_t keep_mask) {
    if (s_current == NULL) {
        return -1;
    }
    uint32_t flags = irq_save();
    s_current->cred.caps &= keep_mask;
    irq_restore(flags);
    return 0;
}

uint32_t thread_current_kstack_top(void) {
    if (s_current == NULL || s_current->stack_base == NULL) {
        return 0U;
    }
    return (uint32_t)(uintptr_t)(s_current->stack_base + s_current->stack_size);
}

int thread_is_user_mode(void) {
    return (s_current != NULL && s_current->is_user != 0U) ? 1 : 0;
}

void __attribute__((noreturn)) thread_kill_current_user(void) {
    thread_exit(-11);
}

int sched_has_runnable_other(void) {
    if (!s_running) {
        return 0;
    }
    uint32_t flags = irq_save();
    int found = 0;
    for (uint32_t i = 0U; i < THREAD_MAX; i++) {
        const struct thread_tcb *t = &s_threads[i];
        if (t != s_current && t->state == THREAD_READY &&
            t->prio < THREAD_PRIO_IDLE) {
            found = 1;
            break;
        }
    }
    irq_restore(flags);
    return found;
}

static inline void sched_request_resched_locked(void) {
    if (sched_cur_preempt_cnt() != 0U) {
        s_deferred_resched = 1;
    } else {
        sched_need_resched = 1U;
    }
}

void sched_wake_thread(thread_id_t id) {
    if (!s_running || id == THREAD_INVALID_ID) {
        return;
    }
    uint32_t flags = irq_save();
    struct thread_tcb *t = find_by_id(id);
    if (t != NULL && (t->state == THREAD_BLOCKED_SLEEP ||
                      t->state == THREAD_BLOCKED_JOIN)) {
        t->state = THREAD_READY;
        t->has_timeout = 0U;
        if (s_current != NULL && t->prio < s_current->prio) {
            sched_request_resched_locked();
        }
    }
    irq_restore(flags);
}

void sched_commit_block_ipc_locked(uint16_t port, uint32_t wait_ticks, uint32_t saved_flags) {
    if (!s_running || s_current == NULL || s_current->preempt_cnt != 0U) {
        irq_restore(saved_flags);
        return;
    }
    s_current->wait_port = port;
    s_current->has_timeout = (wait_ticks != 0U) ? 1U : 0U;
    s_current->wakeup_tick = time_ticks() + wait_ticks;
    s_current->state = THREAD_BLOCKED_IPC;
    sched_switch_locked(saved_flags, 1);
    irq_restore(saved_flags);
}

void sched_wake_ipc_port(uint16_t port) {
    if (!s_running || port == 0U) {
        return;
    }
    uint32_t flags = irq_save();
    for (uint32_t i = 0U; i < THREAD_MAX; i++) {
        struct thread_tcb *t = &s_threads[i];
        if (t->state == THREAD_BLOCKED_IPC && t->wait_port == port) {
            t->state = THREAD_READY;
            t->wait_port = 0U;
            t->has_timeout = 0U;
            if (s_current != NULL && t->prio < s_current->prio) {
                sched_request_resched_locked();
            }
        }
    }
    irq_restore(flags);
}

void sched_on_tick_from_isr(uint32_t ticks) {
    if (!s_running || s_current == NULL) {
        return;
    }
    uint32_t dt = (ticks >= s_isr_ticks) ? (ticks - s_isr_ticks) : 1U;
    if (dt == 0U) {
        dt = 1U;
    }
    s_isr_ticks = ticks;
    int wake_resched = 0;

    for (uint32_t i = 0U; i < THREAD_MAX; i++) {
        struct thread_tcb *t = &s_threads[i];
        if ((t->state == THREAD_BLOCKED_SLEEP ||
             ((t->state == THREAD_BLOCKED_IPC || t->state == THREAD_BLOCKED_JOIN) &&
              t->has_timeout != 0U)) &&
            (int32_t)(ticks - t->wakeup_tick) >= 0) {
            t->state = THREAD_READY;
            t->has_timeout = 0U;
            t->wait_port = 0U;
            t->wait_join_id = THREAD_INVALID_ID;
            if (t->prio <= s_current->prio) {
                wake_resched = 1;
            }
        }
    }

    if (s_current->ticks_left > dt) {
        s_current->ticks_left -= dt;
    } else {
        s_current->ticks_left = 0U;
    }
    if (wake_resched || s_current->ticks_left == 0U) {
        sched_request_resched_locked();
    }
}

uint32_t *sched_preempt_from_irq(uint32_t *saved_sp) {
    sched_need_resched = 0U;
    if (!s_running || s_current == NULL || saved_sp == NULL) {
        return saved_sp;
    }
    if (s_current->preempt_cnt != 0U) {
        s_deferred_resched = 1;
        return saved_sp;
    }
    /* Preempt both kernel (SVC32) and unprivileged (USR32) threads. */
    uint32_t mode = saved_sp[0] & 0x1FU;
    if (mode != 0x13U && mode != 0x10U) {
        return saved_sp;
    }

    struct thread_tcb *prev = s_current;
    struct thread_tcb *next = pick_next_thread(prev, (prev->ticks_left == 0U) ? 1 : 0);
    if (next == NULL || next == prev) {
        if (prev->ticks_left == 0U) {
            prev->ticks_left = THREAD_QUANTUM_TICKS;
        }
        return saved_sp;
    }

    prev->sp = saved_sp;
    if (prev->state == THREAD_RUNNING) {
        prev->state = THREAD_READY;
    }
    next->state = THREAD_RUNNING;
    next->ticks_left = THREAD_QUANTUM_TICKS;
    next->switches++;
    s_current = next;

#ifndef CATFISHOS_HOST_TEST
    time_dvfs_on_sched(next == s_idle_thread);
    mmu_switch_as(next->is_user ? next->user_as.ttbr0_pa : 0U);
#else
    if (s_host_hook != NULL) {
        s_host_hook(prev->id, next->id);
    }
#endif

    return next->sp;
}
