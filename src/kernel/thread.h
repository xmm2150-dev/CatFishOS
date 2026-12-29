/*
 * thread.h - Preemptive kernel threads and priority round-robin scheduler.
 *
 * All threads execute in SVC32 mode on dynamically allocated heap stacks
 * (kmalloc_aligned / kfree, except boot thread 0 which owns the boot SVC
 * stack).  Scheduling happens both preemptively on CAPCOM 250 Hz tick IRQ
 * expiry and cooperatively via thread_yield() / thread_sleep_ms() /
 * blocking ipc_recv().
 */
#ifndef CATFISHOS_THREAD_H
#define CATFISHOS_THREAD_H

#include "cred.h"
#include "mmu.h"

#include <stdint.h>

typedef uint32_t thread_id_t;

#define THREAD_INVALID_ID    0U
#define THREAD_MAIN_ID       1U
#define THREAD_MAX           16U
#define THREAD_NAME_LEN      16U
#define THREAD_DEFAULT_STACK 4096U
#define THREAD_QUANTUM_TICKS 10U /* 10 * 4 ms = 40 ms at TIME_HZ=250 */

enum thread_prio {
    THREAD_PRIO_HIGH   = 0,
    THREAD_PRIO_NORMAL = 1,
    THREAD_PRIO_LOW    = 2,
    THREAD_PRIO_IDLE   = 3,
    THREAD_PRIO_COUNT  = 4
};

enum thread_state {
    THREAD_UNUSED        = 0,
    THREAD_READY         = 1,
    THREAD_RUNNING       = 2,
    THREAD_BLOCKED_SLEEP = 3,
    THREAD_BLOCKED_IPC   = 4,
    THREAD_BLOCKED_JOIN  = 5,
    THREAD_ZOMBIE        = 6
};

typedef void (*thread_fn_t)(void *arg);

struct thread_info {
    thread_id_t id;
    uint8_t     state;
    uint8_t     prio;
    uint8_t     is_user;
    char        name[THREAD_NAME_LEN];
    uint32_t    stack_size;
    uint32_t    switches;
    uint32_t    uid;
    uint32_t    gid;
    uint32_t    caps;
    int32_t     exit_code;
};

/* Set up Thread 0 ("main") for the current boot SVC execution context. */
void sched_init(void);

/* Spawn the idle thread and arm preemptive scheduling on CAPCOM 250 Hz. */
void sched_start(void);
int sched_is_running(void);

int thread_create(const char *name, thread_fn_t entry, void *arg,
                  enum thread_prio prio, uint32_t stack_size,
                  thread_id_t *out_id);
int thread_create_user(const char *name, thread_fn_t entry, void *arg,
                       enum thread_prio prio, uint32_t uid, uint32_t gid,
                       uint32_t caps, thread_id_t *out_id);
int thread_create_ui_user(const char *name, thread_fn_t entry, void *arg,
                          enum thread_prio prio, uint32_t uid, uint32_t gid,
                          uint32_t caps, void *fb_pa, uint32_t fb_bytes,
                          thread_id_t *out_id);
void __attribute__((noreturn)) thread_exit(int32_t code);
int thread_kill(thread_id_t id);
int thread_is_alive(thread_id_t id);
int thread_join(thread_id_t id, int32_t *out_code, uint32_t timeout_ms);
void thread_detach(thread_id_t id);
uint32_t thread_reap(void);

const struct cred *thread_current_cred(void);
const struct mmu_user_as *thread_current_user_as(void);
int thread_drop_caps(uint32_t keep_mask);
uint32_t thread_current_kstack_top(void);
int thread_is_user_mode(void);
void __attribute__((noreturn)) thread_kill_current_user(void);

void thread_yield(void);
void thread_sleep_ms(uint32_t ms);
void sched_preempt_disable(void);
void sched_preempt_enable(void);
int  sched_is_preempt_locked(void);
void thread_syscall_enter(void);
void thread_syscall_exit(void);
int  thread_is_kill_pending(void);
thread_id_t thread_current_id(void);
uint32_t thread_list(struct thread_info *out, uint32_t max_entries);
const char *thread_state_name(uint8_t state);

/* Kernel-internal scheduler hooks (time.c, ipc.c, icu_dispatch.S). */
void sched_on_tick_from_isr(uint32_t ticks);
uint32_t *sched_preempt_from_irq(uint32_t *saved_sp);
int sched_has_runnable_other(void);
void sched_wake_thread(thread_id_t id);
void sched_commit_block_ipc_locked(uint16_t port, uint32_t wait_ticks, uint32_t saved_flags);
void sched_wake_ipc_port(uint16_t port);

extern volatile uint32_t sched_need_resched;

#ifdef CATFISHOS_HOST_TEST
uint32_t sched_host_switch_count(void);
void sched_host_set_preempt_hook(void (*fn)(uint32_t cur_id, uint32_t next_id));
#endif

#endif /* CATFISHOS_THREAD_H */
