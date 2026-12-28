/*
 * shell_media.c - Shell commands for TeakLite audio DSP and FM radio.
 */

#include "shell_priv.h"

#if CATFISHOS_CONFIG_AUDIO
#include "audio.h"
#endif
#if CATFISHOS_CONFIG_FMR
#include "fmr.h"
#endif
#include "icu.h"
#include "mmio.h"

#if CATFISHOS_CONFIG_AUDIO
static const char *audio_route_name(uint8_t r) {
    switch (r) {
    case AUDIO_ROUTE_SPK: return "spk";
    case AUDIO_ROUTE_RCV: return "rcv";
    case AUDIO_ROUTE_HS:  return "hs";
    default:              return "off";
    }
}

static const char *audio_mic_name(uint8_t m) {
    switch (m) {
    case AUDIO_MIC_MAIN: return "main";
    case AUDIO_MIC_AUX:  return "aux";
    default:             return "off";
    }
}

static void audio_print_scu_line(const char *extra_fmt, uint32_t extra_a,
                                 uint32_t extra_b, uint32_t extra_c) {
    klogf("[SHELL] audio_scu rst=%x 10a0=%x 10b0=%x 10b4=%x 10b8=%x 10bc=%x "
          "10c0=%x 20a8=%x 20b0=%x 20b4=%x",
          (unsigned)rd32(SCU_BASE + 0x0018U),
          (unsigned)rd32(SCU_BASE + 0x10A0U),
          (unsigned)rd32(SCU_BASE + 0x10B0U),
          (unsigned)rd32(SCU_BASE + 0x10B4U),
          (unsigned)rd32(SCU_BASE + 0x10B8U),
          (unsigned)rd32(SCU_BASE + 0x10BCU),
          (unsigned)rd32(SCU_BASE + 0x10C0U),
          (unsigned)rd32(SCU_BASE + 0x20A8U),
          (unsigned)rd32(SCU_BASE + 0x20B0U),
          (unsigned)rd32(SCU_BASE + 0x20B4U));
    klogf(extra_fmt, (unsigned)extra_a, (unsigned)extra_b, (unsigned)extra_c);
}

static void audio_print_status(void) {
    struct audio_state st;
    audio_get_state(&st);
    klogf("[SHELL] audio dsp=%u(fw=%u,%uB) rev=%x id=%x ver=%x afe=%u route=%s mic=%s "
          "vol=%u%% mgain=%u%% mute=%u tone=%u tx=%u rx=%u loop=%u "
          "txf=%u rxf=%u und=%u peak=%u rms=%u irqs=%u cmd=%u(err=%u) fail=%u(%x,%x)\n",
          (unsigned)st.dsp_booted, (unsigned)st.fw_loaded, (unsigned)st.fw_bytes,
          (unsigned)st.chip_rev, (unsigned)st.dsp_id, (unsigned)st.dsp_ver,
          (unsigned)st.afe_active, audio_route_name(st.route), audio_mic_name(st.mic),
          (unsigned)st.volume, (unsigned)st.mic_gain, (unsigned)st.muted,
          (unsigned)st.tone_active, (unsigned)st.pcm_tx_active, (unsigned)st.pcm_rx_active,
          (unsigned)st.loopback, (unsigned)st.tx_frames, (unsigned)st.rx_frames,
          (unsigned)st.tx_underruns, (unsigned)st.mic_peak_q15, (unsigned)st.mic_rms_q15,
          (unsigned)st.dsp_irqs, (unsigned)st.cmd_count, (unsigned)st.cmd_errors,
          (unsigned)st.fail_stage, (unsigned)st.fail_detail, (unsigned)st.last_d2a_stat);
    if (st.fail_stage == 1U) {
        audio_print_scu_line(" dsp0=%x probe=%x (r=%x)\n",
                             rd32(SHELL_DSP_BASE), st.fail_ram_probe, 0U);
    }
}

