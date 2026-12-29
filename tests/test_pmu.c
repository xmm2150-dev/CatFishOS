/*
 * test_pmu.c - Host ASan/UBSan unit tests for MAX8985 charger & 12-bit ADC driver.
 */
#include "board_power.h"
#include "pmu.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static uint8_t  g_regs[256];
static uint8_t  g_wr_seen[256];
static int      g_bat_ok = 1;
static int      g_i2c_err = 0;
static uint32_t g_delay_calls;

static void reset_mock(uint8_t dev_id) {
    memset(g_regs, 0, sizeof(g_regs));
    memset(g_wr_seen, 0, sizeof(g_wr_seen));
    g_bat_ok = 1;
    g_i2c_err = 0;
    g_delay_calls = 0U;
    g_regs[0x01] = dev_id;
    /* Pre-seed mux / VTOUCH regs with sentinels to verify they stay untouched */
    g_regs[0x02] = 0xAAU;
    g_regs[0x0B] = 0x10U;
    g_regs[0x0D] = 0x88U;
    g_regs[0x13] = 0x55U;
    pmu_host_reset_state();
}

static int mock_i2c_write(uint8_t addr7, const uint8_t *buf, uint32_t len) {
    assert(addr7 == PMU_I2C_ADDR);
    if (g_i2c_err) {
        return -1;
    }
    assert(buf != NULL && len == 2U);
    g_regs[buf[0]] = buf[1];
    g_wr_seen[buf[0]] = 1U;
    return 0;
}

static int mock_i2c_write_read(uint8_t addr7, const uint8_t *tx, uint32_t tx_len,
                               uint8_t *rx, uint32_t rx_len) {
    assert(addr7 == PMU_I2C_ADDR);
    if (g_i2c_err) {
        return -1;
    }
    assert(tx != NULL && tx_len == 1U && rx != NULL && rx_len == 1U);
    rx[0] = g_regs[tx[0]];
    /* INT1 (0x03) and INT2 (0x04) are read-to-clear */
    if (tx[0] == 0x03U || tx[0] == 0x04U) {
        g_regs[tx[0]] = 0U;
    }
    return 0;
}

static int mock_bat_present(void) {
    return g_bat_ok;
}

static void mock_delay_ms(uint32_t ms) {
    (void)ms;
    g_delay_calls++;
}

static const struct pmu_ops g_ops = {
    .i2c_write       = mock_i2c_write,
    .i2c_write_read  = mock_i2c_write_read,
    .battery_present = mock_bat_present,
    .delay_ms        = mock_delay_ms
};

static void assert_mux_untouched(void) {
    assert(g_wr_seen[0x02] == 0U && g_regs[0x02] == 0xAAU);
    assert(g_wr_seen[0x0B] == 0U && g_regs[0x0B] == 0x10U);
    assert(g_wr_seen[0x0D] == 0U && g_regs[0x0D] == 0x88U);
    assert(g_wr_seen[0x13] == 0U && g_regs[0x13] == 0x55U);
}

