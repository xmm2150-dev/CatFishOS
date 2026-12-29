/*
 * rtc.c - Real-Time Clock & 32.768 kHz oscillator (OSC32K) driver (0xE4300000).
 *
 * Register layout & startup sequence from stock CODE:
 *   - SCU +0x0064 = 0xAA (RTC access / domain unlock)
 *   - SCU +0x0018 bit 1  (sub_40207590(36, 1): RTC module reset pulse)
 *   - RTC +0x0000 (CLC): 0x0100 enables module clock (DISR=0, RMC=1)
 *   - RTC +0x0010 (CTRL):
 *       bit 0     : RUN (1 = counting)
 *       bit 4     : sync/run gate (sub_401FB58C sets; config mode clears)
 *       bits[15:13] = 0xE000: OSC32K power/enable sequence (sub_401FC38C(1)):
 *         bit 14 (0x4000) first -> 1 s crystal startup -> bit 13 (0x2000) & bit 15 (0x8000)
 *   - RTC +0x0014 (STAT): bit 15 (0x8000) = async write-sync busy into 32k domain
 *   - RTC +0x0018: sync-clear / kick (1)
 *   - RTC +0x0020 / +0x0024: 32.768 kHz subsecond counter / reload (0x8000 = 1 s)
 *   - RTC +0x0028 / +0x0030: packed up-counting time / reload (sub_401FBD40):
 *       bits[9:0]   = sec  (reload base 964 = 1024 - 60)
 *       bits[15:10] = min  (reload base 4   = 64 - 60)
 *       bits[21:16] = hour (reload base 40  = 64 - 24)
 *   - RTC +0x002C / +0x0034: packed day counter / reload (65171 = 65536 - 365)
 *   - RTC +0x0070 / +0x0078: calibration / trim (0x555, 0)
 */

#include "rtc.h"
#include "build_info.h"
#include "delay.h"
#include "log.h"
#include "mmio.h"

#include <stddef.h>

#define SCU_RST_CTRL        (SCU_BASE + 0x0018U)
#define SCU_RTC_UNLOCK      (SCU_BASE + 0x0064U)
#define SCU_RST_RTC_BIT     (1U << 1)

#define RTC_CLC             (RTC_BASE + 0x0000U)
#define RTC_CTRL            (RTC_BASE + 0x0010U)
#define RTC_STAT            (RTC_BASE + 0x0014U)
#define RTC_SYNC_TRIG       (RTC_BASE + 0x0018U)
#define RTC_SUBSEC          (RTC_BASE + 0x0020U)
#define RTC_SUBSEC_RELOAD   (RTC_BASE + 0x0024U)
#define RTC_SEC             (RTC_BASE + 0x0028U)
#define RTC_DAYS            (RTC_BASE + 0x002CU)
#define RTC_SEC_INIT        (RTC_BASE + 0x0030U)
#define RTC_DAYS_INIT       (RTC_BASE + 0x0034U)
#define RTC_TRIM_A          (RTC_BASE + 0x0070U)
#define RTC_TRIM_B          (RTC_BASE + 0x0078U)

#define RTC_CTRL_RUN        (1U << 0)
#define RTC_CTRL_SYNC       (1U << 4)
#define RTC_CTRL_OSC_B13    (1U << 13)
#define RTC_CTRL_OSC_B14    (1U << 14)
#define RTC_CTRL_OSC_B15    (1U << 15)
#define RTC_CTRL_OSC_ALL    (RTC_CTRL_OSC_B13 | RTC_CTRL_OSC_B14 | RTC_CTRL_OSC_B15)
#define RTC_STAT_BUSY       (1U << 15)

#define RTC_SYNC_WAIT_ITERS 20000U
#define RTC_SEC_BASE        964U  /* 1024 - 60 */
#define RTC_MIN_BASE        4U    /* 64 - 60   */
#define RTC_HR_BASE         40U   /* 64 - 24   */
#define RTC_TIME_INIT_WORD  ((RTC_HR_BASE << 16) | (RTC_MIN_BASE << 10) | RTC_SEC_BASE)
#define RTC_DAYS_INIT_WORD  65171U /* 65536 - 365 */

static uint16_t s_rtc_year = 2026U;
static uint32_t s_rtc_days_base = RTC_DAYS_INIT_WORD;
static uint32_t s_rtc_day_offset;
static uint32_t s_rtc_last_raw;
static volatile uint8_t s_rtc_updating;

