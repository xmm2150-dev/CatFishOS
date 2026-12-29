/*
 * shell_wifi.c - Shell commands for AR6005G Wi-Fi and IPv4 stack.
 */

#include "shell_priv.h"

#include "delay.h"
#include "mmio.h"
#include "net.h"
#include "wifi.h"
#include "wifi_hw.h"
#include "wifi_svc.h"

static const char *wifi_sec_str(uint8_t sec) {
    if ((sec & (WIFI_SEC_WPA2 | WIFI_SEC_WPA3)) == (WIFI_SEC_WPA2 | WIFI_SEC_WPA3)) {
        return "WPA2/3";
    }
    if ((sec & WIFI_SEC_WPA3) != 0U) {
        return "WPA3";
    }
    if ((sec & WIFI_SEC_WPA2) != 0U) {
        return "WPA2";
    }
    if ((sec & WIFI_SEC_WPA) != 0U) {
        return "WPA";
    }
    if ((sec & WIFI_SEC_PRIVACY) != 0U) {
        return "WEP";
    }
    return "OPEN";
}

static struct wifi_bss s_shell_bss[WIFI_MAX_BSS];

static int wifi_shell_hw_acquire(int require_off) {
    int rc = wifi_svc_hw_try_lock(require_off);
    if (rc == WIFI_SVC_BUSY) {
        klogf("[SHELL] wifi busy\n");
        return -1;
    }
    if (rc != WIFI_SVC_OK) {
        klogf("[SHELL] err: run 'wifi off' before raw SPI/HW commands\n");
        return -1;
    }
    return 0;
}

static void wifi_shell_hw_release(void) {
    wifi_svc_hw_unlock();
}

static void wifi_print_bss_list(const struct wifi_bss *list, uint32_t n) {
    for (uint32_t i = 0U; i < n; i++) {
        const char *ssid = (list[i].ssid[0] != '\0') ? list[i].ssid : "<hidden>";
        klogf("[SHELL]  #%u %uMHz %ddBm %s %x:%x:%x:%x:%x:%x %s\n",
              (unsigned)i, (unsigned)list[i].freq_mhz,
              (int)list[i].rssi_dbm,
              wifi_sec_str(list[i].sec_flags),
              (unsigned)list[i].bssid[0], (unsigned)list[i].bssid[1],
              (unsigned)list[i].bssid[2], (unsigned)list[i].bssid[3],
              (unsigned)list[i].bssid[4], (unsigned)list[i].bssid[5],
              ssid);
    }
}

static int wifi_shell_raw_is_cmd(int argc, char *argv[]) {
    if (argc < 2) {
        return 0;
    }
    const char *c = argv[1];
    return str_eq(c, "mux") || str_eq(c, "spi") || str_eq(c, "up") ||
           str_eq(c, "down") || str_eq(c, "wmi") || str_eq(c, "reg") ||
           str_eq(c, "erd") || str_eq(c, "ewr") || str_eq(c, "wrd") ||
           str_eq(c, "bmi");
}

