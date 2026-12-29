/*
 * pmu.c - MAX8985 PMIC/Charger (I2C 0x25) & PMB8815 12-bit ADC battery driver.
 *
 * Charger safety:
 *   - Never touches USB/UART mux regs (0x02, 0x13) or VTOUCH regs (0x0B, 0x0D)
 *     during init/poll so ram-boot USB enumeration and touchscreen stay intact.
 *   - Refuses charging when battery is absent or OVP is latched.
 *   - Automatically stops charging on cable detach, EOC, OVP, or battery removal.
 */
#include "pmu.h"

#include "board_power.h"
#include "mmio.h"

#include <stddef.h>
#include <stdint.h>

#define PMU_REG_DEVID      0x01U
#define PMU_REG_INT1       0x03U
#define PMU_REG_INT2       0x04U
#define PMU_REG_DEVTYPE1   0x09U
#define PMU_REG_DEVTYPE2   0x0AU
#define PMU_REG_GPO_CFG    0x0BU

#define PMU_INT_EOC_MASK   0x0004U
#define PMU_INT_OVP_SET    0x0040U
#define PMU_INT_OVP_CLR    0x4000U

#define PMU_SCU_ADC_PWR    (PMU_AFE_BASE + 0x220U) /* CODE sub_4004FB38: |= 0x600 */
#define PMU_BAT_PCL_REG    PCL_REG(74U) /* PCL 0x90 (0xE4800148): bit9=0 present, 1 absent */
#define PMU_BAT_PCL_ABSENT_BIT (1U << 9)
#define PMU_ADC_BASE       0xE4400000U
#define PMU_ADC_CLC        (PMU_ADC_BASE + 0x00U)
#define PMU_ADC_GLOBCTR    (PMU_ADC_BASE + 0x10U)
#define PMU_ADC_RSPR0      (PMU_ADC_BASE + 0x18U)
#define PMU_ADC_CHCTR      (PMU_ADC_BASE + 0x3CU)
#define PMU_ADC_INPCR0     (PMU_ADC_BASE + 0x6CU)
#define PMU_ADC_EVINFR     (PMU_ADC_BASE + 0x7CU)
#define PMU_ADC_RESR0      (PMU_ADC_BASE + 0xA0U)
#define PMU_ADC_GCR        (PMU_ADC_BASE + 0xE8U)

#define PMU_ADC_SPIN_MAX   10000U
#define PMU_VBAT_RING_SZ   16U /* match stock CODE sub_4011A0B4 (>> 4) */
#define PMU_VBAT_MIN_MV    2500U
#define PMU_VBAT_MAX_MV    4600U

struct pmu_reg_val {
    uint8_t reg;
    uint8_t val;
};

static const struct pmu_ops *s_ops;
static struct pmu_state      s_state;
static uint16_t              s_vbat_ring[PMU_VBAT_RING_SZ];
static uint8_t               s_vbat_count;
static uint8_t               s_vbat_idx;
static uint8_t               s_adc_bad_streak;
static uint8_t               s_gpo_master_users;
static uint8_t               s_gpo2_users;
static uint8_t               s_gpo1_users;

#ifdef CATFISHOS_HOST_TEST
static int      s_host_adc_rc;
static uint16_t s_host_adc_raw;

void pmu_host_set_adc_mock(int rc, uint16_t raw) {
    s_host_adc_rc = rc;
    s_host_adc_raw = raw;
}

void pmu_host_reset_state(void) {
    s_ops = NULL;
    s_host_adc_rc = PMU_OK;
    s_host_adc_raw = 0U;
    s_gpo_master_users = 0U;
    s_gpo2_users = 0U;
    s_gpo1_users = 0U;
    s_vbat_count = 0U;
    s_vbat_idx = 0U;
    s_adc_bad_streak = 0U;
    uint8_t *p = (uint8_t *)&s_state;
    for (size_t i = 0U; i < sizeof(s_state); i++) {
        p[i] = 0U;
    }
}
#endif

/* Stock GT-S5222 Li-Ion OCV table extracted from CODE 0x6349DA30+16 (mV).
 * Entries [54] (stock 3774) and [76] (stock 3900) are clamped to [53]/[75]
 * to eliminate empirical 1-2 mV dips and keep the curve strictly monotonic. */
