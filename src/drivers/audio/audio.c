/*
 * audio.c - PMB8815 TeakLite DSP & AFE high-level audio driver API.
 */

#include "audio_priv.h"

#include <string.h>

void audio_set_ops(const struct audio_ops *ops) {
    if (ops != NULL) {
        audio_priv_ops = *ops;
    } else {
        memset(&audio_priv_ops, 0, sizeof(audio_priv_ops));
    }
}

static uint8_t s_install_xpeek;
static int audio_install_xpeek_hook(void);

int audio_boot_dsp(const uint8_t *fw_buf, uint32_t fw_len,
                   const uint16_t *init_tbl, uint32_t init_words) {
    audio_priv_ctx.st.fail_stage = 0U;
    audio_priv_ctx.st.fail_detail = 0U;
    audio_priv_ctx.st.fail_ram_probe = 0U;
    audio_priv_ctx.st.last_d2a_stat = 0U;

    uint16_t secs = 0U, entry = 0U;
    uint32_t used = 0U;
    int rc = audio_dsp_validate_image(fw_buf, fw_len, &secs, &entry, &used);
    if (rc != AUDIO_OK) {
        return rc;
    }

    audio_priv_hw_clocks_enable();

    /* Hard-reset DSP and wait for Boot ID 0x0D02 in shared RAM (CODE sub_401471BC). */
    uint32_t rst = rd32(SCU_RST_CTRL);
    wr32(SCU_RST_CTRL, rst | 1U);
    audio_priv_msleep(1U);
    wr32(SCU_RST_CTRL, rst & ~1U);

    uint16_t id = 0U;
    for (uint32_t i = 0U; i < 200U; i++) {
        audio_priv_msleep(1U);
        id = rd16(DSP_ID_REG);
        if (id == DSP_BOOT_ID) {
            break;
        }
    }
    if (id != DSP_BOOT_ID) {
        uint16_t saved = rd16(DSP_ID_REG + 2U);
        wr16(DSP_ID_REG + 2U, 0xA55AU);
        audio_priv_ctx.st.fail_ram_probe = rd16(DSP_ID_REG + 2U);
        wr16(DSP_ID_REG + 2U, saved);
        audio_priv_ctx.st.dsp_id = id;
        return audio_priv_dsp_fail(1U, id);
    }

    /* Clear pre-boot shared RAM flags (CODE 0x401476A8) & wait for ROM loader slot 0 idle (0x40147082). */
    wr16(DSP_STATE_CLR_REG, 0U);
    wr16(DSP_TONE_CTRL_CLR, 0U);
    if (audio_priv_dsp_wait_slot_idle(0U, 0U) != AUDIO_OK) {
        return audio_priv_dsp_fail(2U, rd16(DSP_ID_REG));
    }

    uint32_t pos = 0U;
    uint16_t sec_idx = 0U;
    while (pos < used) {
        uint16_t type = audio_priv_read_le16(fw_buf + pos);
        uint16_t dst = audio_priv_read_le16(fw_buf + pos + 2U);
        uint16_t cnt = audio_priv_read_le16(fw_buf + pos + 4U);
        pos += 6U;

        if (type == 2U && cnt == 0U && s_install_xpeek != 0U) {
            if (audio_install_xpeek_hook() != AUDIO_OK) {
                return audio_priv_dsp_fail(3U, 0x0FC0U);
            }
        }

        wr16(DSP_LOAD_TYPE, type);
        wr16(DSP_LOAD_ADDR, dst);
        wr16(DSP_LOAD_CNT, cnt);

        if (type == 2U && cnt == 0U) {
            audio_priv_dsp_trigger_slot(0U);
            if (audio_priv_dsp_wait_slot_idle(0U, 0U) != AUDIO_OK) {
                return audio_priv_dsp_fail(4U, dst);
            }
            break;
        }

        for (uint32_t w = 0U; w < cnt; w++) {
            wr16(DSP_LOAD_DATA + w * 2U, audio_priv_read_le16(fw_buf + pos + w * 2U));
        }
        pos += (uint32_t)cnt * 2U;

        audio_priv_dsp_trigger_slot(0U);
        if (audio_priv_dsp_wait_slot_idle(0U, 0U) != AUDIO_OK) {
            return audio_priv_dsp_fail(3U, sec_idx);
        }
        sec_idx++;
    }

    audio_priv_ctx.st.dsp_booted = 1U;
    audio_priv_ctx.st.fw_loaded = 1U;
    audio_priv_ctx.st.dsp_id = id;
    audio_priv_ctx.st.fw_sections = secs;
    audio_priv_ctx.st.fw_bytes = used;

    /* Run verified TeakLite post-boot handshake: cmd 14 -> clear mailbox -> cmd 2 -> init_tbl -> cmd 5 -> cmd 16 -> DSP_CTRL=0x100. */
    if (audio_priv_dsp_send_cmd(DSP_CMD_BOOT_INFO, NULL, 0U) != AUDIO_OK) {
        audio_priv_ctx.st.dsp_booted = 0U;
        return audio_priv_dsp_fail(5U, rd16(DSP_SLOT0_BASE));
    }
    audio_priv_ctx.st.dsp_ver = rd16(DSP_VER_REG);

    /* Clear boot/mailbox area 0xE3301004..0xE33027F9 (CODE 0x401476FA: memclr 0x17F6 bytes) */
    for (uint32_t off = 0x1004U; off < 0x27FAU; off += 2U) {
        wr16(DSP_BASE + off, 0U);
    }

    uint16_t c2 = 21U;
    int crc = audio_priv_dsp_send_cmd(DSP_CMD_INIT_2, &c2, 1U);
    if (crc != AUDIO_OK) {
        return crc;
    }

    if (init_tbl != NULL && init_words > 0U) {
        uint32_t n = (init_words > DSP_FILTER_TBL_WORDS) ? DSP_FILTER_TBL_WORDS : init_words;
        for (uint32_t i = 0U; i < n; i++) {
            wr16(DSP_FILTER_TBL_BASE + i * 2U, init_tbl[i]);
        }
    }

    if ((crc = audio_priv_dsp_send_cmd(DSP_CMD_INIT_5, NULL, 0U)) != AUDIO_OK ||
        (crc = audio_priv_dsp_send_cmd(DSP_CMD_EQ_COEF, audio_priv_eq_defaults, 15U)) != AUDIO_OK) {
        return crc;
    }

    /* Release post-init DSP run mode (CODE 0x40148948(0) -> DSP_CTRL = 0x100) */
    wr32(DSP_CTRL, 0x0100U);

    /* Initialize DSP digital gains & mixer defaults (CODE sub_4010E30C + sub_40116844).
     * Send cmd 40 (P:0x6ABC) FIRST because it zeroes X:0x5DB0..0x5DCB and X:0x350B..0x3523! */
    audio_priv_ctx.dbg.dsp_audio_en = 0U;
    audio_priv_ctx.rate_active = 0U;
    if ((crc = audio_priv_dsp_send_cmd(DSP_CMD_MIX_INIT, NULL, 0U)) != AUDIO_OK) {
        return crc;
    }
    uint16_t ramp_init = 22937U;
    if ((crc = audio_priv_dsp_send_cmd(DSP_CMD_GAIN_RAMP, &ramp_init, 1U)) != AUDIO_OK) {
        return crc;
    }
    static const uint16_t k_gain_blk1[16] = {
        0x2000U, 0x2000U, 0x2000U, 0x2000U, 0x2000U, 0U, 0x2000U, 0U,
        0x2000U, 0U, 0x2000U, 0U, 0x2000U, 0U, 0x2000U, 0U
    };
    if ((crc = audio_priv_dsp_send_cmd(DSP_CMD_GAIN_BLK1, k_gain_blk1, 16U)) != AUDIO_OK) {
        return crc;
    }
    static const uint16_t k_gain_blk2[8] = {
        0x2000U, 0x2000U, 12287U, 0x4000U, 12287U, 12288U, 6200U, 0U
    };
    if ((crc = audio_priv_dsp_send_cmd(DSP_CMD_GAIN_BLK2, k_gain_blk2, 8U)) != AUDIO_OK) {
        return crc;
    }
    static const uint16_t k_gain_blk3[4] = { 0U, 0U, 0x2000U, 0U };
    if ((crc = audio_priv_dsp_send_cmd(DSP_CMD_GAIN_BLK3, k_gain_blk3, 4U)) != AUDIO_OK) {
        return crc;
    }

    /* Unmask DSP INT2/INT3/INT6/INT7 in SCU after clearing stale latched IRQs. */
    wr32(SCU_DSP_ICLR, 0xFF00U);
    (void)mmio_rmw32(SCU_DSP_IEN, 0U, 0xCC00U);

    return AUDIO_OK;
}

