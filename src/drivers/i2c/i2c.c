/*
 * i2c.c - GPIO bit-bang I2C master over PMB8815 PCL slot registers.
 *
 * Evidence from stock CODE:
 *   - Touch GPIO I2C (sub_400BA1D0..sub_400BA634, 0x600C10F4/F8):
 *     SCL = slot 4 (0xE4800030), SDA = slot 5 (0xE4800034);
 *     output = 0x1500 (LOW) / 0x1700 (HIGH), input = 0x1100 (read bit 9).
 *   - PMU GPIO I2C (sub_40183674..sub_40184AE4, 0x6009E954/58, PCL[0x8C..8E]):
 *     SCL = slot 8 (0xE4800040), SDA = slot 44 (0xE48000D0);
 *     output = 0x1500 (LOW) / 0x1700 (HIGH), input = 0x1300 (read bit 9).
 */

#include "i2c.h"
#include "delay.h"
#include "mmio.h"

#include <stddef.h>

#define PCL_BIT_DATA     (1U << 9)  /* 0x0200 */
#define PCL_OUT_LOW      0x1500U    /* 5376: GPIO output, level 0 */
#define PCL_OUT_HIGH     0x1700U    /* 5888: GPIO output, level 1 */
#define PCL_IN_TSP       0x1100U    /* 4352: TSP SDA input */
#define PCL_IN_PMU       0x1300U    /* 4864: PMU SDA input */

#define I2C_HALF_US      3U         /* ~150 kHz target; matches CODE 36..72 @ 26MHz */

struct i2c_bus_cfg {
    uint8_t  scl_slot;
    uint8_t  sda_slot;
    uint16_t sda_in_val;
};

static const struct i2c_bus_cfg s_bus_cfg[I2C_BUS_COUNT] = {
    /* I2C_BUS_TSP */ { 4U,  5U,  (uint16_t)PCL_IN_TSP },
    /* I2C_BUS_PMU */ { 8U,  44U, (uint16_t)PCL_IN_PMU }
};

static i2c_lock_fn_t s_lock_fn;
static i2c_lock_fn_t s_unlock_fn;
static volatile uint8_t s_bus_busy[I2C_BUS_COUNT];

static int i2c_bus_acquire(enum i2c_bus bus) {
    if (s_lock_fn != NULL) {
        s_lock_fn();
    }
    uint32_t flags = irq_save();
    if (s_bus_busy[(unsigned)bus] != 0U) {
        irq_restore(flags);
        if (s_unlock_fn != NULL) {
            s_unlock_fn();
        }
        return I2C_ERR_BUS_BUSY;
    }
    s_bus_busy[(unsigned)bus] = 1U;
    irq_restore(flags);
    return I2C_OK;
}

static void i2c_bus_release(enum i2c_bus bus) {
    uint32_t flags = irq_save();
    s_bus_busy[(unsigned)bus] = 0U;
    irq_restore(flags);
    if (s_unlock_fn != NULL) {
        s_unlock_fn();
    }
}

void i2c_set_lock_hooks(i2c_lock_fn_t lock_fn, i2c_lock_fn_t unlock_fn) {
    s_lock_fn = lock_fn;
    s_unlock_fn = unlock_fn;
}

static void scl_set(const struct i2c_bus_cfg *cfg, int high) {
    wr32(PCL_REG(cfg->scl_slot), high ? PCL_OUT_HIGH : PCL_OUT_LOW);
}

static void sda_set(const struct i2c_bus_cfg *cfg, int high) {
    wr32(PCL_REG(cfg->sda_slot), high ? PCL_OUT_HIGH : PCL_OUT_LOW);
}

static void sda_input(const struct i2c_bus_cfg *cfg) {
    wr32(PCL_REG(cfg->sda_slot), (uint32_t)cfg->sda_in_val);
}

static int sda_read(const struct i2c_bus_cfg *cfg) {
    return ((rd32(PCL_REG(cfg->sda_slot)) & PCL_BIT_DATA) != 0U) ? 1 : 0;
}

static const struct i2c_bus_cfg *get_cfg(enum i2c_bus bus) {
    if ((unsigned)bus >= I2C_BUS_COUNT) {
        return NULL;
    }
    return &s_bus_cfg[(unsigned)bus];
}