static const uint16_t s_ocv_mv[101] = {
    3300U, 3432U, 3549U, 3574U, 3596U, 3609U, 3619U, 3623U, 3627U, 3630U,
    3632U, 3634U, 3636U, 3638U, 3650U, 3659U, 3662U, 3672U, 3680U, 3683U,
    3686U, 3690U, 3693U, 3695U, 3697U, 3702U, 3705U, 3707U, 3710U, 3712U,
    3713U, 3714U, 3715U, 3716U, 3717U, 3720U, 3722U, 3723U, 3725U, 3727U,
    3730U, 3733U, 3740U, 3742U, 3743U, 3746U, 3747U, 3749U, 3756U, 3760U,
    3762U, 3763U, 3769U, 3775U, 3775U, 3782U, 3787U, 3791U, 3793U, 3797U,
    3807U, 3812U, 3814U, 3824U, 3831U, 3835U, 3839U, 3849U, 3863U, 3865U,
    3873U, 3875U, 3878U, 3883U, 3891U, 3902U, 3902U, 3909U, 3916U, 3925U,
    3937U, 3938U, 3949U, 3952U, 3959U, 3970U, 3983U, 4002U, 4007U, 4014U,
    4021U, 4031U, 4033U, 4048U, 4057U, 4070U, 4072U, 4077U, 4086U, 4099U,
    4200U
};

static uint8_t pmu_decode_charger(uint16_t dev_raw) {
    switch (dev_raw) {
    case 0x0001U: return (uint8_t)PMU_CHG_USB;
    case 0x0002U: return (uint8_t)PMU_CHG_TA;
    case 0x0020U:
    case 0x0040U: return (uint8_t)PMU_CHG_JIG;
    case 0x0080U: return (uint8_t)PMU_CHG_CAR;
    default:      return (uint8_t)PMU_CHG_NONE;
    }
}

static int pmu_write_seq(const struct pmu_reg_val *seq, size_t count) {
    for (size_t i = 0U; i < count; i++) {
        int rc = pmu_reg_write(seq[i].reg, seq[i].val);
        if (rc != PMU_OK) {
            return rc;
        }
    }
    return PMU_OK;
}

static void pmu_reset_vbat_filter(void) {
    s_vbat_count = 0U;
    s_vbat_idx = 0U;
    s_adc_bad_streak = 0U;
    s_state.vbat_valid = 0U;
    s_state.vbat_mv = 0U;
    s_state.battery_pct = 0U;
}

static void pmu_sample_vbat(void) {
    uint16_t raw = 0U;
    if (pmu_adc_read_raw(s_state.adc_ch, &raw) != PMU_OK) {
        if (s_adc_bad_streak < 255U) {
            s_adc_bad_streak++;
        }
        if (s_adc_bad_streak >= 3U) {
            s_state.vbat_valid = 0U;
        }
        return;
    }
    s_state.vbat_raw = raw;
    uint16_t mv = pmu_adc_raw_to_mv(raw);
    if (mv < PMU_VBAT_MIN_MV || mv > PMU_VBAT_MAX_MV) {
        if (s_adc_bad_streak < 255U) {
            s_adc_bad_streak++;
        }
        if (s_adc_bad_streak >= 3U) {
            s_state.vbat_valid = 0U;
        }
        return;
    }

    s_adc_bad_streak = 0U;
    s_vbat_ring[s_vbat_idx] = mv;
    s_vbat_idx = (uint8_t)((s_vbat_idx + 1U) & (PMU_VBAT_RING_SZ - 1U));
    if (s_vbat_count < PMU_VBAT_RING_SZ) {
        s_vbat_count++;
    }

    uint32_t sum = 0U;
    for (uint8_t i = 0U; i < s_vbat_count; i++) {
        sum += (uint32_t)s_vbat_ring[i];
    }
    uint16_t avg_mv = (uint16_t)(sum / (uint32_t)s_vbat_count);
    s_state.vbat_mv = avg_mv;
    s_state.vbat_valid = 1U;
    s_state.battery_pct = pmu_mv_to_pct(avg_mv);
}

void pmu_set_ops(const struct pmu_ops *ops) {
    s_ops = ops;
}

