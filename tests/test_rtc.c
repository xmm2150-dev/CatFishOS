/*
 * test_rtc.c - Host ASan/UBSan test for PMB8815 RTC async write-sync & build-time init.
 */

#include "rtc.h"
#include "build_info.h"
#include "mmio.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

void klogf(const char *fmt, ...) { (void)fmt; }

/* Simulated PMB8815 RTC & SCU registers enforcing the 2-phase 32.768 kHz handshake:
 *   - Writes to +0x20..+0x34/+0x70/+0x78 are ONLY accepted when SCU+0x64==0xAA,
 *     RTC_CTRL.SYNC (bit 4) == 0, AND RTC_STAT.BUSY (bit 15) == 1.
 *   - STAT bit 15 takes 4 status polls after CTRL.SYNC changes to settle. */
static struct {
    uint32_t scu_rst;
    uint32_t scu_rtc_unlock;
    uint32_t clc;
    uint32_t ctrl;
    uint32_t stat;
    uint32_t subsec;
    uint32_t subsec_reload;
    uint32_t sec;
    uint32_t days;
    uint32_t sec_init;
    uint32_t days_init;
    uint32_t trim_a;
    uint32_t trim_b;
    uint32_t stat_delay;
    uint32_t sub_tick;
    uint32_t delay_ms_calls;
} g_hw;

static void hw_reset(int warm) {
    memset(&g_hw, 0, sizeof(g_hw));
    if (warm) {
        g_hw.clc = 0x0100U;
        g_hw.ctrl = 0xEDD1U;
        g_hw.stat = 0U;
        g_hw.subsec = 0x8010U;
        g_hw.sec = (40U << 16) | (4U << 10) | 964U;
        g_hw.days = 65171U;
        g_hw.sec_init = g_hw.sec;
        g_hw.days_init = 65171U;
    } else {
        g_hw.clc = 0x0003U;
        g_hw.ctrl = 0x0000U;
        g_hw.stat = 0x8200U;
    }
}

uint32_t host_mmio_rd32(uint32_t addr) {
    if (addr == SCU_BASE + 0x0018U) return g_hw.scu_rst;
    if (addr == SCU_BASE + 0x0064U) return g_hw.scu_rtc_unlock;
    if (addr >= RTC_BASE && addr < RTC_BASE + 0x100U && g_hw.scu_rtc_unlock != 0xAAU) {
        return 0U; /* SCU_RTC_UNLOCK != 0xAA gates RTC peripheral bus visibility */
    }
    if (addr == RTC_BASE + 0x0000U) return g_hw.clc;
    if (addr == RTC_BASE + 0x0010U) return g_hw.ctrl;
    if (addr == RTC_BASE + 0x0014U) {
        if (g_hw.stat_delay > 0U) {
            g_hw.stat_delay--;
            if (g_hw.stat_delay == 0U) {
                if ((g_hw.ctrl & (1U << 4)) == 0U) {
                    g_hw.stat |= (1U << 15);
                } else {
                    g_hw.stat &= ~(1U << 15);
                }
            }
        }
        return g_hw.stat;
    }
    if (addr == RTC_BASE + 0x0020U) {
        if ((g_hw.ctrl & (0xE001U)) == 0xE001U) {
            g_hw.sub_tick += 64U;
            g_hw.subsec = 0x8000U + (g_hw.sub_tick & 0x7FFFU);
        }
        return g_hw.subsec;
    }
    if (addr == RTC_BASE + 0x0024U) return g_hw.subsec_reload;
    if (addr == RTC_BASE + 0x0028U) return g_hw.sec;
    if (addr == RTC_BASE + 0x002CU) return g_hw.days;
    if (addr == RTC_BASE + 0x0030U) return g_hw.sec_init;
    if (addr == RTC_BASE + 0x0034U) return g_hw.days_init;
    if (addr == RTC_BASE + 0x0070U) return g_hw.trim_a;
    if (addr == RTC_BASE + 0x0078U) return g_hw.trim_b;
    return 0U;
}

void host_mmio_wr32(uint32_t addr, uint32_t val) {
    if (addr == SCU_BASE + 0x0018U) { g_hw.scu_rst = val; return; }
    if (addr == SCU_BASE + 0x0064U) { g_hw.scu_rtc_unlock = val; return; }
    if (g_hw.scu_rtc_unlock != 0xAAU) {
        return;
    }
    if (addr == RTC_BASE + 0x0000U) {
        g_hw.clc = (val & 0x0100U) ? 0x0100U : 0x0003U;
        return;
    }
    if (addr == RTC_BASE + 0x0010U) {
        uint32_t prev_sync = g_hw.ctrl & (1U << 4);
        uint32_t next_sync = val & (1U << 4);
        g_hw.ctrl = val;
        if (prev_sync != next_sync) {
            g_hw.stat_delay = 4U; /* Require explicit polling of STAT bit 15 */
        }
        return;
    }
    /* Strict hardware bridge lock: must be in config mode with STAT.BUSY == 1 */
    int cfg_ready = ((g_hw.ctrl & (1U << 4)) == 0U) && ((g_hw.stat & (1U << 15)) != 0U);
    if (!cfg_ready) {
        return;
    }
    if (addr == RTC_BASE + 0x0020U) g_hw.subsec = val;
    else if (addr == RTC_BASE + 0x0024U) g_hw.subsec_reload = val;
    else if (addr == RTC_BASE + 0x0028U) g_hw.sec = val;
    else if (addr == RTC_BASE + 0x002CU) g_hw.days = val;
    else if (addr == RTC_BASE + 0x0030U) g_hw.sec_init = val;
    else if (addr == RTC_BASE + 0x0034U) g_hw.days_init = val;
    else if (addr == RTC_BASE + 0x0070U) g_hw.trim_a = val;
    else if (addr == RTC_BASE + 0x0078U) g_hw.trim_b = val;
}

