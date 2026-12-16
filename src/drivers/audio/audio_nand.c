/*
 * audio_nand.c - Strictly read-only OneNAND loader for PMB8815 TeakLite DSP v3.
 *
 * Security / flash-safety invariants (AGENTS.md s5):
 *   - Strictly read-only: only ONENAND_CMD_READ_PAGE (0x0000) is ever issued.
 *   - Zero program, erase, unlock, or OTP commands exist in this module.
 *   - Hard guard rejects any block >= 978 (DYN_EEP / STATIC_EEP / BBM) and
 *     bounds all searches to part_3 stock CODE blocks 10..60.
 */

#include "audio_priv.h"

#include <string.h>

#ifndef CATFISHOS_HOST_TEST
#include "mmio.h"
#endif

#define ONENAND_BASE              0x40000000U
#define ONENAND_PAGE_SIZE         2048U
#define ONENAND_PAGES_PER_BLOCK   64U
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

#ifdef CATFISHOS_HOST_TEST
static audio_host_nand_read_t s_host_nand_reader = NULL;

void audio_host_set_nand_reader(audio_host_nand_read_t fn) {
    s_host_nand_reader = fn;
}
#endif

static inline uint16_t nand_rd16(uint32_t addr) {
#ifdef CATFISHOS_HOST_TEST
    return audio_mmio_rd16(addr);
#else
    return rd16(addr);
#endif
}

static inline void nand_wr16(uint32_t addr, uint16_t val) {
#ifdef CATFISHOS_HOST_TEST
    audio_mmio_wr16(addr, val);
#else
    wr16(addr, val);
#endif
}

