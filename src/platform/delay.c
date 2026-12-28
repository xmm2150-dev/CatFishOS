/*
 * delay.c - Shared platform delay dispatcher with busy-wait fallbacks.
 */
#include "delay.h"

#include <stddef.h>

static platform_udelay_fn_t s_udelay_fn;
static platform_msleep_fn_t s_msleep_fn;

void platform_delay_set_hooks(platform_udelay_fn_t udelay_fn,
                              platform_msleep_fn_t msleep_fn) {
    s_udelay_fn = udelay_fn;
    s_msleep_fn = msleep_fn;
}

void platform_udelay(uint32_t us) {
    if (s_udelay_fn != NULL) {
        s_udelay_fn(us);
        return;
    }
#ifndef CATFISHOS_HOST_TEST
    while (us > 0U) {
        uint32_t chunk = (us > 1000000U) ? 1000000U : us;
        for (volatile uint32_t i = 0U; i < chunk * 40U; i++) {
        }
        us -= chunk;
    }
#else
    (void)us;
#endif
}

void platform_mdelay(uint32_t ms) {
    if (s_msleep_fn != NULL) {
        s_msleep_fn(ms);
        return;
    }
#ifndef CATFISHOS_HOST_TEST
    while (ms-- > 0U) {
        for (volatile uint32_t i = 0U; i < 20000U; i++) {
        }
    }
#else
    (void)ms;
#endif
}
