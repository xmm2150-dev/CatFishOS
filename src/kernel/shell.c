/*
 * shell.c - interactive USB debug shell over IPC_PORT_SHELL.
 *
 * Host builds can compile this translation unit with -DCATFISHOS_HOST_TEST
 * to unit-test line editing, parsing, and argument bounds under ASan/UBSan.
 */

#include "shell.h"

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
#include "rtc.h"
#include "thread.h"
#include "time.h"
#include "timer.h"
#include "tsp.h"
#include "usrtest.h"

#include <stdint.h>

#define SHELL_LINE_MAX    128U
#define SHELL_MAX_TOKENS  8U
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
    klogf("  fb clear | <text>       - clear or append line to fbcon\n");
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
        klogf("[SHELL] tsp present=%u pwr=%u fw=%x pressed=%u xy=(%u,%u) st=%x irq=%u smp=%u err=%u\n",
              (unsigned)st.present, (unsigned)st.powered, (unsigned)st.fw_ver,
              (unsigned)st.pressed, (unsigned)st.x, (unsigned)st.y,
              (unsigned)st.last_status, (unsigned)st.irq_hits,
              (unsigned)st.samples, (unsigned)st.i2c_errors);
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

static int cmd_info(void) {
    struct ipc_stats st;
    ipc_get_stats(&st);
    uint32_t sctlr = shell_read_sctlr();
    uint32_t cpsr = shell_read_cpsr();
    uint32_t vec = ((sctlr & (1U << 13)) != 0U) ? ITCM_VECTOR_BASE : 0U;

    klogf("[SHELL] up=%ums ticks=%u vec=%x mmu=%u dc=%u sctlr=%x cpsr=%x\n",
          (unsigned)uptime_ms(),
          (unsigned)time_ticks(),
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
    klogf("[SHELL] usb_rx pkts=%u drop=%u ep0_to=%u ep0_ovr=%u log_drop=%u irq=%u(%u)\n",
          (unsigned)dwc2_rx_packets(),
          (unsigned)dwc2_rx_dropped(),
          (unsigned)dwc2_ep0_timeouts(),
          (unsigned)dwc2_ep0_overruns(),
          (unsigned)log_dropped_lines(),
          (unsigned)dwc2_irq_count(),
          (unsigned)dwc2_irq_is_enabled());
    klogf("[SHELL] ipc sent=%u isr=%u disp=%u drop=%u wfi=%u\n",
          (unsigned)st.sent,
          (unsigned)st.isr_sent,
          (unsigned)st.dispatched,
          (unsigned)st.dropped,
          (unsigned)st.wfi_sleeps);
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
    rtc_read_counters(&sub, &sec);
    klogf("[SHELL] rtc clc=%x ctrl=%x stat=%x sub=%x sec=%u\n",
          (unsigned)shell_mmio_rd32(RTC_BASE + 0x00U),
          (unsigned)shell_mmio_rd32(RTC_BASE + 0x10U),
          (unsigned)shell_mmio_rd32(RTC_BASE + 0x14U),
          (unsigned)sub, (unsigned)sec);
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
        klogf("[SHELL] err: fbcon not ready\n");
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
