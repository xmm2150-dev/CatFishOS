/*
 * shell_bt.c - Shell commands for CSR8810 Bluetooth bring-up (CONFIG_BT=1).
 */

#include "shell_priv.h"

#include "bt.h"
#include "delay.h"
#include "mmio.h"
#include "time.h"

void shell_bt_log_hex(const char *tag, const uint8_t *buf, uint32_t len) {
    char hex[BT_RAW_CAP * 3U + 1U];
    static const char lut[] = "0123456789abcdef";
    uint32_t n = (len > BT_RAW_CAP) ? BT_RAW_CAP : len;
    uint32_t pos = 0U;
    for (uint32_t i = 0U; i < n; i++) {
        if (i > 0U) {
            hex[pos++] = ' ';
        }
        hex[pos++] = lut[(buf[i] >> 4) & 0x0FU];
        hex[pos++] = lut[buf[i] & 0x0FU];
    }
    hex[pos] = '\0';
    klogf("[SHELL] bt %s(%u): %s\n", tag, (unsigned)len, (n > 0U) ? hex : "-");
}

void shell_bt_log_unexp(const struct bt_state *st) {
    uint32_t cnt = (st->unexp_count > 4U) ? 4U : (uint32_t)st->unexp_count;
    for (uint32_t i = 0U; i < cnt; i++) {
        char hex[8U * 3U + 1U];
        static const char lut[] = "0123456789abcdef";
        uint32_t n = (st->unexp_len[i] > 8U) ? 8U : (uint32_t)st->unexp_len[i];
        uint32_t pos = 0U;
        for (uint32_t j = 0U; j < n; j++) {
            if (j > 0U) {
                hex[pos++] = ' ';
            }
            hex[pos++] = lut[(st->unexp_data[i][j] >> 4) & 0x0FU];
            hex[pos++] = lut[st->unexp_data[i][j] & 0x0FU];
        }
        hex[pos] = '\0';
        klogf("[SHELL] bt unexp#%u ch=%u len=%u: %s\n",
              (unsigned)i, (unsigned)st->unexp_ch[i],
              (unsigned)st->unexp_len[i], (n > 0U) ? hex : "-");
    }
}

static void bt_log_hq(const uint8_t *buf, uint32_t len, uint16_t full_len) {
    static const char lut[] = "0123456789abcdef";
    char hex[32U * 3U + 1U];
    klogf("[SHELL] bt hq full=%u cap=%u\n", (unsigned)full_len, (unsigned)len);
    for (uint32_t off = 0U; off < len; off += 32U) {
        uint32_t n = len - off;
        if (n > 32U) {
            n = 32U;
        }
        if (off > 0U) {
            int any_nz = 0;
            for (uint32_t j = 0U; j < n; j++) {
                if (buf[off + j] != 0U) {
                    any_nz = 1;
                    break;
                }
            }
            if (!any_nz) {
                continue;
            }
        }
        uint32_t pos = 0U;
        for (uint32_t j = 0U; j < n; j++) {
            if (j > 0U) {
                hex[pos++] = ' ';
            }
            hex[pos++] = lut[(buf[off + j] >> 4) & 0x0FU];
            hex[pos++] = lut[buf[off + j] & 0x0FU];
        }
        hex[pos] = '\0';
        klogf("[SHELL] bt hq+%u: %s\n", (unsigned)off, hex);
    }
}

static int bt_cold_boot_sync(void) {
    int irc = bt_hw_power_on();
    if (irc == BT_OK) {
        bt_usif3_set_pinmux(1, BT_PCL49_M0_TX, BT_PCL50_M0_CTS);
        irc = bt_usif3_uart_init_stock(BT_PRTC_CODE_8E1);
    }
    if (irc == BT_OK) {
        bt_uart_flush_rx();
        irc = bt_bcsp_sync(12U);
    }
    return irc;
}

static void bt_dbg_log_stage(const char *tag, int do_full, int dump_hq) {
    uint16_t farg = 0U, parg = 0U;
    uint32_t clk0 = 0U, clk1 = 0U;
    int frc = bt_bccmd_get_u16(BT_BCCMD_VAR_FAULT_ARG, &farg);
    int prc = bt_bccmd_get_u16(BT_BCCMD_VAR_PANIC_ARG, &parg);
    int c0rc = bt_bccmd_get_u32(BT_BCCMD_VAR_CLOCK, &clk0);
    uint32_t t0 = uptime_ms();
    if (do_full) {
        platform_mdelay(100U);
        int c1rc = bt_bccmd_get_u32(BT_BCCMD_VAR_CLOCK, &clk1);
        uint32_t dt = uptime_ms() - t0;
        uint16_t ftrim = 0U, rnd0 = 0U, rnd1 = 0U;
        int ftrc = bt_bccmd_get_u16(BT_BCCMD_VAR_ANA_FTRIM, &ftrim);
        int r0rc = bt_bccmd_get_u16(BT_BCCMD_VAR_RAND, &rnd0);
        int r1rc = bt_bccmd_get_u16(BT_BCCMD_VAR_RAND, &rnd1);
        klogf("[SHELL] bt dbg %s farg=%x(%d) parg=%x(%d) clk=%x->%x(d=%u,dt=%ums,%d/%d) ftrim=%x(%d) rnd=%x/%x(%d/%d)\n",
              tag, (unsigned)farg, frc, (unsigned)parg, prc,
              (unsigned)clk0, (unsigned)clk1, (unsigned)(clk1 - clk0), (unsigned)dt,
              c0rc, c1rc,
              (unsigned)ftrim, ftrc,
              (unsigned)rnd0, (unsigned)rnd1, r0rc, r1rc);
    } else {
        klogf("[SHELL] bt dbg %s farg=%x(%d) parg=%x(%d) clk=%x(%d)\n",
              tag, (unsigned)farg, frc, (unsigned)parg, prc, (unsigned)clk0, c0rc);
    }
    struct bt_state st;
    bt_get_state(&st);
    if (st.unexp_count > 0U) {
        shell_bt_log_unexp(&st);
    }
    if (dump_hq) {
        static uint8_t hq_buf[164];
        uint16_t hq_full = 0U;
        uint32_t hq_n = bt_get_hq_pkt(hq_buf, sizeof(hq_buf), &hq_full);
        if (hq_n > 0U) {
            bt_log_hq(hq_buf, hq_n, hq_full);
        }
    }
}

