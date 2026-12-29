/*
 * shell_sd.c - Shell commands for SDHCI microSD (CONFIG_SD=1).
 */
#include "shell_priv.h"

#include "sd.h"
#include "fs.h"
#include "delay.h"
#include "mm.h"
#include "mmio.h"
#include "time.h"

static uint8_t s_sd_sec[SD_BLOCK_SIZE];
static uint8_t s_sd_orig[SD_BLOCK_SIZE];
static uint8_t s_sd_pat[SD_BLOCK_SIZE];
static uint8_t s_sd_bench[8U * SD_BLOCK_SIZE];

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
    struct sd_stats st;
    sd_get_info(&info);
    sd_get_stats(&st);
    uint32_t mb = info.block_count >> 11;
    klogf("[SD] init=%u mux=%u vmmc=%u v2=%u sdhc=%u w=%u hs=%u dma=%u irq=%u ac12=%u cd=%u\n",
          (unsigned)info.initialized, (unsigned)info.pinmux_on,
          (unsigned)info.vmmc_on, (unsigned)info.is_v2,
          (unsigned)info.is_sdhc, (unsigned)info.bus_width,
          (unsigned)info.high_speed, (unsigned)info.dma_mode,
          (unsigned)info.irq_mode, (unsigned)info.acmd12_mode,
          (unsigned)info.card_present);
    klogf("  ver=%u rca=%x clk=%u/%uHz ocr=%x blocks=%u (~%u MiB)\n",
          (unsigned)info.host_ver, (unsigned)info.rca,
          (unsigned)info.cur_clk_hz, (unsigned)info.base_clk_hz,
          (unsigned)info.ocr, (unsigned)info.block_count, (unsigned)mb);
    klogf("  last_cmd=%u pstate=%x istat=%x err=%d\n",
          (unsigned)info.last_cmd, (unsigned)info.last_pstate,
          (unsigned)info.last_int_stat, (int)info.last_err);
    klogf("  stats cmd=%u rd=%u wr=%u pio=%u dma=%u irqs=%u errs=%u\n",
          (unsigned)st.cmd_count, (unsigned)st.rd_blocks, (unsigned)st.wr_blocks,
          (unsigned)st.pio_xfers, (unsigned)st.dma_xfers,
          (unsigned)st.irq_hits, (unsigned)st.errors);
    if (info.initialized) {
        klogf("  cid=%x %x %x %x\n",
              (unsigned)info.cid[3], (unsigned)info.cid[2],
              (unsigned)info.cid[1], (unsigned)info.cid[0]);
    }
}

