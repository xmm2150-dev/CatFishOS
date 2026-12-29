/*
 * fmr.c - PMB8815 / X-GOLD 215 on-die FM Radio (0xE1600000) driver.
 *
 * Uses the embedded LZSS-compressed 12,288-byte FMR firmware (fmr_fw.c),
 * exact CODE register offsets (including 0x8750 frac-N), 9-bit VCO cap-bank
 * SAR (sub_4014CED8 / sub_4014FA54), and DSP analog bypass (cmd20 w6 |= 0x0100).
 */
#include "fmr.h"
#include "delay.h"
#include "mmio.h"

#include <stddef.h>
#include <string.h>

#define FMR_FW_LEN        12288U
#define FMR_REF_HZ        26000000U
#define FMR_IF_HZ         525000U

/* 16-bit DSP registers (0xE1602EB0..0xE1602FE4) */
#define FMR_R16_STOP      0x2EB0U /* 11952 */
#define FMR_R16_STOP_ACK  0x2EB2U /* 11954 */
#define FMR_R16_LO_SIDE   0x2EB6U /* 11958 */
#define FMR_R16_LO_C1     0x2EBCU /* 11964 */
#define FMR_R16_LO_C2     0x2EBEU /* 11966 */
#define FMR_R16_LO_ONE    0x2EC0U /* 11968: 1 during tune, 0xFFFC in post-tune ECC0 */
#define FMR_R16_LO_REF    0x2EC4U /* 11972 (32-bit) */
#define FMR_R16_LO_N      0x2EC8U /* 11976 (32-bit) */
#define FMR_R16_TRK_EN    0x2ED4U /* 12004: sub_4014D4C0(0/1) tracking/AFC enable */
#define FMR_R16_TRK_ACK   0x2ED6U /* 12006: cleared when tracking stopped */
#define FMR_R16_LIVE_RSSI 0x2EE8U /* 12008: sub_4014DAF4 live continuous RSSI */
#define FMR_R16_RSSI      0x2EEEU /* 12014: sub_4014DAD4 error/variance metric */
#define FMR_R16_AGC_2EF0  0x2EF0U /* 12016 */
#define FMR_R16_AGC_2EF2  0x2EF2U /* 12018 */
#define FMR_R16_V24_BASE  0x2EF4U /* 12020 */
#define FMR_R16_V23_BASE  0x2F14U /* 12052 */
#define FMR_R16_AGC_2F34  0x2F34U /* 12084 */
#define FMR_R16_AGC_2F36  0x2F36U /* 12086 */
#define FMR_R16_P_2F38    0x2F38U /* 12088: sub_4014F1CC */
#define FMR_R16_P_2F3A    0x2F3AU /* 12090: sub_4014F1CC */
#define FMR_R16_RSSI_GO   0x2F3CU /* 12092: sub_4014E800 start measurement */
#define FMR_R16_RSSI_MODE 0x2F3EU /* 12094: sub_4014E800 mode (1) */
#define FMR_R16_QUAL_1    0x2F44U /* 12100: sub_4014DAA0 quality 1 (0..15) */
#define FMR_R16_QUAL_2    0x2F46U /* 12102: sub_4014DAA0 quality 2 (0..15) */
#define FMR_R16_QUAL_3    0x2F48U /* 12104: sub_4014DAA0 quality 3 (0..1) */
#define FMR_R16_RSSI_2F4A 0x2F4AU /* 12106: sub_4014DAA0 real RSSI (dBuV - 72) */
#define FMR_R16_CMD_TRIG  0x2F4CU /* 12108 */
#define FMR_R16_MUTE      0x2F4EU /* 12110: 0=mute, 1=unmute */
#define FMR_R16_STEREO    0x2F50U /* 12112 */
#define FMR_R16_MODE      0x2F52U /* 12114 */
#define FMR_R16_VOL       0x2F54U /* 12116 */
#define FMR_R16_EN        0x2F58U /* 12120 */
#define FMR_R16_DEEMPH    0x2F5AU /* 12122 */
#define FMR_R16_GAIN_2F5C 0x2F5CU /* 12124 */
#define FMR_R16_GAIN_2F5E 0x2F5EU /* 12126 */
#define FMR_R16_GAIN_2F60 0x2F60U /* 12128 */
#define FMR_R16_P_2F64    0x2F64U /* 12132 */
#define FMR_R16_P_2F66    0x2F66U /* 12134 */
#define FMR_R16_P_2F68    0x2F68U /* 12136: sub_4014EF48 v3+60 */
#define FMR_R16_SM_2F78   0x2F78U /* 12152: sub_4014F38C stereo blend enable */
#define FMR_R16_SM_2F7A   0x2F7AU /* 12154: sub_4014F2C4 soft-mute enable */
#define FMR_R16_SM_2F7C   0x2F7CU /* 12156: sub_4014F38C stereo blend hi */
#define FMR_R16_SM_2F7E   0x2F7EU /* 12158: sub_4014F38C stereo blend lo */
#define FMR_R16_SM_2F80   0x2F80U /* 12160: sub_4014F38C stereo blend slope */
#define FMR_R16_SM_2F82   0x2F82U /* 12162: sub_4014F2C4 soft-mute threshold */
#define FMR_R16_SM_2F84   0x2F84U /* 12164: sub_4014F2C4 soft-mute slope */
#define FMR_R16_P_2F8E    0x2F8EU /* 12174 */
#define FMR_R16_STAT_2F92 0x2F92U /* 12178 */
#define FMR_R16_CTRL_2F94 0x2F94U /* 12180 */
#define FMR_R16_RING_2F9A 0x2F9AU /* 12186: sub_4014EBA4 ring start */
#define FMR_R16_RING_2F9C 0x2F9CU /* 12188: sub_4014EBA4 ring end */
#define FMR_R16_FREQ_2F9E 0x2F9EU /* 12190 */
#define FMR_R16_CTRL_2FA0 0x2FA0U /* 12192: sub_4014EBA4 ring rp */
#define FMR_R16_CTRL_2FA2 0x2FA2U /* 12194: sub_4014EBA4 ring wp */
#define FMR_R16_ID_2FA8   0x2FA8U /* 12200 (32-bit) */
#define FMR_R16_FLAG_2FB8 0x2FB8U /* 12216 */
#define FMR_R16_EVT_2FBA  0x2FBAU /* 12218: DSP event flags (bit 6 = RSSI ready) */
#define FMR_R16_ACK_2FBC  0x2FBCU /* 12220: host event ack */
#define FMR_R16_P_2FD0    0x2FD0U /* 12240: sub_4014F3E8 */
#define FMR_R16_P_2FD2    0x2FD2U /* 12242: sub_4014F3E8 */
#define FMR_R16_P_2FD4    0x2FD4U /* 12244: sub_4014F3D0 (+25000) */
#define FMR_R16_P_2FD6    0x2FD6U /* 12246: sub_4014F3D0 (-25000) */
#define FMR_R16_KICK      0x2FE4U /* 12260 */

