/*
 * time.c - kernel system tick (CAPCOM ch7 @ 250 Hz) + udelay/msleep.
 */

#include "time.h"
#include "icu.h"
#include "ipc.h"
#include "irq.h"
#include "log.h"
#include "mmio.h"
#include "thread.h"
#include "timer.h"

static volatile uint32_t s_ticks;
static volatile uint32_t s_win_start_26m;
static volatile uint32_t s_win_idle_26m;
static volatile uint32_t s_last_tick_26m;
static volatile uint16_t s_win_ticks;
static volatile uint8_t  s_cpu_load_pct;
static volatile uint32_t s_cpu_khz;
static volatile uint8_t  s_time_ready;
static volatile uint8_t  s_deep_idle;
static volatile uint8_t  s_cpu_26m;
static volatile uint8_t  s_dvfs_mode = CPU_DVFS_OFF;
static volatile uint8_t  s_dvfs_hold_cnt;
static uint32_t          s_boot_10b0_low11 = 0x00AU;
static uint32_t          s_boot_cal_khz;

/* A 26 MHz counter sampled in a tight loop must change within a few
 * iterations; this many identical samples means it is not ticking. */
#define UDELAY_STALL_SAMPLES 1000000U

static uint32_t advance_ticks_from_26m_locked(uint32_t now_26m, int is_capcom_irq) {
    int32_t signed_el = (int32_t)(now_26m - s_last_tick_26m);
    uint32_t dt_ticks = 0U;

    if (signed_el > 0) {
        dt_ticks = (uint32_t)signed_el / TIME_POLL_PER_TICK;
    }
    if (is_capcom_irq && dt_ticks == 0U) {
        dt_ticks = 1U;
    }
    if (dt_ticks > TIME_HZ) {
        dt_ticks = TIME_HZ;
    }
    if (dt_ticks == 0U) {
        return 0U;
    }

    s_last_tick_26m += dt_ticks * TIME_POLL_PER_TICK;
    if ((int32_t)(now_26m - s_last_tick_26m) < 0 ||
        (int32_t)(now_26m - s_last_tick_26m) > (int32_t)(TIME_POLL_PER_TICK * TIME_HZ)) {
        s_last_tick_26m = now_26m;
    }

    s_ticks += dt_ticks;
    s_win_ticks = (uint16_t)(s_win_ticks + dt_ticks);
    if (s_win_ticks >= TIME_HZ) {
        uint32_t total_26m = (uint32_t)(now_26m - s_win_start_26m);
        uint32_t idle_26m = s_win_idle_26m;
        if (idle_26m > total_26m) {
            idle_26m = total_26m;
        }
        uint32_t tot_k = total_26m >> 10;
        if (tot_k > 0U) {
            uint32_t bsy_k = (total_26m - idle_26m) >> 10;
            uint32_t pct = (bsy_k * 100U) / tot_k;
            s_cpu_load_pct = (pct > 100U) ? 100U : (uint8_t)pct;
        }
        s_win_start_26m = now_26m;
        s_win_idle_26m = 0U;
        s_win_ticks = 0U;
    }
    return dt_ticks;
}

static void on_system_tick(uint32_t src) {
    (void)src;
    uint32_t now_26m = timer_poll_read_full();
    if (s_deep_idle != 0U) {
        (void)advance_ticks_from_26m_locked(now_26m, 1);
        capcom_channel7_service(TIME_CAPCOM_DEEP_DELTA);
    } else {
        (void)advance_ticks_from_26m_locked(now_26m, 1);
        capcom_channel7_service(TIME_CAPCOM_DELTA);
    }
    ipc_on_tick_from_isr(s_ticks);
    sched_on_tick_from_isr(s_ticks);
}

#define CGU_PLL0_CTRL_REG (SCU_BASE + 0x10A0U)
#define CGU_CLK_SEL_REG   (SCU_BASE + 0x10B0U)
#define CPU_CAL_ITERS     16384U
/* 16 extra independent ALU cycles/iter * 16384 * (26000 kHz / 2) = 3,407,872,000 (fits u32) */
#define CPU_CAL_NUM_HALF  3407872000U

