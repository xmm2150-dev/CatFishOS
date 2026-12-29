/*
 * sd_priv.h - Internal declarations shared between sd.c and sd_io.c.
 */
#ifndef CATFISHOS_SD_PRIV_H
#define CATFISHOS_SD_PRIV_H

#include "sd.h"
#include "arch_irq.h"
#include "delay.h"
#include "mmio.h"
#include <stddef.h>
#include <stdint.h>

#define SDHCI_DMA_ADDR        0x00U
#define SDHCI_BLK_SIZE        0x04U
#define SDHCI_BLK_COUNT       0x06U
#define SDHCI_ARGUMENT        0x08U
#define SDHCI_XFER_MODE       0x0CU
#define SDHCI_COMMAND         0x0EU
#define SDHCI_RESPONSE0       0x10U
#define SDHCI_BUFFER          0x20U
#define SDHCI_PRESENT_STATE   0x24U
#define SDHCI_HOST_CONTROL    0x28U
#define SDHCI_POWER_CONTROL   0x29U
#define SDHCI_CLOCK_CONTROL   0x2CU
#define SDHCI_TIMEOUT_CONTROL 0x2EU
#define SDHCI_SW_RESET        0x2FU
#define SDHCI_INT_STATUS      0x30U
#define SDHCI_INT_ENABLE      0x34U
#define SDHCI_SIGNAL_ENABLE   0x38U
#define SDHCI_CAPABILITIES    0x40U
#define SDHCI_CAPABILITIES_1  0x44U
#define SDHCI_SLOT_INT_STAT   0xFCU
#define SDHCI_HOST_VERSION    0xFEU

#define SDHCI_CMD_INHIBIT     (1U << 0)
#define SDHCI_DAT_INHIBIT     (1U << 1)
#define SDHCI_SPACE_AVAILABLE (1U << 10)
#define SDHCI_DATA_AVAILABLE  (1U << 11)
#define SDHCI_CARD_PRESENT    (1U << 16)
#define SDHCI_CARD_STABLE     (1U << 17)

#define SDHCI_RESET_ALL       0x01U
#define SDHCI_RESET_CMD       0x02U
#define SDHCI_RESET_DAT       0x04U

#define SDHCI_TRNS_DMA        (1U << 0)
#define SDHCI_TRNS_BLK_CNT_EN (1U << 1)
#define SDHCI_TRNS_ACMD12     (1U << 2)
#define SDHCI_TRNS_READ       (1U << 4)
#define SDHCI_TRNS_MULTI      (1U << 5)

#define SDHCI_INT_RESPONSE    (1U << 0)
#define SDHCI_INT_DATA_END    (1U << 1)
#define SDHCI_INT_DMA_INT     (1U << 3)
#define SDHCI_INT_SPACE_AVAIL (1U << 4)
#define SDHCI_INT_DATA_AVAIL  (1U << 5)
#define SDHCI_INT_ERROR       (1U << 15)
#define SDHCI_INT_ERR_MASK    0xFFFF8000U
#define SDHCI_INT_ERR_SIG_MASK 0xFFFF0000U
#define SDHCI_R1_ERR_MASK     0xFFF98008U

#define SD_DMA_CHUNK_BLOCKS   8U
#define SD_DMA_BUF_BYTES      (SD_DMA_CHUNK_BLOCKS * SD_BLOCK_SIZE)
#define SD_CMD_TIMEOUT_MS     200U
#define SD_DATA_TIMEOUT_MS    500U
#define SD_SPIN_DATA          500000U

#define SD_CMD_STOP_TRANS     12U
#define SD_CMD_SEND_STATUS    13U
#define SD_CMD_READ_SINGLE    17U
#define SD_CMD_READ_MULTI     18U
#define SD_CMD_WRITE_SINGLE   24U
#define SD_CMD_WRITE_MULTI    25U

extern struct sd_info  sd_priv_info;
extern struct sd_stats sd_priv_stats;
extern uint8_t         sd_priv_dma_cap;
extern uint8_t         sd_priv_dma_buf[SD_DMA_BUF_BYTES];

static inline uint32_t sd_rd32(uint32_t off) {
    return rd32(SDMMC_BASE + off);
}

static inline void sd_wr32(uint32_t off, uint32_t val) {
    wr32(SDMMC_BASE + off, val);
}

static inline uint32_t get_le32_u(const uint8_t *p) {
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static inline void put_le32_u(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
    p[2] = (uint8_t)((v >> 16) & 0xFFU);
    p[3] = (uint8_t)((v >> 24) & 0xFFU);
}

int sd_priv_reset_mask(uint8_t mask);
int sd_priv_exec_cmd_bsz(uint8_t cmd_idx, uint32_t arg, uint8_t resp_type,
                         int has_data, uint16_t xfer_mode, uint16_t block_size,
                         uint16_t nblocks, uint32_t resp_out[4]);
static inline int sd_exec_cmd(uint8_t cmd_idx, uint32_t arg, uint8_t resp_type,
                              int has_data, uint16_t xfer_mode,
                              uint16_t nblocks, uint32_t resp_out[4]) {
    return sd_priv_exec_cmd_bsz(cmd_idx, arg, resp_type, has_data, xfer_mode,
                                SD_BLOCK_SIZE, nblocks, resp_out);
}
int sd_priv_pio_wait_flag(uint32_t int_flag, uint32_t pstate_flag);
int sd_priv_wait_data_end(void);
int sd_priv_wait_dma_end(uint32_t bytes);

#endif
