/*
 * gsm_rx.c - Clean-room RX-only GSM/GSMTU driver for PMB8815 / XMM2150.
 *
 * All register offsets and calculations come from static analysis of the
 * stock GT-S5222 firmware (rf_gsmtu.c, rf_ctrl.c, dsp_modem.c).
 * No TX event programming, PA ramp control, or uplink DSP paths exist here.
 */
#include "gsm_rx.h"

#include "delay.h"
#include "mmio.h"

#include <stddef.h>

#define GSM_RF_WAIT_ITERS   2000U
#define GSM_PER_WAIT_ITERS  2000U
#define GSM_DSP_BOOT_MAGIC  0x0D02U
#define GSM_DSP_SCU_MASK    0x00000003U /* Slots 0 & 1 only (Slot 2 is audio) */

/* Stock band selector bits from seg11 0x6006ED20 (sub_405B70D0). */
static const uint16_t k_band_bits[4] = {
    0x0800U, /* GSM 900 */
    0x1000U, /* DCS 1800 */
    0x1800U, /* PCS 1900 */
    0x0000U  /* GSM 850 */
};

static struct gsm_rx_state s_st;
static const struct gsm_rf_tables *s_tbl;

static inline uint32_t gsm_rd(uint32_t off) {
    return rd32(GSMTU_BASE + off);
}

static inline void gsm_wr(uint32_t off, uint32_t val) {
    wr32(GSMTU_BASE + off, val);
}

static int gsm_wait_rf_idle(void) {
    for (uint32_t i = 0U; i < GSM_RF_WAIT_ITERS; i++) {
        if ((gsm_rd(GSMTU_RF_CMD) & GSMTU_RF_BUSY_BIT) == 0U) {
            return GSM_RX_OK;
        }
        platform_udelay(2U);
    }
    s_st.rf_timeouts++;
    return GSM_RX_ERR_TIMEOUT;
}

static int gsm_wait_per_idle(void) {
    for (uint32_t i = 0U; i < GSM_PER_WAIT_ITERS; i++) {
        if ((gsm_rd(GSMTU_PER_STAT) & GSMTU_RF_BUSY_BIT) == 0U) {
            return GSM_RX_OK;
        }
        platform_udelay(2U);
    }
    return GSM_RX_ERR_TIMEOUT;
}

static const struct gsm_rf_tables *gsm_active_tables(void) {
#if defined(CATFISHOS_HAS_GSM_VENDOR) && CATFISHOS_HAS_GSM_VENDOR
    if (s_tbl == NULL) {
        s_tbl = gsm_rx_vendor_tables();
    }
#endif
    return s_tbl;
}

void gsm_rx_set_tables(const struct gsm_rf_tables *tbl) {
    s_tbl = tbl;
    s_st.has_tables = (tbl != NULL) ? 1U : 0U;
}

uint32_t gsm_rx_arfcn_to_band(uint32_t arfcn) {
    /* Exact range checks from sub_405B7EF0 */
    if (arfcn >= 512U && arfcn <= 885U) {
        return GSM_BAND_DCS1800;
    }
    if (arfcn <= 124U || (arfcn >= 975U && arfcn <= 1023U)) {
        return GSM_BAND_900;
    }
    if (arfcn >= 128U && arfcn <= 251U) {
        return GSM_BAND_850;
    }
    if (arfcn >= 33280U && arfcn <= 33653U) {
        return GSM_BAND_PCS1900;
    }
    return GSM_BAND_INVALID;
}

uint32_t gsm_rx_dbm_to_gain_idx(uint32_t neg_dbm) {
    /* sub_405B6E18: idx = 50 - (neg_dbm >> 1), clamped to 0..50 */
    uint32_t half = neg_dbm >> 1;
    if (half >= 50U) {
        return 0U;
    }
    uint32_t idx = 50U - half;
    return (idx > 50U) ? 50U : idx;
}

uint32_t gsm_rx_calc_rxlev(int16_t raw_pwr, int16_t gain_off, int16_t band_off) {
    /* Stock sub_401F874C + sub_401F88BC: clamp((raw - 16*band - gain + 1760)/16, 0, 73). */
    int32_t v = (int32_t)raw_pwr - 16 * (int32_t)band_off - (int32_t)gain_off + 1760;
    if (v < 0) {
        return 0U;
    }
    int32_t rxlev = v / 16;
    return (rxlev > 73) ? 73U : (uint32_t)rxlev;
}

