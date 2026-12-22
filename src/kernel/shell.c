/*
 * shell.c - interactive USB debug shell over IPC_PORT_SHELL.
 *
 * Host builds can compile this translation unit with -DCATFISHOS_HOST_TEST
 * to unit-test line editing, parsing, and argument bounds under ASan/UBSan.
 */

#include "shell.h"

#include "audio.h"
#include "dwc2.h"
#include "fbcon.h"
#include "i2c.h"
#include "icu.h"
#include "ipc.h"
#include "kpd.h"
#include "lcd.h"
#include "log.h"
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
#include "ui.h"
#include "usrtest.h"

#include <stdint.h>

#define SHELL_LINE_MAX    128U
#define SHELL_MAX_TOKENS  20U
#define SHELL_RD_MAX      32U

static char   s_line_buf[SHELL_LINE_MAX];
static size_t s_line_len;
static int    s_line_overflow;

#ifdef CATFISHOS_HOST_TEST
extern uint32_t host_test_mmio_rd32(uint32_t addr);
extern void     host_test_mmio_wr32(uint32_t addr, uint32_t val);
extern uint32_t host_test_read_cpsr(void);
extern uint32_t host_test_read_sctlr(void);

static uint32_t shell_mmio_rd32(uint32_t addr) {
    return host_test_mmio_rd32(addr);
}
static void shell_mmio_wr32(uint32_t addr, uint32_t val) {
    host_test_mmio_wr32(addr, val);
}
static uint32_t shell_read_cpsr(void) {
    return host_test_read_cpsr();
}
static uint32_t shell_read_sctlr(void) {
    return host_test_read_sctlr();
}
#else
static uint32_t shell_mmio_rd32(uint32_t addr) {
    return rd32(addr);
}
static void shell_mmio_wr32(uint32_t addr, uint32_t val) {
    wr32(addr, val);
}
static uint32_t shell_read_cpsr(void) {
    uint32_t cpsr;
    __asm__ volatile ("mrs %0, cpsr" : "=r" (cpsr));
    return cpsr;
}
static uint32_t shell_read_sctlr(void) {
    return cp15_read_c1();
}
#endif

static int str_eq(const char *a, const char *b) {
    while (*a != '\0' && *b != '\0') {
        if (*a != *b) {
            return 0;
        }
        a++;
        b++;
    }
    return (*a == '\0' && *b == '\0') ? 1 : 0;
}

static const char *skip_ws(const char *p) {
    while (*p == ' ' || *p == '\t') {
        p++;
    }
    return p;
}

static void fmt_hex32(char out[9], uint32_t v) {
    static const char hex[] = "0123456789abcdef";
    for (int i = 7; i >= 0; i--) {
        out[i] = hex[v & 0xFU];
        v >>= 4;
    }
    out[8] = '\0';
}

static int parse_u32_hex(const char *s, uint32_t *out) {
    if (s == NULL || *s == '\0') {
        return -1;
    }
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        s += 2;
        if (*s == '\0') {
            return -1;
        }
    }
    uint32_t val = 0U;
    uint32_t digits = 0U;
    for (; *s != '\0'; s++) {
        uint32_t d;
        char c = *s;
        if (c >= '0' && c <= '9') {
            d = (uint32_t)(c - '0');
        } else if (c >= 'a' && c <= 'f') {
            d = (uint32_t)(c - 'a') + 10U;
        } else if (c >= 'A' && c <= 'F') {
            d = (uint32_t)(c - 'A') + 10U;
        } else {
            return -1;
        }
        if (digits >= 8U) {
            return -1;
        }
        val = (val << 4) | d;
        digits++;
    }
    *out = val;
    return 0;
}

static int parse_u32_dec(const char *s, uint32_t *out) {
    if (s == NULL || *s == '\0') {
        return -1;
    }
    uint32_t val = 0U;
    for (; *s != '\0'; s++) {
        if (*s < '0' || *s > '9') {
            return -1;
        }
        uint32_t d = (uint32_t)(*s - '0');
        if (val > (0xFFFFFFFFU - d) / 10U) {
            return -1;
        }
        val = val * 10U + d;
    }
    *out = val;
    return 0;
}