int pmu_reg_read(uint8_t reg, uint8_t *val) {
    if (val == NULL) {
        return PMU_ERR_NOOPS;
    }
    if (s_ops == NULL || s_ops->i2c_write_read == NULL) {
        return PMU_ERR_NOOPS;
    }
    if (s_ops->i2c_write_read(PMU_I2C_ADDR, &reg, 1U, val, 1U) != 0) {
        return PMU_ERR_I2C;
    }
    return PMU_OK;
}

int pmu_reg_write(uint8_t reg, uint8_t val) {
    if (s_ops == NULL || s_ops->i2c_write == NULL) {
        return PMU_ERR_NOOPS;
    }
    uint8_t buf[2] = { reg, val };
    if (s_ops->i2c_write(PMU_I2C_ADDR, buf, 2U) != 0) {
        return PMU_ERR_I2C;
    }
    return PMU_OK;
}

int pmu_charger_enable(int enable) {
    if (!s_state.present) {
        return PMU_ERR_NOOPS;
    }
    if (!enable) {
        int rc = PMU_OK;
        if (s_state.chip_id == 0x80U) {
            static const struct pmu_reg_val dis_80[] = {
                { 0x05U, 0xA4U },
                { 0x06U, 0xA0U },
            };
            rc = pmu_write_seq(dis_80, 2U);
        }
        if (rc == PMU_OK) {
            rc = pmu_reg_write(0x0EU, 0x2DU);
        }
        if (rc == PMU_OK) {
            s_state.charging = 0U;
        }
        return rc;
    }

    if (!s_state.battery_ok || s_state.ovp) {
        s_state.charging = 0U;
        return PMU_ERR_NOBAT;
    }

    int rc;
    if (s_state.chip_id == 0x80U) {
        static const struct pmu_reg_val en_80[] = {
            { 0x05U, 0x00U }, { 0x06U, 0x00U }, { 0x0EU, 0x2FU },
            { 0x0FU, 0x0BU }, { 0x10U, 0xC5U }, { 0x11U, 0x00U },
            { 0x12U, 0x08U }, { 0x14U, 0x02U },
        };
        rc = pmu_write_seq(en_80, sizeof(en_80) / sizeof(en_80[0]));
    } else if (s_state.chip_id == 0x88U) {
        static const struct pmu_reg_val en_88[] = {
            { 0x0EU, 0x2FU }, { 0x0FU, 0x0BU }, { 0x10U, 0xC5U },
            { 0x11U, 0x00U }, { 0x12U, 0x08U },
        };
        rc = pmu_write_seq(en_88, sizeof(en_88) / sizeof(en_88[0]));
    } else if (s_state.chip_id == 0x90U) {
        static const struct pmu_reg_val en_90[] = {
            { 0x0EU, 0x2FU }, { 0x0FU, 0x0BU }, { 0x10U, 0xC5U },
            { 0x11U, 0x0FU }, { 0x12U, 0x08U },
        };
        rc = pmu_write_seq(en_90, sizeof(en_90) / sizeof(en_90[0]));
    } else {
        static const struct pmu_reg_val en_def[] = {
            { 0x0EU, 0x3BU }, { 0x0FU, 0x0BU }, { 0x10U, 0xC5U },
            { 0x11U, 0x05U }, { 0x12U, 0x08U },
        };
        rc = pmu_write_seq(en_def, sizeof(en_def) / sizeof(en_def[0]));
    }
    if (rc == PMU_OK) {
        s_state.charging = 1U;
    }
    return rc;
}

int pmu_set_user_charge(int enable) {
    s_state.user_disabled = enable ? 0U : 1U;
    if (!enable) {
        return pmu_charger_enable(0);
    }
    s_state.charge_full = 0U;
    if (s_state.charger_type != (uint8_t)PMU_CHG_NONE) {
        return pmu_charger_enable(1);
    }
    return PMU_OK;
}

int pmu_init(void) {
    if (s_ops == NULL || s_ops->i2c_write_read == NULL || s_ops->i2c_write == NULL) {
        return PMU_ERR_NOOPS;
    }

    uint8_t id = 0U;
    int rc = pmu_reg_read(PMU_REG_DEVID, &id);
    if (rc != PMU_OK) {
        s_state.present = 0U;
        return rc;
    }

    s_state.present = 1U;
    s_state.dev_id = id;
    s_state.chip_id = (uint8_t)(id & 0xF8U);
    s_state.vendor = (uint8_t)(id & 0x07U);
    s_state.adc_ch = PMU_ADC_CH_VBAT;
    s_state.charging = 0U;
    s_state.charge_full = 0U;
    s_state.ovp = 0U;
    s_state.user_disabled = 0U;
    pmu_reset_vbat_filter();

    pmu_poll();
    return PMU_OK;
}

