/*
 * shell.c - interactive USB debug shell over IPC_PORT_SHELL.
 *
 * Domain handlers live in shell_media.c, shell_wifi.c, and shell_bt.c.
 * Host builds compile with -DCATFISHOS_HOST_TEST to unit-test parsing,
 * dispatch, and argument bounds under ASan/UBSan.
 */

#include "shell_priv.h"

#include "delay.h"
#include "dwc2.h"
#include "fbcon.h"
#include "i2c.h"
#include "icu.h"
#include "ipc.h"
#include "kpd.h"
#include "lcd.h"
#include "mm.h"
#include "mmio.h"
#include "mmu.h"
#include "pm.h"
#include "pmu.h"
#include "rtc.h"
#include "thread.h"
#include "time.h"
#include "timer.h"
#include "tsp.h"
#include "ui_host.h"
#if CATFISHOS_CONFIG_SELFTEST
#include "usrtest.h"
#endif

#include <stdint.h>

static char   s_line_buf[SHELL_LINE_MAX];
static size_t s_line_len;
static int    s_line_overflow;

#ifdef CATFISHOS_HOST_TEST
extern uint32_t host_test_read_cpsr(void);
extern uint32_t host_test_read_sctlr(void);

static uint32_t shell_read_cpsr(void) {
    return host_test_read_cpsr();
}
static uint32_t shell_read_sctlr(void) {
    return host_test_read_sctlr();
}
#else
static uint32_t shell_read_cpsr(void) {
    uint32_t cpsr;
    __asm__ volatile ("mrs %0, cpsr" : "=r" (cpsr));
    return cpsr;
}
static uint32_t shell_read_sctlr(void) {
    return cp15_read_c1();
}
#endif

struct shell_cmd {
    const char *name;
    const char *usage;
    const char *desc;
    int (*fn)(int argc, char *argv[]);
    uint8_t min_argc;
    uint8_t max_argc;
};

static int cmd_help(int argc, char *argv[]);

static int parse_i2c_bus(const char *name, enum i2c_bus *out) {
    if (str_eq(name, "tsp")) {
        *out = I2C_BUS_TSP;
        return 0;
    }
    if (str_eq(name, "pmu")) {
        *out = I2C_BUS_PMU;
        return 0;
    }
    return -1;
}

static int cmd_i2c(int argc, char *argv[]) {
    if (argc < 2) {
        klogf("[SHELL] err: usage: i2c <tsp|pmu> | i2c scan <bus> | i2c rd/wr ...\n");
        return -1;
    }
    enum i2c_bus bus = I2C_BUS_TSP;
    if (argc == 2) {
        if (parse_i2c_bus(argv[1], &bus) != 0) {
            klogf("[SHELL] err: bus must be tsp or pmu\n");
            return -1;
        }
        uint32_t scl = 0U, sda = 0U;
        (void)i2c_line_state(bus, &scl, &sda);
        klogf("[SHELL] i2c %s scl=%x sda=%x\n", argv[1], (unsigned)scl, (unsigned)sda);
        return 0;
    }
    if (str_eq(argv[1], "scan") && argc == 3) {
        if (parse_i2c_bus(argv[2], &bus) != 0) {
            klogf("[SHELL] err: bus must be tsp or pmu\n");
            return -1;
        }
        int init_rc = i2c_init(bus);
        uint32_t hits = 0U;
        klogf("[SHELL] i2c scan %s (init=%d):", argv[2], init_rc);
        for (uint32_t a = 0x08U; a <= 0x77U; a++) {
            if (i2c_probe(bus, (uint8_t)a) == I2C_OK) {
                klogf(" %x", (unsigned)a);
                hits++;
            }
        }
        if (hits == 0U) {
            klogf(" (none)");
        }
        klogf("\n");
        return 0;
    }
    if (str_eq(argv[1], "rd") && argc == 6) {
        if (parse_i2c_bus(argv[2], &bus) != 0) {
            klogf("[SHELL] err: bus must be tsp or pmu\n");
            return -1;
        }
        uint32_t addr = 0U, reg = 0U, len = 0U;
        if (parse_u32_hex(argv[3], &addr) != 0 || addr > 0x7FU ||
            parse_u32_hex(argv[4], &reg) != 0 || reg > 0xFFU ||
            parse_u32_dec(argv[5], &len) != 0 || len == 0U || len > 16U) {
            klogf("[SHELL] err: usage: i2c rd <tsp|pmu> <addr7_hex> <reg_hex> <1..16>\n");
            return -1;
        }
        uint8_t tx = (uint8_t)reg;
        uint8_t rx[16];
        int rc = i2c_write_read(bus, (uint8_t)addr, &tx, 1U, rx, len);
        if (rc != I2C_OK) {
            klogf("[SHELL] i2c rd err=%d\n", rc);
            return -1;
        }
        klogf("[SHELL] i2c rd %x[%x]:", (unsigned)addr, (unsigned)reg);
        for (uint32_t i = 0U; i < len; i++) {
            klogf(" %x", (unsigned)rx[i]);
        }
        klogf("\n");
        return 0;
    }
    if (str_eq(argv[1], "wr") && (argc == 5 || argc == 6)) {
#if CATFISHOS_CONFIG_DEVMEM
        if (parse_i2c_bus(argv[2], &bus) != 0) {
            klogf("[SHELL] err: bus must be tsp or pmu\n");
            return -1;
        }
        uint32_t addr = 0U, b0 = 0U, b1 = 0U;
        if (parse_u32_hex(argv[3], &addr) != 0 || addr > 0x7FU ||
            parse_u32_hex(argv[4], &b0) != 0 || b0 > 0xFFU ||
            (argc == 6 && (parse_u32_hex(argv[5], &b1) != 0 || b1 > 0xFFU))) {
            klogf("[SHELL] err: usage: i2c wr <tsp|pmu> <addr7_hex> <b0_hex> [b1_hex]\n");
            return -1;
        }
        uint8_t buf[2] = { (uint8_t)b0, (uint8_t)b1 };
        uint32_t n = (argc == 6) ? 2U : 1U;
        int rc = i2c_write(bus, (uint8_t)addr, buf, n);
        klogf("[SHELL] i2c wr %x rc=%d\n", (unsigned)addr, rc);
        return (rc == I2C_OK) ? 0 : -1;
#else
        klogf("[SHELL] err: i2c wr disabled (CONFIG_DEVMEM=0)\n");
        return -1;
#endif
    }
    klogf("[SHELL] err: unknown i2c subcommand\n");
    return -1;
}

