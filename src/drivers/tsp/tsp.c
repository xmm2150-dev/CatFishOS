/*
 * tsp.c - Capacitive touchscreen driver for GT-S5222 (I2C 0x20, EINT id=9 / ICU 30).
 *
 * Register / sequence sources in stock CODE:
 *   - PMU VTOUCH_2.9V (sub_4022F238 / sub_4007ED7C): PMU slave 0x25 (8-bit 0x4A),
 *     reg 0x0B |= 0x10, 20 ms wait, reg 0x0D = 0x88 (on) / 0x48 (off).
 *   - Power-cycle on bring-up (TOUCH_TASK 0x40228E3E): ON -> 300ms -> OFF ->
 *     400ms -> ON (+ 200ms).
 *   - Touch I2C protocol (silabs_ts_work_func sub_402288C8 + Zinitix sub_40230D4C):
 *     write [0x13, 0x00] -> read 2B fw version;
 *     write [0x80, 0x00] -> 1ms -> read 10B (status[0..1], cnt[2], x[4..5], y[6..7]);
 *     if (status & 0x8000): write [0xA0, 0x00] -> 1ms -> read 2B key status;
 *     acknowledge interrupt with write [0x03, 0x00].
 *   - Interrupt: GPIO[0x15] -> 0x63492578[0x15]='m' -> sub_40207290('m')=9 ->
 *     sub_40206F6C(9) matches 0x6006B7A0 (entry index 5): id=9, mask=0x20
 *     (bit 5), shift=10 (bits[11:10] in SCU+0x500/03C/038), flags=1, icu=30;
 *     PCL[0xA2] = slot 10 (0xE4800048) m0=5.
 */

#include "tsp.h"
#include "board_power.h"
#include "delay.h"
#include "log.h"
#include "mmio.h"

#include <stddef.h>

#define TSP_INT_PCL_REG     PCL_REG(10U) /* 0xE4800048 */
#define TSP_INT_PCL_MODE_EINT 5U

#define EINT_TRIG_DEBOUNCE_REG (SCU_BASE + 0x038U) /* 0xE4900038 (sub_40207118) */
#define EINT_TRIG_EDGE_REG     (SCU_BASE + 0x03CU) /* 0xE490003C (1=rise,2=fall,3=both) */
#define EINT_TRIG_LEVEL_REG    (SCU_BASE + 0x500U) /* 0xE4900500 (2=low, 3=high) */
#define TSP_EINT9_TRIG_SHIFT   10U                 /* 0x6006B7A0 + 8 = 10 */
#define TSP_EINT9_TRIG_MASK    (3U << TSP_EINT9_TRIG_SHIFT)
#define TSP_EINT9_LEVEL_LOW    (2U << TSP_EINT9_TRIG_SHIFT) /* sub_40228C7C -> mode 4 */

#define EINT_MASK_REG       (SCU_BASE + 0x2100U) /* 0xE4902100 */
#define EINT_STAT_REG       (SCU_BASE + 0x2104U) /* 0xE4902104 */
#define EINT_CLR_REG        (SCU_BASE + 0x210CU) /* 0xE490210C */
#define TSP_EINT9_BIT       (1U << 5)            /* 0x00000020 (0x6006B7A0+4) */

#define TSP_PMU_REG_LDO_CFG 0x0BU
#define TSP_PMU_REG_VTOUCH  0x0DU
#define TSP_PMU_VTOUCH_ON   0x88U
#define TSP_PMU_VTOUCH_OFF  0x48U

#define TSP_STORM_RETRY_MIN_MS 50U
#define TSP_STORM_RETRY_MAX_MS 500U
#define TSP_TIMER_STORM_CK     0x54535001U

static struct tsp_ops s_ops;
static int s_ops_ready;

static ipc_port_t s_tsp_svc_port = IPC_PORT_NONE;
static ipc_port_t s_tsp_dst_port = IPC_PORT_INPUT;
static uint32_t   s_storm_timer_id;
static uint32_t   s_io_err_streak;

static struct tsp_state s_state;
static volatile uint32_t s_isr_hits;

static void tsp_wait_ms(uint32_t ms) {
    if (s_ops_ready && s_ops.delay_ms != NULL) {
        s_ops.delay_ms(ms);
        return;
    }
    platform_mdelay(ms);
}

