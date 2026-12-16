/*
 * tsp.h - Capacitive touchscreen driver (I2C 0x20, TSP_INT EINT id=9 / ICU 30).
 *
 * Cross-checked against stock CODE decompilation (uh:touch.c: sub_402288C8,
 * sub_40228C7C, sub_40228DF8, sub_4022F238, sub_4007ED7C) and schematic
 * GT-S5222 (VTOUCH_2.9V, TSP_SCL/SDA/INT).
 */
#ifndef CATFISHOS_TSP_H
#define CATFISHOS_TSP_H

#include "ipc.h"

#include <stdint.h>

#define TSP_OK              0
#define TSP_ERR_ARG        (-1)
#define TSP_ERR_NO_DEV     (-2)
#define TSP_ERR_IO         (-3)
#define TSP_ERR_NO_OPS     (-4)

#define TSP_I2C_ADDR7      0x20U /* 0x40 write / 0x41 read (CODE 0x40228E04) */
#define TSP_PMU_ADDR7      0x25U /* 0x4A write / 0x4B read (CODE 0x6038A515=74) */
#define TSP_WIDTH          240U
#define TSP_HEIGHT         320U

enum tsp_key {
    TSP_KEY_NONE  = 0,
    TSP_KEY_LEFT  = 1, /* reg 0xA0 bit 0 (kbuf=0x0001 down / 0x0100 up) */
    TSP_KEY_RIGHT = 2  /* reg 0xA0 bit 1 (kbuf=0x0002 down / 0x0200 up) */
};

const char *tsp_key_name(uint8_t key);

/* Transport/platform hooks injected by kernel/main.c so drivers remain
 * decoupled per docs/ARCHITECTURE.md (zero cross-driver #includes). */
struct tsp_ops {
    int  (*tsp_bus_init)(void);
    int  (*tsp_probe)(uint8_t addr7);
    int  (*tsp_write)(uint8_t addr7, const uint8_t *buf, uint32_t len);
    int  (*tsp_read)(uint8_t addr7, uint8_t *buf, uint32_t len);
    int  (*pmu_write)(uint8_t addr7, const uint8_t *buf, uint32_t len);
    int  (*pmu_write_read)(uint8_t addr7, const uint8_t *tx, uint32_t tx_len,
                           uint8_t *rx, uint32_t rx_len);
    void (*delay_ms)(uint32_t ms);
};

struct tsp_state {
    uint8_t  present;
    uint8_t  powered;
    uint8_t  pressed;
    uint8_t  irq_enabled;
    uint8_t  tkey_mask;
    uint8_t  storm_masked;
    uint16_t fw_ver;
    uint16_t x;
    uint16_t y;
    uint16_t last_status;
    uint16_t last_tkey_raw;
    uint32_t irq_hits;
    uint32_t samples;
    uint32_t i2c_errors;
    uint32_t dropped;
    uint32_t storm_masks;
};

void tsp_set_ops(const struct tsp_ops *ops);

/* Control VTOUCH_2.9V power rail via PMU I2C (MAX8985 regs 0x0B / 0x0D). */
int tsp_power(int on);

/* Initialize TSP: power-cycle if needed, probe 0x20, read reg 0x0013 fw ver,
 * configure TSP_INT PCL/EINT9, allocate IPC service port, start poll timer. */
int tsp_init(void);

/* Override destination IPC port for TOUCH_DOWN/MOVE/UP (default INPUT). */
void tsp_set_target_port(ipc_port_t dst);

/* Enable or disable EINT9 mask bit (SCU+0x2100 bit 5, 0x20). */
void tsp_irq_enable(int on);

/* Low-power display sleep helpers: mask IRQ + gate VTOUCH_2.9V rail. */
void tsp_suspend(void);
void tsp_resume_power(void);

/* ICU source 35 handler: masks & clears EINT9 and notifies tsp_svc. */
void tsp_irq_handler(uint32_t src);

/* Perform one synchronous I2C sample ([0x80,0x00] -> 10B -> [0x03,0x00]),
 * filling raw10 (if non-NULL) and updating state / emitting IPC events. */
int tsp_sample_once(uint8_t raw10[10]);

void tsp_get_state(struct tsp_state *out);

#endif /* CATFISHOS_TSP_H */