static int cmd_tsp(int argc, char *argv[]) {
    if (argc == 1) {
        struct tsp_state st;
        tsp_get_state(&st);
        klogf("[SHELL] tsp present=%u pwr=%u fw=%x pressed=%u xy=(%u,%u) st=%x irq=%u smp=%u err=%u storm=%u(%u)\n",
              (unsigned)st.present, (unsigned)st.powered, (unsigned)st.fw_ver,
              (unsigned)st.pressed, (unsigned)st.x, (unsigned)st.y,
              (unsigned)st.last_status, (unsigned)st.irq_hits,
              (unsigned)st.samples, (unsigned)st.i2c_errors,
              (unsigned)st.storm_masks, (unsigned)st.storm_masked);
        klogf("[SHELL] tsp int_pcl=%x eint_msk=%x eint_st=%x scu3c=%x scu500=%x icu30=%u\n",
              (unsigned)rd32(PCL_REG(10U)),
              (unsigned)rd32(SCU_BASE + 0x2100U),
              (unsigned)rd32(SCU_BASE + 0x2104U),
              (unsigned)rd32(SCU_BASE + 0x003CU),
              (unsigned)rd32(SCU_BASE + 0x0500U),
              (unsigned)icu_dbg_hits[ICU_SRC_EINT9]);
        return 0;
    }
    if (argc == 3 && str_eq(argv[1], "pwr")) {
        uint32_t on = 0U;
        if (parse_u32_dec(argv[2], &on) != 0 || on > 1U) {
            klogf("[SHELL] err: usage: tsp pwr <0|1>\n");
            return -1;
        }
        int rc = tsp_power((int)on);
        int pr = on ? i2c_probe(I2C_BUS_TSP, (uint8_t)TSP_I2C_ADDR7) : 0;
        klogf("[SHELL] tsp pwr=%u rc=%d probe20=%d\n", (unsigned)on, rc, pr);
        return (rc == TSP_OK) ? 0 : -1;
    }
    if (argc == 2 && str_eq(argv[1], "read")) {
        uint8_t raw[10];
        int rc = tsp_sample_once(raw);
        if (rc != TSP_OK) {
            klogf("[SHELL] tsp read err=%d\n", rc);
            return -1;
        }
        klogf("[SHELL] tsp raw:");
        for (uint32_t i = 0U; i < 10U; i++) {
            klogf(" %x", (unsigned)raw[i]);
        }
        klogf("\n");
        return 0;
    }
    klogf("[SHELL] err: usage: tsp [pwr <0|1> | read]\n");
    return -1;
}

static void pmu_print_status(void) {
    struct pmu_state st;
    pmu_get_state(&st);
    const char *cstate = st.ovp ? "OVP"
                       : (st.charge_full ? "FULL"
                       : (st.charging ? "ON" : "OFF"));
    klogf("[SHELL] pmu ok=%u id=%x(chip=%x,ven=%u) bat=%u dev=%s(%x) chg=%s(uoff=%u) ch=%u vbat=%umV(raw=%u,ok=%u) cap=%u%% intr=%x\n",
          (unsigned)st.present, (unsigned)st.dev_id, (unsigned)st.chip_id,
          (unsigned)st.vendor, (unsigned)st.battery_ok,
          pmu_chg_name(st.charger_type), (unsigned)st.dev_type_raw,
          cstate, (unsigned)st.user_disabled, (unsigned)st.adc_ch,
          (unsigned)st.vbat_mv, (unsigned)st.vbat_raw, (unsigned)st.vbat_valid,
          (unsigned)st.battery_pct, (unsigned)st.last_intr);
}

static int cmd_pmu(int argc, char *argv[]) {
    if (argc == 1 || (argc == 2 && str_eq(argv[1], "status"))) {
        pmu_poll();
        pmu_print_status();
        return 0;
    }
    if (argc == 2 && str_eq(argv[1], "regs")) {
        klogf("[SHELL] pmu regs 01..1C:");
        for (uint32_t r = 0x01U; r <= 0x1CU; r++) {
            uint8_t v = 0U;
            if (pmu_reg_read((uint8_t)r, &v) != PMU_OK) {
                klogf(" %x=ERR", (unsigned)r);
            } else {
                klogf(" %x=%x", (unsigned)r, (unsigned)v);
            }
        }
        klogf("\n");
        return 0;
    }
    if (argc == 3 && str_eq(argv[1], "chg")) {
        int on;
        if (str_eq(argv[2], "on") || str_eq(argv[2], "1")) {
            on = 1;
        } else if (str_eq(argv[2], "off") || str_eq(argv[2], "0")) {
            on = 0;
        } else {
            klogf("[SHELL] err: usage: pmu chg <on|off>\n");
            return -1;
        }
        int rc = pmu_set_user_charge(on);
        klogf("[SHELL] pmu chg=%d rc=%d\n", on, rc);
        pmu_print_status();
        return (rc == PMU_OK) ? 0 : -1;
    }
    if (argc == 2 && str_eq(argv[1], "adc")) {
        for (uint8_t ch = 0U; ch < 16U; ch++) {
            uint16_t raw = 0U;
            int rc = pmu_adc_read_raw(ch, &raw);
            if (rc == PMU_OK) {
                klogf("[SHELL] adc ch%u: raw=%u (%umV)\n",
                      (unsigned)ch, (unsigned)raw, (unsigned)pmu_adc_raw_to_mv(raw));
            } else {
                klogf("[SHELL] adc ch%u: err=%d\n", (unsigned)ch, rc);
            }
        }
        return 0;
    }
    if (argc == 3 && str_eq(argv[1], "ch")) {
        uint32_t ch = 0U;
        if (parse_u32_dec(argv[2], &ch) != 0 || ch > 15U) {
            klogf("[SHELL] err: channel must be 0..15\n");
            return -1;
        }
        pmu_set_vbat_ch((uint8_t)ch);
        pmu_poll();
        pmu_print_status();
        return 0;
    }
    klogf("[SHELL] err: usage: pmu [status|regs|chg <on|off>|adc|ch <0..15>]\n");
    return -1;
}