static uint16_t read_le16(const uint8_t *p) {
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint16_t clamp_coord(int16_t raw, uint16_t max_val) {
    if (raw <= 0) {
        return 0U;
    }
    if ((uint16_t)raw >= max_val) {
        return (uint16_t)(max_val - 1U);
    }
    return (uint16_t)raw;
}

static void tsp_emit(uint32_t msg_type, uint16_t x, uint16_t y, uint16_t status) {
    if (!ipc_is_initialized() || s_tsp_dst_port == IPC_PORT_NONE) {
        s_state.dropped++;
        return;
    }
    struct ipc_msg ev = {
        .type = msg_type,
        .src  = s_tsp_svc_port,
        .dst  = s_tsp_dst_port,
        .arg  = { (uint32_t)x, (uint32_t)y, (uint32_t)status, s_isr_hits }
    };
    if (ipc_send(s_tsp_dst_port, &ev) != IPC_OK) {
        s_state.dropped++;
    }
}

static int tsp_reg_read(uint8_t reg_lo, uint8_t *rx, uint32_t rx_len) {
    if (!s_ops_ready || s_ops.tsp_write == NULL || s_ops.tsp_read == NULL) {
        return TSP_ERR_NO_OPS;
    }
    uint8_t cmd[2] = { reg_lo, 0x00U };
    int rc = s_ops.tsp_write(TSP_I2C_ADDR7, cmd, 2U);
    if (rc != 0) {
        return TSP_ERR_IO;
    }
    tsp_wait_ms(1U);
    rc = s_ops.tsp_read(TSP_I2C_ADDR7, rx, rx_len);
    return (rc == 0) ? TSP_OK : TSP_ERR_IO;
}

static int tsp_clear_int(void) {
    if (!s_ops_ready || s_ops.tsp_write == NULL) {
        return TSP_ERR_NO_OPS;
    }
    static const uint8_t ack[2] = { 0x03U, 0x00U };
    return (s_ops.tsp_write(TSP_I2C_ADDR7, ack, 2U) == 0) ? TSP_OK : TSP_ERR_IO;
}

static void tsp_schedule_storm_retry(void) {
    if (s_storm_timer_id != 0U || s_tsp_svc_port == IPC_PORT_NONE || !ipc_is_initialized()) {
        return;
    }
    uint32_t shift = (s_io_err_streak > 4U) ? 4U : s_io_err_streak;
    uint32_t delay = TSP_STORM_RETRY_MIN_MS << shift;
    if (delay > TSP_STORM_RETRY_MAX_MS) {
        delay = TSP_STORM_RETRY_MAX_MS;
    }
    (void)ipc_timer_add(s_tsp_svc_port, delay, 0, TSP_TIMER_STORM_CK, &s_storm_timer_id);
}

static void tsp_svc_handler(const struct ipc_msg *msg, void *ctx) {
    (void)ctx;
    if (msg == NULL) {
        return;
    }
    if (msg->type == IPC_MSG_TIMER_ALARM && msg->arg[1] == TSP_TIMER_STORM_CK) {
        s_storm_timer_id = 0U;
    } else if (msg->type != IPC_MSG_IRQ_EVENT) {
        return;
    }
    if (!s_state.present || !s_state.irq_enabled) {
        s_state.storm_masked = 0U;
        return;
    }

    int rc = tsp_sample_once(NULL);
    if (rc == TSP_OK) {
        s_io_err_streak = 0U;
        s_state.storm_masked = 0U;
        (void)mmio_rmw32(EINT_MASK_REG, 0U, 0U); /* barrier */
        wr32(EINT_CLR_REG, TSP_EINT9_BIT);
        (void)mmio_rmw32(EINT_MASK_REG, 0U, TSP_EINT9_BIT);
        return;
    }

    if (s_io_err_streak < 1000U) {
        s_io_err_streak++;
    }
    if (s_state.storm_masked == 0U) {
        s_state.storm_masks++;
    }
    s_state.storm_masked = 1U;
    tsp_schedule_storm_retry();
}

void tsp_set_ops(const struct tsp_ops *ops) {
    if (ops == NULL) {
        s_ops_ready = 0;
        return;
    }
    s_ops = *ops;
    s_ops_ready = 1;
}

int tsp_power(int on) {
    if (!s_ops_ready || s_ops.pmu_write == NULL || s_ops.pmu_write_read == NULL) {
        return TSP_ERR_NO_OPS;
    }
    if (board_power_has_gpo_handler()) {
        if (board_gpo_set(BOARD_GPO_RAIL_MASTER, BOARD_GPO_USER_TSP, on ? 1 : 0) != 0) {
            return TSP_ERR_IO;
        }
    } else {
        uint8_t reg11_tx = TSP_PMU_REG_LDO_CFG;
        uint8_t reg11_val = 0U;
        int rc = s_ops.pmu_write_read(TSP_PMU_ADDR7, &reg11_tx, 1U, &reg11_val, 1U);
        if (rc != 0) {
            return TSP_ERR_IO;
        }
        uint8_t next_cfg = on ? (uint8_t)(reg11_val | 0x10U) : (uint8_t)(reg11_val & ~0x10U);
        uint8_t cfg[2] = { TSP_PMU_REG_LDO_CFG, next_cfg };
        if (s_ops.pmu_write(TSP_PMU_ADDR7, cfg, 2U) != 0) {
            return TSP_ERR_IO;
        }
    }
    tsp_wait_ms(20U);

    uint8_t pwr[2] = { TSP_PMU_REG_VTOUCH,
                       on ? (uint8_t)TSP_PMU_VTOUCH_ON : (uint8_t)TSP_PMU_VTOUCH_OFF };
    if (s_ops.pmu_write(TSP_PMU_ADDR7, pwr, 2U) != 0) {
        return TSP_ERR_IO;
    }
    s_state.powered = on ? 1U : 0U;
    return TSP_OK;
}

int tsp_sample_once(uint8_t raw10[10]) {
    if (!s_ops_ready) {
        return TSP_ERR_NO_OPS;
    }
    uint8_t buf[10];
    int rc = TSP_ERR_IO;
    for (int retry = 0; retry < 3; retry++) {
        rc = tsp_reg_read(0x80U, buf, (uint32_t)sizeof(buf));
        if (rc == TSP_OK) {
            break;
        }
    }
    if (rc != TSP_OK) {
        s_state.i2c_errors++;
        (void)tsp_clear_int();
        return rc;
    }
    if (raw10 != NULL) {
        for (uint32_t i = 0U; i < 10U; i++) {
            raw10[i] = buf[i];
        }
    }

    uint16_t status = read_le16(&buf[0]);
    uint8_t cnt = buf[2];
    int16_t raw_x = (int16_t)read_le16(&buf[4]);
    int16_t raw_y = (int16_t)read_le16(&buf[6]);
    s_state.last_status = status;
    s_state.samples++;

    if ((status & 0x8000U) != 0U) {
        uint8_t kbuf[2] = { 0U, 0U };
        int krc = tsp_reg_read(0xA0U, kbuf, 2U);
        if (krc != TSP_OK) {
            s_state.i2c_errors++;
            (void)tsp_clear_int();
            return krc;
        }
        uint16_t kraw = read_le16(kbuf);
        uint8_t down = kbuf[0] & 0x03U;
        uint8_t prev = s_state.tkey_mask;
        s_state.last_tkey_raw = kraw;
        s_state.tkey_mask = down;
        for (uint8_t bit = 0U; bit < 2U; bit++) {
            uint8_t m = (uint8_t)(1U << bit);
            if ((down & m) != 0U && (prev & m) == 0U) {
                tsp_emit(IPC_MSG_TOUCHKEY_DOWN, (uint16_t)(bit + 1U), 1U, kraw);
            } else if ((down & m) == 0U && (prev & m) != 0U) {
                tsp_emit(IPC_MSG_TOUCHKEY_UP, (uint16_t)(bit + 1U), 0U, kraw);
            }
        }
        /* Continue so a simultaneous finger-release (cnt == 0) is not dropped. */
        if (cnt != 0U) {
            (void)tsp_clear_int();
            return TSP_OK;
        }
    }

    if (cnt == 0U) {
        if (s_state.pressed) {
            s_state.pressed = 0U;
            tsp_emit(IPC_MSG_TOUCH_UP, s_state.x, s_state.y, status);
        }
    } else {
        uint16_t x = clamp_coord(raw_x, (uint16_t)TSP_WIDTH);
        uint16_t y = clamp_coord(raw_y, (uint16_t)TSP_HEIGHT);
        if (!s_state.pressed) {
            s_state.pressed = 1U;
            s_state.x = x;
            s_state.y = y;
            tsp_emit(IPC_MSG_TOUCH_DOWN, x, y, status);
        } else if (x != s_state.x || y != s_state.y) {
            s_state.x = x;
            s_state.y = y;
            tsp_emit(IPC_MSG_TOUCH_MOVE, x, y, status);
        }
    }
    (void)tsp_clear_int();
    return TSP_OK;
}

int tsp_init(void) {
    s_state.present = 0U;
    s_state.pressed = 0U;
    s_state.irq_enabled = 0U;
    s_state.tkey_mask = 0U;
    s_state.storm_masked = 0U;
    s_state.last_tkey_raw = 0U;
    s_state.fw_ver = 0U;
    s_state.samples = 0U;
    s_state.i2c_errors = 0U;
    s_state.dropped = 0U;
    s_state.storm_masks = 0U;
    s_isr_hits = 0U;
    s_io_err_streak = 0U;
    if (s_storm_timer_id != 0U) {
        (void)ipc_timer_cancel(s_storm_timer_id);
        s_storm_timer_id = 0U;
    }

    if (!s_ops_ready || s_ops.tsp_probe == NULL) {
        return TSP_ERR_NO_OPS;
    }

    /* Always power VTOUCH_2.9V on before probing 0x20: when unpowered,
     * TSP_SDA pull-up is dead (reads LOW), so probing prior to power-on
     * risks treating a floating-LOW bus as an I2C ACK or BUS_BUSY. */
    int pwr_rc = tsp_power(1);
    klog_dbg("[TSP] pwr_on rc=%d\n", pwr_rc);
    if (pwr_rc == TSP_OK) {
        tsp_wait_ms(200U);
    }
    if (s_ops.tsp_bus_init != NULL) {
        (void)s_ops.tsp_bus_init();
    }

    int probe_rc = s_ops.tsp_probe(TSP_I2C_ADDR7);
    if (probe_rc != 0 && pwr_rc == TSP_OK) {
        /* Match CODE TOUCH_TASK reset cycle if controller missed boot POR. */
        (void)tsp_power(0);
        tsp_wait_ms(300U);
        (void)tsp_power(1);
        tsp_wait_ms(250U);
        if (s_ops.tsp_bus_init != NULL) {
            (void)s_ops.tsp_bus_init();
        }
        probe_rc = s_ops.tsp_probe(TSP_I2C_ADDR7);
    }

    if (probe_rc != 0) {
        klog_info("[TSP] no ACK at I2C 0x20 (rc=%d, powered=%u)\n",
                  probe_rc, (unsigned)s_state.powered);
        return TSP_ERR_NO_DEV;
    }

    s_state.present = 1U;
    uint8_t ver[2] = { 0U, 0U };
    if (tsp_reg_read(0x13U, ver, 2U) == TSP_OK) {
        s_state.fw_ver = read_le16(ver);
    }
    (void)tsp_clear_int();

    /* Configure TSP_INT pin (PCL 0xA2 / slot 10 = EINT9 mode 5) and clear edge. */
    wr32(TSP_INT_PCL_REG, TSP_INT_PCL_MODE_EINT);
    if (rd32(EINT_CLR_REG) != 0xFFFFFFFFU) {
        wr32(EINT_CLR_REG, TSP_EINT9_BIT);
    }

    if (ipc_is_initialized()) {
        if (s_tsp_svc_port == IPC_PORT_NONE) {
            (void)ipc_port_alloc("tsp_svc", &s_tsp_svc_port);
        }
        if (s_tsp_svc_port != IPC_PORT_NONE) {
            (void)ipc_port_bind(s_tsp_svc_port, tsp_svc_handler, NULL);
        }
    }

    klog_info("[TSP] ready at I2C 0x20 fw=%x int_pcl=%x\n",
              (unsigned)s_state.fw_ver,
              (unsigned)rd32(TSP_INT_PCL_REG));
    return TSP_OK;
}

void tsp_set_target_port(ipc_port_t dst) {
    s_tsp_dst_port = dst;
}

void tsp_irq_enable(int on) {
    uint32_t cur = rd32(EINT_MASK_REG);
    if (cur == 0xFFFFFFFFU) {
        s_state.irq_enabled = 0U;
        return;
    }
    if (s_storm_timer_id != 0U) {
        (void)ipc_timer_cancel(s_storm_timer_id);
        s_storm_timer_id = 0U;
    }
    s_io_err_streak = 0U;
    s_state.storm_masked = 0U;
    if (on) {
        /* Configure EINT id=9 trigger before unmasking (CODE sub_40207118 via
         * sub_40228C7C(1) -> sub_40079568(0x15, 4)): mask first, program
         * active-LOW level on SCU+0x500 bits[11:10]=2 with edge/debounce=0,
         * clear any pending status, then unmask bit 5 (0x20) in SCU+0x2100. */
        (void)mmio_rmw32(EINT_MASK_REG, TSP_EINT9_BIT, 0U);
        (void)mmio_rmw32(EINT_TRIG_LEVEL_REG, TSP_EINT9_TRIG_MASK, TSP_EINT9_LEVEL_LOW);
        (void)mmio_rmw32(EINT_TRIG_EDGE_REG, TSP_EINT9_TRIG_MASK, 0U);
        (void)mmio_rmw32(EINT_TRIG_DEBOUNCE_REG, TSP_EINT9_TRIG_MASK, 0U);
        if (s_state.present) {
            (void)tsp_clear_int();
        }
        wr32(EINT_CLR_REG, TSP_EINT9_BIT);
        {
            uint32_t eflags = irq_save();
            s_state.irq_enabled = 1U;
            (void)mmio_rmw32(EINT_MASK_REG, 0U, TSP_EINT9_BIT);
            irq_restore(eflags);
        }
    } else {
        (void)mmio_rmw32(EINT_MASK_REG, TSP_EINT9_BIT, 0U);
        s_state.irq_enabled = 0U;
        s_state.pressed = 0U;
        s_state.tkey_mask = 0U;
    }
}

void tsp_suspend(void) {
    tsp_irq_enable(0);
    if (s_state.present && s_state.powered) {
        (void)tsp_power(0);
    }
}

void tsp_resume_power(void) {
    if (s_state.present && !s_state.powered) {
        (void)tsp_power(1);
    }
}

void tsp_irq_handler(uint32_t src) {
    s_isr_hits++;
    s_state.irq_hits = s_isr_hits;
    /* Mask EINT9 in ISR while TSP_INT remains asserted until thread context
     * clears it over I2C ([0x03,0x00]), avoiding level-IRQ storms. */
    uint32_t m = rd32(EINT_MASK_REG);
    if (m != 0xFFFFFFFFU) {
        wr32(EINT_MASK_REG, m & ~TSP_EINT9_BIT);
    }
    wr32(EINT_CLR_REG, TSP_EINT9_BIT);

    if (s_tsp_svc_port != IPC_PORT_NONE && ipc_is_initialized()) {
        struct ipc_msg ev = {
            .type = IPC_MSG_IRQ_EVENT,
            .src  = IPC_PORT_KERNEL,
            .dst  = s_tsp_svc_port,
            .arg  = { src, rd32(EINT_STAT_REG), s_isr_hits, 0U }
        };
        if (ipc_send_from_isr(s_tsp_svc_port, &ev) != IPC_OK) {
            /* Queue temporarily full: schedule recovery timer so EINT9 never stays dead. */
            tsp_schedule_storm_retry();
        }
    }
}

void tsp_get_state(struct tsp_state *out) {
    if (out != NULL) {
        uint32_t flags = irq_save();
        s_state.irq_hits = s_isr_hits;
        *out = s_state;
        irq_restore(flags);
    }
}

const char *tsp_key_name(uint8_t key) {
    switch (key) {
    case TSP_KEY_LEFT:  return "LEFT";
    case TSP_KEY_RIGHT: return "RIGHT";
    default:            return "UNKNOWN";
    }
}
