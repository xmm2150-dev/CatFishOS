/*
 * delay.h - Shared platform delay hooks and bounded busy-wait fallbacks.
 *
 * Drivers call platform_udelay() / platform_mdelay() instead of including
 * kernel/time.h or maintaining per-driver hook pointers.  kernel/main.c
 * installs udelay()/msleep() once after time_init().
 */
#ifndef CATFISHOS_PLATFORM_DELAY_H
#define CATFISHOS_PLATFORM_DELAY_H

#include <stdint.h>

typedef void (*platform_udelay_fn_t)(uint32_t us);
typedef void (*platform_msleep_fn_t)(uint32_t ms);

void platform_delay_set_hooks(platform_udelay_fn_t udelay_fn,
                              platform_msleep_fn_t msleep_fn);
void platform_udelay(uint32_t us);
void platform_mdelay(uint32_t ms);

#endif /* CATFISHOS_PLATFORM_DELAY_H */