/* 32-bit RF / clock / control registers (0xE1608004..0xE160875C) */
#define FMR_R32_CLK       0x8004U /* 32772 */
#define FMR_R32_RST       0x8100U /* 33024 */
#define FMR_R32_IRQ_810C  0x810CU /* 33036: sub_4014F04C / sub_4014DA7C */
#define FMR_R32_RST2      0x821CU /* 33308 */
#define FMR_R32_IF_8400   0x8400U /* 33792 */
#define FMR_R32_RST3      0x8608U /* 34312 */
#define FMR_R32_RF_8700   0x8700U /* 34560 */
#define FMR_R32_RF_8704   0x8704U /* 34564 */
#define FMR_R32_RF_8708   0x8708U /* 34568 */
#define FMR_R32_RF_870C   0x870CU /* 34572 */
#define FMR_R32_RF_8710   0x8710U /* 34576 */
#define FMR_R32_RF_8714   0x8714U /* 34580 */
#define FMR_R32_RF_871C   0x871CU /* 34588 */
#define FMR_R32_RF_8720   0x8720U /* 34592 */
#define FMR_R32_RF_8724   0x8724U /* 34596 */
#define FMR_R32_RF_8728   0x8728U /* 34600 */
#define FMR_R32_RF_872C   0x872CU /* 34604 */
#define FMR_R32_RF_8730   0x8730U /* 34608 */
#define FMR_R32_RF_8734   0x8734U /* 34612 */
#define FMR_R32_RF_8738   0x8738U /* 34616 */
#define FMR_R32_RF_873C   0x873CU /* 34620 */
#define FMR_R32_RF_8748   0x8748U /* 34632 */
#define FMR_R32_RF_874C   0x874CU /* 34636 */
#define FMR_R32_RF_8750   0x8750U /* 34640 - PLL frac-N (FIXED from 0x8740!) */
#define FMR_R32_RF_8758   0x8758U /* 34648 */
#define FMR_R32_RF_875C   0x875CU /* 34652 */

#ifndef CATFISHOS_HOST_TEST
struct fmr_reg32 {
    uint16_t off;
    uint32_t val;
};

static const struct fmr_reg32 k_fmr_rf_seq1[] = {
    { FMR_R32_CLK,     0x01A20004U },
    { FMR_R32_RF_873C, 0x0000008FU },
    { FMR_R32_RF_8734, 0x00053007U },
    { FMR_R32_RF_873C, 0x0000005FU },
    { FMR_R32_RF_873C, 0x0000005CU },
    { FMR_R32_RF_8720, 0x52801080U },
    { FMR_R32_RF_8738, 0x0000F00FU },
    { FMR_R32_RF_8758, 0x0040030BU },
    { FMR_R32_RF_875C, 0x00000008U },
    { FMR_R32_RF_871C, 0x0000FE05U },
};

static const struct fmr_reg32 k_fmr_rf_seq2[] = {
    { FMR_R32_RF_875C, 0x00000008U },
    { FMR_R32_RF_8728, 0x00000000U },
    { FMR_R32_RF_8704, 0x1400FBFBU },
    { FMR_R32_RF_8708, 0x5078F078U },
    { FMR_R32_RF_870C, 0x0064FC64U },
    { FMR_R32_RF_8710, 0xC800EA88U },
    { FMR_R32_RF_8700, 0x00800080U },
    { FMR_R32_RF_8714, 0x30400083U },
    { FMR_R32_RF_8734, 0x01D73E07U },
};
#endif /* !CATFISHOS_HOST_TEST */

static struct fmr_ops   s_ops;
static struct fmr_state s_fmr;

static void fmr_band_bounds(uint8_t band, uint32_t *lo, uint32_t *hi) {
    if (band == FMR_BAND_JP) {
        *lo = 7600U;
        *hi = 9000U;
    } else {
        *lo = 8750U;
        *hi = 10800U;
    }
}

/* Exact CODE sub_4014CDC8 integer divider (zero float, zero __aeabi_uldivmod). */
void fmr_calc_lo_div(uint32_t lo_freq_hz, uint32_t *out_div, uint32_t *out_n23) {
    static const uint32_t k_lim[9] = {
        106525000U, 99525000U, 93525000U, 88025000U, 83525000U,
        79025000U,  75025000U, 71525000U, 68525000U
    };
    uint32_t div = 15U;
    for (uint32_t i = 0U; i < 9U; i++) {
        if (lo_freq_hz > k_lim[i]) {
            div = 6U + i;
            break;
        }
    }
    uint32_t m = div + 8U;
    uint32_t q = lo_freq_hz / 203125U;
    uint32_t r = lo_freq_hz % 203125U;
    uint32_t t = r * m * 32U;
    uint32_t q1 = t / 203125U;
    uint32_t r1 = t % 203125U;
    uint32_t n23 = q * m * 1024U + q1 * 32U + ((r1 * 32U + 101562U) / 203125U);
    if (out_div != NULL) *out_div = div;
    if (out_n23 != NULL) *out_n23 = n23 & 0x7FFFFFU;
}

uint16_t fmr_vol_pct_to_reg(uint8_t pct) {
    static const uint16_t k_anc[5] = { 104U, 437U, 1843U, 7770U, 32767U };
    if (pct == 0U) return 0U;
    if (pct >= 100U) return 32767U;
    uint32_t seg = pct / 25U;
    uint32_t rem = pct % 25U;
    return (uint16_t)(k_anc[seg] + (((uint32_t)(k_anc[seg + 1U] - k_anc[seg]) * rem + 12U) / 25U));
}

/* Stock CODE sub_4014F9F0 table (0x634A175D, 76.0..108.0 MHz @ 100 kHz step, 4-bit packed). */
static const uint8_t k_fmr_f9f0_lut[9] = {
    131U, 132U, 136U, 142U, 145U, 147U, 148U, 163U, 173U
};
static const uint8_t k_fmr_f9f0_idx[161] = {
    0x70U, 0x77U, 0x00U, 0x00U, 0x70U, 0x47U, 0x00U, 0x00U, 0x40U, 0x44U, 0x00U, 0x00U, 0x40U, 0x74U, 0x00U, 0x00U,
    0x70U, 0x77U, 0x00U, 0x00U, 0x70U, 0x37U, 0x00U, 0x00U, 0x30U, 0x33U, 0x00U, 0x00U, 0x30U, 0x73U, 0x00U, 0x00U,
    0x73U, 0x77U, 0x00U, 0x00U, 0x77U, 0x47U, 0x00U, 0x00U, 0x47U, 0x44U, 0x00U, 0x00U, 0x40U, 0x74U, 0x00U, 0x00U,
    0x74U, 0x77U, 0x00U, 0x00U, 0x77U, 0x37U, 0x00U, 0x00U, 0x47U, 0x03U, 0x00U, 0x00U, 0x34U, 0x03U, 0x00U, 0x10U,
    0x71U, 0x07U, 0x00U, 0x00U, 0x77U, 0x03U, 0x00U, 0x00U, 0x37U, 0x04U, 0x00U, 0x00U, 0x43U, 0x04U, 0x00U, 0x00U,
    0x74U, 0x07U, 0x00U, 0x00U, 0x47U, 0x05U, 0x00U, 0x00U, 0x47U, 0x00U, 0x00U, 0x00U, 0x64U, 0x07U, 0x00U, 0x40U,
    0x74U, 0x07U, 0x00U, 0x70U, 0x77U, 0x03U, 0x00U, 0x70U, 0x32U, 0x04U, 0x00U, 0x20U, 0x32U, 0x07U, 0x00U, 0x00U,
    0x73U, 0x07U, 0x00U, 0x70U, 0x77U, 0x04U, 0x00U, 0x70U, 0x47U, 0x04U, 0x00U, 0x40U, 0x44U, 0x00U, 0x00U, 0x40U,
    0x74U, 0x00U, 0x00U, 0x70U, 0x87U, 0x08U, 0x00U, 0x70U, 0x88U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x80U,
    0x78U, 0x00U, 0x00U, 0x88U, 0x77U, 0x00U, 0x00U, 0x70U, 0x44U, 0x00U, 0x00U, 0x40U, 0x44U, 0x00U, 0x00U, 0x44U,
    0x07U,
};

uint8_t fmr_f9f0_lookup(uint32_t freq_10khz) {
    if (freq_10khz < 7600U || freq_10khz > 10800U) {
        return k_fmr_f9f0_lut[0];
    }
    uint32_t di = (freq_10khz - 7600U) / 10U;
    uint32_t idx = (k_fmr_f9f0_idx[di >> 1] >> ((di & 1U) * 4U)) & 0xFU;
    if (idx >= 9U) idx = 0U;
    return k_fmr_f9f0_lut[idx];
}

