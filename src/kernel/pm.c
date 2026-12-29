/*
 * pm.c - CatFishOS kernel power management (display dim/sleep + deep-idle tick).
 */

#include "pm.h"
#include "irq.h"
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
static uint8_t  s_pm_transitioning;

static struct pm_bat_sample s_bat_hist[PM_BAT_HIST_MAX];
static uint16_t             s_bat_count;
static uint32_t             s_bat_session_start_s;
static uint8_t              s_bat_session_init;
static uint8_t              s_bat_session_chg;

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
    uint32_t flags = irq_save();
    uint32_t old_id = s_idle_timer_id;
    s_idle_timer_id = 0U;
    uint8_t state = s_state;
    irq_restore(flags);
    if (old_id != 0U) {
        (void)ipc_timer_cancel(old_id);
    }
    if (delay_ms > 0U && state != PM_SLEEP && ipc_is_initialized()) {
        uint32_t new_id = 0U;
        if (ipc_timer_add(IPC_PORT_KERNEL, delay_ms, 0,
                          PM_TIMER_COOKIE_IDLE, &new_id) == IPC_OK) {
            flags = irq_save();
            if (s_state != PM_SLEEP && s_idle_timer_id == 0U) {
                s_idle_timer_id = new_id;
                new_id = 0U;
            }
            irq_restore(flags);
            if (new_id != 0U) {
                (void)ipc_timer_cancel(new_id);
            }
        }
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
    s_bat_count = 0U;
    s_bat_session_start_s = uptime_ms() / 1000U;
    s_bat_session_init = 0U;
    s_bat_session_chg = 0U;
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
    uint32_t flags = irq_save();
    uint32_t old_id = s_idle_timer_id;
    s_idle_timer_id = 0U;
    irq_restore(flags);
    if (old_id != 0U) {
        (void)ipc_timer_cancel(old_id);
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
    uint32_t flags = irq_save();
    if (s_state == PM_SLEEP || s_pm_transitioning != 0U) {
        irq_restore(flags);
        return;
    }
    s_pm_transitioning = 1U;
    uint32_t old_id = s_idle_timer_id;
    s_idle_timer_id = 0U;
    s_state = PM_SLEEP;
    s_sleep_start_ms = uptime_ms();
    s_sleep_count++;
    irq_restore(flags);

    if (old_id != 0U) {
        (void)ipc_timer_cancel(old_id);
    }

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
    flags = irq_save();
    s_pm_transitioning = 0U;
    irq_restore(flags);
    klog_dbg("[PM] sleep (deep_idle=1)\n");
}

void pm_wake(void) {
    uint32_t flags = irq_save();
    if (s_pm_transitioning != 0U) {
        irq_restore(flags);
        return;
    }
    if (s_state != PM_SLEEP) {
        irq_restore(flags);
        pm_note_activity();
        return;
    }
    s_pm_transitioning = 1U;
    s_total_sleep_ms += (uint32_t)(uptime_ms() - s_sleep_start_ms);
    s_state = PM_ACTIVE;
    irq_restore(flags);

    if (time_get_dvfs_mode() != CPU_DVFS_OFF) {
        (void)time_set_cpu_26m(0);
    }
    time_set_deep_idle(0);

    /* Power touchscreen rail before lcd_sleep(0)'s 120 ms SLPOUT wait so
     * controller POR overlaps with panel wake. */
    tsp_resume_power();
    (void)lcd_sleep(0);

    uint8_t bl = 100U;
    if (s_hooks.on_display_wake != NULL) {
        s_hooks.on_display_wake(&bl);
    }
    /* Ensure full GRAM is refreshed before DISPON, then wait ~2 scan frames
     * (40 ms @ ~60 Hz) so a normally-white TN panel finishes leaving DISPOFF
     * before the backlight turns on (prevents white scan-line flash). */
    (void)lcd_present_full();
    (void)lcd_display_on(1);
    msleep(40U);
    (void)lcd_set_backlight(bl);
    tsp_irq_enable(1);

    if (s_hooks.on_pmu_resched != NULL) {
        s_hooks.on_pmu_resched(PM_PMU_ACTIVE_MS);
    }
    flags = irq_save();
    s_pm_transitioning = 0U;
    irq_restore(flags);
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

static void pm_sync_idle_timer(void) {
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
            pm_arm_idle_timer((target > elapsed) ? (target - elapsed) : 0U);
        }
        return;
    }
    if (s_state == PM_DIM) {
        if (s_auto_sleep_ms == 0U) {
            pm_arm_idle_timer(0U);
        } else if (elapsed >= s_auto_sleep_ms) {
            pm_enter_sleep();
        } else {
            pm_arm_idle_timer(s_auto_sleep_ms - elapsed);
        }
    }
}

void pm_set_auto_dim_ms(uint32_t ms) {
    uint32_t flags = irq_save();
    if (s_auto_sleep_ms > 0U && ms >= s_auto_sleep_ms) {
        ms = 0U;
    }
    s_auto_dim_ms = ms;
    uint8_t state = s_state;
    irq_restore(flags);
    if (state == PM_DIM) {
        pm_note_activity();
    } else if (state == PM_ACTIVE) {
        pm_sync_idle_timer();
    }
}

