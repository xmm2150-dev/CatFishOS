/*
 * board_power.c - Dispatch hook for shared board power rails (MAX8985 reg 0x0B).
 */
#include "board_power.h"

#include <stddef.h>

static board_gpo_fn_t s_gpo_fn;

void board_power_set_gpo_handler(board_gpo_fn_t fn) {
    s_gpo_fn = fn;
}

int board_power_has_gpo_handler(void) {
    return (s_gpo_fn != NULL) ? 1 : 0;
}

int board_gpo_set(uint8_t rail_bits, uint8_t user_bit, int enable) {
    if (s_gpo_fn == NULL) {
        return -1;
    }
    return s_gpo_fn(rail_bits, user_bit, enable);
}
