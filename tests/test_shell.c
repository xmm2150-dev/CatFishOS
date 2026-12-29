/*
 * test_shell.c - Host ASan/UBSan unit tests for table-driven shell.c.
 */
#include "shell.h"
#include "net.h"
#include "wifi_svc.h"

#include "audio.h"
#include "bt.h"
#include "dwc2.h"
#include "fbcon.h"
#include "fmr.h"
#include "gsm_rx.h"
#include "wifi.h"
#include "wifi_hw.h"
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

#include <assert.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static uint32_t g_logs;
static uint32_t g_wr_addr;
static uint32_t g_wr_val;
static uint32_t g_wr_count;
static uint32_t g_last_audio_cmd;
static uint32_t g_last_audio_n;
static uint32_t g_fb_clears;
static uint32_t g_fb_puts;
static int      g_fb_ready = 1;
static int      g_ui_active = 1;
static enum ui_theme_id g_ui_theme = UI_THEME_GINGERBREAD;
static uint32_t g_lcd_bl;
static uint16_t g_lcd_fill_val;
static enum log_level g_log_lvl = LOG_LEVEL_INFO;
static int      g_log_input;
static enum cpu_dvfs_mode g_dvfs = CPU_DVFS_OFF;
static uint32_t g_pm_sleep_ms = 30000U;
static uint32_t g_pm_dim_ms = 10000U;

/* Unified host MMIO hooks (mmio.h) */
uint32_t host_mmio_rd32(uint32_t addr) {
    if (addr == g_wr_addr && g_wr_addr != 0U) {
        return g_wr_val;
    }
    return 0x12340000U | (addr & 0xFFFFU);
}

void host_mmio_wr32(uint32_t addr, uint32_t val) {
    g_wr_addr = addr;
    g_wr_val = val;
    g_wr_count++;
}

uint32_t host_test_read_cpsr(void) { return 0x13U; }
uint32_t host_test_read_sctlr(void) { return 0x0045397DU; }

void klogf(const char *fmt, ...) {
    /* Assert every % specifier is supported by kvlogf() in src/kernel/log.c. */
    assert(fmt != NULL);
    for (const char *p = fmt; *p != '\0'; p++) {
        if (*p == '%') {
            p++;
            assert(*p != '\0');
            assert(*p == 's' || *p == 'd' || *p == 'i' || *p == 'u' ||
                   *p == 'x' || *p == 'X' || *p == 'c' || *p == '%');
        }
    }
    g_logs++;
}

/* Kernel / driver stubs */
volatile uint32_t icu_dbg_hits[128];
uint32_t icu_read_status(void) { return 0U; }
uint32_t icu_active_source(void) { return 0U; }
uint32_t icu_read_active_priority(void) { return 0U; }
uint32_t icu_read_threshold(void) { return 0U; }
uint32_t icu_read_global(void) { return 1U; }
uint32_t icu_read_priority(uint32_t src) { (void)src; return 6U; }
uint32_t icu_read_mask_word(uint32_t src) { (void)src; return 0U; }
uint32_t icu_read_mask_reg(uint32_t w) { (void)w; return 0U; }
uint32_t icu_table_handler(uint32_t src) { (void)src; return 0U; }
uint32_t icu_table_prio(uint32_t src) { (void)src; return 6U; }
uint32_t icu_total_irqs(void) { return 42U; }
int      icu_register(uint32_t src, icu_handler_t handler, uint8_t prio) {
    (void)src; (void)handler; (void)prio;
    return 0;
}

uint32_t uptime_ms(void) { return 1000U; }
uint32_t time_ticks(void) { return 250U; }
uint8_t  time_cpu_load_pct(void) { return 12U; }
uint32_t time_cpu_khz(void) { return 208000U; }
uint32_t time_scu_cpu_khz(void) { return 208000U; }
uint32_t time_measure_cpu_khz(void) { return 208000U; }
int      time_is_cpu_26m(void) { return 0; }
int      time_set_cpu_26m(int low) { (void)low; return 0; }
void     time_set_dvfs_mode(enum cpu_dvfs_mode m) { g_dvfs = m; }
enum cpu_dvfs_mode time_get_dvfs_mode(void) { return g_dvfs; }
void     udelay(uint32_t us) { (void)us; }
void     platform_mdelay(uint32_t ms) { (void)ms; }
uint32_t timer_poll_read_full(void) { return 26000U; }

size_t   mm_used_bytes(void) { return 1024U; }
size_t   mm_free_bytes(void) { return 65536U; }
size_t   mm_total_bytes(void) { return 66560U; }
uint32_t mm_alloc_count(void) { return 1U; }
size_t   mm_dma_free_bytes(void) { return 65536U; }

uint32_t mmu_ttbr0(void) { return 0x60054000U; }
uint32_t mmu_ctr(void) { return 0U; }
int      mmu_is_enabled(void) { return 1; }
int      mmu_dcache_enabled(void) { return 1; }
uint32_t mmu_l1_entry(uint32_t va) { (void)va; return 0x0C1EU; }

void     ipc_get_stats(struct ipc_stats *out) { memset(out, 0, sizeof(*out)); }
int      ipc_port_bind(ipc_port_t p, ipc_handler_t h, void *c) { (void)p; (void)h; (void)c; return IPC_OK; }
int      ipc_port_alloc(const char *n, ipc_port_t *o) { (void)n; *o = 16U; return IPC_OK; }
int      ipc_port_free(ipc_port_t p) { (void)p; return IPC_OK; }
int      ipc_send(ipc_port_t d, const struct ipc_msg *m) { (void)d; (void)m; return IPC_OK; }
int      ipc_recv(ipc_port_t p, struct ipc_msg *o, uint32_t t) { (void)p; (void)o; (void)t; return IPC_OK; }

uint32_t dwc2_rx_packets(void) { return 0U; }
uint32_t dwc2_rx_dropped(void) { return 0U; }
uint32_t dwc2_ep0_timeouts(void) { return 0U; }
uint32_t dwc2_ep0_overruns(void) { return 0U; }
uint32_t dwc2_irq_count(void) { return 0U; }
int      dwc2_irq_is_enabled(void) { return 1; }
uint32_t dwc2_irq_storms(void) { return 0U; }
void     dwc2_set_rx_port(ipc_port_t p) { (void)p; }
uint32_t dwc2_rx_read(uint8_t *b, uint32_t n) { (void)b; (void)n; return 0U; }