int gsm_rx_calc_pll(uint32_t arfcn, struct gsm_pll_cfg *out) {
    if (out == NULL) {
        return GSM_RX_ERR_INVAL;
    }
    uint32_t band = gsm_rx_arfcn_to_band(arfcn);
    if (band == GSM_BAND_INVALID) {
        return GSM_RX_ERR_INVAL;
    }

    uint32_t f_unit = 0U;
    uint32_t freq_100khz = 0U;
    switch (band) {
    case GSM_BAND_900:
        if (arfcn >= 975U) {
            f_unit = 9250U + 2U * (arfcn - 974U);
        } else {
            f_unit = 9250U + 2U * (arfcn + 50U);
        }
        freq_100khz = f_unit;
        break;
    case GSM_BAND_850:
        f_unit = 8690U + 2U * (arfcn - 127U);
        freq_100khz = f_unit;
        break;
    case GSM_BAND_DCS1800:
        /* Stock sub_405B70D0: 9025 + (arfcn - 511), in 200 kHz units */
        f_unit = 9025U + (arfcn - 511U);
        freq_100khz = 2U * f_unit;
        break;
    case GSM_BAND_PCS1900:
        /* Stock sub_405B70D0: 9650 + (arfcn - 33279), in 200 kHz units */
        f_unit = 9650U + (arfcn - 33279U);
        freq_100khz = 2U * f_unit;
        break;
    default:
        return GSM_RX_ERR_INVAL;
    }

    /* 26 MHz / 2 = 13 MHz reference -> f_vco / 13 MHz = q + r/65.
     * Stock: frac = (0x00FC0FC1U * r + 64U) >> 7 (2^23 * r / 65). */
    uint32_t q = f_unit / 65U;
    uint32_t r = f_unit % 65U;
    uint32_t frac = (0x00FC0FC1U * r + 64U) >> 7;
    uint32_t bb = k_band_bits[band];
    uint32_t ch = arfcn & 0x3FFU;

    out->band = band;
    out->freq_100khz = freq_100khz;
    out->f_unit = f_unit;
    out->int_part = (uint16_t)q;
    out->frac_23 = frac;
    out->reg_e68 = ((frac >> 15) & 0xFFU) | (q << 8) | 1U;
    out->reg_e74 = frac & 0xFFFFU;
    out->reg_c10 = ch | bb | 0x2000U;
    out->reg_d48 = ch | (bb & ~0x6000U) | 0x4000U;
    return GSM_RX_OK;
}

uint32_t gsm_rx_read_qb(void) {
    /* Double-read stability loop from sub_405B81A8 */
    uint32_t v2 = 0U;
    for (uint32_t i = 0U; i < 3U; i++) {
        uint32_t v1 = gsm_rd(GSMTU_QB_CNT);
        v2 = gsm_rd(GSMTU_QB_CNT);
        if (v1 <= v2 && (v2 - v1) < 10U) {
            break;
        }
    }
    uint32_t res = v2 & 0x7FFFU;
    s_st.qb_cnt = res;
    return res;
}

void gsm_rx_set_irq_mask(uint32_t mask) {
    gsm_wr(GSMTU_IRQ_MASK, mask);
}

uint32_t gsm_rx_irq_clear(uint32_t mask) {
    gsm_wr(GSMTU_IRQ_SEL, mask);
    uint32_t st = gsm_rd(GSMTU_IRQ_STAT);
    if ((st & mask) != 0U) {
        gsm_wr(GSMTU_IRQ_CLR, gsm_rd(GSMTU_IRQ_CLR) | mask);
    }
    s_st.irq_stat = st;
    return st;
}

