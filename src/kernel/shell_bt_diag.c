/*
 * shell_bt_diag.c - Diagnostic and HCI/BCSP shell subcommands for CSR8810 BT.
 */
#include "shell_priv.h"

#include "bt.h"
#include "delay.h"
#include "mmio.h"
#include "time.h"

int shell_bt_diag_cmd(int argc, char *argv[]) {
    if (argc == 2 && str_eq(argv[1], "dump")) {
        struct bt_soc_regs sr;
        struct bt_state st;
        bt_dump_soc_regs(&sr);
        bt_get_state(&st);
        klogf("[SHELL] bt scu800: %x %x %x\n",
              (unsigned)sr.scu_800[0], (unsigned)sr.scu_800[1], (unsigned)sr.scu_800[2]);
        for (uint32_t row = 0U; row < 3U; row++) {
            uint32_t base = row * 4U;
            klogf("[SHELL] bt scu10%x: %x %x %x %x\n",
                  (unsigned)(0xA0U + base * 4U),
                  (unsigned)sr.scu_10a0[base], (unsigned)sr.scu_10a0[base + 1U],
                  (unsigned)sr.scu_10a0[base + 2U], (unsigned)sr.scu_10a0[base + 3U]);
        }
        klogf("[SHELL] bt scu20a8: %x %x %x %x pmu_afe: %x %x\n",
              (unsigned)sr.scu_20a8[0], (unsigned)sr.scu_20a8[1],
              (unsigned)sr.scu_20a8[2], (unsigned)sr.scu_20a8[3],
              (unsigned)sr.pmu_afe[0], (unsigned)sr.pmu_afe[1]);
        klogf("[SHELL] bt pcl67..74: %x %x %x %x %x %x %x %x\n",
              (unsigned)sr.pcl[0], (unsigned)sr.pcl[1], (unsigned)sr.pcl[2], (unsigned)sr.pcl[3],
              (unsigned)sr.pcl[4], (unsigned)sr.pcl[5], (unsigned)sr.pcl[6], (unsigned)sr.pcl[7]);

        uint8_t pmu_regs[32];
        int prc = bt_pmu_read_regs(0U, pmu_regs, sizeof(pmu_regs));
        if (prc == BT_OK) {
            shell_bt_log_hex("max8985+00", pmu_regs, 16U);
            shell_bt_log_hex("max8985+10", pmu_regs + 16U, 16U);
        } else {
            klogf("[SHELL] bt max8985 rc=%d\n", prc);
        }

        if (st.bcsp_synced != 0U) {
            uint16_t bid = 0U, cv = 0U, ftrim = 0U, ldr = 0U, rnd = 0U, parg = 0U, farg = 0U;
            uint32_t clk0 = 0U, clk1 = 0U;
            int bid_rc = bt_bccmd_get_u16(BT_BCCMD_VAR_BUILDID, &bid);
            int cv_rc  = bt_bccmd_get_u16(BT_BCCMD_VAR_CHIPVER, &cv);
            int ft_rc  = bt_bccmd_get_u16(BT_BCCMD_VAR_ANA_FTRIM, &ftrim);
            int ld_rc  = bt_bccmd_get_u16(BT_BCCMD_VAR_BUILDID_LOADER, &ldr);
            int c0_rc  = bt_bccmd_get_u32(BT_BCCMD_VAR_CLOCK, &clk0);
            platform_mdelay(100U);
            int c1_rc  = bt_bccmd_get_u32(BT_BCCMD_VAR_CLOCK, &clk1);
            int rnd_rc = bt_bccmd_get_u16(BT_BCCMD_VAR_RAND, &rnd);
            int pa_rc  = bt_bccmd_get_u16(BT_BCCMD_VAR_PANIC_ARG, &parg);
            int fa_rc  = bt_bccmd_get_u16(BT_BCCMD_VAR_FAULT_ARG, &farg);
            klogf("[SHELL] bt bccmd bid=%u(%d) cv=%x(%d) ftrim=%x(%d) ldr=%u(%d) parg=%x(%d) farg=%x(%d)\n",
                  (unsigned)bid, bid_rc, (unsigned)cv, cv_rc,
                  (unsigned)ftrim, ft_rc, (unsigned)ldr, ld_rc,
                  (unsigned)parg, pa_rc, (unsigned)farg, fa_rc);
            klogf("[SHELL] bt clk=%x->%x(d=%u,rc=%d/%d) rnd=%x(rc=%d)\n",
                  (unsigned)clk0, (unsigned)clk1, (unsigned)(clk1 - clk0),
                  c0_rc, c1_rc, (unsigned)rnd, rnd_rc);

            uint16_t keys[128];
            uint32_t nkeys = 0U;
            uint16_t cur = 0U;
            while (nkeys < 128U) {
                uint16_t next = 0U;
                int krc = bt_bccmd_ps_next(cur, 0x0000U, &next);
                if (krc != BT_OK || next == 0U || next <= cur) {
                    break;
                }
                keys[nkeys++] = next;
                cur = next;
            }
            for (uint32_t i = 0U; i < nkeys; i += 16U) {
                klogf("[SHELL] bt pskeys(%u):", (unsigned)nkeys);
                for (uint32_t j = 0U; j < 16U && (i + j) < nkeys; j++) {
                    klogf(" %x", (unsigned)keys[i + j]);
                }
                klogf("\n");
            }
            if (nkeys == 0U) {
                klogf("[SHELL] bt pskeys(0)\n");
            }
        }
        return 0;
    }
    if ((argc == 2 || argc == 4) && str_eq(argv[1], "pio")) {
        if (argc == 4) {
            uint32_t dir = 0U, val = 0U;
            if (parse_u32_hex(argv[2], &dir) != 0 || dir > 0xFFFFU ||
                parse_u32_hex(argv[3], &val) != 0 || val > 0xFFFFU) {
                klogf("[SHELL] err: bt pio [dir_hex val_hex]\n");
                return -1;
            }
            int drc = bt_bccmd_set_u16(BT_BCCMD_VAR_PIO_DIR, (uint16_t)dir);
            int vrc = bt_bccmd_set_u16(BT_BCCMD_VAR_PIO, (uint16_t)val);
            klogf("[SHELL] bt pio set dir=%x(%d) val=%x(%d)\n",
                  (unsigned)dir, drc, (unsigned)val, vrc);
        }
        uint16_t rdir = 0U, rval = 0U;
        int drc = bt_bccmd_get_u16(BT_BCCMD_VAR_PIO_DIR, &rdir);
        int vrc = bt_bccmd_get_u16(BT_BCCMD_VAR_PIO, &rval);
        klogf("[SHELL] bt pio dir=%x(%d) val=%x(%d)\n",
              (unsigned)rdir, drc, (unsigned)rval, vrc);
        return (drc == BT_OK && vrc == BT_OK) ? 0 : -1;
    }
    if (argc == 2 && str_eq(argv[1], "hcird")) {
        static const struct { uint16_t op; const char *name; } ops[] = {
            { 0x0C19U, "scan_en" },
            { 0x0C1BU, "page_act" },
            { 0x0C1DU, "inq_act" },
            { 0x0C23U, "cod" },
            { 0x0C58U, "inq_txp" },
            { 0x1003U, "feat" },
        };
        uint8_t evt[32];
        for (uint32_t i = 0U; i < (uint32_t)(sizeof(ops) / sizeof(ops[0])); i++) {
            uint32_t elen = 0U;
            int rc = bt_bcsp_hci_cmd(ops[i].op, NULL, 0U,
                                     evt, sizeof(evt), &elen, 500U);
            klogf("[SHELL] bt hci %s(0x%x) rc=%d n=%u:",
                  ops[i].name, (unsigned)ops[i].op, rc, (unsigned)elen);
            for (uint32_t j = 0U; j < elen && j < 16U; j++) {
                klogf(" %x", (unsigned)evt[j]);
            }
            klogf("\n");
        }
        return 0;
    }
    if (argc == 3 && str_eq(argv[1], "psget")) {
        uint32_t key = 0U;
        if (parse_u32_hex(argv[2], &key) != 0 || key > 0xFFFFU) {
            klogf("[SHELL] err: bt psget <key_hex>\n");
            return -1;
        }
        uint16_t words[8];
        uint16_t n = 0U;
        int rc = bt_bccmd_get_pskey((uint16_t)key, words, 8U, &n);
        klogf("[SHELL] bt psget %x rc=%d n=%u:", (unsigned)key, rc, (unsigned)n);
        for (uint16_t i = 0U; i < n; i++) {
            klogf(" %x", (unsigned)words[i]);
        }
        klogf("\n");
        return (rc == BT_OK) ? 0 : -1;
    }
    if (argc == 3 && str_eq(argv[1], "vis")) {
        int on = str_eq(argv[2], "on") ? 1 : (str_eq(argv[2], "off") ? 0 : -1);
        if (on < 0) {
            klogf("[SHELL] err: bt vis <on|off>\n");
            return -1;
        }
        int rc = bt_set_discoverable(on);
        klogf("[SHELL] bt vis=%s rc=%d\n", on ? "on" : "off", rc);
        if (rc != BT_OK) {
            struct bt_state st;
            bt_get_state(&st);
            klogf("[SHELL] bt err op=%x st=%x txs=%u rxa=%u lpkt ch=%u rel=%u seq=%u ack=%u len=%u\n",
                  (unsigned)st.last_hci_opcode, (unsigned)st.last_hci_status,
                  (unsigned)st.tx_seq, (unsigned)st.rx_ack,
                  (unsigned)st.last_pkt_ch, (unsigned)st.last_pkt_rel,
                  (unsigned)st.last_pkt_seq, (unsigned)st.last_pkt_ack,
                  (unsigned)st.last_pkt_len);
            if (st.last_pkt_len > 0U) {
                shell_bt_log_hex("pkt", st.last_pkt_data,
                           (st.last_pkt_len > 16U) ? 16U : (uint32_t)st.last_pkt_len);
            }
        }
        return (rc == BT_OK) ? 0 : -1;
    }
    if (argc >= 3 && str_eq(argv[1], "name")) {
        char name_buf[BT_NAME_MAX];
        uint32_t pos = 0U;
        for (int i = 2; i < argc && pos < BT_NAME_MAX - 1U; i++) {
            if (i > 2 && pos < BT_NAME_MAX - 1U) {
                name_buf[pos++] = ' ';
            }
            for (const char *p = argv[i]; *p != '\0' && pos < BT_NAME_MAX - 1U; p++) {
                name_buf[pos++] = *p;
            }
        }
        name_buf[pos] = '\0';
        int rc = bt_set_local_name(name_buf);
        klogf("[SHELL] bt name=\"%s\" rc=%d\n", name_buf, rc);
        return (rc == BT_OK) ? 0 : -1;
    }
    if ((argc == 2 || argc == 3) && str_eq(argv[1], "scan")) {
        uint32_t dur = 4U;
        if (argc == 3 && (parse_u32_dec(argv[2], &dur) != 0 || dur == 0U || dur > 10U)) {
            klogf("[SHELL] err: bt scan [1..10]\n");
            return -1;
        }
        static struct bt_scan_dev devs[BT_SCAN_MAX_DEVS];
        uint32_t count = 0U;
        int rc = bt_scan((uint8_t)dur, devs, BT_SCAN_MAX_DEVS, &count);
        klogf("[SHELL] bt scan rc=%d count=%u\n", rc, (unsigned)count);
        if (rc != BT_OK) {
            struct bt_state st;
            struct bt_usif3_regs r;
            bt_get_state(&st);
            bt_usif3_dump_regs(&r);
            klogf("[SHELL] bt err op=%x st=%x txs=%u rxa=%u unexp=%u ris=%x lpkt ch=%u rel=%u seq=%u ack=%u len=%u\n",
                  (unsigned)st.last_hci_opcode, (unsigned)st.last_hci_status,
                  (unsigned)st.tx_seq, (unsigned)st.rx_ack,
                  (unsigned)st.unexp_count, (unsigned)r.ris,
                  (unsigned)st.last_pkt_ch, (unsigned)st.last_pkt_rel,
                  (unsigned)st.last_pkt_seq, (unsigned)st.last_pkt_ack,
                  (unsigned)st.last_pkt_len);
            if (st.unexp_count > 0U) {
                shell_bt_log_unexp(&st);
            }
            if (st.last_raw_len > 0U) {
                shell_bt_log_hex("scan_rx", st.last_raw, st.last_raw_len);
            }
            if (st.last_pkt_len > 0U) {
                shell_bt_log_hex("pkt", st.last_pkt_data,
                           (st.last_pkt_len > 16U) ? 16U : (uint32_t)st.last_pkt_len);
            }
        }
        for (uint32_t i = 0U; i < count && i < BT_SCAN_MAX_DEVS; i++) {
            klogf("[SHELL] bt #%u %x:%x:%x:%x:%x:%x rssi=%d cod=%x%x%x name=%s\n",
                  (unsigned)i,
                  (unsigned)devs[i].bd_addr[5], (unsigned)devs[i].bd_addr[4],
                  (unsigned)devs[i].bd_addr[3], (unsigned)devs[i].bd_addr[2],
                  (unsigned)devs[i].bd_addr[1], (unsigned)devs[i].bd_addr[0],
                  devs[i].has_rssi ? (int)devs[i].rssi : 0,
                  (unsigned)devs[i].cod[2], (unsigned)devs[i].cod[1], (unsigned)devs[i].cod[0],
                  (devs[i].name[0] != '\0') ? devs[i].name : "-");
        }
        return (rc == BT_OK) ? 0 : -1;
    }
    if ((argc == 2 || argc == 3) && str_eq(argv[1], "init")) {
        uint32_t prtc_extra = BT_PRTC_CODE_8E1;
        if (argc == 3 && parse_u32_hex(argv[2], &prtc_extra) != 0) {
            klogf("[SHELL] err: bt init [prtc_extra_hex]\n");
            return -1;
        }
        int rc = bt_usif3_uart_init_stock(prtc_extra);
        struct bt_usif3_regs r;
        bt_usif3_dump_regs(&r);
        klogf("[SHELL] bt init rc=%d stat=%x scu10bc=%x mode=%x prtc=%x brg=%x bgr=%x fdiv=%x tmo=%x\n",
              rc, (unsigned)r.clc_stat, (unsigned)r.scu_10bc, (unsigned)r.mode_cfg,
              (unsigned)r.prtc_cfg, (unsigned)r.brg_cfg, (unsigned)r.bgr,
              (unsigned)r.fdiv_cfg, (unsigned)r.tmo_cfg);
        return (rc == BT_OK) ? 0 : -1;
    }
    if (argc == 3 && str_eq(argv[1], "pwr")) {
        int on = str_eq(argv[2], "on") ? 1 : (str_eq(argv[2], "off") ? 0 : -1);
        if (on < 0) {
            klogf("[SHELL] err: bt pwr <on|off>\n");
            return -1;
        }
        int rc = bt_power_en(on);
        klogf("[SHELL] bt pwr=%s rc=%d\n", on ? "on" : "off", rc);
        return (rc == BT_OK) ? 0 : -1;
    }
    if ((argc == 2 || argc == 3) && str_eq(argv[1], "probe")) {
        uint32_t prtc_extra = BT_PRTC_8E1;
        if (argc == 3 && parse_u32_hex(argv[2], &prtc_extra) != 0) {
            klogf("[SHELL] err: bt probe [prtc_extra_hex]\n");
            return -1;
        }
        struct bt_probe_result res;
        int rc = bt_probe(&res, prtc_extra);
        klogf("[SHELL] bt probe rc=%d pwr=%u uart=%u prof=%u bcsp=%u h4=%u pmu=%x->%x\n",
              rc, (unsigned)res.powered, (unsigned)res.uart_ok, (unsigned)res.baud_profile,
              (unsigned)res.bcsp_sync_ok, (unsigned)res.h4_reset_ok,
              (unsigned)res.regs_before.pmu_gpo, (unsigned)res.regs_after.pmu_gpo);
        klogf("[SHELL] bt probe scu=%x/%x pcl=%x/%x/%x/%x bgr=%x fdiv=%x prtc=%x\n",
              (unsigned)res.regs_after.scu_10b4, (unsigned)res.regs_after.scu_10bc,
              (unsigned)res.regs_after.pcl49, (unsigned)res.regs_after.pcl50,
              (unsigned)res.regs_after.pcl68, (unsigned)res.regs_after.pcl70,
              (unsigned)res.regs_after.bgr, (unsigned)res.regs_after.fdiv_cfg,
              (unsigned)res.regs_after.prtc_cfg);
        shell_bt_log_hex("bcsp_rx", res.bcsp_raw, res.bcsp_raw_len);
        if (!res.bcsp_sync_ok) {
            shell_bt_log_hex("h4_rx", res.h4_raw, res.h4_raw_len);
        }
        return (rc == BT_OK) ? 0 : -1;
    }
    if (argc == 2 && str_eq(argv[1], "sweep")) {
        static const uint32_t mux_pairs[][2] = {
            { 0x2003U, 0x0030U },
            { 0x2033U, 0x2033U },
            { 0x0030U, 0x2003U },
        };
        static const uint32_t prtc_opts[] = { BT_PRTC_8E1, BT_PRTC_8N1, BT_PRTC_8O1 };
        static const uint8_t sync_f[] = { 0xC0U, 0x00U, 0x41U, 0x00U, 0xBEU, 0xDAU, 0xDCU, 0xEDU, 0xEDU, 0xC0U };
        static const uint8_t h4_rst[] = { 0x01U, 0x03U, 0x0CU, 0x00U };
        uint8_t rx[BT_RAW_CAP];
        (void)bt_hw_power_on();
        for (uint32_t prof = 0U; prof < 2U; prof++) {
            for (uint32_t m = 0U; m < 3U; m++) {
                bt_usif3_set_pinmux(1, mux_pairs[m][0], mux_pairs[m][1]);
                for (uint32_t p = 0U; p < 3U; p++) {
                    int irc = (prof == 0U)
                        ? bt_usif3_uart_init_stock((prtc_opts[p] == BT_PRTC_8E1) ? BT_PRTC_CODE_8E1 : prtc_opts[p])
                        : bt_usif3_uart_init(BT_UART_BGR_115200, BT_UART_FDIV_115200, prtc_opts[p]);
                    if (irc != BT_OK) {
                        continue;
                    }
                    bt_uart_flush_rx();
                    (void)bt_uart_write(sync_f, sizeof(sync_f));
                    uint32_t n = bt_uart_read(rx, sizeof(rx), 80U);
                    if (n > 0U) {
                        klogf("[SHELL] bt sweep HIT(bcsp) prof=%u p49=%x p50=%x prtc=%x\n",
                              (unsigned)prof, (unsigned)mux_pairs[m][0], (unsigned)mux_pairs[m][1],
                              (unsigned)(8U | prtc_opts[p]));
                        shell_bt_log_hex("rx", rx, n);
                        return 0;
                    }
                    bt_uart_flush_rx();
                    (void)bt_uart_write(h4_rst, sizeof(h4_rst));
                    n = bt_uart_read(rx, sizeof(rx), 80U);
                    if (n > 0U) {
                        klogf("[SHELL] bt sweep HIT(h4) prof=%u p49=%x p50=%x prtc=%x\n",
                              (unsigned)prof, (unsigned)mux_pairs[m][0], (unsigned)mux_pairs[m][1],
                              (unsigned)(8U | prtc_opts[p]));
                        shell_bt_log_hex("rx", rx, n);
                        return 0;
                    }
                }
            }
        }
        struct bt_usif3_regs r;
        bt_usif3_dump_regs(&r);
        klogf("[SHELL] bt sweep done: no rx (ris=%x f44=%x tps=%x)\n",
              (unsigned)r.ris, (unsigned)r.fifo_stat,
              (unsigned)rd32(USIF3_BASE + USIF3_OFF_TPS_CTRL));
        return -1;
    }
    if (argc == 2 && str_eq(argv[1], "bcsp")) {
        int rc = bt_bcsp_sync(16U);
        if (rc != BT_OK) {
            struct bt_state st;
            bt_get_state(&st);
            klogf("[SHELL] bt bcsp sync failed rc=%d\n", rc);
            shell_bt_log_hex("rx", st.last_raw, st.last_raw_len);
            return -1;
        }
        rc = bt_hci_bringup_info();
        struct bt_state st;
        bt_get_state(&st);
        klogf("[SHELL] bt bcsp ok hci_rc=%d ver=%u rev=%x mfg=%x bd=%x:%x:%x:%x:%x:%x\n",
              rc, (unsigned)st.hci_ver, (unsigned)st.hci_rev, (unsigned)st.mfg_id,
              (unsigned)st.bd_addr[5], (unsigned)st.bd_addr[4], (unsigned)st.bd_addr[3],
              (unsigned)st.bd_addr[2], (unsigned)st.bd_addr[1], (unsigned)st.bd_addr[0]);
        return (rc == BT_OK) ? 0 : -1;
    }
    if (argc >= 3 && str_eq(argv[1], "raw")) {
        uint8_t tx[BT_RAW_CAP];
        uint32_t tx_n = 0U;
        for (int i = 2; i < argc && tx_n < BT_RAW_CAP; i++) {
            uint32_t b = 0U;
            if (parse_u32_hex(argv[i], &b) != 0 || b > 0xFFU) {
                klogf("[SHELL] err: bt raw <hexbyte> ...\n");
                return -1;
            }
            tx[tx_n++] = (uint8_t)b;
        }
        bt_uart_flush_rx();
        int rc = bt_uart_write(tx, tx_n);
        if (rc != BT_OK) {
            klogf("[SHELL] bt raw tx err rc=%d\n", rc);
            return -1;
        }
        uint8_t rx[BT_RAW_CAP];
        uint32_t rx_n = bt_uart_read(rx, sizeof(rx), 200U);
        shell_bt_log_hex("raw_rx", rx, rx_n);
        return 0;
    }
    if ((argc == 3 || argc == 5) && str_eq(argv[1], "mux")) {
        int on = 0;
        if (str_eq(argv[2], "on")) {
            on = 1;
        } else if (str_eq(argv[2], "off")) {
            on = 0;
        } else {
            klogf("[SHELL] err: bt mux <on|off> [pcl49_hex pcl50_hex]\n");
            return -1;
        }
        uint32_t p49 = BT_PCL49_M0_TX;
        uint32_t p50 = BT_PCL50_M0_CTS;
        if (argc == 5 && (parse_u32_hex(argv[3], &p49) != 0 || parse_u32_hex(argv[4], &p50) != 0)) {
            klogf("[SHELL] err: bt mux on <pcl49_hex> <pcl50_hex>\n");
            return -1;
        }
        bt_usif3_set_pinmux(on, p49, p50);
        klogf("[SHELL] bt mux=%s pcl49=%x pcl50=%x\n",
              on ? "on" : "off", (unsigned)rd32(BT_PCL_USIF3_49), (unsigned)rd32(BT_PCL_USIF3_50));
        return 0;
    }
    if ((argc == 3 || argc == 5) && str_eq(argv[1], "reset")) {
#if CATFISHOS_CONFIG_DEVMEM
        uint32_t addr = 0U;
        uint32_t low_v = BT_PCL_RST_LOW;
        uint32_t hi_v  = BT_PCL_RST_HIGH;
        if (parse_u32_hex(argv[2], &addr) != 0) {
            klogf("[SHELL] err: bt reset <pcl_addr_hex> [low_hex hi_hex]\n");
            return -1;
        }
        if (argc == 5 && (parse_u32_hex(argv[3], &low_v) != 0 || parse_u32_hex(argv[4], &hi_v) != 0)) {
            klogf("[SHELL] err: bt reset <pcl_addr_hex> [low_hex hi_hex]\n");
            return -1;
        }
        int rc = bt_pcl_pulse(addr, low_v, hi_v);
        klogf("[SHELL] bt reset pcl=%x %x->%x rc=%d\n",
              (unsigned)addr, (unsigned)low_v, (unsigned)hi_v, rc);
        return (rc == BT_OK) ? 0 : -1;
#else
        klogf("[SHELL] err: bt reset disabled (CONFIG_DEVMEM=0)\n");
        return -1;
#endif
    }
    klogf("[SHELL] err: usage: bt [status|diag|dump|debug|varscan [lo hi]|up|off|wrsttest [0..7]|psget <k>|scan [1..10]|vis <on|off>|name <str>|probe [prtc]|init [prtc]|sweep|bcsp|raw <hex...>|mux <on|off>|reset <pcl> [lo hi]]\n");
    return -1;
}