enum log_level log_get_level(void) { return g_log_lvl; }
void     log_set_level(enum log_level l) { g_log_lvl = l; }
int      log_get_input_trace(void) { return g_log_input; }
void     log_set_input_trace(int e) { g_log_input = e; }
uint32_t log_dropped_lines(void) { return 0U; }

void     pm_get_stats(struct pm_stats *out) { memset(out, 0, sizeof(*out)); }
void     pm_enter_dim(void) {}
void     pm_enter_sleep(void) {}
void     pm_wake(void) {}
void     pm_set_auto_sleep_ms(uint32_t ms) { g_pm_sleep_ms = ms; }
uint32_t pm_get_auto_sleep_ms(void) { return g_pm_sleep_ms; }
void     pm_set_auto_dim_ms(uint32_t ms) { g_pm_dim_ms = ms; }
uint32_t pm_get_auto_dim_ms(void) { return g_pm_dim_ms; }

void     pmu_poll(void) {}
void     pmu_get_state(struct pmu_state *out) { memset(out, 0, sizeof(*out)); }
int      pmu_reg_read(uint8_t r, uint8_t *v) { (void)r; *v = 0U; return PMU_OK; }
int      pmu_set_user_charge(int en) { (void)en; return PMU_OK; }
int      pmu_adc_read_raw(uint8_t ch, uint16_t *o) { (void)ch; *o = 750U; return PMU_OK; }
uint16_t pmu_adc_raw_to_mv(uint16_t r) { (void)r; return 3750U; }
void     pmu_set_vbat_ch(uint8_t ch) { (void)ch; }
const char *pmu_chg_name(uint8_t t) { (void)t; return "NONE"; }

void     rtc_read_counters(uint32_t *sub, uint32_t *sec) { *sub = 1U; *sec = 2U; }
uint32_t rtc_subsec(void) { return 1U; }
void     rtc_get_datetime(uint16_t *y, uint8_t *mo, uint8_t *d, uint8_t *w,
                          uint8_t *hh, uint8_t *mm, uint8_t *ss) {
    *y = 2026U; *mo = 12U; *d = 23U; *w = 3U; *hh = 10U; *mm = 0U; *ss = 0U;
}
void     kpd_read_raw(uint32_t *lo, uint32_t *hi) { *lo = 0xFFFFFFFFU; *hi = 0xFFFFFFFFU; }
uint32_t kpd_pressed_mask(void) { return 0U; }
uint32_t kpd_irq_count(void) { return 0U; }
uint32_t kpd_dropped_events(void) { return 0U; }

int      i2c_init(enum i2c_bus b) { (void)b; return I2C_OK; }
int      i2c_probe(enum i2c_bus b, uint8_t a) { (void)b; (void)a; return I2C_ERR_NACK; }
int      i2c_write(enum i2c_bus b, uint8_t a, const uint8_t *d, uint32_t n) { (void)b; (void)a; (void)d; (void)n; return I2C_OK; }
int      i2c_write_read(enum i2c_bus b, uint8_t a, const uint8_t *tx, uint32_t tn, uint8_t *rx, uint32_t rn) {
    (void)b; (void)a; (void)tx; (void)tn; memset(rx, 0xAA, rn); return I2C_OK;
}
int      i2c_line_state(enum i2c_bus b, uint32_t *s, uint32_t *d) { (void)b; *s = 0x1700U; *d = 0x1700U; return I2C_OK; }

void     tsp_get_state(struct tsp_state *o) { memset(o, 0, sizeof(*o)); }
int      tsp_power(int on) { (void)on; return TSP_OK; }
int      tsp_sample_once(uint8_t r[10]) { memset(r, 0, 10U); return TSP_OK; }

int      lcd_set_backlight(uint8_t p) { g_lcd_bl = p; return LCD_OK; }
int      lcd_fill(uint16_t c) { g_lcd_fill_val = c; return LCD_OK; }
int      lcd_present_full(void) { return LCD_OK; }
void     lcd_get_dma_stats(uint32_t *i, uint32_t *w, int *e) { *i = 1U; *w = 1U; *e = 1; }

int      fbcon_init(uint16_t fg, uint16_t bg) { (void)fg; (void)bg; g_fb_ready = 1; return 0; }
int      fbcon_is_ready(void) { return g_fb_ready; }
void     fbcon_set_enabled(int e) { g_fb_ready = e; }
void     fbcon_clear(void) { g_fb_clears++; }
void     fbcon_puts(const char *s) { (void)s; g_fb_puts++; }
void     fbcon_putc(char c) { (void)c; }
void     fbcon_flush(void) {}

int      ui_host_init(void) { g_ui_active = 1; return 0; }
int      ui_host_restart(void) { g_ui_active = 1; return 0; }
int      ui_host_crash_test(void) { return 0; }
int      ui_host_is_active(void) { return g_ui_active; }
void     ui_host_set_enabled(int e) { g_ui_active = e; }
enum ui_theme_id ui_host_get_theme(void) { return g_ui_theme; }
void     ui_host_set_theme(enum ui_theme_id t) { g_ui_theme = t; }

int      sched_is_running(void) { return 0; }
thread_id_t thread_current_id(void) { return THREAD_MAIN_ID; }
int      thread_create(const char *n, thread_fn_t e, void *a, enum thread_prio p, uint32_t s, thread_id_t *o) {
    (void)n; (void)e; (void)a; (void)p; (void)s; (void)o; return -1;
}
void     thread_sleep_ms(uint32_t ms) { (void)ms; }
void     thread_exit(int32_t c) { (void)c; for (;;) {} }
int      thread_join(thread_id_t i, int32_t *o, uint32_t t) { (void)i; (void)o; (void)t; return -1; }
int      thread_kill(thread_id_t i) { (void)i; return 0; }
uint32_t thread_list(struct thread_info *l, uint32_t m) { (void)l; (void)m; return 0U; }
const char *thread_state_name(uint8_t s) { (void)s; return "READY"; }

