/*
 * sd.c - Standard SDHCI host controller driver (SDMMC1 @ 0xE1400000, ICU 96).
 *
 * Supports PIO and SDMA (32-byte aligned bounce buffer with D-cache clean /
 * invalidate) and optional ICU 96 IRQ-driven waits with polling fallback.
 * Follows CatFishOS driver isolation: no kernel, UI, or net headers, no
 * floating point, and no 64-bit division.
 */
#include "sd.h"

#include "arch_irq.h"
#include "delay.h"
#include "mmio.h"

#include <stddef.h>
#include <stdint.h>

/* Standard SDHCI register offsets from SDMMC_BASE (0xE1400000). */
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

/* PRESENT_STATE bits */
#define SDHCI_CMD_INHIBIT     (1U << 0)
#define SDHCI_DAT_INHIBIT     (1U << 1)
#define SDHCI_SPACE_AVAILABLE (1U << 10)
#define SDHCI_DATA_AVAILABLE  (1U << 11)
#define SDHCI_CARD_PRESENT    (1U << 16)
#define SDHCI_CARD_STABLE     (1U << 17)

/* HOST_CONTROL / POWER_CONTROL bits */
#define SDHCI_CTRL_4BITBUS    (1U << 1)
#define SDHCI_CTRL_HISPD      (1U << 2)
#define SDHCI_CTRL_DMA_MASK   0x18U
#define SDHCI_POWER_ON        0x01U
#define SDHCI_POWER_300       0x0CU
#define SDHCI_POWER_330       0x0EU

/* CLOCK_CONTROL bits */
#define SDHCI_CLK_INT_EN      (1U << 0)
#define SDHCI_CLK_INT_STABLE  (1U << 1)
#define SDHCI_CLK_SD_EN       (1U << 2)
#define SDHCI_CLK_DIV_SHIFT   8U
#define SDHCI_CLK_DIV_HI_SH   6U

/* SW_RESET bits */
#define SDHCI_RESET_ALL       0x01U
#define SDHCI_RESET_CMD       0x02U
#define SDHCI_RESET_DAT       0x04U

/* XFER_MODE bits */
#define SDHCI_TRNS_DMA        (1U << 0)
#define SDHCI_TRNS_BLK_CNT_EN (1U << 1)
#define SDHCI_TRNS_ACMD12     (1U << 2)
#define SDHCI_TRNS_READ       (1U << 4)
#define SDHCI_TRNS_MULTI      (1U << 5)

/* BLK_SIZE[14:12]: SDMA buffer boundary (0x7 = 512 KiB). */
#define SDHCI_BLK_SDMA_512K   (7U << 12)

/* COMMAND bits */
#define SDHCI_CMD_RESP_NONE   0x00U
#define SDHCI_CMD_RESP_LONG   0x01U
#define SDHCI_CMD_RESP_SHORT  0x02U
#define SDHCI_CMD_RESP_BUSY   0x03U
#define SDHCI_CMD_CRC         0x08U
#define SDHCI_CMD_INDEX       0x10U
#define SDHCI_CMD_DATA        0x20U

/* INT_STATUS bits */
#define SDHCI_INT_RESPONSE    (1U << 0)
#define SDHCI_INT_DATA_END    (1U << 1)
#define SDHCI_INT_DMA_INT     (1U << 3)
#define SDHCI_INT_SPACE_AVAIL (1U << 4)
#define SDHCI_INT_DATA_AVAIL  (1U << 5)
#define SDHCI_INT_ERROR       (1U << 15)
#define SDHCI_INT_TIMEOUT     (1U << 16)
#define SDHCI_INT_CRC         (1U << 17)
#define SDHCI_INT_END_BIT     (1U << 18)
#define SDHCI_INT_INDEX       (1U << 19)
#define SDHCI_INT_DATA_TMO    (1U << 20)
#define SDHCI_INT_DATA_CRC    (1U << 21)
#define SDHCI_INT_DATA_ENDBIT (1U << 22)
#define SDHCI_INT_ERR_MASK    0xFFFF8000U
#define SDHCI_INT_ENABLE_PIO  0x177F00FFU
#define SDHCI_INT_ENABLE_DMA  0x177F00FFU

/* CAPABILITIES bits */
#define SDHCI_CAP_HISPD       (1U << 21)
#define SDHCI_CAP_SDMA        (1U << 22)

#define SD_DMA_CHUNK_BLOCKS   8U
#define SD_DMA_BUF_BYTES      (SD_DMA_CHUNK_BLOCKS * SD_BLOCK_SIZE)
#define SD_CMD_TIMEOUT_MS     200U
#define SD_DATA_TIMEOUT_MS    500U
#define SD_HS_MAX_HZ          50000000U
#define SD_DS_MAX_HZ          24000000U

/* CAPABILITIES fields */
#define SDHCI_CAP_CLK_SHIFT   8U
#define SDHCI_CAP_CLK_MASK    0x3FU
#define SDHCI_CAP_CLK_V3_MASK 0xFFU

/* SD commands */
#define SD_CMD_GO_IDLE        0U
#define SD_CMD_ALL_SEND_CID   2U
#define SD_CMD_SEND_REL_ADDR  3U
#define SD_CMD_SWITCH_FUNC    6U
#define SD_CMD_SELECT_CARD    7U
#define SD_CMD_SEND_IF_COND   8U
#define SD_CMD_SEND_CSD       9U
#define SD_CMD_STOP_TRANS     12U
#define SD_CMD_SET_BLOCKLEN   16U
#define SD_CMD_READ_SINGLE    17U
#define SD_CMD_READ_MULTI     18U
#define SD_CMD_WRITE_SINGLE   24U
#define SD_CMD_WRITE_MULTI    25U
#define SD_CMD_APP_CMD        55U
#define SD_ACMD_SET_BUS_WIDTH 6U
#define SD_ACMD_SEND_OP_COND  41U

#define SD_OCR_HCS            (1U << 30)
#define SD_OCR_BUSY           (1U << 31)
#define SD_OCR_32_33_34       0x00FF8000U

#define SD_SPIN_RESET         100000U
#define SD_SPIN_CLK           100000U
#define SD_SPIN_CMD           200000U
#define SD_SPIN_DATA          500000U
#define SD_ACMD41_RETRIES     1000U

