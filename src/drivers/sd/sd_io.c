/*
 * sd_io.c - SDHCI block read/write transfer routines (SDMA and PIO).
 */
#include "sd_priv.h"

static void sd_copy_bytes(uint8_t *dst, const uint8_t *src, uint32_t n) {
    if ((((uintptr_t)dst | (uintptr_t)src | n) & 3U) == 0U) {
        uint32_t *d = (uint32_t *)(void *)dst;
        const uint32_t *s = (const uint32_t *)(const void *)src;
        for (uint32_t i = 0U; i < (n >> 2); i++) {
            d[i] = s[i];
        }
        return;
    }
    for (uint32_t i = 0U; i < n; i++) {
        dst[i] = src[i];
    }
}

static uint16_t sd_xfer_flags(uint32_t count, int is_read, int use_dma) {
    uint16_t xfer = 0U;
    if (use_dma) {
        xfer |= SDHCI_TRNS_DMA;
    }
    if (is_read) {
        xfer |= SDHCI_TRNS_READ;
    }
    if (count > 1U) {
        xfer |= SDHCI_TRNS_MULTI | SDHCI_TRNS_BLK_CNT_EN;
        if (sd_priv_info.acmd12_mode) {
            xfer |= SDHCI_TRNS_ACMD12;
        }
    }
    return xfer;
}

static int sd_xfer_chunk_dma(uint32_t lba, uint32_t count, void *buf,
                             int is_read, int zero_copy) {
    uint32_t bytes = count * SD_BLOCK_SIZE;
    uint8_t *dma_ptr = zero_copy ? (uint8_t *)buf : sd_priv_dma_buf;
    if (is_read) {
        dcache_inval_range(dma_ptr, bytes);
    } else {
        if (!zero_copy) {
            sd_copy_bytes(sd_priv_dma_buf, (const uint8_t *)buf, bytes);
        }
        dcache_clean_range(dma_ptr, bytes);
    }
    sd_wr32(SDHCI_DMA_ADDR, (uint32_t)(uintptr_t)dma_ptr);

    uint32_t addr = sd_priv_info.is_sdhc ? lba : (lba * SD_BLOCK_SIZE);
    uint8_t cmd = is_read
                      ? ((count > 1U) ? SD_CMD_READ_MULTI : SD_CMD_READ_SINGLE)
                      : ((count > 1U) ? SD_CMD_WRITE_MULTI : SD_CMD_WRITE_SINGLE);
    int rc = sd_exec_cmd(cmd, addr, SD_RESP_R1, 1,
                         sd_xfer_flags(count, is_read, 1), (uint16_t)count, NULL);
    if (rc != SD_OK) {
        return rc;
    }

    rc = sd_priv_wait_dma_end(bytes);
    if (rc != SD_OK) {
        (void)sd_priv_reset_mask(SDHCI_RESET_DAT);
    }
    if (count > 1U && (!sd_priv_info.acmd12_mode || rc != SD_OK)) {
        int sr = sd_exec_cmd(SD_CMD_STOP_TRANS, 0U, SD_RESP_R1B, 0, 0U, 0U, NULL);
        if (sr != SD_OK) {
            (void)sd_priv_reset_mask(SDHCI_RESET_DAT);
        }
        if (rc == SD_OK) {
            rc = sr;
        }
    }
    if (rc != SD_OK) {
        return rc;
    }
    if (is_read) {
        dcache_inval_range(dma_ptr, bytes);
        if (!zero_copy) {
            sd_copy_bytes((uint8_t *)buf, sd_priv_dma_buf, bytes);
        }
        sd_priv_stats.rd_blocks += count;
    } else {
        sd_priv_stats.wr_blocks += count;
    }
    sd_priv_stats.dma_xfers++;
    return SD_OK;
}

