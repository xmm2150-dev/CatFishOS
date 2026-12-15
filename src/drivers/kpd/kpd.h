/*
 * kpd.h - Keypad matrix driver (0xE4200000, ICU src 71) for GT-S5222.
 *
 * All register offsets, clock bits (SCU+0x10C0[14:13]), PCL pinmux slots
 * (0xE4800020/24/38/3C), and the 2x2 physical matrix map come from stock
 * CODE module key.c (0x4008F128..0x400901A4) and docs/KEYPAD.md.
 */
#ifndef CATFISHOS_KPD_H
#define CATFISHOS_KPD_H

#include "ipc.h"

#include <stdint.h>

#define KPD_OK          0
#define KPD_ERR_ARG    (-1)
#define KPD_ERR_BAD_ID (-2)

#define KPD_ID_EXPECTED 0x00004600U

enum kpd_key {
    KPD_KEY_NONE   = 0,
    KPD_KEY_HOME   = 1, /* matrix bit 0  (row 0, col 0; 0xE4200018 bit 0) */
    KPD_KEY_POWER  = 2, /* matrix bit 1  (row 0, col 1; 0xE4200018 bit 1) */
    KPD_KEY_VOL_UP = 3, /* matrix bit 40 (row 5, col 0; 0xE420001C bit 8) */
    KPD_KEY_VOL_DN = 4, /* matrix bit 41 (row 5, col 1; 0xE420001C bit 9) */
};

#define KPD_MASK_HOME   (1U << KPD_KEY_HOME)
#define KPD_MASK_POWER  (1U << KPD_KEY_POWER)
#define KPD_MASK_VOL_UP (1U << KPD_KEY_VOL_UP)
#define KPD_MASK_VOL_DN (1U << KPD_KEY_VOL_DN)

/* Configure clocks/pinmux/debounce, clear pending IRQs (IMSC stays 0 until
 * kpd_irq_enable(1)), allocate the IPC service port, and sample initial state. */
int kpd_init(void);

/* Override the destination IPC port receiving IPC_MSG_KEY_DOWN / UP
 * (defaults to IPC_PORT_INPUT). */
void kpd_set_target_port(ipc_port_t dst);

/* Enable or disable all 4 keypad controller IRQ lines (+0x84 IMSC). */
void kpd_irq_enable(int on);

/* ICU source 71 handler (register via icu_register(ICU_SRC_KPD, ...)).
 * Minimal ISR: acks KPD_ICR and posts IPC_MSG_IRQ_EVENT via ipc_send_from_isr. */
void kpd_irq_handler(uint32_t src);

/* Read raw active-LOW matrix scan registers (+0x18 lo, +0x1C hi). */
void kpd_read_raw(uint32_t *lo, uint32_t *hi);

/* Snapshot KPD PCL pinmux and run a transient manual-GPIO 2x2 matrix scan on
 * PCL[0/1/6/7] (driving one row LOW at a time, reading pulled-up columns), then
 * restore hardware KPD ALT mode0. Diagnostic helper for shell `kpd gpio`. */
uint32_t kpd_diag_gpio_scan(void);

/* Return live bitmask of currently pressed keys (KPD_MASK_*). */
uint32_t kpd_pressed_mask(void);

/* Human-readable key name ("HOME", "POWER", "VOL_UP", "VOL_DN"). */
const char *kpd_key_name(uint8_t key);

/* Diagnostic counters: total KPD IRQs taken and dropped IPC events. */
uint32_t kpd_irq_count(void);
uint32_t kpd_dropped_events(void);

#endif /* CATFISHOS_KPD_H */
