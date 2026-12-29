/*
 * ui_app_sdk.h - Public CatFishOS Application SDK & Manifest ABI.
 *
 * Modular applications (src/ui/apps/app_*.c) include ui_kit.h -> ui_app_sdk.h
 * and must NEVER include ui_priv.h, ui_shade.h, or any kernel/driver header.
 */
#ifndef CATFISHOS_UI_APP_SDK_H
#define CATFISHOS_UI_APP_SDK_H

#include "gfx.h"
#include "ipc.h"
#include "ui.h"
#include "ui_assets.h"

#include <stddef.h>
#include <stdint.h>

#define UI_W              240
#define UI_H              320
#define UI_STATUSBAR_H    20
#define UI_ACTIONBAR_H    36
#define UI_ACCENT_BAR_H   2
#define UI_TABBAR_H       28
#define UI_CONTENT_Y0     (UI_STATUSBAR_H + UI_ACTIONBAR_H + UI_ACCENT_BAR_H) /* 58 */
#define UI_ROWS_Y0        (UI_CONTENT_Y0 + UI_TABBAR_H)                       /* 86 */
#define UI_ROW_H          46

#define UI_DRAG_SLOP      8
#define UI_TRANS_MS       200U  /* 12 frames @ 62.5 FPS */
#define UI_BEZEL_MENU     1U
#define UI_BEZEL_BACK     2U

/* Home Launcher 4x4 grid geometry */
#define UI_HOME_COLS      4U
#define UI_HOME_ROWS      4U
#define UI_HOME_CELL_W    56
#define UI_HOME_CELL_H    56
#define UI_HOME_GRID_X0   8
#define UI_HOME_GRID_Y0   26

struct ui_rect {
    int16_t x;
    int16_t y;
    int16_t w;
    int16_t h;
};

/* UI-level physical key codes (decoupled from kpd.h; verified in ui.c). */
#define UI_KEY_HOME       1U
#define UI_KEY_POWER      2U
#define UI_KEY_VOL_UP     3U
#define UI_KEY_VOL_DN     4U

enum ui_app_category {
    UI_APP_CAT_SYSTEM = 0,
    UI_APP_CAT_UTILITY,
    UI_APP_CAT_DIAGNOSTIC
};

enum ui_screen_cmd {
    UI_CMD_HOME_RESET_PAGE = 1,
    UI_CMD_SETTINGS_JUMP   = 2,
    UI_CMD_CLOCK_OPEN_SW   = 3
};

struct ui_theme {
    const char *name;
    uint16_t    accent;
    uint16_t    accent_dark;
    uint16_t    status_bg;
    uint16_t    act_top;
    uint16_t    act_bot;
    uint16_t    tab_bg;
    uint16_t    bg;
    uint16_t    card_bg;
    uint16_t    divider;
    uint16_t    text_pri;
    uint16_t    text_sec;
    uint16_t    sel_top;
    uint16_t    sel_bot;
};

struct ui_screen_ops {
    const char *title;
    void (*on_enter)(void);
    void (*on_reset)(void);
    void (*on_render)(struct gfx_ctx *ctx, int16_t ox, int16_t oy);
    int  (*on_input)(const struct ipc_msg *msg);
    int  (*on_back)(void);
    int  (*on_anim)(uint32_t now_ms);
    void (*on_tick_1s)(void);
    void (*on_command)(int cmd, int arg);
};

struct ui_widget_desc {
    const char *id;
    const char *title;
    uint8_t     def_cols;
    uint8_t     def_rows;
    uint8_t     min_cols;
    uint8_t     min_rows;
    uint8_t     max_cols;
    uint8_t     max_rows;
    void (*render)(struct gfx_ctx *ctx, const struct ui_rect *r,
                   uint8_t cols, uint8_t rows, int pressed);
    int  (*on_tap)(const struct ui_rect *r, int16_t x, int16_t y,
                   uint8_t cols, uint8_t rows);
};

struct ui_app_manifest {
    const char                   *id;
    const char                   *label;
    enum ui_app_category          category;
    const struct gfx_icon_rgb565 *icon;
    const struct ui_screen_ops   *ops;
    const struct ui_widget_desc  *widgets;
    uint8_t                       widget_count;
};

/* Read-only kernel/driver service snapshot exposed to apps */
#define UI_THREAD_MAX_SNAP 16U

