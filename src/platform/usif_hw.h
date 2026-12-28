/*
 * usif_hw.h - Shared Infineon PMB8815 USIF CLC state-machine helpers.
 */
#ifndef CATFISHOS_USIF_HW_H
#define CATFISHOS_USIF_HW_H

#include "mmio.h"

#include <stdint.h>

#define USIF_OFF_CLC         0x000U
#define USIF_OFF_CLC_CNT     0x004U
#define USIF_OFF_CLC_STAT    0x008U
#define USIF_OFF_IMSC        0x084U
#define USIF_OFF_ICR         0x08CU

#define USIF_CLC_MOD_EN      0x00000204U
#define USIF_CLC_CONFIG      0x00000206U
#define USIF_CLC_RUN         0x00000205U
#define USIF_CLC_STAT_RUN    (1U << 0)
#define USIF_CLC_STAT_MODEN  (1U << 1)

static inline int usif_wait_mask(uint32_t addr, uint32_t mask, uint32_t want,
                                 uint32_t spin_max) {
    for (uint32_t spin = 0U; spin < spin_max; spin++) {
        if ((rd32(addr) & mask) == want) {
            return 0;
        }
    }
    return -1;
}

static inline int usif_enter_config(uint32_t base, uint32_t spin_max) {
    wr32(base + USIF_OFF_IMSC, 0U);
    wr32(base + USIF_OFF_CLC, USIF_CLC_MOD_EN);
    mmio_barrier();
    if (usif_wait_mask(base + USIF_OFF_CLC_STAT, USIF_CLC_STAT_MODEN,
                       USIF_CLC_STAT_MODEN, spin_max) != 0) {
        return -1;
    }

    wr32(base + USIF_OFF_CLC_CNT, 1U);
    mmio_barrier();
    if (usif_wait_mask(base + USIF_OFF_CLC_CNT, 0xFFU, 1U, spin_max) != 0) {
        return -1;
    }

    if ((rd32(base + USIF_OFF_CLC_STAT) & USIF_CLC_STAT_RUN) != 0U) {
        wr32(base + USIF_OFF_CLC, USIF_CLC_CONFIG);
        mmio_barrier();
        if (usif_wait_mask(base + USIF_OFF_CLC_STAT, USIF_CLC_STAT_RUN,
                           0U, spin_max) != 0) {
            return -1;
        }
    }
    return 0;
}

static inline int usif_enter_run(uint32_t base, uint32_t spin_max) {
    wr32(base + USIF_OFF_CLC, USIF_CLC_RUN);
    mmio_barrier();
    return usif_wait_mask(base + USIF_OFF_CLC_STAT, USIF_CLC_STAT_RUN,
                          USIF_CLC_STAT_RUN, spin_max);
}

#endif /* CATFISHOS_USIF_HW_H */