static void audio_print_dbg(void) {
    struct audio_debug dbg;
    audio_get_debug(&dbg);
    audio_print_status();
    klogf("[SHELL] audio_hw dsp_ctrl=%x d2a=%x pcm_stat=%x/%x 10c0=%x 2100=%x 2104=%x "
          "pmu=%x/%x/%x/%x pcl9=%x\n",
          (unsigned)rd32(SHELL_DSP_BASE + 0x0000U),
          (unsigned)rd32(SHELL_DSP_BASE + 0x0018U),
          (unsigned)(rd32(SHELL_DSP_BASE + 0x2748U) >> 16),
          (unsigned)(rd32(SHELL_DSP_BASE + 0x274CU) & 0xFFFFU),
          (unsigned)rd32(SCU_BASE + 0x10C0U),
          (unsigned)rd32(SCU_BASE + 0x2100U),
          (unsigned)rd32(SCU_BASE + 0x2104U),
          (unsigned)rd32(PMU_AFE_BASE + 0x220U),
          (unsigned)rd32(PMU_AFE_BASE + 0x224U),
          (unsigned)rd32(PMU_AFE_BASE + 0x228U),
          (unsigned)rd32(PMU_AFE_BASE + 0x22CU),
          (unsigned)rd32(PCL_REG(9U)));
    klogf("[SHELL] audio_icu g=%u thr=%u m1=%x p36..41=%u/%u/%u/%u hits=%u/%u/%u/%u\n",
          (unsigned)icu_read_global(),
          (unsigned)icu_read_threshold(),
          (unsigned)icu_read_mask_reg(1U),
          (unsigned)icu_read_priority(36U), (unsigned)icu_read_priority(37U),
          (unsigned)icu_read_priority(40U), (unsigned)icu_read_priority(41U),
          (unsigned)icu_dbg_hits[36], (unsigned)icu_dbg_hits[37],
          (unsigned)icu_dbg_hits[40], (unsigned)icu_dbg_hits[41]);
    klogf("[SHELL] cmd20=%x,%x,%x,%x,%x,%x,%x,%x cmd23=%x,%x,%x,%x,%x,%x,%x,%x,%x\n",
          dbg.cmd20[0], dbg.cmd20[1], dbg.cmd20[2], dbg.cmd20[3],
          dbg.cmd20[4], dbg.cmd20[5], dbg.cmd20[6], dbg.cmd20[7],
          dbg.cmd23[0], dbg.cmd23[1], dbg.cmd23[2], dbg.cmd23[3], dbg.cmd23[4],
          dbg.cmd23[5], dbg.cmd23[6], dbg.cmd23[7], dbg.cmd23[8]);
    klogf("[SHELL] tdesc=%x,%x,%x,%x,%x,%x,%x,%x,%x,%x,%x\n",
          dbg.tdesc[0], dbg.tdesc[1], dbg.tdesc[2], dbg.tdesc[3],
          dbg.tdesc[4], dbg.tdesc[5], dbg.tdesc[6], dbg.tdesc[7],
          dbg.tdesc[8], dbg.tdesc[9], dbg.tdesc[10]);
    klogf("[SHELL] cmd24=%u cmd28=%x,%x,%x,%x cmd32=%x,%x,%x\n",
          (unsigned)dbg.dsp_audio_en,
          dbg.cmd28[0], dbg.cmd28[1], dbg.cmd28[6], dbg.cmd28[9],
          dbg.cmd32[0], dbg.cmd32[1], dbg.cmd32[2]);
    klogf("[SHELL] cmd34=%x,%x,%x,%x cmd35=%x,%x cmd58=%x,%x,%x,%x,%x,%x cmd59=%x,%x,%x\n",
          dbg.cmd34[0], dbg.cmd34[1], dbg.cmd34[2], dbg.cmd34[6],
          dbg.cmd35[0], dbg.cmd35[1],
          dbg.cmd58[0], dbg.cmd58[1], dbg.cmd58[2], dbg.cmd58[3], dbg.cmd58[4], dbg.cmd58[5],
          dbg.cmd59[0], dbg.cmd59[1], dbg.cmd59[2]);
    audio_print_scu_line(" psync=%x/%x/%x\n",
                         rd32(SHELL_PMU_SYNC_BASE + 0x00U),
                         rd32(SHELL_PMU_SYNC_BASE + 0x04U),
                         rd32(SHELL_PMU_SYNC_BASE + 0x08U));
    klogf("[SHELL] pcm_rx0=%x,%x,%x,%x pcm_tx0=%x,%x,%x,%x\n",
          (unsigned)(rd32(SHELL_DSP_BASE + 0x1BE4U) >> 16),
          (unsigned)(rd32(SHELL_DSP_BASE + 0x1BE8U) & 0xFFFFU),
          (unsigned)(rd32(SHELL_DSP_BASE + 0x1BE8U) >> 16),
          (unsigned)(rd32(SHELL_DSP_BASE + 0x1BECU) & 0xFFFFU),
          (unsigned)(rd32(SHELL_DSP_BASE + 0x2224U) >> 16),
          (unsigned)(rd32(SHELL_DSP_BASE + 0x2228U) & 0xFFFFU),
          (unsigned)(rd32(SHELL_DSP_BASE + 0x2228U) >> 16),
          (unsigned)(rd32(SHELL_DSP_BASE + 0x222CU) & 0xFFFFU));
}

