/*
 * onenand_ro.c - Strictly read-only OneNAND page/stream reader.
 */
#include "onenand_ro.h"
#include "mmio.h"

#include <string.h>

#define ONENAND_BASE              0x40000000U
#define ONENAND_DATA_RAM0         (ONENAND_BASE + 0x0400U)
#define ONENAND_REG_MANUF_ID      (ONENAND_BASE + 0x1E000U)
#define ONENAND_REG_DEV_ID        (ONENAND_BASE + 0x1E002U)
#define ONENAND_REG_START_ADDR1   (ONENAND_BASE + 0x1E200U)
#define ONENAND_REG_START_ADDR2   (ONENAND_BASE + 0x1E202U)
#define ONENAND_REG_START_ADDR8   (ONENAND_BASE + 0x1E20EU)
#define ONENAND_REG_START_BUFFER  (ONENAND_BASE + 0x1E400U)
#define ONENAND_REG_COMMAND       (ONENAND_BASE + 0x1E440U)
#define ONENAND_REG_SYS_CFG1      (ONENAND_BASE + 0x1E442U)
#define ONENAND_REG_CTRL_STATUS   (ONENAND_BASE + 0x1E480U)
#define ONENAND_REG_INT_STATUS    (ONENAND_BASE + 0x1E482U)

#define ONENAND_CMD_READ_PAGE     0x0000U
#define ONENAND_INT_MASTER        0x8000U
#define ONENAND_STAT_ONGO         0x8000U
#define ONENAND_STAT_ECC_ERR      0x0400U
#define ONENAND_SYS_CFG1_ECC_MASK 0xFEFFU
#define ONENAND_TMO_SPINS         200000U

int onenand_ro_read_page(uint32_t block, uint32_t page,
                         uint8_t out[ONENAND_RO_PAGE_SIZE]) {
    if (out == NULL || block >= ONENAND_RO_GUARD_BLOCK ||
        page >= ONENAND_RO_PAGES_PER_BLOCK) {
        return ONENAND_RO_INVAL;
    }
#ifdef CATFISHOS_HOST_TEST
    (void)block;
    (void)page;
    return ONENAND_RO_IO;
#else
    uint16_t manuf = rd16(ONENAND_REG_MANUF_ID);
    uint16_t dev = rd16(ONENAND_REG_DEV_ID);
    if (manuf == 0xFFFFU || manuf == 0x0000U || dev == 0x0000U) {
        return ONENAND_RO_IO;
    }
    wr16(ONENAND_REG_START_ADDR2, 0x0000U);
    wr16(ONENAND_REG_START_ADDR1, (uint16_t)(block & 0x3FFU));
    wr16(ONENAND_REG_START_ADDR8, (uint16_t)((page & 0x3FU) << 2));
    wr16(ONENAND_REG_START_BUFFER, 0x0800U);

    uint16_t cfg_orig = rd16(ONENAND_REG_SYS_CFG1);
    wr16(ONENAND_REG_SYS_CFG1, (uint16_t)(cfg_orig & ONENAND_SYS_CFG1_ECC_MASK));
    wr16(ONENAND_REG_INT_STATUS, 0x0000U);
    wr16(ONENAND_REG_COMMAND, ONENAND_CMD_READ_PAGE);

    int rc = ONENAND_RO_TIMEOUT;
    for (uint32_t spins = ONENAND_TMO_SPINS; spins > 0U; spins--) {
        if ((rd16(ONENAND_REG_INT_STATUS) & ONENAND_INT_MASTER) != 0U) {
            uint16_t cst = rd16(ONENAND_REG_CTRL_STATUS);
            if ((cst & ONENAND_STAT_ONGO) == 0U) {
                if ((cst & ONENAND_STAT_ECC_ERR) != 0U) {
                    rc = ONENAND_RO_IO;
                    break;
                }
                for (uint32_t i = 0U; i < ONENAND_RO_PAGE_SIZE / 2U; i++) {
                    uint16_t w = rd16(ONENAND_DATA_RAM0 + i * 2U);
                    out[i * 2U] = (uint8_t)(w & 0xFFU);
                    out[i * 2U + 1U] = (uint8_t)(w >> 8);
                }
                rc = ONENAND_RO_OK;
                break;
            }
        }
    }
    wr16(ONENAND_REG_SYS_CFG1, cfg_orig);
    return rc;
#endif
}

static uint8_t s_ro_pg_buf[ONENAND_RO_PAGE_SIZE];

int onenand_ro_read_stream(uint32_t block, uint32_t page, uint32_t in_page_off,
                           uint8_t *dst, uint32_t len, uint32_t max_block,
                           onenand_ro_page_cb_t override_cb) {
    uint32_t copied = 0U;

    if (dst == NULL || page >= ONENAND_RO_PAGES_PER_BLOCK ||
        in_page_off >= ONENAND_RO_PAGE_SIZE ||
        max_block >= ONENAND_RO_GUARD_BLOCK) {
        return ONENAND_RO_INVAL;
    }
    onenand_ro_page_cb_t reader = (override_cb != NULL) ? override_cb : onenand_ro_read_page;
    while (copied < len) {
        if (block > max_block) {
            return ONENAND_RO_IO;
        }
        int rc = reader(block, page, s_ro_pg_buf);
        if (rc != ONENAND_RO_OK) {
            return rc;
        }
        uint32_t avail = ONENAND_RO_PAGE_SIZE - in_page_off;
        uint32_t take = len - copied;
        if (take > avail) {
            take = avail;
        }
        memcpy(dst + copied, s_ro_pg_buf + in_page_off, take);
        copied += take;
        in_page_off = 0U;
        if (++page >= ONENAND_RO_PAGES_PER_BLOCK) {
            page = 0U;
            block++;
        }
    }
    return ONENAND_RO_OK;
}
