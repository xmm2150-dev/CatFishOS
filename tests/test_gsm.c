/*
 * test_gsm.c - Host ASan/UBSan tests for RX-only GSMTU / TeakLite driver.
 */
#include "gsm_rx.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static uint32_t g_gsmtu[0x2000U / 4U];
static uint32_t g_dsp_d2a;
static uint16_t g_dsp_boot = 0x0D02U;
static uint16_t g_dsp_slot0[32];
static uint16_t g_dsp_slot1[32];
static uint32_t g_scu_trig;
static uint32_t g_scu_pulses;
static uint32_t g_rf_log[64];
static uint32_t g_rf_cnt;
static uint32_t g_tx_event_writes;

static void reset_hw(void) {
    memset(g_gsmtu, 0, sizeof(g_gsmtu));
    memset(g_dsp_slot0, 0, sizeof(g_dsp_slot0));
    memset(g_dsp_slot1, 0, sizeof(g_dsp_slot1));
    memset(g_rf_log, 0, sizeof(g_rf_log));
    g_gsmtu[GSMTU_CLC / 4U] = 0x00000003U; /* cold disabled */
    g_gsmtu[GSMTU_ID / 4U] = 0x00000400U;
    g_gsmtu[GSMTU_QB_CNT / 4U] = 0x00001234U;
    g_dsp_d2a = 0U;
    g_dsp_boot = 0x0D02U;
    g_scu_trig = 0U;
    g_scu_pulses = 0U;
    g_rf_cnt = 0U;
    g_tx_event_writes = 0U;
}

uint32_t host_mmio_rd32(uint32_t addr) {
    if (addr >= GSMTU_BASE && addr < GSMTU_BASE + 0x2000U) {
        return g_gsmtu[(addr - GSMTU_BASE) / 4U];
    }
    if (addr == GSM_DSP_D2A_STAT) {
        return g_dsp_d2a;
    }
    if (addr == GSM_DSP_SCU_TRIG) {
        return g_scu_trig;
    }
    return 0U;
}

void host_mmio_wr32(uint32_t addr, uint32_t val) {
    if (addr >= GSMTU_BASE && addr < GSMTU_BASE + 0x2000U) {
        uint32_t off = addr - GSMTU_BASE;
        g_gsmtu[off / 4U] = val;
        if (off == GSMTU_CLC && (val & 0x100U) != 0U) {
            g_gsmtu[off / 4U] = 0U;
        }
        if (off == GSMTU_RF_DATA) {
            if (g_rf_cnt < 64U) {
                g_rf_log[g_rf_cnt++] = val;
            }
            /* Simulate hardware clearing busy bit 16 after command shift. */
            g_gsmtu[GSMTU_RF_CMD / 4U] &= ~GSMTU_RF_BUSY_BIT;
        }
        /* Guard: ensure no PA/TX ramp bank writes occur (0xCD0). */
        if (off == 0x0CD0U) {
            g_tx_event_writes++;
        }
        return;
    }
    if (addr == GSM_DSP_SCU_TRIG) {
        if ((val & 3U) != 0U) {
            g_scu_pulses++;
        }
        g_scu_trig = val;
    }
}

uint16_t host_mmio_rd16(uint32_t addr) {
    if (addr == GSM_DSP_BOOT_SIG) {
        return g_dsp_boot;
    }
    if (addr >= GSM_DSP_SLOT0_BASE && addr < GSM_DSP_SLOT0_BASE + 56U) {
        return g_dsp_slot0[(addr - GSM_DSP_SLOT0_BASE) / 2U];
    }
    if (addr >= GSM_DSP_SLOT1_BASE && addr < GSM_DSP_SLOT1_BASE + 56U) {
        return g_dsp_slot1[(addr - GSM_DSP_SLOT1_BASE) / 2U];
    }
    return 0U;
}

void host_mmio_wr16(uint32_t addr, uint16_t val) {
    if (addr >= GSM_DSP_SLOT0_BASE && addr < GSM_DSP_SLOT0_BASE + 56U) {
        g_dsp_slot0[(addr - GSM_DSP_SLOT0_BASE) / 2U] = val;
        return;
    }
    if (addr >= GSM_DSP_SLOT1_BASE && addr < GSM_DSP_SLOT1_BASE + 56U) {
        g_dsp_slot1[(addr - GSM_DSP_SLOT1_BASE) / 2U] = val;
    }
}

