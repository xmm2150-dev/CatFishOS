/*
 * ui_abi.h - Shared ABI between SVC32 kernel (ui_host.c) and USR32 CM13 UI.
 *
 * Pure POD structs, constants, and command IDs; zero driver/kernel headers.
 */
#ifndef CATFISHOS_UI_ABI_H
#define CATFISHOS_UI_ABI_H

#include <stdint.h>

#define UI_ABI_LCD_WIDTH   240U
#define UI_ABI_LCD_HEIGHT  320U
#define UI_ABI_KLOG_MAX    1536U
#define UI_ABI_MAX_THREADS 16U
#define UI_ABI_MAX_WIFI    12U
#define UI_ABI_BAT_HIST_MAX 96U

/* Input key codes matching kpd.h / tsp.h (checked by _Static_assert in ui_host.c). */
#define UI_KEY_HOME        1U
#define UI_KEY_POWER       2U
#define UI_KEY_VOL_UP      3U
#define UI_KEY_VOL_DN      4U
#define UI_TKEY_LEFT       1U /* MENU */
#define UI_TKEY_RIGHT      2U /* BACK / HOME */

/* IPC message types sent from kernel ui_host to the USR32 UI port. */
#define IPC_MSG_UI_PM_DIM    0x201U
#define IPC_MSG_UI_PM_UNDIM  0x202U
#define IPC_MSG_UI_PM_SLEEP  0x203U
#define IPC_MSG_UI_PM_WAKE   0x204U
#define IPC_MSG_UI_THEME     0x205U /* arg[0] = 0 light / 1 dark */
#define IPC_MSG_UI_ENABLE    0x206U /* arg[0] = 0 off / 1 on */

/* SYS_UI_CTL command IDs (require CAP_DEVICE_LCD). */
enum ui_ctl_cmd {
    UI_CTL_SET_INPUT_PORT  = 1,
    UI_CTL_GET_STATS       = 2,
    UI_CTL_GET_RTC         = 3,
    UI_CTL_SET_RTC         = 4,
    UI_CTL_GET_BAT_HIST    = 5,
    UI_CTL_GET_BUILD_INFO  = 6,
    UI_CTL_GET_THREADS     = 7,
    UI_CTL_GET_KLOG        = 8,
    UI_CTL_SET_DVFS        = 9,
    UI_CTL_SET_AUTO_TIMEOUT = 10,
    UI_CTL_PM_SLEEP        = 11,
    UI_CTL_SET_CHG_ENABLE  = 12,
    UI_CTL_WIFI_GET_STATE  = 20,
    UI_CTL_WIFI_SET_POWER  = 21,
    UI_CTL_WIFI_SCAN       = 22,
    UI_CTL_WIFI_CONNECT    = 23,
    UI_CTL_WIFI_DISCONNECT = 24,
    UI_CTL_FMR_GET_STATE   = 30,
    UI_CTL_FMR_SET_POWER   = 31,
    UI_CTL_FMR_SET_FREQ    = 32,
    UI_CTL_FMR_SET_VOL     = 33,
    UI_CTL_FMR_SEEK        = 34,
    UI_CTL_FMR_SET_MUTE    = 35,
    UI_CTL_AUDIO_GET_STATE = 40,
    UI_CTL_AUDIO_SET_VOL   = 41,
    UI_CTL_AUDIO_SET_MUTE  = 42,
    UI_CTL_AUDIO_CHIME     = 43
};

struct ui_abi_fb_info {
    uint32_t addr;
    uint16_t width;
    uint16_t height;
    uint16_t stride_px;
    uint16_t bpp;
};