static int cmd_info(int argc, char *argv[]) {
    (void)argc;
    (void)argv;
    struct ipc_stats st;
    ipc_get_stats(&st);
    uint32_t sctlr = shell_read_sctlr();
    uint32_t cpsr = shell_read_cpsr();
    uint32_t vec = ((sctlr & (1U << 13)) != 0U) ? ITCM_VECTOR_BASE : 0U;

    uint32_t cpu_mhz = (time_cpu_khz() + 500U) / 1000U;
    klogf("[SHELL] up=%ums ticks=%u cpu=%u%%(%uMHz) irq=%u vec=%x mmu=%u dc=%u sctlr=%x cpsr=%x\n",
          (unsigned)uptime_ms(),
          (unsigned)time_ticks(),
          (unsigned)time_cpu_load_pct(),
          (unsigned)cpu_mhz,
          (unsigned)icu_total_irqs(),
          (unsigned)vec,
          (unsigned)mmu_is_enabled(),
          (unsigned)mmu_dcache_enabled(),
          (unsigned)sctlr,
          (unsigned)cpsr);
    klogf("[SHELL] heap used=%uB free=%uB total=%uB allocs=%u dma_free=%uB\n",
          (unsigned)mm_used_bytes(),
          (unsigned)mm_free_bytes(),
          (unsigned)mm_total_bytes(),
          (unsigned)mm_alloc_count(),
          (unsigned)mm_dma_free_bytes());
    klogf("[SHELL] usb_rx pkts=%u drop=%u ep0_to=%u ep0_ovr=%u log_drop=%u irq=%u(%u) storm=%u\n",
          (unsigned)dwc2_rx_packets(),
          (unsigned)dwc2_rx_dropped(),
          (unsigned)dwc2_ep0_timeouts(),
          (unsigned)dwc2_ep0_overruns(),
          (unsigned)log_dropped_lines(),
          (unsigned)dwc2_irq_count(),
          (unsigned)dwc2_irq_is_enabled(),
          (unsigned)dwc2_irq_storms());
    klogf("[SHELL] ipc sent=%u isr=%u disp=%u drop=%u wfi=%u\n",
          (unsigned)st.sent,
          (unsigned)st.isr_sent,
          (unsigned)st.dispatched,
          (unsigned)st.dropped,
          (unsigned)st.wfi_sleeps);
    struct pm_stats pst;
    pm_get_stats(&pst);
    const char *pst_name = (pst.state == PM_SLEEP) ? "SLEEP"
                         : ((pst.state == PM_DIM) ? "DIM" : "ACTIVE");
    klogf("[SHELL] pm state=%s deep_idle=%u dim=%us auto_sleep=%us sleeps=%u sleep_ms=%u\n",
          pst_name,
          (unsigned)pst.deep_idle,
          (unsigned)(pst.auto_dim_ms / 1000U),
          (unsigned)(pst.auto_sleep_ms / 1000U),
          (unsigned)pst.sleep_count,
          (unsigned)pst.total_sleep_ms);
    return 0;
}

static int cmd_mmu(int argc, char *argv[]) {
    (void)argc;
    (void)argv;
    uint32_t sctlr = shell_read_sctlr();
    klogf("[SHELL] mmu=%u dc=%u bp=%u ic=%u sctlr=%x ttbr0=%x ctr=%x\n",
          (unsigned)((sctlr & 1U) != 0U),
          (unsigned)((sctlr & (1U << 2)) != 0U),
          (unsigned)((sctlr & (1U << 11)) != 0U),
          (unsigned)((sctlr & (1U << 12)) != 0U),
          (unsigned)sctlr,
          (unsigned)mmu_ttbr0(),
          (unsigned)mmu_ctr());
    klogf("[SHELL] l1 0=%x sysram=%x sdram=%x kstk=%x dma=%x mmio=%x itcm=%x\n",
          (unsigned)mmu_l1_entry(0x00000000U),
          (unsigned)mmu_l1_entry(0x00080000U),
          (unsigned)mmu_l1_entry(0x60000000U),
          (unsigned)mmu_l1_entry(MMU_KSTACK_BASE),
          (unsigned)mmu_l1_entry(MMU_DMA_UNCACHED_BASE),
          (unsigned)mmu_l1_entry(0xE0000000U),
          (unsigned)mmu_l1_entry(ITCM_VECTOR_BASE));
    return 0;
}

static int cmd_ipc(int argc, char *argv[]) {
    (void)argc;
    (void)argv;
    struct ipc_stats st;
    ipc_get_stats(&st);
    klogf("[SHELL] ipc sent=%u isr=%u disp=%u drop=%u timers=%u wfi=%u\n",
          (unsigned)st.sent,
          (unsigned)st.isr_sent,
          (unsigned)st.dispatched,
          (unsigned)st.dropped,
          (unsigned)st.timers_fired,
          (unsigned)st.wfi_sleeps);
    return 0;
}

static int cmd_icu(int argc, char *argv[]) {
    if (argc == 1) {
        klogf("[SHELL] icu st=%x act=%u actprio=%u thr=%u glob=%u hits(usb=%u cc0=%u kpd=%u)\n",
              (unsigned)icu_read_status(),
              (unsigned)icu_active_source(),
              (unsigned)icu_read_active_priority(),
              (unsigned)icu_read_threshold(),
              (unsigned)icu_read_global(),
              (unsigned)icu_dbg_hits[ICU_SRC_USB],
              (unsigned)icu_dbg_hits[ICU_SRC_CAPCOM_CC0],
              (unsigned)icu_dbg_hits[ICU_SRC_KPD]);
        return 0;
    }
    if (argc != 2) {
        klogf("[SHELL] err: usage: icu [src]\n");
        return -1;
    }
    uint32_t src = 0U;
    if (parse_u32_dec(argv[1], &src) != 0 || src == 0U || src >= 128U) {
        klogf("[SHELL] err: src must be 1..127\n");
        return -1;
    }
    klogf("[SHELL] icu src=%u prio=%x mask=%x hits=%u fn=%x tprio=%u\n",
          (unsigned)src,
          (unsigned)icu_read_priority(src),
          (unsigned)icu_read_mask_word(src),
          (unsigned)icu_dbg_hits[src],
          (unsigned)icu_table_handler(src),
          (unsigned)icu_table_prio(src));
    return 0;
}

static int cmd_rtc(int argc, char *argv[]) {
    (void)argv;
    if (argc != 1) {
        klogf("[SHELL] err: usage: rtc\n");
        return -1;
    }
    uint32_t sub = 0U, sec = 0U;
    uint16_t yr = 0U;
    uint8_t mo = 0U, dy = 0U, wd = 0U, hh = 0U, mm = 0U, ss = 0U;
    rtc_read_counters(&sub, &sec);
    rtc_get_datetime(&yr, &mo, &dy, &wd, &hh, &mm, &ss);
    klogf("[SHELL] rtc clc=%x ctrl=%x stat=%x sub=%x sec=%u date=%u-%u-%u hms=%u:%u:%u raw28=%x raw2c=%x\n",
          (unsigned)rd32(RTC_BASE + 0x00U),
          (unsigned)rd32(RTC_BASE + 0x10U),
          (unsigned)rd32(RTC_BASE + 0x14U),
          (unsigned)sub, (unsigned)sec,
          (unsigned)yr, (unsigned)mo, (unsigned)dy,
          (unsigned)hh, (unsigned)mm, (unsigned)ss,
          (unsigned)rd32(RTC_BASE + 0x28U),
          (unsigned)rd32(RTC_BASE + 0x2CU));
    return 0;
}