/* Stock SCU/PMU offsets inspected by sd_probe() */
#define SD_SCU_10B8           (SCU_BASE + 0x10B8U)
#define SD_SCU_10BC           (SCU_BASE + 0x10BCU)
#define SD_SCU_10C0           (SCU_BASE + 0x10C0U)
#define SD_SCU_10C4           (SCU_BASE + 0x10C4U)
#define SD_SCU_20A8           (SCU_BASE + 0x20A8U)
#define SD_PMU_AFE_220        (PMU_AFE_BASE + 0x220U)
/* Stock sub_401CFAC4 -> pmu_afe_ctrl(9, 12, on) -> sub_4009F6BC/sub_4009F5F4:
 *   bits [15:14] = 0b11 (0xC000, volt index 11 from 12)
 *   bits [17:16] = 0b11 (0x30000, mode 2 = ON) or 0b00 (OFF).
 */
#define SD_AFE_VMMC_MASK      0x0003C000U
#define SD_AFE_VMMC_ON        0x0003C000U

static struct sd_info s_sd;
static struct sd_stats s_stats;
static uint32_t s_saved_pcl_11_16[6];
static uint32_t s_saved_pcl_63;
static uint8_t  s_pcl_saved;
static uint8_t  s_dma_cap;
static sd_irq_wait_fn_t s_irq_wait;
static volatile uint32_t s_irq_status;
static uint8_t  s_dma_buf[SD_DMA_BUF_BYTES] __attribute__((aligned(32)));

static inline uint32_t sd_rd32(uint32_t off) {
    return rd32(SDMMC_BASE + off);
}

static inline void sd_wr32(uint32_t off, uint32_t val) {
    wr32(SDMMC_BASE + off, val);
}

static inline uint16_t sd_rd16(uint32_t off) {
    uint32_t w = rd32(SDMMC_BASE + (off & ~3U));
    return (uint16_t)((w >> ((off & 2U) * 8U)) & 0xFFFFU);
}

static inline void sd_wr16(uint32_t off, uint16_t val) {
    uint32_t addr = SDMMC_BASE + (off & ~3U);
    uint32_t sh = (off & 2U) * 8U;
    uint32_t w = rd32(addr);
    w = (w & ~(0xFFFFU << sh)) | ((uint32_t)val << sh);
    wr32(addr, w);
}

static inline uint8_t sd_rd8(uint32_t off) {
    uint32_t w = rd32(SDMMC_BASE + (off & ~3U));
    return (uint8_t)((w >> ((off & 3U) * 8U)) & 0xFFU);
}

static inline void sd_wr8(uint32_t off, uint8_t val) {
    uint32_t addr = SDMMC_BASE + (off & ~3U);
    uint32_t sh = (off & 3U) * 8U;
    uint32_t w = rd32(addr);
    w = (w & ~(0xFFU << sh)) | ((uint32_t)val << sh);
    wr32(addr, w);
}

static void sd_zero(void *dst, size_t n) {
    uint8_t *p = (uint8_t *)dst;
    for (size_t i = 0U; i < n; i++) {
        p[i] = 0U;
    }
}

