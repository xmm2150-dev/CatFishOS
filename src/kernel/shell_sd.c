/*
 * shell_sd.c - Shell commands for SDHCI microSD bring-up (CONFIG_SD=1).
 */
#include "shell_priv.h"

#include "sd.h"
#include "delay.h"
#include "mmio.h"

static uint8_t s_sd_sec[SD_BLOCK_SIZE];
static uint8_t s_sd_orig[SD_BLOCK_SIZE];
static uint8_t s_sd_pat[SD_BLOCK_SIZE];

static void sd_dump_hex(uint32_t base_off, const uint8_t *buf, uint32_t len) {
    static const char lut[] = "0123456789abcdef";
    char line[16U * 3U + 1U];
    for (uint32_t off = 0U; off < len; off += 16U) {
        uint32_t n = len - off;
        if (n > 16U) {
            n = 16U;
        }
        uint32_t pos = 0U;
        for (uint32_t i = 0U; i < n; i++) {
            if (i > 0U) {
                line[pos++] = ' ';
            }
            line[pos++] = lut[(buf[off + i] >> 4) & 0x0FU];
            line[pos++] = lut[buf[off + i] & 0x0FU];
        }
        line[pos] = '\0';
        klogf("  %x: %s\n", (unsigned)(base_off + off), line);
    }
}