static int audio_prepare_hw(void) {
    int16_t *tx_ring = audio_priv_ctx.tx_ring;
    int16_t *rx_ring = audio_priv_ctx.rx_ring;
    memset(&audio_priv_ctx, 0, sizeof(audio_priv_ctx));
    if (tx_ring == NULL) {
        tx_ring = (int16_t *)audio_priv_alloc(AUDIO_TX_RING_SAMPLES * sizeof(int16_t));
    }
    if (rx_ring == NULL) {
        rx_ring = (int16_t *)audio_priv_alloc(AUDIO_RX_RING_SAMPLES * sizeof(int16_t));
    }
    if (tx_ring == NULL || rx_ring == NULL) {
        audio_priv_free(tx_ring);
        audio_priv_free(rx_ring);
        return AUDIO_ERR_NOMEM;
    }
    audio_priv_ctx.tx_ring = tx_ring;
    audio_priv_ctx.rx_ring = rx_ring;
    audio_priv_ctx.st.route = AUDIO_ROUTE_SPK;
    audio_priv_ctx.st.mic = AUDIO_MIC_MAIN;
    audio_priv_ctx.st.volume = 75U;
    audio_priv_ctx.st.mic_gain = 70U;
    audio_priv_ctx.st.chip_rev = (uint16_t)(rd32(SCU_CHIP_REV) & 0xFFFFU);

    audio_priv_hw_clocks_enable();
    audio_priv_hw_headset_pa_set(0);
    return AUDIO_OK;
}