static void test_chip_variants(void) {
    struct pmu_state st;

    /* Variant 1: chip_id == 0x80 */
    reset_mock(0x81U);
    g_regs[0x09] = 0x01U; /* USB */
    pmu_host_set_adc_mock(PMU_OK, 3300U); /* ~3867 mV */
    pmu_set_ops(&g_ops);
    assert(pmu_init() == PMU_OK);
    pmu_get_state(&st);
    assert(st.present == 1U && st.chip_id == 0x80U && st.vendor == 1U);
    assert(st.charger_type == PMU_CHG_USB && st.charging == 1U);
    assert(g_regs[0x05] == 0x00U && g_regs[0x06] == 0x00U && g_regs[0x0E] == 0x2FU &&
           g_regs[0x0F] == 0x0BU && g_regs[0x10] == 0xC5U && g_regs[0x11] == 0x00U &&
           g_regs[0x12] == 0x08U && g_regs[0x14] == 0x02U);
    assert_mux_untouched();

    assert(pmu_charger_enable(0) == PMU_OK);
    assert(g_regs[0x05] == 0xA4U && g_regs[0x06] == 0xA0U && g_regs[0x0E] == 0x2DU);
    assert_mux_untouched();

    /* Variant 2: chip_id == 0x88 */
    reset_mock(0x88U);
    g_regs[0x09] = 0x02U; /* TA */
    pmu_host_set_adc_mock(PMU_OK, 3300U);
    pmu_set_ops(&g_ops);
    assert(pmu_init() == PMU_OK);
    pmu_get_state(&st);
    assert(st.charger_type == PMU_CHG_TA && st.charging == 1U);
    assert(g_regs[0x0E] == 0x2FU && g_regs[0x0F] == 0x0BU && g_regs[0x10] == 0xC5U &&
           g_regs[0x11] == 0x00U && g_regs[0x12] == 0x08U);
    assert_mux_untouched();

    /* Variant 3: chip_id == 0x90 */
    reset_mock(0x92U);
    g_regs[0x09] = 0x20U; /* Jig USB */
    pmu_host_set_adc_mock(PMU_OK, 3300U);
    pmu_set_ops(&g_ops);
    assert(pmu_init() == PMU_OK);
    pmu_get_state(&st);
    assert(st.charger_type == PMU_CHG_JIG && st.charging == 1U);
    assert(g_regs[0x0E] == 0x2FU && g_regs[0x0F] == 0x0BU && g_regs[0x10] == 0xC5U &&
           g_regs[0x11] == 0x0FU && g_regs[0x12] == 0x08U);
    assert_mux_untouched();

    /* Variant 4: default (other chip_id, e.g. 0x98) */
    reset_mock(0x98U);
    g_regs[0x09] = 0x80U; /* Car kit USB */
    pmu_host_set_adc_mock(PMU_OK, 3300U);
    pmu_set_ops(&g_ops);
    assert(pmu_init() == PMU_OK);
    pmu_get_state(&st);
    assert(st.charger_type == PMU_CHG_CAR && st.charging == 1U);
    assert(g_regs[0x0E] == 0x3BU && g_regs[0x0F] == 0x0BU && g_regs[0x10] == 0xC5U &&
           g_regs[0x11] == 0x05U && g_regs[0x12] == 0x08U);
    assert_mux_untouched();
}

