/*
 * shell.c - interactive USB debug shell over IPC_PORT_SHELL.
 *
 * Host builds can compile this translation unit with -DCATFISHOS_HOST_TEST
 * to unit-test line editing, parsing, and argument bounds under ASan/UBSan.
 */

#include "shell.h"

#include "audio.h"
#if CATFISHOS_CONFIG_BT
#include "bt.h"
#endif
#include "delay.h"
#include "dwc2.h"
#include "fbcon.h"
#include "fmr.h"
#include "wifi.h"
#include "wifi_hw.h"
#include "net.h"
#include "wifi_svc.h"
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
#if CATFISHOS_CONFIG_SELFTEST
#include "usrtest.h"
#endif

#include <stdint.h>

#define SHELL_LINE_MAX    128U
#define SHELL_MAX_TOKENS  20U
#define SHELL_RD_MAX      32U
#define SHELL_DSP_BASE      0xE3300000U
#define SHELL_PMU_SYNC_BASE 0xE03000E0U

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

#if CATFISHOS_CONFIG_DEVMEM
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

    char abuf[9];
    char vbuf[9];
    for (uint32_t idx = lo; idx <= hi; idx++) {
        uint32_t addr = PCL_REG(idx);
        uint32_t val = rd32(addr);
        fmt_hex32(abuf, addr);
        fmt_hex32(vbuf, val);
        klogf("[PCL] [%02x] %s = %s\n", (unsigned)idx, abuf, vbuf);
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
    char vbuf[9];
    for (size_t i = 0U; i < sizeof(k_scu_offs) / sizeof(k_scu_offs[0]); i++) {
        uint32_t off = k_scu_offs[i];
        fmt_hex32(vbuf, rd32(SCU_BASE + off));
        klogf("[SCU] +%04x = %s\n", (unsigned)off, vbuf);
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

static int cmd_audio(int argc, char *argv[]) {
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

static int cmd_wifi(int argc, char *argv[]) {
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
        klogf("[SHELL] net arp=%u(%u/%u) ip=%u/%u icmp=%u/%u udp=%u/%u tcp=%u/%u(st=%u)\n",
              (unsigned)nst.arp_entries, (unsigned)nst.rx_arp, (unsigned)nst.tx_arp,
              (unsigned)nst.rx_ip, (unsigned)nst.tx_ip,
              (unsigned)nst.rx_icmp, (unsigned)nst.tx_icmp,
              (unsigned)nst.rx_udp, (unsigned)nst.tx_udp,
              (unsigned)nst.rx_tcp, (unsigned)nst.tx_tcp, (unsigned)nst.tcp_state);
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
    if (argc == 3 && str_eq(argv[1], "dns")) {
        if (!wifi_svc_is_running()) {
            klogf("[SHELL] net dns requires wifi_svc\n");
            return -1;
        }
        int rc = wifi_svc_dns(argv[2]);
        klogf("[SHELL] wifi dns %s\n", (rc == WIFI_SVC_OK) ? "started" : ((rc == WIFI_SVC_BUSY) ? "busy" : "err"));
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
        if (wifi_svc_is_busy()) {
            klogf("[SHELL] wifi busy\n");
            return -1;
        }
        uint32_t wait_ms = 200U;
        if (argc == 3 && (parse_u32_dec(argv[2], &wait_ms) != 0 || wait_ms > 5000U)) {
            klogf("[SHELL] err: wifi poll [0..5000]\n");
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
        klogf("[SHELL] wifi poll rc=%d state=%u bss=%u rx=%u err=%x/%u\n",
              total, (unsigned)st.link_state, (unsigned)st.bss_count,
              (unsigned)st.rx_events, (unsigned)st.last_wmi_err_cmd,
              (unsigned)st.last_wmi_err_code);
        return (total >= 0) ? 0 : -1;
    }
    if (argc == 2 && str_eq(argv[1], "bss")) {
        struct wifi_bss list[WIFI_MAX_BSS];
        uint32_t n = wifi_get_bss_list(list, WIFI_MAX_BSS);
        klogf("[SHELL] wifi bss count=%u\n", (unsigned)n);
        wifi_print_bss_list(list, n);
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
        struct wifi_bss list[WIFI_MAX_BSS];
        uint32_t n = wifi_get_bss_list(list, WIFI_MAX_BSS);
        klogf("[SHELL] wifi scan done state=%u bss=%u\n", (unsigned)st.link_state, (unsigned)n);
        wifi_print_bss_list(list, n);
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
    klogf("[SHELL] err: usage: wifi [status|ip|dhcp|ping <host> [n]|dns <host>|http <host> [path]|probe|poll [ms]|regs|mux on|off|up|down|reg <r> [v]|erd <a> [n]|ewr <a> <hex>|wrd <a32>|bmi|boot [0..3]|spi info|spi dump|spi init [div]|spi xfer <hex>|scan [ssid]|bss|connect <ssid> [pass]|disconnect|off]\n");
    return -1;
}

#if CATFISHOS_CONFIG_BT
static void bt_log_hex(const char *tag, const uint8_t *buf, uint32_t len) {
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

static void bt_log_unexp(const struct bt_state *st) {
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
        irc = bt_usif3_uart_init(BT_UART_BGR_115200, BT_UART_ROM_FDIV_115200_26M,
                                 BT_PRTC_8E1);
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
        bt_log_unexp(&st);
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

static void bt_log_scan_devs(const struct bt_scan_dev *devs, uint32_t cnt) {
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

static int cmd_bt(int argc, char *argv[]) {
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
            bt_log_hex("p0", st.prof_rx[0], st.prof_rx_len[0]);
            bt_log_hex("p1", st.prof_rx[1], st.prof_rx_len[1]);
            bt_log_hex("p2", st.prof_rx[2], st.prof_rx_len[2]);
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
            bt_log_hex("pkt", st.last_pkt_data,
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
            bt_log_hex("p0", st.prof_rx[0], st.prof_rx_len[0]);
            bt_log_hex("p1", st.prof_rx[1], st.prof_rx_len[1]);
            bt_log_hex("p2", st.prof_rx[2], st.prof_rx_len[2]);
            if (st.warm_reset_done != 0U) {
                bt_log_hex("wrst_rx", st.last_raw, st.last_raw_len);
            }
            if (st.bcsp_rx_pkts > 0U) {
                klogf("[SHELL] bt last_pkt ch=%u rel=%u seq=%u ack=%u len=%u\n",
                      (unsigned)st.last_pkt_ch, (unsigned)st.last_pkt_rel,
                      (unsigned)st.last_pkt_seq, (unsigned)st.last_pkt_ack,
                      (unsigned)st.last_pkt_len);
                bt_log_hex("pkt", st.last_pkt_data,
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
            bt_log_hex("wrst_rx", st.last_raw, st.last_raw_len);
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
                bt_log_hex("scan_rx", st.last_raw, st.last_raw_len);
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
            bt_log_scan_devs(ddevs, cnt);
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
                bt_log_hex("wrst_rx", st.last_raw, st.last_raw_len);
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
                    bt_log_hex("scan_rx", st.last_raw, st.last_raw_len);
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
                bt_log_scan_devs(ddevs, cnt);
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
            bt_log_hex("ch_rx", rx, rlen);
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
        int rc = bt_bccmd_radiotest((uint16_t)tid, (uint16_t)p1,
                                    (uint16_t)p2, (uint16_t)p3, &rst);
        bt_drain_unsolicited(100U);
        (void)bt_bccmd_get_u16(BT_BCCMD_VAR_FAULT_ARG, &farg);
        (void)bt_bccmd_get_u16(BT_BCCMD_VAR_PANIC_ARG, &parg);
        bt_get_state(&st);
        uint8_t new_unexp = (st.unexp_count >= prev_unexp)
                                ? (uint8_t)(st.unexp_count - prev_unexp)
                                : 0U;
        klogf("[SHELL] bt radiotest id=%u p1=%u p2=%x p3=%x rc=%d st=%x farg=%x parg=%x new_unexp=%u\n",
              (unsigned)tid, (unsigned)p1, (unsigned)p2, (unsigned)p3,
              rc, (unsigned)rst, (unsigned)farg, (unsigned)parg,
              (unsigned)new_unexp);
        if (st.unexp_count > 0U) {
            bt_log_unexp(&st);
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
            bt_log_hex("scan_rx", st.last_raw, st.last_raw_len);
            uint8_t cst = 0xFFU;
            int crc = bt_hci_inquiry_cancel(&cst);
            klogf("[SHELL] bt inq_cancel rc=%d st=%x\n", crc, (unsigned)cst);
        } else {
            if (st.last_raw_len > 0U) {
                uint32_t show = (st.last_raw_len > 16U) ? 16U : st.last_raw_len;
                bt_log_hex("inq_rx", st.last_raw, show);
            }
            if (st.unexp_count > 0U) {
                bt_log_unexp(&st);
            }
            bt_log_scan_devs(idevs, cnt);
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
                    bt_log_unexp(&st);
                }
            } else {
                bt_log_hex("wrst_rx", st.last_raw, st.last_raw_len);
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
                    bt_log_unexp(&st);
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
                irc = bt_usif3_uart_init(BT_UART_BGR_115200, BT_UART_ROM_FDIV_115200_26M,
                                         BT_PRTC_8E1);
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
                }
            }
            struct bt_state st;
            struct bt_usif3_regs r;
            bt_get_state(&st);
            uint16_t cv = 0U, ftrim = 0U, ldr = 0U, farg = 0U, parg = 0U, rnd = 0U;
            uint32_t clk0 = 0U, clk1 = 0U;
            int ftrc = -1, lrc = -1, frc = -1, prc = -1, c0rc = -1, c1rc = -1, rrc = -1;
            int has_diag = 0;
            if (brc == BT_OK && hrc == BT_OK && (st.unexp_count > 0U || src != BT_OK)) {
                (void)bt_bccmd_get_u16(BT_BCCMD_VAR_CHIPVER, &cv);
                ftrc = bt_bccmd_get_u16(BT_BCCMD_VAR_ANA_FTRIM, &ftrim);
                lrc = bt_bccmd_get_u16(BT_BCCMD_VAR_BUILDID_LOADER, &ldr);
                frc = bt_bccmd_get_u16(BT_BCCMD_VAR_FAULT_ARG, &farg);
                prc = bt_bccmd_get_u16(BT_BCCMD_VAR_PANIC_ARG, &parg);
                c0rc = bt_bccmd_get_u32(BT_BCCMD_VAR_CLOCK, &clk0);
                platform_mdelay(100U);
                c1rc = bt_bccmd_get_u32(BT_BCCMD_VAR_CLOCK, &clk1);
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
                klogf("[SHELL] bt clk=%x->%x(d=%u,rc=%d/%d) rnd=%x(rc=%d)\n",
                      (unsigned)clk0, (unsigned)clk1, (unsigned)(clk1 - clk0),
                      c0rc, c1rc, (unsigned)rnd, rrc);
            }
            if (st.unexp_count > 0U) {
                bt_log_unexp(&st);
            }
            uint16_t hq_full = 0U;
            uint32_t hq_n = bt_get_hq_pkt(hq_buf, sizeof(hq_buf), &hq_full);
            if (hq_n > 0U && !hq_dumped) {
                bt_log_hq(hq_buf, hq_n, hq_full);
                hq_dumped = 1;
            }
            if (brc != BT_OK && st.last_raw_len > 0U) {
                bt_log_hex("wrst_rx", st.last_raw, st.last_raw_len);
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
            bt_log_hex("max8985+00", pmu_regs, 16U);
            bt_log_hex("max8985+10", pmu_regs + 16U, 16U);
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
                bt_log_hex("pkt", st.last_pkt_data,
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
                bt_log_unexp(&st);
            }
            if (st.last_raw_len > 0U) {
                bt_log_hex("scan_rx", st.last_raw, st.last_raw_len);
            }
            if (st.last_pkt_len > 0U) {
                bt_log_hex("pkt", st.last_pkt_data,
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
        bt_log_hex("bcsp_rx", res.bcsp_raw, res.bcsp_raw_len);
        if (!res.bcsp_sync_ok) {
            bt_log_hex("h4_rx", res.h4_raw, res.h4_raw_len);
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
                        bt_log_hex("rx", rx, n);
                        return 0;
                    }
                    bt_uart_flush_rx();
                    (void)bt_uart_write(h4_rst, sizeof(h4_rst));
                    n = bt_uart_read(rx, sizeof(rx), 80U);
                    if (n > 0U) {
                        klogf("[SHELL] bt sweep HIT(h4) prof=%u p49=%x p50=%x prtc=%x\n",
                              (unsigned)prof, (unsigned)mux_pairs[m][0], (unsigned)mux_pairs[m][1],
                              (unsigned)(8U | prtc_opts[p]));
                        bt_log_hex("rx", rx, n);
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
            bt_log_hex("rx", st.last_raw, st.last_raw_len);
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
        bt_log_hex("raw_rx", rx, rx_n);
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
    }
    klogf("[SHELL] err: usage: bt [status|diag|dump|debug|varscan [lo hi]|up|off|wrsttest [0..7]|psget <k>|scan [1..10]|vis <on|off>|name <str>|probe [prtc]|init [prtc]|sweep|bcsp|raw <hex...>|mux <on|off>|reset <pcl> [lo hi]]\n");
    return -1;
}
#endif /* CATFISHOS_CONFIG_BT */

static int cmd_fmr(int argc, char *argv[]) {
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
    { "rd",      "rd <hex_addr> [1..32]",                       "read 1..32 aligned 32-bit words",                 cmd_rd,      2U, 3U },
#if CATFISHOS_CONFIG_DEVMEM
    { "wr",      "wr <hex_addr> <hex_val>",                     "write one aligned 32-bit word",                   cmd_wr,      3U, 3U },
#endif
    { "pcl",     "pcl [idx_hex [hi_hex]]",                      "dump safe PCL regs (0x00..0x4A)",                 cmd_pcl,     1U, 3U },
    { "scu",     "scu",                                         "dump key SCU/CGU clock & power regs",             cmd_scu,     1U, 1U },
    { "lcd",     "lcd bl <0..100>|fill <hex>|dma [test]",       "LCD backlight, fill, and GRA DMA stats",          cmd_lcd,     2U, 3U },
    { "i2c",     "i2c <bus>|scan <bus>|rd ...|wr ...",          "I2C line state, scan, read, and write",           cmd_i2c,     2U, 6U },
    { "tsp",     "tsp [pwr <0|1>|read]",                        "TSP status, VTOUCH control, or 10B read",         cmd_tsp,     1U, 3U },
    { "pmu",     "pmu [status|regs|chg <on|off>|adc|ch <0..15>]", "MAX8985 charger & VBAT ADC",                  cmd_pmu,     1U, 3U },
    { "ui",      "ui [0|1|gb|holo]",                            "toggle UI vs fbcon, or switch theme",             cmd_ui,      1U, 2U },
    { "pm",      "pm [dim|sleep|wake|timeout <s> [d]|dim <s>]", "power state & auto dim/sleep timers",             cmd_pm,      1U, 4U },
    { "audio",   "audio [status|dbg|diag|load|route|vol|mute|beep|chime|mic|loop|cmd|stop]", "DSP audio & mic",  cmd_audio,   1U, SHELL_MAX_TOKENS },
    { "fmr",     "fmr [probe|on|off|freq|mute|spk|vol|rssi]",   "FM radio (0xE1600000) control & probe",           cmd_fmr,     1U, 3U },
    { "wifi",    "wifi [status|diag|ip|dhcp|ping|dns|http|scan|bss|connect|disconnect|boot|wmi|off|...]", "AR6005G WiFi & IPv4 control", cmd_wifi, 1U, SHELL_MAX_TOKENS },
#if CATFISHOS_CONFIG_BT
    { "bt",      "bt [status|diag|up|off|debug|varscan [full|lo hi]|radiotest <id> [p1 p2 p3]|patchtest|wrsttest [0..11]|psget <hex>|scan|vis|name|...]", "CSR8810 BT (USIF3 0xE2100000)", cmd_bt, 1U, SHELL_MAX_TOKENS },
#endif
    { "clk",     "clk [26|208|test [ms]|dvfs <off|idle|sched>]", "CPU clock & DVFS",                             cmd_clk,     1U, 3U },
    { "log",     "log [level <err|info|dbg>|input <0|1>]",      "log verbosity & input trace",                     cmd_log,     1U, 3U },
};

static int cmd_help(int argc, char *argv[]) {
    (void)argc;
    (void)argv;
    klogf("[SHELL] commands:\n");
    for (size_t i = 0U; i < sizeof(s_cmds) / sizeof(s_cmds[0]); i++) {
        klogf("  %-24s - %s\n", s_cmds[i].usage, s_cmds[i].desc);
    }
    klogf("  %-24s - %s\n", "fb clear | <text>", "clear or append line to fbcon");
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