struct ui_thread_snap {
    uint32_t id;
    uint32_t switches;
    uint8_t  mode;  /* 0=USR32, 1=SVC32 */
    uint8_t  state; /* 0=RDY, 1=RUN, 2=BLK */
    uint8_t  prio;
    char     name[16];
};

struct ui_sys_stats {
    uint32_t mm_free_bytes;
    uint32_t mm_total_bytes;
    uint32_t mm_used_bytes;
    uint32_t mm_allocs;
    uint32_t dma_free_bytes;
    uint32_t dma_total_bytes;
    uint32_t dma_used_bytes;
    uint32_t uptime_ms;
    uint32_t ipc_sent;
    uint32_t ipc_dropped;
    uint32_t ipc_timers;
    uint32_t wfi_idle;
    uint32_t irq_total;
    uint32_t ctx_switches;
    uint32_t lcd_dma_irqs;
    uint32_t lcd_dma_wfis;
    uint32_t dwc2_irqs;
    uint32_t tsp_irq_hits;
    uint32_t tsp_samples;
    uint32_t kpd_irq_hits;
    int16_t  tsp_x;
    int16_t  tsp_y;
    uint16_t cpu_mhz;
    uint8_t  cpu_load_pct;
    uint8_t  lcd_dma_on;
    uint8_t  tsp_fw_ver;
    uint8_t  tsp_present;
    uint8_t  battery_ok;
    uint16_t battery_mv;
    uint8_t  battery_pct;
    uint8_t  battery_valid;
    uint8_t  charging;
    uint8_t  charge_full;
    uint8_t  charger_type;
    uint8_t  pmu_present;
    uint8_t  chg_user_off;
    uint8_t  usb_cfg;
    uint8_t  dwc2_irq_on;
    uint8_t  deep_idle;
    uint32_t auto_dim_ms;
    uint32_t auto_sleep_ms;
    uint32_t sleep_count;
    uint32_t total_sleep_ms;
    uint8_t  dvfs_sched;
};

#define UI_BAT_HIST_MAX      288U
#define UI_BAT_HIST_WINDOW_S 86400U
#define UI_BAT_F_CHARGING    0x01U
#define UI_BAT_F_SCREEN_ON   0x02U
#define UI_BAT_F_CPU_FAST    0x04U
#define UI_BAT_F_VALID       0x08U

struct ui_bat_sample {
    uint32_t uptime_s;
    uint8_t  pct;
    uint8_t  flags;
};

struct ui_bat_hist_meta {
    uint32_t span_start_s;
    uint32_t span_end_s;
    uint32_t session_s;
    uint16_t count;
    uint8_t  charging_now;
};

struct ui_build_info {
    char build_type[16];
    char build_datetime[32];
    char compiler[32];
    char opt_flags[16];
};

#define UI_CHG_TA 2U

struct ui_status_snap {
    uint8_t  hh;
    uint8_t  mm;
    uint8_t  ss;
    uint8_t  usb_cfg;
    uint8_t  bat_ok;
    uint8_t  bat_valid;
    uint8_t  bat_pct;
    uint8_t  charging;
    uint8_t  charge_full;
    uint8_t  charger_type;
    uint8_t  wifi_link_state;
    uint8_t  reserved;
    uint16_t bat_mv;
    int16_t  wifi_rssi_dbm;
    uint32_t wifi_ip;
};

struct ui_audio_stats {
    uint8_t  dsp_booted;
    uint8_t  fw_loaded;
    uint8_t  route;        /* 0=off, 1=spk, 2=rcv, 3=hs */
    uint8_t  mic;          /* 0=off, 1=main, 2=aux */
    uint8_t  volume;       /* 0..100 */
    uint8_t  mic_gain;     /* 0..100 */
    uint8_t  muted;
    uint8_t  tone_active;
    uint8_t  pcm_tx_active;
    uint8_t  pcm_rx_active;
    uint8_t  loopback;
    uint8_t  mic_peak_pct; /* 0..100 */
    uint8_t  mic_rms_pct;  /* 0..100 */
    uint16_t dsp_ver;
    uint32_t dsp_irqs;
};

#define UI_NOTIF_MAX      8U
#define UI_NOTIF_ONGOING  0x01U

struct ui_notification {
    char                      id[24];
    char                      app_id[28];
    int                       app_cmd;
    int                       app_arg;
    const struct gfx_icon_a4 *icon;
    uint16_t                  accent;
    char                      title[28];
    char                      sub[40];
    uint8_t                   hh;
    uint8_t                   mm;
    uint8_t                   flags;
};

