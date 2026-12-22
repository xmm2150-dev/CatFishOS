/*
 * test_audio.c - Host ASan/UBSan verification suite for PMB8815 DSP & audio.
 */
#include "audio.h"
#include "audio_priv.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------- Mock Hardware State (SCU, PMU, PCL, DSP, OneNAND) ---------- */

static uint32_t g_scu_18;
static uint32_t g_scu_30;
static uint32_t g_scu_60 = 0x1700U;
static uint32_t g_scu_10a0 = 0x00071313U;
static uint32_t g_scu_10b0 = 0x0303000AU;
static uint32_t g_scu_10b4 = 0x00000003U;
static uint32_t g_scu_10b8;
static uint32_t g_scu_10bc;
static uint32_t g_scu_10c0 = 0x81E11692U;
static uint32_t g_scu_20a8 = 0x0000000CU;
static uint32_t g_scu_20b0;
static uint32_t g_scu_dsp_ien;
static uint32_t g_scu_dsp_iclr;
static uint32_t g_pcl_ear_amp = 0x0000A300U;
static uint32_t g_pmu_sync_ctrl;
static uint32_t g_pmu_sync_trig;
static uint32_t g_pmu_220 = 0x003C0013U;
static uint32_t g_pmu_224 = 0x00000010U;

static uint16_t g_dsp_ram[0x1800]; /* Covers 0xE3300000..0xE3302FFF halfwords */
static uint32_t g_dsp_ctrl = 3U;
static uint32_t g_dsp_d2a_stat;
static uint32_t g_dsp_d2a_clr;
static uint16_t g_dsp_last_cmd;
static uint32_t g_dsp_suppress_boot_id;
static uint32_t g_dsp_cmd_hist[1024];
static uint32_t g_dsp_cmd_cnt;
static uint32_t g_dsp_patched_xpeek;
static uint16_t g_dsp_last_ramp;
static uint16_t g_dsp_last_cmd33[16];
static uint32_t g_evt_tone_done;
static uint32_t g_evt_pcm;
static uint32_t g_evt_pcm_tx;
static uint32_t g_evt_pcm_rx;
static uint32_t g_log_cnt;
static uint32_t g_log_mic_res_nz;

static int cmd_hist_index(uint16_t cmd) {
    uint32_t n = (g_dsp_cmd_cnt < 1024U) ? g_dsp_cmd_cnt : 1024U;
    for (uint32_t i = 0U; i < n; i++) {
        if (g_dsp_cmd_hist[i] == cmd) {
            return (int)i;
        }
    }
    return -1;
}

static int cmd_hist_contains(uint16_t cmd) {
    return (cmd_hist_index(cmd) >= 0) ? 1 : 0;
}

static uint32_t cmd_hist_count(uint16_t cmd) {
    uint32_t n = (g_dsp_cmd_cnt < 1024U) ? g_dsp_cmd_cnt : 1024U;
    uint32_t c = 0U;
    for (uint32_t i = 0U; i < n; i++) {
        if (g_dsp_cmd_hist[i] == cmd) {
            c++;
        }
    }
    return c;
}

static uint8_t  g_fake_nand[64][64][2048];
static uint32_t g_nand_reads;
static uint32_t g_nand_max_blk;

static void reset_hw_mocks(void) {
    g_scu_18 = 0U;
    g_scu_30 = 0U;
    g_scu_60 = 0x1700U;
    g_scu_10a0 = 0x00071313U;
    g_scu_10b0 = 0x0303000AU;
    g_scu_10b4 = 0x00000003U;
    g_scu_10b8 = 0U;
    g_scu_10bc = 0U;
    g_scu_10c0 = 0x81E11692U;
    g_scu_20a8 = 0x0000000CU;
    g_scu_20b0 = 0U;
    g_scu_dsp_ien = 0U;
    g_scu_dsp_iclr = 0U;
    g_pcl_ear_amp = 0x0000A300U;
    g_pmu_sync_ctrl = 0U;
    g_pmu_sync_trig = 0U;
    g_pmu_220 = 0x003C0013U;
    g_pmu_224 = 0x00000010U;
    memset(g_dsp_ram, 0, sizeof(g_dsp_ram));
    g_dsp_ctrl = 3U;
    g_dsp_d2a_stat = 0U;
    g_dsp_d2a_clr = 0U;
    g_dsp_last_cmd = 0U;
    g_dsp_suppress_boot_id = 0U;
    memset(g_dsp_cmd_hist, 0, sizeof(g_dsp_cmd_hist));
    g_dsp_cmd_cnt = 0U;
    g_dsp_patched_xpeek = 0U;
    g_dsp_last_ramp = 0U;
    memset(g_dsp_last_cmd33, 0, sizeof(g_dsp_last_cmd33));
    g_evt_tone_done = 0U;
    g_evt_pcm = 0U;
    g_evt_pcm_tx = 0U;
    g_evt_pcm_rx = 0U;
    g_log_cnt = 0U;
    g_log_mic_res_nz = 0U;
    memset(g_fake_nand, 0xFF, sizeof(g_fake_nand));
    g_nand_reads = 0U;
    g_nand_max_blk = 0U;
}