static int is_leap_year(uint16_t y) {
    return ((y % 4U) == 0U && ((y % 100U) != 0U || (y % 400U) == 0U)) ? 1 : 0;
}

uint8_t rtc_days_in_month(uint16_t year, uint8_t month) {
    static const uint8_t k_dim[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    if (month < 1U || month > 12U) {
        return 30U;
    }
    uint8_t d = k_dim[month - 1U];
    if (month == 2U && is_leap_year(year)) {
        d = 29U;
    }
    return d;
}

static uint16_t ymd_to_doy(uint16_t year, uint8_t month, uint8_t day) {
    uint16_t doy = 0U;
    for (uint8_t m = 1U; m < month && m <= 12U; m++) {
        doy = (uint16_t)(doy + rtc_days_in_month(year, m));
    }
    if (day >= 1U) {
        doy = (uint16_t)(doy + (day - 1U));
    }
    return doy;
}

static uint8_t calc_wday(uint16_t y, uint8_t m, uint8_t d) {
    static const uint8_t t[12] = { 0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4 };
    if (m < 3U) {
        y--;
    }
    return (uint8_t)((y + y / 4U - y / 100U + y / 400U + t[m - 1U] + d) % 7U);
}

static int rtc_wait_sync_set(void) {
    for (uint32_t i = 0U; i < RTC_SYNC_WAIT_ITERS; i++) {
        if ((rd32(RTC_STAT) & RTC_STAT_BUSY) != 0U) {
            return 0;
        }
        platform_udelay(10U);
    }
    return -1;
}

static int rtc_wait_sync_clear(void) {
    for (uint32_t i = 0U; i < RTC_SYNC_WAIT_ITERS; i++) {
        if ((rd32(RTC_STAT) & RTC_STAT_BUSY) == 0U) {
            return 0;
        }
        platform_udelay(10U);
    }
    return -1;
}

/* Enter config mode (CODE sub_401FAF14): ensure CLC=0x100, clear CTRL bit 4
 * (RTC_CTRL_SYNC=0), then wait until STAT bit 15 rises to 1 so the 32.768 kHz
 * domain unlocks +0x20..+0x34 for coherent updates. */
static int rtc_enter_config(uint32_t *out_ctrl) {
    wr32(SCU_RTC_UNLOCK, 0xAAU);
    mmio_barrier();

    if ((rd32(RTC_CLC) & 0xFFFFU) != SOC_CLC_RMC1) {
        wr32(RTC_CLC, SOC_CLC_RMC1);
        mmio_barrier();
    }
    int clc_ready = 0;
    for (uint32_t i = 0U; i < RTC_SYNC_WAIT_ITERS; i++) {
        if ((rd32(RTC_CLC) & SOC_CLC_DISS) == 0U) {
            clc_ready = 1;
            break;
        }
        platform_udelay(10U);
    }
    if (!clc_ready) {
        return RTC_ERR_TIMEOUT;
    }

    uint32_t ctrl = rd32(RTC_CTRL);
    if (out_ctrl != NULL) {
        *out_ctrl = ctrl;
    }
    wr32(RTC_CTRL, ctrl & ~RTC_CTRL_SYNC);
    mmio_barrier();
    if (rtc_wait_sync_set() != 0) {
        wr32(RTC_CTRL, ctrl | RTC_CTRL_SYNC | RTC_CTRL_RUN);
        mmio_barrier();
        return RTC_ERR_TIMEOUT;
    }
    return RTC_OK;
}

/* Exit config mode (CODE sub_401FB58C): set CTRL bit 4 (RTC_CTRL_SYNC=1) and
 * RUN=1, wait until STAT bit 15 clears to 0 (32.768 kHz domain accepted values).
 * Keep SCU_RTC_UNLOCK (0xE4900064) at 0xAA so live lockless reads of RTC_SUBSEC
 * and RTC_SEC from OS/UI continue seeing hardware counter updates. */
static int rtc_exit_config(uint32_t ctrl) {
    wr32(RTC_CTRL, ctrl | RTC_CTRL_SYNC | RTC_CTRL_RUN);
    mmio_barrier();
    int rc = rtc_wait_sync_clear();
    return (rc == 0) ? RTC_OK : RTC_ERR_TIMEOUT;
}

static uint32_t rtc_write_datetime_regs(uint16_t year, uint8_t month, uint8_t day,
                                        uint8_t hh, uint8_t mm, uint8_t ss) {
    uint32_t sec_word = ((RTC_HR_BASE + hh) << 16) |
                        ((RTC_MIN_BASE + mm) << 10) |
                        (RTC_SEC_BASE + ss);
    uint16_t doy = ymd_to_doy(year, month, day);
    uint32_t day_base = is_leap_year(year) ? (65536U - 366U) : (65536U - 365U);

    wr32(RTC_SUBSEC_RELOAD, 0x8000U);
    wr32(RTC_SUBSEC, 0x8000U);
    wr32(RTC_SEC, (rd32(RTC_SEC) & 0xFFC00000U) | sec_word);
    wr32(RTC_DAYS, (rd32(RTC_DAYS) & 0xFFFF0000U) | ((day_base + doy) & 0xFFFFU));
    wr32(RTC_SEC_INIT, (rd32(RTC_SEC_INIT) & 0xFFC00000U) | RTC_TIME_INIT_WORD);
    wr32(RTC_DAYS_INIT, (rd32(RTC_DAYS_INIT) & 0xFFFF0000U) | (day_base & 0xFFFFU));
    mmio_barrier();
    return day_base;
}

static void rtc_commit_sw_state(uint16_t year, uint32_t day_base, uint32_t raw_days) {
    uint32_t rflags = irq_save();
    s_rtc_year = year;
    s_rtc_days_base = day_base;
    s_rtc_day_offset = 0U;
    s_rtc_last_raw = raw_days & 0xFFFFU;
    s_rtc_updating = 0U;
    irq_restore(rflags);
}

static int rtc_is_ticking(void) {
    if ((rd32(RTC_CLC) & 0xFFFFU) != SOC_CLC_RMC1) {
        return 0;
    }
    uint32_t ctrl = rd32(RTC_CTRL);
    if ((ctrl & (RTC_CTRL_OSC_ALL | RTC_CTRL_RUN)) != (RTC_CTRL_OSC_ALL | RTC_CTRL_RUN)) {
        return 0;
    }
    uint32_t s0 = rd32(RTC_SUBSEC);
    platform_udelay(2000U);
    uint32_t s1 = rd32(RTC_SUBSEC);
    return (s1 != s0) ? 1 : 0;
}

static int rtc_time_bases_ok(void) {
    uint32_t raw = rd32(RTC_SEC);
    return ((raw & 0x3FFU) >= RTC_SEC_BASE &&
            ((raw >> 10) & 0x3FU) >= RTC_MIN_BASE &&
            ((raw >> 16) & 0x3FU) >= RTC_HR_BASE) ? 1 : 0;
}

int rtc_init(void) {
    const struct catfish_build_info *bi = catfish_get_build_info();
    wr32(SCU_RTC_UNLOCK, 0xAAU);
    mmio_barrier();

    int warm_osc = rtc_is_ticking();
    if (warm_osc && rtc_time_bases_ok()) {
        uint32_t s0 = rd32(RTC_SUBSEC);
        platform_udelay(5000U);
        uint32_t s1 = rd32(RTC_SUBSEC);
        if (s1 != s0) {
            uint32_t hw_init = rd32(RTC_DAYS_INIT) & 0xFFFFU;
            if (s_rtc_year == 0U && bi != NULL && bi->year >= 2000U && bi->year <= 2099U) {
                s_rtc_year = bi->year;
            }
            if (hw_init >= 65000U) {
                s_rtc_days_base = hw_init;
            } else {
                s_rtc_days_base = is_leap_year(s_rtc_year) ? 65170U : 65171U;
            }
            s_rtc_day_offset = 0U;
            s_rtc_last_raw = rd32(RTC_DAYS) & 0xFFFFU;
            klog_info("[RTC] ready (warm osc32k preserved)\n");
            return RTC_OK;
        }
    }

    uint32_t ctrl = rd32(RTC_CTRL);
    if (!warm_osc) {
        /* Cold startup (CODE sub_40207590(36, 1) -> sub_401FC38C(1)):
         * pulse RTC reset, enable module clock, start OSC32K bit14 and wait 1 s
         * for crystal oscillation amplitude to stabilize before asserting bits 13/15. */
        uint32_t rst = rd32(SCU_RST_CTRL);
        wr32(SCU_RST_CTRL, rst | SCU_RST_RTC_BIT);
        mmio_barrier();
        platform_udelay(20U);
        wr32(SCU_RST_CTRL, rst & ~SCU_RST_RTC_BIT);
        mmio_barrier();

        wr32(RTC_CLC, SOC_CLC_RMC1);
        mmio_barrier();

        ctrl = rd32(RTC_CTRL) & ~RTC_CTRL_OSC_ALL;
        wr32(RTC_CTRL, ctrl);
        mmio_barrier();
        ctrl |= RTC_CTRL_OSC_B14;
        wr32(RTC_CTRL, ctrl);
        mmio_barrier();

        platform_mdelay(1000U);

        ctrl |= RTC_CTRL_OSC_B13;
        wr32(RTC_CTRL, ctrl);
        mmio_barrier();
        ctrl |= RTC_CTRL_OSC_B15;
        wr32(RTC_CTRL, ctrl);
        mmio_barrier();
        platform_mdelay(15U);
    }

    /* Configure subsecond + time bitfield reloads & start counting (CODE sub_401FC000). */
    wr32(RTC_SYNC_TRIG, 1U);
    mmio_barrier();
    ctrl &= ~(RTC_CTRL_SYNC | RTC_CTRL_RUN);
    wr32(RTC_CTRL, ctrl);
    mmio_barrier();
    if (rtc_wait_sync_set() != 0) {
        klog_err("[RTC] enter config timeout (stat=%x sub=%x)\n",
                 (unsigned)rd32(RTC_STAT), (unsigned)rd32(RTC_SUBSEC));
        return RTC_ERR_TIMEOUT;
    }

    uint32_t day_base = rtc_write_datetime_regs(bi->year, bi->month, bi->day,
                                                bi->hh, bi->mm, bi->ss);
    wr32(RTC_TRIM_A, 0x0555U);
    wr32(RTC_TRIM_B, 0U);
    mmio_barrier();

    uint32_t run_ctrl = RTC_CTRL_OSC_ALL | 0x0C00U | 0x0100U | 0x00C0U;
    if (rtc_exit_config(run_ctrl) != RTC_OK) {
        klog_err("[RTC] sync timeout (stat=%x sub=%x)\n",
                 (unsigned)rd32(RTC_STAT), (unsigned)rd32(RTC_SUBSEC));
        return RTC_ERR_TIMEOUT;
    }
    rtc_commit_sw_state(bi->year, day_base, rd32(RTC_DAYS));

    uint32_t s0 = rd32(RTC_SUBSEC);
    platform_udelay(5000U);
    uint32_t s1 = rd32(RTC_SUBSEC);
    if (s1 == s0) {
        klog_err("[RTC] osc32k stalled (sub=%x ctrl=%x)\n",
                 (unsigned)s1, (unsigned)rd32(RTC_CTRL));
        return RTC_ERR_TIMEOUT;
    }

    klog_info("[RTC] ready (%s osc32k sub=%x->%x build=%s)\n",
              warm_osc ? "rebased" : "started",
              (unsigned)s0, (unsigned)s1, bi->build_datetime);
    return RTC_OK;
}

void rtc_get_hms(uint32_t *hh, uint32_t *mm, uint32_t *ss) {
    uint32_t raw = rd32(RTC_SEC);
    uint32_t s_raw = raw & 0x3FFU;
    uint32_t m_raw = (raw >> 10) & 0x3FU;
    uint32_t h_raw = (raw >> 16) & 0x3FU;
    uint32_t s = (s_raw >= RTC_SEC_BASE) ? (s_raw - RTC_SEC_BASE) : (s_raw % 60U);
    uint32_t m = (m_raw >= RTC_MIN_BASE) ? (m_raw - RTC_MIN_BASE) : (m_raw % 60U);
    uint32_t h = (h_raw >= RTC_HR_BASE)  ? (h_raw - RTC_HR_BASE)  : (h_raw % 24U);
    if (hh != NULL) {
        *hh = h;
    }
    if (mm != NULL) {
        *mm = m;
    }
    if (ss != NULL) {
        *ss = s;
    }
}

void rtc_get_datetime(uint16_t *year, uint8_t *month, uint8_t *day, uint8_t *wday,
                      uint8_t *hh, uint8_t *mm, uint8_t *ss) {
    uint32_t h = 0U, m = 0U, s = 0U;
    uint32_t raw_days = rd32(RTC_DAYS) & 0xFFFFU;
    rtc_get_hms(&h, &m, &s);
    uint32_t raw_days2 = rd32(RTC_DAYS) & 0xFFFFU;
    if (raw_days2 != raw_days) {
        /* Midnight rollover raced between RTC_DAYS and RTC_SEC reads: resample atomically. */
        raw_days = raw_days2;
        rtc_get_hms(&h, &m, &s);
    }

    uint32_t rflags = irq_save();
    if (s_rtc_updating == 0U) {
        if (raw_days < s_rtc_last_raw && s_rtc_last_raw >= s_rtc_days_base) {
            /* Hardware 16-bit day counter wrapped 65535 -> RTC_DAYS_INIT: accumulate
             * full hardware period so leap and non-leap rollovers stay exact. */
            uint32_t hw_init = rd32(RTC_DAYS_INIT) & 0xFFFFU;
            if (hw_init < 65000U) {
                hw_init = RTC_DAYS_INIT_WORD;
            }
            s_rtc_day_offset += 65536U - s_rtc_days_base;
            s_rtc_days_base = hw_init;
        }
        s_rtc_last_raw = raw_days;
    }

    uint32_t doy = s_rtc_day_offset +
                   ((raw_days >= s_rtc_days_base) ? (raw_days - s_rtc_days_base) : 0U);
    uint16_t yr = s_rtc_year;
    irq_restore(rflags);
    uint16_t diy = is_leap_year(yr) ? 366U : 365U;
    while (doy >= diy) {
        doy -= diy;
        yr++;
        diy = is_leap_year(yr) ? 366U : 365U;
    }

    uint8_t mo = 1U;
    while (mo < 12U) {
        uint8_t dim = rtc_days_in_month(yr, mo);
        if (doy < dim) {
            break;
        }
        doy -= dim;
        mo++;
    }
    uint8_t dy = (uint8_t)(doy + 1U);

    if (year != NULL) {
        *year = yr;
    }
    if (month != NULL) {
        *month = mo;
    }
    if (day != NULL) {
        *day = dy;
    }
    if (wday != NULL) {
        *wday = calc_wday(yr, mo, dy);
    }
    if (hh != NULL) {
        *hh = (uint8_t)h;
    }
    if (mm != NULL) {
        *mm = (uint8_t)m;
    }
    if (ss != NULL) {
        *ss = (uint8_t)s;
    }
}

int rtc_set_datetime(uint16_t year, uint8_t month, uint8_t day,
                     uint8_t hh, uint8_t mm, uint8_t ss) {
    if (year < 2000U || year > 2099U || month < 1U || month > 12U) {
        return -1;
    }
    uint8_t max_d = rtc_days_in_month(year, month);
    if (day < 1U || day > max_d || hh > 23U || mm > 59U || ss > 59U) {
        return -1;
    }

    uint32_t ctrl = 0U;
    uint32_t rflags = irq_save();
    s_rtc_updating = 1U;
    irq_restore(rflags);

    if (rtc_enter_config(&ctrl) != RTC_OK) {
        rflags = irq_save();
        s_rtc_updating = 0U;
        irq_restore(rflags);
        klog_err("[RTC] set_datetime enter timeout (stat=%x ctrl=%x)\n",
                 (unsigned)rd32(RTC_STAT), (unsigned)rd32(RTC_CTRL));
        return RTC_ERR_TIMEOUT;
    }

    uint32_t day_base = rtc_write_datetime_regs(year, month, day, hh, mm, ss);

    if (rtc_exit_config(ctrl) != RTC_OK) {
        rflags = irq_save();
        s_rtc_updating = 0U;
        irq_restore(rflags);
        klog_err("[RTC] set_datetime exit timeout (stat=%x ctrl=%x)\n",
                 (unsigned)rd32(RTC_STAT), (unsigned)rd32(RTC_CTRL));
        return RTC_ERR_TIMEOUT;
    }
    rtc_commit_sw_state(year, day_base, rd32(RTC_DAYS));
    return RTC_OK;
}

void rtc_read_counters(uint32_t *subsec, uint32_t *sec) {
    if (subsec != NULL) {
        *subsec = rd32(RTC_SUBSEC);
    }
    if (sec != NULL) {
        *sec = rtc_seconds();
    }
}

uint32_t rtc_subsec(void) {
    return rd32(RTC_SUBSEC);
}

uint32_t rtc_seconds(void) {
    uint32_t h = 0U, m = 0U, s = 0U;
    rtc_get_hms(&h, &m, &s);
    return h * 3600U + m * 60U + s;
}