int gsm_rx_probe(struct gsm_rx_state *out) {
    uint32_t clc = gsm_rd(GSMTU_CLC);
    uint32_t id = gsm_rd(GSMTU_ID);
    uint32_t period = gsm_rd(GSMTU_PERIOD);
    uint32_t irq_st = gsm_rd(GSMTU_IRQ_STAT);
    uint32_t qb = gsm_rx_read_qb();
    uint16_t dsig = rd16(GSM_DSP_BOOT_SIG);
    uint32_t d2a = rd32(GSM_DSP_D2A_STAT);

    s_st.probed = 1U;
    s_st.has_tables = (gsm_active_tables() != NULL) ? 1U : 0U;
    s_st.clc = clc;
    s_st.mod_id = (uint16_t)(id & 0xFFFFU);
    s_st.period = period;
    s_st.qb_cnt = qb;
    s_st.irq_stat = irq_st;
    s_st.dsp_boot_sig = dsig;
    s_st.dsp_d2a = d2a;

    if (out != NULL) {
        *out = s_st;
    }
    return ((id & 0x0000FF00U) == GSMTU_MOD_ID_EXPECT) ? GSM_RX_OK : GSM_RX_ERR_NO_HW;
}

int gsm_rx_rf_write_raw(uint32_t word) {
    gsm_wr(GSMTU_RF_CMD, GSMTU_RF_CMD_MODE);
    gsm_wr(GSMTU_RF_DATA, word);
    s_st.rf_writes++;
    return gsm_wait_rf_idle();
}

int gsm_rx_rf_write_ind(uint16_t addr, uint32_t val) {
    int rc = gsm_rx_rf_write_raw(GSMTU_RF_IND_ADDR + (uint32_t)addr);
    if (rc != GSM_RX_OK) {
        return rc;
    }
    return gsm_rx_rf_write_raw(GSMTU_RF_IND_DATA | (val & 0x00FFFFFFU));
}