int      usrtest_run(void) { return 0; }

int      audio_init(void) { return AUDIO_OK; }
int      audio_init_xpeek(void) { return AUDIO_OK; }
int      audio_init_nand(void) { return AUDIO_OK; }
void     audio_get_state(struct audio_state *o) { memset(o, 0, sizeof(*o)); }
void     audio_get_debug(struct audio_debug *o) { memset(o, 0, sizeof(*o)); }
int      audio_set_route(enum audio_route r) { (void)r; return AUDIO_OK; }
int      audio_set_volume(uint8_t v) { (void)v; return AUDIO_OK; }
int      audio_set_mute(int m) { (void)m; return AUDIO_OK; }
int      audio_tone_start(uint16_t f, uint16_t f2, uint16_t ms, uint8_t v) { (void)f; (void)f2; (void)ms; (void)v; return AUDIO_OK; }
int      audio_play_chime(enum audio_chime_id id) { (void)id; return AUDIO_OK; }
int      audio_pcm_rx_start(enum audio_mic m) { (void)m; return AUDIO_OK; }
int      audio_pcm_rx_stop(void) { return AUDIO_OK; }
int      audio_set_mic_gain(uint8_t g) { (void)g; return AUDIO_OK; }
int      audio_set_loopback(int e) { (void)e; return AUDIO_OK; }
int      audio_dsp_raw_cmd(uint16_t c, const uint16_t *w, uint32_t n) {
    (void)w;
    g_last_audio_cmd = c;
    g_last_audio_n = n;
    return AUDIO_OK;
}
void     audio_stop_all(void) {}
void     fmr_probe(struct fmr_state *out) {
    if (out != NULL) {
        memset(out, 0, sizeof(*out));
        out->probed = 1U;
        out->raw_2fa8 = 0xCAFEBABEU;
        out->freq_10khz = 9850U;
    }
}
void     fmr_get_state(struct fmr_state *out) { fmr_probe(out); }
int      fmr_set_power(int on) { (void)on; return FMR_OK; }
int      fmr_set_freq(uint32_t f) { return (f >= 7600U && f <= 10800U) ? FMR_OK : FMR_ERR_INVAL; }
int      fmr_set_mute(int m) { (void)m; return FMR_OK; }
int      fmr_set_speaker(int s) { (void)s; return FMR_OK; }
int      fmr_set_volume(uint8_t v) { (void)v; return FMR_OK; }
int      fmr_read_rssi(void) { return 42; }

int      gsm_rx_probe(struct gsm_rx_state *out) {
    if (out != NULL) {
        memset(out, 0, sizeof(*out));
        out->probed = 1U;
        out->mod_id = 0x0400U;
    }
    return GSM_RX_OK;
}
void     gsm_rx_get_state(struct gsm_rx_state *out) { (void)gsm_rx_probe(out); }
int      gsm_rx_init(void) { return GSM_RX_OK; }
int      gsm_rx_calc_pll(uint32_t arfcn, struct gsm_pll_cfg *out) {
    if (out == NULL || arfcn > 124U) {
        return GSM_RX_ERR_INVAL;
    }
    memset(out, 0, sizeof(*out));
    out->band = GSM_BAND_900;
    out->freq_100khz = 9350U + 2U * arfcn;
    return GSM_RX_OK;
}
int      gsm_rx_tune_arfcn(uint32_t arfcn, uint32_t neg_dbm, struct gsm_pll_cfg *out) {
    (void)neg_dbm;
    return gsm_rx_calc_pll(arfcn, out);
}
int      gsm_rx_set_gain(uint32_t neg_dbm) { (void)neg_dbm; return GSM_RX_OK; }
int      gsm_rx_rf_write_raw(uint32_t word) { (void)word; return GSM_RX_OK; }
int      gsm_rx_set_afc(uint16_t dac_13b, uint8_t flags) {
    (void)dac_13b;
    (void)flags;
    return GSM_RX_OK;
}
int      gsm_rx_arm_rx_window(uint16_t qb_start, uint16_t width_qb) {
    (void)qb_start;
    (void)width_qb;
    return GSM_RX_OK;
}
uint32_t gsm_rx_dsp_read_d2a(void) { return 0U; }
int      gsm_rx_dsp_cfg_rx_slot(uint16_t slot_id, uint16_t mode,
                                uint16_t a3, uint16_t a4, uint16_t a5) {
    (void)slot_id;
    (void)mode;
    (void)a3;
    (void)a4;
    (void)a5;
    return GSM_RX_OK;
}
int      gsm_rx_dsp_send_modem_cmd(uint16_t cmd, const uint16_t *args, uint32_t n_args) {
    (void)cmd;
    (void)args;
    (void)n_args;
    return GSM_RX_OK;
}
uint32_t gsm_rx_read_qb(void) { return 1234U; }
void     gsm_rx_set_irq_mask(uint32_t mask) { (void)mask; }
void     gsm_rx_stop(void) {}
void     msleep(uint32_t ms) { (void)ms; }
void     platform_udelay(uint32_t us) { (void)us; }