static int cmd_help(void) {
    klogf("[SHELL] commands:\n");
    klogf("  help                    - list commands\n");
    klogf("  info                    - system summary (tick, cpu, mmu, heap, usb)\n");
    klogf("  mmu                     - MMU/D-Cache state, TTBR0, CTR, key L1 entries\n");
    klogf("  ipc                     - IPC dispatcher counters\n");
    klogf("  ps [test]               - list threads or run live preempt/IPC/kfree test\n");
    klogf("  usrtest                 - run USR32 SWI/IPC/fault isolation tests\n");
    klogf("  icu [src]               - ICU global state or source 1..127 details\n");
    klogf("  rtc                     - RTC / OSC32K clock and counters snapshot\n");
    klogf("  kpd                     - KPD matrix, IRQ, and PCL/SCU snapshot\n");
    klogf("  rd <hex_addr> [count]   - read 1..32 aligned 32-bit words\n");
    klogf("  wr <hex_addr> <hex_val> - write one aligned 32-bit word\n");
    klogf("  lcd bl <0..100>         - set LCD backlight percentage\n");
    klogf("  lcd fill <rgb565_hex>   - fill LCD with 16-bit RGB565 color\n");
    klogf("  lcd dma [test]          - GRA DMA status or full-frame benchmark\n");
    klogf("  i2c <tsp|pmu>           - bus line state (SCL/SDA PCL regs)\n");
    klogf("  i2c scan <tsp|pmu>      - probe 7-bit addresses 0x08..0x77\n");
    klogf("  i2c rd <bus> <a> <r> <n>- read 1..16 bytes from 7-bit addr/reg\n");
    klogf("  i2c wr <bus> <a> <b0> [b1] - write 1 or 2 bytes to 7-bit addr\n");
    klogf("  tsp [pwr <0|1>|read]    - TSP status, VTOUCH control, or 10B read\n");
    klogf("  pmu [regs|chg <on|off>|adc|ch <0..15>] - MAX8985 charger & VBAT ADC\n");
    klogf("  fb clear | <text>       - clear or append line to fbcon\n");
    klogf("  ui [0|1|gb|holo]        - toggle UI vs fbcon, or switch theme\n");
    klogf("  pm [dim|sleep|wake|timeout <s> [dim_s]|dim <s>] - power & dim/sleep\n");
    klogf("  audio [load|route|vol|mute|mic|beep|chime|loop|cmd|probe|stop] - DSP audio & mic\n");
    klogf("  clk [26|208|test [ms]|dvfs <off|idle|sched>] - CPU clock & DVFS\n");
    klogf("  log [level <err|info|dbg>|input <0|1>] - log verbosity & input trace\n");
    return 0;
}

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
              (unsigned)shell_mmio_rd32(0xE4800048U),
              (unsigned)shell_mmio_rd32(0xE4902100U),
              (unsigned)shell_mmio_rd32(0xE4902104U),
              (unsigned)shell_mmio_rd32(0xE490003CU),
              (unsigned)shell_mmio_rd32(0xE4900500U),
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