int shell_cmd_audio(int argc, char *argv[]) {
    if (argc == 1 || (argc == 2 && str_eq(argv[1], "status"))) {
        audio_print_status();
        return 0;
    }
    if (argc == 2 && str_eq(argv[1], "dbg")) {
        audio_print_dbg();
        return 0;
    }
    if (argc == 2 && str_eq(argv[1], "diag")) {
        audio_print_status();
        audio_print_dbg();
        klogf("[SHELL] audio pcl9=%x pmu220=%x pmu224=%x scu10c0=%x scu10c4=%x scu20a8=%x\n",
              (unsigned)rd32(0xE4800044U), (unsigned)rd32(0xE4A00220U),
              (unsigned)rd32(0xE4A00224U), (unsigned)rd32(0xE49010C0U),
              (unsigned)rd32(0xE49010C4U), (unsigned)rd32(0xE49020A8U));
        return 0;
    }
    if (argc == 2 && str_eq(argv[1], "load")) {
        int rc = audio_init();
        klogf("[SHELL] audio init(embedded) rc=%d\n", rc);
        audio_print_status();
        return (rc == AUDIO_OK) ? 0 : -1;
    }
#if CATFISHOS_CONFIG_AUDIO_NAND
    if (argc == 3 && str_eq(argv[1], "load") && str_eq(argv[2], "nand")) {
        int rc = audio_init_nand();
        klogf("[SHELL] audio init(nand) rc=%d\n", rc);
        audio_print_status();
        return (rc == AUDIO_OK) ? 0 : -1;
    }
#endif
    if (argc == 3 && str_eq(argv[1], "route")) {
        enum audio_route r;
        if (str_eq(argv[2], "spk")) r = AUDIO_ROUTE_SPK;
        else if (str_eq(argv[2], "rcv")) r = AUDIO_ROUTE_RCV;
        else if (str_eq(argv[2], "hs")) r = AUDIO_ROUTE_HS;
        else if (str_eq(argv[2], "off")) r = AUDIO_ROUTE_NONE;
        else {
            klogf("[SHELL] err: route must be spk|rcv|hs|off\n");
            return -1;
        }
        int rc = audio_set_route(r);
        klogf("[SHELL] audio route=%s rc=%d\n", argv[2], rc);
        return (rc == AUDIO_OK) ? 0 : -1;
    }
    if (argc == 3 && str_eq(argv[1], "vol")) {
        uint32_t v = 0U;
        if (parse_u32_dec(argv[2], &v) != 0 || v > 100U) {
            klogf("[SHELL] err: vol must be 0..100\n");
            return -1;
        }
        int rc = audio_set_volume((uint8_t)v);
        klogf("[SHELL] audio vol=%u rc=%d\n", (unsigned)v, rc);
        return (rc == AUDIO_OK) ? 0 : -1;
    }
    if (argc == 3 && str_eq(argv[1], "mute")) {
        uint32_t m = 0U;
        if (parse_u32_dec(argv[2], &m) != 0 || m > 1U) {
            klogf("[SHELL] err: mute must be 0|1\n");
            return -1;
        }
        int rc = audio_set_mute((int)m);
        klogf("[SHELL] audio mute=%u rc=%d\n", (unsigned)m, rc);
        return (rc == AUDIO_OK) ? 0 : -1;
    }
    if (str_eq(argv[1], "beep") && argc >= 2 && argc <= 5) {
        uint32_t freq = 880U, ms = 250U, freq2 = 0U;
        if (argc >= 3 && (parse_u32_dec(argv[2], &freq) != 0 || freq < 50U || freq > 3900U)) {
            klogf("[SHELL] err: freq_hz must be 50..3900\n");
            return -1;
        }
        if (argc >= 4 && (parse_u32_dec(argv[3], &ms) != 0 || ms == 0U || ms > 5000U)) {
            klogf("[SHELL] err: ms must be 1..5000\n");
            return -1;
        }
        if (argc >= 5 && (parse_u32_dec(argv[4], &freq2) != 0 || freq2 < 50U || freq2 > 3900U)) {
            klogf("[SHELL] err: freq2_hz must be 50..3900\n");
            return -1;
        }
        int rc = audio_tone_start((uint16_t)freq, (uint16_t)freq2, (uint16_t)ms, 80U);
        klogf("[SHELL] audio beep %u+%uHz %ums rc=%d\n",
              (unsigned)freq, (unsigned)freq2, (unsigned)ms, rc);
        return (rc == AUDIO_OK) ? 0 : -1;
    }
    if (str_eq(argv[1], "chime") && (argc == 2 || argc == 3)) {
        enum audio_chime_id id = AUDIO_CHIME_BOOT;
        if (argc == 3) {
            if (str_eq(argv[2], "beep")) id = AUDIO_CHIME_BEEP;
            else if (str_eq(argv[2], "alert")) id = AUDIO_CHIME_ALERT;
            else if (!str_eq(argv[2], "boot")) {
                klogf("[SHELL] err: chime must be boot|beep|alert\n");
                return -1;
            }
        }
        int rc = audio_play_chime(id);
        klogf("[SHELL] audio chime rc=%d\n", rc);
        return (rc == AUDIO_OK) ? 0 : -1;
    }
    if (str_eq(argv[1], "mic")) {
        if (argc == 3 && str_eq(argv[2], "main")) {
            int rc = audio_pcm_rx_start(AUDIO_MIC_MAIN);
            klogf("[SHELL] audio mic main rc=%d\n", rc);
            return (rc == AUDIO_OK) ? 0 : -1;
        }
        if (argc == 3 && str_eq(argv[2], "aux")) {
            int rc = audio_pcm_rx_start(AUDIO_MIC_AUX);
            klogf("[SHELL] audio mic aux rc=%d\n", rc);
            return (rc == AUDIO_OK) ? 0 : -1;
        }
        if (argc == 3 && str_eq(argv[2], "off")) {
            int rc = audio_pcm_rx_stop();
            klogf("[SHELL] audio mic off rc=%d\n", rc);
            return (rc == AUDIO_OK) ? 0 : -1;
        }
        if (argc == 4 && str_eq(argv[2], "gain")) {
            uint32_t g = 0U;
            if (parse_u32_dec(argv[3], &g) != 0 || g > 100U) {
                klogf("[SHELL] err: mic gain must be 0..100\n");
                return -1;
            }
            int rc = audio_set_mic_gain((uint8_t)g);
            klogf("[SHELL] audio mgain=%u rc=%d\n", (unsigned)g, rc);
            return (rc == AUDIO_OK) ? 0 : -1;
        }
        klogf("[SHELL] err: usage: audio mic <main|aux|off|gain <0..100>>\n");
        return -1;
    }
    if (argc == 3 && str_eq(argv[1], "loop")) {
        uint32_t en = 0U;
        if (parse_u32_dec(argv[2], &en) != 0 || en > 1U) {
            klogf("[SHELL] err: loop must be 0|1\n");
            return -1;
        }
        int rc = audio_set_loopback((int)en);
        if (en != 0U) {
            struct audio_state st;
            audio_get_state(&st);
            klogf("[SHELL] audio loop=%u mic=%s rc=%d\n",
                  (unsigned)en, audio_mic_name(st.mic), rc);
        } else {
            klogf("[SHELL] audio loop=%u rc=%d\n", (unsigned)en, rc);
        }
        return (rc == AUDIO_OK) ? 0 : -1;
    }
    if (str_eq(argv[1], "cmd") && argc >= 3 && argc <= (int)SHELL_MAX_TOKENS) {
        uint32_t cmd_id = 0U;
        if (parse_u32_dec(argv[2], &cmd_id) != 0 || cmd_id > 0xFFFFU) {
            klogf("[SHELL] err: cmd id must be 0..65535\n");
            return -1;
        }
        uint16_t args[SHELL_MAX_TOKENS - 3U];
        uint32_t n = (uint32_t)(argc - 3);
        for (uint32_t i = 0U; i < n; i++) {
            uint32_t w = 0U;
            if (parse_u32_hex(argv[3U + i], &w) != 0 || w > 0xFFFFU) {
                klogf("[SHELL] err: word arg must be 0..ffff hex\n");
                return -1;
            }
            args[i] = (uint16_t)w;
        }
        int rc = audio_dsp_raw_cmd((uint16_t)cmd_id, (n > 0U) ? args : NULL, n);
        klogf("[SHELL] audio cmd %u n=%u rc=%d\n",
              (unsigned)cmd_id, (unsigned)n, rc);
        return (rc == AUDIO_OK) ? 0 : -1;
    }
    if (argc == 2 && str_eq(argv[1], "stop")) {
        audio_stop_all();
        klogf("[SHELL] audio stopped\n");
        return 0;
    }
    klogf("[SHELL] err: usage: audio [status|dbg|load|route|vol|mute|beep|chime|mic|loop|cmd|stop]\n");
    return -1;
}
#endif /* CATFISHOS_CONFIG_AUDIO */