/* Exact CODE sub_4014CED8 9-bit VCO cap-bank split: cap1=[8:5] (0..15), cap2=[4:0] (0..31). */
void fmr_vco_split_caps(uint32_t v, uint8_t *out_cap1, uint8_t *out_cap2) {
    if (out_cap1 != NULL) *out_cap1 = (uint8_t)((v >> 5) & 0x0FU);
    if (out_cap2 != NULL) *out_cap2 = (uint8_t)(v & 0x1FU);
}

/* Exact CODE sub_4014D61C RSSI + image-power combine: 20*log10(10^(r/20) + 10^((img-120)/20)). */
int16_t fmr_combine_rssi_img(int16_t rssi, int16_t img) {
    static const uint8_t k_add[13] = {
        6U, 5U, 4U, 4U, 3U, 2U, 2U, 2U, 1U, 1U, 1U, 1U, 1U
    };
    if (img <= 120) return rssi;
    int32_t b = (int32_t)img - 120;
    int32_t hi = (rssi >= b) ? (int32_t)rssi : b;
    int32_t diff = (rssi >= b) ? ((int32_t)rssi - b) : (b - (int32_t)rssi);
    uint32_t idx = (uint32_t)diff >> 1;
    return (int16_t)(hi + (int32_t)((idx < 13U) ? k_add[idx] : 0U));
}

/* Stock CODE sub_4014CE90: noise = 3*(15-q1) + 4*(15-q2) + (1-q3). */
int16_t fmr_noise_metric(uint16_t q1, uint16_t q2, uint16_t q3) {
    int32_t n = 3 * (15 - (int32_t)q1) + 4 * (15 - (int32_t)q2) + (1 - (int32_t)q3);
    return (int16_t)n;
}

#ifndef CATFISHOS_HOST_TEST
#define FMR_EBU_2C_ADDR    0xE800002CU
#define FMR_PMU_24C_ADDR   0xE4A0024CU
#define FMR_PMU_SYNC_E0    0xE03000E0U
#define FMR_PMU_SYNC_E4    0xE03000E4U
#define FMR_PMU_SYNC_E8    0xE03000E8U
#define FMR_SCU_10C0_ADDR  (SCU_BASE + 0x10C0U) /* dom 23 / clk_id 17: [25:24] 1=104M, 3=108M */
#define FMR_SCU_10C4_ADDR  (SCU_BASE + 0x10C4U) /* dom 24 / clk_id 18: bit 16 = 26M FMR clk */
#define FMR_SPCU_20A8_ADDR (SCU_BASE + 0x20A8U) /* pow_volt id 17: bit 3 = 0 ON / 1 OFF */

static const uint8_t k_fmr_emi_2c[103] = {
    0x44U, 0x44U, 0x53U, 0x32U, 0x77U, 0x27U, 0x54U, 0x15U, 0x66U, 0x41U, 0x43U, 0x44U, 0x35U, 0x33U, 0x43U, 0x44U,
    0x54U, 0x55U, 0x57U, 0x64U, 0x66U, 0x65U, 0x66U, 0x66U, 0x76U, 0x77U, 0x77U, 0x77U, 0x77U, 0x66U, 0x77U, 0x37U,
    0x73U, 0x66U, 0x76U, 0x67U, 0x11U, 0x11U, 0x11U, 0x77U, 0x17U, 0x61U, 0x44U, 0x11U, 0x41U, 0x65U, 0x11U, 0x11U,
    0x33U, 0x73U, 0x37U, 0x43U, 0x76U, 0x31U, 0x55U, 0x17U, 0x17U, 0x67U, 0x76U, 0x37U, 0x35U, 0x64U, 0x17U, 0x61U,
    0x17U, 0x11U, 0x71U, 0x77U, 0x51U, 0x17U, 0x31U, 0x33U, 0x13U, 0x11U, 0x67U, 0x71U, 0x17U, 0x11U, 0x16U, 0x14U,
    0x11U, 0x14U, 0x73U, 0x17U, 0x13U, 0x11U, 0x11U, 0x11U, 0x41U, 0x76U, 0x71U, 0x11U, 0x11U, 0x11U, 0x11U, 0x11U,
    0x51U, 0x71U, 0x16U, 0x11U, 0x11U, 0x53U, 0x11U,
};

static const uint8_t k_fmr_dcdc_24c[81] = {
    0x2AU, 0xFCU, 0x57U, 0xA5U, 0x2AU, 0xFCU, 0x57U, 0xA9U, 0x0AU, 0xFCU, 0x57U, 0xA9U, 0x0AU, 0xFCU, 0x57U, 0xA9U,
    0x0AU, 0xFCU, 0x55U, 0xA9U, 0x0AU, 0xFCU, 0x57U, 0xA9U, 0x0AU, 0xFCU, 0x57U, 0xA9U, 0x0AU, 0xFCU, 0x57U, 0xA9U,
    0x0AU, 0xFCU, 0x57U, 0xA9U, 0x0AU, 0xFCU, 0x57U, 0xA9U, 0x02U, 0xFCU, 0x57U, 0xA9U, 0x02U, 0xFCU, 0x57U, 0xA9U,
    0x02U, 0xFCU, 0x57U, 0xA9U, 0x02U, 0xFCU, 0x57U, 0xA9U, 0x02U, 0xFCU, 0x57U, 0xA9U, 0x02U, 0xFCU, 0x57U, 0xA9U,
    0x02U, 0xFCU, 0x57U, 0xA9U, 0x00U, 0xFFU, 0xFFU, 0x03U, 0xA8U, 0x55U, 0xFFU, 0x00U, 0xAAU, 0x55U, 0xFFU, 0x00U,
    0x02U,
};

static uint16_t s_kick;
static uint8_t  s_saved_dcdc_24c;
static uint8_t  s_saved_spcu_20a8_b3;
static uint8_t  s_saved_scu_10c4_b16;

static void fmr_msleep(uint32_t ms) {
    if (s_ops.msleep != NULL) {
        s_ops.msleep(ms);
    } else {
        platform_mdelay(ms);
    }
}

static void fmr_udelay(uint32_t us) {
    if (s_ops.udelay != NULL) {
        s_ops.udelay(us);
    } else {
        platform_udelay(us);
    }
}

static inline void fmr_rmw32(uint32_t off, uint32_t mask, uint32_t val) {
    uint32_t a = FMR_BASE + off;
    wr32(a, (rd32(a) & ~mask) | (val & mask));
}

static inline void fmr_set_bits(uint32_t off, uint8_t shift, uint8_t width, uint32_t val) {
    uint32_t mask = (((1U << width) - 1U) << shift);
    fmr_rmw32(off, mask, (val << shift) & mask);
}

static uint8_t s_fmr_lzss_win[4096];