static int sd_read_chunk_pio(uint32_t lba, uint32_t count, uint8_t *dst) {
    uint32_t addr = sd_priv_info.is_sdhc ? lba : (lba * SD_BLOCK_SIZE);
    uint8_t cmd = (count > 1U) ? SD_CMD_READ_MULTI : SD_CMD_READ_SINGLE;
    int rc = sd_exec_cmd(cmd, addr, SD_RESP_R1, 1,
                         sd_xfer_flags(count, 1, 0), (uint16_t)count, NULL);
    if (rc != SD_OK) {
        return rc;
    }

    for (uint32_t b = 0U; b < count; b++) {
        rc = sd_priv_pio_wait_flag(SDHCI_INT_DATA_AVAIL, SDHCI_DATA_AVAILABLE);
        if (rc != SD_OK) {
            (void)sd_priv_reset_mask(SDHCI_RESET_DAT);
            if (count > 1U) {
                (void)sd_exec_cmd(SD_CMD_STOP_TRANS, 0U, SD_RESP_R1B, 0, 0U, 0U, NULL);
            }
            return rc;
        }
        for (uint32_t w = 0U; w < SD_BLOCK_SIZE / 4U; w++) {
            uint32_t word = sd_rd32(SDHCI_BUFFER);
            put_le32_u(dst, word);
            dst += 4U;
        }
    }

    rc = sd_priv_wait_data_end();
    if (rc != SD_OK) {
        (void)sd_priv_reset_mask(SDHCI_RESET_DAT);
    }
    if (count > 1U && (!sd_priv_info.acmd12_mode || rc != SD_OK)) {
        int sr = sd_exec_cmd(SD_CMD_STOP_TRANS, 0U, SD_RESP_R1B, 0, 0U, 0U, NULL);
        if (sr != SD_OK) {
            (void)sd_priv_reset_mask(SDHCI_RESET_DAT);
        }
        if (rc == SD_OK) {
            rc = sr;
        }
    }
    if (rc == SD_OK) {
        sd_priv_stats.pio_xfers++;
        sd_priv_stats.rd_blocks += count;
    }
    return rc;
}

static int sd_check_lba_range(uint32_t lba, uint32_t count) {
    if (count == 0U || lba > 0xFFFFFFFFU - count) {
        return SD_ERR_ARG;
    }
    if (sd_priv_info.block_count > 0U &&
        (lba > sd_priv_info.block_count || count > sd_priv_info.block_count - lba)) {
        return SD_ERR_ARG;
    }
    if (!sd_priv_info.is_sdhc && (lba >= 0x800000U || count > 0x800000U - lba)) {
        return SD_ERR_ARG;
    }
    return SD_OK;
}

static int sd_buf_is_dma_sdram(const void *ptr, uint32_t bytes) {
#ifdef CATFISHOS_HOST_TEST
    (void)ptr;
    (void)bytes;
    return 1;
#else
    uintptr_t a = (uintptr_t)ptr;
    if (a < 0x60000000U || bytes > 0x04000000U || a > 0x64000000U - bytes) {
        return 0;
    }
    return 1;
#endif
}

int sd_read_blocks(uint32_t lba, uint32_t count, void *buf) {
    if (!sd_priv_info.initialized) {
        return SD_ERR_STATE;
    }
    if (buf == NULL || sd_check_lba_range(lba, count) != SD_OK) {
        return SD_ERR_ARG;
    }
    uint8_t *dst = (uint8_t *)buf;
    int use_dma = (sd_priv_info.dma_mode && sd_priv_dma_cap);
    uint32_t total_bytes = (count <= (0x04000000U / SD_BLOCK_SIZE))
                               ? (count * SD_BLOCK_SIZE)
                               : 0xFFFFFFFFU;
    int zero_copy = use_dma && (((uintptr_t)dst & 31U) == 0U) &&
                    sd_buf_is_dma_sdram(dst, total_bytes);
    uint32_t max_chunk = (use_dma && !zero_copy) ? SD_DMA_CHUNK_BLOCKS : 0xFFFFU;
    while (count > 0U) {
        uint32_t chunk = (count > max_chunk) ? max_chunk : count;
        int rc = use_dma
                     ? sd_xfer_chunk_dma(lba, chunk, dst, 1, zero_copy)
                     : sd_read_chunk_pio(lba, chunk, dst);
        if (rc != SD_OK) {
            return rc;
        }
        lba += chunk;
        dst += chunk * SD_BLOCK_SIZE;
        count -= chunk;
    }
    return SD_OK;
}