static const char *pmu_chg_label(uint8_t t) {
    switch (t) {
    case PMU_CHG_USB: return "USB";
    case PMU_CHG_TA:  return "TA";
    case PMU_CHG_JIG: return "JIG";
    case PMU_CHG_CAR: return "CAR";
    default:          return "NONE";
    }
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
          pmu_chg_label(st.charger_type), (unsigned)st.dev_type_raw,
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

static int cmd_info(void) {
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

static int cmd_mmu(void) {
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

static int cmd_ipc(void) {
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
          (unsigned)shell_mmio_rd32(RTC_BASE + 0x00U),
          (unsigned)shell_mmio_rd32(RTC_BASE + 0x10U),
          (unsigned)shell_mmio_rd32(RTC_BASE + 0x14U),
          (unsigned)sub, (unsigned)sec,
          (unsigned)yr, (unsigned)mo, (unsigned)dy,
          (unsigned)hh, (unsigned)mm, (unsigned)ss,
          (unsigned)shell_mmio_rd32(RTC_BASE + 0x28U),
          (unsigned)shell_mmio_rd32(RTC_BASE + 0x2CU));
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
          (unsigned)shell_mmio_rd32(KPD_BASE + 0x08U),
          (unsigned)shell_mmio_rd32(KPD_BASE + 0x10U),
          (unsigned)shell_mmio_rd32(KPD_BASE + 0x88U),
          (unsigned)shell_mmio_rd32(KPD_BASE + 0x84U),
          (unsigned)lo,
          (unsigned)hi,
          (unsigned)kpd_pressed_mask(),
          (unsigned)kpd_irq_count(),
          (unsigned)kpd_dropped_events());
    klogf("[SHELL] kpd pcl=%x,%x,%x,%x scu 10a0=%x 10b0=%x 10b4=%x 10b8=%x 10c0=%x 10c4=%x\n",
          (unsigned)shell_mmio_rd32(USB_PHY_BASE + 0x20U + 0U * 4U),
          (unsigned)shell_mmio_rd32(USB_PHY_BASE + 0x20U + 1U * 4U),
          (unsigned)shell_mmio_rd32(USB_PHY_BASE + 0x20U + 6U * 4U),
          (unsigned)shell_mmio_rd32(USB_PHY_BASE + 0x20U + 7U * 4U),
          (unsigned)shell_mmio_rd32(SCU_BASE + 0x10A0U),
          (unsigned)shell_mmio_rd32(SCU_BASE + 0x10B0U),
          (unsigned)shell_mmio_rd32(SCU_BASE + 0x10B4U),
          (unsigned)shell_mmio_rd32(SCU_BASE + 0x10B8U),
          (unsigned)shell_mmio_rd32(SCU_BASE + 0x10C0U),
          (unsigned)shell_mmio_rd32(SCU_BASE + 0x10C4U));
    return 0;
}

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
            uint32_t val = shell_mmio_rd32(row_addr + j * 4U);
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
    if (parse_u32_hex(argv[2], &val) != 0) {
        klogf("[SHELL] err: invalid hex val\n");
        return -1;
    }
    uint32_t before = shell_mmio_rd32(addr);
    shell_mmio_wr32(addr, val);
    uint32_t after = shell_mmio_rd32(addr);
    char abuf[9], bbuf[9], nbuf[9];
    fmt_hex32(abuf, addr);
    fmt_hex32(bbuf, before);
    fmt_hex32(nbuf, after);
    klogf("[SHELL] wr %s: %s -> %s\n", abuf, bbuf, nbuf);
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
                      (unsigned)shell_mmio_rd32(0xE1000038U),
                      (unsigned)shell_mmio_rd32(0xE10000C0U),
                      (unsigned)shell_mmio_rd32(0xE10000B4U),
                      (unsigned)dcc_irq, dcc_en, (unsigned)dcc_wfi);
                return (rc == LCD_OK) ? 0 : -1;
            }
            klogf("[SHELL] err: unknown lcd dma arg\n");
            return -1;
        }
        lcd_get_dma_stats(&dcc_irq, &dcc_wfi, &dcc_en);
        klogf("[SHELL] lcd dma=on stat=%x c0=%x b4=%x irq=%u(%d) wfi=%u\n",
              (unsigned)shell_mmio_rd32(0xE1000038U),
              (unsigned)shell_mmio_rd32(0xE10000C0U),
              (unsigned)shell_mmio_rd32(0xE10000B4U),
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
        klogf("[SHELL] ui active=%d theme=%s\n", ui_is_active(),
              (ui_get_theme() == UI_THEME_HOLO) ? "holo" : "gb");
        return 0;
    }
    if (argc != 2) {
        klogf("[SHELL] err: usage: ui [0|1|gb|holo]\n");
        return -1;
    }
    if (str_eq(argv[1], "0")) {
        ui_set_enabled(0);
        if (fbcon_init(FBCON_COLOR_WHITE, FBCON_COLOR_BLACK) == 0) {
            klogf("[SHELL] ui off (fbcon active)\n");
            return 0;
        }
        klogf("[SHELL] err: fbcon init failed\n");
        return -1;
    }
    if (str_eq(argv[1], "1") || str_eq(argv[1], "gb") || str_eq(argv[1], "holo")) {
        fbcon_set_enabled(0);
        ui_set_enabled(1);
        if (!ui_is_active()) {
            (void)ui_init();
        }
        if (str_eq(argv[1], "gb")) {
            ui_set_theme(UI_THEME_GINGERBREAD);
        } else if (str_eq(argv[1], "holo")) {
            ui_set_theme(UI_THEME_HOLO);
        }
        klogf("[SHELL] ui active=%d theme=%s\n", ui_is_active(),
              (ui_get_theme() == UI_THEME_HOLO) ? "holo" : "gb");
        return ui_is_active() ? 0 : -1;
    }
    klogf("[SHELL] err: usage: ui [0|1|gb|holo]\n");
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

    struct thread_info list[THREAD_MAX];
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
              (unsigned)shell_mmio_rd32(SCU_BASE + 0x10A0U),
              (unsigned)shell_mmio_rd32(SCU_BASE + 0x10B0U),
              (unsigned)shell_mmio_rd32(SCU_BASE + 0x10C8U));
        return 0;
    }
    if (argc == 2 && str_eq(argv[1], "26")) {
        (void)time_set_cpu_26m(1);
        uint32_t cal = time_measure_cpu_khz();
        klogf("[SHELL] clk -> 26MHz scu=%ukHz cal=%ukHz 10b0=%x\n",
              (unsigned)time_scu_cpu_khz(), (unsigned)cal,
              (unsigned)shell_mmio_rd32(SCU_BASE + 0x10B0U));
        return 0;
    }
    if (argc == 2 && str_eq(argv[1], "208")) {
        (void)time_set_cpu_26m(0);
        uint32_t cal = time_measure_cpu_khz();
        klogf("[SHELL] clk -> 208MHz scu=%ukHz cal=%ukHz 10b0=%x\n",
              (unsigned)time_scu_cpu_khz(), (unsigned)cal,
              (unsigned)shell_mmio_rd32(SCU_BASE + 0x10B0U));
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
        uint32_t b10_26 = shell_mmio_rd32(SCU_BASE + 0x10B0U);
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
        klogf("[SHELL] audio_scu rst=%x 10a0=%x 10b0=%x 10b4=%x 10b8=%x 10c0=%x "
              "20a8=%x 20b0=%x 20b4=%x dsp0=%x probe=%x\n",
              (unsigned)shell_mmio_rd32(SCU_BASE + 0x0018U),
              (unsigned)shell_mmio_rd32(SCU_BASE + 0x10A0U),
              (unsigned)shell_mmio_rd32(SCU_BASE + 0x10B0U),
              (unsigned)shell_mmio_rd32(SCU_BASE + 0x10B4U),
              (unsigned)shell_mmio_rd32(SCU_BASE + 0x10B8U),
              (unsigned)shell_mmio_rd32(SCU_BASE + 0x10C0U),
              (unsigned)shell_mmio_rd32(SCU_BASE + 0x20A8U),
              (unsigned)shell_mmio_rd32(SCU_BASE + 0x20B0U),
              (unsigned)shell_mmio_rd32(SCU_BASE + 0x20B4U),
              (unsigned)shell_mmio_rd32(0xE3300000U),
              (unsigned)st.fail_ram_probe);
    }
}