static int cmd_kpd(int argc, char *argv[]) {
    (void)argv;
    if (argc != 1) {
        klogf("[SHELL] err: usage: kpd\n");
        return -1;
    }
    uint32_t lo = 0U, hi = 0U;
    kpd_read_raw(&lo, &hi);
    klogf("[SHELL] kpd id=%x ctrl=%x mis=%x imsc=%x scan=%x,%x mask=%x irq=%u drop=%u\n",
          (unsigned)rd32(KPD_BASE + 0x08U),
          (unsigned)rd32(KPD_BASE + 0x10U),
          (unsigned)rd32(KPD_BASE + 0x88U),
          (unsigned)rd32(KPD_BASE + 0x84U),
          (unsigned)lo,
          (unsigned)hi,
          (unsigned)kpd_pressed_mask(),
          (unsigned)kpd_irq_count(),
          (unsigned)kpd_dropped_events());
    klogf("[SHELL] kpd pcl=%x,%x,%x,%x scu 10a0=%x 10b0=%x 10b4=%x 10b8=%x 10c0=%x 10c4=%x\n",
          (unsigned)rd32(PCL_REG(0U)),
          (unsigned)rd32(PCL_REG(1U)),
          (unsigned)rd32(PCL_REG(6U)),
          (unsigned)rd32(PCL_REG(7U)),
          (unsigned)rd32(SCU_BASE + 0x10A0U),
          (unsigned)rd32(SCU_BASE + 0x10B0U),
          (unsigned)rd32(SCU_BASE + 0x10B4U),
          (unsigned)rd32(SCU_BASE + 0x10B8U),
          (unsigned)rd32(SCU_BASE + 0x10C0U),
          (unsigned)rd32(SCU_BASE + 0x10C4U));
    return 0;
}

#if CATFISHOS_CONFIG_DEVMEM
static int cmd_rd(int argc, char *argv[]) {
    if (argc < 2 || argc > 3) {
        klogf("[SHELL] err: usage: rd <hex_addr> [1..32]\n");
        return -1;
    }
    uint32_t addr = 0U;
    if (parse_u32_hex(argv[1], &addr) != 0 || addr == 0U || (addr & 3U) != 0U) {
        klogf("[SHELL] err: addr must be non-zero 4-byte aligned hex\n");
        return -1;
    }
    uint32_t count = 1U;
    if (argc == 3) {
        if (parse_u32_dec(argv[2], &count) != 0 || count == 0U || count > SHELL_RD_MAX) {
            klogf("[SHELL] err: count must be 1..32\n");
            return -1;
        }
    }
    if (addr > 0xFFFFFFFFU - (count - 1U) * 4U) {
        klogf("[SHELL] err: address wrap\n");
        return -1;
    }

    char abuf[9];
    char vbuf[9];
    for (uint32_t i = 0U; i < count; i += 4U) {
        uint32_t row_addr = addr + i * 4U;
        fmt_hex32(abuf, row_addr);
        klogf("%s:", abuf);
        uint32_t n = ((count - i) > 4U) ? 4U : (count - i);
        for (uint32_t j = 0U; j < n; j++) {
            uint32_t val = rd32(row_addr + j * 4U);
            fmt_hex32(vbuf, val);
            klogf(" %s", vbuf);
        }
        klogf("\n");
    }
    return 0;
}

static int cmd_wr(int argc, char *argv[]) {
    if (argc != 3) {
        klogf("[SHELL] err: usage: wr <hex_addr> <hex_val>\n");
        return -1;
    }
    uint32_t addr = 0U;
    uint32_t val = 0U;
    if (parse_u32_hex(argv[1], &addr) != 0 || addr == 0U || (addr & 3U) != 0U) {
        klogf("[SHELL] err: addr must be non-zero 4-byte aligned hex\n");
        return -1;
    }
    if (addr >= 0x4001E000U && addr <= 0x4001FFFFU) {
        klogf("[SHELL] err: OneNAND command/config window is write-protected\n");
        return -1;
    }
    if (parse_u32_hex(argv[2], &val) != 0) {
        klogf("[SHELL] err: invalid hex val\n");
        return -1;
    }
    uint32_t before = rd32(addr);
    wr32(addr, val);
    uint32_t after = rd32(addr);
    char abuf[9], bbuf[9], nbuf[9];
    fmt_hex32(abuf, addr);
    fmt_hex32(bbuf, before);
    fmt_hex32(nbuf, after);
    klogf("[SHELL] wr %s: %s -> %s\n", abuf, bbuf, nbuf);
    return 0;
}
#endif

#define SHELL_PCL_MAX_VALID_IDX 0x4AU

static int cmd_pcl(int argc, char *argv[]) {
    uint32_t lo = 0U;
    uint32_t hi = SHELL_PCL_MAX_VALID_IDX;
    if (argc == 2) {
        if (parse_u32_hex(argv[1], &lo) != 0 || lo > SHELL_PCL_MAX_VALID_IDX) {
            klogf("[SHELL] err: pcl idx must be 0x00..0x4A (idx>=0x4B aborts)\n");
            return -1;
        }
        hi = lo;
    } else if (argc == 3) {
        if (parse_u32_hex(argv[1], &lo) != 0 || parse_u32_hex(argv[2], &hi) != 0 ||
            lo > hi || hi > SHELL_PCL_MAX_VALID_IDX) {
            klogf("[SHELL] err: pcl range must be 0x00..0x4A\n");
            return -1;
        }
    } else if (argc != 1) {
        klogf("[SHELL] err: usage: pcl [idx_hex [hi_hex]]\n");
        return -1;
    }

    char ibuf[3];
    char abuf[9];
    char vbuf[9];
    for (uint32_t idx = lo; idx <= hi; idx++) {
        uint32_t addr = PCL_REG(idx);
        uint32_t val = rd32(addr);
        fmt_hex8(ibuf, (uint8_t)idx);
        fmt_hex32(abuf, addr);
        fmt_hex32(vbuf, val);
        klogf("[PCL] [%s] %s = %s\n", ibuf, abuf, vbuf);
    }
    return 0;
}

static int cmd_scu(int argc, char *argv[]) {
    (void)argv;
    if (argc != 1) {
        klogf("[SHELL] err: usage: scu\n");
        return -1;
    }
    static const uint16_t k_scu_offs[] = {
        0x0010U, 0x0024U, 0x0028U, 0x002CU, 0x0078U, 0x0718U, 0x0900U,
        0x10A0U, 0x10B0U, 0x10B4U, 0x10B8U, 0x10BCU, 0x10C0U, 0x10C4U, 0x10C8U,
        0x20A8U, 0x20B0U, 0x20B4U
    };
    char obuf[5];
    char vbuf[9];
    for (size_t i = 0U; i < sizeof(k_scu_offs) / sizeof(k_scu_offs[0]); i++) {
        uint32_t off = k_scu_offs[i];
        fmt_hex16(obuf, (uint16_t)off);
        fmt_hex32(vbuf, rd32(SCU_BASE + off));
        klogf("[SCU] +%s = %s\n", obuf, vbuf);
    }
    return 0;
}