static void test_safety_and_state_machine(void) {
    struct pmu_state st;

    /* 1. Refuse charging when battery absent */
    reset_mock(0x88U);
    g_bat_ok = 0;
    g_regs[0x09] = 0x01U; /* USB */
    pmu_host_set_adc_mock(PMU_OK, 3200U);
    pmu_set_ops(&g_ops);
    assert(pmu_init() == PMU_OK);
    pmu_get_state(&st);
    assert(st.battery_ok == 0U && st.charging == 0U);
    assert(pmu_charger_enable(1) == PMU_ERR_NOBAT);
    assert(g_wr_seen[0x0E] == 0U);

    /* 2. Battery inserted -> auto-enable on poll -> cable detached -> auto-disable */
    g_bat_ok = 1;
    pmu_poll();
    pmu_get_state(&st);
    assert(st.charging == 1U && g_regs[0x0E] == 0x2FU);

    g_regs[0x09] = 0x00U;
    pmu_poll();
    pmu_get_state(&st);
    assert(st.charger_type == PMU_CHG_NONE && st.charging == 0U && g_regs[0x0E] == 0x2DU);

    /* 3. Reattach -> OVP latch disables charging -> OVP clear resumes */
    g_regs[0x09] = 0x01U;
    pmu_poll();
    pmu_get_state(&st);
    assert(st.charging == 1U);

    g_regs[0x03] = 0x40U; /* INT1 OVP set */
    pmu_poll();
    pmu_get_state(&st);
    assert(st.ovp == 1U && st.charging == 0U && g_regs[0x0E] == 0x2DU);

    pmu_poll(); /* Still OVP -> stays off */
    pmu_get_state(&st);
    assert(st.ovp == 1U && st.charging == 0U);

    g_regs[0x04] = 0x40U; /* INT2 bit 6 -> 0x4000 OVP clear */
    pmu_poll();
    pmu_get_state(&st);
    assert(st.ovp == 0U && st.charging == 1U);

    /* 4. EOC -> disables 0x0E (0x2D), sets charge_full=1, stays off until
     *    detach/reattach (at high VBAT) or recharge reset below 96%. */
    g_regs[0x03] = 0x04U; /* INT1 bit 2 EOC */
    pmu_host_set_adc_mock(PMU_OK, 840U); /* 4199 mV (~99%) */
    pmu_poll();
    pmu_get_state(&st);
    assert(st.charge_full == 1U && st.charging == 0U && g_regs[0x0E] == 0x2DU);
    pmu_poll();
    pmu_get_state(&st);
    assert(st.charge_full == 1U && st.charging == 0U && g_regs[0x0E] == 0x2DU);

    g_regs[0x09] = 0x00U; /* Detach clears charge_full */
    pmu_poll();
    g_regs[0x09] = 0x01U; /* Reattach resumes */
    pmu_poll();
    pmu_get_state(&st);
    assert(st.charge_full == 0U && st.charging == 1U && g_regs[0x0E] == 0x2FU);

    /* 4b. Below 96% after EOC -> resets 0x0E=0x2D, clears charge_full, next
     *     poll cleanly re-enables charging (0x2F) matching sub_4007EEC8. */
    g_regs[0x03] = 0x04U; /* INT1 bit 2 EOC */
    pmu_poll();
    pmu_get_state(&st);
    assert(st.charge_full == 1U && st.charging == 0U && g_regs[0x0E] == 0x2DU);
    pmu_host_set_adc_mock(PMU_OK, 700U); /* 3499 mV -> drops 4-sample avg < 96% */
    for (int i = 0; i < 8; i++) {
        pmu_poll();
    }
    pmu_get_state(&st);
    assert(st.charge_full == 0U && st.charging == 1U && g_regs[0x0E] == 0x2FU);

    /* 5. Explicit user disable stays off across polls until re-enabled */
    assert(pmu_set_user_charge(0) == PMU_OK);
    pmu_get_state(&st);
    assert(st.user_disabled == 1U && st.charging == 0U && g_regs[0x0E] == 0x2DU);
    pmu_poll();
    pmu_get_state(&st);
    assert(st.charging == 0U);
    assert(pmu_set_user_charge(1) == PMU_OK);
    pmu_get_state(&st);
    assert(st.user_disabled == 0U && st.charging == 1U);

    assert_mux_untouched();
}

static void test_adc_and_ocv(void) {
    /* ADC raw -> VBAT mV divider formula verification (CODE 0x6349D994) */
    assert(pmu_adc_raw_to_mv(0U) == 0U);
    assert(pmu_adc_raw_to_mv(660U) == 3299U);
    assert(pmu_adc_raw_to_mv(750U) == 3749U);
    assert(pmu_adc_raw_to_mv(840U) == 4199U);
    assert(pmu_adc_raw_to_mv(1023U) == 5114U);

    /* OCV lookup boundary and keypoint verification (CODE 0x6349DA30+16) */
    assert(pmu_mv_to_pct(3000U) == 0U);
    assert(pmu_mv_to_pct(3300U) == 0U);
    assert(pmu_mv_to_pct(3632U) == 10U);
    assert(pmu_mv_to_pct(3762U) == 50U);
    assert(pmu_mv_to_pct(3775U) == 54U); /* clamped [54]=3775U */
    assert(pmu_mv_to_pct(3902U) == 76U); /* clamped [76]=3902U */
    assert(pmu_mv_to_pct(4200U) == 100U);
    assert(pmu_mv_to_pct(4350U) == 100U);

    uint8_t prev = 0U;
    for (uint16_t mv = 3200U; mv <= 4300U; mv++) {
        uint8_t p = pmu_mv_to_pct(mv);
        assert(p >= prev && p <= 100U);
        prev = p;
    }

    /* 4-sample moving average & bad-sample / timeout handling */
    struct pmu_state st;
    reset_mock(0x88U);
    pmu_host_set_adc_mock(PMU_OK, 720U); /* 3599 mV */
    pmu_set_ops(&g_ops);
    assert(pmu_init() == PMU_OK);
    pmu_get_state(&st);
    assert(st.adc_ch == PMU_ADC_CH_VBAT);
    assert(st.vbat_valid == 1U && st.vbat_mv == 3599U);

    pmu_host_set_adc_mock(PMU_OK, 800U); /* 3999 mV */
    pmu_poll(); /* ring: 3599, 3999 -> avg 3799 */
    pmu_get_state(&st);
    assert(st.vbat_mv >= 3797U && st.vbat_mv <= 3801U);

    /* Out-of-range reading should not overwrite valid reading on first glitch */
    pmu_host_set_adc_mock(PMU_OK, 100U); /* 499 mV (< 2500 mV) */
    pmu_poll();
    pmu_get_state(&st);
    assert(st.vbat_valid == 1U && st.vbat_mv >= 3797U);

    /* 2 more bad/timeout reads -> marks vbat_valid = 0 */
    pmu_host_set_adc_mock(PMU_ERR_ADC_TIMEOUT, 0U);
    pmu_poll();
    pmu_poll();
    pmu_get_state(&st);
    assert(st.vbat_valid == 0U);
}