static void audio_print_dbg(void) {
    struct audio_debug dbg;
    audio_get_debug(&dbg);
    audio_print_status();
    klogf("[SHELL] audio_hw dsp_ctrl=%x d2a=%x pcm_stat=%x/%x 10c0=%x 2100=%x 2104=%x "
          "pmu=%x/%x/%x/%x pcl9=%x\n",
          (unsigned)shell_mmio_rd32(0xE3300000U),
          (unsigned)shell_mmio_rd32(0xE3300018U),
          (unsigned)(shell_mmio_rd32(0xE3302748U) >> 16),
          (unsigned)(shell_mmio_rd32(0xE330274CU) & 0xFFFFU),
          (unsigned)shell_mmio_rd32(SCU_BASE + 0x10C0U),
          (unsigned)shell_mmio_rd32(SCU_BASE + 0x2100U),
          (unsigned)shell_mmio_rd32(SCU_BASE + 0x2104U),
          (unsigned)shell_mmio_rd32(0xE4A00220U),
          (unsigned)shell_mmio_rd32(0xE4A00224U),
          (unsigned)shell_mmio_rd32(0xE4A00228U),
          (unsigned)shell_mmio_rd32(0xE4A0022CU),
          (unsigned)shell_mmio_rd32(0xE4800044U));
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
    klogf("[SHELL] audio_scu rst=%x 10a0=%x 10b0=%x 10b4=%x 10b8=%x 10bc=%x 20a8=%x 20b0=%x psync=%x/%x/%x\n",
          (unsigned)shell_mmio_rd32(SCU_BASE + 0x0018U),
          (unsigned)shell_mmio_rd32(SCU_BASE + 0x10A0U),
          (unsigned)shell_mmio_rd32(SCU_BASE + 0x10B0U),
          (unsigned)shell_mmio_rd32(SCU_BASE + 0x10B4U),
          (unsigned)shell_mmio_rd32(SCU_BASE + 0x10B8U),
          (unsigned)shell_mmio_rd32(SCU_BASE + 0x10BCU),
          (unsigned)shell_mmio_rd32(SCU_BASE + 0x20A8U),
          (unsigned)shell_mmio_rd32(SCU_BASE + 0x20B0U),
          (unsigned)shell_mmio_rd32(0xE03000E0U),
          (unsigned)shell_mmio_rd32(0xE03000E4U),
          (unsigned)shell_mmio_rd32(0xE03000E8U));
    klogf("[SHELL] pcm_rx0=%x,%x,%x,%x pcm_tx0=%x,%x,%x,%x\n",
          (unsigned)(shell_mmio_rd32(0xE3301BE4U) >> 16),
          (unsigned)(shell_mmio_rd32(0xE3301BE8U) & 0xFFFFU),
          (unsigned)(shell_mmio_rd32(0xE3301BE8U) >> 16),
          (unsigned)(shell_mmio_rd32(0xE3301BECU) & 0xFFFFU),
          (unsigned)(shell_mmio_rd32(0xE3302224U) >> 16),
          (unsigned)(shell_mmio_rd32(0xE3302228U) & 0xFFFFU),
          (unsigned)(shell_mmio_rd32(0xE3302228U) >> 16),
          (unsigned)(shell_mmio_rd32(0xE330222CU) & 0xFFFFU));
}