static int cmd_lcd(int argc, char *argv[]) {
    if (argc < 2 || argc > 3) {
        klogf("[SHELL] err: usage: lcd bl <0..100> | lcd fill <hex> | lcd dma [test]\n");
        return -1;
    }
    if (str_eq(argv[1], "dma")) {
        uint32_t dcc_irq = 0U, dcc_wfi = 0U;
        int dcc_en = 0;
        if (argc == 3) {
            if (str_eq(argv[2], "test")) {
                uint32_t t0 = timer_poll_read_full();
                int rc = lcd_present_full();
                uint32_t dt_us = (timer_poll_read_full() - t0) / 26U;
                uint32_t fps = (dt_us > 0U) ? (1000000U / dt_us) : 0U;
                lcd_get_dma_stats(&dcc_irq, &dcc_wfi, &dcc_en);
                klogf("[SHELL] lcd dma test: rc=%d dt=%uus (%ufps) stat=%x c0=%x b4=%x irq=%u(%d) wfi=%u\n",
                      rc, (unsigned)dt_us, (unsigned)fps,
                      (unsigned)rd32(LCD_DBI_BASE + 0x38U),
                      (unsigned)rd32(LCD_DBI_BASE + 0xC0U),
                      (unsigned)rd32(LCD_DBI_BASE + 0xB4U),
                      (unsigned)dcc_irq, dcc_en, (unsigned)dcc_wfi);
                return (rc == LCD_OK) ? 0 : -1;
            }
            klogf("[SHELL] err: unknown lcd dma arg\n");
            return -1;
        }
        lcd_get_dma_stats(&dcc_irq, &dcc_wfi, &dcc_en);
        klogf("[SHELL] lcd dma=on stat=%x c0=%x b4=%x irq=%u(%d) wfi=%u\n",
              (unsigned)rd32(LCD_DBI_BASE + 0x38U),
              (unsigned)rd32(LCD_DBI_BASE + 0xC0U),
              (unsigned)rd32(LCD_DBI_BASE + 0xB4U),
              (unsigned)dcc_irq, dcc_en, (unsigned)dcc_wfi);
        return 0;
    }
    if (argc != 3) {
        klogf("[SHELL] err: usage: lcd bl <0..100> | lcd fill <rgb565_hex> | lcd dma ...\n");
        return -1;
    }
    if (str_eq(argv[1], "bl")) {
        uint32_t pct = 0U;
        if (parse_u32_dec(argv[2], &pct) != 0 || pct > 100U) {
            klogf("[SHELL] err: backlight must be 0..100\n");
            return -1;
        }
        int rc = lcd_set_backlight((uint8_t)pct);
        klogf("[SHELL] lcd bl=%u rc=%d\n", (unsigned)pct, rc);
        return (rc == LCD_OK) ? 0 : -1;
    }
    if (str_eq(argv[1], "fill")) {
        uint32_t color = 0U;
        if (parse_u32_hex(argv[2], &color) != 0 || color > 0xFFFFU) {
            klogf("[SHELL] err: color must be 0000..ffff\n");
            return -1;
        }
        int rc = lcd_fill((uint16_t)color);
        klogf("[SHELL] lcd fill=%x rc=%d\n", (unsigned)color, rc);
        return (rc == LCD_OK) ? 0 : -1;
    }
    klogf("[SHELL] err: unknown lcd subcommand\n");
    return -1;
}

static int cmd_fb(const char *arg_tail) {
    if (!fbcon_is_ready()) {
        klogf("[SHELL] err: fbcon not ready (try 'ui 0')\n");
        return -1;
    }
    const char *p = skip_ws(arg_tail);
    if (*p == '\0') {
        klogf("[SHELL] err: usage: fb clear | fb <text>\n");
        return -1;
    }
    /* Match exact "clear" followed by optional whitespace only. */
    if (p[0] == 'c' && p[1] == 'l' && p[2] == 'e' &&
        p[3] == 'a' && p[4] == 'r') {
        const char *after = skip_ws(p + 5);
        if (*after == '\0') {
            fbcon_clear();
            fbcon_flush();
            klogf("[SHELL] fb cleared\n");
            return 0;
        }
    }
    fbcon_puts(p);
    fbcon_putc('\n');
    fbcon_flush();
    return 0;
}

static int cmd_ui(int argc, char *argv[]) {
    if (argc == 1) {
        klogf("[SHELL] ui active=%d theme=%s\n", ui_host_is_active(),
              (ui_host_get_theme() == UI_THEME_HOLO) ? "holo" : "gb");
        return 0;
    }
    if (argc != 2) {
        klogf("[SHELL] err: usage: ui [0|1|gb|holo|restart|crash]\n");
        return -1;
    }
    if (str_eq(argv[1], "restart")) {
        fbcon_set_enabled(0);
        int rc = ui_host_restart();
        klogf("[SHELL] ui restart rc=%d\n", rc);
        return rc;
    }
    if (str_eq(argv[1], "crash")) {
        int rc = ui_host_crash_test();
        klogf("[SHELL] ui crash triggered rc=%d\n", rc);
        return rc;
    }
    if (str_eq(argv[1], "0")) {
        ui_host_set_enabled(0);
        if (fbcon_init(FBCON_COLOR_WHITE, FBCON_COLOR_BLACK) == 0) {
            klogf("[SHELL] ui off (fbcon active)\n");
            return 0;
        }
        klogf("[SHELL] err: fbcon init failed\n");
        return -1;
    }
    if (str_eq(argv[1], "1") || str_eq(argv[1], "gb") || str_eq(argv[1], "holo")) {
        fbcon_set_enabled(0);
        ui_host_set_enabled(1);
        if (!ui_host_is_active()) {
            (void)ui_host_init();
        }
        if (str_eq(argv[1], "gb")) {
            ui_host_set_theme(UI_THEME_GINGERBREAD);
        } else if (str_eq(argv[1], "holo")) {
            ui_host_set_theme(UI_THEME_HOLO);
        }
        klogf("[SHELL] ui active=%d theme=%s\n", ui_host_is_active(),
              (ui_host_get_theme() == UI_THEME_HOLO) ? "holo" : "gb");
        return ui_host_is_active() ? 0 : -1;
    }
    klogf("[SHELL] err: usage: ui [0|1|gb|holo|restart|crash]\n");
    return -1;
}

static void ps_test_worker(void *arg) {
    ipc_port_t port = (ipc_port_t)(uintptr_t)arg;
    struct ipc_msg msg;
    int rc = ipc_recv(port, &msg, 500U);
    thread_sleep_ms(30U);
    thread_exit((rc == IPC_OK && msg.arg[0] == 0xCAFEBABEU) ? 42 : -1);
}