/* Stream LZSS-compressed fmr_fw.c directly to 0xE1600000..0xE1602FFF via a 4 KiB window. */
static void fmr_load_embedded_fw(void) {
    uint8_t *win = s_fmr_lzss_win;
    uint32_t p = 0U, out_pos = 0U, wpos = 0U, acc = 0U;
    while (out_pos < FMR_FW_LEN && p < g_fmr_fw_lzss_len) {
        uint8_t flag = g_fmr_fw_lzss[p++];
        for (uint32_t bit = 0U; bit < 8U && out_pos < FMR_FW_LEN; bit++) {
            if (flag & (1U << bit)) {
                if (p + 1U >= g_fmr_fw_lzss_len) break;
                uint32_t v = ((uint32_t)g_fmr_fw_lzss[p] << 8) | g_fmr_fw_lzss[p + 1U];
                p += 2U;
                uint32_t dist = v >> 4;
                uint32_t ln = (v & 0xFU) + 3U;
                for (uint32_t k = 0U; k < ln && out_pos < FMR_FW_LEN; k++) {
                    uint8_t b = win[(wpos - dist) & 4095U];
                    win[wpos] = b;
                    wpos = (wpos + 1U) & 4095U;
                    uint32_t sh = (out_pos & 3U) * 8U;
                    acc |= ((uint32_t)b << sh);
                    out_pos++;
                    if ((out_pos & 3U) == 0U) {
                        wr32(FMR_BASE + out_pos - 4U, acc);
                        if (out_pos == 4U) s_fmr.fw_wr0 = acc;
                        acc = 0U;
                    }
                }
            } else {
                if (p >= g_fmr_fw_lzss_len) break;
                uint8_t b = g_fmr_fw_lzss[p++];
                win[wpos] = b;
                wpos = (wpos + 1U) & 4095U;
                uint32_t sh = (out_pos & 3U) * 8U;
                acc |= ((uint32_t)b << sh);
                out_pos++;
                if ((out_pos & 3U) == 0U) {
                    wr32(FMR_BASE + out_pos - 4U, acc);
                    if (out_pos == 4U) s_fmr.fw_wr0 = acc;
                    acc = 0U;
                }
            }
        }
    }
    s_fmr.fw_rd0 = rd32(FMR_BASE);
}

static void fmr_hw_kick(void) {
    s_kick++;
    wr16(FMR_BASE + FMR_R16_KICK, s_kick);
}

static void fmr_hw_rc_cal(void) {
    uint32_t div = (rd32(FMR_BASE + FMR_R32_CLK) >> 1) & 3U;
    uint32_t ref = (div == 0U) ? 40U : ((div == 2U) ? 160U : 80U);
    uint32_t saved = (rd32(FMR_BASE + FMR_R32_RF_8734) >> 20) & 1U;
    fmr_set_bits(FMR_R32_RF_8734, 20U, 1U, 1U);
    fmr_set_bits(FMR_R32_RF_8728, 26U, 1U, 1U);
    fmr_set_bits(FMR_R32_RF_8728, 23U, 1U, 1U);
    wr32(FMR_BASE + FMR_R32_RF_874C, ref + 0x40000U);
    uint32_t v = 0U;
    for (uint32_t bit = 32U; bit > 0U; bit >>= 1) {
        v |= bit;
        fmr_set_bits(FMR_R32_RF_872C, 20U, 6U, v);
        fmr_set_bits(FMR_R32_RF_8728, 25U, 1U, 1U);
        fmr_udelay(50U);
        fmr_set_bits(FMR_R32_RF_8728, 25U, 1U, 0U);
        fmr_set_bits(FMR_R32_RF_874C, 16U, 1U, 1U);
        for (uint32_t i = 0U; i < 5U && !((rd32(FMR_BASE + FMR_R32_RF_874C) >> 19) & 1U); i++) {
            fmr_udelay(20U);
        }
        fmr_set_bits(FMR_R32_RF_874C, 16U, 1U, 0U);
        if (!((rd32(FMR_BASE + FMR_R32_RF_8728) >> 27) & 1U)) v &= ~bit;
    }
    fmr_set_bits(FMR_R32_RF_872C, 20U, 6U, v);
    fmr_set_bits(FMR_R32_RF_8734, 20U, 1U, saved);
    fmr_set_bits(FMR_R32_RF_8728, 26U, 1U, 0U);
    fmr_set_bits(FMR_R32_RF_8728, 23U, 1U, 0U);
    fmr_set_bits(FMR_R32_RF_871C, 17U, 6U, v);
    fmr_set_bits(FMR_R32_RF_8714, 4U, 4U, v >> 2);
    fmr_set_bits(FMR_R32_RF_8730, 1U, 4U, v >> 2);
    s_fmr.rc_cal = (uint8_t)v;
}

/* CODE sub_4014FA54 VCO frequency counter. */
static uint32_t fmr_vco_measure(uint32_t gate) {
    wr32(FMR_BASE + FMR_R32_RF_8748, (gate & 0x7FFU) + 0x20000U);
    fmr_udelay(50U);
    fmr_set_bits(FMR_R32_RF_8748, 20U, 1U, 1U);
    fmr_set_bits(FMR_R32_RF_8748, 16U, 1U, 1U);
    for (uint32_t i = 0U; i < 8U && !((rd32(FMR_BASE + FMR_R32_RF_8748) >> 19) & 1U); i++) {
        fmr_udelay(50U);
    }
    fmr_set_bits(FMR_R32_RF_8748, 21U, 1U, 1U);
    return rd32(FMR_BASE + FMR_R32_RF_872C) & 0xFFFFFU;
}

/* CODE sub_4014CED8 9-bit VCO cap-bank SAR calibration. */
static void fmr_hw_vco_sar(uint32_t target_cnt) {
    uint32_t clk_div = (rd32(FMR_BASE + FMR_R32_CLK) >> 1) & 3U;
    uint32_t gate = 13U * (1U << (clk_div + 1U));
    fmr_rmw32(FMR_R32_RF_875C, 16U, 16U);
    fmr_msleep(2U);
    fmr_rmw32(FMR_R32_RF_875C, 16U, 0U);
    fmr_set_bits(FMR_R32_RF_8734, 20U, 1U, 1U);
    fmr_set_bits(FMR_R32_RF_871C, 7U, 2U, 2U);
    uint32_t saved = (rd32(FMR_BASE + FMR_R32_RF_871C) >> 9) & 0x7FU;
    fmr_set_bits(FMR_R32_RF_871C, 9U, 7U, 64U);
    uint8_t c1 = 0U, c2 = 0U;
    uint32_t v = 0U, last_cnt = 0U;
    for (uint32_t bit = 256U; bit > 0U; bit >>= 1) {
        v |= bit;
        fmr_vco_split_caps(v, &c1, &c2);
        fmr_set_bits(FMR_R32_RF_8720, 22U, 5U, c1);
        fmr_set_bits(FMR_R32_RF_8720, 27U, 5U, c2);
        fmr_msleep(1U);
        last_cnt = fmr_vco_measure(gate);
        if (last_cnt < target_cnt) v &= ~bit;
    }
    fmr_set_bits(FMR_R32_RF_871C, 7U, 2U, 0U);
    fmr_set_bits(FMR_R32_RF_8734, 20U, 1U, 0U);
    fmr_set_bits(FMR_R32_RF_871C, 9U, 7U, saved);
    fmr_vco_split_caps(v, &s_fmr.cap1, &s_fmr.cap2);
    s_fmr.vco_cnt = last_cnt;
    fmr_set_bits(FMR_R32_RF_8720, 22U, 5U, s_fmr.cap1);
    fmr_set_bits(FMR_R32_RF_8720, 27U, 5U, s_fmr.cap2);
}

/* CODE sub_4014D24C: RF spur/filter mode (0=104M, 1=108M for 103.25..104.75 MHz, 2=104M off). */
static void fmr_hw_set_rf_mode(uint8_t mode) {
    uint32_t dom23 = (mode == 1U) ? 0x03000000U : 0x01000000U;
    if (mode == 2U) {
        wr32(FMR_SCU_10C0_ADDR, (rd32(FMR_SCU_10C0_ADDR) & ~0x03000000U) | dom23);
        fmr_rmw32(FMR_R32_RF_875C, 0x20U, 0U);
        fmr_set_bits(FMR_R32_RF_873C, 4U, 3U, 0U);
    } else {
        fmr_set_bits(FMR_R32_RF_873C, 4U, 3U, 5U);
        fmr_rmw32(FMR_R32_RF_875C, 0x20U, 0x20U);
        fmr_msleep(2U);
        wr32(FMR_SCU_10C0_ADDR, (rd32(FMR_SCU_10C0_ADDR) & ~0x03000000U) | dom23);
    }
}