static void test_chg_names(void) {
    assert(strcmp(pmu_chg_name(PMU_CHG_NONE), "NONE") == 0);
    assert(strcmp(pmu_chg_name(PMU_CHG_USB), "USB") == 0);
    assert(strcmp(pmu_chg_name(PMU_CHG_TA), "TA") == 0);
    assert(strcmp(pmu_chg_name(PMU_CHG_JIG), "JIG") == 0);
    assert(strcmp(pmu_chg_name(PMU_CHG_CAR), "CAR") == 0);
    assert(strcmp(pmu_chg_name(0xFFU), "NONE") == 0);
}

static void test_gpo_refcount(void) {
    reset_mock(0x88U);
    g_regs[0x0B] = 0x02U; /* Preserve unrelated GPO1 bit */
    pmu_set_ops(&g_ops);
    board_power_set_gpo_handler(pmu_gpo_rail_set);

    assert(board_gpo_set(BOARD_GPO_RAIL_MASTER | BOARD_GPO_RAIL_GPO2, BOARD_GPO_USER_WIFI, 1) == 0);
    assert(g_regs[0x0B] == 0x13U);

    assert(board_gpo_set(BOARD_GPO_RAIL_MASTER | BOARD_GPO_RAIL_GPO2, BOARD_GPO_USER_BT, 1) == 0);
    assert(g_regs[0x0B] == 0x13U);

    /* Wi-Fi power down must keep GPO2 ON while BT still holds it. */
    assert(board_gpo_set(BOARD_GPO_RAIL_MASTER | BOARD_GPO_RAIL_GPO2, BOARD_GPO_USER_WIFI, 0) == 0);
    assert(g_regs[0x0B] == 0x13U);
    assert(pmu_gpo_get_users(BOARD_GPO_RAIL_GPO2) == BOARD_GPO_USER_BT);

    /* TSP toggling MASTER must not disturb GPO2 or GPO1. */
    assert(board_gpo_set(BOARD_GPO_RAIL_MASTER, BOARD_GPO_USER_TSP, 1) == 0);
    assert(board_gpo_set(BOARD_GPO_RAIL_MASTER, BOARD_GPO_USER_TSP, 0) == 0);
    assert(g_regs[0x0B] == 0x13U);

    /* Once BT also releases, both GPO2 and MASTER drop while GPO1 stays intact. */
    assert(board_gpo_set(BOARD_GPO_RAIL_MASTER | BOARD_GPO_RAIL_GPO2, BOARD_GPO_USER_BT, 0) == 0);
    assert(g_regs[0x0B] == 0x02U);
    assert(pmu_gpo_get_users(BOARD_GPO_RAIL_GPO2) == 0U);
    assert(pmu_gpo_get_users(BOARD_GPO_RAIL_MASTER) == 0U);

    board_power_set_gpo_handler(NULL);
}

int main(void) {
    test_chg_names();
    test_chip_variants();
    test_safety_and_state_machine();
    test_adc_and_ocv();
    test_gpo_refcount();
    printf("[PASS] test_pmu\n");
    return 0;
}
