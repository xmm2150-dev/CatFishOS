/*
 * time.h - kernel system tick (250 Hz CAPCOM ch7), DVFS clock control, and delays.
 */
#ifndef CATFISHOS_TIME_H
#define CATFISHOS_TIME_H

#include <stdint.h>

#define TIME_HZ           250U
#define TIME_TICK_MS      (1000U / TIME_HZ) /* 4 ms exact; power-of-2 shift friendly */
/* Hardware-verified against 26 MHz polling counter: poll/cap40 = 64.0000
 * -> 26,000,000 / 64 = 406,250 Hz -> delta 1625 = 250.000 Hz exact (4.0 ms/tick). */
#define TIME_POLL_HZ            26000000U
#define TIME_CAPCOM_DELTA       1625U
#define TIME_CAPCOM_DEEP_TICKS  25U
#define TIME_CAPCOM_DEEP_DELTA  (TIME_CAPCOM_DELTA * TIME_CAPCOM_DEEP_TICKS) /* 100 ms (10 Hz) */
#define TIME_POLL_PER_TICK      (TIME_POLL_HZ / TIME_HZ) /* 104000 exact */

enum cpu_dvfs_mode {
    CPU_DVFS_OFF   = 0, /* stay at boot 208 MHz */
    CPU_DVFS_IDLE  = 1, /* drop SCU+0x10B0 to 26 MHz across WFI and PM_SLEEP */
    CPU_DVFS_SCHED = 2  /* scheduler/idle-driven: 26 MHz in idle/sleep, 208 MHz active */
};

/* Configure CAPCOM ch7 (250 Hz on ICU src 51) + 26 MHz polling timer.
 * Call after icu_init() and before irq_enable().  Returns 0 or -1. */
int time_init(void);

uint32_t time_ticks(void);
uint32_t uptime_ms(void);
uint8_t  time_cpu_load_pct(void);
uint32_t time_cpu_khz(void);
uint32_t time_scu_cpu_khz(void);
void     time_cpu_idle_wfi(void);
/* Atomically test idle_ok() with IRQs masked before executing cpu_wfi().
 * Returns 1 if WFI executed, 0 if idle_ok() returned 0. */
int      time_cpu_idle_wfi_if(int (*idle_ok)(void));

/* Saturating ceiling conversion ms -> ticks, capped at INT32_MAX so wrap-safe
 * signed deadline comparisons ((int32_t)(now - deadline) >= 0) stay valid. */
static inline uint32_t time_ms_to_ticks(uint32_t ms) {
    if (ms == 0U) {
        return 0U;
    }
    uint32_t q = (ms - 1U) / TIME_TICK_MS;
    uint32_t ticks = (q >= 0x7FFFFFFEU) ? 0x7FFFFFFFU : (q + 1U);
    return ticks;
}
void     time_set_deep_idle(int enable);
int      time_is_deep_idle(void);
void     time_sync_ticks(void);

/* SCU+0x10B0[10:0] 208 MHz <-> 26 MHz clock scaling & scheduler DVFS hooks. */
int  time_set_cpu_26m(int low_26m);
int  time_is_cpu_26m(void);
uint32_t time_measure_cpu_khz(void);
void time_set_dvfs_mode(enum cpu_dvfs_mode mode);
enum cpu_dvfs_mode time_get_dvfs_mode(void);
void time_dvfs_on_sched(int going_idle);
void time_dvfs_hold(int hold);

/* Sleep for at least ms milliseconds (uses WFI when IRQs are unmasked
 * and USB log queue is empty; falls back to udelay if IRQs are masked).
 * Requires time_init(): the tick wait needs the CAPCOM ch7 IRQ running. */
void msleep(uint32_t ms);

/* Busy-wait for at least us microseconds using 26 MHz polling timer
 * (started by time_init()); returns early if the counter never moves. */
void udelay(uint32_t us);

#endif /* CATFISHOS_TIME_H */