int wifi_probe_usif(struct wifi_usif_probe *out) {
    if (out != NULL) {
        memset(out, 0, sizeof(*out));
        out->probed = 1U;
        out->bus_ok = 1U;
        out->id = 0x02015181U;
    }
    return WIFI_OK;
}
static uint8_t g_mock_wifi_state;
void wifi_get_state(struct wifi_state *out) {
    if (out != NULL) {
        memset(out, 0, sizeof(*out));
        out->inited = 1U;
        out->link_state = g_mock_wifi_state;
        out->usif.bus_ok = 1U;
        out->usif.id = 0x02015181U;
    }
}
uint32_t wifi_get_bss_list(struct wifi_bss *out, uint32_t max_entries) {
    (void)out;
    (void)max_entries;
    return 0U;
}
int wifi_poll(uint32_t max_frames) { (void)max_frames; return 0; }
int wifi_scan(uint8_t scan_type) { (void)scan_type; return WIFI_ERR_STATE; }
int wifi_scan_ssid(uint8_t scan_type, const char *ssid) {
    (void)scan_type;
    if (ssid != NULL && ssid[0] != '\0') {
        return WIFI_OK;
    }
    return WIFI_ERR_STATE;
}
int wifi_connect_open(const char *ssid, uint16_t freq_mhz) {
    (void)freq_mhz;
    if (ssid == NULL || ssid[0] == '\0') {
        return WIFI_ERR_INVAL;
    }
    g_mock_wifi_state = WIFI_STATE_CONNECTED;
    return WIFI_OK;
}
int wifi_connect_wpa2_psk_passphrase(const char *ssid, const char *passphrase, uint16_t freq_mhz) {
    (void)freq_mhz;
    if (ssid == NULL || passphrase == NULL || strlen(passphrase) < 8U) {
        return WIFI_ERR_INVAL;
    }
    g_mock_wifi_state = WIFI_STATE_CONNECTED;
    return WIFI_OK;
}
int wifi_disconnect(void) {
    g_mock_wifi_state = WIFI_STATE_WMI_READY;
    return WIFI_OK;
}
int wifi_wmi_raw_cmd(uint16_t cmd_id, const uint8_t *body, uint16_t body_len) {
    (void)cmd_id; (void)body; (void)body_len;
    return WIFI_OK;
}
int wifi_power_off(void) { g_mock_wifi_state = WIFI_STATE_OFF; return WIFI_OK; }
void wifi_usif2_dump_regs(struct wifi_usif2_regs *out) {
    if (out != NULL) {
        memset(out, 0, sizeof(*out));
        out->id = 0x000001C0U;
    }
}
int wifi_usif2_spi_init(uint32_t bgr_div) {
    return (bgr_div >= 1U && bgr_div <= 511U) ? WIFI_OK : WIFI_ERR_INVAL;
}
void wifi_usif2_set_pinmux(int enable) {
    (void)enable;
}
int wifi_usif2_spi_xfer(const uint8_t *tx, uint8_t *rx, uint32_t len) {
    (void)tx;
    if (len == 0U || len > 512U) {
        return WIFI_ERR_INVAL;
    }
    if (rx != NULL) {
        memset(rx, 0xA5, len);
    }
    return WIFI_OK;
}
void wifi_ar6k_cs_set(int active_low) { (void)active_low; }
int wifi_ar6k_reg_read(uint16_t reg, uint16_t *out_val) {
    (void)reg;
    if (out_val == NULL) {
        return WIFI_ERR_INVAL;
    }
    *out_val = 0x0C5BU;
    return WIFI_OK;
}
int wifi_ar6k_reg_write(uint16_t reg, uint16_t val) {
    (void)reg;
    (void)val;
    return WIFI_OK;
}
int wifi_ar6k_ext_read(uint16_t ext_addr, uint8_t *buf, uint32_t len) {
    (void)ext_addr;
    if (buf == NULL || len == 0U) {
        return WIFI_ERR_INVAL;
    }
    memset(buf, 0x11, len);
    return WIFI_OK;
}
int wifi_ar6k_ext_write(uint16_t ext_addr, const uint8_t *buf, uint32_t len) {
    (void)ext_addr;
    (void)buf;
    return (len > 0U) ? WIFI_OK : WIFI_ERR_INVAL;
}
int wifi_ar6k_bmi_get_target_info(uint32_t *out_ver, uint32_t *out_type, uint32_t *out_raw0) {
    if (out_raw0 != NULL) { *out_raw0 = 0xFFFFFFFFU; }
    if (out_ver != NULL)  { *out_ver = 0x30000582U; }
    if (out_type != NULL) { *out_type = TARGET_TYPE_AR6003; }
    return WIFI_OK;
}
int wifi_ar6k_boot_fw(uint32_t mode, struct wifi_boot_diag *diag) {
    (void)mode;
    if (diag != NULL) {
        diag->stage = 9U; diag->detail = 0x00542800U;
        diag->ver = 0x30000582U; diag->type = TARGET_TYPE_AR6003;
        diag->bd_addr = 0x00542800U; diag->be_addr = 0x00542330U;
        diag->cal_word0 = 0x00000800U; diag->app_word0 = 0U; diag->pat_word0 = 0x0057FEDCU;
        diag->r40c4 = 0U; diag->r180c0 = 0U; diag->r4028 = 0U; diag->r4000 = 0U;
        diag->hi_opt = 0x1241U; diag->hi_fail = 0U;
        diag->hi_blk_sz = 4U; diag->hi_refclk = 26000000U;
    }
    return WIFI_OK;
}
int wifi_ar6k_power_up(uint32_t bgr_div) {
    return (bgr_div >= 1U && bgr_div <= 511U) ? WIFI_OK : WIFI_ERR_INVAL;
}
int wifi_ar6k_power_down(void) { return WIFI_OK; }