void pmu_poll(void) {
    if (s_ops != NULL && s_ops->battery_present != NULL) {
        s_state.battery_ok = s_ops->battery_present() ? 1U : 0U;
    } else {
        s_state.battery_ok = 0U;
    }

    if (s_state.present) {
        uint8_t r09 = 0U, r0a = 0U, r03 = 0U, r04 = 0U;
        if (pmu_reg_read(PMU_REG_DEVTYPE1, &r09) == PMU_OK &&
            pmu_reg_read(PMU_REG_DEVTYPE2, &r0a) == PMU_OK) {
            s_state.dev_type_raw = (uint16_t)(((uint16_t)r0a << 8) | (uint16_t)r09);
            s_state.charger_type = pmu_decode_charger(s_state.dev_type_raw);
        }
        if (pmu_reg_read(PMU_REG_INT1, &r03) == PMU_OK &&
            pmu_reg_read(PMU_REG_INT2, &r04) == PMU_OK) {
            uint16_t intr = (uint16_t)(((uint16_t)r04 << 8) | (uint16_t)r03);
            s_state.last_intr = intr;
            if ((intr & PMU_INT_OVP_SET) != 0U) {
                s_state.ovp = 1U;
                (void)pmu_charger_enable(0);
            }
            if ((intr & PMU_INT_OVP_CLR) != 0U && (intr & PMU_INT_OVP_SET) == 0U) {
                s_state.ovp = 0U;
            }
            if ((intr & PMU_INT_EOC_MASK) != 0U) {
                /* Match stock CODE sub_4007F0DC: explicitly disable charger
                 * (0x0E = 0x2D) on EOC instead of leaving 0x3B latched. */
                s_state.charge_full = 1U;
                (void)pmu_charger_enable(0);
            }
        }

        if (!s_state.battery_ok || s_state.ovp) {
            if (s_state.charging) {
                (void)pmu_charger_enable(0);
            }
        } else if (s_state.charger_type == (uint8_t)PMU_CHG_NONE) {
            s_state.charge_full = 0U;
            if (s_state.charging) {
                (void)pmu_charger_enable(0);
            }
        } else if (!s_state.charge_full && !s_state.user_disabled && !s_state.charging) {
            (void)pmu_charger_enable(1);
        }
    }

    pmu_sample_vbat();
    if (s_state.charge_full && !s_state.charging &&
        s_state.vbat_valid && s_state.battery_pct < 96U) {
        /* Match stock CODE sub_4007EEC8: reset charger FSM (0x2D) before
         * clearing charge_full so the next enable cleanly writes 0x3B. */
        if (s_state.present && !s_state.user_disabled &&
            s_state.battery_ok && !s_state.ovp &&
            s_state.charger_type != (uint8_t)PMU_CHG_NONE) {
            (void)pmu_charger_enable(0);
        }
        s_state.charge_full = 0U;
    }
}

int pmu_battery_present(void) {
#if defined(CATFISHOS_HOST_TEST) && !defined(CATFISHOS_HOST_MMIO_HOOK)
    return 1;
#else
    return ((rd32(PMU_BAT_PCL_REG) & PMU_BAT_PCL_ABSENT_BIT) == 0U) ? 1 : 0;
#endif
}

const char *pmu_chg_name(uint8_t charger_type) {
    switch (charger_type) {
    case PMU_CHG_USB: return "USB";
    case PMU_CHG_TA:  return "TA";
    case PMU_CHG_JIG: return "JIG";
    case PMU_CHG_CAR: return "CAR";
    default:          return "NONE";
    }
}

void pmu_get_state(struct pmu_state *out) {
    if (out == NULL) {
        return;
    }
    *out = s_state;
}

void pmu_set_vbat_ch(uint8_t ch) {
    ch &= 0x0FU;
    if (s_state.adc_ch != ch) {
        s_state.adc_ch = ch;
        pmu_reset_vbat_filter();
    }
}