/* CODE sub_400A52A8 -> sub_400A2998: per-channel PMU DCDC/clock spur mode (0xE4A0024C[29:28]). */
static void fmr_hw_set_dcdc_mode(uint8_t mode) {
    uint32_t bits = ((uint32_t)(mode & 3U)) << 28;
    wr32(FMR_PMU_SYNC_E0, rd32(FMR_PMU_SYNC_E0) & ~0x10U);
    wr32(FMR_PMU_SYNC_E8, rd32(FMR_PMU_SYNC_E8) | 0x10U);
    for (uint32_t i = 0U; i < 200U; i++) {
        wr32(FMR_PMU_24C_ADDR, (rd32(FMR_PMU_24C_ADDR) & 0xCFFFFFFFU) | bits);
        if ((rd32(FMR_PMU_24C_ADDR) & 0x30000000U) == bits) break;
    }
    for (uint32_t i = 0U; i < 200U && (rd32(FMR_PMU_SYNC_E4) & 0x10U) != 0U; i++) {
        wr32(FMR_PMU_SYNC_E8, rd32(FMR_PMU_SYNC_E8) | 0x10U);
    }
    wr32(FMR_PMU_SYNC_E8, rd32(FMR_PMU_SYNC_E8) | 0x10U);
    wr32(FMR_PMU_SYNC_E0, rd32(FMR_PMU_SYNC_E0) | 0x10U);
}

static void fmr_hw_set_lo_side(uint8_t side) {
    fmr_set_bits(FMR_R32_RF_8724, 18U, 1U, side ? 1U : 0U);
    wr16(FMR_BASE + FMR_R16_LO_SIDE, side ? 1U : 0U);
}

static void fmr_hw_apply_lo_regs(uint32_t freq_10khz, uint8_t side,
                                 int run_sar, uint8_t cap1, uint8_t cap2) {
    static const uint16_t k_c2[7] = {
        18068U, 19358U, 20649U, 21939U, 23230U, 24521U, 25811U
    };
    /* CODE sub_4014F028: side=1 -> low-side (freq - 525 kHz), side=0 -> high-side (freq + 525 kHz). */
    uint32_t lo_hz = side ? (freq_10khz * 10000U - FMR_IF_HZ)
                          : (freq_10khz * 10000U + FMR_IF_HZ);
    uint32_t div = 0U, n23 = 0U;
    fmr_calc_lo_div(lo_hz, &div, &n23);
    uint16_t c2 = (div >= 6U && div <= 11U) ? k_c2[div - 6U] : k_c2[6];

    fmr_set_bits(FMR_R32_RF_8720, 0U, 4U, div);
    wr32(FMR_BASE + FMR_R32_RF_8750, n23);
    fmr_set_bits(FMR_R32_RF_8758, 7U, 1U, 1U);
    fmr_set_bits(FMR_R32_RF_8758, 9U, 1U, 0U);
    wr32(FMR_BASE + FMR_R16_LO_N, n23);
    wr16(FMR_BASE + FMR_R16_LO_ONE, 1U);
    wr16(FMR_BASE + FMR_R16_LO_C1, c2);
    wr16(FMR_BASE + FMR_R16_LO_C2, 17U);
    wr32(FMR_BASE + FMR_R16_LO_REF, 0x32000000U);
    fmr_hw_set_lo_side(side);
    if (run_sar) {
        uint32_t vco_target = ((n23 * 52U) + 32768U) >> 16;
        fmr_hw_vco_sar(vco_target);
    } else {
        s_fmr.cap1 = cap1;
        s_fmr.cap2 = cap2;
        fmr_set_bits(FMR_R32_RF_8720, 22U, 5U, cap1);
        fmr_set_bits(FMR_R32_RF_8720, 27U, 5U, cap2);
    }
}

static void fmr_hw_tracking_set(int en) {
    /* Stock CODE sub_4014D4C0(en): 0x2ED4=en; when disabling, poll 0x2ED6==0. */
    wr16(FMR_BASE + FMR_R16_TRK_EN, en ? 1U : 0U);
    if (!en) {
        for (uint32_t i = 0U; i < 5U && rd16(FMR_BASE + FMR_R16_TRK_ACK) != 0U; i++) {
            fmr_udelay(40U);
        }
    }
}

static void fmr_hw_ring_init(void) {
    /* Stock CODE sub_4014EBA4: release CMD_TRIG, read ring bounds 0x2F9A/2F9C, update 0x2FA0/2FA2. */
    wr16(FMR_BASE + FMR_R16_CTRL_2F94, 0U);
    for (uint32_t i = 0U; i < 5U && rd16(FMR_BASE + FMR_R16_CMD_TRIG) != 0U; i++) {
        fmr_msleep(5U);
    }
    wr16(FMR_BASE + FMR_R16_CMD_TRIG, 16U);
    uint16_t r_start = rd16(FMR_BASE + FMR_R16_RING_2F9A);
    uint16_t r_end   = rd16(FMR_BASE + FMR_R16_RING_2F9C);
    uint32_t r_len   = (uint16_t)(r_end - r_start);
    uint32_t r_p0    = (uint16_t)(r_end - 8U);
    uint32_t r_p1    = 0U;
    if (r_len != 0U) {
        uint32_t slots = (uint16_t)((r_len >> 3) - 1U);
        r_p1 = (uint16_t)(r_start + ((slots * 8U + r_p0) % r_len));
    }
    wr16(FMR_BASE + FMR_R16_CTRL_2FA0, (uint16_t)r_p0);
    wr16(FMR_BASE + FMR_R16_CTRL_2FA2, (uint16_t)r_p1);
}

static void fmr_hw_refresh_regs(void) {
    s_fmr.raw_2ee8 = rd16(FMR_BASE + FMR_R16_LIVE_RSSI);
    s_fmr.raw_2f4a = rd16(FMR_BASE + FMR_R16_RSSI_2F4A);
    s_fmr.raw_2f44 = rd16(FMR_BASE + FMR_R16_QUAL_1);
    s_fmr.raw_2f46 = rd16(FMR_BASE + FMR_R16_QUAL_2);
    s_fmr.raw_2f48 = rd16(FMR_BASE + FMR_R16_QUAL_3);
    s_fmr.raw_rssi = rd16(FMR_BASE + FMR_R16_RSSI);
    s_fmr.raw_2fb8 = rd16(FMR_BASE + FMR_R16_FLAG_2FB8);
    s_fmr.raw_2ed4 = rd16(FMR_BASE + FMR_R16_TRK_EN);
    s_fmr.raw_2ec0 = rd16(FMR_BASE + FMR_R16_LO_ONE);
    s_fmr.noise = fmr_noise_metric(s_fmr.raw_2f44, s_fmr.raw_2f46, s_fmr.raw_2f48);
    uint16_t best_raw = 0xCECEU;
    if (s_fmr.raw_2ee8 != 0U && s_fmr.raw_2ee8 != 0xCECEU) {
        best_raw = s_fmr.raw_2ee8;
    } else if (s_fmr.raw_2f4a != 0U && s_fmr.raw_2f4a != 0xCECEU) {
        best_raw = s_fmr.raw_2f4a;
    }
    if (best_raw != 0xCECEU) {
        int32_t v = (int32_t)(int16_t)best_raw + 72;
        s_fmr.rssi_dbuv = (int16_t)v;
        if (v < 0) v = 0;
        if (v > 255) v = 255;
        s_fmr.rssi = (uint8_t)v;
    } else {
        s_fmr.rssi_dbuv = (int16_t)((int32_t)(int16_t)s_fmr.raw_2f4a + 72);
        uint32_t r = s_fmr.raw_rssi;
        s_fmr.rssi = (uint8_t)((r > 255U) ? 255U : r);
    }
}