static int sd_write_chunk_pio(uint32_t lba, uint32_t count, const uint8_t *src) {
    uint32_t addr = sd_priv_info.is_sdhc ? lba : (lba * SD_BLOCK_SIZE);
    uint8_t cmd = (count > 1U) ? SD_CMD_WRITE_MULTI : SD_CMD_WRITE_SINGLE;
    int rc = sd_exec_cmd(cmd, addr, SD_RESP_R1, 1,
                         sd_xfer_flags(count, 0, 0), (uint16_t)count, NULL);
    if (rc != SD_OK) {
        return rc;
    }

    for (uint32_t b = 0U; b < count; b++) {
        rc = sd_priv_pio_wait_flag(SDHCI_INT_SPACE_AVAIL, SDHCI_SPACE_AVAILABLE);
        if (rc != SD_OK) {
            (void)sd_priv_reset_mask(SDHCI_RESET_DAT);
            if (count > 1U) {
                (void)sd_exec_cmd(SD_CMD_STOP_TRANS, 0U, SD_RESP_R1B, 0, 0U, 0U, NULL);
            }
            return rc;
        }
        for (uint32_t w = 0U; w < SD_BLOCK_SIZE / 4U; w++) {
            sd_wr32(SDHCI_BUFFER, get_le32_u(src));
            src += 4U;
        }
    }

    rc = sd_priv_wait_data_end();
    if (rc != SD_OK) {
        (void)sd_priv_reset_mask(SDHCI_RESET_DAT);
    }
    if (count > 1U && (!sd_priv_info.acmd12_mode || rc != SD_OK)) {
        int sr = sd_exec_cmd(SD_CMD_STOP_TRANS, 0U, SD_RESP_R1B, 0, 0U, 0U, NULL);
        if (sr != SD_OK) {
            (void)sd_priv_reset_mask(SDHCI_RESET_DAT);
        }
        if (rc == SD_OK) {
            rc = sr;
        }
    }
    if (rc == SD_OK) {
        sd_priv_stats.pio_xfers++;
        sd_priv_stats.wr_blocks += count;
    }
    return rc;
}

int sd_write_blocks(uint32_t lba, uint32_t count, const void *buf) {
    if (!sd_priv_info.initialized) {
        return SD_ERR_STATE;
    }
    if (buf == NULL || sd_check_lba_range(lba, count) != SD_OK) {
        return SD_ERR_ARG;
    }
    const uint8_t *src = (const uint8_t *)buf;
    int use_dma = (sd_priv_info.dma_mode && sd_priv_dma_cap);
    uint32_t total_bytes = (count <= (0x04000000U / SD_BLOCK_SIZE))
                               ? (count * SD_BLOCK_SIZE)
                               : 0xFFFFFFFFU;
    int zero_copy = use_dma && (((uintptr_t)src & 31U) == 0U) &&
                    sd_buf_is_dma_sdram(src, total_bytes);
    uint32_t max_chunk = (use_dma && !zero_copy) ? SD_DMA_CHUNK_BLOCKS : 0xFFFFU;
    while (count > 0U) {
        uint32_t chunk = (count > max_chunk) ? max_chunk : count;
        int rc = use_dma
                     ? sd_xfer_chunk_dma(lba, chunk, (void *)(uintptr_t)src, 0, zero_copy)
                     : sd_write_chunk_pio(lba, chunk, src);
        if (rc != SD_OK) {
            return rc;
        }
        lba += chunk;
        src += chunk * SD_BLOCK_SIZE;
        count -= chunk;
    }
    return SD_OK;
}

