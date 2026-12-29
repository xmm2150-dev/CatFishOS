/*
 * panic.c - fatal error logging, USB drain, and CPU halt.
 */

#include "panic.h"
#include "icu.h"
#include "irq.h"
#include "log.h"
#include "mmio.h"

#include <stdarg.h>
#include <stddef.h>

/* Diagnostic exception capture (exc_handlers.S): kind/SPSR/LR/FAR/DFSR/IFSR
 * of the most recent Undefined/PrefetchAbort/DataAbort/SWI/FIQ. */
volatile uint32_t exc_info[6];
static volatile uint32_t exc_seen;
static volatile uint32_t exc_stage;
static icu_usr_fault_fn s_usr_fault_fn;
static icu_kstack_fn_t s_usr_kstack_fn;

extern void exc_user_trampoline(uint32_t kstack_top, const struct icu_fault_ctx *ctx,
                                icu_usr_fault_fn fn) __attribute__((noreturn));

void icu_set_usr_fault_handler(icu_usr_fault_fn fn, icu_kstack_fn_t kstack_fn) {
    s_usr_fault_fn = fn;
    s_usr_kstack_fn = kstack_fn;
}

void exc_set_stage(uint32_t stage) {
    exc_stage = stage;
    mmio_barrier();
}

void exc_report(uint32_t kind, uint32_t spsr, uint32_t lr, uint32_t far) {
    uint32_t dfsr = cp15_read_dfsr();
    uint32_t ifsr = cp15_read_ifsr();
    if (kind != 5U && (spsr & 0x1FU) == 0x10U && s_usr_fault_fn != NULL && s_usr_kstack_fn != NULL) {
        uint32_t ktop = s_usr_kstack_fn();
        if (ktop != 0U) {
            struct icu_fault_ctx ctx = { kind, spsr, lr, far, dfsr, ifsr };
            exc_user_trampoline(ktop, &ctx, s_usr_fault_fn);
        }
    }
    if (exc_seen != 0U) {
        for (;;) {}
    }
    irq_fiq_disable();
    exc_seen = 1U;
    exc_info[0] = kind;
    exc_info[1] = spsr;
    exc_info[2] = lr;
    exc_info[3] = far;
    exc_info[4] = dfsr;
    exc_info[5] = ifsr;
    /* Best effort: ring/log state may itself be the fault site;
     * the exc_seen guard above prevents recursive reporting. */
    klogf("[EXC] kind=%u lr=%x spsr=%x far=%x dfsr=%x ifsr=%x stage=%x\n",
          (unsigned)kind, (unsigned)lr, (unsigned)spsr, (unsigned)far,
          (unsigned)dfsr, (unsigned)ifsr, (unsigned)exc_stage);
    log_flush_sync(200000U);
    for (;;) {}
}

static int ends_with_newline(const char *s) {
    if (s == NULL || s[0] == '\0') {
        return 0;
    }
    const char *p = s;
    while (p[1] != '\0') {
        p++;
    }
    return (*p == '\n');
}

void __attribute__((noreturn)) panic(const char *fmt, ...) {
    irq_fiq_disable();
    klogf("[PANIC] ");
    if (fmt != NULL) {
        va_list ap;
        va_start(ap, fmt);
        kvlogf(fmt, ap);
        va_end(ap);
        if (!ends_with_newline(fmt)) {
            klogf("\n");
        }
    } else {
        klogf("(null)\n");
    }
    log_flush_sync(400000U);
    for (;;) {
        cpu_wfi();
    }
}
