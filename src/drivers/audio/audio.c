/*
 * audio.c - Clean-room PMB8815 TeakLite DSP & AFE audio driver for CatFishOS.
 *
 * Pure ARMv6KZ integer/Q15 math only (zero float/double, zero inner-loop div).
 */

#include "audio_priv.h"
#include "delay.h"

#include <string.h>

#ifdef CATFISHOS_HOST_TEST
#include <stdlib.h>
#endif

/* Quarter-wave Q15 sine table: sin((i / 64) * (pi / 2)) * 32767, i = 0..64. */
static const int16_t k_q15_sin_quarter[65] = {
        0,   804,  1608,  2410,  3212,  4011,  4808,  5602,
     6393,  7179,  7962,  8739,  9512, 10278, 11039, 11793,
    12539, 13279, 14010, 14732, 15446, 16151, 16846, 17530,
    18204, 18868, 19519, 20159, 20787, 21403, 22005, 22594,
    23170, 23731, 24279, 24811, 25329, 25832, 26319, 26790,
    27245, 27683, 28105, 28510, 28898, 29268, 29621, 29956,
    30273, 30571, 30852, 31113, 31356, 31580, 31785, 31971,
    32137, 32285, 32412, 32521, 32609, 32678, 32728, 32757,
    32767
};

/* Default DSP cmd 16 15-tap symmetric LPF/EQ coefficients (verified CODE 0x40147b4a). */
static const uint16_t k_dsp_eq_defaults[15] = {
    0U, 0U, 570U, (uint16_t)(int16_t)-315, (uint16_t)(int16_t)-2750,
    (uint16_t)(int16_t)-2237, 6080U, 18839U, 25162U, 18839U,
    6080U, (uint16_t)(int16_t)-2237, (uint16_t)(int16_t)-2750,
    (uint16_t)(int16_t)-315, 570U
};

/* Verified 8-step DAC/PA PGA curves (CODE 0x63469E10 RCV/HS attenuation, 0x63469E20 SPK gain). */
static const uint8_t k_rcv_hs_pga_steps[8] = { 6U, 5U, 4U, 3U, 2U, 0U, 0U, 6U };
static const uint8_t k_spk_pga_steps[8]    = { 2U, 3U, 4U, 5U, 6U, 7U, 7U, 0U };

static struct audio_ops s_ops;

static struct {
    struct audio_state st;
    struct audio_debug dbg;
    uint8_t  rate_active;
    uint16_t fm_cmd23_w4; /* Stock sub_4014F9F0 / cmd 23[4] per-channel FM value (0 = default) */
    uint16_t pcm_cfg_words[6];
    volatile uint32_t pcm_irqs;
    volatile uint32_t isr_dsp_irqs;
    uint32_t tx_head;
    uint32_t tx_tail;
    uint32_t rx_head;
    uint32_t rx_tail;
    int16_t *tx_ring;
    int16_t *rx_ring;
} s_aud;

static void aud_msleep(uint32_t ms) {
    if (s_ops.msleep != NULL) {
        s_ops.msleep(ms);
    } else {
        platform_mdelay(ms);
    }
}

static void aud_udelay(uint32_t us) {
    if (s_ops.udelay != NULL) {
        s_ops.udelay(us);
    } else {
        platform_udelay(us);
    }
}

static void aud_notify(uint32_t evt, uint32_t arg) {
    if (s_ops.on_event != NULL) {
        s_ops.on_event(evt, arg);
    }
}

static void *aud_alloc(size_t size) {
    if (s_ops.alloc != NULL) {
        return s_ops.alloc(size);
    }
#ifdef CATFISHOS_HOST_TEST
    return malloc(size);
#else
    (void)size;
    return NULL;
#endif
}

static void aud_free(void *ptr) {
    if (ptr == NULL) {
        return;
    }
    if (s_ops.free != NULL) {
        s_ops.free(ptr);
        return;
    }
#ifdef CATFISHOS_HOST_TEST
    free(ptr);
#endif
}

static uint32_t audio_ring_count(uint32_t head, uint32_t tail, uint32_t cap) {
    return (head >= tail) ? (head - tail) : (cap - tail + head);
}

static uint32_t audio_ring_push(int16_t *ring, uint32_t cap,
                                uint32_t *head, uint32_t *tail,
                                const int16_t *src, uint32_t count,
                                int drop_oldest) {
    uint32_t pushed = 0U;
    for (uint32_t i = 0U; i < count; i++) {
        uint32_t next = *head + 1U;
        if (next >= cap) {
            next = 0U;
        }
        if (next == *tail) {
            if (!drop_oldest) {
                break;
            }
            uint32_t t = *tail + 1U;
            if (t >= cap) {
                t = 0U;
            }
            *tail = t;
            s_aud.st.rx_overruns++;
        }
        ring[*head] = src[i];
        *head = next;
        pushed++;
    }
    return pushed;
}

static uint32_t audio_ring_pop(const int16_t *ring, uint32_t cap,
                               uint32_t head, uint32_t *tail,
                               int16_t *dst, uint32_t max_count) {
    uint32_t popped = 0U;
    while (popped < max_count && *tail != head) {
        dst[popped++] = ring[*tail];
        uint32_t t = *tail + 1U;
        if (t >= cap) {
            t = 0U;
        }
        *tail = t;
    }
    return popped;
}