struct ui_abi_stats {
    uint32_t uptime_ms;
    uint32_t mm_used_bytes;
    uint32_t mm_free_bytes;
    uint32_t mm_total_bytes;
    uint32_t mm_allocs;
    uint32_t dma_used_bytes;
    uint32_t dma_total_bytes;
    uint32_t ipc_sent;
    uint32_t ipc_dropped;
    uint32_t wfi_idle;
    uint32_t irq_total;
    uint32_t ctx_switches;
    uint32_t lcd_dma_irqs;
    uint32_t lcd_dma_wfis;
    uint32_t tsp_irq_hits;
    uint32_t kpd_irq_hits;
    uint32_t auto_dim_ms;
    uint32_t auto_sleep_ms;
    uint32_t sleep_count;
    uint32_t total_sleep_ms;
    uint16_t cpu_mhz;
    uint16_t battery_mv;
    int16_t  tsp_x;
    int16_t  tsp_y;
    uint8_t  cpu_load_pct;
    uint8_t  battery_pct;
    uint8_t  battery_valid;
    uint8_t  battery_ok;
    uint8_t  charging;
    uint8_t  charge_full;
    uint8_t  charger_type;
    uint8_t  chg_user_off;
    uint8_t  usb_cfg;
    uint8_t  dvfs_sched;
    uint8_t  deep_idle;
    uint8_t  lcd_dma_on;
    uint8_t  tsp_present;
    uint8_t  pmu_present;
    uint8_t  backlight_pct;
    uint8_t  reserved;
};

struct ui_abi_rtc {
    uint16_t year;
    uint8_t  month;
    uint8_t  day;
    uint8_t  wday;
    uint8_t  hh;
    uint8_t  mm;
    uint8_t  ss;
};

struct ui_abi_bat_hist {
    uint16_t count;
    uint8_t  charging_now;
    uint8_t  reserved;
    uint8_t  pct[UI_ABI_BAT_HIST_MAX];
    uint8_t  flags[UI_ABI_BAT_HIST_MAX];
};

struct ui_abi_build_info {
    char device[24];
    char model[32];
    char build_type[16];
    char timestamp[24];
    char compiler[24];
    char opt[16];
};

struct ui_abi_thread_row {
    uint32_t id;
    uint32_t switches;
    uint32_t stack_size;
    uint8_t  state;
    uint8_t  prio;
    uint8_t  is_user;
    uint8_t  reserved;
    char     name[16];
};

struct ui_abi_threads {
    uint32_t count;
    struct ui_abi_thread_row rows[UI_ABI_MAX_THREADS];
};

struct ui_abi_klog {
    uint32_t seq;
    uint32_t len;
    char     text[UI_ABI_KLOG_MAX];
};

struct ui_abi_auto_timeout {
    uint32_t dim_ms;
    uint32_t sleep_ms;
};

struct ui_abi_wifi_ap {
    char    ssid[33];
    int16_t rssi_dbm;
    uint8_t sec_flags;
    uint8_t valid;
};

struct ui_abi_wifi_state {
    uint8_t enabled;
    uint8_t link_state;
    uint8_t busy;
    uint8_t bss_count;
    char    conn_ssid[33];
    uint8_t ip_addr[4];
    uint8_t reserved[3];
    struct ui_abi_wifi_ap aps[UI_ABI_MAX_WIFI];
};

struct ui_abi_wifi_connect {
    char ssid[33];
    char pass[65];
};

struct ui_abi_fmr_state {
    uint8_t  available;
    uint8_t  hw_present;
    uint8_t  powered;
    uint8_t  muted;
    uint8_t  speaker;
    uint8_t  volume;
    uint8_t  rssi;
    uint8_t  reserved;
    uint32_t freq_10khz;
};

struct ui_abi_audio_state {
    uint8_t  available;
    uint8_t  dsp_booted;
    uint8_t  volume;
    uint8_t  muted;
    uint8_t  route;
    uint8_t  pcm_tx_active;
    uint8_t  pcm_rx_active;
    uint8_t  reserved;
    uint16_t mic_peak_q15;
    uint16_t mic_rms_q15;
};

#endif /* CATFISHOS_UI_ABI_H */