int gsm_rx_init(void) {
    /* Verify GSMTU module ID before writing any peripheral register. */
    uint32_t id = gsm_rd(GSMTU_ID);
    s_st.mod_id = (uint16_t)(id & 0xFFFFU);
    if ((id & 0x0000FF00U) != GSMTU_MOD_ID_EXPECT) {
        return GSM_RX_ERR_NO_HW;
    }

    /* Wake module clock if disabled (CLC bit 0 = DISR). */
    if ((gsm_rd(GSMTU_CLC) & 0x1U) != 0U) {
        gsm_wr(GSMTU_CLC, 0x00000100U);
        platform_udelay(10U);
    }

    /* Mask IRQs during setup; keep strictly RX-only (no TX slots). */
    gsm_wr(GSMTU_IRQ_MASK, 0U);
    gsm_wr(GSMTU_REG_68, 1U);
    gsm_wr(GSMTU_REG_6C, 4U);
    gsm_wr(GSMTU_REG_70, 0x00020003U);
    gsm_wr(GSMTU_REG_44, 0x00100001U);
    gsm_wr(GSMTU_REG_24, 0x00007FFFU);
    gsm_wr(GSMTU_CTRL_10, 0x0000F00FU);

    /* Clear all 20 event RAM slots to NOP (0x47C) matching sub_405B67B8. */
    for (uint32_t i = 0U; i < 20U; i++) {
        gsm_wr(GSMTU_EVT_BASE + i * 12U, GSMTU_EVT_NOP);
    }

    /* Static non-TX sequencer defaults from sub_405B67B8. */
    gsm_wr(GSMTU_EVT_DEF_DC8 + 4U, 0x00008400U);
    gsm_wr(GSMTU_EVT_DEF_DC8 + 8U, 0x00001800U);
    gsm_wr(GSMTU_EVT_DEF_DC8 + 0U, GSMTU_EVT_NOP);
    gsm_wr(GSMTU_EVT_DEF_DD4 + 4U, 0x00008400U);
    gsm_wr(GSMTU_EVT_DEF_DD4 + 8U, 0x00001900U);
    gsm_wr(GSMTU_EVT_DEF_DD4 + 0U, GSMTU_EVT_NOP);
    gsm_wr(GSMTU_EVT_DEF_DE0 + 4U, 0x00008400U);
    gsm_wr(GSMTU_EVT_DEF_DE0 + 8U, 0x00001800U);
    gsm_wr(GSMTU_EVT_DEF_DE0 + 0U, GSMTU_EVT_NOP);
    gsm_wr(0x0E68U, 0x00008400U);
    gsm_wr(0x0E6CU, 0x00001800U);
    gsm_wr(0x0E64U, GSMTU_EVT_NOP);

    /* Additional non-TX tail defaults from sub_405B67B8. */
    gsm_wr(0x0D00U, 0x00000800U);
    gsm_wr(0x0CFCU, GSMTU_EVT_NOP);
    gsm_wr(0x0D04U, 0U);
    for (uint32_t i = 0U; i < 8U; i++) {
        uint32_t base = 0x0D44U + i * 12U;
        gsm_wr(base + 0U, GSMTU_EVT_NOP);
        gsm_wr(base + 4U, 0x00004000U);
        gsm_wr(base + 8U, 0U);
    }
    gsm_wr(0x0DA8U, 0x00004400U);
    gsm_wr(0x0DA4U, GSMTU_EVT_NOP);
    gsm_wr(0x0DACU, 0U);
    gsm_wr(0x0DC4U, 0x00000E00U);
    gsm_wr(0x0DBCU, GSMTU_EVT_NOP);
    gsm_wr(0x0DC0U, 0U);
    gsm_wr(0x0E00U, 0x00000100U);
    gsm_wr(0x0DF8U, GSMTU_EVT_NOP);
    gsm_wr(0x0DFCU, 0U);
    gsm_wr(0x0E60U, 0x00000100U);
    gsm_wr(0x0E58U, GSMTU_EVT_NOP);
    gsm_wr(0x0E5CU, 0U);

    /* Clear hardware event queue (510 words) and program length (sub_405AE608). */
    for (uint32_t i = 0U; i < GSMTU_EVT_WORDS; i += 3U) {
        gsm_wr(GSMTU_EVT_QUEUE_OFF + (i + 0U) * 4U, GSMTU_EVT_SENTINEL);
        gsm_wr(GSMTU_EVT_QUEUE_OFF + (i + 1U) * 4U, 0x00007FFFU);
        gsm_wr(GSMTU_EVT_QUEUE_OFF + (i + 2U) * 4U, 0U);
    }
    gsm_wr(GSMTU_IRQ_CTL_40, 0U);
    gsm_wr(GSMTU_EVT_LEN, GSMTU_EVT_WORDS);

    /* Program TDMA frame period (9999 = 10000 half-bits, 4.615 ms) and
     * default EP compare (2480 = 0x9B0, matching sub_405B8D48(-1, 0, 0)). */
    int rc = gsm_wait_per_idle();
    if (rc != GSM_RX_OK) {
        return rc;
    }
    gsm_wr(GSMTU_PERIOD, GSMTU_FRAME_PERIOD);
    gsm_wr(GSMTU_REG_28, 2480U);
    (void)gsm_rx_read_qb();

    /* Clear pending GSMTU IRQs (+0xF0 W1C) and unmask bits 2/10 (+0xE4 IMSC). */
    (void)gsm_rx_irq_clear(0x00000404U);

    /* Apply optional vendor compact RF init + RF wake (0x4800 + RF_INIT_C). */
    const struct gsm_rf_tables *tbl = gsm_active_tables();
    s_st.has_tables = (tbl != NULL) ? 1U : 0U;
    if (tbl != NULL && tbl->init_d08 != NULL) {
        for (uint32_t i = 0U; i < tbl->init_d08_len && i < 4U; i++) {
            uint32_t base = 0x0D08U + i * 12U;
            gsm_wr(base + 0U, 0x0000847CU);
            gsm_wr(base + 4U, tbl->init_d08[i] & 0xFFFFU);
            gsm_wr(base + 8U, tbl->init_d08[i] >> 16);
        }
    }
    gsm_wr(0x0DB0U, GSMTU_EVT_NOP);
    gsm_wr(0x0DB4U, 0x0E000000U);
    gsm_wr(0x0DB8U, 0x00000E00U);
    if (tbl != NULL && tbl->init_e04 != NULL) {
        for (uint32_t i = 0U; i < tbl->init_e04_len && i < 5U; i++) {
            uint32_t base = 0x0E04U + i * 12U;
            gsm_wr(base + 0U, (i < 4U) ? 0x0000847CU : GSMTU_EVT_NOP);
            gsm_wr(base + 4U, tbl->init_e04[i] & 0xFFFFU);
            gsm_wr(base + 8U, tbl->init_e04[i] >> 16);
        }
    }
    gsm_wr(0x0E40U, GSMTU_EVT_NOP);
    gsm_wr(0x0E44U, 0U);
    gsm_wr(0x0E48U, 0x00000746U);
    gsm_wr(0x0E4CU, 0x0000077CU);
    gsm_wr(0x0E50U, 0x0000009FU);
    gsm_wr(0x0E54U, 0U);
    gsm_wr(0x0DECU, GSMTU_EVT_NOP);
    gsm_wr(0x0DF0U, 0x000A1819U);
    gsm_wr(0x0DF4U, 0x00000D00U);
    if (tbl != NULL && tbl->init_compact != NULL) {
        for (uint32_t i = 0U; i < tbl->init_compact_len; i++) {
            rc = gsm_rx_rf_write_raw(tbl->init_compact[i]);
            if (rc != GSM_RX_OK) {
                return rc;
            }
        }
    }
    /* RF wake from standby (sub_405B7E6C: 0x4800 + sub_405ADE04 RF_INIT_C). */
    rc = gsm_rx_rf_write_raw(0x00004800U);
    if (rc != GSM_RX_OK) {
        return rc;
    }
    if (tbl != NULL && tbl->init_c != NULL) {
        for (uint32_t i = 0U; i < tbl->init_c_len; i++) {
            rc = gsm_rx_rf_write_ind(tbl->init_c[i].addr, tbl->init_c[i].val);
            if (rc != GSM_RX_OK) {
                return rc;
            }
        }
    }
    /* Mid-scale DCXO/AFC initial word (sub_405B6EC8). */
    rc = gsm_rx_rf_write_raw(0x03000000U | (4096U << 4));
    if (rc != GSM_RX_OK) {
        return rc;
    }

    s_st.initialized = 1U;
    s_st.clc = gsm_rd(GSMTU_CLC);
    s_st.period = gsm_rd(GSMTU_PERIOD);
    return GSM_RX_OK;
}

