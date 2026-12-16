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

static void (*s_delay_ms)(uint32_t ms);
static void (*s_udelay)(uint32_t us);

void rtc_set_delay_hook(void (*delay_ms_fn)(uint32_t ms)) {
    s_delay_ms = delay_ms_fn;
}

void rtc_set_udelay_hook(void (*udelay_fn)(uint32_t us)) {
    s_udelay = udelay_fn;
}

static void rtc_wait_us(uint32_t us) {
    if (s_udelay != NULL) {
        s_udelay(us);
        return;
    }
    for (volatile uint32_t i = 0U; i < us * 16U; i++) {
    }
}

static void rtc_wait_ms(uint32_t ms) {
    if (s_delay_ms != NULL) {
        s_delay_ms(ms);
        return;
    }
    rtc_wait_us(ms * 1000U);
}

static int rtc_wait_sync_clear(void) {
    for (uint32_t i = 0U; i < RTC_SYNC_WAIT_ITERS; i++) {
        if ((rd32(RTC_STAT) & RTC_STAT_BUSY) == 0U) {
            return 0;
        }
        rtc_wait_us(10U);
    }
    return -1;
}

static int rtc_is_ticking(void) {
    if ((rd32(RTC_CLC) & 0xFFFFU) != 0x0100U) {
        return 0;
    }
    uint32_t ctrl = rd32(RTC_CTRL);
    if ((ctrl & (RTC_CTRL_OSC_ALL | RTC_CTRL_RUN)) != (RTC_CTRL_OSC_ALL | RTC_CTRL_RUN)) {
        return 0;
    }
    uint32_t s0 = rd32(RTC_SUBSEC);
    rtc_wait_us(2000U);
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
    wr32(SCU_RTC_UNLOCK, 0xAAU);
    mmio_barrier();

    int warm_osc = rtc_is_ticking();
    if (warm_osc && rtc_time_bases_ok()) {
        klog_info("[RTC] ready (warm osc32k sub=%x sec=%u)\n",
                  (unsigned)rd32(RTC_SUBSEC), (unsigned)rtc_seconds());
        return RTC_OK;
    }

    uint32_t ctrl = rd32(RTC_CTRL);
    if (!warm_osc) {
        /* Cold startup (CODE sub_40207590(36, 1) -> sub_401FC38C(1)):
         * pulse RTC reset, enable module clock, start OSC32K bit14 and wait 1 s
         * for crystal oscillation amplitude to stabilize before asserting bits 13/15. */
        uint32_t rst = rd32(SCU_RST_CTRL);
        wr32(SCU_RST_CTRL, rst | SCU_RST_RTC_BIT);
        mmio_barrier();
        rtc_wait_us(20U);
        wr32(SCU_RST_CTRL, rst & ~SCU_RST_RTC_BIT);
        mmio_barrier();

        wr32(RTC_CLC, 0x0100U);
        mmio_barrier();

        ctrl = rd32(RTC_CTRL) & ~RTC_CTRL_OSC_ALL;
        wr32(RTC_CTRL, ctrl);
        mmio_barrier();
        ctrl |= RTC_CTRL_OSC_B14;
        wr32(RTC_CTRL, ctrl);
        mmio_barrier();

        rtc_wait_ms(1000U);

        ctrl |= RTC_CTRL_OSC_B13;
        wr32(RTC_CTRL, ctrl);
        mmio_barrier();
        ctrl |= RTC_CTRL_OSC_B15;
        wr32(RTC_CTRL, ctrl);
        mmio_barrier();
        rtc_wait_ms(15U);
    }

    /* Configure subsecond + time bitfield reloads & start counting (CODE sub_401FC000). */
    wr32(RTC_SYNC_TRIG, 1U);
    mmio_barrier();
    ctrl &= ~RTC_CTRL_SYNC;
    wr32(RTC_CTRL, ctrl);
    mmio_barrier();

    wr32(RTC_SUBSEC, 0x8000U);
    wr32(RTC_SUBSEC_RELOAD, 0x8000U);
    wr32(RTC_SEC, RTC_TIME_INIT_WORD);
    wr32(RTC_DAYS, RTC_DAYS_INIT_WORD);
    wr32(RTC_SEC_INIT, RTC_TIME_INIT_WORD);
    wr32(RTC_DAYS_INIT, RTC_DAYS_INIT_WORD);
    wr32(RTC_TRIM_A, 0x0555U);
    wr32(RTC_TRIM_B, 0U);
    mmio_barrier();

    uint32_t run_ctrl = RTC_CTRL_OSC_ALL | 0x0C00U | 0x0100U | 0x00C0U |
                        RTC_CTRL_SYNC | RTC_CTRL_RUN;
    wr32(RTC_CTRL, run_ctrl);
    mmio_barrier();

    if (rtc_wait_sync_clear() != 0) {
        klog_err("[RTC] sync timeout (stat=%x sub=%x)\n",
                 (unsigned)rd32(RTC_STAT), (unsigned)rd32(RTC_SUBSEC));
        return RTC_ERR_TIMEOUT;
    }

    uint32_t s0 = rd32(RTC_SUBSEC);
    rtc_wait_us(5000U);
    uint32_t s1 = rd32(RTC_SUBSEC);
    if (s1 == s0) {
        klog_err("[RTC] osc32k stalled (sub=%x ctrl=%x)\n",
                 (unsigned)s1, (unsigned)rd32(RTC_CTRL));
        return RTC_ERR_TIMEOUT;
    }

    klog_info("[RTC] ready (%s osc32k sub=%x->%x sec=%u)\n",
              warm_osc ? "rebased" : "started",
              (unsigned)s0, (unsigned)s1, (unsigned)rtc_seconds());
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
