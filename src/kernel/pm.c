/*
 * pm.c - CatFishOS kernel power management (display dim/sleep + deep-idle tick).
 */

#include "pm.h"
#include "lcd.h"
#include "log.h"
#include "time.h"
#include "tsp.h"

#include <stddef.h>

static struct pm_hooks s_hooks;
static uint8_t  s_state = PM_ACTIVE;
static uint32_t s_auto_dim_ms = PM_AUTO_DIM_DEFAULT_MS;
static uint32_t s_auto_sleep_ms = PM_AUTO_SLEEP_DEFAULT_MS;
static uint32_t s_last_activity_ms;
static uint32_t s_sleep_start_ms;
static uint32_t s_sleep_count;
static uint32_t s_total_sleep_ms;
static uint32_t s_idle_timer_id;

static uint32_t pm_effective_dim_ms(void) {
    if (s_auto_dim_ms == 0U) {
        return 0U;
    }
    if (s_auto_sleep_ms > 0U && s_auto_dim_ms >= s_auto_sleep_ms) {
        return 0U;
    }
    return s_auto_dim_ms;
}

static uint32_t pm_next_idle_delay_ms(void) {
    if (s_state == PM_ACTIVE) {
        uint32_t eff_dim = pm_effective_dim_ms();
        return (eff_dim > 0U) ? eff_dim : s_auto_sleep_ms;
    }
    if (s_state == PM_DIM) {
        return s_auto_sleep_ms;
    }
    return 0U;
}

static void pm_arm_idle_timer(uint32_t delay_ms) {
    if (s_idle_timer_id != 0U) {
        (void)ipc_timer_cancel(s_idle_timer_id);
        s_idle_timer_id = 0U;
    }
    if (delay_ms > 0U && s_state != PM_SLEEP && ipc_is_initialized()) {
        (void)ipc_timer_add(IPC_PORT_KERNEL, delay_ms, 0,
                            PM_TIMER_COOKIE_IDLE, &s_idle_timer_id);
    }
}

void pm_init(void) {
    s_state = PM_ACTIVE;
    s_auto_dim_ms = PM_AUTO_DIM_DEFAULT_MS;
    s_auto_sleep_ms = PM_AUTO_SLEEP_DEFAULT_MS;
    s_last_activity_ms = uptime_ms();
    s_sleep_start_ms = 0U;
    s_sleep_count = 0U;
    s_total_sleep_ms = 0U;
    s_idle_timer_id = 0U;
    pm_arm_idle_timer(pm_next_idle_delay_ms());
}

void pm_set_hooks(const struct pm_hooks *hooks) {
    if (hooks != NULL) {
        s_hooks = *hooks;
    } else {
        s_hooks.on_display_dim = NULL;
        s_hooks.on_display_undim = NULL;
        s_hooks.on_display_sleep = NULL;
        s_hooks.on_display_wake = NULL;
        s_hooks.on_pmu_resched = NULL;
    }
}

void pm_enter_dim(void) {
    if (s_state != PM_ACTIVE) {
        return;
    }
    if (s_idle_timer_id != 0U) {
        (void)ipc_timer_cancel(s_idle_timer_id);
        s_idle_timer_id = 0U;
    }

    s_state = PM_DIM;
    uint8_t bl = PM_DIM_BACKLIGHT_PCT;
    if (s_hooks.on_display_dim != NULL) {
        s_hooks.on_display_dim(&bl);
    }
    (void)lcd_set_backlight(bl);

    if (s_auto_sleep_ms > 0U) {
        uint32_t elapsed = (uint32_t)(uptime_ms() - s_last_activity_ms);
        uint32_t rem = (s_auto_sleep_ms > elapsed) ? (s_auto_sleep_ms - elapsed) : 1U;
        pm_arm_idle_timer(rem);
    }
    klog_dbg("[PM] dim (bl=%u%%)\n", (unsigned)bl);
}

void pm_enter_sleep(void) {
    if (s_state == PM_SLEEP) {
        return;
    }
    if (s_idle_timer_id != 0U) {
        (void)ipc_timer_cancel(s_idle_timer_id);
        s_idle_timer_id = 0U;
    }

    s_state = PM_SLEEP;
    s_sleep_start_ms = uptime_ms();
    s_sleep_count++;

    if (s_hooks.on_display_sleep != NULL) {
        s_hooks.on_display_sleep();
    }
    tsp_suspend();
    (void)lcd_set_backlight(0U);
    (void)lcd_display_on(0);
    (void)lcd_sleep(1);

    if (s_hooks.on_pmu_resched != NULL) {
        s_hooks.on_pmu_resched(PM_PMU_SLEEP_MS);
    }
    time_set_deep_idle(1);
    if (time_get_dvfs_mode() != CPU_DVFS_OFF) {
        (void)time_set_cpu_26m(1);
    }
    klog_dbg("[PM] sleep (deep_idle=1)\n");
}