static void test_pll_math(void) {
    struct gsm_pll_cfg c;

    assert(gsm_rx_arfcn_to_band(0U) == GSM_BAND_900);
    assert(gsm_rx_arfcn_to_band(124U) == GSM_BAND_900);
    assert(gsm_rx_arfcn_to_band(975U) == GSM_BAND_900);
    assert(gsm_rx_arfcn_to_band(1023U) == GSM_BAND_900);
    assert(gsm_rx_arfcn_to_band(512U) == GSM_BAND_DCS1800);
    assert(gsm_rx_arfcn_to_band(885U) == GSM_BAND_DCS1800);
    assert(gsm_rx_arfcn_to_band(128U) == GSM_BAND_850);
    assert(gsm_rx_arfcn_to_band(251U) == GSM_BAND_850);
    assert(gsm_rx_arfcn_to_band(33280U) == GSM_BAND_PCS1900);
    assert(gsm_rx_arfcn_to_band(500U) == GSM_BAND_INVALID);

    /* GSM 900 ARFCN 0 = 935.0 MHz (9350 / 65 = 143 r 55) */
    assert(gsm_rx_calc_pll(0U, &c) == GSM_RX_OK);
    assert(c.band == GSM_BAND_900);
    assert(c.freq_100khz == 9350U);
    assert(c.int_part == 143U);
    assert(c.frac_23 == ((0x00FC0FC1U * 55U + 64U) >> 7));
    assert(c.reg_c10 == (0x0800U | 0x2000U));
    assert(c.reg_d48 == (0x0800U | 0x4000U));

    /* E-GSM ARFCN 975 = 925.2 MHz */
    assert(gsm_rx_calc_pll(975U, &c) == GSM_RX_OK);
    assert(c.freq_100khz == 9252U);

    /* DCS 1800 ARFCN 512 = 1805.2 MHz (f_unit = 9026) */
    assert(gsm_rx_calc_pll(512U, &c) == GSM_RX_OK);
    assert(c.band == GSM_BAND_DCS1800);
    assert(c.freq_100khz == 18052U);
    assert(c.f_unit == 9026U);
    assert(c.reg_c10 == (512U | 0x1000U | 0x2000U));

    /* GSM 850 ARFCN 128 = 869.2 MHz */
    assert(gsm_rx_calc_pll(128U, &c) == GSM_RX_OK);
    assert(c.band == GSM_BAND_850);
    assert(c.freq_100khz == 8692U);

    /* PCS 1900 ARFCN 33280 (512 + 0x8000) = 1930.2 MHz */
    assert(gsm_rx_calc_pll(33280U, &c) == GSM_RX_OK);
    assert(c.band == GSM_BAND_PCS1900);
    assert(c.freq_100khz == 19302U);

    assert(gsm_rx_calc_pll(500U, &c) == GSM_RX_ERR_INVAL);
    assert(gsm_rx_dbm_to_gain_idx(0U) == 50U);
    assert(gsm_rx_dbm_to_gain_idx(70U) == 15U);
    assert(gsm_rx_dbm_to_gain_idx(120U) == 0U);
}