static int cmd_ps(int argc, char *argv[]) {
    if (argc == 2 && str_eq(argv[1], "test")) {
        ipc_port_t port = IPC_PORT_NONE;
        if (ipc_port_alloc("pstest", &port) != IPC_OK) {
            klogf("[SHELL] ps test: ipc_port_alloc failed\n");
            return -1;
        }
        uint32_t allocs_before = mm_alloc_count();
        thread_id_t tid = THREAD_INVALID_ID;
        if (thread_create("ps_wkr", ps_test_worker, (void *)(uintptr_t)port,
                          THREAD_PRIO_HIGH, 2048U, &tid) != 0) {
            (void)ipc_port_free(port);
            klogf("[SHELL] ps test: thread_create failed\n");
            return -1;
        }
        struct ipc_msg ping = {0};
        ping.type = IPC_MSG_USER_BASE;
        ping.arg[0] = 0xCAFEBABEU;
        int send_rc = ipc_send(port, &ping);
        int32_t exit_code = 0;
        int join_rc = thread_join(tid, &exit_code, 1000U);
        if (join_rc != 0) {
            (void)thread_kill(tid);
        }
        (void)ipc_port_free(port);
        uint32_t allocs_after = mm_alloc_count();
        klogf("[SHELL] ps test: send=%d join=%d code=%d allocs=%u->%u\n",
              send_rc, join_rc, (int)exit_code,
              (unsigned)allocs_before, (unsigned)allocs_after);
        return (send_rc == IPC_OK && join_rc == 0 && exit_code == 42 &&
                allocs_before == allocs_after) ? 0 : -1;
    }
    if (argc != 1) {
        klogf("[SHELL] err: usage: ps [test]\n");
        return -1;
    }

    static struct thread_info list[THREAD_MAX];
    uint32_t n = thread_list(list, THREAD_MAX);
    klogf("[SHELL] threads (%u active, sched=%d cur=%u):\n",
          (unsigned)n, sched_is_running(), (unsigned)thread_current_id());
    for (uint32_t i = 0U; i < n; i++) {
        klogf("  tid=%u %s uid=%u caps=%x prio=%u state=%s sw=%u stk=%u name=%s\n",
              (unsigned)list[i].id,
              list[i].is_user ? "USR" : "SVC",
              (unsigned)list[i].uid,
              (unsigned)list[i].caps,
              (unsigned)list[i].prio,
              thread_state_name(list[i].state),
              (unsigned)list[i].switches,
              (unsigned)list[i].stack_size,
              list[i].name);
    }
    return 0;
}

static const char *dvfs_mode_name(enum cpu_dvfs_mode m) {
    if (m == CPU_DVFS_IDLE) {
        return "idle";
    }
    if (m == CPU_DVFS_SCHED) {
        return "sched";
    }
    return "off";
}

static int cmd_pm(int argc, char *argv[]) {
    if (argc == 1) {
        struct pm_stats pst;
        pm_get_stats(&pst);
        const char *pst_name = (pst.state == PM_SLEEP) ? "SLEEP"
                             : ((pst.state == PM_DIM) ? "DIM" : "ACTIVE");
        klogf("[SHELL] pm state=%s deep_idle=%u cpu=%ukHz dim=%us auto=%us count=%u total_ms=%u\n",
              pst_name,
              (unsigned)pst.deep_idle,
              (unsigned)pst.cpu_khz,
              (unsigned)(pst.auto_dim_ms / 1000U),
              (unsigned)(pst.auto_sleep_ms / 1000U),
              (unsigned)pst.sleep_count,
              (unsigned)pst.total_sleep_ms);
        return 0;
    }
    if (argc == 2 && str_eq(argv[1], "dim")) {
        pm_enter_dim();
        return 0;
    }
    if (argc == 2 && str_eq(argv[1], "sleep")) {
        pm_enter_sleep();
        return 0;
    }
    if (argc == 2 && str_eq(argv[1], "wake")) {
        pm_wake();
        return 0;
    }
    if (argc == 3 && str_eq(argv[1], "dim")) {
        uint32_t sec = 0U;
        if (parse_u32_dec(argv[2], &sec) != 0 || sec > 3600U) {
            klogf("[SHELL] err: dim seconds must be 0..3600\n");
            return -1;
        }
        pm_set_auto_dim_ms(sec * 1000U);
        klogf("[SHELL] pm dim=%us sleep=%us\n",
              (unsigned)(pm_get_auto_dim_ms() / 1000U),
              (unsigned)(pm_get_auto_sleep_ms() / 1000U));
        return 0;
    }
    if ((argc == 3 || argc == 4) && str_eq(argv[1], "timeout")) {
        uint32_t sec = 0U;
        if (parse_u32_dec(argv[2], &sec) != 0 || sec > 3600U) {
            klogf("[SHELL] err: timeout seconds must be 0..3600\n");
            return -1;
        }
        pm_set_auto_sleep_ms(sec * 1000U);
        if (argc == 4) {
            uint32_t dim_sec = 0U;
            if (parse_u32_dec(argv[3], &dim_sec) != 0 || dim_sec > 3600U) {
                klogf("[SHELL] err: dim seconds must be 0..3600\n");
                return -1;
            }
            pm_set_auto_dim_ms(dim_sec * 1000U);
        }
        klogf("[SHELL] pm auto_sleep=%us dim=%us\n",
              (unsigned)(pm_get_auto_sleep_ms() / 1000U),
              (unsigned)(pm_get_auto_dim_ms() / 1000U));
        return 0;
    }
    klogf("[SHELL] err: usage: pm [dim|sleep|wake|timeout <s> [dim_s]|dim <s>]\n");
    return -1;
}

static int cmd_clk(int argc, char *argv[]) {
    if (argc == 1) {
        uint32_t cal = time_measure_cpu_khz();
        klogf("[SHELL] clk mode=%s scu=%ukHz cal=%ukHz dvfs=%s 10a0=%x 10b0=%x 10c8=%x\n",
              time_is_cpu_26m() ? "26MHz" : "208MHz",
              (unsigned)time_scu_cpu_khz(),
              (unsigned)cal,
              dvfs_mode_name(time_get_dvfs_mode()),
              (unsigned)rd32(SCU_BASE + 0x10A0U),
              (unsigned)rd32(SCU_BASE + 0x10B0U),
              (unsigned)rd32(SCU_BASE + 0x10C8U));
        return 0;
    }
    if (argc == 2 && str_eq(argv[1], "26")) {
        (void)time_set_cpu_26m(1);
        uint32_t cal = time_measure_cpu_khz();
        klogf("[SHELL] clk -> 26MHz scu=%ukHz cal=%ukHz 10b0=%x\n",
              (unsigned)time_scu_cpu_khz(), (unsigned)cal,
              (unsigned)rd32(SCU_BASE + 0x10B0U));
        return 0;
    }
    if (argc == 2 && str_eq(argv[1], "208")) {
        (void)time_set_cpu_26m(0);
        uint32_t cal = time_measure_cpu_khz();
        klogf("[SHELL] clk -> 208MHz scu=%ukHz cal=%ukHz 10b0=%x\n",
              (unsigned)time_scu_cpu_khz(), (unsigned)cal,
              (unsigned)rd32(SCU_BASE + 0x10B0U));
        return 0;
    }
    if ((argc == 2 || argc == 3) && str_eq(argv[1], "test")) {
        uint32_t ms = 500U;
        if (argc == 3 && (parse_u32_dec(argv[2], &ms) != 0 || ms < 50U || ms > 5000U)) {
            klogf("[SHELL] err: test ms must be 50..5000\n");
            return -1;
        }
        uint32_t up0 = uptime_ms();
        (void)time_set_cpu_26m(1);
        uint32_t cal26 = time_measure_cpu_khz();
        uint32_t b10_26 = rd32(SCU_BASE + 0x10B0U);
        udelay(ms * 1000U);
        (void)time_set_cpu_26m(0);
        uint32_t cal208 = time_measure_cpu_khz();
        uint32_t up1 = uptime_ms();
        klogf("[SHELL] clk test (%ums): 26m=%ukHz(10b0=%x) -> 208m=%ukHz up_dt=%ums\n",
              (unsigned)ms, (unsigned)cal26, (unsigned)b10_26,
              (unsigned)cal208, (unsigned)(up1 - up0));
        return 0;
    }
    if (argc == 3 && str_eq(argv[1], "dvfs")) {
        if (str_eq(argv[2], "off")) {
            time_set_dvfs_mode(CPU_DVFS_OFF);
        } else if (str_eq(argv[2], "idle")) {
            time_set_dvfs_mode(CPU_DVFS_IDLE);
        } else if (str_eq(argv[2], "sched")) {
            time_set_dvfs_mode(CPU_DVFS_SCHED);
        } else {
            klogf("[SHELL] err: dvfs mode must be off|idle|sched\n");
            return -1;
        }
        klogf("[SHELL] clk dvfs=%s\n", dvfs_mode_name(time_get_dvfs_mode()));
        return 0;
    }
    klogf("[SHELL] err: usage: clk [26|208|test [ms]|dvfs <off|idle|sched>]\n");
    return -1;
}