/* OS System Services */
void     ui_srv_get_stats(struct ui_sys_stats *out);
void     ui_srv_get_status_bar(struct ui_status_snap *out);
struct ui_device_info {
    uint8_t  has_onenand_ids;
    uint16_t onenand_manuf_id;
    uint16_t onenand_dev_id;
    char     model[24];
    char     csc[12];
    char     mfg_date[16];
    char     stock_fw[24];
    char     flash_serial[24];
    char     nand_part[28];
    char     board_rev[20];
    char     product_code[28];
    char     serial_no[16];
    char     imei1[16];
    char     imei2[16];
    char     bb_hwid[28];
};

void     ui_srv_get_build_info(struct ui_build_info *out);
void     ui_srv_get_device_info(struct ui_device_info *out);
const char *ui_srv_device_model(void);
void     ui_srv_set_charging(int enable);
void     ui_srv_set_auto_dim_ms(uint32_t ms);
void     ui_srv_set_auto_sleep_ms(uint32_t ms);
void     ui_srv_set_dvfs_sched(int on);
uint32_t    ui_srv_wallpaper_count(void);
uint32_t    ui_srv_get_wallpaper(void);
void        ui_srv_set_wallpaper(uint32_t idx);
const char *ui_srv_wallpaper_name(uint32_t idx);
const char *ui_srv_wallpaper_license(uint32_t idx);
void     ui_srv_open_wallpaper_picker(void);
#define UI_SET_PAGE_SOUND 9

void     ui_srv_open_settings_page(int page_id);
uint32_t ui_srv_get_bat_history(struct ui_bat_sample *out, uint32_t max,
                                struct ui_bat_hist_meta *meta);
void     ui_srv_notify_post(const struct ui_notification *n);
void     ui_srv_notify_clear(const char *id);
uint32_t ui_srv_get_threads(struct ui_thread_snap *out, uint32_t max);
void     ui_srv_get_hms(uint32_t *hh, uint32_t *mm, uint32_t *ss, uint32_t *sub);
void     ui_srv_get_datetime(uint16_t *year, uint8_t *month, uint8_t *day, uint8_t *wday,
                             uint8_t *hh, uint8_t *mm, uint8_t *ss);
int      ui_srv_set_datetime(uint16_t year, uint8_t month, uint8_t day,
                             uint8_t hh, uint8_t mm, uint8_t ss);
uint8_t  ui_srv_days_in_month(uint16_t year, uint8_t month);
void     ui_srv_fmt_date(char *dst, size_t cap, uint16_t year, uint8_t month,
                         uint8_t day, uint8_t wday);
uint32_t ui_srv_uptime_ms(void);
uint32_t ui_srv_log_seq(void);
size_t   ui_srv_log_tail(char *dst, size_t cap, uint32_t *out_seq);
void     ui_srv_audio_get(struct ui_audio_stats *out);
int      ui_srv_audio_set_route(uint8_t route);
int      ui_srv_audio_set_volume(uint8_t pct);
int      ui_srv_audio_set_mute(int mute);
int      ui_srv_audio_beep(void);
int      ui_srv_audio_mic_toggle(uint8_t mic);
int      ui_srv_audio_set_loopback(int enable);
const char *ui_srv_audio_err_str(int rc);

/* RAM-backed voice recorder service (heap PCM clips, 0 B in 512 KiB image) */
#define UI_REC_MAX_CLIPS   4U
#define UI_REC_MAX_SEC     30U
#define UI_REC_RATE_HZ     8000U
#define UI_REC_MAX_SAMPLES (UI_REC_MAX_SEC * UI_REC_RATE_HZ)

struct ui_rec_clip_info {
    uint32_t samples;
    uint32_t sec;
    uint8_t  mic;
};

struct ui_rec_state {
    uint8_t  recording;
    uint8_t  playing;
    uint8_t  mic;
    uint8_t  clip_count;
    uint32_t cur_samples;
    uint32_t play_pos;
    uint32_t play_len;
    uint32_t total_bytes;
};

void     ui_srv_rec_get_state(struct ui_rec_state *out);
int      ui_srv_rec_get_clip(uint32_t idx, struct ui_rec_clip_info *out);
int      ui_srv_rec_start(uint8_t mic);
void     ui_srv_rec_stop(void);
int      ui_srv_rec_play(uint32_t idx);
void     ui_srv_rec_delete(uint32_t idx);
void     ui_srv_rec_clear_all(void);
void     ui_srv_rec_pump(void);

