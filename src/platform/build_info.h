/*
 * build_info.h - Compile-time firmware metadata (type, timestamp, compiler, opt).
 */
#ifndef CATFISHOS_BUILD_INFO_H
#define CATFISHOS_BUILD_INFO_H

#include <stdint.h>

struct catfish_build_info {
    const char *build_type;      /* "Debug" or "Release" */
    const char *build_datetime;  /* "YYYY-MM-DD HH:MM:SS" */
    const char *build_date;      /* "YYYY-MM-DD" */
    const char *build_time;      /* "HH:MM:SS" */
    const char *compiler;        /* e.g. "arm-none-eabi-gcc 16.2.0" */
    const char *opt_flags;       /* e.g. "-O2" */
    uint16_t    year;
    uint8_t     month;
    uint8_t     day;
    uint8_t     hh;
    uint8_t     mm;
    uint8_t     ss;
};

const struct catfish_build_info *catfish_get_build_info(void);

#endif /* CATFISHOS_BUILD_INFO_H */