/* Stock CODE sub_4014E800(1) + 0x810C[17] + poll 0x2FBA bit 6 + ack 0x2FBC + sub_4014DAA0. */
static int16_t fmr_hw_measure_stat(uint16_t *out_2eee) {
    wr16(FMR_BASE + FMR_R16_RSSI_MODE, 1U);
    uint32_t irq810c = (rd32(FMR_BASE + FMR_R32_IRQ_810C) >> 16) & 0xFFU;
    fmr_rmw32(FMR_R32_IRQ_810C, 0x00FF007EU, (irq810c | 2U) << 16);
    wr16(FMR_BASE + FMR_R16_FLAG_2FB8, 0x40U);
    wr16(FMR_BASE + FMR_R16_RSSI_GO, 1U);
    int got_evt = 0;
    for (uint32_t i = 0U; i < 35U; i++) {
        if ((rd16(FMR_BASE + FMR_R16_EVT_2FBA) & 0x40U) != 0U) {
            got_evt = 1;
            break;
        }
        fmr_msleep(1U);
    }
    if (got_evt) {
        for (uint32_t i = 0U; i < 4U && rd16(FMR_BASE + FMR_R16_ACK_2FBC) != 0U; i++) {
            fmr_udelay(50U);
        }
        wr16(FMR_BASE + FMR_R16_ACK_2FBC, 0x40U);
    }
    wr16(FMR_BASE + FMR_R16_FLAG_2FB8, (uint16_t)(rd16(FMR_BASE + FMR_R16_FLAG_2FB8) & ~0x40U));
    fmr_rmw32(FMR_R32_IRQ_810C, 0x00FF007EU, irq810c << 16);
    fmr_hw_refresh_regs();
    if (out_2eee != NULL) *out_2eee = s_fmr.raw_rssi;
    return (int16_t)((int32_t)(int16_t)s_fmr.raw_2f4a + 72);
}

/* Stock CODE sub_4014ECC0 post-tune: 108M window, CMD_TRIG=110, EN=1, 0x2FD0..0x2FD6, 0x2FB8|=8,
 * 0x2ED4=1, 0x2EC0=0xFFFC, kick. */
static void fmr_hw_post_tune(uint32_t freq_10khz) {
    if (freq_10khz >= 10325U && freq_10khz <= 10475U) {
        fmr_hw_set_rf_mode(1U);
    }
    if (rd16(FMR_BASE + FMR_R16_CMD_TRIG) == 0U) {
        wr16(FMR_BASE + FMR_R16_CMD_TRIG, 110U);
    }
    wr16(FMR_BASE + FMR_R16_EN, 1U);
    wr16(FMR_BASE + FMR_R16_P_2FD4, 25000U);
    wr16(FMR_BASE + FMR_R16_P_2FD6, (uint16_t)(int16_t)-25000);
    wr16(FMR_BASE + FMR_R16_P_2FD0, 0x026CU);
    wr16(FMR_BASE + FMR_R16_P_2FD2, 0x8000U);
    wr16(FMR_BASE + FMR_R16_FLAG_2FB8, (uint16_t)(rd16(FMR_BASE + FMR_R16_FLAG_2FB8) | 0x08U));
    fmr_hw_tracking_set(1);
    wr16(FMR_BASE + FMR_R16_LO_ONE, 0xFFFCU);
    fmr_hw_kick();
    fmr_msleep(20U);
}

static void fmr_hw_tune(uint32_t freq_10khz) {
    /* 0. Pre-tune (CODE sub_4014EE08): clear 0x2FB8 and stop DSP tracking loop (0x2ED4=0). */
    wr16(FMR_BASE + FMR_R16_FLAG_2FB8, 0U);
    fmr_hw_tracking_set(0);

    /* 1. RF mode (CODE sub_4014D24C): 0 for 103.25..104.75 MHz, 2 elsewhere. */
    fmr_hw_set_rf_mode((freq_10khz >= 10325U && freq_10khz <= 10475U) ? 0U : 2U);

    /* 2. Per-channel EBU/EMI (0xE800002C[6:4]) & PMU DCDC (0xE4A0024C[29:28]) spur hopping */
    uint8_t emi = 1U;
    if (freq_10khz >= 8750U && freq_10khz <= 10800U) {
        uint32_t ei = (freq_10khz - 8750U) / 10U;
        emi = (uint8_t)((k_fmr_emi_2c[ei >> 1] >> ((ei & 1U) * 4U)) & 7U);
    }
    wr32(FMR_EBU_2C_ADDR, (rd32(FMR_EBU_2C_ADDR) & ~0x70U) | ((uint32_t)emi << 4));
    s_fmr.emi_2c = emi;

    uint8_t dcdc = 0U;
    if (freq_10khz >= 7600U && freq_10khz <= 10800U) {
        uint32_t di = (freq_10khz - 7600U) / 10U;
        dcdc = (uint8_t)((k_fmr_dcdc_24c[di >> 2] >> ((di & 3U) * 2U)) & 3U);
    }
    fmr_hw_set_dcdc_mode(dcdc);
    s_fmr.dcdc_24c = dcdc;

    /* 3. Per-channel TeakLite DSP cmd 23[4] (CODE sub_4014F9F0 -> sub_40148C3A) */
    uint8_t w4 = fmr_f9f0_lookup(freq_10khz);
    if (w4 != s_fmr.f9f0_w4 && s_ops.set_dsp_w4 != NULL) {
        (void)s_ops.set_dsp_w4(w4);
    }
    s_fmr.f9f0_w4 = w4;

    /* 4. Auto-select low-side (-525 kHz, 1) vs high-side (+525 kHz, 0) LO (CODE sub_4014D61C)
     *    using real RSSI (0x2F4A + 72) + image RSSI + sub_4014E800(1) trigger, with
     *    103.1..103.5 / 104.5..104.9 MHz window bias and fallback to 0x2EEE if sentinel. */
    int32_t pen_lo = (freq_10khz >= 10310U && freq_10khz <= 10350U) ? 30 : 0;
    int32_t pen_hi = (freq_10khz >= 10450U && freq_10khz <= 10490U) ? 30 : 0;
    if (pen_hi != 0) pen_lo = 0;

    fmr_hw_apply_lo_regs(freq_10khz, 1U, 1, 0U, 0U);
    uint8_t lo_cap1 = s_fmr.cap1, lo_cap2 = s_fmr.cap2;
    uint32_t lo_vco = s_fmr.vco_cnt;
    fmr_udelay(160U);
    uint16_t e_lo = 0U;
    int16_t r_lo = fmr_hw_measure_stat(&e_lo);
    uint16_t raw_lo = s_fmr.raw_2f4a;
    fmr_hw_set_lo_side(0U);
    fmr_udelay(160U);
    int16_t img_lo = fmr_hw_measure_stat(NULL);

    fmr_hw_apply_lo_regs(freq_10khz, 0U, 1, 0U, 0U);
    fmr_udelay(160U);
    uint16_t e_hi = 0U;
    int16_t r_hi = fmr_hw_measure_stat(&e_hi);
    uint16_t raw_hi = s_fmr.raw_2f4a;
    fmr_hw_set_lo_side(1U);
    fmr_udelay(160U);
    int16_t img_hi = fmr_hw_measure_stat(NULL);

    int pick_hi = 0;
    if (raw_lo != 0U && raw_lo != 0xCECEU && raw_hi != 0U && raw_hi != 0xCECEU) {
        int32_t eff_lo = (int32_t)fmr_combine_rssi_img(r_lo, img_lo) + pen_hi;
        int32_t eff_hi = (int32_t)fmr_combine_rssi_img(r_hi, img_hi) + pen_lo;
        if (eff_lo <= eff_hi + 4 && (eff_lo <= eff_hi - 4 || img_hi >= img_lo)) {
            pick_hi = 0;
        } else {
            pick_hi = 1;
        }
    } else if (e_hi < e_lo) {
        pick_hi = 1;
    }

    if (!pick_hi) {
        fmr_hw_apply_lo_regs(freq_10khz, 1U, 0, lo_cap1, lo_cap2);
        s_fmr.vco_cnt = lo_vco;
        s_fmr.lo_side = 1U;
    } else {
        fmr_hw_set_lo_side(0U);
        s_fmr.lo_side = 0U;
    }

    /* 5. Post-tune (CODE sub_4014ECC0): 108M window, CMD_TRIG=110, EN=1, thresholds, kick. */
    fmr_hw_post_tune(freq_10khz);
    (void)fmr_read_rssi();
    s_fmr.hw_tuned = 1U;
}

