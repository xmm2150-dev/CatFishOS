/*
 * shell.c - interactive USB debug shell over IPC_PORT_SHELL.
 *
 * Host builds can compile this translation unit with -DCATFISHOS_HOST_TEST
 * to unit-test line editing, parsing, and argument bounds under ASan/UBSan.
 */

#include "shell.h"

#include "audio.h"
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
#include "usrtest.h"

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
    if (argc == 1 || (argc == 2 && str_eq(argv[1], "status"))) {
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
        klogf("[SHELL] wifi ready blk=%x clk=%u mac=%x:%x:%x:%x:%x:%x\n",
              (unsigned)d.hi_blk_sz, (unsigned)d.hi_refclk,
              (unsigned)st.mac_addr[0], (unsigned)st.mac_addr[1],
              (unsigned)st.mac_addr[2], (unsigned)st.mac_addr[3],
              (unsigned)st.mac_addr[4], (unsigned)st.mac_addr[5]);
        return (rc == WIFI_OK) ? 0 : -1;
    }
    klogf("[SHELL] err: usage: wifi [status|ip|dhcp|ping <host> [n]|dns <host>|http <host> [path]|probe|poll [ms]|regs|mux on|off|up|down|reg <r> [v]|erd <a> [n]|ewr <a> <hex>|wrd <a32>|bmi|boot [0..3]|spi info|spi dump|spi init [div]|spi xfer <hex>|scan [ssid]|bss|connect <ssid> [pass]|disconnect|off]\n");
    return -1;
}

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

static int cmd_usrtest(int argc, char *argv[]) {
    (void)argc;
    (void)argv;
    return usrtest_run();
}

static const struct shell_cmd s_cmds[] = {
    { "help",    "help",                                        "list commands",                                   cmd_help,    1U, 1U },
    { "info",    "info",                                        "system summary (tick, cpu, mmu, heap, usb)",      cmd_info,    1U, 1U },
    { "mmu",     "mmu",                                         "MMU/D-Cache state, TTBR0, CTR, key L1 entries",   cmd_mmu,     1U, 1U },
    { "ipc",     "ipc",                                         "IPC dispatcher counters",                         cmd_ipc,     1U, 1U },
    { "ps",      "ps [test]",                                   "list threads or run live preempt/IPC/kfree test", cmd_ps,      1U, 2U },
    { "usrtest", "usrtest",                                     "run USR32 SWI/IPC/fault isolation tests",         cmd_usrtest, 1U, 1U },
    { "icu",     "icu [src]",                                   "ICU global state or source 1..127 details",       cmd_icu,     1U, 2U },
    { "rtc",     "rtc",                                         "RTC / OSC32K clock and counters snapshot",        cmd_rtc,     1U, 1U },
    { "kpd",     "kpd",                                         "KPD matrix, IRQ, and PCL/SCU snapshot",           cmd_kpd,     1U, 1U },
    { "rd",      "rd <hex_addr> [1..32]",                       "read 1..32 aligned 32-bit words",                 cmd_rd,      2U, 3U },
    { "wr",      "wr <hex_addr> <hex_val>",                     "write one aligned 32-bit word",                   cmd_wr,      3U, 3U },
    { "lcd",     "lcd bl <0..100>|fill <hex>|dma [test]",       "LCD backlight, fill, and GRA DMA stats",          cmd_lcd,     2U, 3U },
    { "i2c",     "i2c <bus>|scan <bus>|rd ...|wr ...",          "I2C line state, scan, read, and write",           cmd_i2c,     2U, 6U },
    { "tsp",     "tsp [pwr <0|1>|read]",                        "TSP status, VTOUCH control, or 10B read",         cmd_tsp,     1U, 3U },
    { "pmu",     "pmu [status|regs|chg <on|off>|adc|ch <0..15>]", "MAX8985 charger & VBAT ADC",                  cmd_pmu,     1U, 3U },
    { "ui",      "ui [0|1|gb|holo]",                            "toggle UI vs fbcon, or switch theme",             cmd_ui,      1U, 2U },
    { "pm",      "pm [dim|sleep|wake|timeout <s> [d]|dim <s>]", "power state & auto dim/sleep timers",             cmd_pm,      1U, 4U },
    { "audio",   "audio [status|dbg|load|route|vol|mute|beep|chime|mic|loop|cmd|stop]", "DSP audio & mic",       cmd_audio,   1U, SHELL_MAX_TOKENS },
    { "fmr",     "fmr [probe|on|off|freq|mute|spk|vol|rssi]",   "FM radio (0xE1600000) control & probe",           cmd_fmr,     1U, 3U },
    { "wifi",    "wifi [status|ip|dhcp|ping|dns|http|scan|bss|connect|disconnect|boot|off|...]", "AR6005G WiFi & IPv4 control", cmd_wifi, 1U, 4U },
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
