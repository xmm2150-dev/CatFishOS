/*
 * pmu.h - MAX8985 PMIC/Charger (I2C 0x25) & PMB8815 12-bit ADC battery driver.
 *
 * Cross-checked against stock CODE (uh:fsa9590.c "MAXCHARGER": sub_401CC118,
 * sub_401CC4EC, sub_40090454, sub_40090424; ADC polled reader sub_40051FD6;
 * Li-Ion OCV lookup sub_4011A1FC & table 0x6349DA30+16).
 *
 * Architecture rule (docs/ARCHITECTURE.md): zero cross-driver #includes.
 * Platform bus and battery-detect callbacks are injected via `struct pmu_ops`.
 */
#ifndef CATFISHOS_PMU_H
#define CATFISHOS_PMU_H

#include <stdint.h>

#define PMU_I2C_ADDR        0x25U /* 7-bit MAX8985 address (8-bit 0x4A) */
#define PMU_ADC_CH_VBAT     8U    /* CODE 0x6349CC64: logical VBAT ch0 -> hw ch8 */

#define PMU_OK              0
#define PMU_ERR_NOOPS       (-1)
#define PMU_ERR_I2C         (-2)
#define PMU_ERR_ADC_TIMEOUT (-3)
#define PMU_ERR_NOBAT       (-4)

enum pmu_charger_type {
    PMU_CHG_NONE = 0,
    PMU_CHG_USB  = 1,
    PMU_CHG_TA   = 2,
    PMU_CHG_JIG  = 3,
    PMU_CHG_CAR  = 4
};

struct pmu_ops {
    int  (*i2c_write)(uint8_t addr7, const uint8_t *buf, uint32_t len);
    int  (*i2c_write_read)(uint8_t addr7, const uint8_t *tx, uint32_t tx_len,
                           uint8_t *rx, uint32_t rx_len);
    int  (*battery_present)(void);
    void (*delay_ms)(uint32_t ms);
};

struct pmu_state {
    uint8_t  present;       /* 1 if MAX8985 responded on reg 0x01 */
    uint8_t  dev_id;        /* raw reg 0x01 */
    uint8_t  chip_id;       /* dev_id & 0xF8U */
    uint8_t  vendor;        /* dev_id & 0x07U */
    uint8_t  battery_ok;    /* 1 if battery present via ops->battery_present() */
    uint8_t  charger_type;  /* enum pmu_charger_type */
    uint8_t  charging;      /* 1 when charger regs enabled and not EOC/OVP */
    uint8_t  charge_full;   /* EOC latched via INT1 bit 2 */
    uint8_t  ovp;           /* OVP latched via INT1 bit 6, cleared by INT2 bit 6 */
    uint8_t  user_disabled; /* 1 if user explicitly disabled charging */
    uint8_t  vbat_valid;    /* 1 if ADC read succeeded and in 2500..4600 mV */
    uint8_t  battery_pct;   /* 0..100 */
    uint8_t  adc_ch;        /* VBAT ADC channel (default 0) */
    uint16_t vbat_mv;       /* 4-sample moving average in mV */
    uint16_t vbat_raw;      /* last 12-bit ADC sample */
    uint16_t dev_type_raw;  /* (reg0A << 8) | reg09 */
    uint16_t last_intr;     /* (reg04 << 8) | reg03 */
};

void pmu_set_ops(const struct pmu_ops *ops);
int  pmu_init(void);
void pmu_poll(void);
int  pmu_charger_enable(int enable);
int  pmu_set_user_charge(int enable);
void pmu_get_state(struct pmu_state *out);

/* Battery presence via PCL 0x90 (0xE4800148 bit 9: 0=present, 1=absent). */
int         pmu_battery_present(void);
const char *pmu_chg_name(uint8_t charger_type);

int  pmu_reg_read(uint8_t reg, uint8_t *val);
int  pmu_reg_write(uint8_t reg, uint8_t val);
/* Idempotent consumer-bitmask arbiter for shared MAX8985 reg 0x0B rails. */
int  pmu_gpo_rail_set(uint8_t rail_bits, uint8_t user_bit, int enable);
uint8_t pmu_gpo_get_users(uint8_t rail_bit);

int      pmu_adc_read_raw(uint8_t ch, uint16_t *out_raw);
uint16_t pmu_adc_raw_to_mv(uint16_t raw);
uint8_t  pmu_mv_to_pct(uint16_t mv);
void     pmu_set_vbat_ch(uint8_t ch);

#ifdef CATFISHOS_HOST_TEST
void pmu_host_set_adc_mock(int rc, uint16_t raw);
void pmu_host_reset_state(void);
#endif

#endif /* CATFISHOS_PMU_H */
