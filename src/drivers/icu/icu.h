/*
 * icu.h - ICU interrupt controller driver (0xE0000000).
 *
 * Register facts: docs/icu_0xE0000000.md (level A by code).  Vectors are
 * high (ITCM 0xFFFF0000): the open_psi agent already installed stub
 * vectors and set SCTLR.V before RAM_EXEC; we only replace the IRQ slot
 * (+0x18) with our dispatcher, the same trick open_psi's icu_probe uses.
 */
#ifndef OPEN_OS_ICU_H
#define OPEN_OS_ICU_H

#include <stdint.h>

/* CAPCOM timer channel 0 / timer 0 ("c0t0lisr" in CODE capcom_timer.c). */
#define ICU_SRC_CAPCOM_TIMER0 49U
/* AHB write error ("AHB write error lisr" in CODE sub_4007DDB4). */
#define ICU_SRC_AHB_ERROR     103U

typedef void (*icu_handler_t)(uint32_t src);

/* Point the ITCM IRQ slot (+0x18) at icu_dispatcher.  Call once. */
void icu_install_vector(void);

/* Register handler for a source (1..0x70, the CODE wrapper's range).
 * Writes the priority word at 0xE0000050+src*4.  Returns 0 or -1. */
int icu_register(uint32_t src, icu_handler_t handler, uint8_t prio);

/* Split steps of icu_register(), for bring-up isolation (BRINGUP.md):
 * table_register touches RAM only (no MMIO); write_priority performs
 * the single MMIO priority write from the stored byte. */
int icu_table_register(uint32_t src, icu_handler_t handler, uint8_t prio);
void icu_write_priority(uint32_t src);

/* Raw status register +0x474 (vendor enable spins on it before the
 * global enable: IDA form tests bits 31:30).  icu_wait_ready is a
 * bounded version for bring-up: 0 = bits cleared, -1 = timeout
 * (*reg_out receives the last sampled value when non-NULL). */
uint32_t icu_read_status(void);
int icu_wait_ready(uint32_t spins, uint32_t *reg_out);

/* Set/clear the source mask bit (0xE0000000+(src>>5)*4, bit src&31). */
int icu_enable(uint32_t src);
int icu_disable(uint32_t src);

/* Global enable bit (+0x480 bit0 on) and CPU IRQ unmask (CPSR I bit). */
void icu_global_enable(int on);
void icu_cpu_irq_unmask(int unmask);

/* Current active source (+0x484 & 0xFF); useful in handlers/debugging. */
uint32_t icu_active_source(void);

#endif /* OPEN_OS_ICU_H */