static uint32_t mock_rd32(uint32_t addr) {
    switch (addr) {
    case SCU_RST_CTRL:   return g_scu_18;
    case SCU_DSP_IRQ0:   return g_scu_30;
    case SCU_CHIP_REV:   return g_scu_60;
    case SCU_CLK_10A0:   return g_scu_10a0;
    case SCU_CLK_10B0:   return g_scu_10b0;
    case SCU_CLK_10B4:   return g_scu_10b4;
    case SCU_CLK_10B8:   return g_scu_10b8;
    case SCU_CLK_10BC:   return g_scu_10bc;
    case SCU_CLK_10C0:   return g_scu_10c0;
    case SCU_PWR_20A8:   return g_scu_20a8;
    case SCU_CLK_20B0:   return g_scu_20b0;
    case SCU_DSP_IEN:    return g_scu_dsp_ien;
    case SCU_DSP_ICLR:   return g_scu_dsp_iclr;
    case PCL_EAR_AMP_EN: return g_pcl_ear_amp;
    case PMU_SYNC_CTRL:  return g_pmu_sync_ctrl;
    case PMU_SYNC_STAT:  return 0U;
    case PMU_SYNC_TRIG:  return g_pmu_sync_trig;
    case PMU_ANALOG_LDO: return g_pmu_220;
    case PMU_ANALOG_LDO + 4U: return g_pmu_224;
    case DSP_CTRL:       return g_dsp_ctrl;
    case DSP_D2A_STAT:   return g_dsp_d2a_stat;
    default: return 0U;
    }
}

static void mock_wr32(uint32_t addr, uint32_t val) {
    switch (addr) {
    case SCU_RST_CTRL:
        g_scu_18 = val;
        /* DPRAM / DSP ID only come up if DSP_CTRL CLC was woken (0x100, bits [1:0] == 0) first */
        if ((val & 1U) == 0U && g_dsp_suppress_boot_id == 0U && (g_dsp_ctrl & 3U) == 0U) {
            g_dsp_ram[(DSP_ID_REG - DSP_BASE) >> 1] = DSP_BOOT_ID;
            g_dsp_ram[(DSP_VER_REG - DSP_BASE) >> 1] = 0x3728U;
        }
        break;
    case SCU_DSP_IRQ0:   g_scu_30 = val; break;
    case SCU_CLK_10A0:   g_scu_10a0 = val; break;
    case SCU_CLK_10B0:   g_scu_10b0 = val; break;
    case SCU_CLK_10B4:   g_scu_10b4 = val; break;
    case SCU_CLK_10B8:   g_scu_10b8 = val; break;
    case SCU_CLK_10BC:   g_scu_10bc = val; break;
    case SCU_CLK_10C0:   g_scu_10c0 = val; break;
    case SCU_PWR_20A8:   g_scu_20a8 = val; break;
    case SCU_CLK_20B0:   g_scu_20b0 = val; break;
    case SCU_DSP_IEN:    g_scu_dsp_ien = val; break;
    case SCU_DSP_ICLR:   g_scu_dsp_iclr |= val; break;
    case PCL_EAR_AMP_EN: g_pcl_ear_amp = val; break;
    case PMU_SYNC_CTRL:  g_pmu_sync_ctrl = val; break;
    case PMU_SYNC_TRIG:  g_pmu_sync_trig = val; break;
    case PMU_ANALOG_LDO: g_pmu_220 = val; break;
    case PMU_ANALOG_LDO + 4U: g_pmu_224 = val; break;
    case DSP_CTRL:
        /* CLC behavior: writing bit0=0 (DISR=0) clears bit1 (DISS=0) once enabled */
        g_dsp_ctrl = (val & ~2U) | ((val & 1U) ? 2U : 0U);
        break;
    case DSP_D2A_CLR:
        g_dsp_d2a_clr |= val;
        g_dsp_d2a_stat &= ~val;
        break;
    case DSP_A2D_TRIG:
        if ((val & 7U) != 0U) {
            uint32_t slot = (val & 1U) ? 0U : ((val & 2U) ? 1U : 2U);
            uint32_t sbase = (slot == 0U) ? DSP_SLOT0_BASE
                           : ((slot == 1U) ? DSP_SLOT1_BASE : DSP_SLOT2_BASE);
            if (g_dsp_last_cmd == 0U && sbase == DSP_SLOT0_BASE) {
                uint16_t ltype = g_dsp_ram[(DSP_LOAD_TYPE - DSP_BASE) >> 1];
                uint16_t laddr = g_dsp_ram[(DSP_LOAD_ADDR - DSP_BASE) >> 1];
                uint16_t lcnt  = g_dsp_ram[(DSP_LOAD_CNT - DSP_BASE) >> 1];
                if (ltype == 0U && (laddr == 0x0FC0U || laddr == 0x0FFCU)) {
                    g_dsp_patched_xpeek = 1U;
                }
                if (lcnt == 0U && ltype == 2U && laddr == 0x0020U) {
                    g_dsp_d2a_stat &= ~val;
                    g_dsp_last_cmd = 1U;
                    break;
                }
            }
            if (g_dsp_last_cmd != 0U) {
                uint16_t cmd = g_dsp_ram[(sbase - DSP_BASE) >> 1];
                g_dsp_last_cmd = cmd;
                if (g_dsp_cmd_cnt < 1024U) {
                    g_dsp_cmd_hist[g_dsp_cmd_cnt++] = cmd;
                }
                if (cmd == DSP_CMD_GAIN_RAMP) {
                    g_dsp_last_ramp = g_dsp_ram[((sbase + 2U) - DSP_BASE) >> 1];
                }
                if (cmd == DSP_CMD_GAIN_BLK1) {
                    uint32_t widx = (sbase + 2U - DSP_BASE) >> 1;
                    for (uint32_t i = 0U; i < 16U; i++) {
                        g_dsp_last_cmd33[i] = g_dsp_ram[widx + i];
                    }
                }
                g_dsp_ram[(sbase - DSP_BASE) >> 1] = (uint16_t)(0U - cmd);
            }
            g_dsp_d2a_stat &= ~val;
        }
        break;
    default: break;
    }
}

