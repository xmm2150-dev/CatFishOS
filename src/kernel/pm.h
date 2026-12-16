/*
 * pm.h - CatFishOS kernel power management (WFI idle, dim/sleep, deep-idle tick).
 */
#ifndef CATFISHOS_PM_H
#define CATFISHOS_PM_H

#include "ipc.h"

#include <stdint.h>

#define PM_AUTO_DIM_DEFAULT_MS   20000U
#define PM_AUTO_SLEEP_DEFAULT_MS 30000U
#define PM_DIM_BACKLIGHT_PCT     10U
#define PM_PMU_ACTIVE_MS         2000U
#define PM_PMU_SLEEP_MS          10000U
#define PM_TIMER_COOKIE_IDLE     0x504D0001U

enum pm_state {
    PM_ACTIVE = 0,
    PM_DIM    = 1,
    PM_SLEEP  = 2
};

struct pm_stats {
    uint8_t  state;
    uint8_t  deep_idle;
    uint32_t cpu_khz;
    uint32_t auto_dim_ms;
    uint32_t auto_sleep_ms;
    uint32_t sleep_count;
    uint32_t total_sleep_ms;
    uint32_t last_activity_ms;
};

struct pm_hooks {
    void (*on_display_dim)(uint8_t *out_bl_pct);
    void (*on_display_undim)(uint8_t *out_bl_pct);
    void (*on_display_sleep)(void);
    void (*on_display_wake)(uint8_t *out_bl_pct);
    void (*on_pmu_resched)(uint32_t interval_ms);
};

void pm_init(void);
void pm_set_hooks(const struct pm_hooks *hooks);

void pm_enter_dim(void);
void pm_enter_sleep(void);
void pm_wake(void);
int  pm_is_sleeping(void);
int  pm_is_dimmed(void);

void     pm_note_activity(void);
void     pm_set_auto_dim_ms(uint32_t ms);
uint32_t pm_get_auto_dim_ms(void);
void     pm_set_auto_sleep_ms(uint32_t ms);
uint32_t pm_get_auto_sleep_ms(void);

/* Handle PM_TIMER_COOKIE_IDLE IPC timer events on IPC_PORT_KERNEL. */
void pm_handle_timer(const struct ipc_msg *msg);

void pm_get_stats(struct pm_stats *out);

#define PM_BAT_HIST_MAX      288U
#define PM_BAT_HIST_WINDOW_S 86400U
#define PM_BAT_F_CHARGING    0x01U
#define PM_BAT_F_SCREEN_ON   0x02U
#define PM_BAT_F_CPU_FAST    0x04U
#define PM_BAT_F_VALID       0x08U

struct pm_bat_sample {
    uint32_t uptime_s;
    uint8_t  pct;
    uint8_t  flags;
};

struct pm_bat_hist_meta {
    uint32_t span_start_s;
    uint32_t span_end_s;
    uint32_t session_s;
    uint16_t count;
    uint8_t  charging_now;
};

void     pm_record_battery_sample(uint32_t now_ms, uint8_t pct, uint8_t valid, uint8_t charging);
uint32_t pm_get_battery_history(struct pm_bat_sample *out, uint32_t max,
                                struct pm_bat_hist_meta *meta);

#endif /* CATFISHOS_PM_H */