int gsm_rx_set_gain(uint32_t neg_dbm) {
    if (!s_st.initialized) {
        return GSM_RX_ERR_STATE;
    }
    uint32_t idx = gsm_rx_dbm_to_gain_idx(neg_dbm);
    const struct gsm_rf_tables *tbl = gsm_active_tables();
    uint16_t gain_reg = 0x0250U; /* Mid-range fallback when vendor LUT absent */
    if (tbl != NULL && tbl->rx_gain_lut != NULL && tbl->rx_gain_len > 0U) {
        uint32_t clamped = (idx < tbl->rx_gain_len) ? idx : (tbl->rx_gain_len - 1U);
        gain_reg = tbl->rx_gain_lut[clamped];
    }

    gsm_wr(GSMTU_EVT_RX_GAIN + 0U, (uint32_t)gain_reg);
    gsm_wr(GSMTU_EVT_RX_GAIN + 4U, 0x00000200U);
    s_st.gain_idx = (uint16_t)idx;
    s_st.gain_reg = gain_reg;
    return GSM_RX_OK;
}

int gsm_rx_tune_arfcn(uint32_t arfcn, uint32_t neg_dbm, struct gsm_pll_cfg *out) {
    if (!s_st.initialized) {
        return GSM_RX_ERR_STATE;
    }
    struct gsm_pll_cfg cfg;
    int rc = gsm_rx_calc_pll(arfcn, &cfg);
    if (rc != GSM_RX_OK) {
        return rc;
    }

    rc = gsm_rx_set_gain(neg_dbm);
    if (rc != GSM_RX_OK) {
        return rc;
    }

    /* Program RX-only band + fractional-N PLL slots (sub_405B70D0). */
    gsm_wr(GSMTU_EVT_RX_BAND0 + 0U, cfg.reg_c10);
    gsm_wr(GSMTU_EVT_RX_BAND0 + 4U, 0U);
    gsm_wr(GSMTU_EVT_RX_BAND1 + 0U, cfg.reg_d48);
    gsm_wr(GSMTU_EVT_RX_BAND1 + 4U, 0U);
    gsm_wr(GSMTU_EVT_PLL_HI + 0U, cfg.reg_e68);
    gsm_wr(GSMTU_EVT_PLL_HI + 4U, 0x00001800U);
    gsm_wr(GSMTU_EVT_PLL_LO + 0U, cfg.reg_e74);
    gsm_wr(GSMTU_EVT_PLL_LO + 4U, 0x00001900U);

    s_st.band = (uint8_t)cfg.band;
    s_st.arfcn = (uint16_t)arfcn;
    if (out != NULL) {
        *out = cfg;
    }
    return GSM_RX_OK;
}

