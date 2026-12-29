/*
 * ui_abi.h - Shared ABI between SVC32 ui_host and isolated USR32 UI process.
 *
 * All request/response payloads are fixed-size POD structs transferred via
 * SYS_UI_CTL (copy_from_user / copy_to_user).  No kernel pointers are exposed
 * to USR32; the framebuffer is mapped 1:1 with AP=11 in the UI address space.
 */
#ifndef CATFISHOS_UI_ABI_H
#define CATFISHOS_UI_ABI_H

#include "ui_app_sdk.h"

#include <stdint.h>

/* Kernel -> USR32 UI IPC event types (above IPC_MSG_USER_BASE). */
#define UI_MSG_PM_DIM        (IPC_MSG_USER_BASE + 0x01U)
#define UI_MSG_PM_UNDIM      (IPC_MSG_USER_BASE + 0x02U)
#define UI_MSG_PM_SLEEP      (IPC_MSG_USER_BASE + 0x03U)
#define UI_MSG_PM_WAKE       (IPC_MSG_USER_BASE + 0x04U)
#define UI_MSG_SET_ENABLED   (IPC_MSG_USER_BASE + 0x05U) /* arg[0]=0|1 */
#define UI_MSG_SET_THEME     (IPC_MSG_USER_BASE + 0x06U) /* arg[0]=enum ui_theme_id */
#define UI_MSG_CRASH_TEST    (IPC_MSG_USER_BASE + 0x07U) /* intentional USR32 fault */
#define UI_MSG_HOST_DIED     (IPC_MSG_USER_BASE + 0x08U) /* USR32 -> IPC_PORT_KERNEL */

/* SYS_UI_CTL opcodes (r0 = op, r1 = user buf, r2 = buf size). */
enum ui_ctl_op {
    UI_CTL_INIT = 1,          /* struct ui_abi_init */
    UI_CTL_PRESENT,           /* struct ui_abi_present */
    UI_CTL_SET_BACKLIGHT,     /* struct ui_abi_u32 (arg=pct) */
    UI_CTL_GET_STATUS_BAR,    /* struct ui_status_snap */
    UI_CTL_GET_STATS,         /* struct ui_sys_stats */
    UI_CTL_GET_BUILD_INFO,    /* struct ui_build_info */
    UI_CTL_GET_DEVICE_INFO,   /* struct ui_device_info */
    UI_CTL_GET_THREADS,       /* struct ui_abi_threads */
    UI_CTL_GET_BAT_HISTORY,   /* struct ui_abi_bat_hist */
    UI_CTL_GET_DATETIME,      /* struct ui_abi_datetime */
    UI_CTL_SET_DATETIME,      /* struct ui_abi_datetime */
    UI_CTL_DAYS_IN_MONTH,     /* struct ui_abi_dim_req */
    UI_CTL_UPTIME_MS,         /* struct ui_abi_u32 */
    UI_CTL_LOG_SEQ,           /* struct ui_abi_u32 */
    UI_CTL_LOG_TAIL,          /* struct ui_abi_log_tail */
    UI_CTL_SET_CHARGING,      /* struct ui_abi_u32 */
    UI_CTL_SET_AUTO_DIM_MS,   /* struct ui_abi_u32 */
    UI_CTL_SET_AUTO_SLEEP_MS, /* struct ui_abi_u32 */
    UI_CTL_SET_DVFS_SCHED,    /* struct ui_abi_u32 */
    UI_CTL_SLEEP_DISPLAY,     /* NULL / 0 */
    UI_CTL_WAKE_DISPLAY,      /* NULL / 0 */
    UI_CTL_SYNC_STATE,        /* struct ui_abi_sync_state (active, theme, bl) */

    UI_CTL_TIMER_ADD,         /* struct ui_abi_timer */
    UI_CTL_TIMER_CANCEL,      /* struct ui_abi_u32 (timer_id) */

    UI_CTL_WP_COUNT,          /* struct ui_abi_u32 */
    UI_CTL_WP_INFO,           /* struct ui_abi_wp_info */
    UI_CTL_WP_DECODE,         /* struct ui_abi_wp_decode */

    UI_CTL_AUDIO_GET,         /* struct ui_audio_stats */
    UI_CTL_AUDIO_SET_ROUTE,   /* struct ui_abi_u32 */
    UI_CTL_AUDIO_SET_VOLUME,  /* struct ui_abi_u32 */
    UI_CTL_AUDIO_SET_MUTE,    /* struct ui_abi_u32 */
    UI_CTL_AUDIO_BEEP,        /* NULL / 0 */
    UI_CTL_AUDIO_MIC_TOGGLE,  /* struct ui_abi_u32 */
    UI_CTL_AUDIO_SET_LOOPBACK,/* struct ui_abi_u32 */