uint32_t time_scu_cpu_khz(void) {
    uint32_t pll0 = rd32(CGU_PLL0_CTRL_REG);
    uint32_t mux  = rd32(CGU_CLK_SEL_REG);
    if ((pll0 & 1U) == 0U || (mux & 7U) == 0U) {
        return 26000U;
    }
    uint32_t ndiv = (pll0 >> 16) & 0xFFU;
    uint32_t mdiv = (pll0 >> 24) & 0xFU;
    return (26000U * (ndiv + 1U)) / (mdiv + 1U);
}

#if defined(__arm__)
static uint32_t __attribute__((noinline)) bench_alu16(uint32_t iters) {
    uint32_t res;
    __asm__ volatile(
        "mov r1, #0\n"
        "mov r2, #0\n"
        "mov r3, #0\n"
        "mov r12, #0\n"
        ".balign 32\n"
        "1:\n"
        "add r1, r1, #1\n"
        "add r2, r2, #1\n"
        "add r3, r3, #1\n"
        "add r12, r12, #1\n"
        "add r1, r1, #1\n"
        "add r2, r2, #1\n"
        "add r3, r3, #1\n"
        "add r12, r12, #1\n"
        "add r1, r1, #1\n"
        "add r2, r2, #1\n"
        "add r3, r3, #1\n"
        "add r12, r12, #1\n"
        "add r1, r1, #1\n"
        "add r2, r2, #1\n"
        "add r3, r3, #1\n"
        "add r12, r12, #1\n"
        "subs %1, %1, #1\n"
        "bne 1b\n"
        "mov %0, r1\n"
        : "=r"(res), "+r"(iters)
        :
        : "r1", "r2", "r3", "r12", "cc", "memory"
    );
    return res;
}

static uint32_t __attribute__((noinline)) bench_alu32(uint32_t iters) {
    uint32_t res;
    __asm__ volatile(
        "mov r1, #0\n"
        "mov r2, #0\n"
        "mov r3, #0\n"
        "mov r12, #0\n"
        ".balign 32\n"
        "1:\n"
        "add r1, r1, #1\n"
        "add r2, r2, #1\n"
        "add r3, r3, #1\n"
        "add r12, r12, #1\n"
        "add r1, r1, #1\n"
        "add r2, r2, #1\n"
        "add r3, r3, #1\n"
        "add r12, r12, #1\n"
        "add r1, r1, #1\n"
        "add r2, r2, #1\n"
        "add r3, r3, #1\n"
        "add r12, r12, #1\n"
        "add r1, r1, #1\n"
        "add r2, r2, #1\n"
        "add r3, r3, #1\n"
        "add r12, r12, #1\n"
        "add r1, r1, #1\n"
        "add r2, r2, #1\n"
        "add r3, r3, #1\n"
        "add r12, r12, #1\n"
        "add r1, r1, #1\n"
        "add r2, r2, #1\n"
        "add r3, r3, #1\n"
        "add r12, r12, #1\n"
        "add r1, r1, #1\n"
        "add r2, r2, #1\n"
        "add r3, r3, #1\n"
        "add r12, r12, #1\n"
        "add r1, r1, #1\n"
        "add r2, r2, #1\n"
        "add r3, r3, #1\n"
        "add r12, r12, #1\n"
        "subs %1, %1, #1\n"
        "bne 1b\n"
        "mov %0, r1\n"
        : "=r"(res), "+r"(iters)
        :
        : "r1", "r2", "r3", "r12", "cc", "memory"
    );
    return res;
}

static uint32_t calibrate_cpu_khz(void) {
    /* Warm L1 I-cache and BTAC before timed differential measurement. */
    volatile uint32_t sink = bench_alu16(64U);
    sink += bench_alu32(64U);

    uint32_t t0 = timer_poll_read_full();
    sink += bench_alu16(CPU_CAL_ITERS);
    uint32_t t1 = timer_poll_read_full();

    uint32_t t2 = timer_poll_read_full();
    sink += bench_alu32(CPU_CAL_ITERS);
    uint32_t t3 = timer_poll_read_full();
    (void)sink;

    uint32_t dt16 = (uint32_t)(t1 - t0);
    uint32_t dt32 = (uint32_t)(t3 - t2);
    if (dt32 <= dt16) {
        return time_scu_cpu_khz();
    }
    uint32_t dt_diff = dt32 - dt16;
    if (dt_diff <= 16U || dt_diff > 20000000U) {
        return time_scu_cpu_khz();
    }
    return ((CPU_CAL_NUM_HALF + (dt_diff >> 1)) / dt_diff) * 2U;
}
#else
static uint32_t calibrate_cpu_khz(void) {
    return time_scu_cpu_khz();
}
#endif