static uint32_t get_le32_u(const uint8_t *p) {
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static void put_le32_u(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
    p[2] = (uint8_t)((v >> 16) & 0xFFU);
    p[3] = (uint8_t)((v >> 24) & 0xFFU);
}

static int sd_reset_mask(uint8_t mask) {
    sd_wr8(SDHCI_SW_RESET, mask);
    for (uint32_t i = 0U; i < SD_SPIN_RESET; i++) {
        if ((sd_rd8(SDHCI_SW_RESET) & mask) == 0U) {
            return SD_OK;
        }
        platform_udelay(1U);
    }
    return SD_ERR_RESET;
}

static uint32_t sd_detect_base_clk(void) {
    uint32_t cap = sd_rd32(SDHCI_CAPABILITIES);
    uint8_t ver = (uint8_t)(sd_rd16(SDHCI_HOST_VERSION) & 0xFFU);
    uint32_t mask = (ver >= 2U) ? SDHCI_CAP_CLK_V3_MASK : SDHCI_CAP_CLK_MASK;
    uint32_t mhz = (cap >> SDHCI_CAP_CLK_SHIFT) & mask;
    if (mhz == 0U) {
        return SD_BASE_CLK_FALLBACK;
    }
    return mhz * 1000000U;
}

static uint32_t sd_parse_csd_blocks(const uint32_t csd[4]) {
    /*
     * SDHCI strips the trailing CRC7 byte from R2 responses and shifts
     * bits [127:8] down into [119:0]:
     *   csd[3] holds CSD[127:96] shifted right by 8 -> CSD[127:126] at [23:22].
     */
    uint32_t csd_ver = (csd[3] >> 22) & 0x3U;
    if (csd_ver == 1U) {
        /* CSD v2.0 (SDHC/SDXC): C_SIZE is 22 bits at CSD[69:48] -> csd[1][29:8]. */
        uint32_t c_size = (csd[1] >> 8) & 0x003FFFFFU;
        /* Total 512B blocks = (c_size + 1) * 1024 */
        if (c_size >= 0x3FFFFFU) {
            return 0xFFFFFFFFU;
        }
        return (c_size + 1U) << 10;
    }
    /* CSD v1.0 (SDSC): compute capacity without 64-bit math. */
    uint32_t read_bl_len = (csd[2] >> 8) & 0x0FU;
    uint32_t c_size = ((csd[2] & 0x3U) << 10) | ((csd[1] >> 22) & 0x3FFU);
    uint32_t c_size_mult = (csd[1] >> 7) & 0x7U;
    if (read_bl_len < 9U || read_bl_len > 11U) {
        return 0U;
    }
    uint32_t shift = (c_size_mult + 2U) + (read_bl_len - 9U);
    if (shift >= 20U) {
        return 0U;
    }
    return (c_size + 1U) << shift;
}

static uint16_t sd_encode_cmd(uint8_t cmd_idx, uint8_t resp_type, int has_data) {
    uint16_t flags = 0U;
    switch (resp_type) {
    case SD_RESP_NONE:
        flags = SDHCI_CMD_RESP_NONE;
        break;
    case SD_RESP_R2:
        flags = SDHCI_CMD_RESP_LONG | SDHCI_CMD_CRC;
        break;
    case SD_RESP_R1B:
        flags = SDHCI_CMD_RESP_BUSY | SDHCI_CMD_CRC | SDHCI_CMD_INDEX;
        break;
    case SD_RESP_R3:
        flags = SDHCI_CMD_RESP_SHORT;
        break;
    case SD_RESP_R1:
    case SD_RESP_R6:
    case SD_RESP_R7:
    default:
        flags = SDHCI_CMD_RESP_SHORT | SDHCI_CMD_CRC | SDHCI_CMD_INDEX;
        break;
    }
    if (has_data) {
        flags |= SDHCI_CMD_DATA;
    }
    return (uint16_t)(((uint16_t)cmd_idx << 8) | flags);
}

static int sd_wait_inhibit(int wait_dat) {
    uint32_t mask = SDHCI_CMD_INHIBIT | (wait_dat ? SDHCI_DAT_INHIBIT : 0U);
    for (uint32_t i = 0U; i < SD_SPIN_CMD; i++) {
        if ((sd_rd32(SDHCI_PRESENT_STATE) & mask) == 0U) {
            return SD_OK;
        }
        platform_udelay(1U);
    }
    return SD_ERR_TIMEOUT;
}

static uint32_t sd_wait_int(uint32_t wait_mask, uint32_t spin_limit,
                            uint32_t timeout_ms) {
    uint32_t want = wait_mask | SDHCI_INT_ERROR;
    if (s_sd.irq_mode && s_irq_wait != NULL) {
        uint32_t flags = irq_save();
        uint32_t stat = s_irq_status | sd_rd32(SDHCI_INT_STATUS);
        if ((stat & want) != 0U) {
            s_irq_status &= ~want;
            irq_restore(flags);
            return stat;
        }
        sd_wr32(SDHCI_SIGNAL_ENABLE, want);
        irq_restore(flags);

        s_irq_wait(&s_irq_status, want, timeout_ms);

        flags = irq_save();
        sd_wr32(SDHCI_SIGNAL_ENABLE, 0U);
        stat = s_irq_status | sd_rd32(SDHCI_INT_STATUS);
        s_irq_status &= ~want;
        irq_restore(flags);
        return stat;
    }
    for (uint32_t i = 0U; i < spin_limit; i++) {
        uint32_t stat = sd_rd32(SDHCI_INT_STATUS);
        if ((stat & want) != 0U) {
            return stat;
        }
        platform_udelay(1U);
    }
    return 0U;
}

static void sd_clear_irq_latch(uint32_t mask) {
    uint32_t flags = irq_save();
    s_irq_status &= ~mask;
    irq_restore(flags);
}

static int sd_exec_cmd_bsz(uint8_t cmd_idx, uint32_t arg, uint8_t resp_type,
                           int has_data, uint16_t xfer_mode, uint16_t blk_size,
                           uint16_t nblocks, uint32_t resp_out[4]) {
    s_stats.cmd_count++;
    s_sd.last_cmd = cmd_idx;
    s_sd.last_pstate = sd_rd32(SDHCI_PRESENT_STATE);
    int rc = sd_wait_inhibit(has_data || (resp_type == SD_RESP_R1B));
    if (rc != SD_OK) {
        s_sd.last_err = (uint32_t)rc;
        s_stats.errors++;
        return rc;
    }

    sd_clear_irq_latch(0xFFFFFFFFU);
    sd_wr32(SDHCI_INT_STATUS, 0xFFFFFFFFU);
    if (has_data) {
        uint32_t bsz = SDHCI_BLK_SDMA_512K | (uint32_t)blk_size;
        sd_wr32(SDHCI_BLK_SIZE, ((uint32_t)nblocks << 16) | bsz);
    }
    sd_wr32(SDHCI_ARGUMENT, arg);
    uint16_t cmd_reg = sd_encode_cmd(cmd_idx, resp_type, has_data);
    uint16_t xm = has_data ? xfer_mode : 0U;
#ifdef CATFISHOS_HOST_MMIO_HOOK
    /* Single 32-bit write keeps host mock from re-triggering prior CMD. */
    sd_wr32(SDHCI_XFER_MODE, ((uint32_t)cmd_reg << 16) | xm);
#else
    /* Match stock sub_401CF18C: write XFER_MODE (+0x0C) then COMMAND (+0x0E). */
    wr16(SDMMC_BASE + SDHCI_XFER_MODE, xm);
    wr16(SDMMC_BASE + SDHCI_COMMAND, cmd_reg);
#endif

    uint32_t stat = sd_wait_int(SDHCI_INT_RESPONSE, SD_SPIN_CMD, SD_CMD_TIMEOUT_MS);
    s_sd.last_int_stat = stat;
    s_sd.last_pstate = sd_rd32(SDHCI_PRESENT_STATE);

    if ((stat & SDHCI_INT_ERROR) != 0U) {
        sd_wr32(SDHCI_INT_STATUS, stat);
        sd_clear_irq_latch(stat);
        (void)sd_reset_mask(SDHCI_RESET_CMD);
        if (has_data) {
            (void)sd_reset_mask(SDHCI_RESET_DAT);
        }
        if ((stat & SDHCI_INT_TIMEOUT) != 0U) {
            rc = SD_ERR_TIMEOUT;
        } else if ((stat & SDHCI_INT_CRC) != 0U) {
            rc = SD_ERR_CMD_CRC;
        } else {
            rc = SD_ERR_CMD_ERR;
        }
        s_sd.last_err = (uint32_t)rc;
        s_stats.errors++;
        return rc;
    }
    if ((stat & SDHCI_INT_RESPONSE) == 0U) {
        (void)sd_reset_mask(SDHCI_RESET_CMD);
        s_sd.last_err = (uint32_t)SD_ERR_TIMEOUT;
        s_stats.errors++;
        return SD_ERR_TIMEOUT;
    }

    if (resp_out != NULL) {
        resp_out[0] = sd_rd32(SDHCI_RESPONSE0);
        resp_out[1] = sd_rd32(SDHCI_RESPONSE0 + 4U);
        resp_out[2] = sd_rd32(SDHCI_RESPONSE0 + 8U);
        resp_out[3] = sd_rd32(SDHCI_RESPONSE0 + 12U);
    }

    /* Clear only response bit so data status flags remain intact. */
    sd_wr32(SDHCI_INT_STATUS, SDHCI_INT_RESPONSE);
    sd_clear_irq_latch(SDHCI_INT_RESPONSE);

    if (resp_type == SD_RESP_R1B) {
        stat = sd_wait_int(SDHCI_INT_DATA_END, SD_SPIN_DATA, SD_DATA_TIMEOUT_MS);
        if ((stat & SDHCI_INT_ERROR) != 0U) {
            sd_wr32(SDHCI_INT_STATUS, stat);
            sd_clear_irq_latch(stat);
            (void)sd_reset_mask(SDHCI_RESET_DAT);
            s_sd.last_err = (uint32_t)SD_ERR_DATA_ERR;
            s_stats.errors++;
            return SD_ERR_DATA_ERR;
        }
        if ((stat & SDHCI_INT_DATA_END) != 0U) {
            sd_wr32(SDHCI_INT_STATUS, SDHCI_INT_DATA_END);
            sd_clear_irq_latch(SDHCI_INT_DATA_END);
        }
    }
    s_sd.last_err = 0U;
    return SD_OK;
}

static inline int sd_exec_cmd(uint8_t cmd_idx, uint32_t arg, uint8_t resp_type,
                              int has_data, uint16_t xfer_mode,
                              uint16_t nblocks, uint32_t resp_out[4]) {
    return sd_exec_cmd_bsz(cmd_idx, arg, resp_type, has_data, xfer_mode,
                           SD_BLOCK_SIZE, nblocks, resp_out);
}

static int sd_pio_wait_flag(uint32_t int_flag, uint32_t pstate_flag) {
    for (uint32_t i = 0U; i < SD_SPIN_DATA; i++) {
        uint32_t stat = sd_rd32(SDHCI_INT_STATUS);
        if ((stat & SDHCI_INT_ERROR) != 0U) {
            s_sd.last_int_stat = stat;
            s_sd.last_pstate = sd_rd32(SDHCI_PRESENT_STATE);
            sd_wr32(SDHCI_INT_STATUS, stat);
            s_stats.errors++;
            return SD_ERR_DATA_ERR;
        }
        if ((stat & int_flag) != 0U || (sd_rd32(SDHCI_PRESENT_STATE) & pstate_flag) != 0U) {
            sd_wr32(SDHCI_INT_STATUS, int_flag);
            return SD_OK;
        }
        platform_udelay(1U);
    }
    s_stats.errors++;
    return SD_ERR_TIMEOUT;
}

static int sd_wait_data_end(void) {
    uint32_t stat = sd_wait_int(SDHCI_INT_DATA_END, SD_SPIN_DATA, SD_DATA_TIMEOUT_MS);
    if ((stat & SDHCI_INT_ERROR) != 0U) {
        s_sd.last_int_stat = stat;
        s_sd.last_pstate = sd_rd32(SDHCI_PRESENT_STATE);
        sd_wr32(SDHCI_INT_STATUS, stat);
        sd_clear_irq_latch(stat);
        s_stats.errors++;
        return SD_ERR_DATA_ERR;
    }
    if ((stat & SDHCI_INT_DATA_END) != 0U) {
        sd_wr32(SDHCI_INT_STATUS, SDHCI_INT_DATA_END);
        sd_clear_irq_latch(SDHCI_INT_DATA_END);
        return SD_OK;
    }
    s_stats.errors++;
    return SD_ERR_TIMEOUT;
}

static int sd_wait_dma_end(uint32_t bytes) {
    uint32_t max_loops = (bytes >> 19) + 8U;
    for (uint32_t spins = 0U; spins < max_loops; spins++) {
        uint32_t stat = sd_wait_int(SDHCI_INT_DATA_END | SDHCI_INT_DMA_INT,
                                    SD_SPIN_DATA, SD_DATA_TIMEOUT_MS);
        if ((stat & SDHCI_INT_ERROR) != 0U) {
            s_sd.last_int_stat = stat;
            s_sd.last_pstate = sd_rd32(SDHCI_PRESENT_STATE);
            sd_wr32(SDHCI_INT_STATUS, stat);
            sd_clear_irq_latch(stat);
            s_stats.errors++;
            return SD_ERR_DATA_ERR;
        }
        if ((stat & SDHCI_INT_DATA_END) != 0U) {
            sd_wr32(SDHCI_INT_STATUS, SDHCI_INT_DATA_END | SDHCI_INT_DMA_INT);
            sd_clear_irq_latch(SDHCI_INT_DATA_END | SDHCI_INT_DMA_INT);
            return SD_OK;
        }
        if ((stat & SDHCI_INT_DMA_INT) != 0U) {
            sd_wr32(SDHCI_INT_STATUS, SDHCI_INT_DMA_INT);
            sd_clear_irq_latch(SDHCI_INT_DMA_INT);
            uint32_t next_addr = sd_rd32(SDHCI_DMA_ADDR);
            sd_wr32(SDHCI_DMA_ADDR, next_addr);
            continue;
        }
        break;
    }
    s_stats.errors++;
    return SD_ERR_TIMEOUT;
}

void sd_probe(struct sd_regs *out) {
    if (out == NULL) {
        return;
    }
    sd_zero(out, sizeof(*out));
    out->sys_addr      = sd_rd32(SDHCI_DMA_ADDR);
    out->blk_size_cnt  = sd_rd32(SDHCI_BLK_SIZE);
    out->arg           = sd_rd32(SDHCI_ARGUMENT);
    out->xfer_cmd      = sd_rd32(SDHCI_XFER_MODE);
    out->resp[0]       = sd_rd32(SDHCI_RESPONSE0);
    out->resp[1]       = sd_rd32(SDHCI_RESPONSE0 + 4U);
    out->resp[2]       = sd_rd32(SDHCI_RESPONSE0 + 8U);
    out->resp[3]       = sd_rd32(SDHCI_RESPONSE0 + 12U);
    out->present_state = sd_rd32(SDHCI_PRESENT_STATE);
    out->host_pwr_ctrl = sd_rd32(SDHCI_HOST_CONTROL);
    out->clk_to_rst    = sd_rd32(SDHCI_CLOCK_CONTROL);
    out->int_status    = sd_rd32(SDHCI_INT_STATUS);
    out->int_enable    = sd_rd32(SDHCI_INT_ENABLE);
    out->signal_enable = sd_rd32(SDHCI_SIGNAL_ENABLE);
    out->capabilities  = sd_rd32(SDHCI_CAPABILITIES);
    out->capabilities1 = sd_rd32(SDHCI_CAPABILITIES_1);
    out->slot_ver      = sd_rd32(SDHCI_SLOT_INT_STAT);
    out->scu_10b8      = rd32(SD_SCU_10B8);
    out->scu_10bc      = rd32(SD_SCU_10BC);
    out->scu_10c0      = rd32(SD_SCU_10C0);
    out->scu_10c4      = rd32(SD_SCU_10C4);
    out->scu_20a8      = rd32(SD_SCU_20A8);
    out->pmu_afe_220   = rd32(SD_PMU_AFE_220);
    for (uint32_t i = 0U; i < 6U; i++) {
        out->pcl_11_16[i] = rd32(PCL_REG(11U + i));
    }
    out->pcl_63 = rd32(PCL_REG(63U));
}

void sd_set_pinmux(int on) {
    if (on) {
        if (!s_pcl_saved) {
            for (uint32_t i = 0U; i < 6U; i++) {
                s_saved_pcl_11_16[i] = rd32(PCL_REG(11U + i));
            }
            s_saved_pcl_63 = rd32(PCL_REG(63U));
            s_pcl_saved = 1U;
        }
        for (uint32_t i = 0U; i < 6U; i++) {
            wr32(PCL_REG(11U + i), 0x0011U);
        }
        wr32(PCL_REG(63U), 0x0002U);
        s_sd.pinmux_on = 1U;
    } else if (s_pcl_saved) {
        for (uint32_t i = 0U; i < 6U; i++) {
            wr32(PCL_REG(11U + i), s_saved_pcl_11_16[i]);
        }
        wr32(PCL_REG(63U), s_saved_pcl_63);
        s_sd.pinmux_on = 0U;
    }
}

void sd_set_vmmc(int on) {
    if (on) {
        (void)mmio_rmw32(SD_PMU_AFE_220, SD_AFE_VMMC_MASK, SD_AFE_VMMC_ON);
        s_sd.vmmc_on = 1U;
        platform_mdelay(5U);
    } else {
        (void)mmio_rmw32(SD_PMU_AFE_220, SD_AFE_VMMC_MASK, 0U);
        s_sd.vmmc_on = 0U;
    }
}

int sd_set_clk_hz(uint32_t target_hz) {
    if (target_hz == 0U) {
        return SD_ERR_ARG;
    }
    uint32_t base = (s_sd.base_clk_hz != 0U) ? s_sd.base_clk_hz : sd_detect_base_clk();
    s_sd.base_clk_hz = base;

    uint16_t clk = 0U;
    uint32_t div = 1U;
    if (s_sd.host_ver >= 2U) {
        /* SDHCI v3.0 10-bit divided clock: freq = base / (2 * div), div=0 -> base. */
        if (target_hz < base) {
            while (div < 1023U && (base / (2U * div)) > target_hz) {
                div++;
            }
        } else {
            div = 0U;
        }
        clk = (uint16_t)(((div & 0xFFU) << SDHCI_CLK_DIV_SHIFT) |
                         (((div >> 8) & 0x3U) << SDHCI_CLK_DIV_HI_SH));
        s_sd.cur_clk_hz = (div == 0U) ? base : (base / (2U * div));
    } else {
        /* SDHCI v1/v2 power-of-2 divider: freq = base / div. */
        while (div < 256U && (base / div) > target_hz) {
            div <<= 1;
        }
        uint32_t reg_div = div >> 1;
        clk = (uint16_t)((reg_div & 0xFFU) << SDHCI_CLK_DIV_SHIFT);
        s_sd.cur_clk_hz = base / div;
    }

    sd_wr16(SDHCI_CLOCK_CONTROL, 0U);
    clk |= SDHCI_CLK_INT_EN;
    sd_wr16(SDHCI_CLOCK_CONTROL, clk);

    uint32_t i;
    for (i = 0U; i < SD_SPIN_CLK; i++) {
        if ((sd_rd16(SDHCI_CLOCK_CONTROL) & SDHCI_CLK_INT_STABLE) != 0U) {
            break;
        }
        platform_udelay(1U);
    }
    if (i == SD_SPIN_CLK) {
        s_sd.last_err = (uint32_t)SD_ERR_CLK;
        return SD_ERR_CLK;
    }

    clk |= SDHCI_CLK_SD_EN;
    sd_wr16(SDHCI_CLOCK_CONTROL, clk);
    platform_mdelay(1U);
    return SD_OK;
}

int sd_host_set_width(uint8_t width) {
    uint8_t hc = sd_rd8(SDHCI_HOST_CONTROL);
    hc = (uint8_t)(hc & ~(SDHCI_CTRL_4BITBUS | SDHCI_CTRL_DMA_MASK));
    if (width == 4U) {
        hc |= SDHCI_CTRL_4BITBUS;
    } else if (width != 1U) {
        return SD_ERR_ARG;
    }
    sd_wr8(SDHCI_HOST_CONTROL, hc);
    s_sd.bus_width = width;
    return SD_OK;
}

int sd_hw_init(void) {
    int rc = sd_reset_mask(SDHCI_RESET_ALL);
    if (rc != SD_OK) {
        s_sd.last_err = (uint32_t)rc;
        return rc;
    }

    s_sd.host_ver = (uint8_t)(sd_rd16(SDHCI_HOST_VERSION) & 0xFFU);
    s_sd.base_clk_hz = sd_detect_base_clk();
    s_dma_cap = ((sd_rd32(SDHCI_CAPABILITIES) & SDHCI_CAP_SDMA) != 0U) ? 1U : 0U;
    s_sd.card_present = ((sd_rd32(SDHCI_PRESENT_STATE) & SDHCI_CARD_PRESENT) != 0U) ? 1U : 0U;

    /* Match stock sub_401CFAC4 / sub_401CD28C: enable VMMC, then 3.3V bus power. */
    sd_set_vmmc(1);
    sd_wr8(SDHCI_HOST_CONTROL, 0U);
    sd_wr8(SDHCI_POWER_CONTROL, SDHCI_POWER_330 | SDHCI_POWER_ON);
    sd_wr8(SDHCI_TIMEOUT_CONTROL, 0x0EU);
    sd_wr32(SDHCI_INT_ENABLE, SDHCI_INT_ENABLE_DMA);
    sd_wr32(SDHCI_SIGNAL_ENABLE, 0U);
    sd_wr32(SDHCI_INT_STATUS, 0xFFFFFFFFU);
    sd_clear_irq_latch(0xFFFFFFFFU);
    s_sd.bus_width = 1U;
    s_sd.high_speed = 0U;

    rc = sd_set_clk_hz(400000U);
    if (rc != SD_OK) {
        return rc;
    }
    platform_mdelay(5U);
    return SD_OK;
}

int sd_raw_cmd(uint8_t cmd_idx, uint32_t arg, uint8_t resp_type,
               uint32_t resp_out[4]) {
    return sd_exec_cmd(cmd_idx, arg, resp_type, 0, 0U, 0U, resp_out);
}

static int sd_app_cmd(uint8_t acmd, uint32_t arg, uint8_t resp_type,
                      uint32_t resp_out[4]) {
    uint32_t r[4];
    uint32_t rca_arg = ((uint32_t)s_sd.rca) << 16;
    int rc = sd_exec_cmd(SD_CMD_APP_CMD, rca_arg, SD_RESP_R1, 0, 0U, 0U, r);
    if (rc != SD_OK) {
        return rc;
    }
    return sd_exec_cmd(acmd, arg, resp_type, 0, 0U, 0U, resp_out);
}

int sd_init(void) {
    uint32_t r[4] = { 0U, 0U, 0U, 0U };
    s_sd.initialized = 0U;
    s_sd.is_v2 = 0U;
    s_sd.is_sdhc = 0U;
    s_sd.rca = 0U;
    s_sd.block_count = 0U;

    int rc = sd_hw_init();
    if (rc != SD_OK) {
        return rc;
    }

    rc = sd_exec_cmd(SD_CMD_GO_IDLE, 0U, SD_RESP_NONE, 0, 0U, 0U, NULL);
    if (rc != SD_OK) {
        return rc;
    }
    platform_mdelay(2U);

    /* CMD8: check SD v2.0 voltage range (2.7-3.6V, check pattern 0xAA). */
    rc = sd_exec_cmd(SD_CMD_SEND_IF_COND, 0x000001AAU, SD_RESP_R7, 0, 0U, 0U, r);
    if (rc == SD_OK && (r[0] & 0xFFFU) == 0x1AAU) {
        s_sd.is_v2 = 1U;
    }

    uint32_t ocr_arg = SD_OCR_32_33_34 | (s_sd.is_v2 ? SD_OCR_HCS : 0U);
    uint32_t tries;
    for (tries = 0U; tries < SD_ACMD41_RETRIES; tries++) {
        rc = sd_app_cmd(SD_ACMD_SEND_OP_COND, ocr_arg, SD_RESP_R3, r);
        if (rc != SD_OK) {
            return rc;
        }
        if ((r[0] & SD_OCR_BUSY) != 0U) {
            s_sd.ocr = r[0];
            s_sd.is_sdhc = ((r[0] & SD_OCR_HCS) != 0U) ? 1U : 0U;
            break;
        }
        platform_mdelay(2U);
    }
    if (tries == SD_ACMD41_RETRIES) {
        s_sd.last_err = (uint32_t)SD_ERR_TIMEOUT;
        return SD_ERR_TIMEOUT;
    }

    rc = sd_exec_cmd(SD_CMD_ALL_SEND_CID, 0U, SD_RESP_R2, 0, 0U, 0U, s_sd.cid);
    if (rc != SD_OK) {
        return rc;
    }

    rc = sd_exec_cmd(SD_CMD_SEND_REL_ADDR, 0U, SD_RESP_R6, 0, 0U, 0U, r);
    if (rc != SD_OK) {
        return rc;
    }
    s_sd.rca = (uint16_t)(r[0] >> 16);

    rc = sd_exec_cmd(SD_CMD_SEND_CSD, ((uint32_t)s_sd.rca) << 16,
                     SD_RESP_R2, 0, 0U, 0U, s_sd.csd);
    if (rc != SD_OK) {
        return rc;
    }
    s_sd.block_count = sd_parse_csd_blocks(s_sd.csd);

    rc = sd_exec_cmd(SD_CMD_SELECT_CARD, ((uint32_t)s_sd.rca) << 16,
                     SD_RESP_R1B, 0, 0U, 0U, r);
    if (rc != SD_OK) {
        return rc;
    }

    if (!s_sd.is_sdhc) {
        rc = sd_exec_cmd(SD_CMD_SET_BLOCKLEN, SD_BLOCK_SIZE,
                         SD_RESP_R1, 0, 0U, 0U, r);
        if (rc != SD_OK) {
            return rc;
        }
    }

    /* Conservative post-init clock bump; caller can step up further live. */
    (void)sd_set_clk_hz(12000000U);
    s_sd.initialized = 1U;
    return SD_OK;
}

int sd_set_bus_width(uint8_t width) {
    if (!s_sd.initialized) {
        return SD_ERR_STATE;
    }
    if (width != 1U && width != 4U) {
        return SD_ERR_ARG;
    }
    uint32_t arg = (width == 4U) ? 2U : 0U;
    uint32_t r[4];
    int rc = sd_app_cmd(SD_ACMD_SET_BUS_WIDTH, arg, SD_RESP_R1, r);
    if (rc != SD_OK) {
        return rc;
    }
    return sd_host_set_width(width);
}

static int sd_switch_func(uint32_t mode, uint8_t group1, uint8_t status[64]) {
    uint32_t arg = ((mode & 1U) << 31) | 0x00FFFFF0U | (uint32_t)(group1 & 0x0FU);
    int rc = sd_exec_cmd_bsz(SD_CMD_SWITCH_FUNC, arg, SD_RESP_R1, 1,
                             SDHCI_TRNS_READ, 64U, 1U, NULL);
    if (rc != SD_OK) {
        return rc;
    }
    rc = sd_pio_wait_flag(SDHCI_INT_DATA_AVAIL, SDHCI_DATA_AVAILABLE);
    if (rc != SD_OK) {
        (void)sd_reset_mask(SDHCI_RESET_DAT);
        return rc;
    }
    for (uint32_t w = 0U; w < 16U; w++) {
        put_le32_u(status + (w * 4U), sd_rd32(SDHCI_BUFFER));
    }
    rc = sd_wait_data_end();
    if (rc != SD_OK) {
        (void)sd_reset_mask(SDHCI_RESET_DAT);
    }
    return rc;
}

int sd_set_high_speed(int enable) {
    if (!s_sd.initialized) {
        return SD_ERR_STATE;
    }
    uint8_t status[64];
    uint8_t hc = sd_rd8(SDHCI_HOST_CONTROL);
    if (!enable) {
        int rc = sd_set_clk_hz(SD_DS_MAX_HZ);
        sd_wr8(SDHCI_HOST_CONTROL, (uint8_t)(hc & ~SDHCI_CTRL_HISPD));
        (void)sd_switch_func(1U, 0U, status);
        s_sd.high_speed = 0U;
        return rc;
    }
    if ((sd_rd32(SDHCI_CAPABILITIES) & SDHCI_CAP_HISPD) == 0U) {
        return SD_ERR_UNSUP;
    }
    int rc = sd_switch_func(0U, 1U, status);
    if (rc != SD_OK) {
        return rc;
    }
    if ((status[13] & 0x02U) == 0U) {
        return SD_ERR_UNSUP;
    }
    rc = sd_switch_func(1U, 1U, status);
    if (rc != SD_OK) {
        return rc;
    }
    if ((status[16] & 0x0FU) != 0x01U) {
        return SD_ERR_UNSUP;
    }
    sd_wr8(SDHCI_HOST_CONTROL, (uint8_t)(hc | SDHCI_CTRL_HISPD));
    uint32_t target = (s_sd.base_clk_hz > SD_HS_MAX_HZ) ? SD_HS_MAX_HZ : s_sd.base_clk_hz;
    if (target == 0U) {
        target = SD_BASE_CLK_FALLBACK;
    }
    rc = sd_set_clk_hz(target);
    if (rc != SD_OK) {
        sd_wr8(SDHCI_HOST_CONTROL, (uint8_t)(hc & ~SDHCI_CTRL_HISPD));
        (void)sd_set_clk_hz(SD_DS_MAX_HZ);
        return rc;
    }
    s_sd.high_speed = 1U;
    return SD_OK;
}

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
        if (s_sd.acmd12_mode) {
            xfer |= SDHCI_TRNS_ACMD12;
        }
    }
    return xfer;
}