    UI_CTL_REC_GET_STATE,     /* struct ui_rec_state */
    UI_CTL_REC_GET_CLIP,      /* struct ui_abi_rec_clip */
    UI_CTL_REC_START,         /* struct ui_abi_u32 */
    UI_CTL_REC_STOP,          /* NULL / 0 */
    UI_CTL_REC_PLAY,          /* struct ui_abi_u32 */
    UI_CTL_REC_DELETE,        /* struct ui_abi_u32 */
    UI_CTL_REC_CLEAR_ALL,     /* NULL / 0 */
    UI_CTL_REC_PUMP,          /* NULL / 0 */

    UI_CTL_FMR_GET,           /* struct ui_fmr_stats */
    UI_CTL_FMR_SET_POWER,     /* struct ui_abi_u32 */
    UI_CTL_FMR_SET_FREQ,      /* struct ui_abi_u32 */
    UI_CTL_FMR_SEEK,          /* struct ui_abi_i32 */
    UI_CTL_FMR_SET_MUTE,      /* struct ui_abi_u32 */
    UI_CTL_FMR_SET_SPEAKER,   /* struct ui_abi_u32 */
    UI_CTL_FMR_SET_BAND,      /* struct ui_abi_u32 */

    UI_CTL_WIFI_GET,          /* struct ui_wifi_stats */
    UI_CTL_WIFI_GET_BSS,      /* struct ui_abi_wifi_bss */
    UI_CTL_WIFI_GET_SAVED,    /* struct ui_abi_wifi_saved */
    UI_CTL_WIFI_FORGET,       /* struct ui_abi_wifi_cred */
    UI_CTL_WIFI_SET_POWER,    /* struct ui_abi_u32 */
    UI_CTL_WIFI_SCAN,         /* NULL / 0 */
    UI_CTL_WIFI_CONNECT,      /* struct ui_abi_wifi_cred */
    UI_CTL_WIFI_DISCONNECT,   /* NULL / 0 */
    UI_CTL_WIFI_DHCP_RENEW,   /* NULL / 0 */
    UI_CTL_WIFI_PING_GW       /* NULL / 0 */
};

struct ui_abi_u32 {
    uint32_t val;
};

struct ui_abi_i32 {
    int32_t val;
};

struct ui_abi_init {
    uint32_t fb_va;
    uint32_t fb_bytes;
    uint16_t port;
    uint8_t  theme;
    uint8_t  reserved;
};

struct ui_abi_present {
    uint16_t y0;
    uint16_t y1;
    uint8_t  has_dirty;
    uint8_t  reserved[3];
};

struct ui_abi_sync_state {
    uint8_t active;
    uint8_t theme;
    uint8_t backlight;
    uint8_t reserved;
};

struct ui_abi_timer {
    uint32_t period_ms;
    uint32_t cookie;
    uint32_t id;
    uint8_t  periodic;
    uint8_t  reserved[3];
};

struct ui_abi_datetime {
    uint16_t year;
    uint8_t  month;
    uint8_t  day;
    uint8_t  wday;
    uint8_t  hh;
    uint8_t  mm;
    uint8_t  ss;
    uint32_t sub;
};

struct ui_abi_dim_req {
    uint16_t year;
    uint8_t  month;
    uint8_t  days;
};

struct ui_abi_threads {
    uint32_t max_entries;
    uint32_t count;
    struct ui_thread_snap items[UI_THREAD_MAX_SNAP];
};

struct ui_abi_bat_hist {
    uint32_t max_entries;
    uint32_t count;
    struct ui_bat_hist_meta meta;
    struct ui_bat_sample items[UI_BAT_HIST_MAX];
};

struct ui_abi_log_tail {
    uint32_t user_dst;
    uint32_t cap;
    uint32_t seq;
    uint32_t len;
};

struct ui_abi_wp_info {
    uint32_t idx;
    uint16_t swatch;
    uint16_t reserved;
    char     name[32];
    char     short_name[16];
    char     license[32];
};

struct ui_abi_wp_decode {
    uint32_t idx;
    uint32_t dst_va;
    uint16_t dst_w;
    uint16_t dst_h;
    int16_t  dx;
    int16_t  dy;
    int16_t  dw;
    int16_t  dh;
    int16_t  cx0;
    int16_t  cy0;
    int16_t  cx1;
    int16_t  cy1;
};

struct ui_abi_rec_clip {
    uint32_t idx;
    struct ui_rec_clip_info info;
};

struct ui_abi_wifi_bss {
    uint32_t max_entries;
    uint32_t count;
    struct ui_wifi_bss items[UI_WIFI_MAX_BSS];
};

#define UI_WIFI_MAX_SAVED_ABI 8U

struct ui_abi_wifi_saved {
    uint32_t max_entries;
    uint32_t count;
    struct ui_wifi_saved items[UI_WIFI_MAX_SAVED_ABI];
};

struct ui_abi_wifi_cred {
    char    ssid[33];
    char    passphrase[65];
    uint8_t has_pass;
    uint8_t reserved;
};

#endif /* CATFISHOS_UI_ABI_H */