static int g_mock_wifi_svc_running;
static uint32_t g_mock_wifi_svc_calls;
int wifi_svc_is_running(void) { return g_mock_wifi_svc_running; }
int wifi_svc_is_busy(void) { return 0; }
int wifi_svc_hw_try_lock(int require_off) { (void)require_off; return WIFI_SVC_OK; }
void wifi_svc_hw_unlock(void) {}
int wifi_svc_boot(uint32_t mode) { (void)mode; g_mock_wifi_svc_calls++; return WIFI_SVC_OK; }
int wifi_svc_scan(const char *ssid) { (void)ssid; g_mock_wifi_svc_calls++; return WIFI_SVC_OK; }
int wifi_svc_connect(const char *ssid, const char *passphrase) {
    (void)ssid; (void)passphrase; g_mock_wifi_svc_calls++; return WIFI_SVC_OK;
}
int wifi_svc_disconnect(void) { g_mock_wifi_svc_calls++; return WIFI_SVC_OK; }
int wifi_svc_off(void) { g_mock_wifi_svc_calls++; return WIFI_SVC_OK; }
int wifi_svc_dhcp(void) { g_mock_wifi_svc_calls++; return WIFI_SVC_OK; }
int wifi_svc_ping(const char *host, uint32_t count) {
    (void)host; (void)count; g_mock_wifi_svc_calls++; return WIFI_SVC_OK;
}
int wifi_svc_ping6(const char *host, uint32_t count) {
    (void)host; (void)count; g_mock_wifi_svc_calls++; return WIFI_SVC_OK;
}
int wifi_svc_dns(const char *host) { (void)host; g_mock_wifi_svc_calls++; return WIFI_SVC_OK; }
int wifi_svc_dns6(const char *host) { (void)host; g_mock_wifi_svc_calls++; return WIFI_SVC_OK; }
int wifi_svc_http(const char *host, const char *path) {
    (void)host; (void)path; g_mock_wifi_svc_calls++; return WIFI_SVC_OK;
}
int wifi_svc_set_pm_policy(uint32_t policy) {
    (void)policy; g_mock_wifi_svc_calls++; return WIFI_SVC_OK;
}
uint32_t wifi_svc_get_pm_policy(void) { return WIFI_PM_AUTO; }
void net_get_state(struct net_state *out) { memset(out, 0, sizeof(*out)); }
void net_fmt_ip4(uint32_t ip, char *buf, size_t cap) {
    (void)ip;
    if (buf != NULL && cap > 0U) {
        snprintf(buf, cap, "0.0.0.0");
    }
}
void net_fmt_ip6(const uint8_t ip6[16], char *buf, size_t cap) {
    (void)ip6;
    if (buf != NULL && cap > 0U) {
        snprintf(buf, cap, "::");
    }
}

void bt_usif3_dump_regs(struct bt_usif3_regs *out) { memset(out, 0, sizeof(*out)); }
void bt_get_state(struct bt_state *out) { memset(out, 0, sizeof(*out)); }
int  bt_bccmd_set_pskey(uint16_t pskey, uint16_t store,
                        const uint16_t *words, uint16_t nwords) {
    (void)pskey; (void)store; (void)words; (void)nwords;
    return BT_OK;
}
int  bt_bccmd_warm_reset(void) { return BT_OK; }
uint32_t bt_bcsp_encode_frame(uint8_t seq, uint8_t ack, uint8_t rel, uint8_t ch,
                              const uint8_t *payload, uint16_t len,
                              uint8_t *out, uint32_t out_cap) {
    (void)seq; (void)ack; (void)rel; (void)ch; (void)payload; (void)len;
    (void)out; (void)out_cap;
    return 0U;
}