static int sd_xfer_chunk_dma(uint32_t lba, uint32_t count, void *buf,
                             int is_read, int zero_copy) {
    uint32_t bytes = count * SD_BLOCK_SIZE;
    uint8_t *dma_ptr = zero_copy ? (uint8_t *)buf : s_dma_buf;
    if (is_read) {
        dcache_inval_range(dma_ptr, bytes);
    } else {
        if (!zero_copy) {
            sd_copy_bytes(s_dma_buf, (const uint8_t *)buf, bytes);
        }
        dcache_clean_range(dma_ptr, bytes);
    }
    sd_wr32(SDHCI_DMA_ADDR, (uint32_t)(uintptr_t)dma_ptr);

    uint32_t addr = s_sd.is_sdhc ? lba : (lba * SD_BLOCK_SIZE);
    uint8_t cmd = is_read
                      ? ((count > 1U) ? SD_CMD_READ_MULTI : SD_CMD_READ_SINGLE)
                      : ((count > 1U) ? SD_CMD_WRITE_MULTI : SD_CMD_WRITE_SINGLE);
    int rc = sd_exec_cmd(cmd, addr, SD_RESP_R1, 1,
                         sd_xfer_flags(count, is_read, 1), (uint16_t)count, NULL);
    if (rc != SD_OK) {
        return rc;
    }

    rc = sd_wait_dma_end(bytes);
    if (count > 1U && (!s_sd.acmd12_mode || rc != SD_OK)) {
        int sr = sd_exec_cmd(SD_CMD_STOP_TRANS, 0U, SD_RESP_R1B, 0, 0U, 0U, NULL);
        if (rc == SD_OK) {
            rc = sr;
        }
    }
    if (rc != SD_OK) {
        (void)sd_reset_mask(SDHCI_RESET_DAT);
        return rc;
    }
    if (is_read) {
        dcache_inval_range(dma_ptr, bytes);
        if (!zero_copy) {
            sd_copy_bytes((uint8_t *)buf, s_dma_buf, bytes);
        }
        s_stats.rd_blocks += count;
    } else {
        s_stats.wr_blocks += count;
    }
    s_stats.dma_xfers++;
    return SD_OK;
}