static int audio_load_pram_sec(uint16_t dst, const uint16_t *words, uint16_t cnt) {
    wr16(DSP_LOAD_TYPE, 0U);
    wr16(DSP_LOAD_ADDR, dst);
    wr16(DSP_LOAD_CNT, cnt);
    for (uint32_t w = 0U; w < cnt; w++) {
        wr16(DSP_LOAD_DATA + w * 2U, words[w]);
    }
    audio_priv_dsp_trigger_slot(0U);
    return audio_priv_dsp_wait_slot_idle(0U, 0U);
}

static int audio_install_xpeek_hook(void) {
    /* Live X: reader stub in free PRAM P:0x0FC0 (called via unused cmd 93 at P:0x0FFC):
     *   5E00 D006       mov #0xD006, r0   (Slot 0 w[0] = x_addr)
     *   1F48            mov (r0)+, a0l
     *   581A            mov a0l, r0
     *   5E01 D300       mov #0xD300, r1   (0xE3301600)
     *   1F08 1B49 (x 8) mov (r0)+, a0l; mov a0l, (r1)+
     *   5E18 CAFE       mov #0xCAFE, a0l
     *   D4BC D308       mov a0l, X:0xD308 (0xE3301610)
     *   4580            ret
     */
    static const uint16_t k_stub[27] = {
        0x5E00U, 0xD006U, 0x1F48U, 0x581AU, 0x5E01U, 0xD300U,
        0x1F08U, 0x1B49U, 0x1F08U, 0x1B49U, 0x1F08U, 0x1B49U, 0x1F08U, 0x1B49U,
        0x1F08U, 0x1B49U, 0x1F08U, 0x1B49U, 0x1F08U, 0x1B49U, 0x1F08U, 0x1B49U,
        0x5E18U, 0xCAFEU, 0xD4BCU, 0xD308U, 0x4580U
    };
    static const uint16_t k_vec[2] = { 0x4180U, 0x0FC0U };
    int rc = audio_load_pram_sec(0x0FC0U, k_stub, 27U);
    if (rc != AUDIO_OK) {
        return rc;
    }
    return audio_load_pram_sec(0x0FFCU, k_vec, 2U);
}

