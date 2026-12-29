/*
 * shell_gsm.c - Shell commands for RX-only GSMTU / TeakLite modem probing.
 */
#include "shell_priv.h"

#if CATFISHOS_CONFIG_GSM_RX

#if CATFISHOS_CONFIG_AUDIO
#include "audio.h"
#endif
#include "delay.h"
#include "gsm_rx.h"
#include "icu.h"
#include "mmio.h"
#include "time.h"

#define GSM_DSP_RSSI_RING   (GSM_DSP_BASE + 0x1158U) /* idx + 8 x u16, 0x8000=empty */
#define GSM_DSP_FB_FLAG     (GSM_DSP_BASE + 0x10B2U) /* 0xFFFF = cleared */

static uint32_t s_icu_snap[128];

static void gsm_snap_icu(void) {
    for (uint32_t i = 0U; i < 128U; i++) {
        s_icu_snap[i] = icu_dbg_hits[i];
    }
}

static void gsm_log_icu_diff(void) {
    uint32_t n = 0U;
    for (uint32_t i = 0U; i < 128U; i++) {
        uint32_t cur = icu_dbg_hits[i];
        if (cur != s_icu_snap[i]) {
            klogf("[GSM] ICU[%u]: +%u\n", (unsigned)i, (unsigned)(cur - s_icu_snap[i]));
            if (++n >= 8U) {
                break;
            }
        }
    }
}

static void gsm_init_rssi_ring(void) {
    /* Stock sub_405B0D8C / sub_405AF970: idx=0, 8 entries = 0x8000 sentinel. */
    wr16(GSM_DSP_RSSI_RING, 0U);
    for (uint32_t i = 0U; i < 8U; i++) {
        wr16(GSM_DSP_RSSI_RING + 2U + i * 2U, 0x8000U);
    }
    wr16(GSM_DSP_FB_FLAG, 0xFFFFU);
}

static void gsm_log_rssi_ring(void) {
    uint16_t idx = rd16(GSM_DSP_RSSI_RING);
    klogf("[GSM] rssi_ring idx=%u:", (unsigned)idx);
    for (uint32_t i = 0U; i < 8U; i++) {
        klogf(" 0x%x", (unsigned)rd16(GSM_DSP_RSSI_RING + 2U + i * 2U));
    }
    klogf("\n");
}

static void gsm_log_state(const struct gsm_rx_state *st, int rc) {
    klogf("[GSM] rc=%d id=0x%x clc=0x%x init=%u tbl=%u per=%u qb=%u irq=0x%x\n",
          rc, (unsigned)st->mod_id, (unsigned)st->clc,
          (unsigned)st->initialized, (unsigned)st->has_tables,
          (unsigned)st->period, (unsigned)st->qb_cnt, (unsigned)st->irq_stat);
    klogf("[GSM] band=%u arfcn=%u gain=%u(0x%x) afc=%u dsp_sig=0x%x d2a=0x%x rf_w=%u rf_to=%u dsp_c=%u\n",
          (unsigned)st->band, (unsigned)st->arfcn,
          (unsigned)st->gain_idx, (unsigned)st->gain_reg,
          (unsigned)st->afc_dac, (unsigned)st->dsp_boot_sig,
          (unsigned)st->dsp_d2a, (unsigned)st->rf_writes,
          (unsigned)st->rf_timeouts, (unsigned)st->dsp_cmds);
}

static uint16_t s_dsp_snap[256]; /* 0xE3301000..0xE33011FF */

static void gsm_snap_dsp(void) {
    for (uint32_t i = 0U; i < 256U; i++) {
        s_dsp_snap[i] = rd16(GSM_DSP_BASE + 0x1000U + i * 2U);
    }
}

static void gsm_log_dsp_diff(void) {
    uint32_t chg = 0U;
    for (uint32_t i = 0U; i < 256U; i++) {
        uint16_t v = rd16(GSM_DSP_BASE + 0x1000U + i * 2U);
        if (v != s_dsp_snap[i]) {
            klogf("[GSM] DIFF D+0x%x: 0x%x -> 0x%x\n",
                  (unsigned)(0x1000U + i * 2U),
                  (unsigned)s_dsp_snap[i], (unsigned)v);
            if (++chg >= 24U) {
                klogf("[GSM] (diff truncated at 24)\n");
                break;
            }
        }
    }
    if (chg == 0U) {
        klogf("[GSM] DIFF D+0x1000..11FE: none\n");
    }
}

static uint32_t gsm_read_irq_stat(void) {
    return rd32(GSMTU_BASE + GSMTU_IRQ_STAT);
}

static int gsm_lpeek8(uint16_t xaddr, uint16_t out[8]) {
    wr16(GSM_DSP_BASE + 0x1610U, 0U);
    int rc = gsm_rx_dsp_send_modem_cmd(93U, &xaddr, 1U);
    if (rc != GSM_RX_OK) {
        return rc;
    }
    for (uint32_t i = 0U; i < 2000U; i++) {
        if (rd16(GSM_DSP_BASE + 0x1610U) == 0xCAFEU) {
            for (uint32_t j = 0U; j < 8U; j++) {
                out[j] = rd16(GSM_DSP_BASE + 0x1600U + j * 2U);
            }
            return 0;
        }
        platform_udelay(5U);
    }
    return -4;
}