static void bt_varscan_range(uint16_t lo, uint16_t hi,
                             uint32_t *probed, uint32_t *hits,
                             uint32_t *nost, uint32_t *tmo,
                             uint32_t *tmo_logged) {
    for (uint32_t cur = (uint32_t)lo; cur <= (uint32_t)hi; cur++) {
        uint16_t v = (uint16_t)cur;
        uint16_t stat = 0U, words[4] = { 0U, 0U, 0U, 0U }, nw = 0U;
        int rc = bt_bccmd_get_raw(v, &stat, words, 4U, &nw);
        (*probed)++;
        if (rc == BT_ERR_TIMEOUT) {
            (*tmo)++;
            if (*tmo_logged < 8U) {
                klogf("[SHELL] bt var %x TMO\n", (unsigned)v);
                (*tmo_logged)++;
            }
        } else if (rc == BT_ERR_PROTO && stat == 1U) {
            (*nost)++;
        } else if (rc == BT_OK || (rc == BT_ERR_PROTO && stat != 1U)) {
            (*hits)++;
            klogf("[SHELL] bt var %x rc=%d st=%x n=%u:",
                  (unsigned)v, rc, (unsigned)stat, (unsigned)nw);
            for (uint16_t j = 0U; j < nw; j++) {
                klogf(" %x", (unsigned)words[j]);
            }
            klogf("\n");
        }
    }
}

static void bt_dbg_log_pio(const char *tag) {
    uint16_t pio_or = 0U, pio_and = 0xFFFFU, pio_dir = 0U;
    int pio_ok = 0;
    for (uint32_t i = 0U; i < 16U; i++) {
        uint16_t v = 0U;
        if (bt_bccmd_get_u16(BT_BCCMD_VAR_PIO, &v) == BT_OK) {
            pio_or |= v;
            pio_and &= v;
            pio_ok++;
        }
        udelay(20U);
    }
    int pdir_rc = bt_bccmd_get_u16(BT_BCCMD_VAR_PIO_DIR, &pio_dir);
    klogf("[SHELL] bt dbg %s pio ok=%d or=%x and=%x chg=%x dir=%x(%d)\n",
          tag, pio_ok, (unsigned)pio_or, (unsigned)pio_and,
          (unsigned)(pio_or ^ pio_and), (unsigned)pio_dir, pdir_rc);
}

static void bt_dbg_log_pskeys(void) {
    static const uint16_t keys[] = {
        0x01FEU, 0x01F6U, 0x01F9U, 0x025DU, 0x0229U, 0x03C3U, 0x21E4U,
        0x2579U, 0x01EAU, 0x01BFU, 0x0246U, 0x218CU, 0x216DU, 0x21F5U
    };
    const uint32_t total = (uint32_t)(sizeof(keys) / sizeof(keys[0]));
    for (uint32_t base = 0U; base < total; base += 7U) {
        klogf("[SHELL] bt dbg psdef:");
        for (uint32_t i = base; i < total && i < base + 7U; i++) {
            uint16_t w[4] = { 0U, 0U, 0U, 0U };
            uint16_t n = 0U;
            int rc = bt_bccmd_get_pskey(keys[i], w, 4U, &n);
            if (rc == BT_OK) {
                if (n >= 2U) {
                    klogf(" %x=%x:%x(n%u)", (unsigned)keys[i],
                          (unsigned)w[0], (unsigned)w[1], (unsigned)n);
                } else if (n == 1U) {
                    klogf(" %x=%x", (unsigned)keys[i], (unsigned)w[0]);
                } else {
                    klogf(" %x=empty", (unsigned)keys[i]);
                }
            } else {
                struct bt_state st;
                bt_get_state(&st);
                klogf(" %x=e%d/%x", (unsigned)keys[i], rc, (unsigned)st.bccmd_fail_stat);
            }
        }
        klogf("\n");
    }
}

void shell_bt_log_scan_devs(const struct bt_scan_dev *devs, uint32_t cnt) {
    for (uint32_t i = 0U; i < cnt && i < BT_SCAN_MAX_DEVS; i++) {
        klogf("[SHELL] bt #%u %x:%x:%x:%x:%x:%x rssi=%d cod=%x%x%x name=%s\n",
              (unsigned)i,
              (unsigned)devs[i].bd_addr[5], (unsigned)devs[i].bd_addr[4],
              (unsigned)devs[i].bd_addr[3], (unsigned)devs[i].bd_addr[2],
              (unsigned)devs[i].bd_addr[1], (unsigned)devs[i].bd_addr[0],
              devs[i].has_rssi ? (int)devs[i].rssi : 0,
              (unsigned)devs[i].cod[2], (unsigned)devs[i].cod[1], (unsigned)devs[i].cod[0],
              (devs[i].name[0] != '\0') ? devs[i].name : "-");
    }
}

