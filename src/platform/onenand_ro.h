/*
 * onenand_ro.h - Strictly read-only OneNAND helper.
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

/* Dynamically read-only device identity & hardware metadata (never hardcoded). */
struct onenand_device_info {
    uint8_t  has_factory_tag;
    uint8_t  has_static_eep;
    uint8_t  has_product_code;
    uint8_t  has_onenand_ids;
    uint8_t  has_bb_hwid;
    uint16_t onenand_manuf_id;
    uint16_t onenand_dev_id;
    char     model[24];
    char     csc[12];
    char     mfg_date[16];
    char     stock_fw[24];
    char     flash_serial[24];
    char     nand_part[28];
    char     board_rev[20];
    char     product_code[28];
    char     serial_no[16];
    char     imei1[16];
    char     imei2[16];
    char     bb_hwid[28];
};

/* Read factory model tag from OneNAND block 1023 page 5 (+0x004, no IMEI/SN). */
int onenand_ro_read_device_model(char *out, uint32_t cap);

/* Strictly read-only read & decode of all device identity fields (blocks 992, 1023, SCU). */
int onenand_ro_read_device_info(struct onenand_device_info *out);

#endif /* CATFISHOS_ONENAND_RO_H */
