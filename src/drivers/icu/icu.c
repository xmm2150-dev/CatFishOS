/*
 * icu.c - ICU driver: handler table, registration, enable/global.
 * Facts: docs/icu_0xE0000000.md; registration wrapper semantics from
 * CODE FUN_4008ebf4 -> FUN_401881f8 (src range 1..0x70 in CODE).
 */

#include "icu.h"
#include "log.h"
#include "mmio.h"

#include <stddef.h>

#define ICU_PRIO_BASE    (ICU_BASE + 0x050U)
#define ICU_THRESHOLD    (ICU_BASE + 0x470U)
#define ICU_GLOBAL_EN    (ICU_BASE + 0x480U)
#define ICU_ACTIVE_SRC   (ICU_BASE + 0x484U)
#define ICU_MAX_SRC      0x70U

/* 8-byte vendor entry layout: +0 handler, +4 registered, +5 priority. */
struct icu_entry {
    uint32_t handler;
    uint8_t registered;
    uint8_t prio;
    uint16_t reserved;
};

_Static_assert(sizeof(struct icu_entry) == 8, "icu_entry must stay 8 bytes (dispatch asm strides by 8)");

/* Global (not static): referenced by literal in icu_dispatch.S. */
struct icu_entry icu_table[128];

extern const uint32_t __itcm_load_start__[];
extern const uint32_t __itcm_start__[];
extern const uint32_t __itcm_end__[];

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
    if ((spsr & 0x1FU) == 0x10U && s_usr_fault_fn != NULL && s_usr_kstack_fn != NULL) {
        uint32_t ktop = s_usr_kstack_fn();
        if (ktop != 0U) {
            struct icu_fault_ctx ctx = { kind, spsr, lr, far, dfsr, ifsr };
            exc_user_trampoline(ktop, &ctx, s_usr_fault_fn);
        }
    }
    if (exc_seen != 0U) {
        for (;;) {}
    }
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

void icu_install_vector(void) {
    /* Match stock CODE / open_psi: place the vector table + icu_dispatcher
     * (.itcm section, linked at VMA 0xFFFF0000) into ITCM with SCTLR.V=1
     * (bit 13).  Relies on ITCM 0xFFFF0000 already enabled by open_psi
     * board.c, avoiding unverified CP15 c9,c2,0 writes. */
    uint32_t words = (uint32_t)(__itcm_end__ - __itcm_start__);
    const uint32_t *src = __itcm_load_start__;
    uint32_t dst = (uint32_t)(uintptr_t)__itcm_start__;
    for (uint32_t i = 0U; i < words; i++) {
        wr32(dst + i * 4U, src[i]);
    }

    cp15_drain_write_buffer();
    cp15_inval_icache();
    cp15_write_c1(cp15_read_c1() | (1U << 13));
    cp15_prefetch_flush();
}

int icu_init(void) {
    icu_install_vector();
    if (icu_wait_ready(1000000U, NULL) != 0) {
        return -1;
    }
    icu_global_enable(1);
    return 0;
}

static int icu_src_valid(uint32_t src) {
    return (src >= 1U && src <= ICU_MAX_SRC) ? 0 : -1;
}

int icu_table_register(uint32_t src, icu_handler_t handler, uint8_t prio) {
    if (icu_src_valid(src) != 0 || handler == NULL) {
        return -1;
    }
    icu_table[src].handler = (uint32_t)(uintptr_t)handler;
    icu_table[src].registered = 1U;
    icu_table[src].prio = prio;
    return 0;
}

void icu_write_priority(uint32_t src) {
    if (icu_src_valid(src) != 0) {
        return;
    }
    wr32(ICU_PRIO_BASE + src * 4U, (uint32_t)icu_table[src].prio);
}

int icu_register(uint32_t src, icu_handler_t handler, uint8_t prio) {
    if (icu_table_register(src, handler, prio) != 0) {
        return -1;
    }
    icu_write_priority(src);
    return 0;
}

uint32_t icu_read_status(void) {
    return rd32(ICU_BASE + 0x474U);
}