static inline uint16_t read_le16(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

int audio_dsp_validate_image(const uint8_t *buf, uint32_t len,
                             uint16_t *out_sections, uint16_t *out_entry,
                             uint32_t *out_used_bytes) {
    if (buf == NULL || len < 12U) {
        return AUDIO_ERR_INVAL;
    }
    uint32_t pos = 0U;
    uint16_t secs = 0U;
    while (pos + 6U <= len) {
        uint16_t type = read_le16(buf + pos);
        uint16_t dst = read_le16(buf + pos + 2U);
        uint16_t cnt = read_le16(buf + pos + 4U);
        pos += 6U;
        if (type == 2U && cnt == 0U) {
            if (secs == 0U) {
                return AUDIO_ERR_FORMAT;
            }
            if (out_sections != NULL) {
                *out_sections = secs;
            }
            if (out_entry != NULL) {
                *out_entry = dst;
            }
            if (out_used_bytes != NULL) {
                *out_used_bytes = pos;
            }
            return AUDIO_OK;
        }
        if ((type != 0U && type != 1U) || cnt == 0U) {
            return AUDIO_ERR_FORMAT;
        }
        uint32_t payload_bytes = (uint32_t)cnt * 2U;
        if (payload_bytes > len - pos) {
            return AUDIO_ERR_FORMAT;
        }
        pos += payload_bytes;
        secs++;
        if (secs > 128U) {
            return AUDIO_ERR_FORMAT;
        }
    }
    return AUDIO_ERR_FORMAT;
}

int16_t audio_q15_sin_phase(uint32_t phase_q32) {
    uint32_t quad = phase_q32 >> 30;
    uint32_t pos_in_quad = (phase_q32 & 0x3FFFFFFFU);
    if ((quad & 1U) != 0U) {
        pos_in_quad = 0x40000000U - pos_in_quad;
    }
    /* Map [0..2^30] -> index [0..64] and 8-bit fraction */
    uint32_t idx = pos_in_quad >> 24;
    if (idx > 64U) {
        idx = 64U;
    }
    int32_t y0 = k_q15_sin_quarter[idx];
    int32_t val;
    if (idx >= 64U) {
        val = 32767;
    } else {
        uint32_t frac = (pos_in_quad >> 16) & 0xFFU;
        int32_t y1 = k_q15_sin_quarter[idx + 1U];
        val = y0 + (((y1 - y0) * (int32_t)frac) >> 8);
    }
    if ((quad & 2U) != 0U) {
        val = -val;
    }
    if (val > 32767) {
        val = 32767;
    } else if (val < -32768) {
        val = -32768;
    }
    return (int16_t)val;
}

int16_t audio_q15_cos_hz(uint16_t freq_hz) {
    if (freq_hz > (AUDIO_PCM_RATE_HZ / 2U)) {
        freq_hz = (uint16_t)(AUDIO_PCM_RATE_HZ / 2U);
    }
    /* cos(x) = sin(x + pi/2). phase step per sample @ 8 kHz = freq_hz * 536871 */
    uint32_t phase = ((uint32_t)freq_hz * 536871U) + 0x40000000U;
    return audio_q15_sin_phase(phase);
}

static uint32_t isqrt_u32(uint32_t x) {
    uint32_t res = 0U;
    uint32_t bit = 1U << 30;
    while (bit > x) {
        bit >>= 2;
    }
    while (bit != 0U) {
        if (x >= res + bit) {
            x -= res + bit;
            res = (res >> 1) + bit;
        } else {
            res >>= 1;
        }
        bit >>= 2;
    }
    return res;
}

void audio_mic_analyze_frame(const int16_t *samples, uint32_t count,
                             int32_t *dc_state_q8, uint16_t *out_peak,
                             uint16_t *out_rms) {
    if (samples == NULL || count == 0U || dc_state_q8 == NULL) {
        if (out_peak != NULL) *out_peak = 0U;
        if (out_rms != NULL) *out_rms = 0U;
        return;
    }
    int32_t dc_q8 = *dc_state_q8;
    uint32_t peak = 0U;
    /* Downscale sq by >> 6 so 40 samples * 32767^2 / 64 < 6.8e8 fits cleanly in uint32_t
     * (up to 256 samples/frame fits without 64-bit div -> zero __aeabi_uldivmod). */
    uint32_t sum_sq_s6 = 0U;
    uint32_t cnt = (count > 256U) ? 256U : count;

    for (uint32_t i = 0U; i < cnt; i++) {
        int32_t s_q8 = (int32_t)samples[i] * 256;
        /* Single-pole DC tracker alpha = 1/64 (zero division!) */
        dc_q8 += (s_q8 - dc_q8) >> 6;
        int32_t ac = (s_q8 - dc_q8) >> 8;
        if (ac > 32767) ac = 32767;
        if (ac < -32767) ac = -32767;
        uint32_t mag = (ac < 0) ? (uint32_t)(-ac) : (uint32_t)ac;
        if (mag > peak) {
            peak = mag;
        }
        sum_sq_s6 += (mag * mag) >> 6;
    }
    *dc_state_q8 = dc_q8;
    if (out_peak != NULL) {
        *out_peak = (uint16_t)((peak > 32767U) ? 32767U : peak);
    }
    if (out_rms != NULL) {
        uint32_t mean_sq_s6 = sum_sq_s6 / cnt;
        uint32_t rms = isqrt_u32(mean_sq_s6) << 3;
        *out_rms = (uint16_t)((rms > 32767U) ? 32767U : rms);
    }
}

uint16_t audio_pct_to_dsp_gain(uint8_t pct) {
    static const uint16_t k_anchors[5] = { 0U, 218U, 919U, 3876U, 16345U };
    if (pct == 0U) {
        return 0U;
    }
    if (pct >= 100U) {
        return k_anchors[4];
    }
    uint32_t seg = (uint32_t)pct / 25U;
    uint32_t rem = (uint32_t)pct - seg * 25U;
    uint32_t lo = k_anchors[seg];
    uint32_t hi = k_anchors[seg + 1U];
    return (uint16_t)(lo + ((hi - lo) * rem + 12U) / 25U);
}

void audio_afe_build_words(enum audio_route route, enum audio_mic mic,
                           uint8_t vol_pct, uint8_t mic_pct, int muted,
                           uint16_t cmd20_w[8], uint16_t cmd23_w[9]) {
    for (uint32_t i = 0U; i < 8U; i++) {
        cmd20_w[i] = 0U;
    }
    for (uint32_t i = 0U; i < 9U; i++) {
        cmd23_w[i] = 0U;
    }
    if (vol_pct > 100U) vol_pct = 100U;
    if (mic_pct > 100U) mic_pct = 100U;

    int rx_on = (!muted && route != AUDIO_ROUTE_NONE && vol_pct > 0U);
    int tx_on = (mic != AUDIO_MIC_NONE);
    if (!rx_on && !tx_on) {
        return;
    }

    uint32_t vol_idx = ((uint32_t)vol_pct * 6U + 50U) / 100U;
    if (vol_idx > 6U) vol_idx = 6U;
    uint8_t rcv_hs_pga = k_rcv_hs_pga_steps[vol_idx];
    uint8_t spk_pga    = k_spk_pga_steps[vol_idx];

    uint16_t mic_gain_code = (mic_pct == 0U) ? 0U
                           : (uint16_t)(((uint32_t)mic_pct * 26U + 50U) / 100U);
    if (mic_gain_code > 26U) {
        mic_gain_code = 26U;
    }

    /* CODE sub_40101E78 + 0x600C9070/0x600C909C -> 0x63499AD8..C40:
     * Output routes (0x600C909C): RCV=0x4, SPK=0x220, HS=0x818.
     * Mic routes    (0x600C9070): MIC1=0x40, MIC2=0x80. */
    cmd20_w[0] = 2U;
    cmd20_w[1] = 0U;

    if (rx_on) {
        cmd20_w[7] |= 0x1100U; /* Master AFE 0x1000 (63301eec) + bit8 0x0100 (6330205e) */
        if (route == AUDIO_ROUTE_SPK) {
            /* 0x63499BC8 "Loudspeaker": v7 = 0x220 -> bits 0x3C, 0x20, 0x200; !(v7 & 8) */
            cmd20_w[2] |= 0x0630U; /* [10:9]=3 (0x3C), bit5 (0x20), bit4 (0x200, 63302134: r5=0x10) */
            cmd20_w[3] |= 0x0080U; /* !(v7 & 0x08) */
            cmd20_w[4] |= tx_on ? 0x0100U : 0x0040U; /* 633020a8 clears 0x100 & sets 0x40 when !tx_on */
            cmd20_w[5] |= (uint16_t)(0x0001U | ((uint16_t)(spk_pga & 7U) << 1));
        } else if (route == AUDIO_ROUTE_RCV) {
            /* 0x63499B78 "Handset Earpiece": v7 = 0x4 -> bits 0x3C, 0x04; !(v7 & 8) */
            cmd20_w[2] |= (uint16_t)(0x0641U | ((uint16_t)(rcv_hs_pga & 7U) << 1));
            cmd20_w[3] |= 0x0080U;
            cmd20_w[4] |= tx_on ? 0x0100U : 0x0040U;
        } else if (route == AUDIO_ROUTE_HS) {
            /* 0x63499C40 "Stereo HS": v7 = 0x818 -> bits 0x3C, 0x10, 0x08, 0x800;
             * steady-state matches CODE sub_40102338 post-ramp state (w2=0x06E0, w3=0x0C0E, w6=0x0020). */
            cmd20_w[2] |= 0x06E0U;
            cmd20_w[3] |= (uint16_t)(0x0C0EU | ((uint16_t)(rcv_hs_pga & 7U) << 4));
            cmd20_w[4] |= tx_on ? 0x0100U : 0x0040U;
            cmd20_w[6] |= 0x0020U;
        }
    } else {
        /* TX-only fallback: ensure !(v7 & 8) sets w[3] |= 0x80 */
        cmd20_w[3] |= 0x0080U;
    }

    if (tx_on) {
        cmd20_w[7] |= 0x1800U; /* Master AFE 0x1000 + ADC/MIC bias 0x0800 (CODE sub_40101E78) */
        cmd20_w[4] = (uint16_t)((cmd20_w[4] & ~0x00FFU) | 0x0100U | (mic_gain_code & 0x1FU));
        if (mic == AUDIO_MIC_MAIN) {
            /* 0x63499AD8 "Handset Microphone": v7 & 0x40 -> clear w[4] bits [7:5],
             * preserve w[3] bit7 (0x80), set w[7] bit4 (0x10) and clear bits [6:5] (0x60)
             * per CODE sub_40101E78 0x10207E..0x102110 (0x1910 for SPK+MIC1, NOT 0x1930). */
            cmd20_w[3] &= ~0x0070U;
            cmd20_w[7] = (uint16_t)((cmd20_w[7] & ~0x0060U) | 0x0010U);
        } else {
            /* 0x63499B00 "Headset Microphone": v7 & 0x80 -> w[4] |= 0x20, w[7] |= 0x0040 */
            cmd20_w[3] &= ~0x0070U;
            cmd20_w[4] |= 0x0020U;
            cmd20_w[7] = (uint16_t)((cmd20_w[7] & ~0x0070U) | 0x0040U);
        }
    }
    /* Note: cmd20_w[6] bit 8 (0x0100) is analog FM-radio bypass only
     * (MEMORY[0x609903AA]==0 in sub_4014D3F8 -> cmd30 -> sub_401028CC v7|=0x80000
     * -> sub_40101E78 0x401022FC..0x40102320). Leave it 0 for all digital DSP/DAC audio. */

    /* Digital AFE gain block (CODE cmd 23 at 0x60261240: 9 halfwords, sub_40101304 / sub_401016BC) */
    cmd23_w[0] = 2U;
    cmd23_w[1] = 0U;
    cmd23_w[2] = 0U;
    cmd23_w[3] = 0U;
    cmd23_w[4] = rx_on ? (uint16_t)((vol_pct >= 100U) ? 150U : (50U + (uint32_t)vol_pct)) : 0U;
    cmd23_w[5] = 0xFFFFU;
    cmd23_w[6] = 0U; /* Sidetone off */
    cmd23_w[7] = 0U;
    cmd23_w[8] = 0U;
}

static void audio_hw_clocks_enable(void) {
    /* Ensure PLL0 (0x0101) and src=3 PLL5 (0x0404) are enabled (CODE 0x4020C3FC / 0x4020C578) */
    uint32_t c10a0 = rd32(SCU_CLK_10A0);
    if ((c10a0 & 0x0505U) != 0x0505U) {
        wr32(SCU_CLK_10A0, c10a0 | 0x0505U);
    }

    /* Power ON DSP domain 0xD: SCU+0x20A8 bit 2 = 0 (CODE 0x400A7510(0xD,1) -> 0x400B2794(0)) */
    uint32_t pwr20a8 = rd32(SCU_PWR_20A8);
    if ((pwr20a8 & 0x4U) != 0U) {
        wr32(SCU_PWR_20A8, pwr20a8 & ~0x4U);
        aud_udelay(50U);
    }

    /* Enable audio & DSP clock gates (clk 0x16, 3, 4, 6, 10 in SCU+0x20B0, CODE 0x40148004) */
    uint32_t c20b0 = rd32(SCU_CLK_20B0);
    wr32(SCU_CLK_20B0, c20b0 | 0xC03F0000U);

    /* Dom 0 (cid 0x58..0x5e,0x29,0x60,0x13 -> 104 MHz: [18:16]=2, CODE 0x4020AE20 / 0x63469330) */
    uint32_t c10b0 = rd32(SCU_CLK_10B0);
    c10b0 = (c10b0 & ~0x00070000U) | 0x00020000U;
    wr32(SCU_CLK_10B0, c10b0);

    /* Dom 13 (104 MHz: div=0 [21:19], mux=1 [17:16], en=1 [22] -> 0x00410000, table 0x6006C4DC[8]) */
    uint32_t c10b4 = rd32(SCU_CLK_10B4);
    c10b4 = (c10b4 & ~0x00380000U);
    wr32(SCU_CLK_10B4, c10b4);
    c10b4 = (c10b4 & ~0x00030000U) | 0x00010000U;
    wr32(SCU_CLK_10B4, c10b4);
    wr32(SCU_CLK_10B4, c10b4 | 0x00400000U);

    /* Dom 10 (cid 0x28 -> 52 MHz: div=1 [29:27], mux=2 [26:24] -> 0x0A000000, table 0x63468FC8[2]) */
    uint32_t c10b8 = rd32(SCU_CLK_10B8);
    c10b8 = (c10b8 & ~0x38000000U) | (1U << 27);
    wr32(SCU_CLK_10B8, c10b8);
    c10b8 = (c10b8 & ~0x07000000U) | (2U << 24);
    wr32(SCU_CLK_10B8, c10b8);

    /* Audio clk 4 (48 MHz) & clk 6 (52 MHz) */
    uint32_t c10bc = rd32(SCU_CLK_10BC);
    c10bc = (c10bc & ~0x003F003BU) | 0x000B000AU;
    wr32(SCU_CLK_10BC, c10bc);

    /* Dom 22 (cid 0x5f 104 MHz: [10:9]=2 = 0x400, NOT |= 0x400!), Dom 23 (cid 0x70 104/108 MHz:
     * [25:24]=1 if 0, CODE sub_4020B198), Dom 30 (cid 0x61: bit 23), plus clk 3 (bit 12) & clk 0x20 (bit 31) */
    uint32_t c10c0 = rd32(SCU_CLK_10C0);
    c10c0 = (c10c0 & ~0x00000600U) | 0x80801400U;
    if ((c10c0 & 0x03000000U) == 0U) {
        c10c0 |= 0x01000000U;
    }
    wr32(SCU_CLK_10C0, c10c0);

    /* Enable DSP module CLC (0xE3300000: RMC=1 [15:8], DISR=0) BEFORE SCU reset!
     * Hardware boots with CLC=3 (DISR|DISS), gating both DPRAM (0xE3301000) & DSP core.
     * Matches CODE FUN_40147C98 -> 0x40147BAC -> 0x40148948(0) -> *(0xE3300000) = 0x100. */
    wr32(DSP_CTRL, SOC_CLC_RMC1);
    for (uint32_t i = 0U; i < 100U; i++) {
        if ((rd32(DSP_CTRL) & SOC_CLC_DISS) == 0U) {
            break;
        }
        aud_udelay(1U);
    }
}

static void audio_hw_pmu_ldo_set(int on) {
    /* PMB8815 analog LDO sync handshake around 0xE4A00220 / 0xE4A00224 */
    uint32_t ctrl = rd32(PMU_SYNC_CTRL);
    wr32(PMU_SYNC_CTRL, ctrl & ~0x10U);
    wr32(PMU_SYNC_TRIG, rd32(PMU_SYNC_TRIG) | 0x10U);

    uint32_t reg224 = rd32(PMU_ANALOG_LDO + 4U);
    if (on) {
        reg224 &= ~0x10U;
    } else {
        reg224 |= 0x10U;
    }
    wr32(PMU_ANALOG_LDO + 4U, reg224);

    for (uint32_t i = 0U; i < 10000U; i++) {
        if ((rd32(PMU_SYNC_STAT) & 0x10U) == 0U) {
            break;
        }
    }
    wr32(PMU_SYNC_TRIG, rd32(PMU_SYNC_TRIG) | 0x10U);
    wr32(PMU_SYNC_CTRL, rd32(PMU_SYNC_CTRL) | 0x10U);
}

static void audio_hw_headset_pa_set(int enable) {
    /* CODE sub_400BB980 -> sub_40079784(0x2B, on) -> 0x6348C564[0xA0] mode0=0x0500 (PCL 0xE4800044).
     * Write exact 32-bit 0x0500 (off) / 0x0700 (on) matching sub_401ECEB8: preserving boot bits
     * 0xA000 (0xA700) left HS/U401 dead until wr 0xE4800044 0x0500/0x0700 cleared them (2026-12-22). */
    wr32(PCL_EAR_AMP_EN, enable ? 0x0700U : 0x0500U);
}

static void dsp_trigger_slot(uint32_t slot) {
    /* 0xE3300010 is a 32-bit AHB register in PMB8815 (CODE 0x40148A14: str r1, [r0, #16]) */
    wr32(DSP_A2D_TRIG, 1U << slot);
    uint32_t scu30 = rd32(SCU_DSP_IRQ0);
    wr32(SCU_DSP_IRQ0, scu30 | (1U << slot));
    wr32(SCU_DSP_IRQ0, scu30 & ~(1U << slot));
}

static int dsp_fail(uint8_t stage, uint16_t detail) {
    s_aud.st.fail_stage = stage;
    s_aud.st.fail_detail = detail;
    s_aud.st.last_d2a_stat = rd32(DSP_D2A_STAT);
    return AUDIO_ERR_TIMEOUT;
}

static int dsp_wait_slot_idle(uint32_t slot, uint32_t expected_neg_cmd) {
    uint32_t mask = 1U << slot;
    uint32_t base = (slot == 0U) ? DSP_SLOT0_BASE
                  : ((slot == 1U) ? DSP_SLOT1_BASE : DSP_SLOT2_BASE);
    uint16_t ack_val = (uint16_t)(0U - expected_neg_cmd);

    /* Fast spin first, then 1 ms sleep up to ~400 ms (matching CODE sub_40147268 / sub_40148840) */
    for (uint32_t i = 0U; i < 912U; i++) {
        if ((rd32(DSP_D2A_STAT) & mask) == 0U) {
            if (expected_neg_cmd == 0U || rd16(base) == ack_val) {
                return AUDIO_OK;
            }
        }
        if (i >= 512U) {
            aud_msleep(1U);
        } else if ((i & 63U) == 63U) {
            aud_udelay(5U);
        }
    }
    return AUDIO_ERR_TIMEOUT;
}

static int dsp_send_cmd(uint16_t cmd, const uint16_t *args, uint32_t n_args) {
    if (!s_aud.st.dsp_booted || n_args > 26U) {
        return AUDIO_ERR_STATE;
    }

    uint32_t d2a = rd32(DSP_D2A_STAT);
    uint32_t slot;
    if (cmd == DSP_CMD_BOOT_INFO || cmd == DSP_CMD_INIT_2 ||
        cmd == DSP_CMD_INIT_5 || cmd == DSP_CMD_EQ_COEF) {
        /* Boot/init mailbox commands use Slot 0/1 (CODE FUN_40146B6C) */
        if ((d2a & 3U) == 3U) {
            s_aud.st.cmd_errors++;
            s_aud.st.last_d2a_stat = d2a;
            return AUDIO_ERR_TIMEOUT;
        }
        slot = ((d2a & 1U) != 0U) ? 1U : 0U;
    } else {
        /* Runtime AFE/Tone/PCM commands use Slot 2 (CODE FUN_40146A88).
         * Fast-fail if all 3 slots are busy so a hung DSP never stalls the UI
         * for 400 ms per command or gets its busy slot overwritten. */
        if ((d2a & 7U) == 7U) {
            s_aud.st.cmd_errors++;
            s_aud.st.last_d2a_stat = d2a;
            return AUDIO_ERR_TIMEOUT;
        }
        slot = ((d2a & 4U) == 0U) ? 2U
             : (((d2a & 1U) == 0U) ? 0U : 1U);
    }
    uint32_t base = (slot == 0U) ? DSP_SLOT0_BASE
                  : ((slot == 1U) ? DSP_SLOT1_BASE : DSP_SLOT2_BASE);

    wr16(base, cmd);
    for (uint32_t i = 0U; i < n_args; i++) {
        wr16(base + 2U + i * 2U, (args != NULL) ? args[i] : 0U);
    }

    dsp_trigger_slot(slot);

    s_aud.st.cmd_count++;
    int rc = dsp_wait_slot_idle(slot, cmd);
    if (rc != AUDIO_OK) {
        s_aud.st.cmd_errors++;
        s_aud.st.last_d2a_stat = rd32(DSP_D2A_STAT);
    }
    return rc;
}

static int dsp_afe_power_down(void) {
    uint16_t off20[8];
    uint16_t off23[9];
    uint16_t cmd28[11];
    uint16_t cmd32[11];
    static const uint16_t k_idle33[16] = {
        0U, 0U, 0U, 0U, 0x2000U, 0U, 0x2000U, 0U,
        0x2000U, 0U, 0x2000U, 0U, 0x2000U, 0U, 0x2000U, 0U
    };
    static const uint16_t k_idle34[8] = {
        0x2000U, 0U, 0U, 0x4000U, 12287U, 12288U, 0U, 0U
    };
    static const uint16_t k_idle35[4] = { 0U, 0U, 0x2000U, 0U };

    memset(off20, 0, sizeof(off20));
    memset(off23, 0, sizeof(off23));
    memset(cmd28, 0, sizeof(cmd28));
    memset(cmd32, 0, sizeof(cmd32));
    memcpy(s_aud.dbg.cmd20, off20, sizeof(off20));
    memcpy(s_aud.dbg.cmd23, off23, sizeof(off23));
    memcpy(s_aud.dbg.cmd28, cmd28, sizeof(cmd28));
    memcpy(s_aud.dbg.cmd32, cmd32, sizeof(cmd32));
    memcpy(s_aud.dbg.cmd34, k_idle34, sizeof(k_idle34));
    memcpy(s_aud.dbg.cmd35, k_idle35, sizeof(k_idle35));
    s_aud.st.afe_active = 0U;

    if (s_aud.st.dsp_booted) {
        (void)dsp_send_cmd(DSP_CMD_MIX_27, cmd28, 11U);
        (void)dsp_send_cmd(DSP_CMD_MIX_DAC, cmd28, 11U);
        (void)dsp_send_cmd(DSP_CMD_MIX_DAC_R, cmd28, 11U);
        (void)dsp_send_cmd(DSP_CMD_MIX_PCM_RX, cmd32, 11U);
        (void)dsp_send_cmd(DSP_CMD_GAIN_BLK1, k_idle33, 16U);
        (void)dsp_send_cmd(DSP_CMD_GAIN_BLK2, k_idle34, 8U);
        (void)dsp_send_cmd(DSP_CMD_GAIN_BLK3, k_idle35, 4U);
        uint16_t ramp_v = 22937U; /* CODE sub_4010E30C default (0x5999) */
        (void)dsp_send_cmd(DSP_CMD_GAIN_RAMP, &ramp_v, 1U);
        if (s_aud.rate_active != 0U) {
            static const uint16_t rate_off[2] = { 0U, 0U };
            (void)dsp_send_cmd(DSP_CMD_RATE_CTRL, rate_off, 2U);
            s_aud.rate_active = 0U;
        }
        (void)dsp_send_cmd(DSP_CMD_AFE_CTRL, off20, 8U);
        (void)dsp_send_cmd(DSP_CMD_AFE_GAIN, off23, 9U);
        if (s_aud.dbg.dsp_audio_en != 0U) {
            uint16_t en0 = 0U;
            (void)dsp_send_cmd(DSP_CMD_AUDIO_EN, &en0, 1U);
        }
    }
    s_aud.dbg.dsp_audio_en = 0U;
    s_aud.rate_active = 0U;
    return AUDIO_OK;
}

static int dsp_afe_hs_antipop_ramp(const uint16_t cmd20[8]) {
    /* CODE sub_40102338 4-stage Headset AFE anti-pop power-up ramp */
    uint16_t ramp[8];
    memcpy(ramp, cmd20, sizeof(ramp));
    ramp[0] = 3U;
    ramp[2] &= ~0x01E0U;
    ramp[3] = (uint16_t)((ramp[3] & ~1U) & 0xF0F1U);
    ramp[6] &= ~0x00F0U;
    (void)dsp_send_cmd(DSP_CMD_AFE_CTRL, ramp, 8U);

    ramp[0] = 2U;
    ramp[2] = (uint16_t)((ramp[2] & ~0x01E0U) | 0x00E0U);
    ramp[7] |= 0x1000U;
    (void)dsp_send_cmd(DSP_CMD_AFE_CTRL, ramp, 8U);
    aud_msleep(100U);

    ramp[3] |= 0x0E02U;
    (void)dsp_send_cmd(DSP_CMD_AFE_CTRL, ramp, 8U);
    aud_msleep(10U);

    ramp[6] = (uint16_t)((ramp[6] & ~0x0070U) | 0x0060U);
    (void)dsp_send_cmd(DSP_CMD_AFE_CTRL, ramp, 8U);

    /* Stage 1 already sent cmd20[0]=3; send steady-state HS words with cmd20[0]=2
     * (preserving w2=0x06E0, w3=0x0C0E|(pga<<4), w6=0x0020 per sub_40102338 -> sub_40101304). */
    uint16_t final_cmd20[8];
    memcpy(final_cmd20, cmd20, sizeof(final_cmd20));
    final_cmd20[0] = 2U;
    return dsp_send_cmd(DSP_CMD_AFE_CTRL, final_cmd20, 8U);
}

static int dsp_afe_apply_mixers_and_gains(const uint16_t cmd23[9],
                                          const uint16_t cmd28[11],
                                          const uint16_t cmd32[11],
                                          const uint16_t cmd34[8],
                                          const uint16_t cmd35[4],
                                          int rx_on, int mic_on,
                                          uint16_t dl_gain) {
    int rc = dsp_send_cmd(DSP_CMD_AFE_GAIN, cmd23, 9U);
    if (rc != AUDIO_OK) return rc;
    rc = dsp_send_cmd(DSP_CMD_MIX_27, cmd28, 11U);
    if (rc != AUDIO_OK) return rc;
    rc = dsp_send_cmd(DSP_CMD_MIX_DAC, cmd28, 11U);
    if (rc != AUDIO_OK) return rc;
    rc = dsp_send_cmd(DSP_CMD_MIX_DAC_R, cmd28, 11U);
    if (rc != AUDIO_OK) return rc;
    rc = dsp_send_cmd(DSP_CMD_MIX_PCM_RX, cmd32, 11U);
    if (rc != AUDIO_OK) return rc;

    /* Scale master AFE DAC volume in cmd 33[2..3] (X:0x5DB2/5DB3, ROM P:0x6574..6582):
     * sits downstream of cmd 27/28/76 (3FE0), so it uniformly controls volume for beep, chime,
     * AND DSP-native mic loopback across SPK/RCV/HS (0..0x1FEC <= Q13 unity 0x2000).
     * Keep cmd 34[2] and cmd 33[0..1] at unity 0x2000 to avoid double-squaring the curve. */
    uint16_t dac_gain = rx_on ? (uint16_t)(dl_gain >> 1) : 0U;
    uint16_t adc_gain0 = (mic_on || s_aud.st.fm_bypass) ? 0x2000U : 0U;
    uint16_t adc_gain1 = s_aud.st.fm_bypass ? 7915U : (mic_on ? 0x2000U : 0U);
    uint16_t active33[16] = {
        adc_gain0, adc_gain1, dac_gain, dac_gain, 0x2000U, 0U, 0x2000U, 0U,
        0x2000U, 0U, 0x2000U, 0U, 0x2000U, 0U, 0x2000U, 0U
    };
    if (s_aud.st.fm_bypass != 0U) {
        /* CODE sub_4011394C: cmd 48 (15 words, w[0]=0x7FFF) enables FM DSP path. */
        uint16_t fm48[15];
        memset(fm48, 0, sizeof(fm48));
        fm48[0] = 0x7FFFU;
        rc = dsp_send_cmd(DSP_CMD_FILTER_GAIN, fm48, 15U);
        if (rc != AUDIO_OK) return rc;
    }
    rc = dsp_send_cmd(DSP_CMD_GAIN_BLK1, active33, 16U);
    if (rc != AUDIO_OK) return rc;
    rc = dsp_send_cmd(DSP_CMD_GAIN_BLK2, cmd34, 8U);
    if (rc != AUDIO_OK) return rc;
    rc = dsp_send_cmd(DSP_CMD_GAIN_BLK3, cmd35, 4U);
    if (rc != AUDIO_OK) return rc;

    /* Stock CODE sub_4010E30C uses 22937 (0x5999); 500 (sub_4010E5DC) is slow fade-out only
     * and caused MIC/PCM RX to stay at zero on hardware. */
    uint16_t ramp_v = 22937U;
    return dsp_send_cmd(DSP_CMD_GAIN_RAMP, &ramp_v, 1U);
}

static int dsp_apply_afe(void) {
    uint16_t cmd20[8];
    uint16_t cmd23[9];
    int want_pa = (s_aud.st.route == AUDIO_ROUTE_HS && !s_aud.st.muted &&
                   s_aud.st.volume > 0U &&
                   (s_aud.st.tone_active || s_aud.st.pcm_tx_active ||
                    s_aud.st.loopback || s_aud.st.fm_bypass));
    int want_ldo = (s_aud.st.tone_active || s_aud.st.pcm_tx_active ||
                    s_aud.st.pcm_rx_active || s_aud.st.loopback ||
                    s_aud.st.fm_bypass);
    aud_notify(AUDIO_EVT_SYNC, want_ldo ? 1U : 0U);

    audio_hw_pmu_ldo_set(want_ldo);
    if (!want_pa) {
        audio_hw_headset_pa_set(0);
    }

    if (!want_ldo) {
        return dsp_afe_power_down();
    }

    uint8_t was_active = s_aud.st.afe_active;
    int rx_on = (!s_aud.st.muted && s_aud.st.route != AUDIO_ROUTE_NONE && s_aud.st.volume > 0U);
    int mic_on = ((s_aud.st.pcm_rx_active || s_aud.st.loopback) && s_aud.st.mic != AUDIO_MIC_NONE);
    int tx_stream = (s_aud.st.pcm_tx_active != 0U);

    /* Always pass s_aud.st.mic as before: gating it to AUDIO_MIC_NONE dropped w4=0x01xx/w7=0x1910
     * to w4=0x0040/w7=0x1100 and broke HS output on live hardware (2026-12-22). */
    audio_afe_build_words((enum audio_route)s_aud.st.route,
                          (enum audio_mic)s_aud.st.mic,
                          s_aud.st.volume, s_aud.st.mic_gain, s_aud.st.muted,
                          cmd20, cmd23);
    if (s_aud.st.fm_bypass != 0U) {
        /* CODE sub_40101E78 0x401022FC..0x40102320: analog FM-radio bypass bit. */
        cmd20[6] |= 0x0100U;
        if (s_aud.fm_cmd23_w4 != 0U) {
            /* CODE sub_4014F9F0 -> sub_40148C3A: per-channel FM cmd 23[4] value. */
            cmd23[4] = s_aud.fm_cmd23_w4;
        }
    }
    /* CODE sub_40101304 / sub_40101E78: cmd20[0]=3 on 0->1 AFE power-up, then 2 on updates. */
    if (cmd20[0] != 0U && !was_active) {
        cmd20[0] = 3U;
    }

    uint16_t cmd28[11];
    uint16_t cmd32[11];
    memset(cmd28, 0, sizeof(cmd28));
    memset(cmd32, 0, sizeof(cmd32));
    if (rx_on && (s_aud.st.tone_active || tx_stream || s_aud.st.loopback ||
                  s_aud.st.fm_bypass)) {
        cmd28[0] = 1U;
        if (s_aud.st.tone_active) {
            cmd28[9] = 0x7FFFU; /* src 5 Tone -> dest 0 AFE DAC */
        }
        if (tx_stream) {
            cmd28[6] = 0x7FFFU; /* src 6 PCM TX -> dest 0 AFE DAC */
        }
        if (s_aud.st.fm_bypass) {
            /* CODE sub_4011394C (0x60997DC8 + 0x10): FM radio input -> dest 0 AFE DAC */
            cmd28[8] = 0x7FFFU;
        }
        if (s_aud.st.loopback && mic_on) {
            /* DSP-native direct MIC -> DAC bypass (cmd 27/28/76 w[1]=0x7FFF, src 0 AFE MIC):
             * verified crystal clear on hardware (2026-12-22), avoiding the 8 kHz cmd 59 ->
             * ARM -> cmd 58 roundtrip that produced electronic rasp. */
            cmd28[1] = 0x7FFFU;
        }
    }
    if (mic_on) {
        cmd32[0] = 1U;
        cmd32[1] = 0x7FFFU; /* src 0 AFE MIC (X:0x3F5C) -> X:0xF550 -> dest 4 PCM RX (verified on hardware) */
    }

    uint16_t dl_gain = rx_on ? audio_pct_to_dsp_gain(s_aud.st.volume) : 0U;
    uint16_t ul_gain = mic_on ? audio_pct_to_dsp_gain(s_aud.st.mic_gain) : 0U;
    uint16_t cmd34[8] = {
        0x2000U,
        s_aud.st.tone_active ? 0x2000U : 0U,
        rx_on ? 0x2000U : 0U, /* Unity: master DAC volume lives in cmd 33[2..3] (no double-squaring) */
        0x4000U,
        12287U,
        12288U,
        ul_gain,
        0U
    };
    uint16_t cmd35[4] = {
        mic_on ? 0x2000U : 0U,
        tx_stream ? 0x2000U : 0U,
        0x2000U,
        0U
    };

    memcpy(s_aud.dbg.cmd20, cmd20, sizeof(cmd20));
    memcpy(s_aud.dbg.cmd23, cmd23, sizeof(cmd23));
    memcpy(s_aud.dbg.cmd28, cmd28, sizeof(cmd28));
    memcpy(s_aud.dbg.cmd32, cmd32, sizeof(cmd32));
    memcpy(s_aud.dbg.cmd34, cmd34, sizeof(cmd34));
    memcpy(s_aud.dbg.cmd35, cmd35, sizeof(cmd35));
    s_aud.st.afe_active = (cmd20[0] != 0U) ? 1U : 0U;
    if (!s_aud.st.dsp_booted) {
        s_aud.dbg.dsp_audio_en = 1U;
        return AUDIO_OK;
    }

    int rc;
    if (s_aud.dbg.dsp_audio_en == 0U) {
        uint16_t en1 = 1U;
        rc = dsp_send_cmd(DSP_CMD_AUDIO_EN, &en1, 1U);
        if (rc != AUDIO_OK) {
            return rc;
        }
        s_aud.dbg.dsp_audio_en = 1U;
    }
    if (s_aud.rate_active == 0U) {
        static const uint16_t rate_on[2] = { 1U, 0U };
        rc = dsp_send_cmd(DSP_CMD_RATE_CTRL, rate_on, 2U);
        if (rc != AUDIO_OK) {
            return rc;
        }
        s_aud.rate_active = 1U;
    }
    if (!was_active && s_aud.st.route == AUDIO_ROUTE_HS && !s_aud.st.muted) {
        rc = dsp_afe_hs_antipop_ramp(cmd20);
    } else {
        rc = dsp_send_cmd(DSP_CMD_AFE_CTRL, cmd20, 8U);
    }
    if (rc != AUDIO_OK) {
        return rc;
    }
    if (want_pa) {
        /* Enable EAR_AMP_EN (U401, PCL 0xE4800044) after HS AFE ramp to avoid turn-on pop. */
        audio_hw_headset_pa_set(1);
    }
    return dsp_afe_apply_mixers_and_gains(cmd23, cmd28, cmd32, cmd34, cmd35,
                                          rx_on, mic_on, dl_gain);
}

static void synth_chime_note(uint16_t freq_hz, uint32_t ms, uint16_t peak_q15) {
    uint32_t samples = (AUDIO_PCM_RATE_HZ / 1000U) * ms;
    if (samples == 0U || freq_hz == 0U) {
        return;
    }
    /* phase step Q32 = freq_hz * 536871 (= floor(2^32 / 8000)) */
    uint32_t step = (uint32_t)freq_hz * 536871U;
    uint32_t phase = 0U;
    uint32_t fade_shift = (samples >= 160U) ? 6U : 4U;
    uint32_t fade_len = 1U << fade_shift;

    int16_t buf[AUDIO_PCM_FRAME_SAMPLES];
    uint32_t pos = 0U;
    while (pos < samples) {
        uint32_t n = samples - pos;
        if (n > AUDIO_PCM_FRAME_SAMPLES) {
            n = AUDIO_PCM_FRAME_SAMPLES;
        }
        for (uint32_t i = 0U; i < n; i++) {
            uint32_t idx = pos + i;
            int32_t s = audio_q15_sin_phase(phase);
            phase += step;
            int32_t env = peak_q15;
            if (idx < fade_len) {
                env = (int32_t)(((uint32_t)peak_q15 * (idx + 1U)) >> fade_shift);
            } else if (idx > samples - fade_len) {
                uint32_t rem = samples - idx;
                env = (int32_t)(((uint32_t)peak_q15 * rem) >> fade_shift);
            }
            buf[i] = (int16_t)((s * env) >> 15);
        }
        (void)audio_pcm_tx_write(buf, n);
        pos += n;
    }
}

static void dsp_write_pcm_tx_buf(const int16_t *frame, uint32_t count) {
    if (!s_aud.st.dsp_booted) {
        return;
    }
    /* CODE sub_401EF4F0 / sub_401EFB36 writes 1 frame directly to DSP_PCM_TX_BUF (0xE3302226). */
    for (uint32_t i = 0U; i < count; i++) {
        wr16(DSP_PCM_TX_BUF + i * 2U, (uint16_t)frame[i]);
    }
}

static void pump_pcm_tx_frame(void) {
    if (!s_aud.st.pcm_tx_active || s_aud.tx_ring == NULL) {
        return;
    }
    int16_t frame[AUDIO_PCM_FRAME_SAMPLES];
    uint32_t got = audio_ring_pop(s_aud.tx_ring, AUDIO_TX_RING_SAMPLES,
                                  s_aud.tx_head, &s_aud.tx_tail,
                                  frame, AUDIO_PCM_FRAME_SAMPLES);
    if (got < AUDIO_PCM_FRAME_SAMPLES) {
        if (got == 0U) {
            s_aud.st.tx_underruns++;
            if (s_aud.st.pcm_tx_active) {
                /* Drain complete: cleanly auto-stop PCM chime playback. */
                (void)audio_pcm_tx_stop();
                return;
            }
        }
        for (uint32_t i = got; i < AUDIO_PCM_FRAME_SAMPLES; i++) {
            frame[i] = 0;
        }
    }
    if (s_aud.st.dsp_booted) {
        (void)rd16(DSP_PCM_TX_STAT_REG); /* CODE sub_401EF168 reads 0xE330274C */
        dsp_write_pcm_tx_buf(frame, AUDIO_PCM_FRAME_SAMPLES);
        /* CODE sub_401EE99C -> sub_401EF548(0, 2) -> cmd 58 w0=2 pushes TX frame */
        static const uint16_t ack_tx[6] = { 2U, 0U, 0U, 0U, 0U, 0U };
        if (dsp_send_cmd(DSP_CMD_PCM_CFG, ack_tx, 6U) != AUDIO_OK) {
            s_aud.st.pcm_tx_active = 0U;
            aud_notify(AUDIO_EVT_SYNC, 0U);
        }
    }
    s_aud.st.tx_frames++;
}

static void isr_capture_rx_frame(void) {
    if (!s_aud.st.pcm_rx_active && !s_aud.st.loopback) {
        return;
    }
    int16_t frame[AUDIO_PCM_FRAME_SAMPLES];
    if (s_aud.st.dsp_booted) {
        /* CODE sub_401ED370 / sub_401EE3B0: read sample count at 0xE330274A
         * immediately in ISR before the next 5 ms DSP frame overwrites DSP_PCM_RX_BUF. */
        uint16_t cnt = rd16(DSP_PCM_STAT_REG);
        uint32_t n = (cnt >= 1U && cnt <= AUDIO_PCM_FRAME_SAMPLES)
                   ? (uint32_t)cnt
                   : AUDIO_PCM_FRAME_SAMPLES;
        for (uint32_t i = 0U; i < n; i++) {
            frame[i] = (int16_t)rd16(DSP_PCM_RX_BUF + i * 2U);
        }
        for (uint32_t i = n; i < AUDIO_PCM_FRAME_SAMPLES; i++) {
            frame[i] = 0;
        }
    } else {
        memset(frame, 0, sizeof(frame));
    }

    uint16_t peak = 0U, rms = 0U;
    audio_mic_analyze_frame(frame, AUDIO_PCM_FRAME_SAMPLES, &s_aud.st.mic_dc_q8,
                            &peak, &rms);
    s_aud.st.mic_peak_q15 = peak;
    s_aud.st.mic_rms_q15 = rms;

    if (s_aud.rx_ring != NULL) {
        (void)audio_ring_push(s_aud.rx_ring, AUDIO_RX_RING_SAMPLES,
                              &s_aud.rx_head, &s_aud.rx_tail,
                              frame, AUDIO_PCM_FRAME_SAMPLES, 1);
    }
    s_aud.st.rx_frames++;
}

static void pump_pcm_rx_frame(void) {
    /* When DSP_INT7 is active, isr_capture_rx_frame() already drains DSP_PCM_RX_BUF
     * directly in ISR so LCD DMA never drops/duplicates frames. Keep this path only
     * for the timer fallback and host unit tests (pcm_irqs == 0). */
    if (s_aud.pcm_irqs != 0U) {
        return;
    }
    isr_capture_rx_frame();
}

void audio_set_ops(const struct audio_ops *ops) {
    if (ops != NULL) {
        s_ops = *ops;
    } else {
        memset(&s_ops, 0, sizeof(s_ops));
    }
}

int audio_boot_dsp(const uint8_t *fw_buf, uint32_t fw_len,
                   const uint16_t *init_tbl, uint32_t init_words) {
    s_aud.st.fail_stage = 0U;
    s_aud.st.fail_detail = 0U;
    s_aud.st.fail_ram_probe = 0U;
    s_aud.st.last_d2a_stat = 0U;

    uint16_t secs = 0U, entry = 0U;
    uint32_t used = 0U;
    int rc = audio_dsp_validate_image(fw_buf, fw_len, &secs, &entry, &used);
    if (rc != AUDIO_OK) {
        return rc;
    }

    audio_hw_clocks_enable();

    /* Hard-reset DSP and wait for Boot ID 0x0D02 in shared RAM (CODE sub_401471BC). */
    uint32_t rst = rd32(SCU_RST_CTRL);
    wr32(SCU_RST_CTRL, rst | 1U);
    aud_msleep(1U);
    wr32(SCU_RST_CTRL, rst & ~1U);

    uint16_t id = 0U;
    for (uint32_t i = 0U; i < 200U; i++) {
        aud_msleep(1U);
        id = rd16(DSP_ID_REG);
        if (id == DSP_BOOT_ID) {
            break;
        }
    }
    if (id != DSP_BOOT_ID) {
        uint16_t saved = rd16(DSP_ID_REG + 2U);
        wr16(DSP_ID_REG + 2U, 0xA55AU);
        s_aud.st.fail_ram_probe = rd16(DSP_ID_REG + 2U);
        wr16(DSP_ID_REG + 2U, saved);
        s_aud.st.dsp_id = id;
        return dsp_fail(1U, id);
    }

    /* Clear pre-boot shared RAM flags (CODE 0x401476A8) & wait for ROM loader slot 0 idle (0x40147082). */
    wr16(DSP_STATE_CLR_REG, 0U);
    wr16(DSP_TONE_CTRL_CLR, 0U);
    if (dsp_wait_slot_idle(0U, 0U) != AUDIO_OK) {
        return dsp_fail(2U, rd16(DSP_ID_REG));
    }

    uint32_t pos = 0U;
    uint16_t sec_idx = 0U;
    while (pos < used) {
        uint16_t type = read_le16(fw_buf + pos);
        uint16_t dst = read_le16(fw_buf + pos + 2U);
        uint16_t cnt = read_le16(fw_buf + pos + 4U);
        pos += 6U;

        wr16(DSP_LOAD_TYPE, type);
        wr16(DSP_LOAD_ADDR, dst);
        wr16(DSP_LOAD_CNT, cnt);

        if (type == 2U && cnt == 0U) {
            dsp_trigger_slot(0U);
            if (dsp_wait_slot_idle(0U, 0U) != AUDIO_OK) {
                return dsp_fail(4U, dst);
            }
            break;
        }

        for (uint32_t w = 0U; w < cnt; w++) {
            wr16(DSP_LOAD_DATA + w * 2U, read_le16(fw_buf + pos + w * 2U));
        }
        pos += (uint32_t)cnt * 2U;

        dsp_trigger_slot(0U);
        if (dsp_wait_slot_idle(0U, 0U) != AUDIO_OK) {
            return dsp_fail(3U, sec_idx);
        }
        sec_idx++;
    }

    s_aud.st.dsp_booted = 1U;
    s_aud.st.fw_loaded = 1U;
    s_aud.st.dsp_id = id;
    s_aud.st.fw_sections = secs;
    s_aud.st.fw_bytes = used;

    /* Run verified TeakLite post-boot handshake: cmd 14 -> clear mailbox -> cmd 2 -> init_tbl -> cmd 5 -> cmd 16 -> DSP_CTRL=0x100. */
    if (dsp_send_cmd(DSP_CMD_BOOT_INFO, NULL, 0U) != AUDIO_OK) {
        s_aud.st.dsp_booted = 0U;
        return dsp_fail(5U, rd16(DSP_SLOT0_BASE));
    }
    s_aud.st.dsp_ver = rd16(DSP_VER_REG);

    /* Clear boot/mailbox area 0xE3301004..0xE33027F9 (CODE 0x401476FA: memclr 0x17F6 bytes) */
    for (uint32_t off = 0x1004U; off < 0x27FAU; off += 2U) {
        wr16(DSP_BASE + off, 0U);
    }

    uint16_t c2 = 21U;
    int crc = dsp_send_cmd(DSP_CMD_INIT_2, &c2, 1U);
    if (crc != AUDIO_OK) {
        return crc;
    }

    if (init_tbl != NULL && init_words > 0U) {
        uint32_t n = (init_words > DSP_FILTER_TBL_WORDS) ? DSP_FILTER_TBL_WORDS : init_words;
        for (uint32_t i = 0U; i < n; i++) {
            wr16(DSP_FILTER_TBL_BASE + i * 2U, init_tbl[i]);
        }
    }

    if ((crc = dsp_send_cmd(DSP_CMD_INIT_5, NULL, 0U)) != AUDIO_OK ||
        (crc = dsp_send_cmd(DSP_CMD_EQ_COEF, k_dsp_eq_defaults, 15U)) != AUDIO_OK) {
        return crc;
    }

    /* Release post-init DSP run mode (CODE 0x40148948(0) -> DSP_CTRL = 0x100) */
    wr32(DSP_CTRL, 0x0100U);

    /* Initialize DSP digital gains & mixer defaults (CODE sub_4010E30C + sub_40116844).
     * Send cmd 40 (P:0x6ABC) FIRST because it zeroes X:0x5DB0..0x5DCB and X:0x350B..0x3523! */
    s_aud.dbg.dsp_audio_en = 0U;
    s_aud.rate_active = 0U;
    if ((crc = dsp_send_cmd(DSP_CMD_MIX_INIT, NULL, 0U)) != AUDIO_OK) {
        return crc;
    }
    uint16_t ramp_init = 22937U;
    if ((crc = dsp_send_cmd(DSP_CMD_GAIN_RAMP, &ramp_init, 1U)) != AUDIO_OK) {
        return crc;
    }
    static const uint16_t k_gain_blk1[16] = {
        0x2000U, 0x2000U, 0x2000U, 0x2000U, 0x2000U, 0U, 0x2000U, 0U,
        0x2000U, 0U, 0x2000U, 0U, 0x2000U, 0U, 0x2000U, 0U
    };
    if ((crc = dsp_send_cmd(DSP_CMD_GAIN_BLK1, k_gain_blk1, 16U)) != AUDIO_OK) {
        return crc;
    }
    static const uint16_t k_gain_blk2[8] = {
        0x2000U, 0x2000U, 12287U, 0x4000U, 12287U, 12288U, 6200U, 0U
    };
    if ((crc = dsp_send_cmd(DSP_CMD_GAIN_BLK2, k_gain_blk2, 8U)) != AUDIO_OK) {
        return crc;
    }
    static const uint16_t k_gain_blk3[4] = { 0U, 0U, 0x2000U, 0U };
    if ((crc = dsp_send_cmd(DSP_CMD_GAIN_BLK3, k_gain_blk3, 4U)) != AUDIO_OK) {
        return crc;
    }

    /* Unmask DSP INT2/INT3/INT6/INT7 in SCU after clearing stale latched IRQs. */
    wr32(SCU_DSP_ICLR, 0xFF00U);
    (void)mmio_rmw32(SCU_DSP_IEN, 0U, 0xCC00U);

    return AUDIO_OK;
}

static int audio_prepare_hw(void) {
    int16_t *tx_ring = s_aud.tx_ring;
    int16_t *rx_ring = s_aud.rx_ring;
    memset(&s_aud, 0, sizeof(s_aud));
    if (tx_ring == NULL) {
        tx_ring = (int16_t *)aud_alloc(AUDIO_TX_RING_SAMPLES * sizeof(int16_t));
    }
    if (rx_ring == NULL) {
        rx_ring = (int16_t *)aud_alloc(AUDIO_RX_RING_SAMPLES * sizeof(int16_t));
    }
    if (tx_ring == NULL || rx_ring == NULL) {
        aud_free(tx_ring);
        aud_free(rx_ring);
        return AUDIO_ERR_NOMEM;
    }
    s_aud.tx_ring = tx_ring;
    s_aud.rx_ring = rx_ring;
    s_aud.st.route = AUDIO_ROUTE_SPK;
    s_aud.st.mic = AUDIO_MIC_MAIN;
    s_aud.st.volume = 75U;
    s_aud.st.mic_gain = 70U;
    s_aud.st.chip_rev = (uint16_t)(rd32(SCU_CHIP_REV) & 0xFFFFU);

    audio_hw_clocks_enable();
    audio_hw_headset_pa_set(0);
    return AUDIO_OK;
}

int audio_init(void) {
    int rc = audio_prepare_hw();
    if (rc != AUDIO_OK) {
        return rc;
    }
    return audio_boot_dsp(g_audio_dsp_v3_fw, AUDIO_DSP_V3_FW_BYTES,
                          g_audio_dsp_v3_init_tbl, DSP_FILTER_TBL_WORDS);
}

int audio_init_nand(void) {
    int rc = audio_prepare_hw();
    if (rc != AUDIO_OK) {
        return rc;
    }
    uint8_t *fw_scratch = (uint8_t *)aud_alloc(DSP_MAX_FW_BYTES);
    uint16_t *init_tbl_scratch = (uint16_t *)aud_alloc(DSP_FILTER_TBL_WORDS * sizeof(uint16_t));
    if (fw_scratch == NULL || init_tbl_scratch == NULL) {
        aud_free(fw_scratch);
        aud_free(init_tbl_scratch);
        return AUDIO_ERR_NOMEM;
    }
    uint32_t fw_len = 0U;
    uint32_t tbl_words = 0U;
    rc = audio_nand_load_dsp_assets(fw_scratch, DSP_MAX_FW_BYTES, &fw_len,
                                    init_tbl_scratch, DSP_FILTER_TBL_WORDS, &tbl_words);
    if (rc == AUDIO_OK) {
        rc = audio_boot_dsp(fw_scratch, fw_len,
                            (tbl_words > 0U) ? init_tbl_scratch : NULL,
                            tbl_words);
    }
    aud_free(fw_scratch);
    aud_free(init_tbl_scratch);
    return rc;
}

static int audio_is_idle(void) {
    return (!s_aud.st.afe_active && !s_aud.st.tone_active &&
            !s_aud.st.pcm_tx_active && !s_aud.st.pcm_rx_active &&
            !s_aud.st.loopback && !s_aud.st.fm_bypass);
}

int audio_set_route(enum audio_route route) {
    if ((uint32_t)route > (uint32_t)AUDIO_ROUTE_HS) {
        return AUDIO_ERR_INVAL;
    }
    s_aud.st.route = (uint8_t)route;
    return audio_is_idle() ? AUDIO_OK : dsp_apply_afe();
}

int audio_set_mic(enum audio_mic mic) {
    if ((uint32_t)mic > (uint32_t)AUDIO_MIC_AUX) {
        return AUDIO_ERR_INVAL;
    }
    s_aud.st.mic = (uint8_t)mic;
    return audio_is_idle() ? AUDIO_OK : dsp_apply_afe();
}

int audio_set_volume(uint8_t pct) {
    if (pct > 100U) {
        pct = 100U;
    }
    s_aud.st.volume = pct;
    return audio_is_idle() ? AUDIO_OK : dsp_apply_afe();
}

int audio_set_mic_gain(uint8_t pct) {
    if (pct > 100U) {
        pct = 100U;
    }
    s_aud.st.mic_gain = pct;
    return audio_is_idle() ? AUDIO_OK : dsp_apply_afe();
}

int audio_set_mute(int mute) {
    s_aud.st.muted = mute ? 1U : 0U;
    return audio_is_idle() ? AUDIO_OK : dsp_apply_afe();
}

int audio_set_fm_bypass(int enable) {
    if (!s_aud.st.dsp_booted) {
        return AUDIO_ERR_STATE;
    }
    s_aud.st.fm_bypass = enable ? 1U : 0U;
    if (!enable) {
        s_aud.fm_cmd23_w4 = 0U;
    }
    return dsp_apply_afe();
}

int audio_set_fm_cmd23_w4(uint16_t w4) {
    s_aud.fm_cmd23_w4 = w4;
    if (!s_aud.st.dsp_booted || !s_aud.st.fm_bypass || !s_aud.st.afe_active) {
        return AUDIO_OK;
    }
    uint16_t cmd23[9];
    memcpy(cmd23, s_aud.dbg.cmd23, sizeof(cmd23));
    if (w4 != 0U) {
        cmd23[4] = w4;
    } else {
        cmd23[4] = (uint16_t)((s_aud.st.volume >= 100U) ? 150U : (50U + (uint32_t)s_aud.st.volume));
    }
    memcpy(s_aud.dbg.cmd23, cmd23, sizeof(cmd23));
    return dsp_send_cmd(DSP_CMD_AFE_GAIN, cmd23, 9U);
}

int audio_tone_start(uint16_t freq_hz, uint16_t freq2_hz,
                     uint16_t duration_ms, uint8_t amp_pct) {
    if (freq_hz < 50U || freq_hz > 3900U || duration_ms == 0U) {
        return AUDIO_ERR_INVAL;
    }
    if (amp_pct > 100U) {
        amp_pct = 100U;
    }
    if (!s_aud.st.dsp_booted) {
        return AUDIO_ERR_STATE;
    }

    s_aud.st.tone_active = 1U;
    s_aud.st.tone_freq_hz = freq_hz;
    s_aud.st.tone_ms_left = duration_ms;

    int rc = dsp_apply_afe();
    if (rc != AUDIO_OK) {
        s_aud.st.tone_active = 0U;
        return rc;
    }

    uint32_t samples = ((uint32_t)duration_ms * 8U);
    if (samples > 65000U) {
        samples = 65000U;
    }
    uint32_t step1 = (uint32_t)freq_hz * 536871U;
    int32_t sin1 = audio_q15_sin_phase(step1);
    int16_t amp1 = (int16_t)((sin1 * (int32_t)amp_pct) / 100);
    if (amp1 == 0 && amp_pct > 0U) {
        amp1 = 1024;
    }

    uint16_t c2 = 0U, s2 = 0U;
    if (freq2_hz >= 50U && freq2_hz <= 3900U) {
        c2 = (uint16_t)audio_q15_cos_hz(freq2_hz);
        uint32_t step2 = (uint32_t)freq2_hz * 536871U;
        s2 = (uint16_t)(int16_t)((audio_q15_sin_phase(step2) * (int32_t)amp_pct) / 100);
    }

    /* Populate DSP tone generator descriptor at 0xE330180A (11 u16s, CODE sub_4022814C) */
    uint16_t tdesc[11];
    tdesc[0] = (uint16_t)audio_q15_cos_hz(freq_hz);
    tdesc[1] = (uint16_t)amp1;
    tdesc[2] = c2;
    tdesc[3] = s2;
    tdesc[4] = 0U;
    tdesc[5] = 0U;
    tdesc[6] = (uint16_t)samples;
    tdesc[7] = 0U;
    tdesc[8] = 10U; /* CODE MEMORY[0x6349B216] = 10 */
    tdesc[9] = (samples > 192U) ? 96U : 0U;
    tdesc[10] = (samples > 192U) ? 96U : 0U;
    memcpy(s_aud.dbg.tdesc, tdesc, sizeof(tdesc));
    for (uint32_t i = 0U; i < 11U; i++) {
        wr16(DSP_TONE_BUF + i * 2U, tdesc[i]);
    }

    /* Trigger DSP tone generator on Slot 2 (CODE 0x40227F22 -> 0x40148E3C: cmd 41, 0 args) */
    rc = dsp_send_cmd(DSP_CMD_TONE_START, NULL, 0U);
    if (rc != AUDIO_OK) {
        s_aud.st.tone_active = 0U;
        s_aud.st.tone_ms_left = 0U;
        (void)dsp_apply_afe();
        return rc;
    }
    return AUDIO_OK;
}

int audio_tone_stop(void) {
    s_aud.st.tone_active = 0U;
    s_aud.st.tone_ms_left = 0U;
    if (s_aud.st.dsp_booted) {
        (void)dsp_send_cmd(DSP_CMD_TONE_STOP, NULL, 0U);
    }
    return dsp_apply_afe();
}

int audio_pcm_tx_start(void) {
    if (!s_aud.st.dsp_booted) {
        return AUDIO_ERR_STATE;
    }
    if (s_aud.st.pcm_tx_active) {
        return AUDIO_OK;
    }
    s_aud.st.pcm_tx_active = 1U;
    s_aud.pcm_irqs = 0U;
    int rc = dsp_apply_afe();
    if (rc != AUDIO_OK) {
        s_aud.st.pcm_tx_active = 0U;
        return rc;
    }
    /* Prefill initial TX frame before starting (CODE sub_401EF88C) */
    int16_t prefill[AUDIO_PCM_FRAME_SAMPLES];
    uint32_t got = (s_aud.tx_ring != NULL)
                 ? audio_ring_pop(s_aud.tx_ring, AUDIO_TX_RING_SAMPLES,
                                  s_aud.tx_head, &s_aud.tx_tail,
                                  prefill, AUDIO_PCM_FRAME_SAMPLES)
                 : 0U;
    for (uint32_t i = got; i < AUDIO_PCM_FRAME_SAMPLES; i++) {
        prefill[i] = 0;
    }
    dsp_write_pcm_tx_buf(prefill, AUDIO_PCM_FRAME_SAMPLES);

    /* Start DSP PCM TX stream (CODE cmd 58 sub_401EF548(0,1) -> sub_401EFDCC(1): {1,0,0,0,0,0}) */
    uint16_t cfg[6] = { 1U, 0U, 0U, 0U, 0U, 0U };
    memcpy(s_aud.pcm_cfg_words, cfg, sizeof(cfg));
    memcpy(s_aud.dbg.cmd58, cfg, sizeof(cfg));
    rc = dsp_send_cmd(DSP_CMD_PCM_CFG, cfg, 6U);
    return rc;
}

int audio_pcm_tx_stop(void) {
    s_aud.st.pcm_tx_active = 0U;
    s_aud.tx_head = 0U;
    s_aud.tx_tail = 0U;
    if (s_aud.st.dsp_booted) {
        /* Stop DSP PCM TX stream (CODE cmd 58 sub_401EF9EC -> sub_401EF548(0,0) -> {0,0,0,0,0,0}) */
        uint16_t cfg[6] = { 0U, 0U, 0U, 0U, 0U, 0U };
        memcpy(s_aud.dbg.cmd58, cfg, sizeof(cfg));
        (void)dsp_send_cmd(DSP_CMD_PCM_CFG, cfg, 6U);
    }
    return dsp_apply_afe();
}

uint32_t audio_pcm_tx_write(const int16_t *samples, uint32_t count) {
    if (samples == NULL || count == 0U || s_aud.tx_ring == NULL) {
        return 0U;
    }
    return audio_ring_push(s_aud.tx_ring, AUDIO_TX_RING_SAMPLES,
                           &s_aud.tx_head, &s_aud.tx_tail,
                           samples, count, 0);
}

int audio_play_chime(enum audio_chime_id preset) {
    if (!s_aud.st.dsp_booted) {
        return AUDIO_ERR_STATE;
    }
    s_aud.tx_head = 0U;
    s_aud.tx_tail = 0U;
    if (preset == AUDIO_CHIME_BOOT) {
        synth_chime_note(523U, 90U, 16000U); /* C5 */
        synth_chime_note(659U, 90U, 18000U); /* E5 */
        synth_chime_note(784U, 140U, 20000U); /* G5 */
    } else if (preset == AUDIO_CHIME_ALERT) {
        synth_chime_note(880U, 80U, 20000U);
        synth_chime_note(698U, 80U, 18000U);
        synth_chime_note(880U, 100U, 20000U);
    } else {
        synth_chime_note(1000U, 80U, 18000U);
    }
    return audio_pcm_tx_start();
}

int audio_pcm_rx_start(enum audio_mic mic) {
    if (mic != AUDIO_MIC_MAIN && mic != AUDIO_MIC_AUX) {
        return AUDIO_ERR_INVAL;
    }
    if (!s_aud.st.dsp_booted) {
        return AUDIO_ERR_STATE;
    }
    s_aud.st.mic = (uint8_t)mic;
    s_aud.st.pcm_rx_active = 1U;
    s_aud.pcm_irqs = 0U;
    uint32_t flags = irq_save();
    s_aud.rx_head = 0U;
    s_aud.rx_tail = 0U;
    irq_restore(flags);
    audio_reset_mic_meter();

    int rc = dsp_apply_afe();
    if (rc != AUDIO_OK) {
        s_aud.st.pcm_rx_active = 0U;
        return rc;
    }
    /* Start DSP PCM RX stream (CODE cmd 59 sub_401EE6B8 -> sub_401EFE98(1): {1,0,0} then {2,0,0}) */
    uint16_t ctrl1[3] = { 1U, 0U, 0U };
    memcpy(s_aud.dbg.cmd59, ctrl1, sizeof(ctrl1));
    rc = dsp_send_cmd(DSP_CMD_PCM_CTRL, ctrl1, 3U);
    if (rc == AUDIO_OK) {
        uint16_t ctrl2[3] = { 2U, 0U, 0U };
        memcpy(s_aud.dbg.cmd59, ctrl2, sizeof(ctrl2));
        rc = dsp_send_cmd(DSP_CMD_PCM_CTRL, ctrl2, 3U);
    }
    return rc;
}

int audio_pcm_rx_stop(void) {
    s_aud.st.pcm_rx_active = 0U;
    s_aud.st.loopback = 0U;
    if (s_aud.st.dsp_booted) {
        /* Stop DSP PCM RX stream (CODE cmd 59 sub_401EE82C -> sub_401EFE98(0): {0,0,0}) */
        uint16_t ctrl[3] = { 0U, 0U, 0U };
        memcpy(s_aud.dbg.cmd59, ctrl, sizeof(ctrl));
        (void)dsp_send_cmd(DSP_CMD_PCM_CTRL, ctrl, 3U);
    }
    return dsp_apply_afe();
}

uint32_t audio_pcm_rx_read(int16_t *out, uint32_t max_samples) {
    if (out == NULL || max_samples == 0U || s_aud.rx_ring == NULL) {
        return 0U;
    }
    uint32_t flags = irq_save();
    uint32_t got = audio_ring_pop(s_aud.rx_ring, AUDIO_RX_RING_SAMPLES,
                                  s_aud.rx_head, &s_aud.rx_tail,
                                  out, max_samples);
    irq_restore(flags);
    return got;
}

int audio_set_loopback(int enable) {
    if (!s_aud.st.dsp_booted) {
        return AUDIO_ERR_STATE;
    }
    if (enable) {
        /* Route MIC -> DAC directly inside DSP (cmd 27/28/76 w[1]=0x7FFF) for crystal-clear
         * audio without the 8 kHz cmd 59 -> ARM -> cmd 58 roundtrip; keep PCM RX running
         * solely for peak/rms metering and audio_pcm_rx_read(). */
        if (!s_aud.st.pcm_rx_active) {
            int rc = audio_pcm_rx_start((s_aud.st.mic == AUDIO_MIC_NONE)
                                        ? AUDIO_MIC_MAIN
                                        : (enum audio_mic)s_aud.st.mic);
            if (rc != AUDIO_OK) {
                return rc;
            }
        }
        s_aud.st.loopback = 1U;
        return dsp_apply_afe();
    }
    s_aud.st.loopback = 0U;
    return dsp_apply_afe();
}

void audio_reset_mic_meter(void) {
    s_aud.st.mic_peak_q15 = 0U;
    s_aud.st.mic_rms_q15 = 0U;
    s_aud.st.mic_dc_q8 = 0;
}

void audio_stop_all(void) {
    uint32_t flags = irq_save();
    s_aud.st.loopback = 0U;
    s_aud.st.fm_bypass = 0U;
    s_aud.st.tone_active = 0U;
    s_aud.st.tone_ms_left = 0U;
    s_aud.st.pcm_tx_active = 0U;
    s_aud.st.pcm_rx_active = 0U;
    s_aud.tx_head = s_aud.tx_tail = 0U;
    s_aud.rx_head = s_aud.rx_tail = 0U;
    irq_restore(flags);
    if (s_aud.st.dsp_booted) {
        (void)dsp_send_cmd(DSP_CMD_TONE_STOP, NULL, 0U);
        uint16_t cfg[6] = { 0U, 0U, 0U, 0U, 0U, 0U };
        uint16_t ctrl[3] = { 0U, 0U, 0U };
        (void)dsp_send_cmd(DSP_CMD_PCM_CFG, cfg, 6U);
        (void)dsp_send_cmd(DSP_CMD_PCM_CTRL, ctrl, 3U);
    }
    (void)dsp_apply_afe();
}

int audio_dsp_raw_cmd(uint16_t cmd, const uint16_t *args, uint32_t n_args) {
    return dsp_send_cmd(cmd, args, n_args);
}

void audio_tick(uint32_t dt_ms) {
    if (dt_ms == 0U) {
        return;
    }
    if (s_aud.st.tone_active && s_aud.st.tone_ms_left > 0U) {
        if (s_aud.st.tone_ms_left <= dt_ms) {
            (void)audio_tone_stop();
            aud_notify(AUDIO_EVT_TONE_DONE, 0U);
        } else {
            s_aud.st.tone_ms_left = (uint16_t)(s_aud.st.tone_ms_left - dt_ms);
        }
    }
    /* When DSP PCM interrupts are active, let AUDIO_EVT_PCM_TX/RX pace TX/RX at exact 8 kHz;
     * otherwise poll as a timer fallback (and for host unit tests). */
    if (s_aud.pcm_irqs == 0U) {
        pump_pcm_rx_frame();
        pump_pcm_tx_frame();
    }
}

void audio_handle_event(uint32_t evt) {
    if (evt == AUDIO_EVT_TONE_DONE) {
        if (s_aud.st.tone_active) {
            (void)audio_tone_stop();
        }
    } else if (evt == AUDIO_EVT_PCM_TX) {
        pump_pcm_tx_frame();
    } else if (evt == AUDIO_EVT_PCM_RX) {
        pump_pcm_rx_frame();
    } else if (evt == AUDIO_EVT_PCM_FRAME) {
        pump_pcm_rx_frame();
        pump_pcm_tx_frame();
    }
}

void audio_dsp_irq_handler(uint32_t icu_src) {
    if (icu_src < DSP_ICU_BASE || icu_src > DSP_ICU_LAST) {
        return;
    }
    uint32_t dsp_int = icu_src - DSP_ICU_BASE;
    uint32_t d2a = rd32(DSP_D2A_STAT);
    uint32_t clr = (1U << dsp_int);
    if (dsp_int == 2U) {
        /* CODE sub_401EF17C checks & clears DSP_D2A bits 8..9 (0x0300) on DSP_INT2 */
        clr |= (d2a & 0x0300U);
    }
    wr32(DSP_D2A_CLR, clr);
    if (dsp_int == 1U) {
        wr16(DSP_IRQ1_CLR_REG, rd16(DSP_IRQ1_CLR_REG) | 2U);
    }
    wr32(SCU_DSP_ICLR, 0x0100U << dsp_int);
    s_aud.isr_dsp_irqs++;

    if (dsp_int == 3U && s_aud.st.tone_active) {
        aud_notify(AUDIO_EVT_TONE_DONE, dsp_int);
    } else if (dsp_int == 6U && s_aud.st.pcm_tx_active) {
        /* OVL P:0x06F0 (0x0040): PCM TX ready (200 Hz) */
        s_aud.pcm_irqs++;
        aud_notify(AUDIO_EVT_PCM_TX, dsp_int);
    } else if (dsp_int == 7U && (s_aud.st.pcm_rx_active || s_aud.st.loopback)) {
        /* ROM P:0x7885 (0x0080): PCM RX ready (200 Hz). Capture directly in ISR so
         * blocking LCD DMA never causes frame overwrites/crackles. */
        s_aud.pcm_irqs++;
        isr_capture_rx_frame();
    }
}

void audio_get_state(struct audio_state *out) {
    if (out == NULL) {
        return;
    }
    *out = s_aud.st;
    out->dsp_irqs = s_aud.isr_dsp_irqs;
    out->tx_buffered = audio_ring_count(s_aud.tx_head, s_aud.tx_tail, AUDIO_TX_RING_SAMPLES);
    out->rx_available = audio_ring_count(s_aud.rx_head, s_aud.rx_tail, AUDIO_RX_RING_SAMPLES);
}

void audio_get_debug(struct audio_debug *out) {
    if (out != NULL) {
        *out = s_aud.dbg;
    }
}

#ifdef CATFISHOS_HOST_TEST
void audio_host_reset(void) {
    aud_free(s_aud.tx_ring);
    aud_free(s_aud.rx_ring);
    memset(&s_aud, 0, sizeof(s_aud));
    memset(&s_ops, 0, sizeof(s_ops));
    s_aud.st.route = AUDIO_ROUTE_SPK;
    s_aud.st.mic = AUDIO_MIC_MAIN;
    s_aud.st.volume = 75U;
    s_aud.st.mic_gain = 70U;
}
#endif
