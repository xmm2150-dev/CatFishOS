/*
 * i2c.h - GPIO bit-bang I2C master driver (PCL slot array 0xE4800020+4*slot).
 *
 * Bus assignments verified from stock CODE decompilation + scatter entry 11
 * (0x600C10F4/F8, 0x6009E954/58) and hardware dump scan_019:
 *   - I2C_BUS_TSP (0): SCL = PCL slot 4 (0xE4800030), SDA = PCL slot 5 (0xE4800034)
 *   - I2C_BUS_PMU (1): SCL = PCL slot 8 (0xE4800040), SDA = PCL slot 44 (0xE48000D0)
 */
#ifndef CATFISHOS_I2C_H
#define CATFISHOS_I2C_H

#include <stdint.h>

enum i2c_bus {
    I2C_BUS_TSP = 0,
    I2C_BUS_PMU = 1,
    I2C_BUS_COUNT = 2
};

#define I2C_OK             0
#define I2C_ERR_ARG       (-1)
#define I2C_ERR_NACK      (-2)
#define I2C_ERR_BUS_BUSY  (-3)

typedef void (*i2c_lock_fn_t)(void);

/* Wire kernel preemption lock/unlock callbacks around bit-bang transactions. */
void i2c_set_lock_hooks(i2c_lock_fn_t lock_fn, i2c_lock_fn_t unlock_fn);

/* Configure PCL SCL/SDA pads as I2C open-idle outputs and recover any stuck
 * slave holding SDA low (up to 9 SCL pulses + STOP). */
int i2c_init(enum i2c_bus bus);

/* Probe one 7-bit I2C address (0x08..0x77) via address+W ACK check. */
int i2c_probe(enum i2c_bus bus, uint8_t addr7);

/* Write len bytes (len >= 1) to 7-bit address addr7. */
int i2c_write(enum i2c_bus bus, uint8_t addr7, const uint8_t *buf, uint32_t len);

/* Read len bytes (len >= 1) from 7-bit address addr7. */
int i2c_read(enum i2c_bus bus, uint8_t addr7, uint8_t *buf, uint32_t len);

/* Combined write then repeated-START read (tx_len >= 1, rx_len >= 1). */
int i2c_write_read(enum i2c_bus bus, uint8_t addr7,
                   const uint8_t *tx, uint32_t tx_len,
                   uint8_t *rx, uint32_t rx_len);

/* Sample raw PCL words for SCL and SDA (for shell/bring-up diagnostics). */
int i2c_line_state(enum i2c_bus bus, uint32_t *scl_val, uint32_t *sda_val);

#endif /* CATFISHOS_I2C_H */
