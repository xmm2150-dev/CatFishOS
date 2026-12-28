/*
 * icu.h - ICU interrupt controller driver (0xE0000000).
 *
 * Register facts: docs/icu_0xE0000000.md (level A by code).  Exception
 * vectors live in ITCM at 0xFFFF0000 with SCTLR.V=1 (matching stock CODE
 * and open_psi), populated by icu_install_vector() from vector_table.
 */
#ifndef CATFISHOS_ICU_H
#define CATFISHOS_ICU_H

#include <stdint.h>

/* USB DWC2 OTG core ("USB_LISR" in CODE datapump.c:349 / "USB_HAL_ISR" in PSI). */
#define ICU_SRC_USB           9U
/* EINT id 9 external interrupt (TSP_INT in CODE 0x63492578[0x15]='m' ->
 * sub_40207290('m')=9 -> sub_40206F6C(9) matches 0x6006B7A0: bit 5, shift 10,
 * icu 30; array index [9] at 0x6006B7E0 is unrelated id=20 / icu=35). */
#define ICU_SRC_EINT9         30U
/* TeakLite DSP INT0..INT7 lines (SCU+0x2100 / +0x210C bits 0x0100 << n). */
#define ICU_SRC_DSP_INT0      34U
#define ICU_SRC_DSP_INT1      35U
#define ICU_SRC_DSP_INT2      36U
#define ICU_SRC_DSP_INT3      37U
#define ICU_SRC_DSP_INT6      40U
#define ICU_SRC_DSP_INT7      41U
/* CAPCOM timer0 overflow ("c0t0lisr" in CODE capcom_timer.c). */
#define ICU_SRC_CAPCOM_TIMER0 49U
/* CAPCOM0 channels 0..7 ("cc00lisr".."cc07lisr", CODE 0x60076294 + sub_40133CC0). */
#define ICU_SRC_CAPCOM_CC0    51U
/* Keypad controller ("KEY_int_lowisr" in CODE sub_4008F3C8 / docs/KEYPAD.md). */
#define ICU_SRC_KPD           71U
/* DCC/GRA display controller ("DCCERRLR"=93, "DCCCMDLR"=98, "DCCCFRMI"=99 in CODE). */
#define ICU_SRC_DCC_ERR       93U
/* SDMMC1 SDHCI microSD host controller (CODE sub_401CDE50, 0x60997FD8 = 96). */
#define ICU_SRC_SDMMC         96U
#define ICU_SRC_DCC_CMD       98U
#define ICU_SRC_DCC_FRM       99U
/* AHB write error ("AHB write error lisr" in CODE sub_4007DDB4). */
#define ICU_SRC_AHB_ERROR     103U

typedef void (*icu_handler_t)(uint32_t src);

/* Copy vector_table into ITCM (0xFFFF0000) and set SCTLR.V=1.  Call once. */
void icu_install_vector(void);

/* Install ITCM high vectors, wait ICU ready, and turn on global IRQ enable.
 * CPU IRQs stay masked until caller invokes irq_enable().  Returns 0 or -1. */
int icu_init(void);

/* Register handler for a source (1..0x70, the CODE wrapper's range).
 * Writes the priority word at 0xE0000050+src*4.  Returns 0 or -1. */
int icu_register(uint32_t src, icu_handler_t handler, uint8_t prio);

/* Split steps of icu_register(), for bring-up isolation (BRINGUP.md):
 * table_register touches RAM only (no MMIO); write_priority performs
 * the single MMIO priority write from the stored byte. */
int icu_table_register(uint32_t src, icu_handler_t handler, uint8_t prio);
void icu_write_priority(uint32_t src);

/* Raw status register +0x474 (vendor enable spins while bits 1:0
 * are set: IDA form `(v << 30) != 0`).  icu_wait_ready is a bounded
 * version for bring-up: 0 = bits cleared, -1 = timeout (*reg_out
 * receives the last sampled value when non-NULL). */
uint32_t icu_read_status(void);
int icu_wait_ready(uint32_t spins, uint32_t *reg_out);

/* Readback helpers for bring-up verification (write -> read pairs
 * logged in main.c; values feed docs/icu_0xE0000000.md hardware
 * verification): priority register, mask word, global enable. */
uint32_t icu_read_priority(uint32_t src);
uint32_t icu_read_mask_word(uint32_t src);
/* Raw mask word by index (0..5; src groups beyond the valid
 * 1..0x70 registration range live in words 4-5). */
uint32_t icu_read_mask_reg(uint32_t word);
/* Per-source dispatcher entry counter (incremented in asm before any
 * handler/threshold work; in-bounds sources 1..127 only).  Read by the
 * DEBUG heartbeat in main.c - the ISR itself only increments it. */
extern volatile uint32_t icu_dbg_hits[128];
uint32_t icu_total_irqs(void);
uint32_t icu_read_global(void);
/* Active priority register +0x488 (0 = no active interrupt). */
uint32_t icu_read_active_priority(void);
/* Priority threshold register +0x470 (low nibble used by dispatcher). */
uint32_t icu_read_threshold(void);
/* RAM table accessors for diagnostics: handler address / prio byte. */
uint32_t icu_table_handler(uint32_t src);
uint32_t icu_table_prio(uint32_t src);

/* Enable/disable a source via priority register (CODE sub_4018805C/7FF8):
 * writes stored prio (or 0) to 0xE0000050+src*4 and waits +0x474[1:0]==0.
 * Does NOT write 0xE0000000..+0x14 (which acts as software IRQ trigger). */
int icu_enable(uint32_t src);
int icu_disable(uint32_t src);

/* Global enable bit (+0x480 bit0 on) and CPU IRQ unmask (CPSR I bit). */
void icu_global_enable(int on);
void icu_cpu_irq_unmask(int unmask);

/* Current active source (+0x484 & 0xFF); useful in handlers/debugging. */
uint32_t icu_active_source(void);
/* Raw +0x484 word (unmasked) for bring-up snapshots: the masked
 * low byte alone hid the encoding when src read as 31 pre-unmask. */
uint32_t icu_read_active_source_raw(void);

/* Diagnostic stage breadcrumb printed by exc_report() on fault. */
void exc_set_stage(uint32_t stage);

struct icu_fault_ctx {
    uint32_t kind;
    uint32_t spsr;
    uint32_t lr;
    uint32_t far;
    uint32_t dfsr;
    uint32_t ifsr;
};

typedef void (*icu_usr_fault_fn)(const struct icu_fault_ctx *ctx);
typedef uint32_t (*icu_kstack_fn_t)(void);
void icu_set_usr_fault_handler(icu_usr_fault_fn fn, icu_kstack_fn_t kstack_fn);

#endif /* CATFISHOS_ICU_H */