static int wifi_shell_raw_exec(int argc, char *argv[]) {
    if (argc == 3 && str_eq(argv[1], "mux")) {
        int en;
        if (str_eq(argv[2], "on")) {
            en = 1;
        } else if (str_eq(argv[2], "off")) {
            en = 0;
        } else {
            klogf("[SHELL] err: wifi mux [on|off]\n");
            return -1;
        }
        wifi_usif2_set_pinmux(en);
        struct wifi_usif2_regs r;
        wifi_usif2_dump_regs(&r);
        klogf("[SHELL] wifi mux=%s pcl51=%x pcl52=%x pcl53_int=%x pcl54=%x pcl61=%x\n",
              en ? "on" : "off",
              (unsigned)r.pcl51, (unsigned)r.pcl52,
              (unsigned)r.pcl53_int, (unsigned)r.pcl54, (unsigned)r.pcl61);
        return 0;
    }
    if (argc >= 3 && str_eq(argv[1], "spi") && str_eq(argv[2], "init")) {
        uint32_t div = 16U;
        if (argc == 4 && (parse_u32_dec(argv[3], &div) != 0 || div == 0U || div > 511U)) {
            klogf("[SHELL] err: wifi spi init [1..511]\n");
            return -1;
        }
        int rc = wifi_usif2_spi_init(div);
        struct wifi_usif2_regs r;
        wifi_usif2_dump_regs(&r);
        klogf("[SHELL] wifi spi init div=%u rc=%d clc_cnt=%x clc_stat=%x fcfg=%x mode=%x prtc=%x mrps=%x bgr=%x fdiv=%x\n",
              (unsigned)div, rc, (unsigned)r.stat, (unsigned)r.id,
              (unsigned)r.mode_cfg, (unsigned)r.fifo_stat_110,
              (unsigned)r.tx_fifo_ctrl, (unsigned)r.mrps_ctrl,
              (unsigned)r.bgr, (unsigned)r.fdiv_cfg);
        return (rc == WIFI_OK) ? 0 : -1;
    }
    if (argc == 4 && str_eq(argv[1], "spi") && str_eq(argv[2], "xfer")) {
        const char *hs = argv[3];
        uint8_t tx[16];
        uint8_t rx[16];
        uint32_t n = 0U;
        while (hs[0] != '\0') {
            if (hs[1] == '\0' || n >= 16U) {
                klogf("[SHELL] err: wifi spi xfer <2..32 hex chars>\n");
                return -1;
            }
            char pair[3] = { hs[0], hs[1], '\0' };
            uint32_t bv = 0U;
            if (parse_u32_hex(pair, &bv) != 0 || bv > 0xFFU) {
                klogf("[SHELL] err: wifi spi xfer <hex>\n");
                return -1;
            }
            tx[n] = (uint8_t)bv;
            rx[n] = 0U;
            n++;
            hs += 2;
        }
        if (n == 0U) {
            klogf("[SHELL] err: wifi spi xfer <hex>\n");
            return -1;
        }
        int rc = wifi_usif2_spi_xfer(tx, rx, n);
        struct wifi_usif2_regs r;
        wifi_usif2_dump_regs(&r);
        char hexbuf[33];
        static const char hd[] = "0123456789abcdef";
        for (uint32_t i = 0U; i < n; i++) {
            hexbuf[i * 2U]      = hd[(rx[i] >> 4) & 0xFU];
            hexbuf[i * 2U + 1U] = hd[rx[i] & 0xFU];
        }
        hexbuf[n * 2U] = '\0';
        klogf("[SHELL] wifi spi xfer n=%u rc=%d rx=%s f44=%x stat=%x id=%x\n",
              (unsigned)n, rc, hexbuf,
              (unsigned)r.fifo_stat_44, (unsigned)r.stat, (unsigned)r.id);
        return (rc == WIFI_OK) ? 0 : -1;
    }
    if (argc == 2 && str_eq(argv[1], "up")) {
        int rc = wifi_ar6k_power_up(16U);
        uint16_t wr = 0U, rd = 0U, cfg = 0U, st = 0U, ic = 0U;
        if (rc == WIFI_OK) {
            (void)wifi_ar6k_reg_read(AR6K_SPI_REG_WRBUF_SPC, &wr);
            (void)wifi_ar6k_reg_read(AR6K_SPI_REG_RDBUF_AVA, &rd);
            (void)wifi_ar6k_reg_read(AR6K_SPI_REG_CONFIG, &cfg);
            (void)wifi_ar6k_reg_read(AR6K_SPI_REG_STATUS, &st);
            (void)wifi_ar6k_reg_read(AR6K_SPI_REG_INTR_CAUSE, &ic);
        }
        klogf("[SHELL] wifi up rc=%d wrbuf=%x rdbuf=%x cfg=%x st=%x intr=%x\n",
              rc, (unsigned)wr, (unsigned)rd, (unsigned)cfg, (unsigned)st, (unsigned)ic);
        return (rc == WIFI_OK) ? 0 : -1;
    }
    if (argc == 2 && str_eq(argv[1], "down")) {
        int rc = wifi_ar6k_power_down();
        klogf("[SHELL] wifi down rc=%d\n", rc);
        return (rc == WIFI_OK) ? 0 : -1;
    }
    if (argc >= 3 && str_eq(argv[1], "wmi")) {
        uint32_t cmd_id = 0U;
        if (parse_u32_hex(argv[2], &cmd_id) != 0 || cmd_id > 0xFFFFU) {
            klogf("[SHELL] err: wifi wmi <cmdid_hex> [b0 b1 ...]\n");
            return -1;
        }
        uint8_t body[32];
        uint16_t blen = 0U;
        for (int i = 3; i < argc; i++) {
            uint32_t bv = 0U;
            if (blen >= sizeof(body) || parse_u32_hex(argv[i], &bv) != 0 || bv > 0xFFU) {
                klogf("[SHELL] err: wifi wmi <cmdid_hex> [b0 b1 ...]\n");
                return -1;
            }
            body[blen++] = (uint8_t)bv;
        }
        int rc = wifi_wmi_raw_cmd((uint16_t)cmd_id, body, blen);
        klogf("[SHELL] wifi wmi cmd=%x len=%u rc=%d\n",
              (unsigned)cmd_id, (unsigned)blen, rc);
        return (rc == WIFI_OK) ? 0 : -1;
    }
    if ((argc == 3 || argc == 4) && str_eq(argv[1], "reg")) {
        uint32_t reg = 0U, val = 0U;
        if (parse_u32_hex(argv[2], &reg) != 0 || reg > 0x3FFFU) {
            klogf("[SHELL] err: wifi reg <hex_reg> [hex_val]\n");
            return -1;
        }
        if (argc == 3) {
            uint16_t out = 0U;
            int rc = wifi_ar6k_reg_read((uint16_t)reg, &out);
            klogf("[SHELL] ar6k[%x]=%x rc=%d\n", (unsigned)reg, (unsigned)out, rc);
            return (rc == WIFI_OK) ? 0 : -1;
        }
        if (parse_u32_hex(argv[3], &val) != 0 || val > 0xFFFFU) {
            klogf("[SHELL] err: wifi reg <hex_reg> <hex_val>\n");
            return -1;
        }
        int rc = wifi_ar6k_reg_write((uint16_t)reg, (uint16_t)val);
        klogf("[SHELL] ar6k[%x]<-%x rc=%d\n", (unsigned)reg, (unsigned)val, rc);
        return (rc == WIFI_OK) ? 0 : -1;
    }
    if (argc == 3 && str_eq(argv[1], "spi") && str_eq(argv[2], "info")) {
        uint16_t r_dma = 0U, r_wr = 0U, r_rd = 0U, r_cfg = 0U, r_st = 0U, r_ic = 0U, r_ie = 0U;
        int rc = 0;
        rc |= wifi_ar6k_reg_read(AR6K_SPI_REG_DMA_SIZE, &r_dma);
        rc |= wifi_ar6k_reg_read(AR6K_SPI_REG_WRBUF_SPC, &r_wr);
        rc |= wifi_ar6k_reg_read(AR6K_SPI_REG_RDBUF_AVA, &r_rd);
        rc |= wifi_ar6k_reg_read(AR6K_SPI_REG_CONFIG, &r_cfg);
        rc |= wifi_ar6k_reg_read(AR6K_SPI_REG_STATUS, &r_st);
        rc |= wifi_ar6k_reg_read(AR6K_SPI_REG_INTR_CAUSE, &r_ic);
        rc |= wifi_ar6k_reg_read(AR6K_SPI_REG_INTR_EN, &r_ie);
        klogf("[SHELL] ar6k rc=%d dma=%x wrbuf=%x rdbuf=%x cfg=%x st=%x ic=%x ie=%x\n",
              rc, (unsigned)r_dma, (unsigned)r_wr, (unsigned)r_rd,
              (unsigned)r_cfg, (unsigned)r_st, (unsigned)r_ic, (unsigned)r_ie);
        return (rc == WIFI_OK) ? 0 : -1;
    }
    if (argc == 3 && str_eq(argv[1], "spi") && str_eq(argv[2], "dump")) {
        int rc = 0;
        for (uint32_t row = 0U; row < 2U; row++) {
            uint16_t v[8];
            for (uint32_t i = 0U; i < 8U; i++) {
                v[i] = 0U;
                rc |= wifi_ar6k_reg_read((uint16_t)((row * 8U + i) << 8), &v[i]);
            }
            klogf("[SHELL] ar6k %x00..%x00: %x %x %x %x %x %x %x %x\n",
                  (unsigned)(row * 8U), (unsigned)(row * 8U + 7U),
                  (unsigned)v[0], (unsigned)v[1], (unsigned)v[2], (unsigned)v[3],
                  (unsigned)v[4], (unsigned)v[5], (unsigned)v[6], (unsigned)v[7]);
        }
        return (rc == WIFI_OK) ? 0 : -1;
    }
    if ((argc == 3 || argc == 4) && str_eq(argv[1], "erd")) {
        uint32_t addr = 0U, len = 4U;
        if (parse_u32_hex(argv[2], &addr) != 0 || addr > 0x3FFFU ||
            (argc == 4 && (parse_u32_dec(argv[3], &len) != 0 || len == 0U || len > 16U))) {
            klogf("[SHELL] err: wifi erd <hex_addr> [1..16]\n");
            return -1;
        }
        uint8_t buf[16];
        for (uint32_t i = 0U; i < len; i++) {
            buf[i] = 0U;
        }
        int rc = wifi_ar6k_ext_read((uint16_t)addr, buf, len);
        char hexbuf[33];
        static const char hd[] = "0123456789abcdef";
        for (uint32_t i = 0U; i < len; i++) {
            hexbuf[i * 2U]      = hd[(buf[i] >> 4) & 0xFU];
            hexbuf[i * 2U + 1U] = hd[buf[i] & 0xFU];
        }
        hexbuf[len * 2U] = '\0';
        klogf("[SHELL] ar6k ext[%x] n=%u rc=%d data=%s\n",
              (unsigned)addr, (unsigned)len, rc, hexbuf);
        return (rc == WIFI_OK) ? 0 : -1;
    }
    if (argc == 4 && str_eq(argv[1], "ewr")) {
        uint32_t addr = 0U;
        if (parse_u32_hex(argv[2], &addr) != 0 || addr > 0x3FFFU) {
            klogf("[SHELL] err: wifi ewr <hex_addr> <hex_bytes>\n");
            return -1;
        }
        const char *hs = argv[3];
        uint8_t buf[16];
        uint32_t n = 0U;
        while (hs[0] != '\0') {
            if (hs[1] == '\0' || n >= 16U) {
                klogf("[SHELL] err: wifi ewr <hex_addr> <2..32 hex chars>\n");
                return -1;
            }
            char pair[3] = { hs[0], hs[1], '\0' };
            uint32_t bv = 0U;
            if (parse_u32_hex(pair, &bv) != 0 || bv > 0xFFU) {
                klogf("[SHELL] err: wifi ewr <hex_addr> <hex_bytes>\n");
                return -1;
            }
            buf[n++] = (uint8_t)bv;
            hs += 2;
        }
        int rc = wifi_ar6k_ext_write((uint16_t)addr, buf, n);
        klogf("[SHELL] ar6k ewr[%x] n=%u rc=%d\n", (unsigned)addr, (unsigned)n, rc);
        return (rc == WIFI_OK) ? 0 : -1;
    }
    if (argc == 3 && str_eq(argv[1], "wrd")) {
        uint32_t addr = 0U;
        if (parse_u32_hex(argv[2], &addr) != 0) {
            klogf("[SHELL] err: wifi wrd <hex_addr32>\n");
            return -1;
        }
        uint8_t ab[4] = {
            (uint8_t)(addr & 0xFFU), (uint8_t)((addr >> 8) & 0xFFU),
            (uint8_t)((addr >> 16) & 0xFFU), (uint8_t)((addr >> 24) & 0xFFU)
        };
        uint8_t db[4] = { 0U, 0U, 0U, 0U };
        int rc = wifi_ar6k_ext_write(0x047CU, ab, 4U);
        if (rc == WIFI_OK) {
            rc = wifi_ar6k_ext_read(0x0474U, db, 4U);
        }
        uint32_t val = (uint32_t)db[0] | ((uint32_t)db[1] << 8) |
                       ((uint32_t)db[2] << 16) | ((uint32_t)db[3] << 24);
        klogf("[SHELL] ar6k mem[%x]=%x rc=%d\n", (unsigned)addr, (unsigned)val, rc);
        return (rc == WIFI_OK) ? 0 : -1;
    }
    if (argc == 2 && str_eq(argv[1], "bmi")) {
        uint32_t ver = 0U, type = 0U, raw0 = 0U;
        int rc = wifi_ar6k_bmi_get_target_info(&ver, &type, &raw0);
        klogf("[SHELL] ar6k bmi rc=%d raw0=%x ver=%x type=%u\n",
              rc, (unsigned)raw0, (unsigned)ver, (unsigned)type);
        return (rc == WIFI_OK) ? 0 : -1;
    }
    return 1;
}