int time_init(void) {
    s_ticks = 0U;
    s_win_idle_26m = 0U;
    s_win_ticks = 0U;
    s_cpu_load_pct = 0U;
    s_cpu_khz = 0U;
    s_time_ready = 0U;

    if (icu_table_register(ICU_SRC_CAPCOM_CC0, on_system_tick, 5U) != 0) {
        return -1;
    }
    if (capcom_clc_enable() != 0) {
        return -1;
    }
    capcom_hw_init();
    capcom_channel7_configure();
    if (timer_poll_start() != 0) {
        return -1;
    }
    s_boot_10b0_low11 = rd32(CGU_CLK_SEL_REG) & 0x7FFU;
    s_cpu_26m = ((s_boot_10b0_low11 & 7U) == 0U) ? 1U : 0U;
    s_cpu_khz = calibrate_cpu_khz();
    s_boot_cal_khz = s_cpu_khz;
    s_dvfs_mode = CPU_DVFS_SCHED;
    s_win_start_26m = timer_poll_read_full();
    s_last_tick_26m = s_win_start_26m;
    s_deep_idle = 0U;
    s_time_ready = 1U;
    if (icu_enable(ICU_SRC_CAPCOM_CC0) != 0) {
        return -1;
    }
    capcom_channel7_start(TIME_CAPCOM_DELTA);
    return 0;
}

uint32_t time_ticks(void) {
    return s_ticks;
}

uint32_t uptime_ms(void) {
    return s_ticks * TIME_TICK_MS;
}

uint8_t time_cpu_load_pct(void) {
    return s_cpu_load_pct;
}

uint32_t time_cpu_khz(void) {
    return (s_cpu_khz != 0U) ? s_cpu_khz : time_scu_cpu_khz();
}

static void set_cpu_26m_locked(int low_26m) {
    uint8_t next = low_26m ? 1U : 0U;
    if (s_cpu_26m == next) {
        return;
    }
    uint32_t target_low11 = next ? 0U : s_boot_10b0_low11;
    uint32_t v = rd32(CGU_CLK_SEL_REG);
    wr32(CGU_CLK_SEL_REG, (v & ~0x7FFU) | (target_low11 & 0x7FFU));
    mmio_barrier();
    s_cpu_26m = next;
    s_cpu_khz = next ? 26000U
                     : ((s_boot_cal_khz != 0U) ? s_boot_cal_khz : time_scu_cpu_khz());
}

int time_set_cpu_26m(int low_26m) {
    if (!s_time_ready) {
        return -1;
    }
    uint32_t flags = irq_save();
    if (low_26m != 0 && s_dvfs_hold_cnt != 0U) {
        irq_restore(flags);
        return -1;
    }
    set_cpu_26m_locked(low_26m);
    irq_restore(flags);
    return 0;
}

int time_is_cpu_26m(void) {
    return s_cpu_26m ? 1 : 0;
}

uint32_t time_measure_cpu_khz(void) {
    if (!s_time_ready) {
        return time_scu_cpu_khz();
    }
    uint32_t flags = irq_save();
    uint32_t khz = calibrate_cpu_khz();
    s_cpu_khz = khz;
    if (!s_cpu_26m) {
        s_boot_cal_khz = khz;
    }
    irq_restore(flags);
    return khz;
}

void time_set_dvfs_mode(enum cpu_dvfs_mode mode) {
    uint32_t flags = irq_save();
    s_dvfs_mode = (uint8_t)mode;
    if (mode == CPU_DVFS_OFF && s_cpu_26m != 0U) {
        set_cpu_26m_locked(0);
    }
    irq_restore(flags);
}

enum cpu_dvfs_mode time_get_dvfs_mode(void) {
    return (enum cpu_dvfs_mode)s_dvfs_mode;
}

void time_dvfs_on_sched(int going_idle) {
    if (s_dvfs_mode != CPU_DVFS_SCHED || !s_time_ready || s_dvfs_hold_cnt != 0U) {
        return;
    }
    set_cpu_26m_locked(going_idle ? 1 : 0);
}