static inline uint16_t rd_le16(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static int nand_read_page(uint32_t block, uint32_t page, uint8_t out[ONENAND_PAGE_SIZE]) {
    if (out == NULL || block >= AUDIO_NAND_GUARD_BLOCK || page >= ONENAND_PAGES_PER_BLOCK) {
        return AUDIO_ERR_INVAL;
    }

#ifdef CATFISHOS_HOST_TEST
    if (s_host_nand_reader != NULL) {
        return s_host_nand_reader(block, page, out);
    }
    return AUDIO_ERR_NAND;
#else
    uint16_t manuf = nand_rd16(ONENAND_REG_MANUF_ID);
    uint16_t dev = nand_rd16(ONENAND_REG_DEV_ID);
    if (manuf == 0xFFFFU || manuf == 0x0000U || dev == 0x0000U) {
        return AUDIO_ERR_NAND;
    }

    nand_wr16(ONENAND_REG_START_ADDR2, 0x0000U);
    nand_wr16(ONENAND_REG_START_ADDR1, (uint16_t)(block & 0x3FFU));
    nand_wr16(ONENAND_REG_START_ADDR8, (uint16_t)((page & 0x3FU) << 2));
    nand_wr16(ONENAND_REG_START_BUFFER, 0x0800U);

    uint16_t cfg = nand_rd16(ONENAND_REG_SYS_CFG1);
    nand_wr16(ONENAND_REG_SYS_CFG1, (uint16_t)(cfg & ONENAND_SYS_CFG1_ECC_MASK));
    nand_wr16(ONENAND_REG_INT_STATUS, 0x0000U);
    nand_wr16(ONENAND_REG_COMMAND, ONENAND_CMD_READ_PAGE);

    uint32_t spins = ONENAND_TMO_SPINS;
    while (spins > 0U) {
        uint16_t ist = nand_rd16(ONENAND_REG_INT_STATUS);
        if ((ist & ONENAND_INT_MASTER) != 0U) {
            uint16_t cst = nand_rd16(ONENAND_REG_CTRL_STATUS);
            if ((cst & ONENAND_STAT_ONGO) == 0U) {
                if ((cst & ONENAND_STAT_ECC_ERR) != 0U) {
                    return AUDIO_ERR_NAND;
                }
                for (uint32_t i = 0U; i < ONENAND_PAGE_SIZE / 2U; i++) {
                    uint16_t w = nand_rd16(ONENAND_DATA_RAM0 + i * 2U);
                    out[i * 2U] = (uint8_t)(w & 0xFFU);
                    out[i * 2U + 1U] = (uint8_t)(w >> 8);
                }
                return AUDIO_OK;
            }
        }
        spins--;
    }
    return AUDIO_ERR_TIMEOUT;
#endif
}

static int nand_read_stream(uint32_t block, uint32_t page, uint32_t in_page_off,
                            uint8_t *dst, uint32_t len, uint32_t max_block) {
    uint8_t pg_buf[ONENAND_PAGE_SIZE];
    uint32_t copied = 0U;

    if (dst == NULL || in_page_off >= ONENAND_PAGE_SIZE || max_block >= AUDIO_NAND_GUARD_BLOCK) {
        return AUDIO_ERR_INVAL;
    }

    while (copied < len) {
        if (block > max_block) {
            return AUDIO_ERR_NAND;
        }
        int rc = nand_read_page(block, page, pg_buf);
        if (rc != AUDIO_OK) {
            return rc;
        }
        uint32_t avail = ONENAND_PAGE_SIZE - in_page_off;
        uint32_t take = len - copied;
        if (take > avail) {
            take = avail;
        }
        memcpy(dst + copied, pg_buf + in_page_off, take);
        copied += take;
        in_page_off = 0U;
        page++;
        if (page >= ONENAND_PAGES_PER_BLOCK) {
            page = 0U;
            block++;
        }
    }
    return AUDIO_OK;
}

static int match_dsp_v3_hdr(const uint8_t *p) {
    /* Verified TeakLite v3 boot header: sec0={type=0, dst=0x0006, cnt=2, w0=0x4180, w1=0x114B} */
    return rd_le16(p + 0U) == 0x0000U &&
           rd_le16(p + 2U) == 0x0006U &&
           rd_le16(p + 4U) == 0x0002U &&
           rd_le16(p + 6U) == 0x4180U &&
           rd_le16(p + 8U) == 0x114BU &&
           rd_le16(p + 10U) == 0x0000U &&
           rd_le16(p + 12U) == 0x000EU;
}

static int match_filter_tbl_hdr(const uint8_t *p) {
    /* Verified 163-halfword default acoustic filter init block at CODE 0x63476B66 */
    return rd_le16(p + 0U) == 0x0010U &&
           rd_le16(p + 2U) == 0x0002U &&
           rd_le16(p + 4U) == 0x0467U &&
           rd_le16(p + 6U) == 0x0000U &&
           rd_le16(p + 8U) == 0x0467U &&
           rd_le16(p + 10U) == 0x0B36U;
}

/* Scan blocks [blk_lo..blk_hi] across page boundaries for a byte signature. */
static int find_sig_in_range(uint32_t blk_lo, uint32_t blk_hi,
                             int (*matcher)(const uint8_t *p), uint32_t sig_bytes,
                             uint32_t *out_blk, uint32_t *out_pg, uint32_t *out_off) {
    uint8_t win[ONENAND_PAGE_SIZE + 16U];
    uint32_t overlap = 0U;

    if (sig_bytes > 16U || blk_hi >= AUDIO_NAND_GUARD_BLOCK) {
        return AUDIO_ERR_INVAL;
    }

    for (uint32_t b = blk_lo; b <= blk_hi; b++) {
        for (uint32_t p = 0U; p < ONENAND_PAGES_PER_BLOCK; p++) {
            uint8_t page_buf[ONENAND_PAGE_SIZE];
            int rc = nand_read_page(b, p, page_buf);
            if (rc != AUDIO_OK) {
                return rc;
            }
            memcpy(win + overlap, page_buf, ONENAND_PAGE_SIZE);
            uint32_t total = overlap + ONENAND_PAGE_SIZE;
            uint32_t limit = (total >= sig_bytes) ? (total - sig_bytes) : 0U;
            for (uint32_t i = 0U; i <= limit; i++) {
                if (matcher(win + i)) {
                    if (i < overlap) {
                        uint32_t prev_p = (p == 0U) ? (ONENAND_PAGES_PER_BLOCK - 1U) : (p - 1U);
                        uint32_t prev_b = (p == 0U) ? (b - 1U) : b;
                        *out_blk = prev_b;
                        *out_pg = prev_p;
                        *out_off = ONENAND_PAGE_SIZE - overlap + i;
                    } else {
                        *out_blk = b;
                        *out_pg = p;
                        *out_off = i - overlap;
                    }
                    return AUDIO_OK;
                }
            }
            overlap = sig_bytes - 1U;
            if (overlap > 0U) {
                memcpy(win, page_buf + ONENAND_PAGE_SIZE - overlap, overlap);
            }
        }
    }
    return AUDIO_ERR_NAND;
}

static int try_load_v3_at(uint32_t blk, uint32_t pg, uint32_t off,
                          uint8_t *fw_buf, uint32_t fw_cap, uint32_t *out_fw_len) {
    uint32_t read_len = (fw_cap < DSP_MAX_FW_BYTES) ? fw_cap : DSP_MAX_FW_BYTES;
    int rc = nand_read_stream(blk, pg, off, fw_buf, read_len, AUDIO_NAND_PART3_SCAN + 2U);
    if (rc != AUDIO_OK) {
        return rc;
    }
    if (!match_dsp_v3_hdr(fw_buf)) {
        return AUDIO_ERR_FORMAT;
    }
    uint32_t used = 0U;
    rc = audio_dsp_validate_image(fw_buf, read_len, NULL, NULL, &used);
    if (rc != AUDIO_OK) {
        return rc;
    }
    *out_fw_len = used;
    return AUDIO_OK;
}

int audio_nand_load_dsp_assets(uint8_t *fw_buf, uint32_t fw_cap, uint32_t *out_fw_len,
                               uint16_t *init_tbl, uint32_t init_cap, uint32_t *out_init_words) {
    if (fw_buf == NULL || out_fw_len == NULL || fw_cap < 12800U) {
        return AUDIO_ERR_INVAL;
    }
    *out_fw_len = 0U;
    if (out_init_words != NULL) {
        *out_init_words = 0U;
    }

    /* 1. Fast path for GT-S5222XXMJ1 verified location, else bounded part_3 scan */
    int rc = try_load_v3_at(AUDIO_DSP_V3_BLOCK, AUDIO_DSP_V3_PAGE, AUDIO_DSP_V3_OFFSET,
                            fw_buf, fw_cap, out_fw_len);
    if (rc != AUDIO_OK) {
        uint32_t sb = 0U, sp = 0U, so = 0U;
        rc = find_sig_in_range(AUDIO_NAND_PART3_FIRST, AUDIO_NAND_PART3_SCAN,
                               match_dsp_v3_hdr, 14U, &sb, &sp, &so);
        if (rc != AUDIO_OK) {
            return rc;
        }
        rc = try_load_v3_at(sb, sp, so, fw_buf, fw_cap, out_fw_len);
        if (rc != AUDIO_OK) {
            return rc;
        }
    }

    /* 2. Optional 163-halfword default acoustic filter init block (CODE 0x63476B66) */
    if (init_tbl != NULL && init_cap >= DSP_FILTER_TBL_WORDS && out_init_words != NULL) {
        uint8_t raw[DSP_FILTER_TBL_WORDS * 2U];
        if (nand_read_stream(AUDIO_DSP_TBL_BLOCK, AUDIO_DSP_TBL_PAGE, AUDIO_DSP_TBL_OFFSET,
                             raw, sizeof(raw), AUDIO_NAND_PART3_SCAN) == AUDIO_OK &&
            match_filter_tbl_hdr(raw)) {
            for (uint32_t i = 0U; i < DSP_FILTER_TBL_WORDS; i++) {
                init_tbl[i] = rd_le16(raw + i * 2U);
            }
            *out_init_words = DSP_FILTER_TBL_WORDS;
        } else {
            uint32_t tb = 0U, tp = 0U, to = 0U;
            if (find_sig_in_range(26U, 36U, match_filter_tbl_hdr, 12U, &tb, &tp, &to) == AUDIO_OK &&
                nand_read_stream(tb, tp, to, raw, sizeof(raw), AUDIO_NAND_PART3_SCAN) == AUDIO_OK) {
                for (uint32_t i = 0U; i < DSP_FILTER_TBL_WORDS; i++) {
                    init_tbl[i] = rd_le16(raw + i * 2U);
                }
                *out_init_words = DSP_FILTER_TBL_WORDS;
            }
        }
    }

    return AUDIO_OK;
}