static int cmd_log(int argc, char *argv[]) {
    if (argc == 1) {
        enum log_level lvl = log_get_level();
        const char *sname = (lvl == LOG_LEVEL_ERR) ? "err"
                          : ((lvl == LOG_LEVEL_DBG) ? "dbg" : "info");
        klogf("[SHELL] log level=%s input_trace=%d dropped=%uB\n",
              sname, log_get_input_trace(), (unsigned)log_dropped_lines());
        return 0;
    }
    if (argc == 3 && str_eq(argv[1], "level")) {
        if (str_eq(argv[2], "err")) {
            log_set_level(LOG_LEVEL_ERR);
        } else if (str_eq(argv[2], "info")) {
            log_set_level(LOG_LEVEL_INFO);
        } else if (str_eq(argv[2], "dbg")) {
            log_set_level(LOG_LEVEL_DBG);
        } else {
            klogf("[SHELL] err: level must be err|info|dbg\n");
            return -1;
        }
        klogf("[SHELL] log level=%s\n", argv[2]);
        return 0;
    }
    if (argc == 3 && str_eq(argv[1], "input")) {
        if (str_eq(argv[2], "0")) {
            log_set_input_trace(0);
        } else if (str_eq(argv[2], "1")) {
            log_set_input_trace(1);
        } else {
            klogf("[SHELL] err: input trace must be 0|1\n");
            return -1;
        }
        klogf("[SHELL] log input_trace=%d\n", log_get_input_trace());
        return 0;
    }
    klogf("[SHELL] err: usage: log [level <err|info|dbg>|input <0|1>]\n");
    return -1;
}

#if CATFISHOS_CONFIG_SELFTEST
static int cmd_usrtest(int argc, char *argv[]) {
    (void)argc;
    (void)argv;
    return usrtest_run();
}
#endif

static const struct shell_cmd s_cmds[] = {
    { "help",    "help",                                        "list commands",                                   cmd_help,    1U, 1U },
    { "info",    "info",                                        "system summary (tick, cpu, mmu, heap, usb)",      cmd_info,    1U, 1U },
    { "mmu",     "mmu",                                         "MMU/D-Cache state, TTBR0, CTR, key L1 entries",   cmd_mmu,     1U, 1U },
    { "ipc",     "ipc",                                         "IPC dispatcher counters",                         cmd_ipc,     1U, 1U },
    { "ps",      "ps [test]",                                   "list threads or run live preempt/IPC/kfree test", cmd_ps,      1U, 2U },
#if CATFISHOS_CONFIG_SELFTEST
    { "usrtest", "usrtest",                                     "run USR32 SWI/IPC/fault isolation tests",         cmd_usrtest, 1U, 1U },
#endif
    { "icu",     "icu [src]",                                   "ICU global state or source 1..127 details",       cmd_icu,     1U, 2U },
    { "rtc",     "rtc",                                         "RTC / OSC32K clock and counters snapshot",        cmd_rtc,     1U, 1U },
    { "kpd",     "kpd",                                         "KPD matrix, IRQ, and PCL/SCU snapshot",           cmd_kpd,     1U, 1U },
#if CATFISHOS_CONFIG_DEVMEM
    { "rd",      "rd <hex_addr> [1..32]",                       "read 1..32 aligned 32-bit words",                 cmd_rd,      2U, 3U },
    { "wr",      "wr <hex_addr> <hex_val>",                     "write one aligned 32-bit word",                   cmd_wr,      3U, 3U },
#endif
    { "pcl",     "pcl [idx_hex [hi_hex]]",                      "dump safe PCL regs (0x00..0x4A)",                 cmd_pcl,     1U, 3U },
    { "scu",     "scu",                                         "dump key SCU/CGU clock & power regs",             cmd_scu,     1U, 1U },
    { "lcd",     "lcd bl <0..100>|fill <hex>|dma [test]",       "LCD backlight, fill, and GRA DMA stats",          cmd_lcd,     2U, 3U },
    { "i2c",     "i2c <bus>|scan <bus>|rd ...|wr ...",          "I2C line state, scan, read, and write",           cmd_i2c,     2U, 6U },
    { "tsp",     "tsp [pwr <0|1>|read]",                        "TSP status, VTOUCH control, or 10B read",         cmd_tsp,     1U, 3U },
    { "pmu",     "pmu [status|regs|chg <on|off>|adc|ch <0..15>]", "MAX8985 charger & VBAT ADC",                  cmd_pmu,     1U, 3U },
    { "ui",      "ui [0|1|dark|light|restart]",                 "toggle UI vs fbcon, switch theme, or restart",    cmd_ui,      1U, 2U },
    { "pm",      "pm [dim|sleep|wake|timeout <s> [d]|dim <s>]", "power state & auto dim/sleep timers",             cmd_pm,      1U, 4U },
#if CATFISHOS_CONFIG_AUDIO
    { "audio",   "audio [status|dbg|diag|load|route|vol|mute|beep|chime|mic|loop|cmd|stop]", "DSP audio & mic",  shell_cmd_audio,   1U, SHELL_MAX_TOKENS },
#endif
#if CATFISHOS_CONFIG_FMR
    { "fmr",     "fmr [probe|on|off|freq|mute|spk|vol|rssi]",   "FM radio (0xE1600000) control & probe",           shell_cmd_fmr,     1U, 3U },
#endif
#if CATFISHOS_CONFIG_WIFI
    { "wifi",    "wifi [status|diag|ip|dhcp|ping|dns|http|scan|bss|connect|disconnect|boot|wmi|off|...]", "AR6005G WiFi & IPv4 control", shell_cmd_wifi, 1U, SHELL_MAX_TOKENS },
#endif
#if CATFISHOS_CONFIG_BT
    { "bt",      "bt [status|diag|up|off|debug|varscan [full|lo hi]|radiotest <id> [p1 p2 p3]|patchtest|wrsttest [0..11]|psget <hex>|scan|vis|name|...]", "CSR8810 BT (USIF3 0xE2100000)", shell_cmd_bt, 1U, SHELL_MAX_TOKENS },
#endif
#if CATFISHOS_CONFIG_SD
    { "sd",      "sd [status|probe|detect|mux|vmmc|afe|dma|irq|hwinit|init|off|clk|width|cmd|read|mbr|wrtest|bench]", "SDHCI microSD (0xE1400000)", shell_cmd_sd, 1U, 6U },
    { "fs",      "fs [mount|unmount|info|ls|cat|hexdump|write|append|mkdir|rm|selftest]", "FAT16/32 & exFAT on microSD", shell_cmd_fs, 1U, SHELL_MAX_TOKENS },
#endif
#if CATFISHOS_CONFIG_GSM_RX
    { "gsm",     "gsm [probe|calc|init|lboot|tune|afc|qb|r44|scu|dsp|lpeek|mcmd|rxwin|rxmon|scan|iq|fcch|bcch|regs|off]", "GSM RX-only GSMTU (0xE3200000) probe & capture", shell_cmd_gsm, 1U, SHELL_MAX_TOKENS },
#endif
    { "clk",     "clk [26|208|test [ms]|dvfs <off|idle|sched>]", "CPU clock & DVFS",                             cmd_clk,     1U, 3U },
    { "log",     "log [level <err|info|dbg>|input <0|1>]",      "log verbosity & input trace",                     cmd_log,     1U, 3U },
};

