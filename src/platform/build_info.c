/*
 * build_info.c - Captures build configuration, timestamp, compiler, and opt flags.
 */

#include "build_info.h"

#include <stddef.h>

#if defined(CATFISHOS_DEBUG) && (CATFISHOS_DEBUG != 0)
#define CATFISH_BUILD_TYPE_STR "Debug"
#else
#define CATFISH_BUILD_TYPE_STR "Release"
#endif

#ifdef CATFISHOS_COMPILER
#define CATFISH_COMPILER_STR CATFISHOS_COMPILER " " __VERSION__
#else
#define CATFISH_COMPILER_STR "gcc " __VERSION__
#endif

#ifdef CATFISHOS_OPT
#define CATFISH_OPT_STR CATFISHOS_OPT
#elif defined(__OPTIMIZE_SIZE__)
#define CATFISH_OPT_STR "-Os"
#elif defined(__OPTIMIZE__)
#define CATFISH_OPT_STR "-O2"
#else
#define CATFISH_OPT_STR "-O0"
#endif

static uint8_t                   s_inited;
static struct catfish_build_info s_info;
static char                      s_date_buf[12];
static char                      s_time_buf[12];
static char                      s_dt_buf[24];

static uint8_t parse_month(const char *m) {
    static const char k_months[] = "JanFebMarAprMayJunJulAugSepOctNovDec";
    for (uint8_t i = 0U; i < 12U; i++) {
        size_t o = (size_t)i * 3U;
        if (m[0] == k_months[o] && m[1] == k_months[o + 1U] && m[2] == k_months[o + 2U]) {
            return (uint8_t)(i + 1U);
        }
    }
    return 1U;
}

static uint32_t parse_dec(const char *s, size_t n) {
    uint32_t v = 0U;
    for (size_t i = 0U; i < n; i++) {
        if (s[i] >= '0' && s[i] <= '9') {
            v = v * 10U + (uint32_t)(s[i] - '0');
        }
    }
    return v;
}

static void put_2d(char *dst, uint32_t v) {
    dst[0] = (char)('0' + ((v / 10U) % 10U));
    dst[1] = (char)('0' + (v % 10U));
}

static void put_4d(char *dst, uint32_t v) {
    dst[0] = (char)('0' + ((v / 1000U) % 10U));
    dst[1] = (char)('0' + ((v / 100U) % 10U));
    dst[2] = (char)('0' + ((v / 10U) % 10U));
    dst[3] = (char)('0' + (v % 10U));
}

const struct catfish_build_info *catfish_get_build_info(void) {
    if (!s_inited) {
        const char *d = __DATE__;
        const char *t = __TIME__;
        uint16_t yr = (uint16_t)parse_dec(&d[7], 4U);
        uint8_t  mo = parse_month(d);
        uint8_t  dy = (uint8_t)parse_dec(&d[4], 2U);
        uint8_t  hh = (uint8_t)parse_dec(&t[0], 2U);
        uint8_t  mm = (uint8_t)parse_dec(&t[3], 2U);
        uint8_t  ss = (uint8_t)parse_dec(&t[6], 2U);

        if (yr < 2000U || yr > 2099U) {
            yr = 2026U;
        }
        if (dy < 1U || dy > 31U) {
            dy = 1U;
        }

        put_4d(&s_date_buf[0], yr);
        s_date_buf[4] = '-';
        put_2d(&s_date_buf[5], mo);
        s_date_buf[7] = '-';
        put_2d(&s_date_buf[8], dy);
        s_date_buf[10] = '\0';

        put_2d(&s_time_buf[0], hh);
        s_time_buf[2] = ':';
        put_2d(&s_time_buf[3], mm);
        s_time_buf[5] = ':';
        put_2d(&s_time_buf[6], ss);
        s_time_buf[8] = '\0';

        for (size_t i = 0U; i < 10U; i++) {
            s_dt_buf[i] = s_date_buf[i];
        }
        s_dt_buf[10] = ' ';
        for (size_t i = 0U; i < 8U; i++) {
            s_dt_buf[11U + i] = s_time_buf[i];
        }
        s_dt_buf[19] = '\0';

        s_info.build_type = CATFISH_BUILD_TYPE_STR;
        s_info.build_datetime = s_dt_buf;
        s_info.build_date = s_date_buf;
        s_info.build_time = s_time_buf;
        s_info.compiler = CATFISH_COMPILER_STR;
        s_info.opt_flags = CATFISH_OPT_STR;
        s_info.year = yr;
        s_info.month = mo;
        s_info.day = dy;
        s_info.hh = hh;
        s_info.mm = mm;
        s_info.ss = ss;
        s_inited = 1U;
    }
    return &s_info;
}