static void hook_delay_ms(uint32_t ms) {
    (void)ms;
    g_hw.delay_ms_calls++;
}
static void hook_udelay(uint32_t us) { (void)us; }

int main(void) {
    const struct catfish_build_info *bi = catfish_get_build_info();
    assert(bi != NULL && bi->year >= 2026U && bi->month >= 1U && bi->month <= 12U);
    assert(bi->day >= 1U && bi->day <= 31U && bi->hh < 24U && bi->mm < 60U && bi->ss < 60U);

    rtc_set_delay_hook(hook_delay_ms);
    rtc_set_udelay_hook(hook_udelay);

    /* 1. Cold boot starts RTC automatically at firmware build date & time */
    hw_reset(0);
    assert(rtc_init() == RTC_OK);
    assert(g_hw.delay_ms_calls == 2U); /* 1000ms + 15ms */
    uint16_t yr = 0U; uint8_t mo = 0U, dy = 0U, wd = 0U, hh = 0U, mm = 0U, ss = 0U;
    rtc_get_datetime(&yr, &mo, &dy, &wd, &hh, &mm, &ss);
    assert(yr == bi->year && mo == bi->month && dy == bi->day);
    assert(hh == bi->hh && mm == bi->mm && ss == bi->ss);

    /* 2. Manual Date & Time update on running RTC (leap day 2028-02-29 23:45:12) */
    assert(rtc_set_datetime(2028U, 2U, 29U, 23U, 45U, 12U) == RTC_OK);
    rtc_get_datetime(&yr, &mo, &dy, &wd, &hh, &mm, &ss);
    assert(yr == 2028U && mo == 2U && dy == 29U && wd == 2U);
    assert(hh == 23U && mm == 45U && ss == 12U);
    assert((g_hw.days_init & 0xFFFFU) == (65536U - 366U));

    /* 3. Non-leap update (2027-07-04 09:08:07, Sunday) */
    assert(rtc_set_datetime(2027U, 7U, 4U, 9U, 8U, 7U) == RTC_OK);
    rtc_get_datetime(&yr, &mo, &dy, &wd, &hh, &mm, &ss);
    assert(yr == 2027U && mo == 7U && dy == 4U && wd == 0U);
    assert(hh == 9U && mm == 8U && ss == 7U);
    assert((g_hw.days_init & 0xFFFFU) == (65536U - 365U));

    /* 4. Warm boot skips 1s crystal wait and resets system clock to firmware build time */
    g_hw.delay_ms_calls = 0U;
    assert(rtc_init() == RTC_OK);
    assert(g_hw.delay_ms_calls == 0U);
    assert(g_hw.scu_rtc_unlock == 0xAAU);
    uint32_t sub_a = rtc_subsec();
    uint32_t sub_b = rtc_subsec();
    assert(sub_b != sub_a);
    rtc_get_datetime(&yr, &mo, &dy, &wd, &hh, &mm, &ss);
    assert(yr == bi->year && mo == bi->month && dy == bi->day);
    assert(hh == bi->hh && mm == bi->mm && ss == bi->ss);

    /* 5. Invalid inputs rejected cleanly */
    assert(rtc_set_datetime(2026U, 2U, 29U, 12U, 0U, 0U) < 0);

    /* 6. Multi-year rollover (2027-12-31 -> 2028-01-01 -> 2028-12-31 -> 2029-01-01)
     * and atomic midnight read when RTC_DAYS increments between reads. */
    assert(rtc_set_datetime(2027U, 12U, 31U, 23U, 59U, 59U) == RTC_OK);
    assert(g_hw.days == 65535U);
    g_hw.days = g_hw.days_init; /* simulate hardware 16-bit wrap 65535 -> 65171 */
    g_hw.sec = (40U << 16) | (4U << 10) | 964U;
    rtc_get_datetime(&yr, &mo, &dy, &wd, &hh, &mm, &ss);
    assert(yr == 2028U && mo == 1U && dy == 1U);
    g_hw.days = 65535U;
    rtc_get_datetime(&yr, &mo, &dy, &wd, &hh, &mm, &ss);
    assert(yr == 2028U && mo == 12U && dy == 30U);
    g_hw.days = g_hw.days_init; /* 2nd hardware wrap (365-day hw span inside leap year 2028) */
    rtc_get_datetime(&yr, &mo, &dy, &wd, &hh, &mm, &ss);
    assert(yr == 2028U && mo == 12U && dy == 31U);
    g_hw.days = g_hw.days_init + 1U;
    rtc_get_datetime(&yr, &mo, &dy, &wd, &hh, &mm, &ss);
    assert(yr == 2029U && mo == 1U && dy == 1U);

    printf("[PASS] test_rtc (build=%s, type=%s, cc=%s, opt=%s)\n",
           bi->build_datetime, bi->build_type, bi->compiler, bi->opt_flags);
    return 0;
}