#include "fs.h"
#include "mm.h"
#include "sd.h"
#include <stdlib.h>
void *kmalloc_aligned(size_t size, size_t align) { (void)align; return malloc(size); }
void *kmalloc_dma(size_t size, size_t align) { (void)align; return malloc(size); }
void  kfree(void *ptr) { free(ptr); }
void  kfree_dma(void *ptr) { free(ptr); }
void sd_probe(struct sd_regs *out) { memset(out, 0, sizeof(*out)); }
void sd_set_pinmux(int on) { (void)on; }
void sd_set_vmmc(int on) { (void)on; }
int  sd_set_dma_mode(int enable) { (void)enable; return SD_OK; }
int  sd_set_irq_mode(int enable) { (void)enable; return SD_OK; }
int  sd_set_acmd12_mode(int enable) { (void)enable; return SD_OK; }
int  sd_set_high_speed(int enable) { (void)enable; return SD_OK; }
int  sd_card_present(void) { return 1; }
void sd_get_stats(struct sd_stats *out) { memset(out, 0, sizeof(*out)); }
void sd_reset_stats(void) {}
void sd_set_irq_wait(sd_irq_wait_fn_t fn) { (void)fn; }
void sd_irq_handler(uint32_t src) { (void)src; }
int  fs_mount(const struct blk_dev *dev) { (void)dev; return 0; }
void fs_unmount(void) {}
int  fs_is_mounted(void) { return 0; }
void fs_get_info(struct fs_info *out) { memset(out, 0, sizeof(*out)); }
const char *fs_type_name(uint8_t type) { (void)type; return "none"; }
int  fs_last_err(void) { return 0; }
int  fs_readdir(const char *p, struct fs_dirent *out, uint32_t m, uint32_t *c) {
    (void)p; (void)out; (void)m; if (c) *c = 0U; return 0;
}
int  fs_stat(const char *p, struct fs_dirent *out) {
    (void)p; memset(out, 0, sizeof(*out)); return 0;
}
int  fs_read(const char *p, uint32_t off, void *b, uint32_t l, uint32_t *r) {
    (void)p; (void)off; (void)b; (void)l; if (r) *r = 0U; return 0;
}
int  fs_write(const char *p, const void *b, uint32_t l, int a) {
    (void)p; (void)b; (void)l; (void)a; return 0;
}
int  fs_mkdir(const char *p) { (void)p; return 0; }
int  fs_unlink(const char *p) { (void)p; return 0; }
int  sd_hw_init(void) { return SD_OK; }
int  sd_set_clk_hz(uint32_t target_hz) { (void)target_hz; return SD_OK; }
int  sd_raw_cmd(uint8_t idx, uint32_t arg, uint8_t rt, uint32_t out[4]) {
    (void)idx; (void)arg; (void)rt; if (out) memset(out, 0, 16); return SD_OK;
}
int  sd_init(void) { return SD_OK; }
int  sd_set_bus_width(uint8_t w) { (void)w; return SD_OK; }
int  sd_read_blocks(uint32_t lba, uint32_t cnt, void *buf) {
    (void)lba; memset(buf, 0, cnt * SD_BLOCK_SIZE); return SD_OK;
}
int  sd_write_blocks(uint32_t lba, uint32_t cnt, const void *buf) {
    (void)lba; (void)cnt; (void)buf; return SD_OK;
}
void sd_get_info(struct sd_info *out) { memset(out, 0, sizeof(*out)); }
void sd_deinit(int restore_pinmux) { (void)restore_pinmux; }
int  bt_power_en(int on) { (void)on; return BT_OK; }
int  bt_hw_power_on(void) { return BT_OK; }
int  bt_hw_power_off(void) { return BT_OK; }
int  bt_usif3_uart_init(uint32_t bgr, uint32_t fdiv, uint32_t prtc) {
    (void)bgr; (void)fdiv; (void)prtc; return BT_OK;
}
int  bt_usif3_uart_init_stock(uint32_t prtc) { (void)prtc; return BT_OK; }
int  bt_usif3_uart_init_stock_1843200(uint32_t prtc) { (void)prtc; return BT_OK; }
int  bt_csr8810_bootstrap_mode(uint32_t mode) { return (mode <= BT_BOOT_MODE_STOCK_KEEP_FTRIM) ? BT_OK : BT_ERR_INVAL; }
int  bt_bccmd_radiotest(uint16_t test_id, uint16_t p1, uint16_t p2, uint16_t p3, uint16_t *stat_out) {
    (void)test_id; (void)p1; (void)p2; (void)p3;
    if (stat_out != NULL) *stat_out = 0U;
    return BT_OK;
}
int  bt_patch_probe(uint32_t test_case) { return (test_case <= 7U) ? BT_OK : BT_ERR_INVAL; }
int  bt_finish_hci_setup(void) { return BT_OK; }
void bt_usif3_set_pinmux(int on, uint32_t p49, uint32_t p50) { (void)on; (void)p49; (void)p50; }
int  bt_pcl_pulse(uint32_t addr, uint32_t lo, uint32_t hi) {
    (void)lo; (void)hi;
    return (addr >= BT_PCL_RANGE_START && addr <= BT_PCL_RANGE_END && (addr & 3U) == 0U) ? BT_OK : BT_ERR_INVAL;
}
int  bt_uart_write(const uint8_t *buf, uint32_t len) { (void)buf; (void)len; return BT_OK; }
uint32_t bt_uart_read(uint8_t *buf, uint32_t cap, uint32_t timeout_ms) {
    (void)buf; (void)cap; (void)timeout_ms; return 0U;
}
void bt_uart_flush_rx(void) {}
int  bt_bcsp_sync(uint32_t max_tries) { (void)max_tries; return BT_OK; }
int  bt_hci_bringup_info(void) { return BT_OK; }
int  bt_hci_inquiry_cancel(uint8_t *hci_status_out) {
    if (hci_status_out != NULL) *hci_status_out = 0x00U;
    return BT_OK;
}
int  bt_bcsp_hci_cmd(uint16_t opcode, const uint8_t *params, uint8_t plen,
                     uint8_t *evt_out, uint32_t evt_cap, uint32_t *evt_len_out,
                     uint32_t timeout_ms) {
    (void)opcode; (void)params; (void)plen; (void)evt_out; (void)evt_cap; (void)timeout_ms;
    if (evt_len_out != NULL) *evt_len_out = 0U;
    return BT_OK;
}
int  bt_up(void) { return BT_OK; }
int  bt_off(void) { return BT_OK; }
int  bt_bccmd_get_u16(uint16_t varid, uint16_t *val_out) {
    (void)varid;
    if (val_out != NULL) *val_out = 0U;
    return BT_OK;
}
int  bt_bccmd_set_u16(uint16_t varid, uint16_t val) {
    (void)varid; (void)val;
    return BT_OK;
}
int  bt_bccmd_get_u32(uint16_t varid, uint32_t *val_out) {
    (void)varid;
    if (val_out != NULL) *val_out = 0x1000U;
    return BT_OK;
}
int  bt_bcsp_ch_probe(uint8_t ch, const uint8_t *payload, uint16_t plen,
                      uint8_t *rx_ch_out, uint8_t *rx_out, uint32_t rx_cap,
                      uint32_t *rx_len_out, uint32_t timeout_ms) {
    (void)payload; (void)plen; (void)rx_out; (void)rx_cap; (void)timeout_ms;
    if (ch > 15U) return BT_ERR_INVAL;
    if (rx_ch_out) *rx_ch_out = ch;
    if (rx_len_out) *rx_len_out = 0U;
    return BT_ERR_TIMEOUT;
}
int  bt_bccmd_get_raw(uint16_t varid, uint16_t *stat_out, uint16_t *words_out,
                      uint16_t max_words, uint16_t *nwords_out) {
    (void)varid;
    if (stat_out != NULL) *stat_out = 0U;
    if (words_out != NULL && max_words > 0U) words_out[0] = 0U;
    if (nwords_out != NULL) *nwords_out = (max_words > 0U) ? 1U : 0U;
    return BT_OK;
}
void bt_drain_unsolicited(uint32_t wait_ms) { (void)wait_ms; }
int  bt_bccmd_ps_next(uint16_t prev_key, uint16_t store, uint16_t *next_key_out) {
    (void)store;
    if (next_key_out != NULL) *next_key_out = (prev_key == 0U) ? 0x0001U : 0U;
    return BT_OK;
}
void bt_dump_soc_regs(struct bt_soc_regs *out) {
    if (out != NULL) memset(out, 0, sizeof(*out));
}
uint32_t bt_sample_clk32k_pin(uint32_t samples, uint32_t *or_out, uint32_t *and_out) {
    (void)samples;
    if (or_out != NULL) *or_out = BT_PCL_CLK_EN;
    if (and_out != NULL) *and_out = BT_PCL_CLK_EN;
    return 0U;
}
int  bt_pmu_read_regs(uint8_t start_reg, uint8_t *out, uint32_t len) {
    (void)start_reg;
    if (out != NULL) memset(out, 0, len);
    return BT_OK;
}
uint32_t bt_get_hq_pkt(uint8_t *out, uint32_t cap, uint16_t *full_len_out) {
    (void)out; (void)cap;
    if (full_len_out != NULL) *full_len_out = 0U;
    return 0U;
}
int  bt_bccmd_get_pskey(uint16_t pskey, uint16_t *words_out, uint16_t max_words, uint16_t *words_len_out) {
    (void)pskey;
    if (words_out != NULL && max_words > 0U) words_out[0] = 0x1234U;
    if (words_len_out != NULL) *words_len_out = 1U;
    return BT_OK;
}
int  bt_set_discoverable(int on) { (void)on; return BT_OK; }
int  bt_set_local_name(const char *name) { (void)name; return BT_OK; }
int  bt_scan(uint8_t dur, struct bt_scan_dev *out, uint32_t max_d, uint32_t *out_cnt) {
    (void)dur; (void)out; (void)max_d;
    if (out_cnt != NULL) *out_cnt = 0U;
    return BT_OK;
}
int  bt_probe(struct bt_probe_result *res, uint32_t prtc_extra) {
    (void)prtc_extra; memset(res, 0, sizeof(*res)); res->uart_ok = 1U; return BT_OK;
}