int pmu_adc_read_raw(uint8_t ch, uint16_t *out_raw) {
    if (out_raw == NULL) {
        return PMU_ERR_NOOPS;
    }
#ifdef CATFISHOS_HOST_TEST
    (void)ch;
    if (s_host_adc_rc != PMU_OK) {
        return s_host_adc_rc;
    }
    *out_raw = (uint16_t)(s_host_adc_raw & 0x0FFFU);
    return PMU_OK;
#else
    /* CODE sub_4004FB38: enable analog ADC supply bits in PMU SCU */
    static uint8_t s_adc_busy;
    uint32_t aflags = irq_save();
    if (s_adc_busy != 0U) {
        irq_restore(aflags);
        return PMU_ERR_ADC_TIMEOUT;
    }
    s_adc_busy = 1U;
    irq_restore(aflags);

    (void)mmio_rmw32(PMU_SCU_ADC_PWR, 0U, 0x600U);

    /* Enable ADC module clock (CLC: RMC=1, DISR=0) and wait DISS=0 */
    if (soc_clc_enable(PMU_ADC_CLC, SOC_CLC_RMC1, PMU_ADC_SPIN_MAX) != 0) {
        wr32(PMU_ADC_CLC, SOC_CLC_DISABLE);
        aflags = irq_save();
        s_adc_busy = 0U;
        irq_restore(aflags);
        return PMU_ERR_ADC_TIMEOUT;
    }
    uint32_t spin = 0U;

    /* Configure input prescaler, global control, and request source 0 */
    (void)mmio_rmw32(PMU_ADC_INPCR0, 0x00007F1FU, 0x0D01U);

    (void)mmio_rmw32(PMU_ADC_GCR, 0U, 0xC0000000U);
    (void)mmio_rmw32(PMU_ADC_RSPR0, 0U, 0x10000U);
    (void)mmio_rmw32(PMU_ADC_GLOBCTR, 0U, 1U);

    (void)mmio_rmw32(PMU_ADC_RSPR0, 0x30000000U, 0x06000000U);

    /* Channel select (ch[3:0]) and settling code 1 (5 us from 0x63519400) */
    (void)mmio_rmw32(PMU_ADC_CHCTR, 0x0000720FU | 0U,
                     0x01C30080U | (uint32_t)(ch & 0x0FU) | (1U << 12));

    /* Clear any stale completion flag before triggering conversion */
    wr32(PMU_ADC_EVINFR, 0x80U);
    mmio_barrier();

    /* Trigger conversion and wait for completion flag (bit 7 in EVINFR) */
    (void)mmio_rmw32(PMU_ADC_RSPR0, 0U, 0x80000000U);
    int rc = PMU_ERR_ADC_TIMEOUT;
    for (spin = 0U; spin < PMU_ADC_SPIN_MAX; spin++) {
        uint32_t ev = rd32(PMU_ADC_EVINFR);
        if ((ev & 0x80U) != 0U) {
            if ((ev & 0x10000000U) == 0U) {
                *out_raw = (uint16_t)(rd32(PMU_ADC_RESR0) & 0x0FFFU);
                rc = PMU_OK;
            }
            break;
        }
    }

    /* Clean teardown even on timeout / error */
    (void)mmio_rmw32(PMU_ADC_GLOBCTR, 1U, 0U);
    (void)mmio_rmw32(PMU_ADC_GCR, 0x40000000U, 0U);
    (void)mmio_rmw32(PMU_ADC_RSPR0, 0x10000U, 0U);
    (void)soc_clc_disable(PMU_ADC_CLC, PMU_ADC_SPIN_MAX);
    aflags = irq_save();
    s_adc_busy = 0U;
    irq_restore(aflags);
    return rc;
#endif
}

uint16_t pmu_adc_raw_to_mv(uint16_t raw) {
    /* Exact 32-bit reduction of CODE sub_40051FD6 + sub_40251D44 (0x6349D994):
     * pin_uv = 9375 * raw / 8; vbat_mv = 4473 * pin_uv / 2^20 = 41934375 * raw / 2^23.
     * Reduced to (raw * 327612 + 32768) >> 16 (max raw=4095 fits cleanly in u32). */
    uint32_t r = (uint32_t)(raw & 0x0FFFU);
    return (uint16_t)((r * 327612U + 32768U) >> 16);
}