static uint32_t rd_le32_p(const uint8_t *p) {
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static void sd_print_probe(void) {
    struct sd_regs r;
    sd_probe(&r);
    klogf("[SD] probe (read-only) @0xE1400000:\n");
    klogf("  ver=%x cap=%x cap1=%x pstate=%x\n",
          (unsigned)r.slot_ver, (unsigned)r.capabilities,
          (unsigned)r.capabilities1, (unsigned)r.present_state);
    klogf("  host_pwr=%x clk_rst=%x istat=%x ien=%x sigen=%x\n",
          (unsigned)r.host_pwr_ctrl, (unsigned)r.clk_to_rst,
          (unsigned)r.int_status, (unsigned)r.int_enable,
          (unsigned)r.signal_enable);
    klogf("  scu 10b8=%x 10bc=%x 10c0=%x 10c4=%x 20a8=%x afe220=%x\n",
          (unsigned)r.scu_10b8, (unsigned)r.scu_10bc,
          (unsigned)r.scu_10c0, (unsigned)r.scu_10c4,
          (unsigned)r.scu_20a8, (unsigned)r.pmu_afe_220);
    klogf("  pcl[11..16]=%x %x %x %x %x %x pcl[63]=%x\n",
          (unsigned)r.pcl_11_16[0], (unsigned)r.pcl_11_16[1],
          (unsigned)r.pcl_11_16[2], (unsigned)r.pcl_11_16[3],
          (unsigned)r.pcl_11_16[4], (unsigned)r.pcl_11_16[5],
          (unsigned)r.pcl_63);
}

static void sd_print_info(void) {
    struct sd_info info;
    sd_get_info(&info);
    uint32_t mb = info.block_count >> 11; /* blocks / 2048 */
    klogf("[SD] init=%u mux=%u v2=%u sdhc=%u width=%u ver=%u rca=%x\n",
          (unsigned)info.initialized, (unsigned)info.pinmux_on,
          (unsigned)info.is_v2, (unsigned)info.is_sdhc,
          (unsigned)info.bus_width, (unsigned)info.host_ver,
          (unsigned)info.rca);
    klogf("  clk=%u/%uHz ocr=%x blocks=%u (~%u MiB)\n",
          (unsigned)info.cur_clk_hz, (unsigned)info.base_clk_hz,
          (unsigned)info.ocr, (unsigned)info.block_count, (unsigned)mb);
    klogf("  last_cmd=%u pstate=%x istat=%x err=%d\n",
          (unsigned)info.last_cmd, (unsigned)info.last_pstate,
          (unsigned)info.last_int_stat, (int)info.last_err);
    if (info.initialized) {
        klogf("  cid=%x %x %x %x\n",
              (unsigned)info.cid[3], (unsigned)info.cid[2],
              (unsigned)info.cid[1], (unsigned)info.cid[0]);
    }
}

int shell_cmd_sd(int argc, char *argv[]) {
    if (argc < 2 || str_eq(argv[1], "status")) {
        sd_print_info();
        return 0;
    }
    if (str_eq(argv[1], "probe")) {
        sd_print_probe();
        return 0;
    }
    if (str_eq(argv[1], "mux")) {
        if (argc < 3) {
            klogf("[SD] usage: sd mux <0|1>\n");
            return -1;
        }
        uint32_t on = 0U;
        if (parse_u32_dec(argv[2], &on) != 0 || on > 1U) {
            return -1;
        }
        sd_set_pinmux((int)on);
        klogf("[SD] pinmux=%u\n", (unsigned)on);
        return 0;
    }
    if (str_eq(argv[1], "hwinit")) {
        int rc = sd_hw_init();
        klogf("[SD] hwinit rc=%d\n", rc);
        sd_print_probe();
        return rc;
    }
    if (str_eq(argv[1], "init")) {
        sd_set_pinmux(1);
        int rc = sd_init();
        klogf("[SD] init rc=%d\n", rc);
        sd_print_info();
        return rc;
    }
    if (str_eq(argv[1], "rd")) {
        uint32_t off = 0U;
        if (argc < 3 || parse_u32_hex(argv[2], &off) != 0 || off >= 0x100U) {
            klogf("[SD] usage: sd rd <off_hex>\n");
            return -1;
        }
        klogf("[SD] +0x%x = %x\n", (unsigned)off, (unsigned)rd32(SDMMC_BASE + off));
        return 0;
    }
    if (str_eq(argv[1], "wr")) {
        uint32_t off = 0U, val = 0U;
        if (argc < 4 || parse_u32_hex(argv[2], &off) != 0 ||
            parse_u32_hex(argv[3], &val) != 0 || off >= 0x100U) {
            klogf("[SD] usage: sd wr <off_hex> <val_hex>\n");
            return -1;
        }
        wr32(SDMMC_BASE + off, val);
        klogf("[SD] +0x%x <- %x (rd=%x)\n", (unsigned)off, (unsigned)val,
              (unsigned)rd32(SDMMC_BASE + off));
        return 0;
    }
    if (str_eq(argv[1], "pcl")) {
        uint32_t idx = 0U, val = 0U;
        if (argc < 3 || parse_u32_dec(argv[2], &idx) != 0 || idx >= 0x4BU) {
            klogf("[SD] usage: sd pcl <0..74> [val_hex]\n");
            return -1;
        }
        if (argc >= 4) {
            if (parse_u32_hex(argv[3], &val) != 0) {
                return -1;
            }
            wr32(PCL_REG(idx), val);
        }
        klogf("[SD] pcl[%u] @%x = %x\n", (unsigned)idx,
              (unsigned)PCL_REG(idx), (unsigned)rd32(PCL_REG(idx)));
        return 0;
    }
    if (str_eq(argv[1], "wr16")) {
        uint32_t off = 0U, val = 0U;
        if (argc < 4 || parse_u32_hex(argv[2], &off) != 0 ||
            parse_u32_hex(argv[3], &val) != 0 || off >= 0x100U) {
            klogf("[SD] usage: sd wr16 <off_hex> <val_hex>\n");
            return -1;
        }
        wr16(SDMMC_BASE + off, (uint16_t)val);
        klogf("[SD] +0x%x.h <- %x (rd=%x)\n", (unsigned)off,
              (unsigned)(val & 0xFFFFU), (unsigned)rd32(SDMMC_BASE + (off & ~3U)));
        return 0;
    }
    if (str_eq(argv[1], "afe")) {
        uint32_t val = 0U;
        if (argc >= 3) {
            if (parse_u32_hex(argv[2], &val) != 0) {
                klogf("[SD] usage: sd afe [val_hex]\n");
                return -1;
            }
            wr32(PMU_AFE_BASE + 0x220U, val);
        }
        klogf("[SD] afe220=%x afe224=%x\n",
              (unsigned)rd32(PMU_AFE_BASE + 0x220U),
              (unsigned)rd32(PMU_AFE_BASE + 0x224U));
        return 0;
    }
    if (str_eq(argv[1], "vmmc")) {
        uint32_t on = 0U;
        if (argc < 3 || parse_u32_dec(argv[2], &on) != 0 || on > 1U) {
            klogf("[SD] usage: sd vmmc <0|1>\n");
            return -1;
        }
        sd_set_vmmc((int)on);
        klogf("[SD] vmmc=%u afe220=%x\n", (unsigned)on,
              (unsigned)rd32(PMU_AFE_BASE + 0x220U));
        return 0;
    }
    if (str_eq(argv[1], "scu")) {
        uint32_t off = 0U, val = 0U;
        if (argc < 3 || parse_u32_hex(argv[2], &off) != 0 || off >= 0x2200U) {
            klogf("[SD] usage: sd scu <off_hex> [val_hex]\n");
            return -1;
        }
        if (argc >= 4) {
            if (parse_u32_hex(argv[3], &val) != 0) {
                return -1;
            }
            wr32(SCU_BASE + off, val);
        }
        klogf("[SD] scu+%x = %x\n", (unsigned)off, (unsigned)rd32(SCU_BASE + off));
        return 0;
    }
    if (str_eq(argv[1], "diag")) {
        klogf("[SD] diag scu 10a0=%x 20b0=%x 20b4=%x 0018=%x\n",
              (unsigned)rd32(SCU_BASE + 0x10A0U),
              (unsigned)rd32(SCU_BASE + 0x20B0U),
              (unsigned)rd32(SCU_BASE + 0x20B4U),
              (unsigned)rd32(SCU_BASE + 0x0018U));
        /* Dump SDHCI vendor/extra regs 0x48..0x7F */
        for (uint32_t off = 0x48U; off <= 0x7CU; off += 16U) {
            klogf("  sd+%x: %x %x %x %x\n", (unsigned)off,
                  (unsigned)rd32(SDMMC_BASE + off),
                  (unsigned)rd32(SDMMC_BASE + off + 4U),
                  (unsigned)rd32(SDMMC_BASE + off + 8U),
                  (unsigned)rd32(SDMMC_BASE + off + 12U));
        }
        /* Binary search: test CMD0 with pins DISCONNECTED (0xC100) vs 0x0011,
         * and across power-of-2 dividers (0x80, 0x40, 0x01) + 3.0V power. */
        static const uint32_t tests[5][3] = {
            /* { pcl_val, clk_div_byte, pwr_byte } */
            { 0xC100U, 0x80U, 0x0FU }, /* pins OFF, 187 kHz, 3.3V */
            { 0x0011U, 0x80U, 0x0FU }, /* pins ON,  187 kHz, 3.3V */
            { 0x0011U, 0x40U, 0x0FU }, /* pins ON,  375 kHz, 3.3V */
            { 0x0011U, 0x01U, 0x0FU }, /* pins ON,   24 MHz, 3.3V */
            { 0x0011U, 0x80U, 0x0DU }, /* pins ON,  187 kHz, 3.0V */
        };
        for (uint32_t t = 0U; t < 5U; t++) {
            for (uint32_t i = 0U; i < 6U; i++) {
                wr32(PCL_REG(11U + i), tests[t][0]);
            }
            wr32(PCL_REG(63U), (tests[t][0] == 0xC100U) ? 0xC100U : 0x0002U);
            /* Full reset (with int clk untouched first, then byte write) */
            wr32(SDMMC_BASE + 0x2CU, rd32(SDMMC_BASE + 0x2CU) | 0x02000000U);
            for (uint32_t k = 0U; k < 100000U; k++) {
                if ((rd32(SDMMC_BASE + 0x2CU) & 0x02000000U) == 0U) {
                    break;
                }
            }
            wr8(SDMMC_BASE + 0x2FU, 0x01U);
            for (uint32_t k = 0U; k < 100000U; k++) {
                if ((rd8(SDMMC_BASE + 0x2FU) & 0x01U) == 0U) {
                    break;
                }
            }
            wr32(SDMMC_BASE + 0x28U, (tests[t][2] << 8));
            uint32_t clk = (0x0EU << 16) | (tests[t][1] << 8) | 1U;
            wr32(SDMMC_BASE + 0x2CU, clk);
            for (uint32_t k = 0U; k < 100000U; k++) {
                if ((rd32(SDMMC_BASE + 0x2CU) & 2U) != 0U) {
                    break;
                }
            }
            wr32(SDMMC_BASE + 0x2CU, clk | 6U);
            wr32(SDMMC_BASE + 0x34U, 0xFFFFFE7FU);
            wr32(SDMMC_BASE + 0x38U, 0U);
            wr32(SDMMC_BASE + 0x30U, 0xFFFFFFFFU);
            platform_mdelay(2U);
            uint32_t ps0 = rd32(SDMMC_BASE + 0x24U);
            wr32(SDMMC_BASE + 0x08U, 0U);
            wr16(SDMMC_BASE + 0x0CU, 0U);
            wr16(SDMMC_BASE + 0x0EU, 0U);
            platform_mdelay(5U);
            klogf("  t%u pcl=%x div=%x pwr=%x ps0=%x ps1=%x ist=%x\n",
                  (unsigned)t, (unsigned)tests[t][0], (unsigned)tests[t][1],
                  (unsigned)tests[t][2], (unsigned)ps0,
                  (unsigned)rd32(SDMMC_BASE + 0x24U),
                  (unsigned)rd32(SDMMC_BASE + 0x30U));
        }
        /* Try stock CMD0 with CMD_INHIBIT check and PCL[11] = 0x1011, others 0x0011 */
        wr32(SDMMC_BASE + 0x2CU, rd32(SDMMC_BASE + 0x2CU) | 0x02000000U); /* RST_CMD */
        platform_mdelay(2U);
        wr32(SDMMC_BASE + 0x30U, 0xFFFFFFFFU);
        wr32(PCL_REG(11U), 0x1011U);
        for (uint32_t i = 1U; i < 6U; i++) {
            wr32(PCL_REG(11U + i), 0x0011U);
        }
        wr32(PCL_REG(63U), 0x0002U);
        wr32(SDMMC_BASE + 0x08U, 0U);
        wr16(SDMMC_BASE + 0x0CU, 0U);
        wr16(SDMMC_BASE + 0x0EU, 0U);
        platform_mdelay(5U);
        klogf("  t5 pcl11=1011 ps=%x ist=%x clk=%x\n",
              (unsigned)rd32(SDMMC_BASE + 0x24U),
              (unsigned)rd32(SDMMC_BASE + 0x30U),
              (unsigned)rd32(SDMMC_BASE + 0x2CU));
        /* Also read E480004C..64 and 0xE14000E0..FC */
        klogf("  sd+e0: %x %x %x %x %x %x %x %x\n",
              (unsigned)rd32(SDMMC_BASE + 0xE0U), (unsigned)rd32(SDMMC_BASE + 0xE4U),
              (unsigned)rd32(SDMMC_BASE + 0xE8U), (unsigned)rd32(SDMMC_BASE + 0xECU),
              (unsigned)rd32(SDMMC_BASE + 0xF0U), (unsigned)rd32(SDMMC_BASE + 0xF4U),
              (unsigned)rd32(SDMMC_BASE + 0xF8U), (unsigned)rd32(SDMMC_BASE + 0xFCU));
        return 0;
    }
    if (str_eq(argv[1], "off")) {
        sd_deinit(1);
        klogf("[SD] off\n");
        return 0;
    }
    if (str_eq(argv[1], "clk")) {
        uint32_t khz = 0U;
        if (argc < 3 || parse_u32_dec(argv[2], &khz) != 0 || khz == 0U) {
            klogf("[SD] usage: sd clk <khz>\n");
            return -1;
        }
        int rc = sd_set_clk_hz(khz * 1000U);
        klogf("[SD] clk %ukHz rc=%d\n", (unsigned)khz, rc);
        sd_print_info();
        return rc;
    }
    if (str_eq(argv[1], "width")) {
        uint32_t w = 0U;
        if (argc < 3 || parse_u32_dec(argv[2], &w) != 0 || (w != 1U && w != 4U)) {
            klogf("[SD] usage: sd width <1|4>\n");
            return -1;
        }
        int rc = sd_set_bus_width((uint8_t)w);
        klogf("[SD] width %u rc=%d\n", (unsigned)w, rc);
        return rc;
    }
    if (str_eq(argv[1], "cmd")) {
        uint32_t idx = 0U, arg = 0U, rtype = SD_RESP_R1;
        if (argc < 4 || parse_u32_dec(argv[2], &idx) != 0 ||
            parse_u32_hex(argv[3], &arg) != 0) {
            klogf("[SD] usage: sd cmd <idx> <arg_hex> [rtype]\n");
            return -1;
        }
        if (argc >= 5 && parse_u32_dec(argv[4], &rtype) != 0) {
            return -1;
        }
        uint32_t r[4] = { 0U, 0U, 0U, 0U };
        int rc = sd_raw_cmd((uint8_t)idx, arg, (uint8_t)rtype, r);
        klogf("[SD] CMD%u arg=%x rc=%d r=%x %x %x %x\n",
              (unsigned)idx, (unsigned)arg, rc,
              (unsigned)r[0], (unsigned)r[1], (unsigned)r[2], (unsigned)r[3]);
        return rc;
    }
    if (str_eq(argv[1], "read")) {
        uint32_t lba = 0U, len = 64U;
        if (argc >= 3 && parse_u32_dec(argv[2], &lba) != 0) {
            return -1;
        }
        if (argc >= 4 && parse_u32_dec(argv[3], &len) != 0) {
            return -1;
        }
        if (len > SD_BLOCK_SIZE) {
            len = SD_BLOCK_SIZE;
        }
        int rc = sd_read_blocks(lba, 1U, s_sd_sec);
        klogf("[SD] read lba=%u rc=%d\n", (unsigned)lba, rc);
        if (rc == SD_OK) {
            sd_dump_hex(0U, s_sd_sec, len);
        }
        return rc;
    }
    if (str_eq(argv[1], "mbr")) {
        int rc = sd_read_blocks(0U, 1U, s_sd_sec);
        if (rc != SD_OK) {
            klogf("[SD] mbr read rc=%d\n", rc);
            return rc;
        }
        klogf("[SD] sig=%x%x\n", (unsigned)s_sd_sec[510], (unsigned)s_sd_sec[511]);
        for (uint32_t i = 0U; i < 4U; i++) {
            const uint8_t *e = &s_sd_sec[0x1BEU + i * 16U];
            uint32_t type = e[4];
            uint32_t lba = rd_le32_p(e + 8U);
            uint32_t cnt = rd_le32_p(e + 12U);
            if (type != 0U || cnt != 0U) {
                klogf("  part%u: type=0x%x lba=%u sectors=%u (~%u MiB)\n",
                      (unsigned)i, (unsigned)type, (unsigned)lba,
                      (unsigned)cnt, (unsigned)(cnt >> 11));
            }
        }
        return 0;
    }
    if (str_eq(argv[1], "wrtest")) {
        uint32_t lba = 0U;
        if (argc < 3 || parse_u32_dec(argv[2], &lba) != 0 || lba == 0U) {
            klogf("[SD] usage: sd wrtest <nonzero_lba>\n");
            return -1;
        }
        int rc = sd_read_blocks(lba, 1U, s_sd_orig);
        if (rc != SD_OK) {
            klogf("[SD] wrtest read orig rc=%d\n", rc);
            return rc;
        }
        for (uint32_t i = 0U; i < SD_BLOCK_SIZE; i++) {
            s_sd_pat[i] = (uint8_t)(i ^ 0xA5U);
        }
        rc = sd_write_blocks(lba, 1U, s_sd_pat);
        if (rc != SD_OK) {
            klogf("[SD] wrtest write rc=%d\n", rc);
            return rc;
        }
        rc = sd_read_blocks(lba, 1U, s_sd_sec);
        int match = (rc == SD_OK);
        for (uint32_t i = 0U; match && i < SD_BLOCK_SIZE; i++) {
            if (s_sd_sec[i] != s_sd_pat[i]) {
                match = 0;
            }
        }
        int rrc = sd_write_blocks(lba, 1U, s_sd_orig);
        klogf("[SD] wrtest lba=%u match=%d restore_rc=%d\n",
              (unsigned)lba, match, rrc);
        return (match && rrc == SD_OK) ? 0 : -1;
    }
    klogf("[SD] usage: sd [status|probe|diag|mux|hwinit|init|off|clk|width|cmd|rd|wr|wr16|pcl|scu|afe|vmmc|read|mbr|wrtest]\n");
    return -1;
}