int main(void) {
    shell_init();

    /* Basic & NULL / empty / unknown */
    assert(shell_exec_line(NULL) == -1);
    assert(shell_exec_line("") == 0);
    assert(shell_exec_line("   \t  ") == 0);
    assert(shell_exec_line("no_such_cmd") == -1);

    /* Table-driven commands + min/max argc enforcement */
    assert(shell_exec_line("help") == 0);
    assert(shell_exec_line("help extra") == -1);
    assert(shell_exec_line("info") == 0);
    assert(shell_exec_line("info x") == -1);
    assert(shell_exec_line("mmu") == 0);
    assert(shell_exec_line("ipc") == 0);
    assert(shell_exec_line("icu") == 0);
    assert(shell_exec_line("icu 51") == 0);
    assert(shell_exec_line("icu 0") == -1);
    assert(shell_exec_line("icu 128") == -1);
    assert(shell_exec_line("rtc") == 0);
    assert(shell_exec_line("kpd") == 0);
    assert(shell_exec_line("usrtest") == 0);
    assert(shell_exec_line("ps") == 0);

    /* rd / wr validation via unified CATFISHOS_HOST_MMIO_HOOK */
    assert(shell_exec_line("rd 0x0 1") == -1);
    assert(shell_exec_line("rd 0x60000001 1") == -1);
    assert(shell_exec_line("rd 0x60000000 33") == -1);
    assert(shell_exec_line("rd 0x60000000 4") == 0);
    assert(shell_exec_line("wr 0xE49010B0 0xdeadbeef") == 0);
    assert(g_wr_count == 1U && g_wr_addr == 0xE49010B0U && g_wr_val == 0xDEADBEEFU);
    assert(shell_exec_line("wr 0xE49010B2 1") == -1);
    assert(shell_exec_line("wr 0xE49010B0") == -1);
    assert(shell_exec_line("wr 0x4001E440 0x0") == -1); /* OneNAND guard */

    /* Too many arguments (> SHELL_MAX_TOKENS = 20) */
    assert(shell_exec_line("audio cmd 20 1 2 3 4 5 6 7 8 9 a b c d e f 0 1 2") == -1);
    assert(shell_exec_line("audio cmd 20 1 2 3 4") == 0);
    assert(g_last_audio_cmd == 20U && g_last_audio_n == 4U);
    assert(shell_exec_line("audio cmd 20 zzzz") == -1);
    assert(shell_exec_line("audio dbg") == 0);
    assert(shell_exec_line("audio probe tone") == -1); /* removed in Stage 1 */
    assert(shell_exec_line("fmr") == 0);
    assert(shell_exec_line("fmr probe") == 0);
    assert(shell_exec_line("fmr on") == 0);
    assert(shell_exec_line("fmr freq 9850") == 0);
    assert(shell_exec_line("fmr freq 5000") == -1);
    assert(shell_exec_line("fmr mute 1") == 0);
    assert(shell_exec_line("fmr mute 2") == -1);
    assert(shell_exec_line("fmr spk 0") == 0);
    assert(shell_exec_line("fmr vol 80") == 0);
    assert(shell_exec_line("fmr vol 101") == -1);
    assert(shell_exec_line("fmr rssi") == 0);
    assert(shell_exec_line("fmr off") == 0);
    assert(shell_exec_line("fmr bogus") == -1);

    assert(shell_exec_line("wifi") == 0);
    assert(shell_exec_line("wifi status") == 0);
    assert(shell_exec_line("wifi probe") == 0);
    assert(shell_exec_line("wifi regs") == 0);
    assert(shell_exec_line("wifi spi init") == 0);
    assert(shell_exec_line("wifi spi init 16") == 0);
    assert(shell_exec_line("wifi spi init 0") == -1);
    assert(shell_exec_line("wifi mux on") == 0);
    assert(shell_exec_line("wifi mux off") == 0);
    assert(shell_exec_line("wifi mux bogus") == -1);
    assert(shell_exec_line("wifi spi xfer c2000000") == 0);
    assert(shell_exec_line("wifi spi xfer c20") == -1);
    assert(shell_exec_line("wifi spi xfer zz") == -1);
    assert(shell_exec_line("wifi up") == 0);
    assert(shell_exec_line("wifi spi info") == 0);
    assert(shell_exec_line("wifi spi dump") == 0);
    assert(shell_exec_line("wifi erd 0400 4") == 0);
    assert(shell_exec_line("wifi erd 0400 32") == -1);
    assert(shell_exec_line("wifi bmi") == 0);
    assert(shell_exec_line("wifi reg 0200") == 0);
    assert(shell_exec_line("wifi reg 0400 0001") == 0);
    assert(shell_exec_line("wifi reg 7fff") == -1);
    assert(shell_exec_line("wifi down") == 0);
    assert(shell_exec_line("wifi bss") == 0);
    assert(shell_exec_line("wifi poll") == 0);
    assert(shell_exec_line("wifi poll 0") == 0);
    assert(shell_exec_line("wifi poll 9999") == -1);
    assert(shell_exec_line("wifi scan") == -1);
    assert(shell_exec_line("wifi scan MyGuest") == 0);
    assert(shell_exec_line("wifi connect TestAP") == 0);
    assert(shell_exec_line("wifi connect TestAP secretpass") == 0);
    assert(shell_exec_line("wifi disconnect") == 0);
    assert(shell_exec_line("wifi off") == 0);
    assert(shell_exec_line("wifi wmi 003a 01 01") == 0);
    assert(shell_exec_line("wifi wmi 003b") == 0);
    assert(shell_exec_line("wifi wmi zzz") == -1);
    assert(shell_exec_line("wifi bogus") == -1);
    /* Async wifi_svc dispatch path */
    g_mock_wifi_svc_running = 1;
    g_mock_wifi_svc_calls = 0U;
    assert(shell_exec_line("wifi boot 0") == 0);
    assert(shell_exec_line("wifi scan") == 0);
    assert(shell_exec_line("wifi connect TestAP secretpass") == 0);
    assert(shell_exec_line("wifi disconnect") == 0);
    assert(shell_exec_line("wifi ip") == 0);
    assert(shell_exec_line("wifi dhcp") == 0);
    assert(shell_exec_line("wifi ping 1.1.1.1") == 0);
    assert(shell_exec_line("wifi ping 1.1.1.1 2") == 0);
    assert(shell_exec_line("wifi ping 1.1.1.1 99") == -1);
    assert(shell_exec_line("wifi dns example.com") == 0);
    assert(shell_exec_line("wifi http example.com /") == 0);
    assert(shell_exec_line("wifi off") == 0);
    assert(g_mock_wifi_svc_calls == 10U);
    g_mock_wifi_svc_running = 0;

    /* Subcommand bounds */
    assert(shell_exec_line("bt status") == 0);
    assert(shell_exec_line("bt diag") == 0);
    assert(shell_exec_line("bt dump") == 0);
    assert(shell_exec_line("wifi diag") == 0);
    assert(shell_exec_line("audio diag") == 0);
    assert(shell_exec_line("bt up") == 0);
    assert(shell_exec_line("bt psget 1ea") == 0);
    assert(shell_exec_line("bt pio") == 0);
    assert(shell_exec_line("bt pio 6 6") == 0);
    assert(shell_exec_line("bt hcird") == 0);
    assert(shell_exec_line("bt wrsttest 0") == 0);
    assert(shell_exec_line("bt wrsttest 11") == 0);
    assert(shell_exec_line("bt wrsttest 12") == -1);
    assert(shell_exec_line("bt debug") == 0);
    assert(shell_exec_line("bt varscan") == 0);
    assert(shell_exec_line("bt varscan full") == 0);
    assert(shell_exec_line("bt varscan 2819 281c") == 0);
    assert(shell_exec_line("bt varscan 281c 2819") == -1);
    assert(shell_exec_line("bt varscan 2800 2c00") == -1);
    assert(shell_exec_line("bt ch 12 00") == -1);
    assert(shell_exec_line("bt ch 16 00") == -1);
    assert(shell_exec_line("bt radiotest 0") == 0);
    assert(shell_exec_line("bt radiotest 2 2441") == 0);
    assert(shell_exec_line("bt buildname") == 0);
    assert(shell_exec_line("bt patchtest") == 0);
    assert(shell_exec_line("bt patchtest 5") == 0);
    assert(shell_exec_line("bt patchtest all") == 0);
    assert(shell_exec_line("bt patchtest 8") == -1);
    assert(shell_exec_line("bt vis on") == 0);
    assert(shell_exec_line("bt name CatFishOS") == 0);
    assert(shell_exec_line("bt scan 2") == 0);
    assert(shell_exec_line("bt off") == 0);
    assert(shell_exec_line("bt pwr on") == 0);
    assert(shell_exec_line("bt init") == 0);
    assert(shell_exec_line("bt sweep") == -1);
    assert(shell_exec_line("bt probe") == 0);
    assert(shell_exec_line("bt raw c0 da dc") == 0);
    assert(shell_exec_line("bt reset e4800130 500 700") == 0);
    assert(shell_exec_line("bt bogus") == -1);
    assert(shell_exec_line("lcd bl 75") == 0 && g_lcd_bl == 75U);
    assert(shell_exec_line("lcd bl 101") == -1);
    assert(shell_exec_line("lcd fill f800") == 0 && g_lcd_fill_val == 0xF800U);
    assert(shell_exec_line("lcd fill 10000") == -1);
    assert(shell_exec_line("i2c rd tsp 20 80 17") == -1);
    assert(shell_exec_line("i2c rd tsp 20 80 10") == 0);
    assert(shell_exec_line("pmu ch 16") == -1);
    assert(shell_exec_line("pmu ch 8") == 0);
    assert(shell_exec_line("clk dvfs sched") == 0 && g_dvfs == CPU_DVFS_SCHED);
    assert(shell_exec_line("log level dbg") == 0 && g_log_lvl == LOG_LEVEL_DBG);
    assert(shell_exec_line("pm timeout 60 15") == 0 && g_pm_sleep_ms == 60000U && g_pm_dim_ms == 15000U);
    assert(shell_exec_line("pcl") == 0);
    assert(shell_exec_line("pcl 44") == 0);
    assert(shell_exec_line("pcl 31 35") == 0);
    assert(shell_exec_line("pcl 4b") == -1);
    assert(shell_exec_line("pcl 10 4b") == -1);
    assert(shell_exec_line("pcl 20 10") == -1);
    assert(shell_exec_line("scu") == 0);
    assert(shell_exec_line("scu extra") == -1);

    /* Freeform fb command */
    assert(shell_exec_line("fb   hello world") == 0 && g_fb_puts == 1U);
    assert(shell_exec_line("fb clear") == 0 && g_fb_clears == 1U);
    assert(shell_exec_line("fb") == -1);

    /* Line editing: backspace, DEL, Ctrl-U, tabs, overflow recovery */
    uint32_t wr_before = g_wr_count;
    const char *edit_seq = "wr\t0x60000000\b\b\b\b0000 1234\x7f" "5\r\n"
                           "junk\x15" "help\n";
    shell_feed_bytes(edit_seq, strlen(edit_seq));
    assert(g_wr_count == wr_before + 1U && g_wr_val == 0x1235U);

    char long_line[200];
    memset(long_line, 'a', sizeof(long_line));
    long_line[sizeof(long_line) - 1U] = '\n';
    shell_feed_bytes(long_line, sizeof(long_line));
    shell_feed_bytes("info\n", 5U); /* must recover cleanly after overflow */

    printf("[PASS] test_shell (logs=%u, wr=%u)\n", (unsigned)g_logs, (unsigned)g_wr_count);
    return 0;
}