int shell_cmd_bt(int argc, char *argv[]) {
    int is_diag = (argc == 2 && str_eq(argv[1], "diag"));
    if (argc == 1 || (argc == 2 && str_eq(argv[1], "status")) || is_diag) {
        struct bt_usif3_regs r;
        struct bt_state st;
        bt_usif3_dump_regs(&r);
        bt_get_state(&st);
        klogf("[SHELL] bt pwr=%u rdy=%u vis=%u uart=%u sync=%u proto=%u prof=%u tx=%u rx=%u btx=%u brx=%u bad=%u\n",
              (unsigned)st.powered, (unsigned)st.ready, (unsigned)st.discoverable,
              (unsigned)st.uart_ready, (unsigned)st.bcsp_synced,
              (unsigned)st.proto, (unsigned)st.baud_profile,
              (unsigned)st.tx_bytes, (unsigned)st.rx_bytes,
              (unsigned)st.bcsp_tx_pkts, (unsigned)st.bcsp_rx_pkts, (unsigned)st.bcsp_bad_hdr);
        klogf("[SHELL] usif3 clc=%x cnt=%x stat=%x swcid=%x fcfg=%x f44=%x ris=%x mss=%x mode=%x prtc=%x brg=%x bgr=%x fdiv=%x tmo=%x\n",
              (unsigned)r.clc, (unsigned)r.clc_cnt, (unsigned)r.clc_stat, (unsigned)r.swcid,
              (unsigned)r.fifo_cfg, (unsigned)r.fifo_stat, (unsigned)r.ris, (unsigned)r.mss_ctrl,
              (unsigned)r.mode_cfg, (unsigned)r.prtc_cfg, (unsigned)r.brg_cfg, (unsigned)r.bgr,
              (unsigned)r.fdiv_cfg, (unsigned)r.tmo_cfg);
        klogf("[SHELL] bt scu10b4=%x scu10bc=%x pcl49=%x pcl50=%x pcl68=%x pcl70=%x pmu_gpo=%x(ok=%u) scu804=%x pcl72=%x\n",
              (unsigned)r.scu_10b4, (unsigned)r.scu_10bc,
              (unsigned)r.pcl49, (unsigned)r.pcl50, (unsigned)r.pcl68, (unsigned)r.pcl70,
              (unsigned)r.pmu_gpo, (unsigned)r.pmu_ok,
              (unsigned)r.scu_804, (unsigned)r.pcl72);
        if (st.ver_valid || is_diag) {
            klogf("[SHELL] bt hci_ver=%u rev=%x mfg=%x\n",
                  (unsigned)st.hci_ver, (unsigned)st.hci_rev, (unsigned)st.mfg_id);
        }
        if (st.bd_addr_valid || is_diag) {
            klogf("[SHELL] bt bd_addr=%x:%x:%x:%x:%x:%x\n",
                  (unsigned)st.bd_addr[5], (unsigned)st.bd_addr[4], (unsigned)st.bd_addr[3],
                  (unsigned)st.bd_addr[2], (unsigned)st.bd_addr[1], (unsigned)st.bd_addr[0]);
        }
        if (is_diag || st.bccmd_build_id != 0U || st.bccmd_ps_ok != 0U ||
            st.bccmd_ps_fail != 0U || st.warm_reset_done != 0U) {
            klogf("[SHELL] bt bccmd bid=%u ps_ok=%u ps_fail=%u fail_k=%x fail_st=%x wrst=%u wack=%u 1ea=%x:%x 1bf=%x\n",
                  (unsigned)st.bccmd_build_id, (unsigned)st.bccmd_ps_ok,
                  (unsigned)st.bccmd_ps_fail, (unsigned)st.bccmd_fail_key,
                  (unsigned)st.bccmd_fail_stat, (unsigned)st.warm_reset_done,
                  (unsigned)st.wrst_acked, (unsigned)st.ps_01ea_def[0],
                  (unsigned)st.ps_01ea_def[1], (unsigned)st.ps_01bf_def);
        }
        if (is_diag) {
            shell_bt_log_hex("p0", st.prof_rx[0], st.prof_rx_len[0]);
            shell_bt_log_hex("p1", st.prof_rx[1], st.prof_rx_len[1]);
            shell_bt_log_hex("p2", st.prof_rx[2], st.prof_rx_len[2]);
            static uint8_t hq_diag_buf[164];
            uint16_t hq_diag_full = 0U;
            uint32_t hq_diag_n = bt_get_hq_pkt(hq_diag_buf, sizeof(hq_diag_buf), &hq_diag_full);
            if (hq_diag_n > 0U) {
                bt_log_hq(hq_diag_buf, hq_diag_n, hq_diag_full);
            }
        }
        if (st.bcsp_rx_pkts > 0U || is_diag) {
            klogf("[SHELL] bt last_pkt ch=%u rel=%u seq=%u ack=%u len=%u\n",
                  (unsigned)st.last_pkt_ch, (unsigned)st.last_pkt_rel,
                  (unsigned)st.last_pkt_seq, (unsigned)st.last_pkt_ack,
                  (unsigned)st.last_pkt_len);
            shell_bt_log_hex("pkt", st.last_pkt_data,
                       (st.last_pkt_len > 16U) ? 16U : (uint32_t)st.last_pkt_len);
        }
        return 0;
    }
    if (argc == 2 && str_eq(argv[1], "up")) {
        int rc = bt_up();
        struct bt_state st;
        bt_get_state(&st);
        klogf("[SHELL] bt up rc=%d prof=%u sync=%u rdy=%u ver=%u rev=%x mfg=%x bd=%x:%x:%x:%x:%x:%x\n",
              rc, (unsigned)st.baud_profile, (unsigned)st.bcsp_synced, (unsigned)st.ready,
              (unsigned)st.hci_ver, (unsigned)st.hci_rev, (unsigned)st.mfg_id,
              (unsigned)st.bd_addr[5], (unsigned)st.bd_addr[4], (unsigned)st.bd_addr[3],
              (unsigned)st.bd_addr[2], (unsigned)st.bd_addr[1], (unsigned)st.bd_addr[0]);
        if (st.bccmd_build_id != 0U || st.bccmd_ps_ok != 0U ||
            st.bccmd_ps_fail != 0U || st.warm_reset_done != 0U) {
            uint16_t ft = 0U;
            int ftrc = (rc == BT_OK) ? bt_bccmd_get_u16(BT_BCCMD_VAR_ANA_FTRIM, &ft) : -1;
            struct bt_usif3_regs rr;
            bt_usif3_dump_regs(&rr);
            klogf("[SHELL] bt bccmd bid=%u ps_ok=%u ps_fail=%u fail_k=%x fail_st=%x wrst=%u wack=%u 1ea=%x:%x 1bf=%x ftrim=%x(%d) pmu=%x(%u)\n",
                  (unsigned)st.bccmd_build_id, (unsigned)st.bccmd_ps_ok,
                  (unsigned)st.bccmd_ps_fail, (unsigned)st.bccmd_fail_key,
                  (unsigned)st.bccmd_fail_stat, (unsigned)st.warm_reset_done,
                  (unsigned)st.wrst_acked, (unsigned)st.ps_01ea_def[0],
                  (unsigned)st.ps_01ea_def[1], (unsigned)st.ps_01bf_def,
                  (unsigned)ft, ftrc, (unsigned)rr.pmu_gpo, (unsigned)rr.pmu_ok);
        }
        if (rc != BT_OK) {
            shell_bt_log_hex("p0", st.prof_rx[0], st.prof_rx_len[0]);
            shell_bt_log_hex("p1", st.prof_rx[1], st.prof_rx_len[1]);
            shell_bt_log_hex("p2", st.prof_rx[2], st.prof_rx_len[2]);
            if (st.warm_reset_done != 0U) {
                shell_bt_log_hex("wrst_rx", st.last_raw, st.last_raw_len);
            }
            if (st.bcsp_rx_pkts > 0U) {
                klogf("[SHELL] bt last_pkt ch=%u rel=%u seq=%u ack=%u len=%u\n",
                      (unsigned)st.last_pkt_ch, (unsigned)st.last_pkt_rel,
                      (unsigned)st.last_pkt_seq, (unsigned)st.last_pkt_ack,
                      (unsigned)st.last_pkt_len);
                shell_bt_log_hex("pkt", st.last_pkt_data,
                           (st.last_pkt_len > 16U) ? 16U : (uint32_t)st.last_pkt_len);
            }
        }
        return (rc == BT_OK) ? 0 : -1;
    }
    if (argc == 2 && str_eq(argv[1], "off")) {
        int rc = bt_off();
        klogf("[SHELL] bt off rc=%d\n", rc);
        return (rc == BT_OK) ? 0 : -1;
    }
    if (argc == 2 && str_eq(argv[1], "debug")) {
        static struct bt_scan_dev ddevs[BT_SCAN_MAX_DEVS];
        struct bt_state st;
        struct bt_usif3_regs r;

        klogf("[SHELL] bt dbg phase0: cold pre-pskey\n");
        int irc = bt_cold_boot_sync();
        if (irc != BT_OK) {
            klogf("[SHELL] bt dbg phase0 init_sync=%d\n", irc);
            return -1;
        }
        bt_drain_unsolicited(100U);
        uint16_t bid = 0U, cv = 0U, iv = 0U, ftrim = 0U, ldr = 0U;
        int b_rc = bt_bccmd_get_u16(BT_BCCMD_VAR_BUILDID, &bid);
        int cv_rc = bt_bccmd_get_u16(BT_BCCMD_VAR_CHIPVER, &cv);
        int iv_rc = bt_bccmd_get_u16(BT_BCCMD_VAR_INTERFACE_VER, &iv);
        int ft_rc = bt_bccmd_get_u16(BT_BCCMD_VAR_ANA_FTRIM, &ftrim);
        int ld_rc = bt_bccmd_get_u16(BT_BCCMD_VAR_BUILDID_LOADER, &ldr);
        klogf("[SHELL] bt dbg id bid=%u(%d) cv=%x(%d) iv=%x(%d) ftrim=%x(%d) ldr=%u(%d)\n",
              (unsigned)bid, b_rc, (unsigned)cv, cv_rc, (unsigned)iv, iv_rc,
              (unsigned)ftrim, ft_rc, (unsigned)ldr, ld_rc);
        bt_dbg_log_stage("p0", 1, 1);

        bt_dbg_log_pio("p0");
        uint32_t c_or = 0U, c_and = 0U;
        uint32_t c_tog = bt_sample_clk32k_pin(64U, &c_or, &c_and);
        bt_usif3_dump_regs(&r);
        klogf("[SHELL] bt dbg clk32k tog=%u or=%x and=%x scu804=%x scu10b4=%x scu10bc=%x pcl68=%x pcl70=%x pcl72=%x pmu=%x(%u)\n",
              (unsigned)c_tog, (unsigned)c_or, (unsigned)c_and,
              (unsigned)r.scu_804, (unsigned)r.scu_10b4, (unsigned)r.scu_10bc,
              (unsigned)r.pcl68, (unsigned)r.pcl70, (unsigned)r.pcl72,
              (unsigned)r.pmu_gpo, (unsigned)r.pmu_ok);
        bt_dbg_log_pskeys();

        klogf("[SHELL] bt dbg phase1: m=9 min_nopatch\n");
        int brc = bt_csr8810_bootstrap_mode(BT_BOOT_MODE_MIN_NOPATCH);
        bt_get_state(&st);
        bt_usif3_dump_regs(&r);
        klogf("[SHELL] bt dbg m=9 brc=%d wack=%u ps=%u/%u 1fe_rb=%x ris=%x rx=%u\n",
              brc, (unsigned)st.wrst_acked, (unsigned)st.bccmd_ps_ok,
              (unsigned)st.bccmd_ps_fail, (unsigned)st.ps_01fe_rb,
              (unsigned)r.ris, (unsigned)st.rx_bytes);
        if (brc != BT_OK) {
            shell_bt_log_hex("wrst_rx", st.last_raw, st.last_raw_len);
        } else {
            bt_drain_unsolicited(100U);
            bt_dbg_log_stage("m9_wrst", 1, 1);
            int hrc = bt_hci_bringup_info();
            int frc = (hrc == BT_OK) ? bt_finish_hci_setup() : -1;
            int vrc = (hrc == BT_OK) ? bt_set_discoverable(1) : -1;
            uint32_t cnt = 0U;
            int src = (vrc == BT_OK) ? bt_scan(1U, ddevs, BT_SCAN_MAX_DEVS, &cnt) : -1;
            klogf("[SHELL] bt dbg m9 hrc=%d frc=%d vrc=%d src=%d cnt=%u\n",
                  hrc, frc, vrc, src, (unsigned)cnt);
            if (src != BT_OK) {
                bt_get_state(&st);
                bt_usif3_dump_regs(&r);
                shell_bt_log_hex("scan_rx", st.last_raw, st.last_raw_len);
                klogf("[SHELL] bt dbg m9 st rx=%u brx=%u bad=%u txs=%u rxa=%u rxe=%u f44=%x ris=%x\n",
                      (unsigned)st.rx_bytes, (unsigned)st.bcsp_rx_pkts,
                      (unsigned)st.bcsp_bad_hdr, (unsigned)st.tx_seq,
                      (unsigned)st.rx_ack, (unsigned)st.rx_expected_seq,
                      (unsigned)r.fifo_stat, (unsigned)r.ris);
                uint8_t cst = 0xFFU;
                int crc = bt_hci_inquiry_cancel(&cst);
                klogf("[SHELL] bt dbg m9 inq_cancel rc=%d st=%x\n", crc, (unsigned)cst);
            }
            bt_dbg_log_stage("m9_scan", 1, 0);
            shell_bt_log_scan_devs(ddevs, cnt);
        }

        klogf("[SHELL] bt dbg phase2: m=5 nosleep_no21f5\n");
        irc = bt_cold_boot_sync();
        if (irc != BT_OK) {
            klogf("[SHELL] bt dbg m=5 init_sync=%d\n", irc);
        } else {
            brc = bt_csr8810_bootstrap_mode(BT_BOOT_MODE_NOSLEEP_NO_21F5);
            bt_get_state(&st);
            bt_usif3_dump_regs(&r);
            klogf("[SHELL] bt dbg m=5 brc=%d wack=%u ps=%u/%u 1fe_rb=%x ris=%x rx=%u\n",
                  brc, (unsigned)st.wrst_acked, (unsigned)st.bccmd_ps_ok,
                  (unsigned)st.bccmd_ps_fail, (unsigned)st.ps_01fe_rb,
                  (unsigned)r.ris, (unsigned)st.rx_bytes);
            if (brc != BT_OK) {
                shell_bt_log_hex("wrst_rx", st.last_raw, st.last_raw_len);
            } else {
                bt_drain_unsolicited(100U);
                bt_dbg_log_stage("m5_wrst", 1, 1);
                bt_dbg_log_pio("m5_wrst");
                int hrc = bt_hci_bringup_info();
                klogf("[SHELL] bt dbg m5 hrc=%d\n", hrc);
                bt_dbg_log_stage("m5_hci", 0, 0);
                int frc = bt_finish_hci_setup();
                int vrc = bt_set_discoverable(1);
                klogf("[SHELL] bt dbg m5 frc=%d vrc=%d\n", frc, vrc);
                bt_dbg_log_stage("m5_vis", 0, 0);
                uint32_t cnt = 0U;
                int src = bt_scan(1U, ddevs, BT_SCAN_MAX_DEVS, &cnt);
                klogf("[SHELL] bt dbg m5 src=%d cnt=%u\n", src, (unsigned)cnt);
                if (src != BT_OK) {
                    bt_get_state(&st);
                    bt_usif3_dump_regs(&r);
                    shell_bt_log_hex("scan_rx", st.last_raw, st.last_raw_len);
                    klogf("[SHELL] bt dbg m5 st rx=%u brx=%u bad=%u txs=%u rxa=%u rxe=%u f44=%x ris=%x\n",
                          (unsigned)st.rx_bytes, (unsigned)st.bcsp_rx_pkts,
                          (unsigned)st.bcsp_bad_hdr, (unsigned)st.tx_seq,
                          (unsigned)st.rx_ack, (unsigned)st.rx_expected_seq,
                          (unsigned)r.fifo_stat, (unsigned)r.ris);
                    uint8_t cst = 0xFFU;
                    int crc = bt_hci_inquiry_cancel(&cst);
                    klogf("[SHELL] bt dbg m5 inq_cancel rc=%d st=%x\n", crc, (unsigned)cst);
                }
                bt_dbg_log_stage("m5_scan", 1, 0);
                shell_bt_log_scan_devs(ddevs, cnt);
            }
        }
        return 0;
    }
    if ((argc == 2 || argc == 3 || argc == 4) && str_eq(argv[1], "varscan")) {
        static const uint16_t curated[] = {
            0x2000U, 0x2001U, 0x2002U, 0x2003U, 0x2004U, 0x2005U,
            0x2800U, 0x2801U, 0x2819U, 0x281AU, 0x281BU, 0x281CU,
            0x2825U, 0x2827U, 0x2828U, 0x282AU, 0x282CU, 0x2836U,
            0x2837U, 0x2838U, 0x2839U, 0x283AU, 0x283BU, 0x283CU,
            0x2C00U, 0x2C01U, 0x2C02U, 0x4818U, 0x5004U, 0x6805U,
            0x6806U, 0x681EU, 0x681FU, 0x6820U, 0x6821U, 0x6827U,
            0x7003U, 0x7005U
        };
        int is_full = (argc == 3 && str_eq(argv[2], "full"));
        uint32_t lo = 0U, hi = 0U;
        if (argc == 3 && !is_full) {
            klogf("[SHELL] err: bt varscan [full | lo_hex hi_hex]\n");
            return -1;
        }
        if (argc == 4) {
            if (parse_u32_hex(argv[2], &lo) != 0 || parse_u32_hex(argv[3], &hi) != 0 ||
                lo > 0xFFFFU || hi > 0xFFFFU || lo > hi || (hi - lo) >= 0x400U) {
                klogf("[SHELL] err: bt varscan [full | lo_hex hi_hex] (span <= 0x3FF)\n");
                return -1;
            }
        }
        struct bt_state st;
        bt_get_state(&st);
        if (!st.bcsp_synced) {
            int irc = bt_cold_boot_sync();
            if (irc != BT_OK) {
                klogf("[SHELL] bt varscan init_sync=%d\n", irc);
                return -1;
            }
        }
        bt_drain_unsolicited(60U);
        uint32_t probed = 0U;
        uint32_t hits = 0U;
        uint32_t nost = 0U;
        uint32_t tmo = 0U;
        uint32_t tmo_logged = 0U;
        if (is_full) {
            bt_varscan_range(0x2000U, 0x203FU, &probed, &hits, &nost, &tmo, &tmo_logged);
            bt_varscan_range(0x2800U, 0x285FU, &probed, &hits, &nost, &tmo, &tmo_logged);
            bt_varscan_range(0x2C00U, 0x2C1FU, &probed, &hits, &nost, &tmo, &tmo_logged);
            bt_varscan_range(0x3000U, 0x303FU, &probed, &hits, &nost, &tmo, &tmo_logged);
            bt_varscan_range(0x6800U, 0x685FU, &probed, &hits, &nost, &tmo, &tmo_logged);
            bt_varscan_range(0x7000U, 0x701FU, &probed, &hits, &nost, &tmo, &tmo_logged);
        } else if (argc == 4) {
            bt_varscan_range((uint16_t)lo, (uint16_t)hi, &probed, &hits, &nost, &tmo, &tmo_logged);
        } else {
            uint32_t total = (uint32_t)(sizeof(curated) / sizeof(curated[0]));
            for (uint32_t i = 0U; i < total; i++) {
                bt_varscan_range(curated[i], curated[i], &probed, &hits, &nost, &tmo, &tmo_logged);
            }
        }
        klogf("[SHELL] bt varscan done probed=%u hits=%u nost=%u tmo=%u\n",
              (unsigned)probed, (unsigned)hits, (unsigned)nost, (unsigned)tmo);
        return 0;
    }
    if (argc >= 3 && str_eq(argv[1], "ch")) {
        uint32_t ch = 0U;
        if (parse_u32_dec(argv[2], &ch) != 0 || ch > 15U) {
            klogf("[SHELL] err: bt ch <0..15> [hexbytes...]\n");
            return -1;
        }
        uint8_t pl[32];
        uint16_t plen = 0U;
        for (int i = 3; i < argc && plen < sizeof(pl); i++) {
            uint32_t v = 0U;
            if (parse_u32_hex(argv[i], &v) != 0 || v > 0xFFU) {
                klogf("[SHELL] err: bad hex byte '%s'\n", argv[i]);
                return -1;
            }
            pl[plen++] = (uint8_t)v;
        }
        struct bt_state st;
        bt_get_state(&st);
        if (!st.bcsp_synced) {
            int irc = bt_cold_boot_sync();
            if (irc != BT_OK) {
                klogf("[SHELL] bt ch init_sync=%d\n", irc);
                return -1;
            }
        }
        bt_drain_unsolicited(40U);
        uint8_t rch = 0U;
        uint8_t rx[64];
        uint32_t rlen = 0U;
        int rc = bt_bcsp_ch_probe((uint8_t)ch, pl, plen, &rch, rx, sizeof(rx), &rlen, 300U);
        klogf("[SHELL] bt ch=%u rc=%d rch=%u rlen=%u\n",
              (unsigned)ch, rc, (unsigned)rch, (unsigned)rlen);
        if (rlen > 0U) {
            shell_bt_log_hex("ch_rx", rx, rlen);
        }
        return (rc == BT_OK) ? 0 : -1;
    }
    if (argc >= 3 && argc <= 6 && str_eq(argv[1], "radiotest")) {
        uint32_t tid = 0U, p1 = 0U, p2 = 0U, p3 = 0U;
        if (parse_u32_dec(argv[2], &tid) != 0 || tid > 255U ||
            (argc >= 4 && (parse_u32_dec(argv[3], &p1) != 0 || p1 > 0xFFFFU)) ||
            (argc >= 5 && (parse_u32_hex(argv[4], &p2) != 0 || p2 > 0xFFFFU)) ||
            (argc >= 6 && (parse_u32_hex(argv[5], &p3) != 0 || p3 > 0xFFFFU))) {
            klogf("[SHELL] err: bt radiotest <id_dec> [p1_dec] [p2_hex] [p3_hex]\n");
            return -1;
        }
        struct bt_state st;
        bt_get_state(&st);
        if (!st.bcsp_synced) {
            int irc = bt_cold_boot_sync();
            if (irc != BT_OK) {
                klogf("[SHELL] bt radiotest init_sync=%d\n", irc);
                return -1;
            }
        }
        bt_get_state(&st);
        uint8_t prev_unexp = st.unexp_count;
        uint16_t rst = 0U, farg = 0U, parg = 0U;
        uint32_t rt0 = uptime_ms();
        int rc = bt_bccmd_radiotest((uint16_t)tid, (uint16_t)p1,
                                    (uint16_t)p2, (uint16_t)p3, &rst);
        uint32_t rdt = uptime_ms() - rt0;
        bt_drain_unsolicited(100U);
        (void)bt_bccmd_get_u16(BT_BCCMD_VAR_FAULT_ARG, &farg);
        (void)bt_bccmd_get_u16(BT_BCCMD_VAR_PANIC_ARG, &parg);
        bt_get_state(&st);
        uint8_t new_unexp = (st.unexp_count >= prev_unexp)
                                ? (uint8_t)(st.unexp_count - prev_unexp)
                                : 0U;
        klogf("[SHELL] bt radiotest id=%u p1=%u p2=%x p3=%x rc=%d dt=%ums st=%x farg=%x parg=%x new_unexp=%u\n",
              (unsigned)tid, (unsigned)p1, (unsigned)p2, (unsigned)p3,
              rc, (unsigned)rdt, (unsigned)rst, (unsigned)farg, (unsigned)parg,
              (unsigned)new_unexp);
        if (st.unexp_count > 0U) {
            shell_bt_log_unexp(&st);
        }
        return (rc == BT_OK) ? 0 : -1;
    }
    if (argc == 2 && str_eq(argv[1], "buildname")) {
        struct bt_state st;
        bt_get_state(&st);
        if (!st.bcsp_synced) {
            int irc = bt_cold_boot_sync();
            if (irc != BT_OK) {
                klogf("[SHELL] bt buildname init_sync=%d\n", irc);
                return -1;
            }
        }
        bt_drain_unsolicited(60U);
        uint16_t w[48] = { 0U };
        uint16_t nw = 0U;
        uint16_t stat = 0U;
        int rc = bt_bccmd_get_raw(0x301CU, &stat, w, 48U, &nw);
        char sbuf[49];
        uint32_t pos = 0U;
        for (uint16_t i = 1U; i < nw && pos < sizeof(sbuf) - 1U; i++) {
            uint8_t c = (uint8_t)(w[i] & 0xFFU);
            if (c == 0U) {
                break;
            }
            sbuf[pos++] = (c >= 0x20U && c <= 0x7EU) ? (char)c : '.';
        }
        sbuf[pos] = '\0';
        klogf("[SHELL] bt buildname rc=%d st=%x n=%u \"%s\"\n",
              rc, (unsigned)stat, (unsigned)nw, sbuf);
        if (nw > 0U) {
            uint16_t show = (nw > 12U) ? 12U : nw;
            klogf("[SHELL] bt bname_w:");
            for (uint16_t i = 0U; i < show; i++) {
                klogf(" %x", (unsigned)w[i]);
            }
            klogf("\n");
        }
        return (rc == BT_OK) ? 0 : -1;
    }
    if ((argc == 2 || argc == 3 || argc == 4) && str_eq(argv[1], "inq")) {
        uint32_t dur = 1U;
        uint32_t inq_mode = 0U;
        if (argc >= 3 && (parse_u32_dec(argv[2], &dur) != 0 || dur < 1U || dur > 10U)) {
            klogf("[SHELL] err: bt inq [1..10] [0..2]\n");
            return -1;
        }
        if (argc == 4 && (parse_u32_dec(argv[3], &inq_mode) != 0 || inq_mode > 2U)) {
            klogf("[SHELL] err: bt inq [1..10] [0..2]\n");
            return -1;
        }
        struct bt_state st;
        bt_get_state(&st);
        if (!st.bcsp_synced) {
            klogf("[SHELL] bt inq err: not synced (run bt up)\n");
            return -1;
        }
        uint8_t im = (uint8_t)inq_mode;
        int mrc = bt_bcsp_hci_cmd(0x0C45U, &im, 1U, NULL, 0U, NULL, 500U);
        static struct bt_scan_dev idevs[BT_SCAN_MAX_DEVS];
        uint32_t cnt = 0U;
        int rc = bt_scan((uint8_t)dur, idevs, BT_SCAN_MAX_DEVS, &cnt);
        bt_get_state(&st);
        struct bt_usif3_regs r;
        bt_usif3_dump_regs(&r);
        klogf("[SHELL] bt inq dur=%u mode=%u mrc=%d rc=%d cnt=%u rx=%u brx=%u bad=%u f44=%x ris=%x\n",
              (unsigned)dur, (unsigned)inq_mode, mrc, rc, (unsigned)cnt,
              (unsigned)st.rx_bytes, (unsigned)st.bcsp_rx_pkts,
              (unsigned)st.bcsp_bad_hdr, (unsigned)r.fifo_stat, (unsigned)r.ris);
        if (rc != BT_OK) {
            shell_bt_log_hex("scan_rx", st.last_raw, st.last_raw_len);
            uint8_t cst = 0xFFU;
            int crc = bt_hci_inquiry_cancel(&cst);
            klogf("[SHELL] bt inq_cancel rc=%d st=%x\n", crc, (unsigned)cst);
        } else {
            if (st.last_raw_len > 0U) {
                uint32_t show = (st.last_raw_len > 16U) ? 16U : st.last_raw_len;
                shell_bt_log_hex("inq_rx", st.last_raw, show);
            }
            if (st.unexp_count > 0U) {
                shell_bt_log_unexp(&st);
            }
            shell_bt_log_scan_devs(idevs, cnt);
        }
        return (rc == BT_OK) ? 0 : -1;
    }
    if ((argc == 2 || argc == 3) && str_eq(argv[1], "patchtest")) {
        static const uint8_t def_cases[] = { 0U, 1U, 2U, 3U, 4U, 7U };
        uint32_t sel = 0U;
        int single = 0;
        if (argc == 3) {
            if (str_eq(argv[2], "all")) {
                single = -1;
            } else if (parse_u32_dec(argv[2], &sel) == 0 && sel <= 7U) {
                single = 1;
            } else {
                klogf("[SHELL] err: bt patchtest [0..7 | all]\n");
                return -1;
            }
        }
        uint32_t count = (single == 1) ? 1U :
                         (single == -1) ? 8U :
                         (uint32_t)(sizeof(def_cases) / sizeof(def_cases[0]));
        for (uint32_t idx = 0U; idx < count; idx++) {
            uint32_t c = (single == 1) ? sel :
                         (single == -1) ? idx : (uint32_t)def_cases[idx];
            int irc = bt_cold_boot_sync();
            if (irc != BT_OK) {
                klogf("[SHELL] bt ptest c=%u init_sync=%d\n", (unsigned)c, irc);
                continue;
            }
            int rc = bt_patch_probe(c);
            struct bt_state st;
            bt_get_state(&st);
            if (rc == BT_OK) {
                bt_drain_unsolicited(120U);
                uint16_t farg = 0U, parg = 0U;
                (void)bt_bccmd_get_u16(BT_BCCMD_VAR_FAULT_ARG, &farg);
                (void)bt_bccmd_get_u16(BT_BCCMD_VAR_PANIC_ARG, &parg);
                bt_get_state(&st);
                klogf("[SHELL] bt ptest c=%u rc=0 farg=%x parg=%x unexp=%u\n",
                      (unsigned)c, (unsigned)farg, (unsigned)parg,
                      (unsigned)st.unexp_count);
                if (st.unexp_count > 0U) {
                    shell_bt_log_unexp(&st);
                }
            } else {
                shell_bt_log_hex("wrst_rx", st.last_raw, st.last_raw_len);
                int rrc = bt_cold_boot_sync();
                uint16_t farg = 0U, parg = 0U;
                int frc = -1, prc = -1;
                if (rrc == BT_OK) {
                    bt_drain_unsolicited(120U);
                    prc = bt_bccmd_get_u16(BT_BCCMD_VAR_PANIC_ARG, &parg);
                    frc = bt_bccmd_get_u16(BT_BCCMD_VAR_FAULT_ARG, &farg);
                    bt_get_state(&st);
                }
                klogf("[SHELL] bt ptest c=%u rc=%d post_parg=%x(%d) post_farg=%x(%d) unexp=%u\n",
                      (unsigned)c, rc, (unsigned)parg, prc, (unsigned)farg, frc,
                      (unsigned)st.unexp_count);
                if (rrc == BT_OK && st.unexp_count > 0U) {
                    shell_bt_log_unexp(&st);
                }
            }
        }
        return 0;
    }
    if ((argc == 2 || argc == 3) && str_eq(argv[1], "wrsttest")) {
        uint32_t start = BT_BOOT_MODE_STOCK_COMMON_RF12;
        uint32_t end = BT_BOOT_MODE_STOCK_KEEP_FTRIM;
        if (argc == 3) {
            uint32_t sel = 0U;
            if (parse_u32_dec(argv[2], &sel) != 0 || sel > BT_BOOT_MODE_STOCK_KEEP_FTRIM) {
                klogf("[SHELL] err: bt wrsttest [0..11]\n");
                return -1;
            }
            start = sel;
            end = sel;
        }
        static struct bt_scan_dev wdevs[BT_SCAN_MAX_DEVS];
        static uint8_t hq_buf[164];
        int hq_dumped = 0;
        for (uint32_t m = start; m <= end; m++) {
            int irc = bt_hw_power_on();
            if (irc == BT_OK) {
                bt_usif3_set_pinmux(1, BT_PCL49_M0_TX, BT_PCL50_M0_CTS);
                irc = bt_usif3_uart_init_stock(BT_PRTC_CODE_8E1);
            }
            if (irc == BT_OK) {
                bt_uart_flush_rx();
                irc = bt_bcsp_sync(12U);
            }
            if (irc != BT_OK) {
                klogf("[SHELL] bt wrst m=%u init_sync=%d\n", (unsigned)m, irc);
                continue;
            }
            int brc = bt_csr8810_bootstrap_mode(m);
            int hrc = (brc == BT_OK) ? bt_hci_bringup_info() : -1;
            int vrc = -1;
            int src = -1;
            uint32_t cnt = 0U;
            if (brc == BT_OK && hrc == BT_OK) {
                (void)bt_finish_hci_setup();
                vrc = bt_set_discoverable(1);
                if (vrc == BT_OK) {
                    src = bt_scan(1U, wdevs, BT_SCAN_MAX_DEVS, &cnt);
                    if (src != BT_OK) {
                        uint8_t cst = 0xFFU;
                        (void)bt_hci_inquiry_cancel(&cst);
                    }
                }
            }
            struct bt_state st;
            struct bt_usif3_regs r;
            bt_get_state(&st);
            uint16_t cv = 0U, ftrim = 0U, ldr = 0U, farg = 0U, parg = 0U, rnd = 0U;
            uint32_t clk0 = 0U, clk1 = 0U, clk_dt_ms = 0U;
            int ftrc = -1, lrc = -1, frc = -1, prc = -1, c0rc = -1, c1rc = -1, rrc = -1;
            int has_diag = 0;
            if (brc == BT_OK && hrc == BT_OK && (st.unexp_count > 0U || src != BT_OK)) {
                (void)bt_bccmd_get_u16(BT_BCCMD_VAR_CHIPVER, &cv);
                ftrc = bt_bccmd_get_u16(BT_BCCMD_VAR_ANA_FTRIM, &ftrim);
                lrc = bt_bccmd_get_u16(BT_BCCMD_VAR_BUILDID_LOADER, &ldr);
                frc = bt_bccmd_get_u16(BT_BCCMD_VAR_FAULT_ARG, &farg);
                prc = bt_bccmd_get_u16(BT_BCCMD_VAR_PANIC_ARG, &parg);
                uint32_t ct0 = uptime_ms();
                c0rc = bt_bccmd_get_u32(BT_BCCMD_VAR_CLOCK, &clk0);
                platform_mdelay(100U);
                c1rc = bt_bccmd_get_u32(BT_BCCMD_VAR_CLOCK, &clk1);
                clk_dt_ms = uptime_ms() - ct0;
                rrc = bt_bccmd_get_u16(BT_BCCMD_VAR_RAND, &rnd);
                has_diag = 1;
            }
            bt_usif3_dump_regs(&r);
            klogf("[SHELL] bt wrst m=%u brc=%d hrc=%d vrc=%d src=%d cnt=%u ps=%u/%u unexp=%u ris=%x rx=%u bd=%x:%x:%x:%x:%x:%x\n",
                  (unsigned)m, brc, hrc, vrc, src, (unsigned)cnt,
                  (unsigned)st.bccmd_ps_ok, (unsigned)st.bccmd_ps_fail,
                  (unsigned)st.unexp_count, (unsigned)r.ris,
                  (unsigned)st.rx_bytes,
                  (unsigned)st.bd_addr[5], (unsigned)st.bd_addr[4],
                  (unsigned)st.bd_addr[3], (unsigned)st.bd_addr[2],
                  (unsigned)st.bd_addr[1], (unsigned)st.bd_addr[0]);
            if (has_diag) {
                klogf("[SHELL] bt diag scu804=%x pcl72=%x cv=%x ftrim=%x(rc=%d) ldr=%u(rc=%d) farg=%x(rc=%d) parg=%x(rc=%d)\n",
                      (unsigned)r.scu_804, (unsigned)r.pcl72,
                      (unsigned)cv,
                      (unsigned)ftrim, ftrc,
                      (unsigned)ldr, lrc,
                      (unsigned)farg, frc,
                      (unsigned)parg, prc);
                klogf("[SHELL] bt clk=%x->%x(d=%u,dt=%ums,rc=%d/%d) rnd=%x(rc=%d)\n",
                      (unsigned)clk0, (unsigned)clk1, (unsigned)(clk1 - clk0),
                      (unsigned)clk_dt_ms, c0rc, c1rc, (unsigned)rnd, rrc);
            }
            if (st.unexp_count > 0U) {
                shell_bt_log_unexp(&st);
            }
            uint16_t hq_full = 0U;
            uint32_t hq_n = bt_get_hq_pkt(hq_buf, sizeof(hq_buf), &hq_full);
            if (hq_n > 0U && !hq_dumped) {
                bt_log_hq(hq_buf, hq_n, hq_full);
                hq_dumped = 1;
            }
            if (brc != BT_OK && st.last_raw_len > 0U) {
                shell_bt_log_hex("wrst_rx", st.last_raw, st.last_raw_len);
            }
            if (brc == BT_OK && hrc == BT_OK && vrc == BT_OK && src == BT_OK) {
                for (uint32_t i = 0U; i < cnt && i < BT_SCAN_MAX_DEVS; i++) {
                    klogf("[SHELL] bt #%u %x:%x:%x:%x:%x:%x rssi=%d cod=%x%x%x name=%s\n",
                          (unsigned)i,
                          (unsigned)wdevs[i].bd_addr[5], (unsigned)wdevs[i].bd_addr[4],
                          (unsigned)wdevs[i].bd_addr[3], (unsigned)wdevs[i].bd_addr[2],
                          (unsigned)wdevs[i].bd_addr[1], (unsigned)wdevs[i].bd_addr[0],
                          wdevs[i].has_rssi ? (int)wdevs[i].rssi : 0,
                          (unsigned)wdevs[i].cod[2], (unsigned)wdevs[i].cod[1], (unsigned)wdevs[i].cod[0],
                          (wdevs[i].name[0] != '\0') ? wdevs[i].name : "-");
                }
                klogf("[SHELL] bt wrst READY+SCAN m=%u\n", (unsigned)m);
                return 0;
            }
        }
        return -1;
    }
    return shell_bt_diag_cmd(argc, argv);
}
