/*
 * fmr.h - PMB8815 / X-GOLD 215 on-die FM Radio (0xE1600000) driver.
 *
 * Firmware (12,288 B, CODE 0x6349E4DC) and RF curves (v25/v23) are extracted
 * and embedded LZSS-compressed in fmr_fw.c (7,374 B, zero OneNAND dependency).
 */
#ifndef CATFISHOS_FMR_H
#define CATFISHOS_FMR_H

#include <stdint.h>

#define FMR_BASE        0xE1600000U
#define FMR_BAND_EU_US  0U /* 87.5..108.0 MHz (10 kHz units: 8750..10800) */
#define FMR_BAND_JP     1U /* 76.0..90.0 MHz  (10 kHz units: 7600..9000)  */

#define FMR_OK          0
#define FMR_ERR_INVAL   (-1)
#define FMR_ERR_NO_HW   (-2)
#define FMR_ERR_IO      (-3)

extern const uint16_t g_fmr_v25[16];
extern const uint16_t g_fmr_v23[16];
extern const uint32_t g_fmr_fw_lzss_len;
extern const uint8_t  g_fmr_fw_lzss[];

struct fmr_ops {
    void (*msleep)(uint32_t ms);
    void (*udelay)(uint32_t us);
    int  (*set_audio_fm)(int on, int speaker);
    int  (*set_dsp_w4)(uint16_t w4);
    void (*set_dvfs_hold)(int hold);
    int  (*nand_stream)(uint32_t block, uint32_t page, uint32_t off,
                        uint8_t *dst, uint32_t len);
};

struct fmr_state {
    uint8_t  probed;
    uint8_t  hw_present;
    uint8_t  powered;
    uint8_t  muted;
    uint8_t  speaker;
    uint8_t  band;
    uint8_t  hw_tuned;
    uint8_t  volume;     /* 0..100 */
    uint8_t  rssi;       /* 0..255 from 0x2F4A + 72 (fallback: 0x2EEE) */
    uint8_t  rc_cal;
    uint8_t  cap1;
    uint8_t  cap2;
    uint8_t  lo_side;
    uint8_t  emi_2c;
    uint8_t  dcdc_24c;
    uint8_t  f9f0_w4;    /* Stock sub_4014F9F0 -> DSP cmd 23[4] */
    int16_t  rssi_dbuv;  /* Stock sub_4014DAA0: (int16_t)rd16(0x2F4A) + 72 */
    int16_t  noise;      /* Stock sub_4014CE90: 3*(15-q1) + 4*(15-q2) + (1-q3) */
    uint32_t freq_10khz;
    uint32_t fw_wr0;
    uint32_t fw_rd0;
    uint32_t vco_cnt;
    uint16_t raw_2f92;
    uint16_t raw_2f9e;
    uint16_t raw_2fa0;
    uint16_t raw_2ee8;   /* 0x2EE8 (sub_4014DAF4): live continuous RSSI */
    uint16_t raw_rssi;   /* 0x2EEE (error/variance metric) */
    uint16_t raw_2f4a;
    uint16_t raw_2f44;
    uint16_t raw_2f46;
    uint16_t raw_2f48;
    uint16_t raw_2fb8;
    uint16_t raw_2ed4;
    uint16_t raw_2ec0;
    uint32_t raw_2fa8;
};

void fmr_set_ops(const struct fmr_ops *ops);
int  fmr_init(void);
void fmr_probe(struct fmr_state *out);

int  fmr_set_power(int on);
int  fmr_set_freq(uint32_t freq_10khz);
int  fmr_seek(int dir);
int  fmr_set_mute(int mute);
int  fmr_set_speaker(int spk);
int  fmr_set_volume(uint8_t pct);
int  fmr_set_band(uint8_t band);
int  fmr_read_rssi(void);
void fmr_get_state(struct fmr_state *out);

/* Pure integer helpers (exposed for host ASan/UBSan testing). */
void     fmr_calc_lo_div(uint32_t lo_freq_hz, uint32_t *out_div, uint32_t *out_n23);
void     fmr_vco_split_caps(uint32_t v, uint8_t *out_cap1, uint8_t *out_cap2);
int16_t  fmr_combine_rssi_img(int16_t rssi, int16_t img);
uint16_t fmr_vol_pct_to_reg(uint8_t pct);
uint8_t  fmr_f9f0_lookup(uint32_t freq_10khz);
int16_t  fmr_noise_metric(uint16_t q1, uint16_t q2, uint16_t q3);

#endif /* CATFISHOS_FMR_H */