static int fmr_hw_power_on(void) {
    /* 0. Hold CPU at 208 MHz while FM is active (avoid 26 MHz * 4 = 104 MHz DVFS spur). */
    if (s_ops.set_dvfs_hold != NULL) {
        s_ops.set_dvfs_hold(1);
    }

    /* 1. Save PMU/SPCU/SCU state, enable FMR power & clocks (sub_4014DC3C), reset dom 55 */
    s_saved_dcdc_24c = (uint8_t)((rd32(FMR_PMU_24C_ADDR) >> 28) & 3U);
    s_saved_spcu_20a8_b3 = (uint8_t)((rd32(FMR_SPCU_20A8_ADDR) >> 3) & 1U);
    s_saved_scu_10c4_b16 = (uint8_t)((rd32(FMR_SCU_10C4_ADDR) >> 16) & 1U);
    s_fmr.f9f0_w4 = 0U;
    wr32(FMR_SPCU_20A8_ADDR, rd32(FMR_SPCU_20A8_ADDR) & ~(1U << 3));
    wr32(FMR_SCU_10C4_ADDR, rd32(FMR_SCU_10C4_ADDR) | (1U << 16));
    wr32(FMR_SCU_10C0_ADDR, (rd32(FMR_SCU_10C0_ADDR) & ~0x03000000U) | 0x01000000U);
    wr32(SCU_BASE + 0x0018U, rd32(SCU_BASE + 0x0018U) | (1U << 24));
    fmr_udelay(20U);
    wr32(SCU_BASE + 0x0018U, rd32(SCU_BASE + 0x0018U) & ~(1U << 24));

    /* 2. Enable FMR clock, hold internal DSP reset, load embedded LZSS FW */
    wr32(FMR_BASE + FMR_R32_CLK, 0x03B00004U);
    fmr_set_bits(FMR_R32_RST3, 31U, 1U, 0U);
    fmr_set_bits(FMR_R32_RST2, 1U, 1U, 0U);
    fmr_set_bits(FMR_R32_RST, 19U, 1U, 1U);
    fmr_msleep(5U);
    fmr_set_bits(FMR_R32_RST, 1U, 15U, 0U);
    fmr_load_embedded_fw();

    /* 3. DSP parameter defaults & stock NV 0xCC (sub_4014F4C4 / EF48 / F1CC / F2C4 / F38C) */
    wr16(FMR_BASE + FMR_R16_GAIN_2F5C, 0x7FFFU);
    wr16(FMR_BASE + FMR_R16_GAIN_2F5E, 0U);
    wr16(FMR_BASE + FMR_R16_GAIN_2F60, 0x7FFFU);
    wr16(FMR_BASE + FMR_R16_P_2F8E, 512U);
    wr16(FMR_BASE + FMR_R16_P_2F64, 3500U);
    wr16(FMR_BASE + FMR_R16_P_2F66, 50U);
    wr16(FMR_BASE + FMR_R16_P_2F68, 0U);
    wr16(FMR_BASE + FMR_R16_P_2F38, 0x0040U);
    wr16(FMR_BASE + FMR_R16_P_2F3A, 0x7600U);
    wr16(FMR_BASE + FMR_R16_SM_2F7A, 0U); /* disable FW default soft-mute */
    wr16(FMR_BASE + FMR_R16_SM_2F82, (uint16_t)(int16_t)-32768);
    wr16(FMR_BASE + FMR_R16_SM_2F84, 409U);
    wr16(FMR_BASE + FMR_R16_SM_2F78, 1U);
    wr16(FMR_BASE + FMR_R16_SM_2F7C, 200U);
    wr16(FMR_BASE + FMR_R16_SM_2F7E, 100U);
    wr16(FMR_BASE + FMR_R16_SM_2F80, 327U);
    wr16(FMR_BASE + FMR_R16_VOL, fmr_vol_pct_to_reg(s_fmr.muted ? 0U : s_fmr.volume));
    wr16(FMR_BASE + FMR_R16_MUTE, s_fmr.muted ? 0U : 1U);
    wr16(FMR_BASE + FMR_R16_EN, 1U);
    wr16(FMR_BASE + FMR_R16_DEEMPH, 0U);
    wr16(FMR_BASE + FMR_R16_MODE, 2U);
    wr16(FMR_BASE + FMR_R16_STEREO, 0U);

    /* 4. RF PLL & AFE init (sub_4014E978 + sub_4014D568) */
    for (uint32_t i = 0U; i < sizeof(k_fmr_rf_seq1) / sizeof(k_fmr_rf_seq1[0]); i++) {
        wr32(FMR_BASE + k_fmr_rf_seq1[i].off, k_fmr_rf_seq1[i].val);
        if (i == 0U || i == 2U) fmr_msleep(2U);
    }
    for (uint32_t i = 0U; i < sizeof(k_fmr_rf_seq2) / sizeof(k_fmr_rf_seq2[0]); i++) {
        wr32(FMR_BASE + k_fmr_rf_seq2[i].off, k_fmr_rf_seq2[i].val);
    }
    fmr_set_bits(FMR_R32_RF_8720, 10U, 1U, 1U);
    fmr_rmw32(FMR_R32_RF_8730, 832U, 832U);
    fmr_msleep(10U);
    fmr_set_bits(FMR_R32_RF_873C, 7U, 1U, 0U);
    fmr_set_bits(FMR_R32_RF_873C, 3U, 1U, 0U);

    /* 5. RC calibration, IF mux (0x8400), AGC curves (v24=v25+8, v23) */
    fmr_hw_rc_cal();
    wr16(FMR_BASE + FMR_R16_FLAG_2FB8, 0U);
    fmr_rmw32(FMR_R32_IF_8400, 0xFFFFFF18U, 0x040A1000U);
    wr16(FMR_BASE + FMR_R16_AGC_2EF0, 8U);
    wr16(FMR_BASE + FMR_R16_AGC_2F34, 500U);
    wr16(FMR_BASE + FMR_R16_AGC_2F36, (uint16_t)(int16_t)-24);
    wr16(FMR_BASE + FMR_R16_AGC_2EF2, (uint16_t)(int16_t)-24);
    for (uint32_t i = 0U; i < 16U; i++) {
        wr16(FMR_BASE + FMR_R16_V24_BASE + i * 2U, (uint16_t)(g_fmr_v25[i] + 8U));
        wr16(FMR_BASE + FMR_R16_V23_BASE + i * 2U, g_fmr_v23[i]);
    }

    /* 6. Release DSP reset, init ring (sub_4014EBA4), tune + post-tune (ECC0), route FM bypass */
    fmr_set_bits(FMR_R32_RST, 1U, 15U, 0U);
    fmr_set_bits(FMR_R32_RST, 18U, 1U, 1U);
    fmr_hw_ring_init();
    fmr_hw_tune(s_fmr.freq_10khz);
    if (s_ops.set_audio_fm != NULL) {
        (void)s_ops.set_audio_fm(1, s_fmr.speaker);
    }
    return FMR_OK;
}