void pm_wake(void) {
    if (s_state != PM_SLEEP) {
        pm_note_activity();
        return;
    }
    if (time_get_dvfs_mode() != CPU_DVFS_OFF) {
        (void)time_set_cpu_26m(0);
    }
    time_set_deep_idle(0);
    s_total_sleep_ms += (uint32_t)(uptime_ms() - s_sleep_start_ms);
    s_state = PM_ACTIVE;

    /* Power touchscreen rail before lcd_sleep(0)'s 120 ms SLPOUT wait so
     * controller POR overlaps with panel wake. */
    tsp_resume_power();
    (void)lcd_sleep(0);

    uint8_t bl = 100U;
    if (s_hooks.on_display_wake != NULL) {
        s_hooks.on_display_wake(&bl);
    }
    (void)lcd_display_on(1);
    (void)lcd_set_backlight(bl);
    tsp_irq_enable(1);

    if (s_hooks.on_pmu_resched != NULL) {
        s_hooks.on_pmu_resched(PM_PMU_ACTIVE_MS);
    }
    pm_note_activity();
    klog_dbg("[PM] wake\n");
}

int pm_is_sleeping(void) {
    return (s_state == PM_SLEEP) ? 1 : 0;
}

int pm_is_dimmed(void) {
    return (s_state == PM_DIM) ? 1 : 0;
}

void pm_note_activity(void) {
    s_last_activity_ms = uptime_ms();
    if (s_state == PM_DIM) {
        s_state = PM_ACTIVE;
        uint8_t bl = 100U;
        if (s_hooks.on_display_undim != NULL) {
            s_hooks.on_display_undim(&bl);
        }
        (void)lcd_set_backlight(bl);
        pm_arm_idle_timer(pm_next_idle_delay_ms());
        klog_dbg("[PM] undim (bl=%u%%)\n", (unsigned)bl);
        return;
    }
    if (s_state == PM_ACTIVE && s_idle_timer_id == 0U) {
        uint32_t next_ms = pm_next_idle_delay_ms();
        if (next_ms > 0U) {
            pm_arm_idle_timer(next_ms);
        }
    }
}

void pm_set_auto_dim_ms(uint32_t ms) {
    if (s_auto_sleep_ms > 0U && ms >= s_auto_sleep_ms) {
        ms = 0U;
    }
    s_auto_dim_ms = ms;
    if (s_state == PM_DIM) {
        pm_note_activity();
    } else if (s_state == PM_ACTIVE) {
        pm_arm_idle_timer(pm_next_idle_delay_ms());
    }
}

uint32_t pm_get_auto_dim_ms(void) {
    return s_auto_dim_ms;
}

void pm_set_auto_sleep_ms(uint32_t ms) {
    s_auto_sleep_ms = ms;
    if (ms > 0U && s_auto_dim_ms >= ms) {
        s_auto_dim_ms = (ms >= 10000U) ? (ms - 5000U) : (ms / 2U);
    }
    if (s_state != PM_SLEEP) {
        pm_arm_idle_timer(pm_next_idle_delay_ms());
    }
}

uint32_t pm_get_auto_sleep_ms(void) {
    return s_auto_sleep_ms;
}

void pm_handle_timer(const struct ipc_msg *msg) {
    if (msg == NULL || msg->type != IPC_MSG_TIMER_ALARM ||
        msg->arg[1] != PM_TIMER_COOKIE_IDLE) {
        return;
    }
    s_idle_timer_id = 0U;
    if (s_state == PM_SLEEP) {
        return;
    }
    uint32_t elapsed = (uint32_t)(uptime_ms() - s_last_activity_ms);
    if (s_state == PM_ACTIVE) {
        uint32_t eff_dim = pm_effective_dim_ms();
        if (s_auto_sleep_ms > 0U && elapsed >= s_auto_sleep_ms) {
            pm_enter_sleep();
        } else if (eff_dim > 0U && elapsed >= eff_dim) {
            pm_enter_dim();
        } else {
            uint32_t target = (eff_dim > 0U) ? eff_dim : s_auto_sleep_ms;
            if (target > elapsed) {
                pm_arm_idle_timer(target - elapsed);
            }
        }
        return;
    }
    if (s_state == PM_DIM && s_auto_sleep_ms > 0U) {
        if (elapsed >= s_auto_sleep_ms) {
            pm_enter_sleep();
        } else {
            pm_arm_idle_timer(s_auto_sleep_ms - elapsed);
        }
    }
}

void pm_get_stats(struct pm_stats *out) {
    if (out == NULL) {
        return;
    }
    uint32_t extra = 0U;
    if (s_state == PM_SLEEP) {
        extra = (uint32_t)(uptime_ms() - s_sleep_start_ms);
    }
    out->state = s_state;
    out->deep_idle = (uint8_t)time_is_deep_idle();
    out->cpu_khz = time_cpu_khz();
    out->auto_dim_ms = s_auto_dim_ms;
    out->auto_sleep_ms = s_auto_sleep_ms;
    out->sleep_count = s_sleep_count;
    out->total_sleep_ms = s_total_sleep_ms + extra;
    out->last_activity_ms = s_last_activity_ms;
}