static uint16_t s_iq_buf[960]; /* Up to 480 complex I/Q pairs (0xE200..0xE5BF) */
static uint16_t s_bcch_buf[6][544]; /* 272 pairs = 0xE200..0xE41F (valid 0x21C DSP buf) */
static uint16_t s_bcch_fn[6];

struct gsm_iq_stats {
    int32_t  dc_i;
    int32_t  dc_q;
    uint32_t ac_pwr;
    int32_t  re;
    int32_t  im;
    uint16_t fn;
    uint16_t d059;
};

static uint16_t s_rx_ton = 200U;

static int gsm_capture_iq_atomic(uint16_t base, uint32_t npairs, int wait_frame,
                                 int keep_frozen, struct gsm_iq_stats *st) {
    if (wait_frame) {
        uint16_t fn0 = rd16(GSM_DSP_BASE + 0x1004U);
        uint32_t slo = ((uint32_t)s_rx_ton + 3200U) % 10000U;
        uint32_t shi = ((uint32_t)s_rx_ton + 6500U) % 10000U;
        uint32_t t0 = uptime_ms();
        for (uint32_t i = 0U; i < 4000U; i++) {
            uint16_t fn1 = rd16(GSM_DSP_BASE + 0x1004U);
            uint32_t qb = gsm_rx_read_qb();
            int idle = (slo < shi) ? (qb >= slo && qb < shi) : (qb >= slo || qb < shi);
            if (fn1 != fn0 && idle) {
                break;
            }
            if ((uptime_ms() - t0) >= 15U) {
                break;
            }
            platform_udelay(20U);
        }
    }
    uint32_t r44 = rd32(GSMTU_BASE + GSMTU_REG_44);
    wr32(GSMTU_BASE + GSMTU_REG_44, r44 & ~GSMTU_SLOT0_MASK);
    int ok = 1;
    uint32_t nwords = npairs * 2U;
    for (uint32_t off = 0U; off < nwords; off += 8U) {
        if (gsm_lpeek8((uint16_t)(base + off), &s_iq_buf[off]) != 0) {
            ok = 0;
            break;
        }
    }
    if (!keep_frozen || !ok) {
        wr32(GSMTU_BASE + GSMTU_REG_44, r44);
    }
    if (!ok) {
        return -1;
    }
    int32_t sum_i = 0, sum_q = 0;
    for (uint32_t i = 0U; i < npairs; i++) {
        sum_i += (int32_t)(int16_t)s_iq_buf[i * 2U];
        sum_q += (int32_t)(int16_t)s_iq_buf[i * 2U + 1U];
    }
    int32_t dc_i = sum_i / (int32_t)npairs;
    int32_t dc_q = sum_q / (int32_t)npairs;
    uint32_t pwr = 0U;
    int32_t re = 0, im = 0;
    for (uint32_t i = 0U; i < npairs; i++) {
        int32_t ci = (int32_t)(int16_t)s_iq_buf[i * 2U] - dc_i;
        int32_t cq = (int32_t)(int16_t)s_iq_buf[i * 2U + 1U] - dc_q;
        pwr += (uint32_t)(ci * ci + cq * cq);
        if (i > 0U) {
            int32_t pi = (int32_t)(int16_t)s_iq_buf[(i - 1U) * 2U] - dc_i;
            int32_t pq = (int32_t)(int16_t)s_iq_buf[(i - 1U) * 2U + 1U] - dc_q;
            re += pi * ci + pq * cq;
            im += pi * cq - pq * ci;
        }
    }
    st->dc_i = dc_i;
    st->dc_q = dc_q;
    st->ac_pwr = pwr / npairs;
    st->re = re;
    st->im = im;
    st->fn = rd16(GSM_DSP_BASE + 0x1004U);
    st->d059 = rd16(GSM_DSP_FB_FLAG);
    return 0;
}

static void gsm_dump_iq_raw(uint16_t base, uint32_t npairs) {
    uint32_t nwords = npairs * 2U;
    for (uint32_t off = 0U; off < nwords; off += 8U) {
        klogf("[IQ] %x:%x,%x,%x,%x,%x,%x,%x,%x\n",
              (unsigned)(base + off),
              (unsigned)s_iq_buf[off + 0U], (unsigned)s_iq_buf[off + 1U],
              (unsigned)s_iq_buf[off + 2U], (unsigned)s_iq_buf[off + 3U],
              (unsigned)s_iq_buf[off + 4U], (unsigned)s_iq_buf[off + 5U],
              (unsigned)s_iq_buf[off + 6U], (unsigned)s_iq_buf[off + 7U]);
    }
}

static void gsm_dump_regs(void) {
    static const uint16_t offs[] = {
        0x0000U, 0x0008U, 0x0010U, 0x0014U, 0x001CU, 0x0020U, 0x0024U,
        0x0028U, 0x0034U, 0x0040U, 0x0044U, 0x005CU, 0x0068U, 0x006CU,
        0x0070U, 0x0074U, 0x00E0U, 0x00E4U, 0x00F0U,
        0x0C10U, 0x0C14U, 0x0C70U, 0x0C74U,
        0x0D38U, 0x0D3CU, 0x0D40U, 0x0D48U, 0x0D4CU,
        0x0E68U, 0x0E6CU, 0x0E74U, 0x0E78U
    };
    for (uint32_t i = 0U; i < (uint32_t)(sizeof(offs) / sizeof(offs[0])); i++) {
        klogf("[GSM] +0x%x = 0x%x\n",
              (unsigned)offs[i], (unsigned)rd32(GSMTU_BASE + offs[i]));
    }
}

