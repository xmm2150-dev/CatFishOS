/*
 * onenand_ro.h - Strictly read-only OneNAND helper (AGENTS.md §5).
 *
 * Only ONENAND_CMD_READ_PAGE (0x0000) is ever issued. Any block >= 978
 * (DYN_EEP / STATIC_EEP / BBM) is unconditionally rejected.
 */
#ifndef CATFISHOS_ONENAND_RO_H
#define CATFISHOS_ONENAND_RO_H

#include <stdint.h>

#define ONENAND_RO_PAGE_SIZE       2048U
#define ONENAND_RO_PAGES_PER_BLOCK 64U
#define ONENAND_RO_GUARD_BLOCK     978U

#define ONENAND_RO_OK       0
#define ONENAND_RO_INVAL   (-1)
#define ONENAND_RO_IO      (-3)
#define ONENAND_RO_TIMEOUT (-5)

typedef int (*onenand_ro_page_cb_t)(uint32_t block, uint32_t page,
                                    uint8_t out[ONENAND_RO_PAGE_SIZE]);

int onenand_ro_read_page(uint32_t block, uint32_t page,
                         uint8_t out[ONENAND_RO_PAGE_SIZE]);

int onenand_ro_read_stream(uint32_t block, uint32_t page, uint32_t in_page_off,
                           uint8_t *dst, uint32_t len, uint32_t max_block,
                           onenand_ro_page_cb_t override_cb);

#endif /* CATFISHOS_ONENAND_RO_H */