static void fmr_hw_power_off(void) {
    if (s_ops.set_audio_fm != NULL) {
        (void)s_ops.set_audio_fm(0, s_fmr.speaker);
    }
    fmr_hw_tracking_set(0);
    fmr_hw_set_rf_mode(2U); /* keep shared dom 23 at 104 MHz for audio */
    wr16(FMR_BASE + FMR_R16_VOL, 0U);
    wr16(FMR_BASE + FMR_R16_MUTE, 0U);
    wr16(FMR_BASE + FMR_R16_STOP, 1U);
    for (uint32_t i = 0U; i < 4U && rd16(FMR_BASE + FMR_R16_STOP_ACK) == 0U; i++) {
        fmr_msleep(5U);
    }
    wr16(FMR_BASE + FMR_R16_STOP, 0U);
    wr16(FMR_BASE + FMR_R16_STOP_ACK, 0U);
    wr32(FMR_BASE + FMR_R32_CLK, 0U);
    wr32(FMR_BASE + FMR_R32_RF_8734, 0U);
    wr32(FMR_BASE + FMR_R32_RF_8738, 0U);
    wr32(FMR_BASE + FMR_R32_RF_873C, 256U);
    wr32(FMR_BASE + FMR_R32_RF_8758, 0U);
    wr32(FMR_BASE + FMR_R32_RF_871C, 0U);
    wr32(FMR_BASE + FMR_R32_RF_8720, 0U);
    wr32(FMR_BASE + FMR_R32_RF_8714, 0U);
    wr32(FMR_BASE + FMR_R32_RF_8730, 0U);
    wr32(FMR_BASE + FMR_R32_RF_875C, 0U);
    /* CODE sub_4014F950: restore EBU 0xE800002C[6:4]=1, PMU 0xE4A0024C[29:28], SCU/SPCU */
    wr32(FMR_EBU_2C_ADDR, (rd32(FMR_EBU_2C_ADDR) & ~0x70U) | 0x10U);
    fmr_hw_set_dcdc_mode(s_saved_dcdc_24c);
    wr32(FMR_SCU_10C4_ADDR,
         (rd32(FMR_SCU_10C4_ADDR) & ~(1U << 16)) | ((uint32_t)s_saved_scu_10c4_b16 << 16));
    wr32(FMR_SPCU_20A8_ADDR,
         (rd32(FMR_SPCU_20A8_ADDR) & ~(1U << 3)) | ((uint32_t)s_saved_spcu_20a8_b3 << 3));
    s_fmr.f9f0_w4 = 0U;
    if (s_ops.set_dvfs_hold != NULL) {
        s_ops.set_dvfs_hold(0);
    }
}
#endif /* !CATFISHOS_HOST_TEST */

void fmr_set_ops(const struct fmr_ops *ops) {
    if (ops != NULL) s_ops = *ops;
    else memset(&s_ops, 0, sizeof(s_ops));
}

void fmr_probe(struct fmr_state *out) {
    s_fmr.probed = 1U;
#ifndef CATFISHOS_HOST_TEST
    s_fmr.raw_2f92 = rd16(FMR_BASE + FMR_R16_STAT_2F92);
    s_fmr.raw_2f9e = rd16(FMR_BASE + FMR_R16_FREQ_2F9E);
    s_fmr.raw_2fa0 = rd16(FMR_BASE + FMR_R16_CTRL_2FA0);
    s_fmr.raw_2fa8 = rd32(FMR_BASE + FMR_R16_ID_2FA8);
    s_fmr.hw_present = (s_fmr.raw_2fa8 != 0xFFFFFFFFU && s_fmr.raw_2fa8 != 0U) ? 1U : 0U;
#else
    s_fmr.hw_present = 0U;
#endif
    if (out != NULL) *out = s_fmr;
}

int fmr_init(void) {
    s_fmr.powered = 0U;
    s_fmr.muted = 0U;
    s_fmr.speaker = 0U;
    s_fmr.band = FMR_BAND_EU_US;
    s_fmr.hw_tuned = 0U;
    s_fmr.volume = 75U;
    s_fmr.rssi = 0U;
    s_fmr.freq_10khz = 9850U;
    fmr_probe(NULL);
    return FMR_OK;
}

int fmr_read_rssi(void) {
#ifndef CATFISHOS_HOST_TEST
    if (s_fmr.powered) {
        fmr_hw_refresh_regs();
    } else {
        s_fmr.raw_rssi = rd16(FMR_BASE + FMR_R16_RSSI);
        uint32_t r = s_fmr.raw_rssi;
        s_fmr.rssi = (uint8_t)((r > 255U) ? 255U : r);
    }
#endif
    return (int)s_fmr.rssi;
}

int fmr_set_power(int on) {
    if (!on) {
        if (!s_fmr.powered) {
            return FMR_OK;
        }
#ifndef CATFISHOS_HOST_TEST
        fmr_hw_power_off();
#else
        if (s_ops.set_audio_fm != NULL) (void)s_ops.set_audio_fm(0, s_fmr.speaker);
#endif
        s_fmr.powered = 0U;
        s_fmr.hw_tuned = 0U;
        return FMR_OK;
    }
    if (s_fmr.powered) {
        return FMR_OK;
    }
    int rc = FMR_OK;
#ifndef CATFISHOS_HOST_TEST
    rc = fmr_hw_power_on();
    if (rc != FMR_OK) {
        s_fmr.powered = 0U;
        s_fmr.hw_tuned = 0U;
        return rc;
    }
#else
    if (s_ops.set_audio_fm != NULL) (void)s_ops.set_audio_fm(1, s_fmr.speaker);
    s_fmr.hw_tuned = 1U;
#endif
    s_fmr.powered = 1U;
    return rc;
}

int fmr_set_freq(uint32_t freq_10khz) {
    uint32_t lo = 0U, hi = 0U;
    fmr_band_bounds(s_fmr.band, &lo, &hi);
    if (freq_10khz < lo || freq_10khz > hi) return FMR_ERR_INVAL;
    s_fmr.freq_10khz = freq_10khz;
#ifndef CATFISHOS_HOST_TEST
    if (s_fmr.powered) fmr_hw_tune(freq_10khz);
#endif
    return FMR_OK;
}

int fmr_seek(int dir) {
    uint32_t lo = 0U, hi = 0U;
    fmr_band_bounds(s_fmr.band, &lo, &hi);
    int32_t next = (int32_t)s_fmr.freq_10khz + ((dir < 0) ? -10 : 10);
    if (next < (int32_t)lo) next = (int32_t)hi;
    else if (next > (int32_t)hi) next = (int32_t)lo;
    return fmr_set_freq((uint32_t)next);
}

int fmr_set_mute(int mute) {
    s_fmr.muted = mute ? 1U : 0U;
#ifndef CATFISHOS_HOST_TEST
    if (s_fmr.powered) wr16(FMR_BASE + FMR_R16_MUTE, s_fmr.muted ? 0U : 1U);
#endif
    return FMR_OK;
}

int fmr_set_speaker(int spk) {
    s_fmr.speaker = spk ? 1U : 0U;
    if (s_fmr.powered && s_ops.set_audio_fm != NULL) {
        (void)s_ops.set_audio_fm(1, s_fmr.speaker);
    }
    return FMR_OK;
}

int fmr_set_volume(uint8_t pct) {
    if (pct > 100U) pct = 100U;
    s_fmr.volume = pct;
#ifndef CATFISHOS_HOST_TEST
    if (s_fmr.powered) wr16(FMR_BASE + FMR_R16_VOL, fmr_vol_pct_to_reg(pct));
#endif
    return FMR_OK;
}

int fmr_set_band(uint8_t band) {
    if (band != FMR_BAND_EU_US && band != FMR_BAND_JP) return FMR_ERR_INVAL;
    s_fmr.band = band;
    uint32_t lo = 0U, hi = 0U;
    fmr_band_bounds(band, &lo, &hi);
    if (s_fmr.freq_10khz < lo || s_fmr.freq_10khz > hi) return fmr_set_freq(lo);
    return FMR_OK;
}

void fmr_get_state(struct fmr_state *out) {
    if (out != NULL) *out = s_fmr;
}