uint32_t icu_read_priority(uint32_t src) {
    if (icu_src_valid(src) != 0) {
        return 0U;
    }
    return rd32(ICU_PRIO_BASE + src * 4U);
}

uint32_t icu_read_mask_word(uint32_t src) {
    if (icu_src_valid(src) != 0) {
        return 0U;
    }
    return rd32(ICU_BASE + (src >> 5) * 4U);
}

uint32_t icu_read_mask_reg(uint32_t word) {
    if (word > 5U) {
        return 0U;
    }
    return rd32(ICU_BASE + word * 4U);
}

volatile uint32_t icu_dbg_hits[128];

uint32_t icu_read_global(void) {
    return rd32(ICU_GLOBAL_EN);
}

uint32_t icu_read_active_priority(void) {
    return rd32(ICU_BASE + 0x488U);
}

uint32_t icu_read_threshold(void) {
    return rd32(ICU_THRESHOLD);
}

uint32_t icu_table_handler(uint32_t src) {
    if (icu_src_valid(src) != 0) {
        return 0U;
    }
    return icu_table[src].handler;
}

uint32_t icu_table_prio(uint32_t src) {
    if (icu_src_valid(src) != 0) {
        return 0U;
    }
    return (uint32_t)icu_table[src].prio;
}

uint32_t icu_total_irqs(void) {
    uint32_t total = 0U;
    for (uint32_t i = 1U; i < 128U; i++) {
        total += icu_dbg_hits[i];
    }
    return total;
}

int icu_wait_ready(uint32_t spins, uint32_t *reg_out) {
    /* Vendor enable (CODE sub_4018805C) spins while
     * (MEMORY[0xE0000474] << 30) != 0, i.e. while bits 1:0 of +0x474
     * are set - not bits 31:30 as previously assumed here. */
    uint32_t v = 0U;
    while (spins != 0U) {
        v = rd32(ICU_BASE + 0x474U);
        if ((v & 3U) == 0U) {
            if (reg_out != NULL) {
                *reg_out = v;
            }
            return 0;
        }
        spins--;
    }
    if (reg_out != NULL) {
        *reg_out = v;
    }
    return -1;
}

int icu_enable(uint32_t src) {
    if (icu_src_valid(src) != 0 || icu_table[src].prio == 0U) {
        return -1;
    }
    wr32(ICU_PRIO_BASE + src * 4U, (uint32_t)icu_table[src].prio);
    return icu_wait_ready(1000000U, NULL);
}

int icu_disable(uint32_t src) {
    if (icu_src_valid(src) != 0) {
        return -1;
    }
    wr32(ICU_PRIO_BASE + src * 4U, 0U);
    return icu_wait_ready(1000000U, NULL);
}

void icu_global_enable(int on) {
    if (on) {
        wr32(ICU_GLOBAL_EN, rd32(ICU_GLOBAL_EN) | 1U);
    } else {
        wr32(ICU_GLOBAL_EN, rd32(ICU_GLOBAL_EN) & ~1U);
    }
}

void icu_cpu_irq_unmask(int unmask) {
    uint32_t cpsr;
    __asm__ volatile ("mrs %0, CPSR" : "=r" (cpsr));
    if (unmask) {
        cpsr &= ~0x80U;
    } else {
        cpsr |= 0x80U;
    }
    /* Return via the stack, NOT bx lr: a pending IRQ is taken on
     * the instruction boundary right after the msr clears CPSR.I,
     * and the dispatcher exit leaves the saved SPSR in lr.  A leaf
     * `bx lr` here would jump to the CPSR value as an address
     * (stage-5 hang at unmask, deterministic with a pending
     * source).  Popping pc from the stack is immune: the IRQ
     * entry/exit preserves the stack slot. */
    __asm__ volatile (
        "stmfd sp!, {lr}\n\t"
        "msr CPSR_c, %0\n\t"
        "ldmfd sp!, {pc}\n\t"
        :: "r" (cpsr)
        : "memory");
    __builtin_unreachable();
}

uint32_t icu_active_source(void) {
    return rd32(ICU_ACTIVE_SRC) & 0xFFU;
}

uint32_t icu_read_active_source_raw(void) {
    return rd32(ICU_ACTIVE_SRC);
}