static int cmd_audio(int argc, char *argv[]) {
    if (argc == 1 || (argc == 2 && str_eq(argv[1], "status"))) {
        audio_print_status();
        return 0;
    }
    if (argc == 2 && str_eq(argv[1], "dbg")) {
        audio_print_dbg();
        return 0;
    }
    if (argc == 2 && str_eq(argv[1], "load")) {
        int rc = audio_init();
        klogf("[SHELL] audio init(embedded) rc=%d\n", rc);
        audio_print_status();
        return (rc == AUDIO_OK) ? 0 : -1;
    }
    if (argc == 3 && str_eq(argv[1], "load") && str_eq(argv[2], "nand")) {
        int rc = audio_init_nand();
        klogf("[SHELL] audio init(nand) rc=%d\n", rc);
        audio_print_status();
        return (rc == AUDIO_OK) ? 0 : -1;
    }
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
    if (argc == 3 && str_eq(argv[1], "probe")) {
        if (str_eq(argv[2], "tone")) {
            int rc = audio_probe_start(AUDIO_PROBE_TONE);
            klogf("[SHELL] audio probe tone rc=%d\n", rc);
            if (rc == AUDIO_OK) {
                klogf("[SHELL] listen: note first step (0..5, 1.5s/step; step 5 = PCM 1kHz) where beep is heard\n");
            }
            return (rc == AUDIO_OK) ? 0 : -1;
        }
        if (str_eq(argv[2], "mic")) {
            int rc = audio_probe_start(AUDIO_PROBE_MIC);
            klogf("[SHELL] audio probe mic rc=%d\n", rc);
            if (rc == AUDIO_OK) {
                klogf("[SHELL] speak/tap mic ~5s (steps 0..4, step 3 = sidetone); results in [AUDIO] probe mic res\n");
            }
            return (rc == AUDIO_OK) ? 0 : -1;
        }
        if (str_eq(argv[2], "stop")) {
            audio_probe_stop();
            klogf("[SHELL] audio probe stop rc=0\n");
            return 0;
        }
        klogf("[SHELL] err: usage: audio probe <tone|mic|stop>\n");
        return -1;
    }
    if (argc == 2 && str_eq(argv[1], "stop")) {
        audio_stop_all();
        klogf("[SHELL] audio stopped\n");
        return 0;
    }
    klogf("[SHELL] err: usage: audio [status|dbg|load|route|vol|mute|beep|chime|mic|loop|cmd|probe|stop]\n");
    return -1;
}