void time_dvfs_hold(int hold) {
    uint32_t flags = irq_save();
    if (hold) {
        if (s_dvfs_hold_cnt < 255U) {
            s_dvfs_hold_cnt++;
        }
        if (s_time_ready && s_cpu_26m != 0U) {
            set_cpu_26m_locked(0);
        }
    } else if (s_dvfs_hold_cnt > 0U) {
        s_dvfs_hold_cnt--;
    }
    irq_restore(flags);
}

int time_cpu_idle_wfi_if(int (*idle_ok)(void)) {
    uint32_t flags = irq_save();
    if (idle_ok != NULL && !idle_ok()) {
        irq_restore(flags);
        return 0;
    }
    if (!s_time_ready) {
        cpu_wfi();
        irq_restore(flags);
        return 1;
    }
    int drop_wfi = (s_dvfs_mode == CPU_DVFS_IDLE && s_dvfs_hold_cnt == 0U && s_cpu_26m == 0U) ? 1 : 0;
    if (drop_wfi) {
        set_cpu_26m_locked(1);
    }
    uint32_t t0 = timer_poll_read_full();
    cpu_wfi();
    uint32_t t1 = timer_poll_read_full();
    if (drop_wfi) {
        set_cpu_26m_locked(0);
    }
    s_win_idle_26m += (uint32_t)(t1 - t0);
    irq_restore(flags);
    return 1;
}

void time_cpu_idle_wfi(void) {
    (void)time_cpu_idle_wfi_if(NULL);
}

void time_sync_ticks(void) {
    if (!s_time_ready) {
        return;
    }
    uint32_t flags = irq_save();
    uint32_t dt = advance_ticks_from_26m_locked(timer_poll_read_full(), 0);
    if (dt > 0U) {
        ipc_on_tick_from_isr(s_ticks);
        sched_on_tick_from_isr(s_ticks);
    }
    irq_restore(flags);
}

void time_set_deep_idle(int enable) {
    if (!s_time_ready) {
        return;
    }
    uint32_t flags = irq_save();
    uint8_t next = enable ? 1U : 0U;
    if (s_deep_idle != next) {
        uint32_t dt = advance_ticks_from_26m_locked(timer_poll_read_full(), 0);
        s_deep_idle = next;
        capcom_channel7_rearm(next ? TIME_CAPCOM_DEEP_DELTA : TIME_CAPCOM_DELTA);
        if (dt > 0U) {
            ipc_on_tick_from_isr(s_ticks);
            sched_on_tick_from_isr(s_ticks);
        }
    }
    irq_restore(flags);
}

int time_is_deep_idle(void) {
    return s_deep_idle ? 1 : 0;
}

void udelay(uint32_t us) {
    while (us > 0U) {
        uint32_t chunk = (us > 1000000U) ? 1000000U : us;
        uint32_t wait_counts = chunk * (TIME_POLL_HZ / 1000000U);
        uint32_t start = timer_poll_read_full();
        uint32_t prev = start;
        uint32_t stall = 0U;
        for (;;) {
            uint32_t now = timer_poll_read_full();
            if ((uint32_t)(now - start) >= wait_counts) {
                break;
            }
            if (now == prev) {
                /* Counter frozen (clock gated, or timer_poll_start()
                 * never ran): return instead of spinning forever.  The
                 * delay may then be short, but a wedged CPU is worse -
                 * see the hardware-hang history in docs/BRINGUP.md. */
                if (++stall >= UDELAY_STALL_SAMPLES) {
                    break;
                }
            } else {
                prev = now;
                stall = 0U;
            }
        }
        us -= chunk;
    }
}

void msleep(uint32_t ms) {
    if (ms == 0U) {
        return;
    }
    if (!irq_enabled()) {
        while (ms > 0U) {
            uint32_t chunk = (ms > 1000U) ? 1000U : ms;
            udelay(chunk * 1000U);
            ms -= chunk;
        }
        return;
    }

    if (sched_is_running() && !sched_is_preempt_locked()) {
        thread_sleep_ms(ms);
        return;
    }

    uint32_t wait_ticks = time_ms_to_ticks(ms);
    uint32_t start = s_ticks;
    while ((uint32_t)(s_ticks - start) < wait_ticks) {
        if (ipc_is_initialized()) {
            ipc_step_or_wfi();
        } else {
            log_service_or_wfi();
        }
    }
}