static void test_hw_flow_and_dsp(void) {
    struct gsm_rx_state st;
    struct gsm_pll_cfg pll;

    reset_hw();
    gsm_rx_set_tables(NULL);

    /* Wrong module ID fails fast without writing registers. */
    g_gsmtu[GSMTU_ID / 4U] = 0x00009900U;
    assert(gsm_rx_probe(&st) == GSM_RX_ERR_NO_HW);
    assert(gsm_rx_init() == GSM_RX_ERR_NO_HW);

    reset_hw();
    assert(gsm_rx_probe(&st) == GSM_RX_OK);
    assert(st.mod_id == 0x0400U);
    assert(st.dsp_boot_sig == 0x0D02U);
    assert(gsm_rx_tune_arfcn(10U, 70U, &pll) == GSM_RX_ERR_STATE);

    /* Init wakes CLC, clears 20 event slots to NOP, writes period 9999, loads 16 vendor words. */
    assert(gsm_rx_init() == GSM_RX_OK);
    assert(g_gsmtu[GSMTU_CLC / 4U] == 0U);
    assert(g_gsmtu[GSMTU_PERIOD / 4U] == GSMTU_FRAME_PERIOD);
    assert(g_gsmtu[GSMTU_IRQ_MASK / 4U] == 0U);
    assert(g_gsmtu[GSMTU_EVT_BASE / 4U] == GSMTU_EVT_NOP);
    assert(g_rf_cnt == 28U); /* 16 compact + 1 wake + 5*2 init_c + 1 afc */
    assert(g_rf_log[0] == 0x1544CB30U);
    assert(g_rf_log[15] == 0x1D000000U);
    assert(g_rf_log[16] == 0x00004800U);
    assert(g_rf_log[17] == 0x1C002805U);
    assert(g_rf_log[18] == 0x1D008000U);
    assert(g_rf_log[27] == (0x03000000U | (4096U << 4)));
    assert(g_tx_event_writes == 0U);

    /* Tune RX ARFCN 62 (GSM900 947.4 MHz) at -70 dBm -> gain idx 15 = 0x0274. */
    assert(gsm_rx_tune_arfcn(62U, 70U, &pll) == GSM_RX_OK);
    assert(pll.freq_100khz == 9474U);
    assert(g_gsmtu[GSMTU_EVT_RX_BAND0 / 4U] == pll.reg_c10);
    assert(g_gsmtu[GSMTU_EVT_RX_BAND1 / 4U] == pll.reg_d48);
    assert(g_gsmtu[GSMTU_EVT_PLL_HI / 4U] == pll.reg_e68);
    assert(g_gsmtu[GSMTU_EVT_PLL_LO / 4U] == pll.reg_e74);
    assert(g_gsmtu[GSMTU_EVT_RX_GAIN / 4U] == 0x0274U);
    assert(g_tx_event_writes == 0U);

    /* AFC write clamps to 13 bits. */
    assert(gsm_rx_set_afc(0x1234U, 0x40U) == GSM_RX_OK);
    assert(g_gsmtu[GSMTU_EVT_AFC / 4U] == GSMTU_EVT_NOP);
    assert(g_gsmtu[(GSMTU_EVT_AFC + 4U) / 4U] == (0x1234U << 4));
    assert(g_gsmtu[(GSMTU_EVT_AFC + 8U) / 4U] == (0x1U | 0x40U | 0x300U));

    /* Arm RX-only power-scan window at qb=1000, width=500 -> t_off=1500. */
    assert(gsm_rx_arm_rx_window(1000U, GSMTU_RX_WIN_LEN_QB) == GSM_RX_OK);
    assert(g_gsmtu[GSMTU_EVT_LEN / 4U] == GSMTU_EVT_WORDS);
    assert(g_gsmtu[GSMTU_EVT_QUEUE_OFF / 4U] == GSMTU_EVT_SENTINEL);
    assert(g_gsmtu[(GSMTU_EVT_QUEUE_OFF + GSMTU_RX_ON_IDX * 4U) / 4U] == 0xC600U);
    assert(g_gsmtu[(GSMTU_EVT_QUEUE_OFF + (GSMTU_RX_ON_IDX + 1U) * 4U) / 4U] == 1000U);
    assert(g_gsmtu[(GSMTU_EVT_QUEUE_OFF + GSMTU_RX_OFF_IDX * 4U) / 4U] == 0xC600U);
    assert(g_gsmtu[(GSMTU_EVT_QUEUE_OFF + (GSMTU_RX_OFF_IDX + 1U) * 4U) / 4U] == 1500U);
    assert(g_gsmtu[GSMTU_IRQ_MASK / 4U] == 3U);
    assert((g_gsmtu[GSMTU_REG_44 / 4U] & GSMTU_SLOT0_MASK) != 0U);
    assert(g_tx_event_writes == 0U);

    /* Stock RXLEV math: clamp((raw - 16*band - gain + 1760)/16, 0, 73). */
    assert(gsm_rx_calc_rxlev(0, 0, 0) == 73U);
    assert(gsm_rx_calc_rxlev(-1760, 0, 0) == 0U);
    assert(gsm_rx_calc_rxlev(-1280, 0, 0) == 30U);
    assert(gsm_rx_calc_rxlev(-1280, 160, 0) == 20U);

    /* DSP modem mailbox uses Slots 0/1 only and refuses busy pair. */
    assert(gsm_rx_dsp_cfg_rx_slot(3U, 1U, 0U, 0U, 9U) == GSM_RX_OK);
    assert(g_dsp_slot0[0] == GSM_DSP_CMD_RX_CFG);
    assert(g_dsp_slot0[2] == 3U);
    assert(g_dsp_slot0[3] == 1U);
    assert(g_scu_pulses == 1U);

    g_dsp_d2a = 1U; /* Slot 0 busy -> pick Slot 1 */
    assert(gsm_rx_dsp_disable_rx_slot(3U, 0U) == GSM_RX_OK);
    assert(g_dsp_slot1[0] == GSM_DSP_CMD_RX_CFG);
    assert(g_dsp_slot1[1] == 3U);
    assert(g_scu_pulses == 2U);

    g_dsp_d2a = 3U; /* Both Slots 0 & 1 busy -> fail fast */
    assert(gsm_rx_dsp_disable_rx_slot(3U, 0U) == GSM_RX_ERR_TIMEOUT);

    /* DSP not booted -> reject cleanly */
    g_dsp_d2a = 0U;
    g_dsp_boot = 0xFFFFU;
    assert(gsm_rx_dsp_cfg_rx_slot(3U, 1U, 0U, 0U, 9U) == GSM_RX_ERR_STATE);

    gsm_rx_stop();
    gsm_rx_get_state(&st);
    assert(st.initialized == 0U);
    assert(g_tx_event_writes == 0U);
}

int main(void) {
    test_pll_math();
    test_hw_flow_and_dsp();
    printf("PASS test_gsm\n");
    return 0;
}