static void log_help_row(const char *usage, const char *desc) {
    size_t len = 0U;
    while (usage[len] != '\0') {
        len++;
    }
    klogf("  %s", usage);
    while (len < 24U) {
        klogf(" ");
        len++;
    }
    klogf(" - %s\n", desc);
}

static int cmd_help(int argc, char *argv[]) {
    (void)argc;
    (void)argv;
    klogf("[SHELL] commands:\n");
    for (size_t i = 0U; i < sizeof(s_cmds) / sizeof(s_cmds[0]); i++) {
        log_help_row(s_cmds[i].usage, s_cmds[i].desc);
    }
    log_help_row("fb clear | <text>", "clear or append line to fbcon");
    return 0;
}

int shell_exec_line(const char *line) {
    if (line == NULL) {
        return -1;
    }

    const char *raw = skip_ws(line);
    if (*raw == '\0') {
        return 0;
    }

    /* Special-case `fb <freeform text>` before tokenizing whitespace. */
    if (raw[0] == 'f' && raw[1] == 'b' &&
        (raw[2] == ' ' || raw[2] == '\t' || raw[2] == '\0')) {
        return cmd_fb(raw + 2);
    }

    char scratch[SHELL_LINE_MAX];
    size_t n = 0U;
    while (raw[n] != '\0') {
        if (n >= sizeof(scratch) - 1U) {
            klogf("[SHELL] err: line too long (max 127)\n");
            return -1;
        }
        scratch[n] = raw[n];
        n++;
    }
    scratch[n] = '\0';

    char *argv[SHELL_MAX_TOKENS];
    int argc = 0;
    char *p = scratch;
    while (*p != '\0') {
        while (*p == ' ' || *p == '\t') {
            *p++ = '\0';
        }
        if (*p == '\0') {
            break;
        }
        if (argc >= (int)SHELL_MAX_TOKENS) {
            klogf("[SHELL] err: too many arguments\n");
            return -1;
        }
        argv[argc++] = p;
        while (*p != '\0' && *p != ' ' && *p != '\t') {
            p++;
        }
    }

    if (argc == 0) {
        return 0;
    }
    for (size_t i = 0U; i < sizeof(s_cmds) / sizeof(s_cmds[0]); i++) {
        if (str_eq(argv[0], s_cmds[i].name)) {
            if (argc < (int)s_cmds[i].min_argc || argc > (int)s_cmds[i].max_argc) {
                klogf("[SHELL] err: usage: %s\n", s_cmds[i].usage);
                return -1;
            }
            return s_cmds[i].fn(argc, argv);
        }
    }

    klogf("[SHELL] unknown command '%s' (try 'help')\n", argv[0]);
    return -1;
}

void shell_feed_bytes(const char *data, size_t len) {
    if (data == NULL) {
        return;
    }
    for (size_t i = 0U; i < len; i++) {
        unsigned char c = (unsigned char)data[i];
        if (c == '\r' || c == '\n') {
            if (s_line_overflow) {
                klogf("[SHELL] err: line too long (max 127)\n");
                s_line_overflow = 0;
                s_line_len = 0U;
            } else if (s_line_len > 0U) {
                s_line_buf[s_line_len] = '\0';
                s_line_len = 0U;
                (void)shell_exec_line(s_line_buf);
            }
            continue;
        }
        if (c == '\b' || c == 0x7FU) {
            if (!s_line_overflow && s_line_len > 0U) {
                s_line_len--;
            }
            continue;
        }
        if (c == 0x15U) { /* Ctrl-U */
            s_line_overflow = 0;
            s_line_len = 0U;
            continue;
        }
        if (c == '\t') {
            c = ' ';
        } else if (c < 0x20U || c > 0x7EU) {
            continue;
        }
        if (s_line_overflow) {
            continue;
        }
        if (s_line_len >= (SHELL_LINE_MAX - 1U)) {
            s_line_overflow = 1;
            continue;
        }
        s_line_buf[s_line_len++] = (char)c;
    }
}

static void on_shell_usb_rx(const struct ipc_msg *msg, void *ctx) {
    (void)ctx;
    if (msg == NULL || msg->type != IPC_MSG_USB_RX) {
        return;
    }
    uint8_t buf[64];
    for (;;) {
        uint32_t n = dwc2_rx_read(buf, (uint32_t)sizeof(buf));
        if (n == 0U) {
            break;
        }
        shell_feed_bytes((const char *)buf, (size_t)n);
    }
}

void shell_init(void) {
    s_line_len = 0U;
    s_line_overflow = 0;
    (void)ipc_port_bind(IPC_PORT_SHELL, on_shell_usb_rx, NULL);
    dwc2_set_rx_port(IPC_PORT_SHELL);

    uint8_t buf[64];
    for (;;) {
        uint32_t n = dwc2_rx_read(buf, (uint32_t)sizeof(buf));
        if (n == 0U) {
            break;
        }
        shell_feed_bytes((const char *)buf, (size_t)n);
    }
}