static uint16_t mock_rd16(uint32_t addr) {
    assert(addr >= DSP_BASE + 0x1000U); /* 0xE3300000..0x001C must use 32-bit AHB */
    if (addr >= DSP_BASE && addr < DSP_BASE + 0x3000U) {
        return g_dsp_ram[(addr - DSP_BASE) >> 1];
    }
    return 0U;
}

static void mock_wr16(uint32_t addr, uint16_t val) {
    assert(addr >= DSP_BASE + 0x1000U); /* 0xE3300000..0x001C must use 32-bit AHB */
    if (addr >= DSP_BASE && addr < DSP_BASE + 0x3000U) {
        g_dsp_ram[(addr - DSP_BASE) >> 1] = val;
    }
}

static int mock_nand_read(uint32_t block, uint32_t page, uint8_t *out) {
    assert(block < AUDIO_NAND_GUARD_BLOCK);
    assert(block < 64U && page < 64U);
    g_nand_reads++;
    if (block > g_nand_max_blk) g_nand_max_blk = block;
    memcpy(out, g_fake_nand[block][page], 2048U);
    return AUDIO_OK;
}

static void write_le16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)(v >> 8);
}

static uint32_t build_synthetic_dsp_v3(uint8_t *buf, uint32_t cap) {
    (void)cap;
    uint32_t pos = 0U;
    /* Section 0 matches match_dsp_v3_hdr(): type=0, dst=0x0006, cnt=2, {0x4180, 0x114B} */
    write_le16(buf + pos, 0U); pos += 2U;
    write_le16(buf + pos, 0x0006U); pos += 2U;
    write_le16(buf + pos, 2U); pos += 2U;
    write_le16(buf + pos, 0x4180U); pos += 2U;
    write_le16(buf + pos, 0x114BU); pos += 2U;
    /* Section 1: type=0, dst=0x000E, cnt=3 */
    write_le16(buf + pos, 0U); pos += 2U;
    write_le16(buf + pos, 0x000EU); pos += 2U;
    write_le16(buf + pos, 3U); pos += 2U;
    write_le16(buf + pos, 0x1111U); pos += 2U;
    write_le16(buf + pos, 0x2222U); pos += 2U;
    write_le16(buf + pos, 0x3333U); pos += 2U;
    /* Section 2: type=1 data RAM */
    write_le16(buf + pos, 1U); pos += 2U;
    write_le16(buf + pos, 0x0200U); pos += 2U;
    write_le16(buf + pos, 2U); pos += 2U;
    write_le16(buf + pos, 0xABCDU); pos += 2U;
    write_le16(buf + pos, 0x1234U); pos += 2U;
    /* End marker: type=2, entry=0x0020, cnt=0 */
    write_le16(buf + pos, 2U); pos += 2U;
    write_le16(buf + pos, 0x0020U); pos += 2U;
    write_le16(buf + pos, 0U); pos += 2U;
    return pos;
}

static void place_nand_stream(uint32_t blk, uint32_t pg, uint32_t off,
                              const uint8_t *src, uint32_t len) {
    for (uint32_t i = 0U; i < len; i++) {
        g_fake_nand[blk][pg][off] = src[i];
        off++;
        if (off >= 2048U) {
            off = 0U;
            pg++;
            if (pg >= 64U) {
                pg = 0U;
                blk++;
            }
        }
    }
}

static void noop_ms(uint32_t ms) { (void)ms; }
static void noop_us(uint32_t us) { (void)us; }
static void test_on_evt(uint32_t evt, uint32_t arg) {
    (void)arg;
    if (evt == AUDIO_EVT_TONE_DONE) g_evt_tone_done++;
    if (evt == AUDIO_EVT_PCM_FRAME) g_evt_pcm++;
    if (evt == AUDIO_EVT_PCM_TX) g_evt_pcm_tx++;
    if (evt == AUDIO_EVT_PCM_RX) g_evt_pcm_rx++;
}
static void test_log(const char *tag, uint32_t a, uint32_t b, uint32_t c) {
    (void)a;
    (void)b;
    g_log_cnt++;
    if (tag != NULL && strcmp(tag, "probe mic res") == 0 && c > 0U) {
        g_log_mic_res_nz += c;
    }
}