int shell_cmd_sd(int argc, char *argv[]) {
    if (argc < 2 || str_eq(argv[1], "status") || str_eq(argv[1], "stats")) {
        sd_print_info();
        return 0;
    }
    if (str_eq(argv[1], "probe")) {
        sd_print_probe();
        return 0;
    }
    if (str_eq(argv[1], "detect")) {
        klogf("[SD] card_present=%d\n", sd_card_present());
        return 0;
    }
    if (str_eq(argv[1], "mux")) {
        uint32_t on = 0U;
        if (argc < 3 || parse_u32_dec(argv[2], &on) != 0 || on > 1U) {
            klogf("[SD] usage: sd mux <0|1>\n");
            return -1;
        }
        sd_set_pinmux((int)on);
        klogf("[SD] pinmux=%u\n", (unsigned)on);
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
    if (str_eq(argv[1], "afe")) {
        uint32_t val = 0U;
        if (argc >= 3) {
#if CATFISHOS_CONFIG_DEVMEM
            if (parse_u32_hex(argv[2], &val) != 0) {
                klogf("[SD] usage: sd afe [val_hex]\n");
                return -1;
            }
            wr32(PMU_AFE_BASE + 0x220U, val);
#else
            (void)val;
            klogf("[SD] err: sd afe write disabled (CONFIG_DEVMEM=0)\n");
            return -1;
#endif
        }
        klogf("[SD] afe220=%x afe224=%x\n",
              (unsigned)rd32(PMU_AFE_BASE + 0x220U),
              (unsigned)rd32(PMU_AFE_BASE + 0x224U));
        return 0;
    }
    if (str_eq(argv[1], "dma")) {
        uint32_t on = 0U;
        if (argc < 3 || parse_u32_dec(argv[2], &on) != 0 || on > 1U) {
            klogf("[SD] usage: sd dma <0|1>\n");
            return -1;
        }
        int rc = sd_set_dma_mode((int)on);
        klogf("[SD] dma=%u rc=%d\n", (unsigned)on, rc);
        return rc;
    }
    if (str_eq(argv[1], "irq")) {
        uint32_t on = 0U;
        if (argc < 3 || parse_u32_dec(argv[2], &on) != 0 || on > 1U) {
            klogf("[SD] usage: sd irq <0|1>\n");
            return -1;
        }
        int rc = sd_set_irq_mode((int)on);
        klogf("[SD] irq=%u rc=%d\n", (unsigned)on, rc);
        return rc;
    }
    if (str_eq(argv[1], "hs")) {
        uint32_t on = 0U;
        if (argc < 3 || parse_u32_dec(argv[2], &on) != 0 || on > 1U) {
            klogf("[SD] usage: sd hs <0|1>\n");
            return -1;
        }
        int rc = sd_set_high_speed((int)on);
        klogf("[SD] hs=%u rc=%d\n", (unsigned)on, rc);
        sd_print_info();
        return rc;
    }
    if (str_eq(argv[1], "acmd12")) {
        uint32_t on = 0U;
        if (argc < 3 || parse_u32_dec(argv[2], &on) != 0 || on > 1U) {
            klogf("[SD] usage: sd acmd12 <0|1>\n");
            return -1;
        }
        int rc = sd_set_acmd12_mode((int)on);
        klogf("[SD] acmd12=%u rc=%d\n", (unsigned)on, rc);
        return rc;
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
        if (rc == SD_OK) {
            (void)sd_set_bus_width(4U);
            (void)sd_set_dma_mode(1);
            (void)sd_set_acmd12_mode(1);
            (void)sd_set_irq_mode(1);
            if (sd_set_high_speed(1) != SD_OK) {
                (void)sd_set_clk_hz(24000000U);
            }
        }
        klogf("[SD] init rc=%d\n", rc);
        sd_print_info();
        return rc;
    }
    if (str_eq(argv[1], "off")) {
        sd_deinit(1);
        klogf("[SD] off\n");
        return 0;
    }
    if (str_eq(argv[1], "clk")) {
        uint32_t khz = 0U;
        if (argc < 3 || parse_u32_dec(argv[2], &khz) != 0 || khz == 0U || khz > 4000000U) {
            klogf("[SD] usage: sd clk <1..4000000 khz>\n");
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
        if (argc < 4 || parse_u32_dec(argv[2], &idx) != 0 || idx > 63U ||
            parse_u32_hex(argv[3], &arg) != 0) {
            klogf("[SD] usage: sd cmd <0..63> <arg_hex> [0..6]\n");
            return -1;
        }
        if (argc >= 5 && (parse_u32_dec(argv[4], &rtype) != 0 || rtype > SD_RESP_R7)) {
            klogf("[SD] err: rtype must be 0..6\n");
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
        if (fs_is_mounted()) {
            klogf("[SD] err: unmount filesystem before destructive wrtest\n");
            return -1;
        }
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
    if (str_eq(argv[1], "bench")) {
        uint32_t blocks = 2048U;
        uint32_t max_chunk = 128U;
        int uncached = 0;
        if (argc >= 3 && (parse_u32_dec(argv[2], &blocks) != 0 || blocks == 0U)) {
            klogf("[SD] usage: sd bench [blocks] [chunk_blk] [dma]\n");
            return -1;
        }
        if (argc >= 4 && (parse_u32_dec(argv[3], &max_chunk) != 0 || max_chunk == 0U)) {
            klogf("[SD] usage: sd bench [blocks] [chunk_blk] [dma]\n");
            return -1;
        }
        if (argc >= 5 && str_eq(argv[4], "dma")) {
            uncached = 1;
        }
        if (blocks > 16384U) {
            blocks = 16384U;
        }
        if (max_chunk > 512U) {
            max_chunk = 512U;
        }
        uint8_t *buf = s_sd_bench;
        int dyn = 0;
        if (max_chunk > 8U) {
            uint32_t bytes = max_chunk * SD_BLOCK_SIZE;
            void *p = uncached ? kmalloc_dma(bytes, 32U)
                               : kmalloc_aligned(bytes, 32U);
            if (p != NULL) {
                buf = (uint8_t *)p;
                dyn = 1;
            } else {
                max_chunk = 8U;
                uncached = 0;
            }
        } else {
            uncached = 0;
        }
        struct sd_info info;
        sd_get_info(&info);
        struct sd_stats before, after;
        sd_get_stats(&before);
        uint32_t t0 = uptime_ms();
        uint32_t left = blocks;
        uint32_t lba = 0U;
        int rc = SD_OK;
        while (left > 0U) {
            uint32_t chunk = (left > max_chunk) ? max_chunk : left;
            rc = sd_read_blocks(lba, chunk, buf);
            if (rc != SD_OK) {
                klogf("[SD] bench read lba=%u rc=%d\n", (unsigned)lba, rc);
                break;
            }
            lba += chunk;
            left -= chunk;
        }
        uint32_t dt = uptime_ms() - t0;
        sd_get_stats(&after);
        if (dyn) {
            if (uncached) {
                kfree_dma(buf);
            } else {
                kfree(buf);
            }
        }
        if (rc != SD_OK) {
            return rc;
        }
        uint32_t kb = blocks >> 1;
        uint32_t kbps = (dt > 0U) ? ((kb * 1000U) / dt) : 0U;
        klogf("[SD] bench %u blk (%u KiB) ch=%u %s in %ums -> %u KiB/s\n",
              (unsigned)blocks, (unsigned)kb, (unsigned)max_chunk,
              uncached ? "uncached" : "cached",
              (unsigned)dt, (unsigned)kbps);
        klogf("  hs=%u clk=%uHz dma=%u irq=%u ac12=%u dirqs=%u\n",
              (unsigned)info.high_speed, (unsigned)info.cur_clk_hz,
              (unsigned)info.dma_mode, (unsigned)info.irq_mode,
              (unsigned)info.acmd12_mode,
              (unsigned)(after.irq_hits - before.irq_hits));
        return 0;
    }
    klogf("[SD] usage: sd [status|probe|detect|mux|vmmc|afe|dma|irq|hs|acmd12|hwinit|init|off|clk|width|cmd|read|mbr|wrtest|bench]\n");
    return -1;
}
