/*
 * icu.c - ICU driver: handler table, registration, enable/global.
 * Facts: docs/icu_0xE0000000.md; registration wrapper semantics from
 * CODE FUN_4008ebf4 -> FUN_401881f8 (src range 1..0x70 in CODE).
 */

#include "icu.h"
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

extern void icu_dispatcher(void);

void icu_install_vector(void) {
    /* ITCM IRQ slot: ldr pc, [pc, #-4] + literal (open_psi icu_probe). */
    wr32(0xFFFF0018U, 0xE51FF004U);
    wr32(0xFFFF001CU, (uint32_t)(uintptr_t)&icu_dispatcher);
    cp15_drain_write_buffer();
    cp15_inval_icache();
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

int icu_wait_ready(uint32_t spins, uint32_t *reg_out) {
    uint32_t v = 0U;
    while (spins != 0U) {
        v = rd32(ICU_BASE + 0x474U);
        if ((v >> 30) == 0U) {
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
    if (icu_src_valid(src) != 0) {
        return -1;
    }
    uint32_t addr = ICU_BASE + (src >> 5) * 4U;
    wr32(addr, rd32(addr) | (1U << (src & 31U)));
    return 0;
}

int icu_disable(uint32_t src) {
    if (icu_src_valid(src) != 0) {
        return -1;
    }
    uint32_t addr = ICU_BASE + (src >> 5) * 4U;
    wr32(addr, rd32(addr) & ~(1U << (src & 31U)));
    return 0;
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
    __asm__ volatile ("msr CPSR_c, %0" :: "r" (cpsr) : "memory");
}

uint32_t icu_active_source(void) {
    return rd32(ICU_ACTIVE_SRC) & 0xFFU;
}
