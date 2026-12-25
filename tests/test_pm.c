/*
 * test_pm.c - Host unit tests for 24-hour battery history sliding window in pm.c.
 */
#include "pm.h"
#include "time.h"

#include <assert.h>
#include <stdio.h>

static uint32_t g_now_ms;
static struct pm_hooks g_dummy_hooks;

uint32_t uptime_ms(void) { return g_now_ms; }
uint32_t time_cpu_khz(void) { return 208000U; }
enum cpu_dvfs_mode time_get_dvfs_mode(void) { return CPU_DVFS_SCHED; }
int time_set_cpu_26m(int low_26m) { (void)low_26m; return 0; }
void time_set_deep_idle(int enable) { (void)enable; }
int time_is_deep_idle(void) { return 0; }
void msleep(uint32_t ms) { (void)ms; }
void tsp_suspend(void) {}
void tsp_resume_power(void) {}
void tsp_irq_enable(int on) { (void)on; }
int lcd_present_full(void) { return 0; }
int lcd_set_backlight(uint8_t pct) { (void)pct; return 0; }
int lcd_display_on(int on) { (void)on; return 0; }
int lcd_sleep(int enter) { (void)enter; return 0; }
int ipc_is_initialized(void) { return 0; }
int ipc_timer_add(ipc_port_t dst, uint32_t delay_ms, int periodic,
                  uint32_t cookie, uint32_t *out_id) {
    (void)dst; (void)delay_ms; (void)periodic; (void)cookie;
    if (out_id) *out_id = 1U;
    return IPC_OK;
}
int ipc_timer_cancel(uint32_t id) { (void)id; return IPC_OK; }
void klogf(const char *fmt, ...) { (void)fmt; }

int main(void) {
    (void)g_dummy_hooks;
    g_now_ms = 0U;
    pm_init();

    /* Record 26 hours of hourly discharge points (every 3600 s) */
    for (uint32_t h = 0U; h <= 26U; h++) {
        g_now_ms = h * 3600U * 1000U;
        uint8_t pct = (h <= 25U) ? (uint8_t)(100U - h * 3U) : 25U;
        pm_record_battery_sample(g_now_ms, pct, 1U, 0U);
    }

    struct pm_bat_sample out[PM_BAT_HIST_MAX];
    struct pm_bat_hist_meta meta;
    uint32_t n = pm_get_battery_history(out, PM_BAT_HIST_MAX, &meta);
    assert(n > 0U && n <= PM_BAT_HIST_MAX);
    assert((meta.span_end_s - out[0].uptime_s) <= PM_BAT_HIST_WINDOW_S);
    /* Hours 0 and 1 (t=0, t=3600) must be evicted at t=26*3600 (=93600, cutoff=7200) */
    assert(out[0].uptime_s >= 7200U);

    /* Ensure high-frequency state changes stay bounded and never overflow PM_BAT_HIST_MAX */
    for (uint32_t s = 1U; s <= 400U; s++) {
        g_now_ms = (26U * 3600U + s * 5U) * 1000U;
        pm_record_battery_sample(g_now_ms, (uint8_t)(50U + (s & 1U)), 1U, (uint8_t)(s & 1U));
    }
    n = pm_get_battery_history(out, PM_BAT_HIST_MAX, &meta);
    assert(n <= PM_BAT_HIST_MAX);
    assert((meta.span_end_s - out[0].uptime_s) <= PM_BAT_HIST_WINDOW_S);

    /* Changing auto_sleep_ms while already in PM_DIM must respect elapsed time */
    pm_init();
    pm_set_auto_dim_ms(5000U);
    pm_set_auto_sleep_ms(30000U);
    g_now_ms = 10000U;
    pm_note_activity();
    g_now_ms = 16000U;
    pm_enter_dim();
    assert(pm_is_dimmed() == 1 && pm_is_sleeping() == 0);
    g_now_ms = 26000U; /* 16s elapsed since activity */
    pm_set_auto_sleep_ms(12000U); /* elapsed (16s) >= new timeout (12s) -> sleeps now */
    assert(pm_is_sleeping() == 1);

    printf("[PASS] test_pm (24h battery ring n=%u, span=%us, oldest=%us)\n",
           (unsigned)n, (unsigned)(meta.span_end_s - meta.span_start_s),
           (unsigned)out[0].uptime_s);
    return 0;
}