int audio_init_xpeek(void) {
    s_install_xpeek = 1U;
    int rc = audio_init();
    s_install_xpeek = 0U;
    return rc;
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
    uint8_t *fw_scratch = (uint8_t *)audio_priv_alloc(DSP_MAX_FW_BYTES);
    uint16_t *init_tbl_scratch = (uint16_t *)audio_priv_alloc(DSP_FILTER_TBL_WORDS * sizeof(uint16_t));
    if (fw_scratch == NULL || init_tbl_scratch == NULL) {
        audio_priv_free(fw_scratch);
        audio_priv_free(init_tbl_scratch);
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
    audio_priv_free(fw_scratch);
    audio_priv_free(init_tbl_scratch);
    return rc;
}

static int audio_is_idle(void) {
    return (!audio_priv_ctx.st.afe_active && !audio_priv_ctx.st.tone_active &&
            !audio_priv_ctx.st.pcm_tx_active && !audio_priv_ctx.st.pcm_rx_active &&
            !audio_priv_ctx.st.loopback && !audio_priv_ctx.st.fm_bypass);
}

int audio_set_route(enum audio_route route) {
    if ((uint32_t)route > (uint32_t)AUDIO_ROUTE_HS) {
        return AUDIO_ERR_INVAL;
    }
    audio_priv_ctx.st.route = (uint8_t)route;
    return audio_is_idle() ? AUDIO_OK : audio_priv_dsp_apply_afe();
}

int audio_set_mic(enum audio_mic mic) {
    if ((uint32_t)mic > (uint32_t)AUDIO_MIC_AUX) {
        return AUDIO_ERR_INVAL;
    }
    audio_priv_ctx.st.mic = (uint8_t)mic;
    return audio_is_idle() ? AUDIO_OK : audio_priv_dsp_apply_afe();
}

int audio_set_volume(uint8_t pct) {
    if (pct > 100U) {
        pct = 100U;
    }
    audio_priv_ctx.st.volume = pct;
    return audio_is_idle() ? AUDIO_OK : audio_priv_dsp_apply_afe();
}

int audio_set_mic_gain(uint8_t pct) {
    if (pct > 100U) {
        pct = 100U;
    }
    audio_priv_ctx.st.mic_gain = pct;
    return audio_is_idle() ? AUDIO_OK : audio_priv_dsp_apply_afe();
}

int audio_set_mute(int mute) {
    audio_priv_ctx.st.muted = mute ? 1U : 0U;
    return audio_is_idle() ? AUDIO_OK : audio_priv_dsp_apply_afe();
}

int audio_set_fm_bypass(int enable) {
    if (!audio_priv_ctx.st.dsp_booted) {
        return AUDIO_ERR_STATE;
    }
    audio_priv_ctx.st.fm_bypass = enable ? 1U : 0U;
    if (!enable) {
        audio_priv_ctx.fm_cmd23_w4 = 0U;
    }
    return audio_priv_dsp_apply_afe();
}

int audio_set_fm_cmd23_w4(uint16_t w4) {
    audio_priv_ctx.fm_cmd23_w4 = w4;
    if (!audio_priv_ctx.st.dsp_booted || !audio_priv_ctx.st.fm_bypass || !audio_priv_ctx.st.afe_active) {
        return AUDIO_OK;
    }
    uint16_t cmd23[9];
    memcpy(cmd23, audio_priv_ctx.dbg.cmd23, sizeof(cmd23));
    if (w4 != 0U) {
        cmd23[4] = w4;
    } else {
        cmd23[4] = (uint16_t)((audio_priv_ctx.st.volume >= 100U) ? 150U : (50U + (uint32_t)audio_priv_ctx.st.volume));
    }
    memcpy(audio_priv_ctx.dbg.cmd23, cmd23, sizeof(cmd23));
    return audio_priv_dsp_send_cmd(DSP_CMD_AFE_GAIN, cmd23, 9U);
}

int audio_tone_start(uint16_t freq_hz, uint16_t freq2_hz,
                     uint16_t duration_ms, uint8_t amp_pct) {
    if (freq_hz < 50U || freq_hz > 3900U || duration_ms == 0U) {
        return AUDIO_ERR_INVAL;
    }
    if (amp_pct > 100U) {
        amp_pct = 100U;
    }
    if (!audio_priv_ctx.st.dsp_booted) {
        return AUDIO_ERR_STATE;
    }

    audio_priv_ctx.st.tone_active = 1U;
    audio_priv_ctx.st.tone_freq_hz = freq_hz;
    audio_priv_ctx.st.tone_ms_left = duration_ms;

    int rc = audio_priv_dsp_apply_afe();
    if (rc != AUDIO_OK) {
        audio_priv_ctx.st.tone_active = 0U;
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
    memcpy(audio_priv_ctx.dbg.tdesc, tdesc, sizeof(tdesc));
    for (uint32_t i = 0U; i < 11U; i++) {
        wr16(DSP_TONE_BUF + i * 2U, tdesc[i]);
    }

    /* Trigger DSP tone generator on Slot 2 (CODE 0x40227F22 -> 0x40148E3C: cmd 41, 0 args) */
    rc = audio_priv_dsp_send_cmd(DSP_CMD_TONE_START, NULL, 0U);
    if (rc != AUDIO_OK) {
        audio_priv_ctx.st.tone_active = 0U;
        audio_priv_ctx.st.tone_ms_left = 0U;
        (void)audio_priv_dsp_apply_afe();
        return rc;
    }
    return AUDIO_OK;
}

int audio_tone_stop(void) {
    audio_priv_ctx.st.tone_active = 0U;
    audio_priv_ctx.st.tone_ms_left = 0U;
    if (audio_priv_ctx.st.dsp_booted) {
        (void)audio_priv_dsp_send_cmd(DSP_CMD_TONE_STOP, NULL, 0U);
    }
    return audio_priv_dsp_apply_afe();
}

int audio_pcm_tx_start(void) {
    if (!audio_priv_ctx.st.dsp_booted) {
        return AUDIO_ERR_STATE;
    }
    if (audio_priv_ctx.st.pcm_tx_active) {
        return AUDIO_OK;
    }
    audio_priv_ctx.st.pcm_tx_active = 1U;
    audio_priv_ctx.pcm_irqs = 0U;
    int rc = audio_priv_dsp_apply_afe();
    if (rc != AUDIO_OK) {
        audio_priv_ctx.st.pcm_tx_active = 0U;
        return rc;
    }
    /* Prefill initial TX frame before starting (CODE sub_401EF88C) */
    int16_t prefill[AUDIO_PCM_FRAME_SAMPLES];
    uint32_t got = (audio_priv_ctx.tx_ring != NULL)
                 ? audio_priv_ring_pop(audio_priv_ctx.tx_ring, AUDIO_TX_RING_SAMPLES,
                                  audio_priv_ctx.tx_head, &audio_priv_ctx.tx_tail,
                                  prefill, AUDIO_PCM_FRAME_SAMPLES)
                 : 0U;
    for (uint32_t i = got; i < AUDIO_PCM_FRAME_SAMPLES; i++) {
        prefill[i] = 0;
    }
    audio_priv_dsp_write_pcm_tx_buf(prefill, AUDIO_PCM_FRAME_SAMPLES);

    /* Start DSP PCM TX stream (CODE cmd 58 sub_401EF548(0,1) -> sub_401EFDCC(1): {1,0,0,0,0,0}) */
    uint16_t cfg[6] = { 1U, 0U, 0U, 0U, 0U, 0U };
    memcpy(audio_priv_ctx.pcm_cfg_words, cfg, sizeof(cfg));
    memcpy(audio_priv_ctx.dbg.cmd58, cfg, sizeof(cfg));
    rc = audio_priv_dsp_send_cmd(DSP_CMD_PCM_CFG, cfg, 6U);
    if (rc != AUDIO_OK) {
        audio_priv_ctx.st.pcm_tx_active = 0U;
        (void)audio_priv_dsp_apply_afe();
    }
    return rc;
}

int audio_pcm_tx_stop(void) {
    audio_priv_ctx.st.pcm_tx_active = 0U;
    audio_priv_ctx.tx_head = 0U;
    audio_priv_ctx.tx_tail = 0U;
    if (audio_priv_ctx.st.dsp_booted) {
        /* Stop DSP PCM TX stream (CODE cmd 58 sub_401EF9EC -> sub_401EF548(0,0) -> {0,0,0,0,0,0}) */
        uint16_t cfg[6] = { 0U, 0U, 0U, 0U, 0U, 0U };
        memcpy(audio_priv_ctx.dbg.cmd58, cfg, sizeof(cfg));
        (void)audio_priv_dsp_send_cmd(DSP_CMD_PCM_CFG, cfg, 6U);
    }
    return audio_priv_dsp_apply_afe();
}

uint32_t audio_pcm_tx_write(const int16_t *samples, uint32_t count) {
    if (samples == NULL || count == 0U || audio_priv_ctx.tx_ring == NULL) {
        return 0U;
    }
    return audio_priv_ring_push(audio_priv_ctx.tx_ring, AUDIO_TX_RING_SAMPLES,
                           &audio_priv_ctx.tx_head, &audio_priv_ctx.tx_tail,
                           samples, count, 0);
}

int audio_play_chime(enum audio_chime_id preset) {
    if (!audio_priv_ctx.st.dsp_booted) {
        return AUDIO_ERR_STATE;
    }
    if (audio_priv_ctx.st.pcm_tx_active) {
        (void)audio_pcm_tx_stop();
    }
    audio_priv_ctx.tx_head = 0U;
    audio_priv_ctx.tx_tail = 0U;
    if (preset == AUDIO_CHIME_BOOT) {
        audio_priv_synth_chime_note(523U, 90U, 16000U); /* C5 */
        audio_priv_synth_chime_note(659U, 90U, 18000U); /* E5 */
        audio_priv_synth_chime_note(784U, 140U, 20000U); /* G5 */
    } else if (preset == AUDIO_CHIME_ALERT) {
        audio_priv_synth_chime_note(880U, 80U, 20000U);
        audio_priv_synth_chime_note(698U, 80U, 18000U);
        audio_priv_synth_chime_note(880U, 100U, 20000U);
    } else {
        audio_priv_synth_chime_note(1000U, 80U, 18000U);
    }
    return audio_pcm_tx_start();
}

int audio_pcm_rx_start(enum audio_mic mic) {
    if (mic != AUDIO_MIC_MAIN && mic != AUDIO_MIC_AUX) {
        return AUDIO_ERR_INVAL;
    }
    if (!audio_priv_ctx.st.dsp_booted) {
        return AUDIO_ERR_STATE;
    }
    audio_priv_ctx.st.mic = (uint8_t)mic;
    audio_priv_ctx.st.pcm_rx_active = 1U;
    audio_priv_ctx.pcm_irqs = 0U;
    uint32_t flags = irq_save();
    audio_priv_ctx.rx_head = 0U;
    audio_priv_ctx.rx_tail = 0U;
    irq_restore(flags);
    audio_reset_mic_meter();

    int rc = audio_priv_dsp_apply_afe();
    if (rc != AUDIO_OK) {
        audio_priv_ctx.st.pcm_rx_active = 0U;
        return rc;
    }
    /* Start DSP PCM RX stream (CODE cmd 59 sub_401EE6B8 -> sub_401EFE98(1): {1,0,0} then {2,0,0}) */
    uint16_t ctrl1[3] = { 1U, 0U, 0U };
    memcpy(audio_priv_ctx.dbg.cmd59, ctrl1, sizeof(ctrl1));
    rc = audio_priv_dsp_send_cmd(DSP_CMD_PCM_CTRL, ctrl1, 3U);
    if (rc == AUDIO_OK) {
        uint16_t ctrl2[3] = { 2U, 0U, 0U };
        memcpy(audio_priv_ctx.dbg.cmd59, ctrl2, sizeof(ctrl2));
        rc = audio_priv_dsp_send_cmd(DSP_CMD_PCM_CTRL, ctrl2, 3U);
    }
    if (rc != AUDIO_OK) {
        audio_priv_ctx.st.pcm_rx_active = 0U;
        (void)audio_priv_dsp_apply_afe();
    }
    return rc;
}

int audio_pcm_rx_stop(void) {
    audio_priv_ctx.st.pcm_rx_active = 0U;
    audio_priv_ctx.st.loopback = 0U;
    if (audio_priv_ctx.st.dsp_booted) {
        /* Stop DSP PCM RX stream (CODE cmd 59 sub_401EE82C -> sub_401EFE98(0): {0,0,0}) */
        uint16_t ctrl[3] = { 0U, 0U, 0U };
        memcpy(audio_priv_ctx.dbg.cmd59, ctrl, sizeof(ctrl));
        (void)audio_priv_dsp_send_cmd(DSP_CMD_PCM_CTRL, ctrl, 3U);
    }
    return audio_priv_dsp_apply_afe();
}

uint32_t audio_pcm_rx_read(int16_t *out, uint32_t max_samples) {
    if (out == NULL || max_samples == 0U || audio_priv_ctx.rx_ring == NULL) {
        return 0U;
    }
    uint32_t flags = irq_save();
    uint32_t got = audio_priv_ring_pop(audio_priv_ctx.rx_ring, AUDIO_RX_RING_SAMPLES,
                                  audio_priv_ctx.rx_head, &audio_priv_ctx.rx_tail,
                                  out, max_samples);
    irq_restore(flags);
    return got;
}

int audio_set_loopback(int enable) {
    if (!audio_priv_ctx.st.dsp_booted) {
        return AUDIO_ERR_STATE;
    }
    if (enable) {
        /* Route MIC -> DAC directly inside DSP (cmd 27/28/76 w[1]=0x7FFF) for crystal-clear
         * audio without the 8 kHz cmd 59 -> ARM -> cmd 58 roundtrip; keep PCM RX running
         * solely for peak/rms metering and audio_pcm_rx_read(). */
        if (!audio_priv_ctx.st.pcm_rx_active) {
            int rc = audio_pcm_rx_start((audio_priv_ctx.st.mic == AUDIO_MIC_NONE)
                                        ? AUDIO_MIC_MAIN
                                        : (enum audio_mic)audio_priv_ctx.st.mic);
            if (rc != AUDIO_OK) {
                return rc;
            }
        }
        audio_priv_ctx.st.loopback = 1U;
        return audio_priv_dsp_apply_afe();
    }
    audio_priv_ctx.st.loopback = 0U;
    return audio_priv_dsp_apply_afe();
}

void audio_reset_mic_meter(void) {
    audio_priv_ctx.st.mic_peak_q15 = 0U;
    audio_priv_ctx.st.mic_rms_q15 = 0U;
    audio_priv_ctx.st.mic_dc_q8 = 0;
}

void audio_stop_all(void) {
    uint32_t flags = irq_save();
    audio_priv_ctx.st.loopback = 0U;
    audio_priv_ctx.st.fm_bypass = 0U;
    audio_priv_ctx.st.tone_active = 0U;
    audio_priv_ctx.st.tone_ms_left = 0U;
    audio_priv_ctx.st.pcm_tx_active = 0U;
    audio_priv_ctx.st.pcm_rx_active = 0U;
    audio_priv_ctx.tx_head = audio_priv_ctx.tx_tail = 0U;
    audio_priv_ctx.rx_head = audio_priv_ctx.rx_tail = 0U;
    irq_restore(flags);
    if (audio_priv_ctx.st.dsp_booted) {
        (void)audio_priv_dsp_send_cmd(DSP_CMD_TONE_STOP, NULL, 0U);
        uint16_t cfg[6] = { 0U, 0U, 0U, 0U, 0U, 0U };
        uint16_t ctrl[3] = { 0U, 0U, 0U };
        (void)audio_priv_dsp_send_cmd(DSP_CMD_PCM_CFG, cfg, 6U);
        (void)audio_priv_dsp_send_cmd(DSP_CMD_PCM_CTRL, ctrl, 3U);
    }
    (void)audio_priv_dsp_apply_afe();
}

int audio_dsp_raw_cmd(uint16_t cmd, const uint16_t *args, uint32_t n_args) {
    return audio_priv_dsp_send_cmd(cmd, args, n_args);
}

void audio_tick(uint32_t dt_ms) {
    if (dt_ms == 0U) {
        return;
    }
    if (audio_priv_ctx.st.tone_active && audio_priv_ctx.st.tone_ms_left > 0U) {
        if (audio_priv_ctx.st.tone_ms_left <= dt_ms) {
            (void)audio_tone_stop();
            audio_priv_notify(AUDIO_EVT_TONE_DONE, 0U);
        } else {
            audio_priv_ctx.st.tone_ms_left = (uint16_t)(audio_priv_ctx.st.tone_ms_left - dt_ms);
        }
    }
    /* When DSP PCM interrupts are active, let AUDIO_EVT_PCM_TX/RX pace TX/RX at exact 8 kHz;
     * otherwise poll as a timer fallback (and for host unit tests). */
    if (audio_priv_ctx.pcm_irqs == 0U) {
        audio_priv_pump_pcm_rx_frame();
        audio_priv_pump_pcm_tx_frame();
    }
}

void audio_handle_event(uint32_t evt) {
    if (evt == AUDIO_EVT_TONE_DONE) {
        if (audio_priv_ctx.st.tone_active) {
            (void)audio_tone_stop();
        }
    } else if (evt == AUDIO_EVT_PCM_TX) {
        audio_priv_pump_pcm_tx_frame();
    } else if (evt == AUDIO_EVT_PCM_RX) {
        audio_priv_pump_pcm_rx_frame();
    } else if (evt == AUDIO_EVT_PCM_FRAME) {
        audio_priv_pump_pcm_rx_frame();
        audio_priv_pump_pcm_tx_frame();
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
    audio_priv_ctx.isr_dsp_irqs++;

    if (dsp_int == 3U && audio_priv_ctx.st.tone_active) {
        audio_priv_notify(AUDIO_EVT_TONE_DONE, dsp_int);
    } else if (dsp_int == 6U && audio_priv_ctx.st.pcm_tx_active) {
        /* OVL P:0x06F0 (0x0040): PCM TX ready (200 Hz) */
        audio_priv_ctx.pcm_irqs++;
        audio_priv_notify(AUDIO_EVT_PCM_TX, dsp_int);
    } else if (dsp_int == 7U && (audio_priv_ctx.st.pcm_rx_active || audio_priv_ctx.st.loopback)) {
        /* ROM P:0x7885 (0x0080): PCM RX ready (200 Hz). Capture directly in ISR so
         * blocking LCD DMA never causes frame overwrites/crackles. */
        audio_priv_ctx.pcm_irqs++;
        audio_priv_isr_capture_rx_frame();
    }
}

void audio_get_state(struct audio_state *out) {
    if (out == NULL) {
        return;
    }
    uint32_t flags = irq_save();
    *out = audio_priv_ctx.st;
    out->dsp_irqs = audio_priv_ctx.isr_dsp_irqs;
    out->tx_buffered = audio_priv_ring_count(audio_priv_ctx.tx_head, audio_priv_ctx.tx_tail, AUDIO_TX_RING_SAMPLES);
    out->rx_available = audio_priv_ring_count(audio_priv_ctx.rx_head, audio_priv_ctx.rx_tail, AUDIO_RX_RING_SAMPLES);
    irq_restore(flags);
}

void audio_get_debug(struct audio_debug *out) {
    if (out != NULL) {
        *out = audio_priv_ctx.dbg;
    }
}

#ifdef CATFISHOS_HOST_TEST
void audio_host_reset(void) {
    audio_priv_free(audio_priv_ctx.tx_ring);
    audio_priv_free(audio_priv_ctx.rx_ring);
    memset(&audio_priv_ctx, 0, sizeof(audio_priv_ctx));
    memset(&audio_priv_ops, 0, sizeof(audio_priv_ops));
    audio_priv_ctx.st.route = AUDIO_ROUTE_SPK;
    audio_priv_ctx.st.mic = AUDIO_MIC_MAIN;
    audio_priv_ctx.st.volume = 75U;
    audio_priv_ctx.st.mic_gain = 70U;
}
#endif