int shell_cmd_wifi(int argc, char *argv[]) {
    int is_diag = (argc == 2 && str_eq(argv[1], "diag"));
    if (argc == 1 || (argc == 2 && str_eq(argv[1], "status")) || is_diag) {
        struct wifi_state st;
        wifi_get_state(&st);
        klogf("[SHELL] wifi state=%u ops=%u usif=%x ok=%u id=%x ver=%x type=%u bss=%u tx=%u rx=%u\n",
              (unsigned)st.link_state,
              (unsigned)st.has_ops,
              (unsigned)WIFI_USIF_BASE,
              (unsigned)st.usif.bus_ok,
              (unsigned)st.usif.id,
              (unsigned)st.target_version,
              (unsigned)st.target_type,
              (unsigned)st.bss_count,
              (unsigned)st.tx_cmds,
              (unsigned)st.rx_events);
        klogf("[SHELL] wifi mac=%x:%x:%x:%x:%x:%x cred=%u csz=%u sw=%x reg=%x err=%x/%u\n",
              (unsigned)st.mac_addr[0], (unsigned)st.mac_addr[1],
              (unsigned)st.mac_addr[2], (unsigned)st.mac_addr[3],
              (unsigned)st.mac_addr[4], (unsigned)st.mac_addr[5],
              (unsigned)st.htc_credits,
              (unsigned)st.htc_credit_sz,
              (unsigned)st.wmi_sw_version,
              (unsigned)st.regdomain,
              (unsigned)st.last_wmi_err_cmd,
              (unsigned)st.last_wmi_err_code);
        klogf("[SHELL] wifi assoc=%u eapol=%u erx=%u etx=%u ptk=%u gtk=%u drx=%u dtx=%u eth=%x last=%x disconn=%u pmode=%u/%u\n",
              (unsigned)st.assoc_ok, (unsigned)st.eapol_state,
              (unsigned)st.eapol_rx_count, (unsigned)st.eapol_tx_count,
              (unsigned)st.key_ptk_ok, (unsigned)st.key_gtk_ok,
              (unsigned)st.data_rx_frames, (unsigned)st.data_tx_frames,
              (unsigned)st.last_rx_ethertype, (unsigned)st.last_rx_wmi_id,
              (unsigned)st.last_disconn_reason, (unsigned)st.power_mode,
              (unsigned)wifi_svc_get_pm_policy());
        struct net_state nst;
        net_get_state(&nst);
        char sip[16], smask[16], sgw[16], sdns[16];
        net_fmt_ip4(nst.ip, sip, sizeof(sip));
        net_fmt_ip4(nst.mask, smask, sizeof(smask));
        net_fmt_ip4(nst.gw, sgw, sizeof(sgw));
        net_fmt_ip4(nst.dns, sdns, sizeof(sdns));
        klogf("[SHELL] wifi ip=%s mask=%s gw=%s dns=%s dhcp=%u arp=%u rx=%u tx=%u\n",
              sip, smask, sgw, sdns, (unsigned)nst.dhcp_state,
              (unsigned)nst.arp_entries, (unsigned)nst.rx_ip, (unsigned)nst.tx_ip);
        if (nst.ip6_ll_valid || nst.ip6_global_valid || nst.ip6_ll_state != 0U) {
            char s6ll[NET_IP6_STR_MAX], s6g[NET_IP6_STR_MAX];
            net_fmt_ip6(nst.ip6_ll, s6ll, sizeof(s6ll));
            net_fmt_ip6(nst.ip6_global, s6g, sizeof(s6g));
            klogf("[SHELL] wifi ip6=%s(v=%u) ll=%s(v=%u)\n",
                  s6g, (unsigned)nst.ip6_global_valid, s6ll, (unsigned)nst.ip6_ll_valid);
        }
        if (!is_diag) {
            return 0;
        }
        struct wifi_usif2_regs r;
        wifi_usif2_dump_regs(&r);
        klogf("[SHELL] usif2 clc=%x stat=%x id=%x swcid=%x mode=%x prtc=%x mrps=%x tps=%x\n",
              (unsigned)r.clc, (unsigned)r.stat, (unsigned)r.id, (unsigned)r.swcid,
              (unsigned)r.mode_cfg, (unsigned)r.prtc_cfg,
              (unsigned)r.mrps_ctrl, (unsigned)r.tps_ctrl);
        klogf("[SHELL] usif2 f44=%x imsc=%x fcfg=%x fctrl=%x f110=%x txf=%x cs=%x brg=%x bgr=%x fdiv=%x\n",
              (unsigned)r.fifo_stat_44, (unsigned)r.imsc, (unsigned)r.fifo_cfg,
              (unsigned)r.fifo_ctrl, (unsigned)r.fifo_stat_110,
              (unsigned)r.tx_fifo_ctrl, (unsigned)r.cs_cfg,
              (unsigned)r.brg_cfg, (unsigned)r.bgr, (unsigned)r.fdiv_cfg);
        klogf("[SHELL] wifi pcl39=%x pcl51=%x pcl52=%x pcl53_int=%x pcl54=%x pcl61=%x scu10b4=%x scu10b8=%x scu10bc=%x\n",
              (unsigned)rd32(0xE48000BCU), (unsigned)r.pcl51, (unsigned)r.pcl52,
              (unsigned)r.pcl53_int, (unsigned)r.pcl54, (unsigned)r.pcl61,
              (unsigned)rd32(0xE49010B4U), (unsigned)rd32(0xE49010B8U),
              (unsigned)rd32(0xE49010BCU));
        return 0;
    }
    if (argc == 2 && str_eq(argv[1], "ip")) {
        struct wifi_state st;
        struct net_state nst;
        wifi_get_state(&st);
        net_get_state(&nst);
        char sip[16], smask[16], sgw[16], sdns[16];
        net_fmt_ip4(nst.ip, sip, sizeof(sip));
        net_fmt_ip4(nst.mask, smask, sizeof(smask));
        net_fmt_ip4(nst.gw, sgw, sizeof(sgw));
        net_fmt_ip4(nst.dns, sdns, sizeof(sdns));
        klogf("[SHELL] net ip=%s mask=%s gw=%s dns=%s dhcp=%u lease=%us mac=%x:%x:%x:%x:%x:%x\n",
              sip, smask, sgw, sdns, (unsigned)nst.dhcp_state, (unsigned)nst.lease_s,
              (unsigned)st.mac_addr[0], (unsigned)st.mac_addr[1],
              (unsigned)st.mac_addr[2], (unsigned)st.mac_addr[3],
              (unsigned)st.mac_addr[4], (unsigned)st.mac_addr[5]);
        klogf("[SHELL] net arp=%u(%u/%u) ip=%u/%u ip6=%u/%u icmp=%u/%u icmp6=%u/%u udp=%u/%u tcp=%u/%u(st=%u)\n",
              (unsigned)nst.arp_entries, (unsigned)nst.rx_arp, (unsigned)nst.tx_arp,
              (unsigned)nst.rx_ip, (unsigned)nst.tx_ip,
              (unsigned)nst.rx_ip6, (unsigned)nst.tx_ip6,
              (unsigned)nst.rx_icmp, (unsigned)nst.tx_icmp,
              (unsigned)nst.rx_icmp6, (unsigned)nst.tx_icmp6,
              (unsigned)nst.rx_udp, (unsigned)nst.tx_udp,
              (unsigned)nst.rx_tcp, (unsigned)nst.tx_tcp, (unsigned)nst.tcp_state);
        char s6ll[NET_IP6_STR_MAX], s6g[NET_IP6_STR_MAX], s6d[NET_IP6_STR_MAX];
        net_fmt_ip6(nst.ip6_ll, s6ll, sizeof(s6ll));
        net_fmt_ip6(nst.ip6_global, s6g, sizeof(s6g));
        net_fmt_ip6(nst.ip6_dns, s6d, sizeof(s6d));
        klogf("[SHELL] net ip6=%s(st=%x) ll=%s(st=%x) dns6=%s(v=%u)\n",
              s6g, (unsigned)nst.ip6_global_state,
              s6ll, (unsigned)nst.ip6_ll_state,
              s6d, (unsigned)nst.ip6_dns_valid);
        return 0;
    }
    if (argc == 2 && str_eq(argv[1], "dhcp")) {
        if (!wifi_svc_is_running()) {
            klogf("[SHELL] net dhcp requires wifi_svc\n");
            return -1;
        }
        int rc = wifi_svc_dhcp();
        klogf("[SHELL] wifi dhcp %s\n", (rc == WIFI_SVC_OK) ? "started" : ((rc == WIFI_SVC_BUSY) ? "busy" : "err"));
        return (rc == WIFI_SVC_OK) ? 0 : -1;
    }
    if ((argc == 3 || argc == 4) && str_eq(argv[1], "ping")) {
        if (!wifi_svc_is_running()) {
            klogf("[SHELL] net ping requires wifi_svc\n");
            return -1;
        }
        uint32_t cnt = 4U;
        if (argc == 4 && (parse_u32_dec(argv[3], &cnt) != 0 || cnt == 0U || cnt > 10U)) {
            klogf("[SHELL] err: wifi ping <host> [1..10]\n");
            return -1;
        }
        int rc = wifi_svc_ping(argv[2], cnt);
        klogf("[SHELL] wifi ping %s\n", (rc == WIFI_SVC_OK) ? "started" : ((rc == WIFI_SVC_BUSY) ? "busy" : "err"));
        return (rc == WIFI_SVC_OK) ? 0 : -1;
    }
    if ((argc == 3 || argc == 4) && str_eq(argv[1], "ping6")) {
        if (!wifi_svc_is_running()) {
            klogf("[SHELL] net ping6 requires wifi_svc\n");
            return -1;
        }
        uint32_t cnt = 4U;
        if (argc == 4 && (parse_u32_dec(argv[3], &cnt) != 0 || cnt == 0U || cnt > 10U)) {
            klogf("[SHELL] err: wifi ping6 <host> [1..10]\n");
            return -1;
        }
        int rc = wifi_svc_ping6(argv[2], cnt);
        klogf("[SHELL] wifi ping6 %s\n", (rc == WIFI_SVC_OK) ? "started" : ((rc == WIFI_SVC_BUSY) ? "busy" : "err"));
        return (rc == WIFI_SVC_OK) ? 0 : -1;
    }
    if (argc == 3 && str_eq(argv[1], "dns")) {
        if (!wifi_svc_is_running()) {
            klogf("[SHELL] net dns requires wifi_svc\n");
            return -1;
        }
        int rc = wifi_svc_dns(argv[2]);
        klogf("[SHELL] wifi dns %s\n", (rc == WIFI_SVC_OK) ? "started" : ((rc == WIFI_SVC_BUSY) ? "busy" : "err"));
        return (rc == WIFI_SVC_OK) ? 0 : -1;
    }
    if (argc == 3 && str_eq(argv[1], "dns6")) {
        if (!wifi_svc_is_running()) {
            klogf("[SHELL] net dns6 requires wifi_svc\n");
            return -1;
        }
        int rc = wifi_svc_dns6(argv[2]);
        klogf("[SHELL] wifi dns6 %s\n", (rc == WIFI_SVC_OK) ? "started" : ((rc == WIFI_SVC_BUSY) ? "busy" : "err"));
        return (rc == WIFI_SVC_OK) ? 0 : -1;
    }
    if ((argc == 3 || argc == 4) && str_eq(argv[1], "http")) {
        if (!wifi_svc_is_running()) {
            klogf("[SHELL] net http requires wifi_svc\n");
            return -1;
        }
        const char *path = (argc == 4) ? argv[3] : "/";
        int rc = wifi_svc_http(argv[2], path);
        klogf("[SHELL] wifi http %s\n", (rc == WIFI_SVC_OK) ? "started" : ((rc == WIFI_SVC_BUSY) ? "busy" : "err"));
        return (rc == WIFI_SVC_OK) ? 0 : -1;
    }
    if ((argc == 2 || argc == 3) && str_eq(argv[1], "pm")) {
        if (!wifi_svc_is_running()) {
            klogf("[SHELL] wifi pm requires wifi_svc\n");
            return -1;
        }
        if (argc == 3) {
            uint32_t pol = WIFI_PM_AUTO;
            if (str_eq(argv[2], "auto")) {
                pol = WIFI_PM_AUTO;
            } else if (str_eq(argv[2], "low")) {
                pol = WIFI_PM_LOW;
            } else if (str_eq(argv[2], "perf")) {
                pol = WIFI_PM_PERF;
            } else {
                klogf("[SHELL] err: wifi pm [auto|low|perf]\n");
                return -1;
            }
            if (wifi_svc_set_pm_policy(pol) != WIFI_SVC_OK) {
                klogf("[SHELL] wifi pm err\n");
                return -1;
            }
        }
        struct wifi_state st;
        wifi_get_state(&st);
        uint32_t pol = wifi_svc_get_pm_policy();
        klogf("[SHELL] wifi pm policy=%s(%u) chip_mode=%u\n",
              (pol == WIFI_PM_PERF) ? "perf" : ((pol == WIFI_PM_LOW) ? "low" : "auto"),
              (unsigned)pol, (unsigned)st.power_mode);
        return 0;
    }
    if (argc == 2 && str_eq(argv[1], "probe")) {
        struct wifi_usif_probe p;
        int rc = wifi_probe_usif(&p);
        klogf("[SHELL] wifi usif2=%x rc=%d ok=%u clc=%x con=%x id=%x stat=%x fifo=%x bgr=%x/%x\n",
              (unsigned)WIFI_USIF_BASE, rc,
              (unsigned)p.bus_ok,
              (unsigned)p.clc, (unsigned)p.con, (unsigned)p.id,
              (unsigned)p.stat, (unsigned)p.fifo_ctrl,
              (unsigned)p.bgr_run, (unsigned)p.bgr);
        return 0;
    }
    if ((argc == 2 || argc == 3) && str_eq(argv[1], "poll")) {
        uint32_t wait_ms = 200U;
        if (argc == 3 && (parse_u32_dec(argv[2], &wait_ms) != 0 || wait_ms > 5000U)) {
            klogf("[SHELL] err: wifi poll [0..5000]\n");
            return -1;
        }
        if (wifi_shell_hw_acquire(0) != 0) {
            return -1;
        }
        int total = 0;
        uint32_t elapsed = 0U;
        for (;;) {
            int prc = wifi_poll(16U);
            if (prc < 0) {
                total = prc;
                break;
            }
            total += prc;
            if (elapsed >= wait_ms) {
                break;
            }
            platform_mdelay(20U);
            elapsed += 20U;
        }
        struct wifi_state st;
        wifi_get_state(&st);
        wifi_shell_hw_release();
        klogf("[SHELL] wifi poll rc=%d state=%u bss=%u rx=%u err=%x/%u\n",
              total, (unsigned)st.link_state, (unsigned)st.bss_count,
              (unsigned)st.rx_events, (unsigned)st.last_wmi_err_cmd,
              (unsigned)st.last_wmi_err_code);
        return (total >= 0) ? 0 : -1;
    }
    if (argc == 2 && str_eq(argv[1], "bss")) {
        uint32_t n = wifi_get_bss_list(s_shell_bss, WIFI_MAX_BSS);
        klogf("[SHELL] wifi bss count=%u\n", (unsigned)n);
        wifi_print_bss_list(s_shell_bss, n);
        return 0;
    }
    if ((argc == 2 || argc == 3) && str_eq(argv[1], "scan")) {
        const char *target = (argc == 3) ? argv[2] : NULL;
        if (wifi_svc_is_running()) {
            int rc = wifi_svc_scan(target);
            if (rc == WIFI_SVC_BUSY) {
                klogf("[SHELL] wifi busy\n");
                return -1;
            }
            if (rc != WIFI_SVC_OK) {
                klogf("[SHELL] wifi scan rc=%d\n", rc);
                return -1;
            }
            klogf("[SHELL] wifi scan started\n");
            return 0;
        }
        int rc = wifi_scan_ssid(WMI_LONG_SCAN, target);
        if (rc != WIFI_OK) {
            klogf("[SHELL] wifi scan rc=%d\n", rc);
            return -1;
        }
        struct wifi_state st;
        wifi_get_state(&st);
        for (uint32_t elapsed = 0U; elapsed < 6000U; elapsed += 5U) {
            platform_mdelay(5U);
            (void)wifi_poll(32U);
            wifi_get_state(&st);
            if (st.link_state != WIFI_STATE_SCANNING) {
                break;
            }
        }
        uint32_t n = wifi_get_bss_list(s_shell_bss, WIFI_MAX_BSS);
        klogf("[SHELL] wifi scan done state=%u bss=%u\n", (unsigned)st.link_state, (unsigned)n);
        wifi_print_bss_list(s_shell_bss, n);
        return 0;
    }
    if ((argc == 3 || argc == 4) && str_eq(argv[1], "connect")) {
        const char *pass = (argc == 4) ? argv[3] : NULL;
        if (wifi_svc_is_running()) {
            int rc = wifi_svc_connect(argv[2], pass);
            if (rc == WIFI_SVC_BUSY) {
                klogf("[SHELL] wifi busy\n");
                return -1;
            }
            if (rc != WIFI_SVC_OK) {
                klogf("[SHELL] wifi connect rc=%d\n", rc);
                return -1;
            }
            klogf("[SHELL] wifi connect started\n");
            return 0;
        }
        int rc = (pass == NULL)
                     ? wifi_connect_open(argv[2], 0U)
                     : wifi_connect_wpa2_psk_passphrase(argv[2], pass, 0U);
        if (rc != WIFI_OK) {
            klogf("[SHELL] wifi connect rc=%d\n", rc);
            return -1;
        }
        struct wifi_state st;
        wifi_get_state(&st);
        for (uint32_t elapsed = 0U; elapsed < 10000U; elapsed += 20U) {
            platform_mdelay(20U);
            (void)wifi_poll(16U);
            wifi_get_state(&st);
            if (st.link_state == WIFI_STATE_CONNECTED ||
                st.link_state != WIFI_STATE_CONNECTING) {
                break;
            }
        }
        klogf("[SHELL] wifi connect state=%u freq=%u bssid=%x:%x:%x:%x:%x:%x disconn=%u err=%x/%u\n",
              (unsigned)st.link_state, (unsigned)st.conn_freq_mhz,
              (unsigned)st.conn_bssid[0], (unsigned)st.conn_bssid[1],
              (unsigned)st.conn_bssid[2], (unsigned)st.conn_bssid[3],
              (unsigned)st.conn_bssid[4], (unsigned)st.conn_bssid[5],
              (unsigned)st.last_disconn_reason,
              (unsigned)st.last_wmi_err_cmd, (unsigned)st.last_wmi_err_code);
        return (st.link_state == WIFI_STATE_CONNECTED) ? 0 : -1;
    }
    if (argc == 2 && str_eq(argv[1], "disconnect")) {
        if (wifi_svc_is_running()) {
            int rc = wifi_svc_disconnect();
            if (rc == WIFI_SVC_BUSY) {
                klogf("[SHELL] wifi busy\n");
                return -1;
            }
            if (rc != WIFI_SVC_OK) {
                klogf("[SHELL] wifi disconnect rc=%d\n", rc);
                return -1;
            }
            klogf("[SHELL] wifi disconnect started\n");
            return 0;
        }
        int rc = wifi_disconnect();
        if (rc == WIFI_OK) {
            platform_mdelay(50U);
            (void)wifi_poll(16U);
        }
        klogf("[SHELL] wifi disconnect rc=%d\n", rc);
        return (rc == WIFI_OK) ? 0 : -1;
    }
    if (argc == 2 && str_eq(argv[1], "off")) {
        if (wifi_svc_is_running()) {
            int rc = wifi_svc_off();
            if (rc == WIFI_SVC_BUSY) {
                klogf("[SHELL] wifi busy\n");
                return -1;
            }
            if (rc != WIFI_SVC_OK) {
                klogf("[SHELL] wifi off rc=%d\n", rc);
                return -1;
            }
            klogf("[SHELL] wifi off started\n");
            return 0;
        }
        int rc = wifi_power_off();
        klogf("[SHELL] wifi off rc=%d\n", rc);
        return (rc == WIFI_OK) ? 0 : -1;
    }
    if (argc == 2 && str_eq(argv[1], "regs")) {
        struct wifi_usif2_regs r;
        wifi_usif2_dump_regs(&r);
        klogf("[SHELL] usif2 clc=%x stat=%x id=%x swcid=%x mode=%x prtc=%x mrps=%x tps=%x\n",
              (unsigned)r.clc, (unsigned)r.stat, (unsigned)r.id, (unsigned)r.swcid,
              (unsigned)r.mode_cfg, (unsigned)r.prtc_cfg,
              (unsigned)r.mrps_ctrl, (unsigned)r.tps_ctrl);
        klogf("[SHELL] usif2 f44=%x imsc=%x fcfg=%x fctrl=%x f110=%x txf=%x cs=%x brg=%x bgr=%x fdiv=%x\n",
              (unsigned)r.fifo_stat_44, (unsigned)r.imsc, (unsigned)r.fifo_cfg,
              (unsigned)r.fifo_ctrl, (unsigned)r.fifo_stat_110,
              (unsigned)r.tx_fifo_ctrl, (unsigned)r.cs_cfg,
              (unsigned)r.brg_cfg, (unsigned)r.bgr, (unsigned)r.fdiv_cfg);
        klogf("[SHELL] wifi pcl51=%x pcl52=%x pcl53_int=%x pcl54=%x pcl61=%x\n",
              (unsigned)r.pcl51, (unsigned)r.pcl52,
              (unsigned)r.pcl53_int, (unsigned)r.pcl54, (unsigned)r.pcl61);
        return 0;
    }
    if (wifi_shell_raw_is_cmd(argc, argv)) {
        int require_off = !str_eq(argv[1], "wmi");
        if (wifi_shell_hw_acquire(require_off) != 0) {
            return -1;
        }
        int rrc = wifi_shell_raw_exec(argc, argv);
        wifi_shell_hw_release();
        if (rrc != 1) {
            return rrc;
        }
    }
    if ((argc == 2 || argc == 3) && str_eq(argv[1], "boot")) {
        uint32_t mode = 0U;
        if (argc == 3 && (parse_u32_dec(argv[2], &mode) != 0 || mode > 3U)) {
            klogf("[SHELL] err: wifi boot [0..3]\n");
            return -1;
        }
        if (wifi_svc_is_running()) {
            int rc = wifi_svc_boot(mode);
            if (rc == WIFI_SVC_BUSY) {
                klogf("[SHELL] wifi busy\n");
                return -1;
            }
            if (rc != WIFI_SVC_OK) {
                klogf("[SHELL] wifi boot rc=%d\n", rc);
                return -1;
            }
            klogf("[SHELL] wifi boot m=%u started\n", (unsigned)mode);
            return 0;
        }
        struct wifi_boot_diag d;
        int rc = wifi_ar6k_boot_fw(mode, &d);
        uint16_t wr = 0U, rd = 0U, st16 = 0U, ic = 0U;
        (void)wifi_ar6k_reg_read(AR6K_SPI_REG_WRBUF_SPC, &wr);
        (void)wifi_ar6k_reg_read(AR6K_SPI_REG_RDBUF_AVA, &rd);
        (void)wifi_ar6k_reg_read(AR6K_SPI_REG_STATUS, &st16);
        (void)wifi_ar6k_reg_read(AR6K_SPI_REG_INTR_CAUSE, &ic);
        struct wifi_state st;
        wifi_get_state(&st);
        klogf("[SHELL] wifi boot m=%u rc=%d stage=%u detail=%x ver=%x type=%u state=%u cred=%u eid=%u wr=%x rd=%x st=%x ic=%x\n",
              (unsigned)mode, rc, (unsigned)d.stage, (unsigned)d.detail, (unsigned)d.ver, (unsigned)d.type,
              (unsigned)st.link_state, (unsigned)st.htc_credits, (unsigned)st.wmi_ctrl_eid,
              (unsigned)wr, (unsigned)rd, (unsigned)st16, (unsigned)ic);
        klogf("[SHELL] wifi chk bd=%x be=%x cal=%x/%x app=%x pat=%x opt=%x/%x/%x/%x fail=%x\n",
              (unsigned)d.bd_addr, (unsigned)d.be_addr,
              (unsigned)d.cal_word0, (unsigned)d.cal_ext,
              (unsigned)d.app_word0, (unsigned)d.pat_word0,
              (unsigned)d.hi_opt0, (unsigned)d.opt_s4, (unsigned)d.opt_s5, (unsigned)d.hi_opt,
              (unsigned)d.hi_fail);
        klogf("[SHELL] wifi reg4k 40c4=%x 180c0=%x 4028=%x 4000=%x pll=%x i0=%x i4=%x i8=%x c450=%x ha=%x he=%x fb=%u\n",
              (unsigned)d.r40c4, (unsigned)d.r180c0,
              (unsigned)d.r4028, (unsigned)d.r4000,
              (unsigned)d.r1c284,
              (unsigned)d.int0400, (unsigned)d.int0404, (unsigned)d.int0408,
              (unsigned)d.c450, (unsigned)d.hi_app, (unsigned)d.hi_end, (unsigned)d.bmi_rx_fb);
        if (rc == WIFI_OK) {
            klogf("[SHELL] wifi ready blk=%x clk=%u mac=%x:%x:%x:%x:%x:%x\n",
                  (unsigned)d.hi_blk_sz, (unsigned)d.hi_refclk,
                  (unsigned)st.mac_addr[0], (unsigned)st.mac_addr[1],
                  (unsigned)st.mac_addr[2], (unsigned)st.mac_addr[3],
                  (unsigned)st.mac_addr[4], (unsigned)st.mac_addr[5]);
        } else {
            klogf("[SHELL] wifi boot failed rc=%d stage=%u detail=%x\n",
                  rc, (unsigned)d.stage, (unsigned)d.detail);
        }
        return (rc == WIFI_OK) ? 0 : -1;
    }
    klogf("[SHELL] err: usage: wifi [status|ip|dhcp|ping <host> [n]|ping6 <host> [n]|dns <host>|dns6 <host>|http <host> [path]|probe|poll [ms]|regs|mux on|off|up|down|reg <r> [v]|erd <a> [n]|ewr <a> <hex>|wrd <a32>|bmi|boot [0..3]|spi info|spi dump|spi init [div]|spi xfer <hex>|scan [ssid]|bss|connect <ssid> [pass]|disconnect|off]\n");
    return -1;
}