static void i2c_start_cond(const struct i2c_bus_cfg *cfg, int repeated) {
    if (repeated) {
        sda_set(cfg, 1);
        platform_udelay(1U);
        scl_set(cfg, 1);
        platform_udelay(I2C_HALF_US);
    } else {
        sda_set(cfg, 1);
        scl_set(cfg, 1);
        platform_udelay(I2C_HALF_US);
    }
    sda_set(cfg, 0);
    platform_udelay(I2C_HALF_US);
    scl_set(cfg, 0);
    platform_udelay(1U);
}

static void i2c_stop_cond(const struct i2c_bus_cfg *cfg) {
    sda_set(cfg, 0);
    platform_udelay(1U);
    scl_set(cfg, 1);
    platform_udelay(I2C_HALF_US);
    sda_set(cfg, 1);
    platform_udelay(I2C_HALF_US);
}

static int i2c_tx_byte(const struct i2c_bus_cfg *cfg, uint8_t b) {
    for (int bit = 7; bit >= 0; bit--) {
        sda_set(cfg, ((b >> (unsigned)bit) & 1U) != 0U);
        platform_udelay(1U);
        scl_set(cfg, 1);
        platform_udelay(I2C_HALF_US);
        scl_set(cfg, 0);
        platform_udelay(1U);
    }

    sda_input(cfg);
    platform_udelay(1U);
    scl_set(cfg, 1);
    platform_udelay(I2C_HALF_US);
    int nack = sda_read(cfg);
    scl_set(cfg, 0);
    platform_udelay(1U);
    sda_set(cfg, 0);
    return nack ? I2C_ERR_NACK : I2C_OK;
}

static uint8_t i2c_rx_byte(const struct i2c_bus_cfg *cfg, int send_ack) {
    uint8_t val = 0U;
    sda_input(cfg);
    for (int bit = 0; bit < 8; bit++) {
        platform_udelay(1U);
        scl_set(cfg, 1);
        platform_udelay(I2C_HALF_US);
        val = (uint8_t)((val << 1) | (uint8_t)sda_read(cfg));
        scl_set(cfg, 0);
        platform_udelay(1U);
    }
    sda_set(cfg, send_ack ? 0 : 1);
    platform_udelay(1U);
    scl_set(cfg, 1);
    platform_udelay(I2C_HALF_US);
    scl_set(cfg, 0);
    platform_udelay(1U);
    return val;
}

static int i2c_recover_bus(const struct i2c_bus_cfg *cfg) {
    /* Check for a slave holding SDA low, clock up to 9 cycles to release it. */
    scl_set(cfg, 1);
    sda_input(cfg);
    platform_udelay(I2C_HALF_US);
    for (int i = 0; i < 9 && sda_read(cfg) == 0; i++) {
        scl_set(cfg, 0);
        platform_udelay(I2C_HALF_US);
        scl_set(cfg, 1);
        platform_udelay(I2C_HALF_US);
    }
    int stuck = (sda_read(cfg) == 0);
    if (stuck) {
        /* Leave SDA as input so push-pull HIGH never shorts against a stuck slave. */
        scl_set(cfg, 1);
        sda_input(cfg);
        return I2C_ERR_BUS_BUSY;
    }
    i2c_stop_cond(cfg);
    scl_set(cfg, 1);
    sda_set(cfg, 1);
    return I2C_OK;
}

int i2c_init(enum i2c_bus bus) {
    const struct i2c_bus_cfg *cfg = get_cfg(bus);
    if (cfg == NULL) {
        return I2C_ERR_ARG;
    }
    int rc = i2c_bus_acquire(bus);
    if (rc != I2C_OK) {
        return rc;
    }
    rc = i2c_recover_bus(cfg);
    i2c_bus_release(bus);
    return rc;
}

static int i2c_ensure_idle(const struct i2c_bus_cfg *cfg) {
    scl_set(cfg, 1);
    sda_input(cfg);
    platform_udelay(I2C_HALF_US);
    if (sda_read(cfg) == 0) {
        return i2c_recover_bus(cfg);
    }
    return I2C_OK;
}

int i2c_probe(enum i2c_bus bus, uint8_t addr7) {
    const struct i2c_bus_cfg *cfg = get_cfg(bus);
    if (cfg == NULL || addr7 > 0x7FU) {
        return I2C_ERR_ARG;
    }
    int rc = i2c_bus_acquire(bus);
    if (rc != I2C_OK) {
        return rc;
    }
    if (i2c_ensure_idle(cfg) != I2C_OK) {
        i2c_bus_release(bus);
        return I2C_ERR_BUS_BUSY;
    }
    i2c_start_cond(cfg, 0);
    rc = i2c_tx_byte(cfg, (uint8_t)(addr7 << 1));
    i2c_stop_cond(cfg);
    i2c_bus_release(bus);
    return rc;
}

