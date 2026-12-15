/*
 * kpd.h - Keypad matrix driver (0xE4200000, ICU src 71) for GT-S5222.
 *
 * Event-driven over ICU source 71 + IPC service port (requires OSC32K / 32.768 kHz
 * active via rtc_init() before kpd_init()).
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

/* Initialize KPD clocks, CTRL timings, PCL pinmux, and IPC service port. */
int kpd_init(void);

/* Override destination port for IPC_MSG_KEY_DOWN/UP (defaults to IPC_PORT_INPUT). */
void kpd_set_target_port(ipc_port_t dst);

/* Enable or disable hardware KPD interrupts in KPD_IMSC. */
void kpd_irq_enable(int on);

/* ICU source 71 handler (register via icu_register(ICU_SRC_KPD, ...)). */
void kpd_irq_handler(uint32_t src);

/* Read raw active-LOW 64-bit scan state (0xE4200018 / 0xE420001C). */
void kpd_read_raw(uint32_t *lo, uint32_t *hi);

/* Return live bitmask of currently pressed keys (KPD_MASK_*). */
uint32_t kpd_pressed_mask(void);

/* Human-readable key name ("HOME", "POWER", "VOL_UP", "VOL_DN"). */
const char *kpd_key_name(uint8_t key);

/* Diagnostic counters: total KPD IRQs taken and dropped IPC events. */
uint32_t kpd_irq_count(void);
uint32_t kpd_dropped_events(void);

#endif /* CATFISHOS_KPD_H */