uint8_t pmu_mv_to_pct(uint16_t mv) {
    if (mv <= s_ocv_mv[0]) {
        return 0U;
    }
    if (mv >= s_ocv_mv[100]) {
        return 100U;
    }
    uint8_t lo = 0U;
    uint8_t hi = 100U;
    while (lo < hi) {
        uint8_t mid = (uint8_t)(lo + ((uint8_t)(hi - lo + 1U) >> 1));
        if (s_ocv_mv[mid] <= mv) {
            lo = mid;
        } else {
            hi = (uint8_t)(mid - 1U);
        }
    }
    return lo;
}

int pmu_gpo_rail_set(uint8_t rail_bits, uint8_t user_bit, int enable) {
    if (s_ops == NULL || s_ops->i2c_write == NULL || s_ops->i2c_write_read == NULL) {
        return PMU_ERR_NOOPS;
    }
    static uint8_t s_gpo_busy;
    uint32_t gflags = irq_save();
    if (s_gpo_busy != 0U) {
        irq_restore(gflags);
        return PMU_ERR_I2C;
    }
    s_gpo_busy = 1U;
    uint8_t next_master = s_gpo_master_users;
    uint8_t next_gpo2   = s_gpo2_users;
    uint8_t next_gpo1   = s_gpo1_users;
    irq_restore(gflags);

    if ((rail_bits & BOARD_GPO_RAIL_MASTER) != 0U) {
        next_master = enable ? (uint8_t)(next_master | user_bit)
                             : (uint8_t)(next_master & ~user_bit);
    }
    if ((rail_bits & BOARD_GPO_RAIL_GPO2) != 0U) {
        next_gpo2 = enable ? (uint8_t)(next_gpo2 | user_bit)
                           : (uint8_t)(next_gpo2 & ~user_bit);
    }
    if ((rail_bits & BOARD_GPO_RAIL_GPO1) != 0U) {
        next_gpo1 = enable ? (uint8_t)(next_gpo1 | user_bit)
                           : (uint8_t)(next_gpo1 & ~user_bit);
    }

    uint8_t cur = 0U;
    int rc = pmu_reg_read(PMU_REG_GPO_CFG, &cur);
    if (rc != PMU_OK) {
        gflags = irq_save();
        s_gpo_busy = 0U;
        irq_restore(gflags);
        return rc;
    }
    uint8_t want = cur;
    if ((rail_bits & BOARD_GPO_RAIL_MASTER) != 0U) {
        want = (next_master != 0U) ? (uint8_t)(want | BOARD_GPO_RAIL_MASTER)
                                   : (uint8_t)(want & ~BOARD_GPO_RAIL_MASTER);
    }
    if ((rail_bits & BOARD_GPO_RAIL_GPO2) != 0U) {
        want = (next_gpo2 != 0U) ? (uint8_t)(want | BOARD_GPO_RAIL_GPO2)
                                 : (uint8_t)(want & ~BOARD_GPO_RAIL_GPO2);
    }
    if ((rail_bits & BOARD_GPO_RAIL_GPO1) != 0U) {
        want = (next_gpo1 != 0U) ? (uint8_t)(want | BOARD_GPO_RAIL_GPO1)
                                 : (uint8_t)(want & ~BOARD_GPO_RAIL_GPO1);
    }

    if (want != cur) {
        rc = pmu_reg_write(PMU_REG_GPO_CFG, want);
        if (rc != PMU_OK) {
            gflags = irq_save();
            s_gpo_busy = 0U;
            irq_restore(gflags);
            return rc;
        }
    }
    gflags = irq_save();
    s_gpo_master_users = next_master;
    s_gpo2_users = next_gpo2;
    s_gpo1_users = next_gpo1;
    s_gpo_busy = 0U;
    irq_restore(gflags);
    return PMU_OK;
}

uint8_t pmu_gpo_get_users(uint8_t rail_bit) {
    if (rail_bit == BOARD_GPO_RAIL_MASTER) {
        return s_gpo_master_users;
    }
    if (rail_bit == BOARD_GPO_RAIL_GPO2) {
        return s_gpo2_users;
    }
    if (rail_bit == BOARD_GPO_RAIL_GPO1) {
        return s_gpo1_users;
    }
    return 0U;
}