int i2c_write(enum i2c_bus bus, uint8_t addr7, const uint8_t *buf, uint32_t len) {
    const struct i2c_bus_cfg *cfg = get_cfg(bus);
    if (cfg == NULL || addr7 > 0x7FU || buf == NULL || len == 0U) {
        return I2C_ERR_ARG;
    }
    int rc = i2c_bus_acquire(bus);
    if (rc != I2C_OK) {
        return rc;
    }
    if (i2c_ensure_idle(cfg) != I2C_OK) {
        i2c_bus_release(bus);
        return I2C_ERR_BUS_BUSY;
    }
    i2c_start_cond(cfg, 0);
    rc = i2c_tx_byte(cfg, (uint8_t)(addr7 << 1));
    for (uint32_t i = 0U; rc == I2C_OK && i < len; i++) {
        rc = i2c_tx_byte(cfg, buf[i]);
    }
    i2c_stop_cond(cfg);
    i2c_bus_release(bus);
    return rc;
}

int i2c_read(enum i2c_bus bus, uint8_t addr7, uint8_t *buf, uint32_t len) {
    const struct i2c_bus_cfg *cfg = get_cfg(bus);
    if (cfg == NULL || addr7 > 0x7FU || buf == NULL || len == 0U) {
        return I2C_ERR_ARG;
    }
    int rc = i2c_bus_acquire(bus);
    if (rc != I2C_OK) {
        return rc;
    }
    if (i2c_ensure_idle(cfg) != I2C_OK) {
        i2c_bus_release(bus);
        return I2C_ERR_BUS_BUSY;
    }
    i2c_start_cond(cfg, 0);
    rc = i2c_tx_byte(cfg, (uint8_t)((addr7 << 1) | 1U));
    if (rc == I2C_OK) {
        for (uint32_t i = 0U; i < len; i++) {
            buf[i] = i2c_rx_byte(cfg, (i + 1U) < len);
        }
    }
    i2c_stop_cond(cfg);
    i2c_bus_release(bus);
    return rc;
}

int i2c_write_read(enum i2c_bus bus, uint8_t addr7,
                   const uint8_t *tx, uint32_t tx_len,
                   uint8_t *rx, uint32_t rx_len) {
    const struct i2c_bus_cfg *cfg = get_cfg(bus);
    if (cfg == NULL || addr7 > 0x7FU || tx == NULL || tx_len == 0U ||
        rx == NULL || rx_len == 0U) {
        return I2C_ERR_ARG;
    }
    int rc = i2c_bus_acquire(bus);
    if (rc != I2C_OK) {
        return rc;
    }
    if (i2c_ensure_idle(cfg) != I2C_OK) {
        i2c_bus_release(bus);
        return I2C_ERR_BUS_BUSY;
    }
    i2c_start_cond(cfg, 0);
    rc = i2c_tx_byte(cfg, (uint8_t)(addr7 << 1));
    for (uint32_t i = 0U; rc == I2C_OK && i < tx_len; i++) {
        rc = i2c_tx_byte(cfg, tx[i]);
    }
    if (rc == I2C_OK) {
        i2c_start_cond(cfg, 1);
        rc = i2c_tx_byte(cfg, (uint8_t)((addr7 << 1) | 1U));
        if (rc == I2C_OK) {
            for (uint32_t i = 0U; i < rx_len; i++) {
                rx[i] = i2c_rx_byte(cfg, (i + 1U) < rx_len);
            }
        }
    }
    i2c_stop_cond(cfg);
    i2c_bus_release(bus);
    return rc;
}

int i2c_line_state(enum i2c_bus bus, uint32_t *scl_val, uint32_t *sda_val) {
    const struct i2c_bus_cfg *cfg = get_cfg(bus);
    if (cfg == NULL) {
        return I2C_ERR_ARG;
    }
    if (scl_val != NULL) {
        *scl_val = rd32(PCL_REG(cfg->scl_slot));
    }
    if (sda_val != NULL) {
        *sda_val = rd32(PCL_REG(cfg->sda_slot));
    }
    return I2C_OK;
}