int gsm_rx_arm_rx_window(uint16_t qb_start, uint16_t width_qb) {
    if (!s_st.initialized) {
        return GSM_RX_ERR_STATE;
    }
    const struct gsm_rf_tables *tbl = gsm_active_tables();
    if (tbl == NULL || tbl->rx_on_evt == NULL || tbl->rx_off_evt == NULL ||
        tbl->rx_on_evt_len < 3U || tbl->rx_off_evt_len < 3U) {
        return GSM_RX_ERR_NO_HW;
    }

    uint32_t t_on = (uint32_t)qb_start % (GSMTU_FRAME_PERIOD + 1U);
    uint32_t w = (width_qb == 0U) ? GSMTU_RX_WIN_LEN_QB : (uint32_t)width_qb;
    uint32_t t_off = (t_on + w) % (GSMTU_FRAME_PERIOD + 1U);
    uint32_t qbase = GSMTU_EVT_QUEUE_OFF;

    /* Fill all 170 triples (510 words) with disabled sentinel (sub_405AE608). */
    for (uint32_t i = 0U; i < GSMTU_EVT_WORDS; i += 3U) {
        gsm_wr(qbase + (i + 0U) * 4U, GSMTU_EVT_SENTINEL);
        gsm_wr(qbase + (i + 1U) * 4U, 0x00007FFFU);
        gsm_wr(qbase + (i + 2U) * 4U, 0U);
    }
    /* RX-ON at triple 16 (idx 48 = 0xE32018C0), word[1] patched with t_on. */
    for (uint32_t i = 0U; i < tbl->rx_on_evt_len; i++) {
        uint32_t v = (i == 1U) ? t_on : (uint32_t)tbl->rx_on_evt[i];
        gsm_wr(qbase + (GSMTU_RX_ON_IDX + i) * 4U, v);
    }
    /* RX-OFF at triple 23 (idx 69 = 0xE3201914), word[1] patched with t_off. */
    for (uint32_t i = 0U; i < tbl->rx_off_evt_len; i++) {
        uint32_t v = (i == 1U) ? t_off : (uint32_t)tbl->rx_off_evt[i];
        gsm_wr(qbase + (GSMTU_RX_OFF_IDX + i) * 4U, v);
    }

    gsm_wr(GSMTU_IRQ_CTL_40, 0U);
    gsm_wr(GSMTU_EVT_LEN, GSMTU_EVT_WORDS);

    /* Enable GSMTU timer/event block (+0x5C=3) and let +0x44 settle before
     * latching Slot 0 RX bit (0x08). Cold wakeup can take ~1 ms before bit 3
     * reads back set. */
    if (gsm_rd(GSMTU_IRQ_MASK) == 0U) {
        gsm_wr(GSMTU_IRQ_MASK, 3U);
        platform_udelay(200U);
    }
    for (uint32_t tries = 0U; tries < 10U; tries++) {
        gsm_wr(GSMTU_REG_44, gsm_rd(GSMTU_REG_44) | GSMTU_SLOT0_MASK);
        if ((gsm_rd(GSMTU_REG_44) & GSMTU_SLOT0_MASK) != 0U) {
            break;
        }
        platform_udelay(200U);
    }
    return GSM_RX_OK;
}

int gsm_rx_set_afc(uint16_t dac_13b, uint8_t flags) {
    if (!s_st.initialized) {
        return GSM_RX_ERR_STATE;
    }
    uint32_t dac = (uint32_t)(dac_13b & 0x1FFFU);
    gsm_wr(GSMTU_EVT_AFC + 0U, GSMTU_EVT_NOP);
    gsm_wr(GSMTU_EVT_AFC + 4U, dac << 4);
    gsm_wr(GSMTU_EVT_AFC + 8U, (dac >> 12) | (uint32_t)flags | 0x00000300U);
    s_st.afc_dac = (uint16_t)dac;
    return GSM_RX_OK;
}