uint32_t pm_get_auto_dim_ms(void) {
    return s_auto_dim_ms;
}

void pm_set_auto_sleep_ms(uint32_t ms) {
    uint32_t flags = irq_save();
    s_auto_sleep_ms = ms;
    if (ms > 0U && s_auto_dim_ms >= ms) {
        s_auto_dim_ms = (ms >= 10000U) ? (ms - 5000U) : (ms / 2U);
    }
    irq_restore(flags);
    pm_sync_idle_timer();
}

uint32_t pm_get_auto_sleep_ms(void) {
    return s_auto_sleep_ms;
}

void pm_handle_timer(const struct ipc_msg *msg) {
    if (msg == NULL || msg->type != IPC_MSG_TIMER_ALARM ||
        msg->arg[1] != PM_TIMER_COOKIE_IDLE) {
        return;
    }
    uint32_t flags = irq_save();
    if (s_idle_timer_id == msg->arg[0]) {
        s_idle_timer_id = 0U;
    }
    irq_restore(flags);
    pm_sync_idle_timer();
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

void pm_record_battery_sample(uint32_t now_ms, uint8_t pct, uint8_t valid, uint8_t charging) {
    uint32_t now_s = now_ms / 1000U;
    if (pct > 100U) {
        pct = 100U;
    }

    uint8_t flags = 0U;
    if (charging) {
        flags |= PM_BAT_F_CHARGING;
    }
    if (s_state != PM_SLEEP) {
        flags |= PM_BAT_F_SCREEN_ON;
    }
    if (time_cpu_khz() > 26000U) {
        flags |= PM_BAT_F_CPU_FAST;
    }
    if (valid) {
        flags |= PM_BAT_F_VALID;
    }

    uint32_t flags_irq = irq_save();
    if (!s_bat_session_init || (charging ? 1U : 0U) != s_bat_session_chg) {
        s_bat_session_init = 1U;
        s_bat_session_chg = charging ? 1U : 0U;
        s_bat_session_start_s = now_s;
    }

    /* Enforce strict 24-hour maximum retention window */
    if (now_s > PM_BAT_HIST_WINDOW_S && s_bat_count > 0U) {
        uint32_t cutoff = now_s - PM_BAT_HIST_WINDOW_S;
        uint16_t drop = 0U;
        while (drop < s_bat_count && s_bat_hist[drop].uptime_s < cutoff) {
            drop++;
        }
        if (drop > 0U) {
            uint16_t rem = (uint16_t)(s_bat_count - drop);
            for (uint16_t i = 0U; i < rem; i++) {
                s_bat_hist[i] = s_bat_hist[i + drop];
            }
            s_bat_count = rem;
        }
    }

    if (s_bat_count > 0U) {
        struct pm_bat_sample *last = &s_bat_hist[s_bat_count - 1U];
        if (now_s <= last->uptime_s) {
            last->pct = pct;
            last->flags = flags;
            irq_restore(flags_irq);
            return;
        }
        if (last->pct == pct && last->flags == flags && (now_s - last->uptime_s) < 300U) {
            irq_restore(flags_irq);
            return;
        }
    }

    if (s_bat_count >= PM_BAT_HIST_MAX) {
        /* Drop the densest interior sample so history retains uniform
         * temporal coverage instead of repeatedly decimating the oldest bin. */
        uint16_t victim = 1U;
        uint32_t best_span = 0xFFFFFFFFU;
        for (uint16_t i = 1U; i + 1U < s_bat_count; i++) {
            uint32_t span = s_bat_hist[i + 1U].uptime_s - s_bat_hist[i - 1U].uptime_s;
            if (span < best_span) {
                best_span = span;
                victim = i;
            }
        }
        for (uint16_t i = victim; i + 1U < s_bat_count; i++) {
            s_bat_hist[i] = s_bat_hist[i + 1U];
        }
        s_bat_count--;
    }

    s_bat_hist[s_bat_count].uptime_s = now_s;
    s_bat_hist[s_bat_count].pct = pct;
    s_bat_hist[s_bat_count].flags = flags;
    s_bat_count++;
    irq_restore(flags_irq);
}

uint32_t pm_get_battery_history(struct pm_bat_sample *out, uint32_t max,
                                struct pm_bat_hist_meta *meta) {
    uint32_t now_s = uptime_ms() / 1000U;
    uint32_t flags_irq = irq_save();
    uint32_t n = (s_bat_count < max) ? (uint32_t)s_bat_count : max;
    if (out != NULL && n > 0U) {
        uint32_t start = (uint32_t)s_bat_count - n;
        for (uint32_t i = 0U; i < n; i++) {
            out[i] = s_bat_hist[start + i];
        }
    }
    if (meta != NULL) {
        meta->count = s_bat_count;
        meta->charging_now = s_bat_session_chg;
        meta->span_start_s = (s_bat_count > 0U) ? s_bat_hist[0].uptime_s : now_s;
        meta->span_end_s = now_s;
        meta->session_s = (now_s >= s_bat_session_start_s)
                        ? (now_s - s_bat_session_start_s) : 0U;
    }
    irq_restore(flags_irq);
    return n;
}