#if CATFISHOS_CONFIG_FMR
int shell_cmd_fmr(int argc, char *argv[]) {
    if (argc == 2 && str_eq(argv[1], "on")) {
        int rc = fmr_set_power(1);
        klogf("[SHELL] fmr on rc=%d\n", rc);
        return (rc == FMR_OK) ? 0 : -1;
    }
    if (argc == 2 && str_eq(argv[1], "off")) {
        int rc = fmr_set_power(0);
        klogf("[SHELL] fmr off rc=%d\n", rc);
        return (rc == FMR_OK) ? 0 : -1;
    }
    if (argc == 2 && str_eq(argv[1], "rssi")) {
        int r = fmr_read_rssi();
        klogf("[SHELL] fmr rssi=%d\n", r);
        return 0;
    }
    if (argc == 3 && str_eq(argv[1], "freq")) {
        uint32_t f = 0U;
        if (parse_u32_dec(argv[2], &f) != 0 || fmr_set_freq(f) != FMR_OK) {
            klogf("[SHELL] err: freq 8750..10800 (EU) or 7600..9000 (JP)\n");
            return -1;
        }
        klogf("[SHELL] fmr freq=%u rssi=%d\n", (unsigned)f, fmr_read_rssi());
        return 0;
    }
    if (argc == 3 && str_eq(argv[1], "mute")) {
        uint32_t m = 0U;
        if (parse_u32_dec(argv[2], &m) != 0 || m > 1U) {
            klogf("[SHELL] err: mute 0|1\n");
            return -1;
        }
        (void)fmr_set_mute((int)m);
        klogf("[SHELL] fmr mute=%u\n", (unsigned)m);
        return 0;
    }
    if (argc == 3 && str_eq(argv[1], "spk")) {
        uint32_t s = 0U;
        if (parse_u32_dec(argv[2], &s) != 0 || s > 1U) {
            klogf("[SHELL] err: spk 0|1\n");
            return -1;
        }
        (void)fmr_set_speaker((int)s);
        klogf("[SHELL] fmr spk=%u\n", (unsigned)s);
        return 0;
    }
    if (argc == 3 && str_eq(argv[1], "vol")) {
        uint32_t v = 0U;
        if (parse_u32_dec(argv[2], &v) != 0 || v > 100U) {
            klogf("[SHELL] err: vol 0..100\n");
            return -1;
        }
        (void)fmr_set_volume((uint8_t)v);
        klogf("[SHELL] fmr vol=%u\n", (unsigned)v);
        return 0;
    }
    if (argc == 2 && !str_eq(argv[1], "probe")) {
        klogf("[SHELL] err: usage: fmr [probe|on|off|freq <10k>|mute <0|1>|spk <0|1>|vol <0..100>|rssi]\n");
        return -1;
    }
    if (argc > 2) {
        klogf("[SHELL] err: usage: fmr [probe|on|off|freq <10k>|mute <0|1>|spk <0|1>|vol <0..100>|rssi]\n");
        return -1;
    }
    struct fmr_state st;
    if (argc == 2) {
        fmr_probe(&st);
    } else {
        fmr_get_state(&st);
    }
    klogf("[SHELL] fmr base=%x present=%u fw=%x/%x cap=%u/%u vco=%u rc=%x side=%u emi=%u/%u w4=%u "
          "rssi=%u 2ee8=%x 2f4a=%x(%d/%d) q=%x/%x/%x 2eee=%x 2ed4=%x 2ec0=%x 2fb8=%x freq=%u pwr=%u\n",
          (unsigned)FMR_BASE,
          (unsigned)st.hw_present,
          (unsigned)st.fw_wr0,
          (unsigned)st.fw_rd0,
          (unsigned)st.cap1,
          (unsigned)st.cap2,
          (unsigned)st.vco_cnt,
          (unsigned)st.rc_cal,
          (unsigned)st.lo_side,
          (unsigned)st.emi_2c,
          (unsigned)st.dcdc_24c,
          (unsigned)st.f9f0_w4,
          (unsigned)st.rssi,
          (unsigned)st.raw_2ee8,
          (unsigned)st.raw_2f4a,
          (int)st.rssi_dbuv,
          (int)st.noise,
          (unsigned)st.raw_2f44,
          (unsigned)st.raw_2f46,
          (unsigned)st.raw_2f48,
          (unsigned)st.raw_rssi,
          (unsigned)st.raw_2ed4,
          (unsigned)st.raw_2ec0,
          (unsigned)st.raw_2fb8,
          (unsigned)st.freq_10khz,
          (unsigned)st.powered);
    return 0;
}
#endif /* CATFISHOS_CONFIG_FMR */
