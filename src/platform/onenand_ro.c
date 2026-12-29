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

#define ONENAND_FACTORY_TAG_BLOCK 1023U
#define ONENAND_FACTORY_TAG_PAGE  5U
#define ONENAND_FACTORY_TAG_MAGIC 0x7EAFAA7FU /* 7f aa af 7e LE */

#define ONENAND_STATIC_EEP_BLK992 992U
#define ONENAND_STATIC_EEP_PG_ID  0U
#define ONENAND_STATIC_EEP_PG_PC  32U
#define ONENAND_SN_OFFSET         0x00U
#define ONENAND_SN_LEN            10U
#define ONENAND_SN_XOR_KEY        0x92U
#define ONENAND_IMEI1_OFFSET      0x6AU
#define ONENAND_IMEI2_OFFSET      0x79U

#define SCU_BASEBAND_HWID_ADDR    0xE490006CU
#define SCU_BASEBAND_HWID_LEN     12U

static int read_page_hw(uint32_t block, uint32_t page,
                        uint8_t out[ONENAND_RO_PAGE_SIZE]) {
#ifdef CATFISHOS_HOST_TEST
    (void)block;
    (void)page;
    (void)out;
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

int onenand_ro_read_page(uint32_t block, uint32_t page,
                         uint8_t out[ONENAND_RO_PAGE_SIZE]) {
    if (out == NULL || block >= ONENAND_RO_GUARD_BLOCK ||
        page >= ONENAND_RO_PAGES_PER_BLOCK) {
        return ONENAND_RO_INVAL;
    }
    return read_page_hw(block, page, out);
}

static uint8_t s_ro_pg_buf[ONENAND_RO_PAGE_SIZE];

static void copy_ascii_field(const uint8_t *src, uint32_t max_len,
                             char *dst, uint32_t dst_cap) {
    uint32_t n = 0U;
    uint32_t lim = (dst_cap > 0U) ? (dst_cap - 1U) : 0U;
    if (max_len < lim) {
        lim = max_len;
    }
    while (n < lim) {
        uint8_t ch = src[n];
        if (ch == 0x00U || ch == 0xFFU) {
            break;
        }
        if (ch < 0x20U || ch > 0x7EU) {
            dst[0] = '\0';
            return;
        }
        dst[n++] = (char)ch;
    }
    if (dst_cap > 0U) {
        dst[n] = '\0';
    }
}

#ifndef CATFISHOS_HOST_TEST
static char luhn_digit14(const char p14[14]) {
    uint32_t sum = 0U;
    for (int i = 0; i < 14; i++) {
        uint32_t d = (uint32_t)(p14[13 - i] - '0');
        if ((i & 1) == 0) {
            d *= 2U;
            if (d > 9U) {
                d -= 9U;
            }
        }
        sum += d;
    }
    return (char)('0' + ((10U - (sum % 10U)) % 10U));
}

static int decode_imei_record(const uint8_t rec[8], char out[16]) {
    if (rec[0] != 0x00U) {
        out[0] = '\0';
        return 0;
    }
    uint32_t pos = 0U;
    for (int i = 7; i >= 1; i--) {
        uint8_t b = rec[i];
        uint8_t hi = (uint8_t)(b >> 4);
        uint8_t lo = (uint8_t)(b & 0x0FU);
        if (hi > 9U || lo > 9U) {
            out[0] = '\0';
            return 0;
        }
        out[pos++] = (char)('0' + hi);
        out[pos++] = (char)('0' + lo);
    }
    out[14] = luhn_digit14(out);
    out[15] = '\0';
    return 1;
}

static int decode_sn_xor92(const uint8_t raw[ONENAND_SN_LEN], char out[16]) {
    for (uint32_t i = 0U; i < ONENAND_SN_LEN; i++) {
        uint8_t ch = (uint8_t)(raw[i] ^ ONENAND_SN_XOR_KEY);
        if (ch < 0x21U || ch > 0x7EU) {
            out[0] = '\0';
            return 0;
        }
        out[i] = (char)ch;
    }
    out[ONENAND_SN_LEN] = '\0';
    return 1;
}
#endif

int onenand_ro_read_device_model(char *out, uint32_t cap) {
    if (out == NULL || cap < 2U) {
        return ONENAND_RO_INVAL;
    }
    out[0] = '\0';
    int rc = read_page_hw(ONENAND_FACTORY_TAG_BLOCK, ONENAND_FACTORY_TAG_PAGE,
                          s_ro_pg_buf);
    if (rc != ONENAND_RO_OK) {
        return rc;
    }
    uint32_t magic = (uint32_t)s_ro_pg_buf[0] |
                     ((uint32_t)s_ro_pg_buf[1] << 8) |
                     ((uint32_t)s_ro_pg_buf[2] << 16) |
                     ((uint32_t)s_ro_pg_buf[3] << 24);
    if (magic != ONENAND_FACTORY_TAG_MAGIC) {
        return ONENAND_RO_IO;
    }
    copy_ascii_field(&s_ro_pg_buf[0x004U], 20U, out, cap);
    if (out[0] == '\0' || out[1] == '\0') {
        out[0] = '\0';
        return ONENAND_RO_IO;
    }
    return ONENAND_RO_OK;
}

int onenand_ro_read_device_info(struct onenand_device_info *out) {
    if (out == NULL) {
        return ONENAND_RO_INVAL;
    }
    memset(out, 0, sizeof(*out));
#ifdef CATFISHOS_HOST_TEST
    return ONENAND_RO_IO;
#else
    uint16_t manuf = rd16(ONENAND_REG_MANUF_ID);
    uint16_t dev = rd16(ONENAND_REG_DEV_ID);
    if (manuf != 0xFFFFU && manuf != 0x0000U && dev != 0x0000U) {
        out->has_onenand_ids = 1U;
        out->onenand_manuf_id = manuf;
        out->onenand_dev_id = dev;
    }

    if (read_page_hw(ONENAND_FACTORY_TAG_BLOCK, ONENAND_FACTORY_TAG_PAGE,
                     s_ro_pg_buf) == ONENAND_RO_OK) {
        uint32_t magic = (uint32_t)s_ro_pg_buf[0] |
                         ((uint32_t)s_ro_pg_buf[1] << 8) |
                         ((uint32_t)s_ro_pg_buf[2] << 16) |
                         ((uint32_t)s_ro_pg_buf[3] << 24);
        if (magic == ONENAND_FACTORY_TAG_MAGIC) {
            out->has_factory_tag = 1U;
            copy_ascii_field(&s_ro_pg_buf[0x004U], 20U, out->model, sizeof(out->model));
            copy_ascii_field(&s_ro_pg_buf[0x040U], 8U, out->csc, sizeof(out->csc));
            copy_ascii_field(&s_ro_pg_buf[0x048U], 12U, out->mfg_date, sizeof(out->mfg_date));
            copy_ascii_field(&s_ro_pg_buf[0x06EU], 20U, out->stock_fw, sizeof(out->stock_fw));
            copy_ascii_field(&s_ro_pg_buf[0x096U], 20U, out->flash_serial, sizeof(out->flash_serial));
            copy_ascii_field(&s_ro_pg_buf[0x0AAU], 24U, out->nand_part, sizeof(out->nand_part));
            copy_ascii_field(&s_ro_pg_buf[0x0D2U], 16U, out->board_rev, sizeof(out->board_rev));
        }
    }

    if (read_page_hw(ONENAND_STATIC_EEP_BLK992, ONENAND_STATIC_EEP_PG_ID,
                     s_ro_pg_buf) == ONENAND_RO_OK) {
        int any = 0;
        any |= decode_sn_xor92(&s_ro_pg_buf[ONENAND_SN_OFFSET], out->serial_no);
        any |= decode_imei_record(&s_ro_pg_buf[ONENAND_IMEI1_OFFSET], out->imei1);
        any |= decode_imei_record(&s_ro_pg_buf[ONENAND_IMEI2_OFFSET], out->imei2);
        if (any) {
            out->has_static_eep = 1U;
        }
    }

    if (read_page_hw(ONENAND_STATIC_EEP_BLK992, ONENAND_STATIC_EEP_PG_PC,
                     s_ro_pg_buf) == ONENAND_RO_OK) {
        copy_ascii_field(&s_ro_pg_buf[0x000U], 24U, out->product_code, sizeof(out->product_code));
        if (out->product_code[0] != '\0') {
            out->has_product_code = 1U;
        }
    }

    /* Read 12-byte baseband hardware ID from SCU registers (+0x6C..+0x77). */
    static const char k_hex[] = "0123456789ABCDEF";
    uint32_t non_zero = 0U;
    for (uint32_t i = 0U; i < SCU_BASEBAND_HWID_LEN; i++) {
        uint8_t b = rd8(SCU_BASEBAND_HWID_ADDR + i);
        non_zero |= b;
        out->bb_hwid[i * 2U] = k_hex[b >> 4];
        out->bb_hwid[i * 2U + 1U] = k_hex[b & 0x0FU];
    }
    out->bb_hwid[SCU_BASEBAND_HWID_LEN * 2U] = '\0';
    if (non_zero != 0U) {
        out->has_bb_hwid = 1U;
    }

    return (out->has_factory_tag || out->has_static_eep ||
            out->has_product_code || out->has_onenand_ids) ? ONENAND_RO_OK : ONENAND_RO_IO;
#endif
}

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