/* On-die X-GOLD 215 FM Radio (0xE1600000) service */
struct ui_fmr_stats {
    uint8_t  hw_present;
    uint8_t  powered;
    uint8_t  muted;
    uint8_t  speaker;
    uint8_t  band;
    uint8_t  hw_tuned;
    uint8_t  rssi;
    uint32_t freq_10khz;
    uint32_t raw_id;
};

void ui_srv_fmr_get(struct ui_fmr_stats *out);
int  ui_srv_fmr_set_power(int on);
int  ui_srv_fmr_set_freq(uint32_t freq_10khz);
int  ui_srv_fmr_seek(int dir);
int  ui_srv_fmr_set_mute(int mute);
int  ui_srv_fmr_set_speaker(int spk);
int  ui_srv_fmr_set_band(uint8_t band);

/* AR6005G Wi-Fi & IPv4 network service */
#define UI_WIFI_MAX_BSS   16U
#define UI_WIFI_SEC_PRIV  (1U << 0)
#define UI_WIFI_SEC_WPA   (1U << 1)
#define UI_WIFI_SEC_WPA2  (1U << 2)
#define UI_WIFI_SEC_WPA3  (1U << 3)

struct ui_wifi_stats {
    uint8_t  link_state; /* 0=OFF, 4=READY, 5=SCANNING, 6=CONNECTING, 7=CONNECTED */
    uint8_t  busy;
    uint8_t  scanning;
    uint8_t  assoc_ok;
    uint8_t  eapol_state;
    uint8_t  dhcp_state; /* 0=IDLE, 1=DISC, 2=REQ, 3=BOUND, 4=FAIL */
    uint8_t  ping_ok;
    uint8_t  mac[6];
    uint16_t freq_mhz;
    int16_t  rssi_dbm;
    uint32_t bss_count;
    uint32_t ip;
    uint32_t mask;
    uint32_t gw;
    uint32_t dns;
    uint32_t rx_pkts;
    uint32_t tx_pkts;
    uint32_t ping_rtt_ms;
    char     ssid[33];
};

struct ui_wifi_bss {
    char     ssid[33];
    uint8_t  bssid[6];
    uint16_t freq_mhz;
    int16_t  rssi_dbm;
    uint8_t  sec_flags;
    uint8_t  saved;
};

struct ui_wifi_saved {
    char    ssid[33];
    uint8_t has_pass;
};

void     ui_srv_wifi_get(struct ui_wifi_stats *out);
uint32_t ui_srv_wifi_get_bss(struct ui_wifi_bss *out, uint32_t max_entries);
uint32_t ui_srv_wifi_get_saved(struct ui_wifi_saved *out, uint32_t max_entries);
int      ui_srv_wifi_forget(const char *ssid);
int      ui_srv_wifi_set_power(int on);
int      ui_srv_wifi_scan(void);
int      ui_srv_wifi_connect(const char *ssid, const char *passphrase);
int      ui_srv_wifi_disconnect(void);
int      ui_srv_wifi_dhcp_renew(void);
int      ui_srv_wifi_ping_gw(void);
void     ui_srv_fmt_ip4(uint32_t ip, char *buf, size_t cap);

/* Application Lifecycle & Compositor Services */
const struct ui_theme *ui_theme_cur(void);
enum ui_theme_id       ui_theme_id_cur(void);
void                   ui_go_back(void);
void                   ui_show_toast(const char *msg);
uint8_t                ui_get_backlight(void);
void                   ui_set_backlight_live(uint8_t pct, int commit);
void                   ui_request_render(void);
void                   ui_request_anim(void);

/* Formatting & Fixed-Point Helpers */
void     ui_fmt_ch(char *dst, size_t cap, size_t *pos, char c);
void     ui_fmt_str(char *dst, size_t cap, size_t *pos, const char *s);
void     ui_fmt_u32(char *dst, size_t cap, size_t *pos, uint32_t v);
void     ui_fmt_i32(char *dst, size_t cap, size_t *pos, int32_t v);
void     ui_fmt_2d(char *dst, size_t cap, size_t *pos, uint32_t v);
int16_t  ui_abs16(int16_t v);
int16_t  ui_spring_step(int16_t cur, int16_t tgt, int16_t snap_dist);
uint32_t ui_ease_out_q8(uint32_t p_q8);
void     ui_step_vec_q8(uint32_t step60, int16_t *dx, int16_t *dy);
int16_t  ui_scale_q8(int16_t len, int16_t q8);

#endif /* CATFISHOS_UI_APP_SDK_H */