void gsm_rx_stop(void) {
    if (s_st.initialized) {
        gsm_wr(GSMTU_IRQ_MASK, 0U);
        for (uint32_t i = 0U; i < 20U; i++) {
            gsm_wr(GSMTU_EVT_BASE + i * 12U, GSMTU_EVT_NOP);
        }
        gsm_wr(GSMTU_IRQ_CLR, 0U);
        gsm_wr(GSMTU_IRQ_SEL, 0x00000407U);
    }
    s_st.initialized = 0U;
}

void gsm_rx_get_state(struct gsm_rx_state *out) {
    if (out != NULL) {
        *out = s_st;
    }
}

uint32_t gsm_rx_dsp_read_d2a(void) {
    uint32_t v = rd32(GSM_DSP_D2A_STAT);
    s_st.dsp_d2a = v;
    return v;
}

int gsm_rx_dsp_send_modem_cmd(uint16_t cmd, const uint16_t *args, uint32_t n_args) {
    if (n_args > GSM_DSP_SLOT_MAX_ARGS || (n_args > 0U && args == NULL)) {
        return GSM_RX_ERR_INVAL;
    }
    if (rd16(GSM_DSP_BOOT_SIG) != GSM_DSP_BOOT_MAGIC) {
        return GSM_RX_ERR_STATE;
    }

    /* Use Slots 0/1 only (Slot 2 is reserved for audio_dsp.c). */
    uint32_t d2a = rd32(GSM_DSP_D2A_STAT);
    s_st.dsp_d2a = d2a;
    if ((d2a & GSM_DSP_SCU_MASK) == GSM_DSP_SCU_MASK) {
        return GSM_RX_ERR_TIMEOUT;
    }
    uint32_t slot = ((d2a & 1U) == 0U) ? 0U : 1U;
    uint32_t base = (slot == 0U) ? GSM_DSP_SLOT0_BASE : GSM_DSP_SLOT1_BASE;

    wr16(base, cmd);
    for (uint32_t i = 0U; i < n_args; i++) {
        wr16(base + 2U + i * 2U, args[i]);
    }

    /* Trigger DSP slot 0/1: 0xE3300010 + SCU+0x30 pulse (matches audio_dsp.c). */
    uint32_t bit = 1U << slot;
    wr32(GSM_DSP_BASE + 0x0010U, bit);
    uint32_t trig = rd32(GSM_DSP_SCU_TRIG);
    wr32(GSM_DSP_SCU_TRIG, trig | bit);
    wr32(GSM_DSP_SCU_TRIG, trig & ~bit);
    s_st.dsp_cmds++;
    return GSM_RX_OK;
}

int gsm_rx_dsp_cfg_rx_slot(uint16_t slot_id, uint16_t mode,
                           uint16_t a3, uint16_t a4, uint16_t a5) {
    /* Mirrors stock sub_40148060() -> cmd 7 (10 words incl. cmd). */
    uint16_t w[9];
    for (uint32_t i = 0U; i < 9U; i++) {
        w[i] = 0U;
    }
    w[0] = 0U;
    w[1] = slot_id;
    switch (mode) {
    case 1U:
        w[2] = 1U;
        break;
    case 2U:
        w[2] = 2U; w[3] = 6U; w[5] = a4; w[6] = a3;
        break;
    case 3U:
        w[2] = 2U; w[3] = 7U; w[5] = a4; w[6] = a3;
        break;
    case 4U:
        w[2] = 2U; w[3] = 4U; w[5] = a4; w[6] = a3;
        break;
    case 5U:
        w[2] = 2U; w[3] = 5U; w[5] = a4; w[6] = a3;
        break;
    default:
        return GSM_RX_ERR_INVAL;
    }
    w[7] = a5;
    w[8] = 1U;
    return gsm_rx_dsp_send_modem_cmd(GSM_DSP_CMD_RX_CFG, w, 9U);
}

int gsm_rx_dsp_disable_rx_slot(uint16_t slot_id, uint16_t arg) {
    /* Mirrors stock sub_40148114() -> cmd 7 (10 words incl. cmd). */
    uint16_t w[9] = { slot_id, arg, 0U, 0U, 0U, 0U, 0U, 0U, 1U };
    return gsm_rx_dsp_send_modem_cmd(GSM_DSP_CMD_RX_CFG, w, 9U);
}