static int sd_read_chunk_pio(uint32_t lba, uint32_t count, uint8_t *dst) {
    uint32_t addr = s_sd.is_sdhc ? lba : (lba * SD_BLOCK_SIZE);
    uint8_t cmd = (count > 1U) ? SD_CMD_READ_MULTI : SD_CMD_READ_SINGLE;
    int rc = sd_exec_cmd(cmd, addr, SD_RESP_R1, 1,
                         sd_xfer_flags(count, 1, 0), (uint16_t)count, NULL);
    if (rc != SD_OK) {
        return rc;
    }

    for (uint32_t b = 0U; b < count; b++) {
        rc = sd_pio_wait_flag(SDHCI_INT_DATA_AVAIL, SDHCI_DATA_AVAILABLE);
        if (rc != SD_OK) {
            (void)sd_reset_mask(SDHCI_RESET_DAT);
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

    rc = sd_wait_data_end();
    if (count > 1U && (!s_sd.acmd12_mode || rc != SD_OK)) {
        int sr = sd_exec_cmd(SD_CMD_STOP_TRANS, 0U, SD_RESP_R1B, 0, 0U, 0U, NULL);
        if (rc == SD_OK) {
            rc = sr;
        }
    }
    if (rc != SD_OK) {
        (void)sd_reset_mask(SDHCI_RESET_DAT);
    } else {
        s_stats.pio_xfers++;
        s_stats.rd_blocks += count;
    }
    return rc;
}

int sd_read_blocks(uint32_t lba, uint32_t count, void *buf) {
    if (!s_sd.initialized) {
        return SD_ERR_STATE;
    }
    if (buf == NULL || count == 0U) {
        return SD_ERR_ARG;
    }
    uint8_t *dst = (uint8_t *)buf;
    int use_dma = (s_sd.dma_mode && s_dma_cap);
    int zero_copy = use_dma && (((uintptr_t)dst & 31U) == 0U);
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
    uint32_t addr = s_sd.is_sdhc ? lba : (lba * SD_BLOCK_SIZE);
    uint8_t cmd = (count > 1U) ? SD_CMD_WRITE_MULTI : SD_CMD_WRITE_SINGLE;
    int rc = sd_exec_cmd(cmd, addr, SD_RESP_R1, 1,
                         sd_xfer_flags(count, 0, 0), (uint16_t)count, NULL);
    if (rc != SD_OK) {
        return rc;
    }

    for (uint32_t b = 0U; b < count; b++) {
        rc = sd_pio_wait_flag(SDHCI_INT_SPACE_AVAIL, SDHCI_SPACE_AVAILABLE);
        if (rc != SD_OK) {
            (void)sd_reset_mask(SDHCI_RESET_DAT);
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

    rc = sd_wait_data_end();
    if (count > 1U && (!s_sd.acmd12_mode || rc != SD_OK)) {
        int sr = sd_exec_cmd(SD_CMD_STOP_TRANS, 0U, SD_RESP_R1B, 0, 0U, 0U, NULL);
        if (rc == SD_OK) {
            rc = sr;
        }
    }
    if (rc != SD_OK) {
        (void)sd_reset_mask(SDHCI_RESET_DAT);
    } else {
        s_stats.pio_xfers++;
        s_stats.wr_blocks += count;
    }
    return rc;
}

int sd_write_blocks(uint32_t lba, uint32_t count, const void *buf) {
    if (!s_sd.initialized) {
        return SD_ERR_STATE;
    }
    if (buf == NULL || count == 0U) {
        return SD_ERR_ARG;
    }
    const uint8_t *src = (const uint8_t *)buf;
    int use_dma = (s_sd.dma_mode && s_dma_cap);
    int zero_copy = use_dma && (((uintptr_t)src & 31U) == 0U);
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

void sd_set_irq_wait(sd_irq_wait_fn_t fn) {
    s_irq_wait = fn;
}

void sd_irq_handler(uint32_t src) {
    (void)src;
    uint32_t stat = sd_rd32(SDHCI_INT_STATUS);
    if (stat == 0U) {
        return;
    }
    s_stats.irq_hits++;
    s_irq_status |= stat;
    /* Mask fired bits in SIGNAL_ENABLE so level-triggered ICU cannot storm. */
    uint32_t sig = sd_rd32(SDHCI_SIGNAL_ENABLE);
    sd_wr32(SDHCI_SIGNAL_ENABLE, sig & ~stat);
    sd_wr32(SDHCI_INT_STATUS, stat);
}

int sd_set_dma_mode(int enable) {
    if (enable) {
        if (s_sd.host_ver == 0U && !s_dma_cap) {
            s_dma_cap = ((sd_rd32(SDHCI_CAPABILITIES) & SDHCI_CAP_SDMA) != 0U) ? 1U : 0U;
        }
        if (!s_dma_cap) {
            return SD_ERR_UNSUP;
        }
        s_sd.dma_mode = 1U;
    } else {
        s_sd.dma_mode = 0U;
    }
    return SD_OK;
}

int sd_set_irq_mode(int enable) {
    if (enable) {
        if (s_irq_wait == NULL) {
            return SD_ERR_UNSUP;
        }
        s_sd.irq_mode = 1U;
    } else {
        s_sd.irq_mode = 0U;
        sd_wr32(SDHCI_SIGNAL_ENABLE, 0U);
    }
    return SD_OK;
}

int sd_set_acmd12_mode(int enable) {
    s_sd.acmd12_mode = enable ? 1U : 0U;
    return SD_OK;
}

int sd_card_present(void) {
    uint32_t ps = sd_rd32(SDHCI_PRESENT_STATE);
    int present = ((ps & SDHCI_CARD_PRESENT) != 0U) ? 1 : 0;
    s_sd.card_present = (uint8_t)present;
    return present;
}

void sd_get_stats(struct sd_stats *out) {
    if (out != NULL) {
        *out = s_stats;
    }
}

void sd_reset_stats(void) {
    sd_zero(&s_stats, sizeof(s_stats));
}

void sd_get_info(struct sd_info *out) {
    if (out != NULL) {
        *out = s_sd;
    }
}

void sd_deinit(int restore_pinmux) {
    sd_wr32(SDHCI_SIGNAL_ENABLE, 0U);
    sd_wr16(SDHCI_CLOCK_CONTROL, 0U);
    sd_wr8(SDHCI_POWER_CONTROL, 0U);
    if (s_sd.vmmc_on) {
        sd_set_vmmc(0);
    }
    sd_wr32(SDHCI_INT_ENABLE, 0U);
    sd_clear_irq_latch(0xFFFFFFFFU);
    if (restore_pinmux) {
        sd_set_pinmux(0);
    }
    s_sd.initialized = 0U;
    s_sd.high_speed = 0U;
    s_sd.cur_clk_hz = 0U;
}

void sd_host_reset_state(void) {
    sd_zero(&s_sd, sizeof(s_sd));
    sd_zero(&s_stats, sizeof(s_stats));
    sd_zero(s_saved_pcl_11_16, sizeof(s_saved_pcl_11_16));
    s_saved_pcl_63 = 0U;
    s_pcl_saved = 0U;
    s_dma_cap = 0U;
    s_irq_wait = NULL;
    s_irq_status = 0U;
}