int shell_cmd_gsm(int argc, char *argv[]) {
    if (argc < 2 || str_eq(argv[1], "probe")) {
        struct gsm_rx_state st;
        int rc = gsm_rx_probe(&st);
        gsm_log_state(&st, rc);
        return 0;
    }

    if (str_eq(argv[1], "calc")) {
        uint32_t arfcn = 0U;
        if (argc < 3 || parse_u32_dec(argv[2], &arfcn) != 0) {
            klogf("[GSM] usage: gsm calc <arfcn>\n");
            return -1;
        }
        struct gsm_pll_cfg cfg;
        int rc = gsm_rx_calc_pll(arfcn, &cfg);
        if (rc != GSM_RX_OK) {
            klogf("[GSM] invalid arfcn=%u rc=%d\n", (unsigned)arfcn, rc);
            return -1;
        }
        klogf("[GSM] arfcn=%u band=%u f=%u00kHz q=%u frac=0x%x c10=0x%x d48=0x%x e68=0x%x e74=0x%x\n",
              (unsigned)arfcn, (unsigned)cfg.band, (unsigned)cfg.freq_100khz,
              (unsigned)cfg.int_part, (unsigned)cfg.frac_23,
              (unsigned)cfg.reg_c10, (unsigned)cfg.reg_d48,
              (unsigned)cfg.reg_e68, (unsigned)cfg.reg_e74);
        return 0;
    }

    if (str_eq(argv[1], "init")) {
        int rc = gsm_rx_init();
        struct gsm_rx_state st;
        gsm_rx_get_state(&st);
        gsm_log_state(&st, rc);
        return (rc == GSM_RX_OK) ? 0 : -1;
    }

    if (str_eq(argv[1], "tune")) {
        uint32_t arfcn = 0U;
        uint32_t neg_dbm = 70U;
        if (argc < 3 || parse_u32_dec(argv[2], &arfcn) != 0) {
            klogf("[GSM] usage: gsm tune <arfcn> [neg_dbm]\n");
            return -1;
        }
        if (argc >= 4 && parse_u32_dec(argv[3], &neg_dbm) != 0) {
            klogf("[GSM] invalid neg_dbm\n");
            return -1;
        }
        struct gsm_pll_cfg cfg;
        int rc = gsm_rx_tune_arfcn(arfcn, neg_dbm, &cfg);
        if (rc != GSM_RX_OK) {
            klogf("[GSM] tune failed rc=%d\n", rc);
            return -1;
        }
        klogf("[GSM] tuned rx arfcn=%u band=%u f=%u00kHz q=%u frac=0x%x neg_dbm=%u\n",
              (unsigned)arfcn, (unsigned)cfg.band, (unsigned)cfg.freq_100khz,
              (unsigned)cfg.int_part, (unsigned)cfg.frac_23, (unsigned)neg_dbm);
        return 0;
    }

    if (str_eq(argv[1], "afc")) {
        uint32_t dac = 0U;
        if (argc < 3 || parse_u32_dec(argv[2], &dac) != 0 || dac > 8191U) {
            klogf("[GSM] usage: gsm afc <0..8191>\n");
            return -1;
        }
        int rc = gsm_rx_set_afc((uint16_t)dac, 0U);
        klogf("[GSM] afc=%u rc=%d\n", (unsigned)dac, rc);
        return (rc == GSM_RX_OK) ? 0 : -1;
    }

    if (str_eq(argv[1], "qb")) {
        uint32_t ms = 0U;
        if (argc >= 3 && parse_u32_dec(argv[2], &ms) != 0) {
            klogf("[GSM] usage: gsm qb [ms]\n");
            return -1;
        }
        uint32_t q0 = gsm_rx_read_qb();
        if (ms > 0U) {
            if (ms > 1000U) {
                ms = 1000U;
            }
            msleep(ms);
            uint32_t q1 = gsm_rx_read_qb();
            klogf("[GSM] qb %u -> %u (%ums) irq=0x%x r44=0x%x r5c=0x%x\n",
                  (unsigned)q0, (unsigned)q1, (unsigned)ms,
                  (unsigned)rd32(GSMTU_BASE + GSMTU_IRQ_STAT),
                  (unsigned)rd32(GSMTU_BASE + GSMTU_REG_44),
                  (unsigned)rd32(GSMTU_BASE + GSMTU_IRQ_MASK));
        } else {
            klogf("[GSM] qb=%u irq=0x%x r44=0x%x r5c=0x%x\n",
                  (unsigned)q0, (unsigned)rd32(GSMTU_BASE + GSMTU_IRQ_STAT),
                  (unsigned)rd32(GSMTU_BASE + GSMTU_REG_44),
                  (unsigned)rd32(GSMTU_BASE + GSMTU_IRQ_MASK));
        }
        return 0;
    }

    if (str_eq(argv[1], "r44")) {
        uint32_t val = 0x00100001U;
        if (argc >= 3 && parse_u32_hex(argv[2], &val) != 0) {
            klogf("[GSM] usage: gsm r44 [hex_val]\n");
            return -1;
        }
        wr32(GSMTU_BASE + GSMTU_REG_44, val);
        uint32_t q0 = gsm_rx_read_qb();
        msleep(20U);
        uint32_t q1 = gsm_rx_read_qb();
        klogf("[GSM] r44=0x%x->0x%x r40=0x%x qb %u -> %u irq=0x%x\n",
              (unsigned)val, (unsigned)rd32(GSMTU_BASE + GSMTU_REG_44),
              (unsigned)rd32(GSMTU_BASE + GSMTU_IRQ_CTL_40),
              (unsigned)q0, (unsigned)q1,
              (unsigned)rd32(GSMTU_BASE + GSMTU_IRQ_STAT));
        return 0;
    }

    if (str_eq(argv[1], "scu")) {
        static const uint16_t offs[] = {
            0x0018U, 0x0030U, 0x0034U,
            0x10A0U, 0x10ACU, 0x10B0U, 0x10B4U, 0x10B8U, 0x10BCU, 0x10C0U, 0x10C4U,
            0x20A8U, 0x20B0U, 0x20B4U
        };
        for (uint32_t i = 0U; i < (uint32_t)(sizeof(offs) / sizeof(offs[0])); i++) {
            klogf("[GSM] SCU+0x%x = 0x%x\n",
                  (unsigned)offs[i], (unsigned)rd32(0xE4900000U + offs[i]));
        }
        return 0;
    }

    if (str_eq(argv[1], "dsp")) {
        klogf("[GSM] dsp sig=0x%x d2a=0x%x rx118c=0x%x\n",
              (unsigned)rd16(GSM_DSP_BOOT_SIG),
              (unsigned)rd32(GSM_DSP_D2A_STAT),
              (unsigned)rd16(GSM_DSP_BASE + 0x118EU));
        for (uint32_t i = 0U; i < 4U; i++) {
            uint32_t base = GSM_DSP_BASE + 0x10E0U + i * 30U;
            klogf("[GSM] m%u@0x%x: 0x%x 0x%x 0x%x 0x%x\n",
                  (unsigned)i, (unsigned)base,
                  (unsigned)rd16(base + 0U), (unsigned)rd16(base + 2U),
                  (unsigned)rd16(base + 4U), (unsigned)rd16(base + 6U));
        }
        return 0;
    }

    if (str_eq(argv[1], "lboot")) {
#if CATFISHOS_CONFIG_AUDIO
        int rc = audio_init_xpeek();
        klogf("[GSM] lboot(v3+cmd93) rc=%d sig=0x%x\n",
              rc, (unsigned)rd16(GSM_DSP_BOOT_SIG));
        return (rc == 0) ? 0 : -1;
#else
        klogf("[GSM] lboot unavailable (CONFIG_AUDIO=0)\n");
        return -1;
#endif
    }

    if (str_eq(argv[1], "lpeek")) {
        uint32_t xaddr = 0U;
        uint16_t buf[8];
        if (argc < 3 || parse_u32_hex(argv[2], &xaddr) != 0 || xaddr > 0xFFFFU) {
            klogf("[GSM] usage: gsm lpeek <hex_xaddr>\n");
            return -1;
        }
        int rc = gsm_lpeek8((uint16_t)xaddr, buf);
        klogf("[GSM] lpeek X:0x%x rc=%d s0=0x%x d2a=0x%x\n",
              (unsigned)xaddr, rc,
              (unsigned)rd16(GSM_DSP_SLOT0_BASE),
              (unsigned)gsm_rx_dsp_read_d2a());
        if (rc == 0) {
            for (uint32_t i = 0U; i < 8U; i++) {
                klogf("[GSM] X:0x%x = 0x%x\n",
                      (unsigned)(xaddr + i), (unsigned)buf[i]);
            }
            return 0;
        }
        return -1;
    }

    if (str_eq(argv[1], "iq")) {
        /* Atomically freeze & capture complex I/Q pairs from X:0xE200. */
        uint32_t npairs = 64U;
        uint32_t base = 0xE200U;
        int raw = 0;
        if (argc >= 3 && (parse_u32_dec(argv[2], &npairs) != 0 || npairs < 8U || npairs > 480U)) {
            klogf("[GSM] usage: gsm iq [8..480] [hex_xbase] [raw]\n");
            return -1;
        }
        npairs &= ~3U;
        if (argc >= 4 && parse_u32_hex(argv[3], &base) != 0) {
            klogf("[GSM] bad hex_xbase\n");
            return -1;
        }
        if (argc >= 5 && str_eq(argv[4], "raw")) {
            raw = 1;
        }
        struct gsm_iq_stats st;
        if (gsm_capture_iq_atomic((uint16_t)base, npairs, 1, 0, &st) != 0) {
            klogf("[GSM] iq read err\n");
            return -1;
        }
        if (raw) {
            gsm_dump_iq_raw((uint16_t)base, npairs);
        } else {
            for (uint32_t i = 0U; i < 8U; i++) {
                klogf("[GSM] iq[%u] I=%d Q=%d\n", (unsigned)i,
                      (int)(int16_t)s_iq_buf[i * 2U],
                      (int)(int16_t)s_iq_buf[i * 2U + 1U]);
            }
        }
        klogf("[GSM] iq base=0x%x n=%u fn=%u dc=(%d,%d) ac=%u re=%d im=%d d059=0x%x\n",
              (unsigned)base, (unsigned)npairs, (unsigned)st.fn,
              (int)st.dc_i, (int)st.dc_q, (unsigned)st.ac_pwr,
              (int)st.re, (int)st.im, (unsigned)st.d059);
        return 0;
    }

    if (str_eq(argv[1], "fcch")) {
        uint32_t nframes = 25U;
        int dump_on_hit = 0;
        if (argc >= 3 && (parse_u32_dec(argv[2], &nframes) != 0 || nframes == 0U || nframes > 60U)) {
            klogf("[GSM] usage: gsm fcch [1..60] [cap]\n");
            return -1;
        }
        if (argc >= 4 && str_eq(argv[3], "cap")) {
            dump_on_hit = 1;
        }
        uint32_t r44_orig = rd32(GSMTU_BASE + GSMTU_REG_44) | GSMTU_SLOT0_MASK;
        for (uint32_t f = 0U; f < nframes; f++) {
            struct gsm_iq_stats st;
            /* Probe 0xE300 (n=128..255), strictly inside the active burst body. */
            if (gsm_capture_iq_atomic(0xE300U, 128U, 1, dump_on_hit, &st) != 0) {
                wr32(GSMTU_BASE + GSMTU_REG_44, r44_orig);
                klogf("[GSM] fcch err f=%u\n", (unsigned)f);
                return -1;
            }
            int32_t abs_re = (st.re >= 0) ? st.re : -st.re;
            int is_hit = (st.ac_pwr > 100U && st.im > 0 && (st.im * 4 >= abs_re * 5));
            klogf("[FCCH] f=%u fn=%u dc=(%d,%d) ac=%u re=%d im=%d d059=0x%x%s\n",
                  (unsigned)f, (unsigned)st.fn, (int)st.dc_i, (int)st.dc_q,
                  (unsigned)st.ac_pwr, (int)st.re, (int)st.im,
                  (unsigned)st.d059, is_hit ? " *HIT*" : "");
            if (dump_on_hit && is_hit) {
                struct gsm_iq_stats full;
                if (gsm_capture_iq_atomic(0xE200U, 448U, 0, 1, &full) == 0) {
                    wr32(GSMTU_BASE + GSMTU_REG_44, r44_orig);
                    gsm_dump_iq_raw(0xE200U, 448U);
                    klogf("[GSM] fcch_cap fn=%u ac=%u re=%d im=%d\n",
                          (unsigned)full.fn, (unsigned)full.ac_pwr,
                          (int)full.re, (int)full.im);
                } else {
                    wr32(GSMTU_BASE + GSMTU_REG_44, r44_orig);
                }
                return 0;
            }
            if (dump_on_hit) {
                wr32(GSMTU_BASE + GSMTU_REG_44, r44_orig);
            }
        }
        return 0;
    }

    if (str_eq(argv[1], "bcch")) {
        /* 'gsm bcch' locks onto FCCH after the 11-frame gap (FN%51==0) and
         * captures FCCH + SCH + 4 BCCH bursts (272 pairs each = 0xE200..0xE41F).
         * 'gsm bcch <0..5|all>' prints raw IQ for captured bursts. */
        if (argc >= 3) {
            uint32_t lo = 0U, hi = 6U;
            if (!str_eq(argv[2], "all")) {
                uint32_t idx = 0U;
                if (parse_u32_dec(argv[2], &idx) != 0 || idx >= 6U) {
                    klogf("[GSM] usage: gsm bcch [0..5|all]\n");
                    return -1;
                }
                lo = idx;
                hi = idx + 1U;
            }
            for (uint32_t idx = lo; idx < hi; idx++) {
                for (uint32_t off = 0U; off < 544U; off += 8U) {
                    klogf("[B%u] %x:%x,%x,%x,%x,%x,%x,%x,%x\n",
                          (unsigned)idx, (unsigned)(0xE200U + off),
                          (unsigned)s_bcch_buf[idx][off + 0U], (unsigned)s_bcch_buf[idx][off + 1U],
                          (unsigned)s_bcch_buf[idx][off + 2U], (unsigned)s_bcch_buf[idx][off + 3U],
                          (unsigned)s_bcch_buf[idx][off + 4U], (unsigned)s_bcch_buf[idx][off + 5U],
                          (unsigned)s_bcch_buf[idx][off + 6U], (unsigned)s_bcch_buf[idx][off + 7U]);
                }
                klogf("[GSM] b%u fn=%u done\n", (unsigned)idx, (unsigned)s_bcch_fn[idx]);
            }
            return 0;
        }
        static const uint16_t k_tons[4] = { 200U, 2700U, 5200U, 7700U };
        static struct gsm_iq_stats s_bcch_st[6];
        uint32_t r44_orig = rd32(GSMTU_BASE + GSMTU_REG_44) | GSMTU_SLOT0_MASK;
        int found = 0;
        uint16_t hit_ton = 200U;
        for (uint32_t p = 0U; p < 4U && !found; p++) {
            uint16_t ton = k_tons[p];
            s_rx_ton = ton;
            (void)gsm_rx_arm_rx_window(ton, 3000U);
            wr32(GSMTU_BASE + GSMTU_REG_44, r44_orig);
            struct gsm_iq_stats best_st = {0};
            for (uint32_t f = 0U; f < 16U; f++) {
                struct gsm_iq_stats st;
                if (gsm_capture_iq_atomic(0xE300U, 128U, 1, 0, &st) != 0) {
                    wr32(GSMTU_BASE + GSMTU_REG_44, r44_orig);
                    klogf("[GSM] bcch scan err ton=%u f=%u\n", (unsigned)ton, (unsigned)f);
                    return -1;
                }
                if (f == 0U || st.im > best_st.im) {
                    best_st = st;
                }
                int32_t abs_re = (st.re >= 0) ? st.re : -st.re;
                if (st.ac_pwr > 40U && st.im > 0 && (st.im * 4 >= abs_re * 5)) {
                    hit_ton = ton;
                    found = 1;
                    break;
                }
            }
            if (!found) {
                klogf("[BCCH] ton=%u miss (best fn=%u ac=%u re=%d im=%d)\n",
                      (unsigned)ton, (unsigned)best_st.fn, (unsigned)best_st.ac_pwr,
                      (int)best_st.re, (int)best_st.im);
            }
        }
        if (!found) {
            klogf("[GSM] bcch: no FCCH across 4x16 frames\n");
            return -1;
        }
        /* Wait for the unique 11-frame FCCH gap (FN%51: 40 -> 0) so b=2..5
         * are guaranteed to be BCCH (SI1..SI4) rather than CCCH/PCH. */
        int32_t last_hit = -1;
        uint32_t gap = 0U;
        int locked_b0 = 0;
        for (uint32_t f = 0U; f < 70U; f++) {
            struct gsm_iq_stats st;
            if (gsm_capture_iq_atomic(0xE300U, 128U, 1, 1, &st) != 0) {
                wr32(GSMTU_BASE + GSMTU_REG_44, r44_orig);
                klogf("[GSM] bcch sync err f=%u\n", (unsigned)f);
                return -1;
            }
            int32_t abs_re = (st.re >= 0) ? st.re : -st.re;
            int is_fcch = (st.ac_pwr > 40U && st.im > 0 && (st.im * 4 >= abs_re * 5));
            if (is_fcch && (last_hit < 0 || (int32_t)f - last_hit >= 5)) {
                if (last_hit >= 0) {
                    gap = f - (uint32_t)last_hit;
                    klogf("[BCCH] fcch f=%u fn=%u gap=%u\n",
                          (unsigned)f, (unsigned)st.fn, (unsigned)gap);
                }
                last_hit = (int32_t)f;
                if (gap == 11U) {
                    struct gsm_iq_stats full;
                    if (gsm_capture_iq_atomic(0xE200U, 272U, 0, 1, &full) != 0) {
                        wr32(GSMTU_BASE + GSMTU_REG_44, r44_orig);
                        return -1;
                    }
                    wr32(GSMTU_BASE + GSMTU_REG_44, r44_orig);
                    for (uint32_t j = 0U; j < 544U; j++) {
                        s_bcch_buf[0][j] = s_iq_buf[j];
                    }
                    s_bcch_fn[0] = full.fn;
                    s_bcch_st[0] = full;
                    locked_b0 = 1;
                    break;
                }
            }
            wr32(GSMTU_BASE + GSMTU_REG_44, r44_orig);
        }
        if (!locked_b0) {
            klogf("[GSM] bcch: no gap=11 FCCH seen (last_gap=%u)\n", (unsigned)gap);
            return -1;
        }
        klogf("[BCCH] LOCKED FN%%51==0 at ton=%u fn=%u gap=%u\n",
              (unsigned)hit_ton, (unsigned)s_bcch_fn[0], (unsigned)gap);
        for (uint32_t b = 1U; b < 6U; b++) {
            struct gsm_iq_stats full;
            int dup = 0;
            for (uint32_t tries = 0U; tries < 2U; tries++) {
                if (gsm_capture_iq_atomic(0xE200U, 272U, 1, 0, &full) != 0) {
                    wr32(GSMTU_BASE + GSMTU_REG_44, r44_orig);
                    klogf("[GSM] bcch err b=%u\n", (unsigned)b);
                    return -1;
                }
                dup = 1;
                for (uint32_t j = 0U; j < 64U; j++) {
                    if (s_iq_buf[j] != s_bcch_buf[b - 1U][j]) {
                        dup = 0;
                        break;
                    }
                }
                if (!dup) {
                    break;
                }
            }
            for (uint32_t j = 0U; j < 544U; j++) {
                s_bcch_buf[b][j] = s_iq_buf[j];
            }
            s_bcch_fn[b] = full.fn;
            s_bcch_st[b] = full;
            if (dup) {
                klogf("[BCCH] warn: b=%u matches b=%u\n", (unsigned)b, (unsigned)(b - 1U));
            }
        }
        for (uint32_t b = 0U; b < 6U; b++) {
            klogf("[BURST] b=%u fn=%u dc=(%d,%d) ac=%u re=%d im=%d\n",
                  (unsigned)b, (unsigned)s_bcch_fn[b],
                  (int)s_bcch_st[b].dc_i, (int)s_bcch_st[b].dc_q,
                  (unsigned)s_bcch_st[b].ac_pwr,
                  (int)s_bcch_st[b].re, (int)s_bcch_st[b].im);
        }
        klogf("[GSM] bcch ok; dump with 'gsm bcch <0..5|all>'\n");
        return 0;
    }

    if (str_eq(argv[1], "mcmd")) {
        uint32_t cmd = 0U;
        uint16_t args[8];
        uint32_t nargs = 0U;
        if (argc < 3 || parse_u32_dec(argv[2], &cmd) != 0 || cmd > 255U) {
            klogf("[GSM] usage: gsm mcmd <cmd_dec> [hex_w0..hex_w7]\n");
            return -1;
        }
        for (int i = 3; i < argc && nargs < 8U; i++) {
            uint32_t v = 0U;
            if (parse_u32_hex(argv[i], &v) != 0) {
                klogf("[GSM] bad hex arg %s\n", argv[i]);
                return -1;
            }
            args[nargs++] = (uint16_t)(v & 0xFFFFU);
        }
        gsm_init_rssi_ring();
        gsm_snap_dsp();
        gsm_snap_icu();
        uint16_t pre = rd16(GSM_DSP_SLOT0_BASE);
        int rc = gsm_rx_dsp_send_modem_cmd((uint16_t)cmd, args, nargs);
        msleep(15U);
        klogf("[GSM] mcmd=%u n=%u rc=%d s0=0x%x->0x%x d2a=0x%x\n",
              (unsigned)cmd, (unsigned)nargs, rc, (unsigned)pre,
              (unsigned)rd16(GSM_DSP_SLOT0_BASE),
              (unsigned)gsm_rx_dsp_read_d2a());
        gsm_log_icu_diff();
        gsm_log_rssi_ring();
        gsm_log_dsp_diff();
        return (rc == GSM_RX_OK) ? 0 : -1;
    }

    if (str_eq(argv[1], "scan")) {
        uint32_t a_start = 0U;
        uint32_t a_end = 124U;
        uint32_t neg_dbm = 70U;
        if (argc >= 3 && parse_u32_dec(argv[2], &a_start) != 0) {
            klogf("[GSM] usage: gsm scan [start] [end] [neg_dbm]\n");
            return -1;
        }
        if (argc >= 4 && parse_u32_dec(argv[3], &a_end) != 0) {
            klogf("[GSM] invalid end arfcn\n");
            return -1;
        }
        if (argc >= 5 && parse_u32_dec(argv[4], &neg_dbm) != 0) {
            klogf("[GSM] invalid neg_dbm\n");
            return -1;
        }
        if (a_end < a_start || (a_end - a_start) > 400U) {
            klogf("[GSM] invalid scan range %u..%u\n", (unsigned)a_start, (unsigned)a_end);
            return -1;
        }
        static const uint16_t k_pwr_cmd7[9] = { 0U, 0U, 2U, 6U, 0U, 0U, 0U, 9U, 1U };
        int32_t best_raw[8];
        uint32_t best_arfcn[8];
        uint32_t n_best = 0U;
        int32_t min_raw = 32767;
        int32_t max_raw = -32768;
        uint32_t sampled = 0U;
        for (uint32_t i = 0U; i < 8U; i++) {
            best_raw[i] = -32768;
            best_arfcn[i] = 0U;
        }
        for (uint32_t a = a_start; a <= a_end; a++) {
            struct gsm_pll_cfg cfg;
            if (gsm_rx_tune_arfcn(a, neg_dbm, &cfg) != GSM_RX_OK) {
                continue;
            }
            gsm_init_rssi_ring();
            if (gsm_rx_dsp_send_modem_cmd(GSM_DSP_CMD_RX_CFG, k_pwr_cmd7, 9U) != GSM_RX_OK) {
                klogf("[GSM] scan dsp err at arfcn=%u\n", (unsigned)a);
                return -1;
            }
            msleep(12U);
            int32_t sum = 0;
            uint32_t cnt = 0U;
            for (uint32_t j = 0U; j < 8U; j++) {
                uint16_t v = rd16(GSM_DSP_RSSI_RING + 2U + j * 2U);
                if (v != 0x8000U) {
                    sum += (int32_t)(int16_t)v;
                    cnt++;
                }
            }
            if (cnt == 0U) {
                continue;
            }
            int32_t avg = sum / (int32_t)cnt;
            sampled++;
            if (avg < min_raw) min_raw = avg;
            if (avg > max_raw) max_raw = avg;
            /* Keep top 8 strongest raw RSSI readings. */
            uint32_t pos = n_best;
            if (pos < 8U) {
                n_best++;
            } else if (avg <= best_raw[7]) {
                continue;
            } else {
                pos = 7U;
            }
            while (pos > 0U && avg > best_raw[pos - 1U]) {
                best_raw[pos] = best_raw[pos - 1U];
                best_arfcn[pos] = best_arfcn[pos - 1U];
                pos--;
            }
            best_raw[pos] = avg;
            best_arfcn[pos] = a;
        }
        klogf("[GSM] scan %u..%u neg_dbm=%u sampled=%u min=%d max=%d\n",
              (unsigned)a_start, (unsigned)a_end, (unsigned)neg_dbm,
              (unsigned)sampled, (int)min_raw, (int)max_raw);
        for (uint32_t i = 0U; i < n_best; i++) {
            klogf("[GSM] #%u arfcn=%u raw=%d(0x%x)\n",
                  (unsigned)(i + 1U), (unsigned)best_arfcn[i],
                  (int)best_raw[i], (unsigned)(uint16_t)best_raw[i]);
        }
        return 0;
    }

    if (str_eq(argv[1], "rxwin") || str_eq(argv[1], "rxmon")) {
        int send_dsp = str_eq(argv[1], "rxmon");
        uint32_t arfcn = 0U;
        uint32_t neg_dbm = 70U;
        uint32_t mode = 1U;
        uint32_t width_qb = GSMTU_RX_WIN_LEN_QB;
        if (argc < 3 || parse_u32_dec(argv[2], &arfcn) != 0) {
            klogf("[GSM] usage: gsm %s <arfcn> [neg_dbm] [mode] [width_qb]\n", argv[1]);
            return -1;
        }
        if (argc >= 4 && parse_u32_dec(argv[3], &neg_dbm) != 0) {
            klogf("[GSM] invalid neg_dbm\n");
            return -1;
        }
        if (argc >= 5 && parse_u32_dec(argv[4], &mode) != 0) {
            klogf("[GSM] invalid mode\n");
            return -1;
        }
        if (argc >= 6 && (parse_u32_dec(argv[5], &width_qb) != 0 || width_qb == 0U || width_qb > 9500U)) {
            klogf("[GSM] invalid width_qb (1..9500)\n");
            return -1;
        }
        struct gsm_pll_cfg cfg;
        int rc = gsm_rx_tune_arfcn(arfcn, neg_dbm, &cfg);
        if (rc != GSM_RX_OK) {
            klogf("[GSM] tune failed rc=%d\n", rc);
            return -1;
        }
        gsm_init_rssi_ring();
        gsm_snap_dsp();
        gsm_snap_icu();
        if (send_dsp) {
            uint16_t margs[3] = { (uint16_t)mode, (mode != 0U) ? 115U : 128U, 30U };
            int mrc = gsm_rx_dsp_send_modem_cmd(GSM_DSP_CMD_MODE, margs, 3U);
            msleep(8U);
            klogf("[GSM] dsp cmd1(%u) rc=%d s0=0x%x d2a=0x%x\n",
                  (unsigned)mode, mrc, (unsigned)rd16(GSM_DSP_SLOT0_BASE),
                  (unsigned)gsm_rx_dsp_read_d2a());
            uint16_t before_s0 = rd16(GSM_DSP_SLOT0_BASE);
            int drc = gsm_rx_dsp_cfg_rx_slot(0U, 1U, 0U, 0U, 9U);
            klogf("[GSM] dsp cmd7 rc=%d d2a=0x%x s0=0x%x->0x%x\n",
                  drc, (unsigned)gsm_rx_dsp_read_d2a(),
                  (unsigned)before_s0, (unsigned)rd16(GSM_DSP_SLOT0_BASE));
            if (mode != 0U) {
                uint16_t sargs[2] = { 0U, 1U };
                int src = gsm_rx_dsp_send_modem_cmd(11U, sargs, 2U);
                klogf("[GSM] dsp cmd11 rc=%d\n", src);
            }
        }
        wr32(GSMTU_BASE + GSMTU_IRQ_SEL, 0x00000406U);
        wr32(GSMTU_BASE + GSMTU_IRQ_CLR, 0x00000406U);
        s_rx_ton = (width_qb > 1000U) ? 200U : 1000U;
        rc = gsm_rx_arm_rx_window(s_rx_ton, (uint16_t)width_qb);
        if (rc != GSM_RX_OK) {
            klogf("[GSM] rxwin failed rc=%d\n", rc);
            return -1;
        }
        msleep(30U);
        if ((rd32(GSMTU_BASE + GSMTU_REG_44) & GSMTU_SLOT0_MASK) == 0U) {
            /* Cold GSMTU wakeup can ignore SLOT0 until the first frame ticks. */
            wr32(GSMTU_BASE + GSMTU_REG_44,
                 rd32(GSMTU_BASE + GSMTU_REG_44) | GSMTU_SLOT0_MASK);
            msleep(6U);
        }
        uint32_t irq_sel = gsm_read_irq_stat();
        klogf("[GSM] %s arfcn=%u f=%u00kHz r28=0x%x r3c=%u r44=0x%x irq=0x%x e4=0x%x qb=%u s0=0x%x d2a=0x%x e18c0=0x%x/0x%x\n",
              argv[1], (unsigned)arfcn, (unsigned)cfg.freq_100khz,
              (unsigned)rd32(GSMTU_BASE + GSMTU_REG_28),
              (unsigned)rd32(GSMTU_BASE + GSMTU_EVT_LEN),
              (unsigned)rd32(GSMTU_BASE + GSMTU_REG_44),
              (unsigned)irq_sel, (unsigned)rd32(GSMTU_BASE + GSMTU_IRQ_CLR),
              (unsigned)gsm_rx_read_qb(),
              (unsigned)rd16(GSM_DSP_SLOT0_BASE),
              (unsigned)gsm_rx_dsp_read_d2a(),
              (unsigned)rd32(GSMTU_BASE + GSMTU_EVT_QUEUE_OFF + GSMTU_RX_ON_IDX * 4U),
              (unsigned)rd32(GSMTU_BASE + GSMTU_EVT_QUEUE_OFF + (GSMTU_RX_ON_IDX + 1U) * 4U));
        gsm_log_icu_diff();
        gsm_log_rssi_ring();
        gsm_log_dsp_diff();
        return 0;
    }

    if (str_eq(argv[1], "regs")) {
        gsm_dump_regs();
        return 0;
    }

    if (str_eq(argv[1], "off")) {
        gsm_rx_stop();
        klogf("[GSM] rx stopped\n");
        return 0;
    }

    klogf("[GSM] usage: gsm [probe|calc|init|lboot|tune|afc|qb|r44|scu|dsp|lpeek|mcmd|rxwin|rxmon|scan|iq|fcch|bcch|regs|off]\n");
    return -1;
}

#endif /* CATFISHOS_CONFIG_GSM_RX */