int main(void) {
    /* 1. Validate Q15 trigonometry & AFE encoding */
    assert(audio_q15_sin_phase(0U) == 0);
    assert(audio_q15_sin_phase(0x40000000U) == 32767);
    assert(audio_q15_sin_phase(0x80000000U) == 0);
    assert(audio_q15_sin_phase(0xC0000000U) == -32767);
    assert(audio_q15_cos_hz(0U) == 32767);
    assert(audio_q15_cos_hz(2000U) < 100 && audio_q15_cos_hz(2000U) > -100);
    assert(audio_q15_cos_hz(4000U) < -32700);

    uint16_t w20[8], w23[9];
    audio_afe_build_words(AUDIO_ROUTE_HS, AUDIO_MIC_AUX, 80U, 75U, 0, w20, w23);
    assert(w20[0] == 2U);
    assert(w20[2] == 0x06E0U);
    assert((w20[3] & 0x0C0EU) == 0x0C0EU);
    assert((w20[4] & 0x0020U) == 0x0020U); /* MIC2 bit 5 */
    assert(w20[6] == 0x0020U);             /* sub_40102338 steady-state; bit 8 (0x0100 FM bypass) clear */
    assert((w20[7] & 0x1040U) == 0x1040U); /* Master AFE + MIC2 mux */
    assert(w23[0] == 2U && w23[4] == 130U && w23[5] == 0xFFFFU && w23[6] == 0U);

    audio_afe_build_words(AUDIO_ROUTE_SPK, AUDIO_MIC_NONE, 80U, 0U, 0, w20, w23);
    assert(w20[0] == 2U && w20[2] == 0x0630U && w20[3] == 0x0080U);
    assert(w20[4] == 0x0040U && (w20[5] & 0x0001U) == 1U &&
           w20[6] == 0x0000U && w20[7] == 0x1100U);
    assert(w23[0] == 2U && w23[4] == 130U && w23[5] == 0xFFFFU);

    audio_afe_build_words(AUDIO_ROUTE_SPK, AUDIO_MIC_MAIN, 100U, 70U, 0, w20, w23);
    assert(w20[2] == 0x0630U && w20[3] == 0x0080U && (w20[4] & 0x0100U) == 0x0100U &&
           (w20[5] & 0x000FU) == 0x000FU && w20[6] == 0x0000U); /* spk_pga=7 max gain, FM bypass clear */
    assert((w20[7] & 0x1910U) == 0x1910U && (w20[7] & 0x0060U) == 0U && w23[4] == 150U);

    /* Volume monotonicity for all 3 routes (SPK ascending gain 2..7; RCV & HS descending atten 6..0) */
    uint16_t w20_lo[8], w20_hi[8];
    audio_afe_build_words(AUDIO_ROUTE_SPK, AUDIO_MIC_NONE, 20U, 0U, 0, w20_lo, w23);
    audio_afe_build_words(AUDIO_ROUTE_SPK, AUDIO_MIC_NONE, 100U, 0U, 0, w20_hi, w23);
    assert(((w20_lo[5] >> 1) & 7U) < ((w20_hi[5] >> 1) & 7U));
    assert(((w20_hi[5] >> 1) & 7U) == 7U);

    audio_afe_build_words(AUDIO_ROUTE_RCV, AUDIO_MIC_NONE, 20U, 0U, 0, w20_lo, w23);
    audio_afe_build_words(AUDIO_ROUTE_RCV, AUDIO_MIC_NONE, 100U, 0U, 0, w20_hi, w23);
    assert(((w20_lo[2] >> 1) & 7U) > ((w20_hi[2] >> 1) & 7U));
    assert(((w20_hi[2] >> 1) & 7U) == 0U);

    audio_afe_build_words(AUDIO_ROUTE_HS, AUDIO_MIC_NONE, 20U, 0U, 0, w20_lo, w23);
    audio_afe_build_words(AUDIO_ROUTE_HS, AUDIO_MIC_NONE, 100U, 0U, 0, w20_hi, w23);
    assert(((w20_lo[3] >> 4) & 7U) > ((w20_hi[3] >> 4) & 7U));
    assert(((w20_hi[3] >> 4) & 7U) == 0U);

    /* MIC PGA spans 0..26 (CODE 0x63469E30); TX-only does not touch w[5] and sets 0x1800 */
    audio_afe_build_words(AUDIO_ROUTE_NONE, AUDIO_MIC_MAIN, 0U, 0U, 0, w20, w23);
    assert((w20[4] & 0x1FU) == 0U && w20[5] == 0U && (w20[7] & 0x1800U) == 0x1800U);
    audio_afe_build_words(AUDIO_ROUTE_NONE, AUDIO_MIC_MAIN, 0U, 70U, 0, w20, w23);
    assert((w20[4] & 0x1FU) == 18U && w20[5] == 0U && (w20[7] & 0x1800U) == 0x1800U);
    audio_afe_build_words(AUDIO_ROUTE_NONE, AUDIO_MIC_MAIN, 0U, 100U, 0, w20, w23);
    assert((w20[4] & 0x1FU) == 26U && w20[5] == 0U && (w20[7] & 0x1800U) == 0x1800U);

    /* DSP digital gain LUT (CODE 0x6348CB88): exact anchors & monotonicity across 0..100% */
    assert(audio_pct_to_dsp_gain(0U) == 0U);
    assert(audio_pct_to_dsp_gain(25U) == 218U);
    assert(audio_pct_to_dsp_gain(50U) == 919U);
    assert(audio_pct_to_dsp_gain(75U) == 3876U);
    assert(audio_pct_to_dsp_gain(100U) == 16345U);
    for (uint8_t p = 0U; p < 100U; p++) {
        assert(audio_pct_to_dsp_gain(p) <= audio_pct_to_dsp_gain((uint8_t)(p + 1U)));
    }

    audio_afe_build_words(AUDIO_ROUTE_RCV, AUDIO_MIC_NONE, 100U, 0U, 0, w20, w23);
    assert((w20[2] & 0x0641U) == 0x0641U && w20[3] == 0x0080U && w20[6] == 0x0000U &&
           w20[7] == 0x1100U);

    audio_afe_build_words(AUDIO_ROUTE_SPK, AUDIO_MIC_NONE, 80U, 0U, 1, w20, w23);
    assert(w20[0] == 0U && w20[2] == 0U && w20[5] == 0U && w23[4] == 0U);

    /* 2. Validate mic DC-block + peak/RMS estimator */
    int16_t dc_sig[40];
    for (uint32_t i = 0U; i < 40U; i++) {
        dc_sig[i] = 4000;
    }
    int32_t dc_q8 = 4000 * 256;
    uint16_t peak = 999U, rms = 999U;
    audio_mic_analyze_frame(dc_sig, 40U, &dc_q8, &peak, &rms);
    assert(peak == 0U && rms == 0U);

    int16_t sq_sig[40];
    for (uint32_t i = 0U; i < 40U; i++) {
        sq_sig[i] = (i & 1U) ? 10000 : -10000;
    }
    dc_q8 = 0;
    audio_mic_analyze_frame(sq_sig, 40U, &dc_q8, &peak, &rms);
    assert(peak >= 9800U && rms >= 9800U && rms <= 10200U);

    /* 3. Validate DSP section image parser bounds */
    uint8_t fw[128];
    memset(fw, 0, sizeof(fw));
    uint32_t fw_len = build_synthetic_dsp_v3(fw, sizeof(fw));
    uint16_t secs = 0U, entry = 0U;
    uint32_t used = 0U;
    assert(audio_dsp_validate_image(fw, fw_len, &secs, &entry, &used) == AUDIO_OK);
    assert(secs == 3U && entry == 0x0020U && used == fw_len);
    assert(audio_dsp_validate_image(fw, fw_len - 7U, NULL, NULL, NULL) == AUDIO_ERR_FORMAT);
    fw[0] = 9U; /* corrupt section type */
    assert(audio_dsp_validate_image(fw, fw_len, NULL, NULL, NULL) == AUDIO_ERR_FORMAT);
    (void)build_synthetic_dsp_v3(fw, sizeof(fw));

    /* 4. Embedded 12,366-byte TeakLite DSP v3 boot + tone + PCM + mic loopback */
    reset_hw_mocks();
    audio_host_reset();
    audio_host_set_io(mock_rd32, mock_wr32, mock_rd16, mock_wr16);
    static const struct audio_ops ops = { noop_ms, noop_us, test_on_evt, test_log };
    audio_set_ops(&ops);

    assert(audio_init() == AUDIO_OK);
    assert(g_nand_reads == 0U); /* Embedded firmware does not touch OneNAND */
    assert((g_scu_10a0 & 0x0505U) == 0x0505U);
    assert((g_scu_20a8 & 0x00000004U) == 0U);
    assert((g_scu_10b0 & 0x00070000U) == 0x00020000U);
    assert((g_scu_10b4 & 0x007F0000U) == 0x00410000U);
    assert((g_scu_10b8 & 0x3F000000U) == 0x0A000000U);
    assert((g_scu_10c0 & 0x80801600U) == 0x80801400U);
    assert((g_scu_20b0 & 0xC03F0000U) == 0xC03F0000U);
    assert((g_scu_dsp_ien & 0xCC00U) == 0xCC00U);
    assert(g_dsp_ram[(DSP_FILTER_TBL_BASE + 324U - DSP_BASE) >> 1] == 0x02C4U);

    struct audio_state st;
    audio_get_state(&st);
    assert(st.dsp_booted == 1U && st.fw_loaded == 1U &&
           st.fw_sections == 25U && st.fw_bytes == AUDIO_DSP_V3_FW_BYTES);
    assert(st.dsp_id == DSP_BOOT_ID && st.dsp_ver == 0x3728U);
    assert(st.fail_stage == 0U && g_dsp_ctrl == 0x0100U);
    assert(g_dsp_patched_xpeek == 0U); /* Pure stock DSP v3 sections only (no P:0FC0/0FFC patch) */
    assert(g_dsp_last_ramp == 22937U); /* CODE sub_4010E30C default (0x5999), not 500 */
    assert(g_dsp_cmd_cnt >= 4U && g_dsp_cmd_hist[0] == DSP_CMD_BOOT_INFO);
    assert(cmd_hist_contains(DSP_CMD_GAIN_RAMP) && cmd_hist_contains(DSP_CMD_GAIN_BLK1) &&
           cmd_hist_contains(DSP_CMD_GAIN_BLK2) && cmd_hist_contains(DSP_CMD_GAIN_BLK3) &&
           cmd_hist_contains(DSP_CMD_MIX_INIT));
    /* cmd 40 (MIX_INIT) zeroes X:0x5DB0..5DCB, so it MUST precede cmd 33 (GAIN_BLK1) */
    assert(cmd_hist_index(DSP_CMD_MIX_INIT) < cmd_hist_index(DSP_CMD_GAIN_BLK1));

    /* Headset PA (EAR_AMP_EN PCL idx 9 = 0xE4800044) must write exact 0x0500/0x0700 (clearing boot 0xA000) */
    assert(PCL_EAR_AMP_EN == 0xE4800044U);
    assert(g_pcl_ear_amp == 0x0500U);
    assert(audio_set_route(AUDIO_ROUTE_HS) == AUDIO_OK);
    assert(g_pcl_ear_amp == 0x0500U); /* No active stream yet */
    assert(audio_tone_start(440U, 880U, 20U, 80U) == AUDIO_OK);
    assert(g_pcl_ear_amp == 0x0700U); /* Active on HS! */
    assert((g_pmu_224 & 0x10U) == 0U);         /* PMU analog LDO enabled */
    assert(g_dsp_ram[(DSP_TONE_BUF + 12U - DSP_BASE) >> 1] == 160U); /* 20ms * 8 */
    assert(g_dsp_ram[(DSP_TONE_BUF + 16U - DSP_BASE) >> 1] == 10U);  /* tdesc[8] = 10 */
    struct audio_debug adbg;
    audio_get_debug(&adbg);
    /* 0->1 AFE start uses cmd20[0]=3; keep MIC/AFE bits intact (w4=0x01xx, w7=0x1910)
     * as clearing them to w4=0x0040/w7=0x1100 broke HS on hardware.
     * 440Hz @ 80% Q15 sin ~= 8877 (not ~88!) */
    assert(adbg.cmd20[0] == 3U && (adbg.cmd20[4] & 0x0100U) == 0x0100U &&
           adbg.cmd20[6] == 0x0020U && (adbg.cmd20[7] & 0x1910U) == 0x1910U &&
           adbg.tdesc[6] == 160U && adbg.tdesc[8] == 10U);
    assert(adbg.tdesc[1] > 4000U && adbg.tdesc[3] > 8000U);
    assert(adbg.dsp_audio_en == 1U && adbg.cmd28[0] == 1U &&
           adbg.cmd28[9] == 0x7FFFU && adbg.cmd28[6] == 0U &&
           adbg.cmd34[1] == 0x2000U && adbg.cmd34[2] > 0U);
    assert(cmd_hist_contains(DSP_CMD_AUDIO_EN) && cmd_hist_contains(DSP_CMD_RATE_CTRL) &&
           cmd_hist_contains(DSP_CMD_MIX_27) && cmd_hist_contains(DSP_CMD_MIX_DAC) &&
           cmd_hist_contains(DSP_CMD_MIX_DAC_R));

    /* Updating volume while active uses cmd20[0]=2, scales cmd 33[2..3] (<= 0x2000 unity,
     * covering beep, chime, AND DSP-native loopback), keeps cmd 34[2] at unity 0x2000,
     * and does not re-send cmd 24 */
    uint32_t cmd24_cnt_before = cmd_hist_count(DSP_CMD_AUDIO_EN);
    uint16_t dac33_before = g_dsp_last_cmd33[2];
    assert(adbg.cmd34[2] == 0x2000U && dac33_before > 0U && dac33_before == g_dsp_last_cmd33[3]);
    assert(audio_set_volume(90U) == AUDIO_OK);
    audio_get_debug(&adbg);
    assert(adbg.cmd20[0] == 2U);
    assert(adbg.cmd34[2] == 0x2000U);
    assert(g_dsp_last_cmd33[2] > dac33_before && g_dsp_last_cmd33[2] <= 0x2000U &&
           g_dsp_last_cmd33[2] == g_dsp_last_cmd33[3]);
    assert(cmd_hist_count(DSP_CMD_AUDIO_EN) == cmd24_cnt_before);

    /* Mute must drop EAR_AMP_EN immediately, unmute restores it (AFE remains active via MIC_MAIN) */
    assert(audio_set_mute(1) == AUDIO_OK);
    assert(g_pcl_ear_amp == 0x0500U);
    assert(audio_set_mute(0) == AUDIO_OK);
    assert(g_pcl_ear_amp == 0x0700U);
    audio_get_debug(&adbg);
    assert(adbg.cmd20[0] == 2U);

    /* Poll countdown completes 20 ms tone cleanly */
    for (int i = 0; i < 4; i++) {
        audio_poll_5ms();
    }
    audio_get_state(&st);
    assert(st.tone_active == 0U && g_evt_tone_done == 1U);
    assert(g_pcl_ear_amp == 0x0500U);

    /* Chime playback populates TX ring and streams frames to DSP_PCM_TX_BUF */
    assert(audio_set_route(AUDIO_ROUTE_SPK) == AUDIO_OK);
    assert(audio_play_chime(AUDIO_CHIME_BOOT) == AUDIO_OK);
    audio_get_state(&st);
    assert(st.pcm_tx_active == 1U && st.tx_buffered > 2000U);
    audio_get_debug(&adbg);
    assert(adbg.cmd28[0] == 1U && adbg.cmd28[6] == 0x7FFFU && adbg.cmd35[1] == 0x2000U);
    for (int i = 0; i < 6; i++) {
        audio_poll_5ms();
    }
    audio_get_state(&st);
    assert(st.tx_frames == 6U);

    /* Microphone RX + DC removal + DSP-native direct loopback (cmd 27/28/76 w[1]=0x7FFF, no cmd 58) */
    audio_stop_all();
    for (uint32_t i = 0U; i < AUDIO_PCM_FRAME_SAMPLES; i++) {
        g_dsp_ram[((DSP_PCM_RX_BUF - DSP_BASE) >> 1) + i] = (uint16_t)(int16_t)((i & 1U) ? 8000 : -8000);
    }
    assert(audio_set_loopback(1) == AUDIO_OK);
    audio_get_debug(&adbg);
    audio_get_state(&st);
    assert(st.pcm_tx_active == 0U && st.pcm_rx_active == 1U && st.loopback == 1U);
    assert(adbg.cmd28[0] == 1U && adbg.cmd28[1] == 0x7FFFU && adbg.cmd28[6] == 0U &&
           adbg.cmd32[0] == 1U && adbg.cmd32[1] == 0x7FFFU && adbg.cmd32[2] == 0U &&
           adbg.cmd32[10] == 0U &&
           adbg.cmd35[0] == 0x2000U && adbg.cmd35[1] == 0U && adbg.cmd34[6] > 0U);
    audio_poll_5ms();
    audio_get_state(&st);
    assert(st.rx_frames == 1U);
    assert(st.mic_rms_q15 >= 7000U && st.mic_peak_q15 >= 7500U);
    int16_t rx_out[64];
    assert(audio_pcm_rx_read(rx_out, 64U) == AUDIO_PCM_FRAME_SAMPLES);
    assert(audio_set_loopback(0) == AUDIO_OK);
    audio_get_debug(&adbg);
    assert(adbg.cmd28[0] == 0U && adbg.cmd28[1] == 0U && adbg.cmd32[0] == 1U);
    audio_stop_all();
    audio_get_debug(&adbg);
    assert(adbg.dsp_audio_en == 0U && adbg.cmd28[0] == 0U && adbg.cmd32[0] == 0U &&
           adbg.cmd35[0] == 0U && adbg.cmd35[1] == 0U);
    assert((g_pmu_224 & 0x10U) == 0x10U); /* LDO disabled at idle */

    /* DSP IRQ dispatcher clears SCU & DSP ack bits (including DSP_INT2 D2A bits 8..9) and emits IPC notice */
    g_scu_dsp_iclr = 0U;
    g_dsp_d2a_clr = 0U;
    g_dsp_d2a_stat = 0x0300U;
    audio_dsp_irq_handler(DSP_ICU_BASE + 2U);
    assert((g_scu_dsp_iclr & (0x0100U << 2)) != 0U);
    assert((g_dsp_d2a_clr & ((1U << 2) | 0x0300U)) == ((1U << 2) | 0x0300U));
    g_dsp_ram[(DSP_PCM_STAT_REG - DSP_BASE) >> 1] = AUDIO_PCM_FRAME_SAMPLES;
    assert(audio_play_chime(AUDIO_CHIME_BOOT) == AUDIO_OK);
    assert(audio_pcm_rx_start(AUDIO_MIC_MAIN) == AUDIO_OK);
    audio_get_state(&st);
    uint32_t tx0 = st.tx_frames, rx0 = st.rx_frames;
    g_evt_pcm = g_evt_pcm_tx = g_evt_pcm_rx = 0U;
    audio_dsp_irq_handler(DSP_ICU_BASE + 2U);
    assert(g_evt_pcm == 0U && g_evt_pcm_tx == 0U && g_evt_pcm_rx == 0U);
    audio_dsp_irq_handler(DSP_ICU_BASE + 6U);
    assert(g_evt_pcm_tx == 1U && g_evt_pcm_rx == 0U);
    audio_handle_event(AUDIO_EVT_PCM_TX);
    audio_get_state(&st);
    assert(st.tx_frames == tx0 + 1U && st.rx_frames == rx0);
    audio_dsp_irq_handler(DSP_ICU_BASE + 7U);
    assert(g_evt_pcm_tx == 1U && g_evt_pcm_rx == 1U);
    audio_handle_event(AUDIO_EVT_PCM_RX);
    audio_get_state(&st);
    assert(st.tx_frames == tx0 + 1U && st.rx_frames == rx0 + 1U);
    audio_stop_all();

    /* 4b. On-device TONE & MIC routing probes + raw DSP command API */
    reset_hw_mocks();
    audio_host_reset();
    audio_host_set_io(mock_rd32, mock_wr32, mock_rd16, mock_wr16);
    audio_set_ops(&ops);
    assert(audio_init() == AUDIO_OK);

    assert(audio_probe_start(AUDIO_PROBE_TONE) == AUDIO_OK);
    assert(audio_probe_active() == 1U);
    for (int i = 0; i < 6 * 300 + 20; i++) {
        audio_poll_5ms();
    }
    assert(audio_probe_active() == 0U);
    audio_get_state(&st);
    assert(st.tone_active == 0U && st.pcm_tx_active == 0U);
    assert(cmd_hist_contains(DSP_CMD_MIX_DAC) && cmd_hist_contains(DSP_CMD_MIX_68) &&
           cmd_hist_contains(DSP_CMD_GAIN_BLK1) && cmd_hist_contains(DSP_CMD_FILTER_GAIN) &&
           cmd_hist_contains(DSP_CMD_TONE_START) && cmd_hist_contains(DSP_CMD_PCM_CFG));
    assert(!cmd_hist_contains(DSP_CMD_PATH_A) && !cmd_hist_contains(DSP_CMD_PATH_TONE));

    for (uint32_t i = 0U; i < AUDIO_PCM_FRAME_SAMPLES; i++) {
        g_dsp_ram[((DSP_PCM_RX_BUF - DSP_BASE) >> 1) + i] =
            (uint16_t)(int16_t)((i & 1U) ? 8000 : -8000);
    }
    assert(audio_probe_start(AUDIO_PROBE_MIC) == AUDIO_OK);
    assert(audio_probe_active() == 1U);
    for (int i = 0; i < 5 * 200 + 20; i++) {
        audio_poll_5ms();
    }
    assert(audio_probe_active() == 0U);
    assert(cmd_hist_contains(DSP_CMD_PCM_CTRL) && cmd_hist_contains(DSP_CMD_MIX_68) &&
           cmd_hist_contains(DSP_CMD_FILTER_GAIN));
    assert(g_dsp_last_ramp == 22937U);
    assert(g_log_cnt > 0U && g_log_mic_res_nz > 0U);

    uint16_t raw_arg[1] = { 1U };
    assert(audio_dsp_raw_cmd(DSP_CMD_PATH_TONE, raw_arg, 1U) == AUDIO_OK);
    assert(audio_dsp_raw_cmd(DSP_CMD_PATH_TONE, NULL, 27U) == AUDIO_ERR_STATE);

    /* 5. Read-only OneNAND part_3 path & bounded fallback scan check */
    reset_hw_mocks();
    audio_host_reset();
    audio_host_set_io(mock_rd32, mock_wr32, mock_rd16, mock_wr16);
    audio_host_set_nand_reader(mock_nand_read);
    place_nand_stream(AUDIO_DSP_V3_BLOCK, AUDIO_DSP_V3_PAGE, AUDIO_DSP_V3_OFFSET, fw, fw_len);
    uint8_t tbl_raw[DSP_FILTER_TBL_WORDS * 2U];
    memset(tbl_raw, 0, sizeof(tbl_raw));
    write_le16(tbl_raw + 0U, 0x0010U);
    write_le16(tbl_raw + 2U, 0x0002U);
    write_le16(tbl_raw + 4U, 0x0467U);
    write_le16(tbl_raw + 6U, 0x0000U);
    write_le16(tbl_raw + 8U, 0x0467U);
    write_le16(tbl_raw + 10U, 0x0B36U);
    write_le16(tbl_raw + 324U, 0x02C4U);
    place_nand_stream(AUDIO_DSP_TBL_BLOCK, AUDIO_DSP_TBL_PAGE, AUDIO_DSP_TBL_OFFSET,
                      tbl_raw, sizeof(tbl_raw));
    assert(audio_init_nand() == AUDIO_OK);
    audio_get_state(&st);
    assert(st.fw_sections == 3U && g_nand_max_blk < AUDIO_NAND_GUARD_BLOCK);
    assert(g_dsp_ram[(DSP_FILTER_TBL_BASE + 324U - DSP_BASE) >> 1] == 0x02C4U);

    reset_hw_mocks();
    audio_host_reset();
    audio_host_set_io(mock_rd32, mock_wr32, mock_rd16, mock_wr16);
    audio_host_set_nand_reader(mock_nand_read);
    place_nand_stream(15U, 2U, 2040U, fw, fw_len); /* Split across page 2 -> page 3! */
    assert(audio_init_nand() == AUDIO_OK);
    assert(g_nand_max_blk < AUDIO_NAND_GUARD_BLOCK);

    /* 6. Stage-1 Boot ID timeout must capture shared-RAM R/W probe telemetry cleanly */
    reset_hw_mocks();
    audio_host_reset();
    audio_host_set_io(mock_rd32, mock_wr32, mock_rd16, mock_wr16);
    g_dsp_suppress_boot_id = 1U;
    assert(audio_boot_dsp(fw, fw_len, NULL, 0U) == AUDIO_ERR_TIMEOUT);
    audio_get_state(&st);
    assert(st.fail_stage == 1U && st.dsp_id == 0U && st.fail_ram_probe == 0xA55AU);

    printf("[PASS] test_audio (nand_reads=%u, max_blk=%u, cmds=%u)\n",
           (unsigned)g_nand_reads, (unsigned)g_nand_max_blk, (unsigned)g_dsp_cmd_cnt);
    return 0;
}
