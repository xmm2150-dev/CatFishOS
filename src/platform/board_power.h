/*
 * board_power.h - Shared board power-rail arbiter (MAX8985 reg 0x0B).
 *
 * Prevents TOCTOU races and accidental shutdown of shared rails (e.g. GPO2
 * feeding both AR6005G Wi-Fi and CSR8810 BT) without cross-driver includes.
 */
#ifndef CATFISHOS_BOARD_POWER_H
#define CATFISHOS_BOARD_POWER_H

#include <stdint.h>

#define BOARD_GPO_RAIL_GPO2    0x01U /* Shared VWLAN/BT/RF-switch rail */
#define BOARD_GPO_RAIL_GPO1    0x02U /* PROX_EN */
#define BOARD_GPO_RAIL_MASTER  0x10U /* Shared LDO/GPO master enable */

#define BOARD_GPO_USER_TSP     (1U << 0)
#define BOARD_GPO_USER_WIFI    (1U << 1)
#define BOARD_GPO_USER_BT      (1U << 2)

typedef int (*board_gpo_fn_t)(uint8_t rail_bits, uint8_t user_bit, int enable);

void board_power_set_gpo_handler(board_gpo_fn_t fn);
int  board_power_has_gpo_handler(void);
int  board_gpo_set(uint8_t rail_bits, uint8_t user_bit, int enable);

#endif /* CATFISHOS_BOARD_POWER_H */
