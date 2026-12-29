/*
 * shell_bt_diag.c - Diagnostic and HCI/BCSP shell subcommands for CSR8810 BT.
 */
#include "shell_priv.h"

#include "bt.h"
#include "delay.h"
#include "mmio.h"
#include "rtc.h"
#include "time.h"
#include "timer.h"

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
    if ((argc == 2 || argc == 3) && str_eq(argv[1], "clktest")) {
        uint32_t wait_ms = 1000U;
        if (argc == 3 && (parse_u32_dec(argv[2], &wait_ms) != 0 || wait_ms < 100U || wait_ms > 5000U)) {
            klogf("[SHELL] err: bt clktest [100..5000]\n");
            return -1;
        }
        struct bt_state st;
        bt_get_state(&st);
        if (!st.bcsp_synced) {
            klogf("[SHELL] bt clktest err: not synced (run bt up)\n");
            return -1;
        }
        uint32_t c0 = 0U, c1 = 0U;
        struct bt_state s0, s1;
        bt_get_state(&s0);
        uint32_t rtc0 = rtc_subsec();
        uint32_t p0 = timer_poll_read_full();
        uint32_t t0 = uptime_ms();
        int r0 = bt_bccmd_get_u32(BT_BCCMD_VAR_CLOCK, &c0);
        uint32_t t1 = uptime_ms();
        platform_mdelay(wait_ms);
        uint32_t t2 = uptime_ms();
        int r1 = bt_bccmd_get_u32(BT_BCCMD_VAR_CLOCK, &c1);
        uint32_t t3 = uptime_ms();
        uint32_t p1 = timer_poll_read_full();
        uint32_t rtc1 = rtc_subsec();
        bt_get_state(&s1);
        uint32_t d = c1 - c0;
        uint32_t rpc0 = t1 - t0;
        uint32_t slp = t2 - t1;
        uint32_t rpc1 = t3 - t2;
        uint32_t dt_mid = slp + ((rpc0 + rpc1) >> 1);
        uint32_t hz = (dt_mid > 0U && d < 4000000U) ? (d * 1000U) / dt_mid : 0U;
        uint32_t rtc_d = (rtc1 - rtc0) & 0xFFFFU;
        uint32_t poll_ms = (p1 - p0) / 26000U;
        uint16_t ftrim = 0U, farg = 0U;
        (void)bt_bccmd_get_u16(BT_BCCMD_VAR_ANA_FTRIM, &ftrim);
        (void)bt_bccmd_get_u16(BT_BCCMD_VAR_FAULT_ARG, &farg);
        klogf("[SHELL] bt clktest r=%d/%d c=%x->%x d=%u rpc=%u/%ums slp=%ums mid=%ums hz=%u\n",
              r0, r1, (unsigned)c0, (unsigned)c1, (unsigned)d,
              (unsigned)rpc0, (unsigned)rpc1, (unsigned)slp, (unsigned)dt_mid,
              (unsigned)hz);
        klogf("[SHELL] bt clkref poll=%ums rtc_d=%u (tot=%ums) dtx=%u drx=%u dbrx=%u dbad=%u ftrim=%x farg=%x\n",
              (unsigned)poll_ms, (unsigned)rtc_d, (unsigned)(t3 - t0),
              (unsigned)(s1.bcsp_tx_pkts - s0.bcsp_tx_pkts),
              (unsigned)(s1.rx_bytes - s0.rx_bytes),
              (unsigned)(s1.bcsp_rx_pkts - s0.bcsp_rx_pkts),
              (unsigned)(s1.bcsp_bad_hdr - s0.bcsp_bad_hdr),
              (unsigned)ftrim, (unsigned)farg);
        if (s1.bcsp_bad_hdr != s0.bcsp_bad_hdr) {
            uint32_t blen = (s1.last_bad_len > 24U) ? 24U : (uint32_t)s1.last_bad_len;
            klogf("[SHELL] bt bad why=%u len=%u\n",
                  (unsigned)s1.last_bad_reason, (unsigned)s1.last_bad_len);
            shell_bt_log_hex("bad", s1.last_bad_raw, blen);
        }
        return (r0 == BT_OK && r1 == BT_OK) ? 0 : -1;
    }
    if (argc == 4 && str_eq(argv[1], "baud")) {
        uint32_t bgr = 0U, fdiv = 0U;
        if (parse_u32_hex(argv[2], &bgr) != 0 || parse_u32_hex(argv[3], &fdiv) != 0 ||
            bgr == 0U || fdiv > 0x1FFFU) {
            klogf("[SHELL] err: bt baud <bgr_hex> <fdiv_hex>\n");
            return -1;
        }
        int rc = bt_usif3_uart_init(bgr, fdiv, BT_PRTC_8E1);
        klogf("[SHELL] bt baud bgr=%x fdiv=%x rc=%d\n",
              (unsigned)bgr, (unsigned)fdiv, rc);
        return (rc == BT_OK) ? 0 : -1;
    }
    if (argc == 3 && str_eq(argv[1], "prof")) {
        uint32_t prof = 0U;
        if (parse_u32_dec(argv[2], &prof) != 0 || prof > 1U) {
            klogf("[SHELL] err: bt prof <0=code26m|1=romdiv4>\n");
            return -1;
        }
        int rc = (prof == 0U)
                     ? bt_usif3_uart_init_stock(BT_PRTC_CODE_8E1)
                     : bt_usif3_uart_init(BT_UART_BGR_115200,
                                          BT_UART_ROM_FDIV_115200_26M,
                                          BT_PRTC_8E1);
        klogf("[SHELL] bt prof=%u rc=%d brg=%x bgr=%x fdiv=%x tmo=%x prtc=%x\n",
              (unsigned)prof, rc,
              (unsigned)rd32(USIF3_BASE + USIF3_OFF_BRG_CFG),
              (unsigned)rd32(USIF3_BASE + USIF3_OFF_BGR),
              (unsigned)rd32(USIF3_BASE + USIF3_OFF_FDIV_CFG),
              (unsigned)rd32(USIF3_BASE + USIF3_OFF_TMO_CFG),
              (unsigned)rd32(USIF3_BASE + USIF3_OFF_PRTC_CFG));
        return (rc == BT_OK) ? 0 : -1;
    }
    if ((argc == 2 || argc == 3) && str_eq(argv[1], "trace")) {
        /* Raw capture of one BCSP GETREQ(VARID_CLOCK) exchange on USIF3
         * over the full window (no 20 ms idle cutoff) with burst timestamps.
         * Leaves BCSP tx_seq/rx_ack untouched; run 'bt up' afterwards. */
        uint32_t wait_ms = 600U;
        if (argc == 3 && (parse_u32_dec(argv[2], &wait_ms) != 0 || wait_ms < 50U || wait_ms > 1500U)) {
            klogf("[SHELL] err: bt trace [50..1500]\n");
            return -1;
        }
        static const uint8_t req[18] = {
            0x00U, 0x00U, 0x09U, 0x00U, 0x55U, 0x00U, 0x00U, 0x2CU,
            0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
            0x00U, 0x00U
        };
        struct bt_state st;
        bt_get_state(&st);
        if (!st.bcsp_synced) {
            klogf("[SHELL] bt trace err: not synced (run bt up)\n");
            return -1;
        }
        uint8_t frame[64];
        uint32_t flen = bt_bcsp_encode_frame(st.tx_seq, st.rx_ack, 1U,
                                             BT_BCSP_CH_BCCMD, req, 18U,
                                             frame, sizeof(frame));
        uint32_t fstat_pre = rd32(USIF3_BASE + USIF3_OFF_FIFO_STAT);
        uint32_t ris_pre = rd32(USIF3_BASE + USIF3_OFF_RIS);
        uint8_t pre[32];
        uint32_t plen = bt_uart_read(pre, sizeof(pre), 0U);
        bt_uart_flush_rx();
        wr32(USIF3_BASE + USIF3_OFF_ICR, 0xFFFFFFFFU);
        uint32_t t0 = uptime_ms();
        int wrc = bt_uart_write(frame, flen);
        uint32_t ris_tx = rd32(USIF3_BASE + USIF3_OFF_RIS);
        uint32_t fstat_tx = rd32(USIF3_BASE + USIF3_OFF_FIFO_STAT);
        uint8_t raw[128];
        uint32_t b_t[128];
        uint32_t rlen = 0U;
        uint32_t ris_20 = 0U;
        uint32_t fstat_20 = 0U;
        int got_20 = 0;
        while (rlen < sizeof(raw)) {
            uint32_t now = uptime_ms();
            uint32_t el = now - t0;
            if (!got_20 && el >= 20U) {
                ris_20 = rd32(USIF3_BASE + USIF3_OFF_RIS);
                fstat_20 = rd32(USIF3_BASE + USIF3_OFF_FIFO_STAT);
                got_20 = 1;
            }
            if (el >= wait_ms) {
                break;
            }
            uint8_t b = 0U;
            if (bt_uart_read(&b, 1U, 0U) == 1U) {
                raw[rlen] = b;
                b_t[rlen] = el;
                rlen++;
            }
        }
        uint32_t ris = rd32(USIF3_BASE + USIF3_OFF_RIS);
        uint32_t fstat = rd32(USIF3_BASE + USIF3_OFF_FIFO_STAT);
        klogf("[SHELL] bt trace wrc=%d flen=%u rlen=%u fpre=%x rpre=%x ftx=%x f20=%x fend=%x\n",
              wrc, (unsigned)flen, (unsigned)rlen,
              (unsigned)fstat_pre, (unsigned)ris_pre, (unsigned)fstat_tx,
              (unsigned)fstat_20, (unsigned)fstat);
        if (plen > 0U) {
            shell_bt_log_hex("pre", pre, plen);
        }
        klogf("[SHELL] bt trace rtx=%x r20=%x rend=%x brg=%x bgr=%x fdiv=%x tmo=%x prtc=%x\n",
              (unsigned)ris_tx, (unsigned)ris_20, (unsigned)ris,
              (unsigned)rd32(USIF3_BASE + USIF3_OFF_BRG_CFG),
              (unsigned)rd32(USIF3_BASE + USIF3_OFF_BGR),
              (unsigned)rd32(USIF3_BASE + USIF3_OFF_FDIV_CFG),
              (unsigned)rd32(USIF3_BASE + USIF3_OFF_TMO_CFG),
              (unsigned)rd32(USIF3_BASE + USIF3_OFF_PRTC_CFG));
        shell_bt_log_hex("tx", frame, flen);
        uint32_t bstart = 0U;
        while (bstart < rlen) {
            uint32_t bend = bstart + 1U;
            while (bend < rlen && (b_t[bend] - b_t[bend - 1U]) < 5U) {
                bend++;
            }
            klogf("[SHELL] bt burst t=%u..%ums len=%u\n",
                  (unsigned)b_t[bstart], (unsigned)b_t[bend - 1U],
                  (unsigned)(bend - bstart));
            for (uint32_t off = bstart; off < bend; off += 32U) {
                uint32_t n = bend - off;
                if (n > 32U) {
                    n = 32U;
                }
                shell_bt_log_hex("tr", raw + off, n);
            }
            bstart = bend;
        }
        return 0;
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
    if (argc >= 4 && argc <= 7 && str_eq(argv[1], "psset")) {
        uint32_t key = 0U;
        if (parse_u32_hex(argv[2], &key) != 0 || key > 0xFFFFU) {
            klogf("[SHELL] err: bt psset <key_hex> <w0_hex> [w1..w3]\n");
            return -1;
        }
        uint16_t words[4];
        uint16_t n = 0U;
        for (int i = 3; i < argc; i++) {
            uint32_t v = 0U;
            if (parse_u32_hex(argv[i], &v) != 0 || v > 0xFFFFU) {
                klogf("[SHELL] err: bad word '%s'\n", argv[i]);
                return -1;
            }
            words[n++] = (uint16_t)v;
        }
        int rc = bt_bccmd_set_pskey((uint16_t)key, BT_PSSTORE_RAM, words, n);
        klogf("[SHELL] bt psset %x n=%u rc=%d\n", (unsigned)key, (unsigned)n, rc);
        return (rc == BT_OK) ? 0 : -1;
    }
    if (argc == 2 && str_eq(argv[1], "wrst")) {
        struct bt_state s0, st;
        bt_get_state(&s0);
        uint32_t c_pre = 0U, c_post = 0U;
        uint16_t nv_stat = 0U;
        (void)bt_bccmd_get_u32(BT_BCCMD_VAR_CLOCK, &c_pre);
        /* Use prof=1 across WARM_RESET+sync, then switch to prof=0 (CODE_26M)
         * to avoid the post-reset prof=0 RX stall (drx=17, RIS=0x1000). */
        (void)bt_usif3_uart_init(BT_UART_BGR_115200, BT_UART_ROM_FDIV_115200_26M,
                                 BT_PRTC_8E1);
        /* Match stock CODE sub_4007AA10: NO_VARIABLE fence before WARM_RESET. */
        (void)bt_bccmd_get_raw(BT_BCCMD_VAR_NO_VAR, &nv_stat, NULL, 0U, NULL);
        int wrc = bt_bccmd_warm_reset();
        platform_mdelay(250U);
        wr32(USIF3_BASE + USIF3_OFF_ICR, 0xFFFFFFFFU);
        mmio_barrier();
        bt_uart_flush_rx();
        int src = bt_bcsp_sync(16U);
        if (src == BT_OK) {
            (void)bt_usif3_uart_init_stock(BT_PRTC_CODE_8E1);
        }
        bt_get_state(&st);
        uint16_t fe = 0U, fen = 0U;
        int ferc = (src == BT_OK) ? bt_bccmd_get_pskey(0x01FEU, &fe, 1U, &fen) : -1;
        if (src == BT_OK) {
            (void)bt_bccmd_get_u32(BT_BCCMD_VAR_CLOCK, &c_post);
        }
        klogf("[SHELL] bt wrst rc=%d wack=%u sync=%d drx=%u dbad=%u rlen=%u clk=%x->%x 1fe=%x(%d)\n",
              wrc, (unsigned)st.wrst_acked, src,
              (unsigned)(st.rx_bytes - s0.rx_bytes),
              (unsigned)(st.bcsp_bad_hdr - s0.bcsp_bad_hdr),
              (unsigned)st.last_raw_len, (unsigned)c_pre, (unsigned)c_post,
              (unsigned)fe, ferc);
        if (src != BT_OK && st.last_raw_len > 0U) {
            shell_bt_log_hex("wrx", st.last_raw, st.last_raw_len);
        }
        return (wrc == BT_OK && src == BT_OK) ? 0 : -1;
    }
    if (argc == 2 && str_eq(argv[1], "clkkeys")) {
        static const uint16_t keys[] = {
            0x01FEU, 0x01F6U, 0x01EAU, 0x01BFU, 0x01C0U, 0x01C1U, 0x01C2U,
            0x0202U, 0x0246U, 0x0247U, 0x024DU, 0x0251U, 0x0254U, 0x0274U,
            0x0277U, 0x03C3U, 0x0229U, 0x01F9U, 0x003CU, 0x0217U
        };
        uint16_t words[4];
        for (uint32_t i = 0U; i < (uint32_t)(sizeof(keys) / sizeof(keys[0])); i++) {
            uint16_t n = 0U;
            int rc = bt_bccmd_get_pskey(keys[i], words, 4U, &n);
            if (rc == BT_OK && n > 0U) {
                klogf("[SHELL] bt pk %x:", (unsigned)keys[i]);
                for (uint16_t j = 0U; j < n; j++) {
                    klogf(" %x", (unsigned)words[j]);
                }
                klogf("\n");
            }
        }
        return 0;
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