static int cmd_tsp(int argc, char *argv[]);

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
    if (str_eq(argv[0], "help")) {
        return (argc == 1) ? cmd_help() : (klogf("[SHELL] err: usage: help\n"), -1);
    }
    if (str_eq(argv[0], "info")) {
        return (argc == 1) ? cmd_info() : (klogf("[SHELL] err: usage: info\n"), -1);
    }
    if (str_eq(argv[0], "mmu")) {
        return (argc == 1) ? cmd_mmu() : (klogf("[SHELL] err: usage: mmu\n"), -1);
    }
    if (str_eq(argv[0], "ipc")) {
        return (argc == 1) ? cmd_ipc() : (klogf("[SHELL] err: usage: ipc\n"), -1);
    }
    if (str_eq(argv[0], "icu")) {
        return cmd_icu(argc, argv);
    }
    if (str_eq(argv[0], "rtc")) {
        return cmd_rtc(argc, argv);
    }
    if (str_eq(argv[0], "kpd")) {
        return cmd_kpd(argc, argv);
    }
    if (str_eq(argv[0], "rd")) {
        return cmd_rd(argc, argv);
    }
    if (str_eq(argv[0], "wr")) {
        return cmd_wr(argc, argv);
    }
    if (str_eq(argv[0], "lcd")) {
        return cmd_lcd(argc, argv);
    }
    if (str_eq(argv[0], "i2c")) {
        return cmd_i2c(argc, argv);
    }
    if (str_eq(argv[0], "tsp")) {
        return cmd_tsp(argc, argv);
    }
    if (str_eq(argv[0], "pmu")) {
        return cmd_pmu(argc, argv);
    }
    if (str_eq(argv[0], "ui")) {
        return cmd_ui(argc, argv);
    }
    if (str_eq(argv[0], "pm")) {
        return cmd_pm(argc, argv);
    }
    if (str_eq(argv[0], "audio")) {
        return cmd_audio(argc, argv);
    }
    if (str_eq(argv[0], "clk")) {
        return cmd_clk(argc, argv);
    }
    if (str_eq(argv[0], "log")) {
        return cmd_log(argc, argv);
    }
    if (str_eq(argv[0], "ps")) {
        return cmd_ps(argc, argv);
    }
    if (str_eq(argv[0], "usrtest")) {
        return (argc == 1) ? usrtest_run() : (klogf("[SHELL] err: usage: usrtest\n"), -1);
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
