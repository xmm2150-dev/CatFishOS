/*
 * wifi_hw.c - PMB8815 USIF2 (0xE1200000) SPI hardware layer for AR6005G WiFi.
 *
 * Strictly safe defaults: wifi_usif2_dump_regs() is read-only and never
 * touches power/reset/PCL pins.  wifi_usif2_spi_init() / xfer() only run when
 * explicitly invoked and always use bounded polling timeouts.
 */
#include "wifi_hw.h"

#include "board_power.h"
#include "delay.h"
#include "i2c.h"
#include "mmio.h"
#include "usif_hw.h"
#include "wifi.h"
#include "wifi_fw.h"
#include <stddef.h>

#define USIF2_XFER_TIMEOUT_SPINS 100000U
#define USIF2_BURST_MAX_BYTES    16U /* 4 x 32-bit word stages (half of 8-stage FIFO) */

static uint8_t s_usif2_burst_en;

void wifi_usif2_set_burst(int enable) {
    s_usif2_burst_en = enable ? 1U : 0U;
}

int wifi_usif2_get_burst(void) {
    return (s_usif2_burst_en != 0U) ? 1 : 0;
}

void wifi_usif2_dump_regs(struct wifi_usif2_regs *out) {
    if (out == NULL) {
        return;
    }
    out->clc           = rd32(USIF2_BASE + USIF2_OFF_CLC);
    out->stat          = rd32(USIF2_BASE + USIF2_OFF_STAT);
    out->id            = rd32(USIF2_BASE + USIF2_OFF_ID);
    out->swcid         = rd32(USIF2_BASE + USIF2_OFF_SWCID);
    out->mode_cfg      = rd32(USIF2_BASE + USIF2_OFF_MODE_CFG);
    out->prtc_cfg      = rd32(USIF2_BASE + USIF2_OFF_PRTC_CFG);
    out->mrps_ctrl     = rd32(USIF2_BASE + USIF2_OFF_MRPS_CTRL);
    out->tps_ctrl      = rd32(USIF2_BASE + USIF2_OFF_TPS_CTRL);
    out->fifo_stat_44  = rd32(USIF2_BASE + USIF2_OFF_FIFO_STAT_ALT);
    out->imsc          = rd32(USIF2_BASE + USIF2_OFF_IMSC);
    out->fifo_cfg      = rd32(USIF2_BASE + USIF2_OFF_FIFO_CFG);
    out->fifo_ctrl     = rd32(USIF2_BASE + USIF2_OFF_FIFO_CTRL);
    out->fifo_stat_110 = rd32(USIF2_BASE + USIF2_OFF_FIFO_STAT);
    out->tx_fifo_ctrl  = rd32(USIF2_BASE + USIF2_OFF_TX_FIFO_CTRL);
    out->cs_cfg        = rd32(USIF2_BASE + USIF2_OFF_CS_CFG);
    out->brg_cfg       = rd32(USIF2_BASE + USIF2_OFF_BRG_CFG);
    out->bgr           = rd32(USIF2_BASE + USIF2_OFF_BGR);
    out->fdiv_cfg      = rd32(USIF2_BASE + USIF2_OFF_FDIV_CFG);
    out->pcl51         = rd32(WIFI_PCL_USIF2_51);
    out->pcl52         = rd32(WIFI_PCL_USIF2_52);
    out->pcl53_int     = rd32(WIFI_PCL_WLAN_INT_53);
    out->pcl54         = rd32(WIFI_PCL_USIF2_54);
    out->pcl61         = rd32(WIFI_PCL_USIF2_61);
}

void wifi_usif2_set_pinmux(int enable) {
    if (enable) {
        /* CODE sub_40233204 (a1+21==2, SPI master) + 0x6348C564 m0 values. */
        wr32(WIFI_PCL_USIF2_51,    WIFI_PCL51_USIF2_M0);
        wr32(WIFI_PCL_USIF2_52,    WIFI_PCL52_USIF2_M0);
        wr32(WIFI_PCL_WLAN_INT_53, WIFI_PCL53_WLAN_INT_M0);
        wr32(WIFI_PCL_USIF2_54,    WIFI_PCL54_USIF2_CS_M0);
        wr32(WIFI_PCL_USIF2_61,    WIFI_PCL61_USIF2_CLK_M0);
    } else {
        wr32(WIFI_PCL_USIF2_51,    WIFI_PCL_GPIO_DEFAULT);
        wr32(WIFI_PCL_USIF2_52,    WIFI_PCL_GPIO_DEFAULT);
        wr32(WIFI_PCL_WLAN_INT_53, WIFI_PCL_GPIO_DEFAULT);
        wr32(WIFI_PCL_USIF2_54,    WIFI_PCL_GPIO_DEFAULT);
        wr32(WIFI_PCL_USIF2_61,    WIFI_PCL_GPIO_DEFAULT);
    }
    mmio_barrier();
}

int wifi_usif2_spi_init(uint32_t bgr_div) {
    if (bgr_div == 0U || bgr_div > 0x1FFU) {
        return WIFI_ERR_INVAL;
    }

    uint32_t swcid = rd32(USIF2_BASE + USIF2_OFF_SWCID);
    if (swcid == 0U || swcid == 0xFFFFFFFFU) {
        return WIFI_ERR_NO_HW;
    }

    /* CODE sub_4023441C/40234820/40235B60:
     *   1) wr32(+0x000, 0x204) -> MOD_EN=1 (bit 9 | bit 2), poll CLC_STAT.MODEN (+0x008 bit 1)==1
     *   2) wr32(+0x004, 1)     -> CLC_CNT=1, poll (+0x004 & 0xFF)==1
     *   3) ensure RUN==0 (CONFIG) before writing config registers
     *   4) wr32(+0x000, 0x205) -> RUN=1, poll CLC_STAT.RUN (+0x008 bit 0)==1 */
    if (usif_enter_config(USIF2_BASE, USIF2_XFER_TIMEOUT_SPINS) != 0) {
        return WIFI_ERR_TIMEOUT;
    }

    /* Clear interrupts and configure USIF2 SPI master per CODE sub_40233204,
     * sub_40233C08, sub_40234A1C, sub_40235B60:
     *   +0x110 MODE_CFG : |= 0x0A03 (SYNC|MA|0x200|0x800), &= ~0x4500
     *   +0x114 PRTC_CFG : 8-bit frame | 0x80 (SPI), clear bit 28
     *   +0x030 FIFO_CFG : 0x88 (RXFC=1, TXFC=1; clear [2:0],[6:4],[10:8],[14:12])
     *   +0x140 BC/BGR   : bgr_div
     *   +0x144 FDIV_CFG : 0 (synchronous SPI table entries 24..29) */
    wr32(USIF2_BASE + USIF2_OFF_ICR, 0xFFFFFFFFU);

    uint32_t mode = rd32(USIF2_BASE + USIF2_OFF_MODE_CFG_TRUE);
    mode = (mode & ~0x4500U) | 0x0A03U;
    wr32(USIF2_BASE + USIF2_OFF_MODE_CFG_TRUE, mode);

    uint32_t prtc = rd32(USIF2_BASE + USIF2_OFF_PRTC_CFG_TRUE);
    prtc = (prtc & ~0x1000001FU) | 0x00000088U;
    wr32(USIF2_BASE + USIF2_OFF_PRTC_CFG_TRUE, prtc);

    uint32_t fcfg = rd32(USIF2_BASE + USIF2_OFF_FIFO_CFG_TRUE);
    fcfg = (fcfg & ~0x00007777U) | 0x00000088U;
    wr32(USIF2_BASE + USIF2_OFF_FIFO_CFG_TRUE, fcfg);

    /* Baud divider (conservative div for bring-up; stock target is 26 MHz). */
    uint32_t bgr = rd32(USIF2_BASE + USIF2_OFF_BGR);
    wr32(USIF2_BASE + USIF2_OFF_BGR, (bgr & ~0x1FFU) | bgr_div);
    uint32_t fdiv = rd32(USIF2_BASE + USIF2_OFF_FDIV_CFG);
    wr32(USIF2_BASE + USIF2_OFF_FDIV_CFG, fdiv & ~0x1FFFU);

    /* Transition to RUN mode (MOD_EN | RUN_CTRL=1). */
    if (usif_enter_run(USIF2_BASE, USIF2_XFER_TIMEOUT_SPINS) != 0) {
        return WIFI_ERR_TIMEOUT;
    }

    /* CODE sub_40234A1C: flush RX/TX FIFOs & arm MRPS_CTRL after entering RUN. */
    wr32(USIF2_BASE + USIF2_OFF_FIFO_CTRL_34, 0x80U);
    wr32(USIF2_BASE + USIF2_OFF_MRPS_CTRL, 0x0FFFU);
    wr32(USIF2_BASE + USIF2_OFF_FIFO_CTRL_34, 0x40U);
    mmio_barrier();

    return WIFI_OK;
}

static int usif2_spi_xfer_word_burst(const uint8_t *tx, uint8_t *rx, uint32_t chunk) {
    /* Stock CODE sub_40233C58 (drv_connectivity:usif_hw_glue.c): with
     * FIFO_CFG=0x88, write TPS_CTRL = byte count and pack 4 bytes LE per
     * 32-bit TXD write; unpack 4 bytes LE per 32-bit RXD read. */
    uint32_t words = chunk >> 2;
    /* Match stock CODE sub_40233C58: keep MRPS_CTRL at 0x0FFF (preserving
     * [31:19] per sub_40209454), pulse FIFO_CTRL[7:6]=1 (0x40, sub_4020940C),
     * write TPS_CTRL = byte count, then pack 4 bytes LE per 32-bit TXD word. */
    uint32_t mrps = rd32(USIF2_BASE + USIF2_OFF_MRPS_CTRL);
    if ((mrps & 0x7FFFFU) != 0x0FFFU) {
        wr32(USIF2_BASE + USIF2_OFF_MRPS_CTRL, (mrps & ~0x7FFFFU) | 0x0FFFU);
    }
    (void)mmio_rmw32(USIF2_BASE + USIF2_OFF_FIFO_CTRL_34, 0xC0U, 0x40U);
    wr32(USIF2_BASE + USIF2_OFF_TPS_CTRL, chunk);
    for (uint32_t w = 0U; w < words; w++) {
        uint32_t off = w << 2;
        uint32_t txw = 0U;
        if (tx != NULL) {
            txw = (uint32_t)tx[off] |
                  ((uint32_t)tx[off + 1U] << 8) |
                  ((uint32_t)tx[off + 2U] << 16) |
                  ((uint32_t)tx[off + 3U] << 24);
        }
        wr32(USIF2_BASE + USIF2_OFF_TXD, txw);
    }
    mmio_barrier();

    uint32_t spin;
    for (spin = 0U; spin < USIF2_XFER_TIMEOUT_SPINS; spin++) {
        uint32_t st = rd32(USIF2_BASE + USIF2_OFF_FIFO_STAT_ALT);
        if (((st >> 16) & 0xFFU) == 0U) {
            break;
        }
    }
    if (spin == USIF2_XFER_TIMEOUT_SPINS) {
        return WIFI_ERR_TIMEOUT;
    }

    for (uint32_t w = 0U; w < words; w++) {
        for (spin = 0U; spin < USIF2_XFER_TIMEOUT_SPINS; spin++) {
            uint32_t st = rd32(USIF2_BASE + USIF2_OFF_FIFO_STAT_ALT);
            if ((st & 0xFFU) != 0U) {
                uint32_t rxw = rd32(USIF2_BASE + USIF2_OFF_RXD);
                if (rx != NULL) {
                    uint32_t off = w << 2;
                    rx[off]      = (uint8_t)(rxw & 0xFFU);
                    rx[off + 1U] = (uint8_t)((rxw >> 8) & 0xFFU);
                    rx[off + 2U] = (uint8_t)((rxw >> 16) & 0xFFU);
                    rx[off + 3U] = (uint8_t)((rxw >> 24) & 0xFFU);
                }
                break;
            }
        }
        if (spin == USIF2_XFER_TIMEOUT_SPINS) {
            return WIFI_ERR_TIMEOUT;
        }
    }
    return WIFI_OK;
}

int wifi_usif2_spi_xfer(const uint8_t *tx, uint8_t *rx, uint32_t len) {
    if (len == 0U || len > 2048U) {
        return WIFI_ERR_INVAL;
    }

    uint32_t i = 0U;
    if (s_usif2_burst_en != 0U && len >= 4U) {
        while (len - i >= 4U) {
            uint32_t chunk = (len - i) & ~3U;
            if (chunk > USIF2_BURST_MAX_BYTES) {
                chunk = USIF2_BURST_MAX_BYTES;
            }
            int rc = usif2_spi_xfer_word_burst((tx != NULL) ? (tx + i) : NULL,
                                               (rx != NULL) ? (rx + i) : NULL,
                                               chunk);
            if (rc != WIFI_OK) {
                return rc;
            }
            i += chunk;
        }
    }

    for (; i < len; i++) {
        uint8_t out_b = (tx != NULL) ? tx[i] : 0x00U;

        /* Arm MRPS/TPS for 1 byte & write TXD window (+0x40000).
         * With FIFO_CFG=0x88 (32-bit word stages), TPS_CTRL > 1 packs up to
         * 4 bytes per RX FIFO stage; retain 1-byte framing verified live [A]. */
        wr32(USIF2_BASE + USIF2_OFF_MRPS_CTRL, 1U);
        wr32(USIF2_BASE + USIF2_OFF_TPS_CTRL, 1U);
        wr32(USIF2_BASE + USIF2_OFF_TXD, (uint32_t)out_b);
        mmio_barrier();

        /* Wait until TX FIFO occupancy (bits[23:16] of +0x44) drains to 0. */
        uint32_t spin;
        for (spin = 0U; spin < USIF2_XFER_TIMEOUT_SPINS; spin++) {
            uint32_t st = rd32(USIF2_BASE + USIF2_OFF_FIFO_STAT_ALT);
            if (((st >> 16) & 0xFFU) == 0U) {
                break;
            }
        }
        if (spin == USIF2_XFER_TIMEOUT_SPINS) {
            return WIFI_ERR_TIMEOUT;
        }

        /* Always drain RX FIFO byte so back-to-back TX/RX calls stay aligned. */
        for (spin = 0U; spin < USIF2_XFER_TIMEOUT_SPINS; spin++) {
            uint32_t st = rd32(USIF2_BASE + USIF2_OFF_FIFO_STAT_ALT);
            if ((st & 0xFFU) != 0U) {
                uint8_t in_b = (uint8_t)(rd32(USIF2_BASE + USIF2_OFF_RXD) & 0xFFU);
                if (rx != NULL) {
                    rx[i] = in_b;
                }
                break;
            }
        }
        if (spin == USIF2_XFER_TIMEOUT_SPINS) {
            return WIFI_ERR_TIMEOUT;
        }
    }
    return WIFI_OK;
}

void wifi_ar6k_cs_set(int active_low) {
    wr32(WIFI_PCL_USIF2_54, active_low ? WIFI_PCL54_USIF2_CS_LOW : WIFI_PCL54_USIF2_CS_HI);
    mmio_barrier();
}

int wifi_ar6k_reg_read(uint16_t reg, uint16_t *out_val) {
    if (out_val == NULL) {
        return WIFI_ERR_INVAL;
    }
    uint16_t cmd = (uint16_t)(AR6K_SPI_CMD_READ_INT | (reg & 0x3FFFU));
    uint8_t tx[4] = { (uint8_t)(cmd >> 8), (uint8_t)(cmd & 0xFFU), 0U, 0U };
    uint8_t rx[4] = { 0U, 0U, 0U, 0U };
    wifi_ar6k_cs_set(1);
    int rc = wifi_usif2_spi_xfer(tx, rx, 4U);
    wifi_ar6k_cs_set(0);
    if (rc != WIFI_OK) {
        return rc;
    }
    *out_val = (uint16_t)(((uint16_t)rx[2] << 8) | rx[3]);
    return WIFI_OK;
}

int wifi_ar6k_reg_write(uint16_t reg, uint16_t val) {
    uint16_t cmd = (uint16_t)(AR6K_SPI_CMD_WRITE_INT | (reg & 0x3FFFU));
    uint8_t tx[4] = {
        (uint8_t)(cmd >> 8), (uint8_t)(cmd & 0xFFU),
        (uint8_t)(val >> 8), (uint8_t)(val & 0xFFU)
    };
    uint8_t rx[4] = { 0U, 0U, 0U, 0U };
    wifi_ar6k_cs_set(1);
    int rc = wifi_usif2_spi_xfer(tx, rx, 4U);
    wifi_ar6k_cs_set(0);
    return rc;
}

static int ar6k_wait_host_access_done(void) {
    /* CODE c36738..c36770: poll SPI_STATUS (0x0500) bit 0 = HOST_ACCESS_DONE. */
    for (uint32_t i = 0U; i < 200U; i++) {
        uint16_t st = 0U;
        int rc = wifi_ar6k_reg_read(AR6K_SPI_REG_STATUS, &st);
        if (rc != WIFI_OK) {
            return rc;
        }
        if ((st & AR6K_SPI_STATUS_HOST_ACCESS_DONE) != 0U) {
            return WIFI_OK;
        }
    }
    return WIFI_ERR_TIMEOUT;
}

int wifi_ar6k_ext_read(uint16_t ext_addr, uint8_t *buf, uint32_t len) {
    if (buf == NULL || len == 0U || len > 32U) {
        return WIFI_ERR_INVAL;
    }
    int rc = wifi_ar6k_reg_write(AR6K_SPI_REG_HOST_BSZ, (uint16_t)len);
    if (rc != WIFI_OK) {
        return rc;
    }
    /* CODE c366fc..c36724: READ -> ENABLE (0x8000) | DIR_READ (0x0000) | addr. */
    uint16_t cfg = (uint16_t)(AR6K_SPI_HOST_CFG_ENABLE | (ext_addr & 0x3FFFU));
    rc = wifi_ar6k_reg_write(AR6K_SPI_REG_HOST_CFG, cfg);
    if (rc != WIFI_OK) {
        return rc;
    }
    rc = ar6k_wait_host_access_done();
    if (rc != WIFI_OK) {
        return rc;
    }

    /* CODE c39660: stream bytes from HOST_CTRL_RD_PORT (0xC800 = READ_INT | 0x0800). */
    uint8_t tx[34];
    uint8_t rx[34];
    uint16_t cmd = (uint16_t)(AR6K_SPI_CMD_READ_INT | AR6K_SPI_REG_HOST_RD);
    tx[0] = (uint8_t)(cmd >> 8);
    tx[1] = (uint8_t)(cmd & 0xFFU);
    for (uint32_t i = 0U; i < len; i++) {
        tx[2U + i] = 0U;
    }
    wifi_ar6k_cs_set(1);
    rc = wifi_usif2_spi_xfer(tx, rx, 2U + len);
    wifi_ar6k_cs_set(0);
    if (rc != WIFI_OK) {
        return rc;
    }
    for (uint32_t i = 0U; i < len; i++) {
        buf[i] = rx[2U + i];
    }
    /* CODE c36950..c3695c: clear HOST_CTRL_WR_DONE | HOST_CTRL_RD_DONE (0x0300). */
    return wifi_ar6k_reg_write(AR6K_SPI_REG_INTR_CAUSE, AR6K_SPI_INTR_HOST_CTRL_DONE);
}

int wifi_ar6k_ext_write(uint16_t ext_addr, const uint8_t *buf, uint32_t len) {
    if (buf == NULL || len == 0U || len > 32U) {
        return WIFI_ERR_INVAL;
    }
    int rc = wifi_ar6k_reg_write(AR6K_SPI_REG_HOST_BSZ, (uint16_t)len);
    if (rc != WIFI_OK) {
        return rc;
    }

    /* CODE c36698: preload bytes into HOST_CTRL_WR_PORT (0x4A00 = WRITE_INT | 0x0A00). */
    uint8_t tx[34];
    uint8_t rx[34];
    uint16_t cmd = (uint16_t)(AR6K_SPI_CMD_WRITE_INT | AR6K_SPI_REG_HOST_WR);
    tx[0] = (uint8_t)(cmd >> 8);
    tx[1] = (uint8_t)(cmd & 0xFFU);
    for (uint32_t i = 0U; i < len; i++) {
        tx[2U + i] = buf[i];
    }
    wifi_ar6k_cs_set(1);
    rc = wifi_usif2_spi_xfer(tx, rx, 2U + len);
    wifi_ar6k_cs_set(0);
    if (rc != WIFI_OK) {
        return rc;
    }

    /* CODE c366fc: WRITE -> ENABLE (0x8000) | DIR_WRITE (0x4000) | addr. */
    uint16_t cfg = (uint16_t)(AR6K_SPI_HOST_CFG_ENABLE |
                              AR6K_SPI_HOST_CFG_DIR_WR |
                              (ext_addr & 0x3FFFU));
    rc = wifi_ar6k_reg_write(AR6K_SPI_REG_HOST_CFG, cfg);
    if (rc != WIFI_OK) {
        return rc;
    }
    rc = ar6k_wait_host_access_done();
    if (rc != WIFI_OK) {
        return rc;
    }
    return wifi_ar6k_reg_write(AR6K_SPI_REG_INTR_CAUSE, AR6K_SPI_INTR_HOST_CTRL_DONE);
}

int wifi_ar6k_dma_read(uint16_t ext_addr, uint8_t *buf, uint32_t len) {
    if (buf == NULL || len == 0U || len > 2048U) {
        return WIFI_ERR_INVAL;
    }
    /* Stock DoDMA (CODE c36964): DMA_SIZE (0x0100) = len, then READ_EXT (0x8000 | addr). */
    int rc = wifi_ar6k_reg_write(AR6K_SPI_REG_DMA_SIZE, (uint16_t)len);
    if (rc != WIFI_OK) {
        return rc;
    }
    uint16_t cmd = (uint16_t)(AR6K_SPI_CMD_READ_EXT | (ext_addr & 0x3FFFU));
    uint8_t hdr[2] = { (uint8_t)(cmd >> 8), (uint8_t)(cmd & 0xFFU) };
    wifi_ar6k_cs_set(1);
    rc = wifi_usif2_spi_xfer(hdr, NULL, 2U);
    if (rc == WIFI_OK) {
        rc = wifi_usif2_spi_xfer(NULL, buf, len);
    }
    wifi_ar6k_cs_set(0);
    return rc;
}

int wifi_ar6k_dma_write(uint16_t ext_addr, const uint8_t *buf, uint32_t len) {
    if (buf == NULL || len == 0U || len > 2048U) {
        return WIFI_ERR_INVAL;
    }
    /* Stock c37240: ensure WRBUF_SPC_AVA (0x0200) >= len + 5 before DMA write.
     * Sleep 1 ms only when WRBUF is actually full (up to 500 ms for LZ77). */
    uint32_t need = len + 5U;
    uint32_t spins;
    for (spins = 0U; spins < 500U; spins++) {
        uint16_t avail = 0U;
        int rc = wifi_ar6k_reg_read(AR6K_SPI_REG_WRBUF_SPC, &avail);
        if (rc != WIFI_OK) {
            return rc;
        }
        if ((uint32_t)avail >= need && avail != 0xFFFFU) {
            break;
        }
        platform_mdelay(1U);
    }
    if (spins == 500U) {
        return WIFI_ERR_TIMEOUT;
    }

    int rc = wifi_ar6k_reg_write(AR6K_SPI_REG_DMA_SIZE, (uint16_t)len);
    if (rc != WIFI_OK) {
        return rc;
    }
    uint16_t cmd = (uint16_t)(AR6K_SPI_CMD_WRITE_EXT | (ext_addr & 0x3FFFU));
    uint8_t hdr[2] = { (uint8_t)(cmd >> 8), (uint8_t)(cmd & 0xFFU) };
    wifi_ar6k_cs_set(1);
    rc = wifi_usif2_spi_xfer(hdr, NULL, 2U);
    if (rc == WIFI_OK) {
        rc = wifi_usif2_spi_xfer(buf, NULL, len);
    }
    wifi_ar6k_cs_set(0);
    return rc;
}

int wifi_ar6k_bmi_get_target_info(uint32_t *out_ver, uint32_t *out_type, uint32_t *out_raw0) {
    /* BMI_GET_TARGET_INFO = 8 (u32le) via DoDMA to MBOX0 end (0x0FFC) [A]. */
    const uint8_t req[4] = { 0x08U, 0x00U, 0x00U, 0x00U };
    int rc = wifi_ar6k_dma_write(0x0FFCU, req, 4U);
    if (rc != WIFI_OK) {
        return rc;
    }

    uint8_t resp[16];
    for (uint32_t i = 0U; i < sizeof(resp); i++) {
        resp[i] = 0U;
    }
    uint32_t w0 = 0U;
    /* Give AR6005G ROM a short window to push the BMI response word. */
    for (uint32_t tries = 0U; tries < 8U; tries++) {
        platform_mdelay(tries == 0U ? 5U : 2U);
        rc = wifi_ar6k_dma_read(0x0FFCU, resp, 4U);
        if (rc != WIFI_OK) {
            return rc;
        }
        w0 = (uint32_t)resp[0] | ((uint32_t)resp[1] << 8) |
             ((uint32_t)resp[2] << 16) | ((uint32_t)resp[3] << 24);
        if (w0 != 0U) {
            break;
        }
    }
    if (out_raw0 != NULL) {
        *out_raw0 = w0;
    }

    if (w0 == 0xFFFFFFFFU) {
        /* AR6003+ TARGET_VERSION_SENTINAL: read byte_count + version + type (0x0FF4) [A]. */
        platform_mdelay(1U);
        rc = wifi_ar6k_dma_read(0x0FF4U, resp, 12U);
        if (rc != WIFI_OK) {
            return rc;
        }
        if (out_ver != NULL) {
            *out_ver = (uint32_t)resp[4] | ((uint32_t)resp[5] << 8) |
                       ((uint32_t)resp[6] << 16) | ((uint32_t)resp[7] << 24);
        }
        if (out_type != NULL) {
            *out_type = (uint32_t)resp[8] | ((uint32_t)resp[9] << 8) |
                        ((uint32_t)resp[10] << 16) | ((uint32_t)resp[11] << 24);
        }
    } else {
        if (out_ver != NULL) {
            *out_ver = w0;
        }
        if (out_type != NULL) {
            *out_type = 0U;
        }
    }
    return WIFI_OK;
}

int wifi_ar6k_power_up(uint32_t bgr_div) {
    if (board_power_has_gpo_handler()) {
        if (board_gpo_set(BOARD_GPO_RAIL_MASTER | BOARD_GPO_RAIL_GPO2,
                          BOARD_GPO_USER_WIFI, 1) != 0) {
            return WIFI_ERR_IO;
        }
    } else {
        uint8_t reg = WIFI_PMU_REG_GPO;
        uint8_t gpo = 0U;
        if (i2c_write_read(I2C_BUS_PMU, WIFI_PMU_I2C_ADDR, &reg, 1U, &gpo, 1U) != I2C_OK) {
            return WIFI_ERR_IO;
        }
        uint8_t buf[2] = {
            WIFI_PMU_REG_GPO,
            (uint8_t)(gpo | WIFI_PMU_GPO_MASTER_EN | WIFI_PMU_GPO2_WLAN_EN)
        };
        if (i2c_write(I2C_BUS_PMU, WIFI_PMU_I2C_ADDR, buf, 2U) != I2C_OK) {
            return WIFI_ERR_IO;
        }
    }
    platform_mdelay(20U);

    int rc = wifi_usif2_spi_init(bgr_div);
    if (rc != WIFI_OK) {
        return rc;
    }
    wifi_usif2_set_pinmux(1);

    /* Pulse DIF_D8 (PCL[39] 0xE48000BC) LOW -> HIGH to release AR6005G reset. */
    wr32(WIFI_PCL_WLAN_RESET_39, WIFI_PCL39_RESET_LOW);
    mmio_barrier();
    platform_mdelay(10U);
    wr32(WIFI_PCL_WLAN_RESET_39, WIFI_PCL39_RESET_HI);
    mmio_barrier();
    platform_mdelay(50U);

    /* Stock HcdInitialize (CODE c34cf8..c34f3c, c37548) & live GT-S5222 [A]:
     * 8-bit mode (0x0080, no byte swap) verified for DoDMA BMI_GET_TARGET_INFO. */
    rc = wifi_ar6k_reg_write(AR6K_SPI_REG_CONFIG, AR6K_SPI_CFG_IO_ENABLE);
    if (rc != WIFI_OK) {
        return rc;
    }
    uint16_t wrbuf = 0U;
    rc = wifi_ar6k_reg_read(AR6K_SPI_REG_WRBUF_SPC, &wrbuf);
    if (rc != WIFI_OK || wrbuf < AR6K_SPI_WRBUF_MIN_INIT || wrbuf == 0xFFFFU) {
        return (rc != WIFI_OK) ? rc : WIFI_ERR_IO;
    }
    rc = wifi_ar6k_reg_write(AR6K_SPI_REG_WRBUF_WM, 0x0000U);
    if (rc != WIFI_OK) {
        return rc;
    }
    rc = wifi_ar6k_reg_write(AR6K_SPI_REG_INTR_CAUSE, AR6K_SPI_INTR_INIT_CLEAR);
    if (rc != WIFI_OK) {
        return rc;
    }
    rc = wifi_ar6k_reg_write(AR6K_SPI_REG_INTR_EN, AR6K_SPI_INTR_ERR_MASK);
    if (rc != WIFI_OK) {
        return rc;
    }
    platform_mdelay(10U);

    return WIFI_OK;
}

int wifi_ar6k_power_down(void) {
    wifi_ar6k_cs_set(0);
    wifi_usif2_set_pinmux(0);
    wr32(WIFI_PCL_WLAN_RESET_39, WIFI_PCL39_RESET_LOW);
    mmio_barrier();

    if (board_power_has_gpo_handler()) {
        if (board_gpo_set(BOARD_GPO_RAIL_MASTER | BOARD_GPO_RAIL_GPO2,
                          BOARD_GPO_USER_WIFI, 0) != 0) {
            return WIFI_ERR_IO;
        }
    } else {
        uint8_t reg = WIFI_PMU_REG_GPO;
        uint8_t gpo = 0U;
        if (i2c_write_read(I2C_BUS_PMU, WIFI_PMU_I2C_ADDR, &reg, 1U, &gpo, 1U) != I2C_OK) {
            return WIFI_ERR_IO;
        }
        uint8_t buf[2] = {
            WIFI_PMU_REG_GPO,
            (uint8_t)((gpo | WIFI_PMU_GPO_MASTER_EN) & ~WIFI_PMU_GPO2_WLAN_EN)
        };
        if (i2c_write(I2C_BUS_PMU, WIFI_PMU_I2C_ADDR, buf, 2U) != I2C_OK) {
            return WIFI_ERR_IO;
        }
    }
    return WIFI_OK;
}

/* ---- struct wifi_ops backend wrapping live PMB8815 USIF2 + AR6005G DoDMA ---- */

static int ar6k_ops_power_on(void *ctx) {
    (void)ctx;
    return wifi_ar6k_power_up(16U);
}

static int ar6k_ops_power_off(void *ctx) {
    (void)ctx;
    return wifi_ar6k_power_down();
}

static uint8_t  s_bmi_use_c450 = 0U;
static uint32_t s_bmi_rx_fb    = 0U;
static uint8_t  s_mbox_tx_pad[2048];

static int ar6k_wait_bmi_credit(void) {
    /* Match stock BMISend (CODE c43908..c43994) [B]: poll COUNT_DEC[4] (0x0450). */
    for (uint32_t i = 0U; i < 500U; i++) {
        uint8_t b[4] = { 0U, 0U, 0U, 0U };
        int rc = wifi_ar6k_ext_read(COUNT_DEC_BMI_CREDIT_ADDR, b, 4U);
        if (rc != WIFI_OK) {
            return rc;
        }
        if (b[0] != 0U) {
            return WIFI_OK;
        }
        platform_mdelay(1U);
    }
    return WIFI_ERR_TIMEOUT;
}

static int ar6k_ops_bmi_write(void *ctx, const uint8_t *buf, uint32_t len) {
    (void)ctx;
    if (len == 0U || len > 0x800U) {
        return WIFI_ERR_INVAL;
    }
    if (s_bmi_use_c450 != 0U) {
        int rc = ar6k_wait_bmi_credit();
        if (rc != WIFI_OK) {
            return rc;
        }
    }
    return wifi_ar6k_dma_write((uint16_t)(0x1000U - len), buf, len);
}

static int ar6k_ops_bmi_read(void *ctx, uint8_t *buf, uint32_t len) {
    (void)ctx;
    if (len == 0U || len > 0x800U) {
        return WIFI_ERR_INVAL;
    }
    /* Match stock BMIRecv (CODE c40fe0..c41108) [B]: poll RDBUF_AVA (0x0300) >= 4
     * or HOST_INT_STATUS (0x0400) bit 0 before issuing DoDMA, avoiding MBOX0
     * underflow reads on legitimate 0x00000000 words! */
    uint32_t need = (len < 4U) ? len : 4U;
    for (uint32_t i = 0U; i < 200U; i++) {
        uint16_t avail = 0U;
        if (wifi_ar6k_reg_read(AR6K_SPI_REG_RDBUF_AVA, &avail) == WIFI_OK &&
            avail >= need && avail != 0xFFFFU) {
            return wifi_ar6k_dma_read((uint16_t)(0x1000U - len), buf, len);
        }
        uint8_t hs[4] = { 0U, 0U, 0U, 0U };
        if (wifi_ar6k_ext_read(HOST_INT_STATUS_ADDRESS, hs, 4U) == WIFI_OK &&
            (hs[0] & 1U) != 0U) {
            return wifi_ar6k_dma_read((uint16_t)(0x1000U - len), buf, len);
        }
        platform_mdelay(1U);
    }
    /* Fallback: single delayed read (no multi-read underflow loop). */
    s_bmi_rx_fb++;
    platform_mdelay(5U);
    return wifi_ar6k_dma_read((uint16_t)(0x1000U - len), buf, len);
}

static int ar6k_ops_mbox_write(void *ctx, uint8_t mbox, const uint8_t *buf, uint32_t len) {
    (void)ctx;
    if (mbox > 3U || buf == NULL || len == 0U || len > 2048U) {
        return WIFI_ERR_INVAL;
    }
    /* Match stock DevSendPacket (0x41322EC0) + HIFReadWrite (sub_4008C3DC) [B]:
     * pad MBOX writes to 4-byte block size and end-align within the 2 KiB window. */
    uint32_t plen = (len + (HIF_SPI_MBOX_BLOCK_SIZE - 1U)) & ~(HIF_SPI_MBOX_BLOCK_SIZE - 1U);
    if (plen > sizeof(s_mbox_tx_pad)) {
        return WIFI_ERR_INVAL;
    }
    const uint8_t *src = buf;
    if (plen != len) {
        for (uint32_t i = 0U; i < len; i++) {
            s_mbox_tx_pad[i] = buf[i];
        }
        for (uint32_t i = len; i < plen; i++) {
            s_mbox_tx_pad[i] = 0U;
        }
        src = s_mbox_tx_pad;
    }
    uint16_t end = (uint16_t)(HIF_MBOX_START_ADDR((uint16_t)mbox) + HIF_MBOX_WIDTH);
    return wifi_ar6k_dma_write((uint16_t)(end - plen), src, plen);
}

static int ar6k_ops_mbox_read(void *ctx, uint8_t mbox, uint8_t *buf, uint32_t cap, uint32_t *out_len) {
    (void)ctx;
    if (mbox > 3U || buf == NULL || cap < HTC_HDR_LENGTH) {
        return WIFI_ERR_INVAL;
    }
    if (out_len != NULL) {
        *out_len = 0U;
    }
    /* Match stock DevPollMboxMsgRecv (0x4137F5DC) + DevRecvPacket (0x41322D74)
     * + HIFReadWrite (sub_4008C3DC) [B]: read 0x0400..0x040B first, and always
     * fall back to RDBUF_BYTE_AVA (0x0300) if lookahead is not latched (matching
     * the live-verified HEAD path; early-returning on hdr[5]==0 drops queued
     * MBOX0 events such as WMI_BSSINFO / WMI_SCAN_COMPLETE / WMI_CONNECT). */
    uint8_t hdr[12];
    for (uint32_t i = 0U; i < sizeof(hdr); i++) {
        hdr[i] = 0U;
    }
    uint16_t start = (uint16_t)HIF_MBOX_START_ADDR((uint16_t)mbox);
    int rc = wifi_ar6k_ext_read(HOST_INT_STATUS_ADDRESS, hdr, sizeof(hdr));
    if (rc == WIFI_OK &&
        (hdr[0] & (1U << mbox)) != 0U &&
        (hdr[5] & (1U << mbox)) != 0U) {
        uint16_t payld_len = (uint16_t)((uint16_t)hdr[10] | ((uint16_t)hdr[11] << 8));
        uint32_t total = (uint32_t)HTC_HDR_LENGTH + payld_len;
        uint32_t plen = (total + (HIF_SPI_MBOX_BLOCK_SIZE - 1U)) & ~(HIF_SPI_MBOX_BLOCK_SIZE - 1U);
        if (plen > cap) {
            /* Cross-check RDBUF_BYTE_AVA (0x0300) before aborting: stale or
             * corrupt lookahead bytes must not permanently wedge MBOX0 with
             * WIFI_ERR_NOMEM (-6). */
            uint16_t avail = 0U;
            int rrc = wifi_ar6k_reg_read(AR6K_SPI_REG_RDBUF_AVA, &avail);
            if (rrc != WIFI_OK) {
                return rrc;
            }
            if (avail == 0U || avail == 0xFFFFU) {
                return WIFI_OK;
            }
            if (avail <= cap) {
                uint32_t rlen = ((uint32_t)avail + (HIF_SPI_MBOX_BLOCK_SIZE - 1U)) &
                                ~(HIF_SPI_MBOX_BLOCK_SIZE - 1U);
                if (rlen > cap) {
                    rlen = cap & ~(HIF_SPI_MBOX_BLOCK_SIZE - 1U);
                }
                if (rlen < HTC_HDR_LENGTH) {
                    return WIFI_OK;
                }
                rc = wifi_ar6k_dma_read(start, buf, rlen);
                if (rc == WIFI_OK && out_len != NULL) {
                    *out_len = rlen;
                }
                return rc;
            }
            /* Truly oversized frame: drain up to 8*cap bytes to unwedge MBOX0. */
            uint32_t rem = avail;
            for (uint32_t chunk_i = 0U; chunk_i < 8U && rem > 0U; chunk_i++) {
                uint32_t dlen = (rem < cap) ? rem : cap;
                dlen = (dlen + (HIF_SPI_MBOX_BLOCK_SIZE - 1U)) &
                       ~(HIF_SPI_MBOX_BLOCK_SIZE - 1U);
                if (dlen > cap) {
                    dlen = cap & ~(HIF_SPI_MBOX_BLOCK_SIZE - 1U);
                }
                if (dlen == 0U) {
                    break;
                }
                if (wifi_ar6k_dma_read(start, buf, dlen) != WIFI_OK) {
                    break;
                }
                rem = (rem > dlen) ? (rem - dlen) : 0U;
            }
            return WIFI_ERR_NOMEM;
        }
        rc = wifi_ar6k_dma_read(start, buf, plen);
        if (rc == WIFI_OK && out_len != NULL) {
            *out_len = total;
        }
        return rc;
    }

    uint16_t avail = 0U;
    rc = wifi_ar6k_reg_read(AR6K_SPI_REG_RDBUF_AVA, &avail);
    if (rc != WIFI_OK) {
        return rc;
    }
    if (avail == 0U || avail == 0xFFFFU) {
        return WIFI_OK;
    }
    uint32_t plen = (avail < cap) ? avail : cap;
    plen = (plen + (HIF_SPI_MBOX_BLOCK_SIZE - 1U)) & ~(HIF_SPI_MBOX_BLOCK_SIZE - 1U);
    if (plen > cap) {
        plen = cap & ~(HIF_SPI_MBOX_BLOCK_SIZE - 1U);
    }
    if (plen < HTC_HDR_LENGTH) {
        return WIFI_OK;
    }
    rc = wifi_ar6k_dma_read(start, buf, plen);
    if (rc == WIFI_OK && out_len != NULL) {
        *out_len = plen;
    }
    return rc;
}

int wifi_ar6k_enable_target_irqs(void) {
    /* Match stock DevEnableInterrupts (0x412E1CF0) [B]:
     *   0x0418 = 0xD1 (ERROR|CPU|COUNTER|MBOX0)
     *   0x0419 = 0x00 (CPU_INT_STATUS_ENABLE)
     *   0x041A = 0x03 (ERROR_STATUS_ENABLE)
     *   0x041B = 0x01 (COUNTER_INT_STATUS_ENABLE) */
    const uint8_t en[4] = { 0xD1U, 0x00U, 0x03U, 0x01U };
    return wifi_ar6k_ext_write(INT_STATUS_ENABLE_ADDRESS, en, 4U);
}

static void ar6k_ops_msleep(void *ctx, uint32_t ms) {
    (void)ctx;
    platform_mdelay(ms);
}

static const struct wifi_ops s_ar6k_ops = {
    .ctx          = NULL,
    .power_on     = ar6k_ops_power_on,
    .power_off    = ar6k_ops_power_off,
    .bmi_write    = ar6k_ops_bmi_write,
    .bmi_read     = ar6k_ops_bmi_read,
    .mbox_write   = ar6k_ops_mbox_write,
    .mbox_read    = ar6k_ops_mbox_read,
    .diag_read32  = NULL,
    .diag_write32 = NULL,
    .msleep       = ar6k_ops_msleep,
};

const struct wifi_ops *wifi_ar6k_get_ops(void) {
    return &s_ar6k_ops;
}

/*
 * Boot AR6005G (AR6003 HW 2.1.1, target_version=0x30000582) strictly from
 * SDRAM-embedded firmware (wifi_fw.c) — zero runtime OneNAND access.
 * Addresses verified against stock CODE c42858..c42c18 & c4409c..c44118 [B].
 */
#define AR6K_HW211_FW_LZ_ADDR      0x00001234U
#define AR6K_HW211_APP_START       0x00945E00U
#define AR6K_HW211_BDATA_EXT_ADDR  0x00542330U
#define AR6K_HW211_PATCH_ADDR      0x0057FEC8U
#define AR6K_HW211_HI_PATCH_PTR    0x00540618U
#define AR6K_HW211_BDATA_FALLBACK  0x00542800U

static int put_hi_u32(uint32_t addr, uint32_t val) {
    uint8_t b[4] = {
        (uint8_t)(val & 0xFFU), (uint8_t)((val >> 8) & 0xFFU),
        (uint8_t)((val >> 16) & 0xFFU), (uint8_t)((val >> 24) & 0xFFU)
    };
    return wifi_bmi_write(addr, b, 4U);
}

static uint32_t bmi_read_u32_safe(uint32_t addr) {
    uint8_t b[4] = { 0U, 0U, 0U, 0U };
    if (wifi_bmi_read(addr, b, 4U) != WIFI_OK) {
        return 0U;
    }
    return (uint32_t)b[0] | ((uint32_t)b[1] << 8) |
           ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
}

int wifi_ar6k_boot_fw(uint32_t mode, struct wifi_boot_diag *diag) {
    struct wifi_boot_diag d;
    d.stage = 0U; d.detail = 0U; d.ver = 0U; d.type = 0U;
    d.bd_addr = 0U; d.be_addr = 0U;
    d.cal_word0 = 0U; d.app_word0 = 0U; d.pat_word0 = 0U;
    d.r40c4 = 0U; d.r180c0 = 0U; d.r4028 = 0U; d.r4000 = 0U;
    d.hi_opt = 0U; d.hi_opt0 = 0U; d.hi_fail = 0U;
    d.r1c284 = 0U; d.int0400 = 0U; d.int0404 = 0U; d.int0408 = 0U;
    d.c450 = 0U; d.opt_s4 = 0U; d.opt_s5 = 0U;
    d.cal_ext = 0U; d.hi_app = 0U; d.hi_end = 0U;
    d.hi_blk_sz = 0U; d.hi_refclk = 0U; d.bmi_rx_fb = 0U;
    s_bmi_use_c450 = 0U;
    s_bmi_rx_fb = 0U;

    int rc = wifi_init(&s_ar6k_ops);
    if (rc != WIFI_OK) {
        goto fail;
    }
    (void)wifi_probe_usif(NULL);

    d.stage = 1U;
    rc = wifi_power_on();
    if (rc != WIFI_OK) {
        goto fail;
    }

    d.stage = 2U;
    struct ath6kl_bmi_target_info info;
    platform_mdelay(10U);
    {
        /* Read non-destructive COUNT[4] (0x0430), NOT read-to-dec COUNT_DEC[4] (0x0450)! */
        uint8_t cb[4] = { 0U, 0U, 0U, 0U };
        if (wifi_ar6k_ext_read(COUNT_BMI_CREDIT_ADDR, cb, 4U) == WIFI_OK) {
            d.c450 = (uint32_t)cb[0] | ((uint32_t)cb[1] << 8) |
                     ((uint32_t)cb[2] << 16) | ((uint32_t)cb[3] << 24);
            if (cb[0] != 0U) {
                s_bmi_use_c450 = 1U;
            }
        }
    }
    rc = wifi_bmi_get_target_info(&info);
    if (rc != WIFI_OK) {
        goto fail;
    }
    d.ver = info.version;
    d.type = info.type;
    d.detail = info.version;

    /* Read default hi_board_data pointer populated by AR6005G ROM. */
    d.stage = 3U;
    uint32_t bdata_addr = AR6K_HW211_BDATA_FALLBACK;
    uint32_t raw_bd = bmi_read_u32_safe(ATH6KL_AR6003_HI_START_ADDR + HI_OFF_BOARD_DATA);
    d.bd_addr = raw_bd;
    if (raw_bd >= 0x00500000U && raw_bd < 0x00580000U) {
        bdata_addr = raw_bd;
    }
    d.be_addr = bmi_read_u32_safe(ATH6KL_AR6003_HI_START_ADDR + HI_OFF_BOARD_EXT_DATA);
    d.detail = bdata_addr;

    /* Stock CODE c42220..c42800 & c44164 (target 0x30000582) [B]:
     *   - hi_serial_enable     (0x540614) = 0
     *   - hi_app_host_interest (0x540600) = 2
     *   - hi_option_flag       (0x540610) = 0x1201 | 0x40 = 0x1241
     *   - hi_end_RAM_reserve_sz(0x540668) = 0x1100
     *   - hi_option_flag2      (0x5406CC) = 1
     *   - save/set 0x180C0 |= 8, 0x40C4 |= 1 (do NOT touch 0x4000/0x4028)
     *   - AR6003 hw2.1.1 PLL/RTC (CODE c4426c..c442a8):
     *       0x1C284 = 0xF9104001 (ANALOG_PLL_REGISTER)
     *       0x04020 = 0x00000001
     *       0x040E0 = 0x00100000
     *   - 100 ms settle (CODE 0x4127c7f8) */
    (void)put_hi_u32(ATH6KL_AR6003_HI_START_ADDR + HI_OFF_SERIAL_ENABLE, 0U);
    (void)put_hi_u32(ATH6KL_AR6003_HI_START_ADDR + HI_OFF_APP_HOST_INTEREST, 2U);
    uint32_t opt_init = 0x00001241U;
    if (mode == 1U) {
        opt_init |= ATH6KL_OPTION_SLEEP_DISABLE;
    }
    (void)put_hi_u32(ATH6KL_AR6003_HI_START_ADDR + HI_OFF_OPTION_FLAG, opt_init);
    d.hi_opt0 = bmi_read_u32_safe(ATH6KL_AR6003_HI_START_ADDR + HI_OFF_OPTION_FLAG);
    (void)put_hi_u32(ATH6KL_AR6003_HI_START_ADDR + HI_OFF_END_RAM_RESERVE_SZ, 0x00001100U);
    (void)put_hi_u32(ATH6KL_AR6003_HI_START_ADDR + HI_OFF_OPTION_FLAG2, 0x00000001U);

    uint32_t saved_40c4 = 0U, saved_180c0 = 0U;
    int ok_40c4  = (wifi_bmi_reg_read(0x000040C4U, &saved_40c4) == WIFI_OK);
    int ok_180c0 = (wifi_bmi_reg_read(0x000180C0U, &saved_180c0) == WIFI_OK);
    (void)wifi_bmi_reg_read(0x00004028U, &d.r4028);
    (void)wifi_bmi_reg_read(0x00004000U, &d.r4000);
    (void)wifi_bmi_reg_read(0x0001C284U, &d.r1c284);
    d.r40c4 = saved_40c4; d.r180c0 = saved_180c0;
    if (ok_180c0) { (void)wifi_bmi_reg_write(0x000180C0U, saved_180c0 | 0x08U); }
    if (ok_40c4)  { (void)wifi_bmi_reg_write(0x000040C4U, saved_40c4 | 0x01U); }

    /* AR6003 hw2.1.1 Analog PLL & RTC clock setup (CODE c44258..c442ac) [B]. */
    rc = wifi_bmi_reg_write(0x0001C284U, 0xF9104001U);
    if (rc != WIFI_OK) {
        goto fail;
    }
    rc = wifi_bmi_reg_write(0x00004020U, 0x00000001U);
    if (rc != WIFI_OK) {
        goto fail;
    }
    rc = wifi_bmi_reg_write(0x000040E0U, 0x00100000U);
    if (rc != WIFI_OK) {
        goto fail;
    }
    platform_mdelay(100U);

    /* Upload Cal_6003_V3.bin (1024 B board data + 1024 B ext board data) from SDRAM.
     * Matches stock CODE c436d4..c43818 incl. hi_board_ext_data_config (0x5406B0 = 0x04000001). */
    d.stage = 4U;
    rc = wifi_bmi_write(AR6K_HW211_BDATA_EXT_ADDR,
                        wifi_fw_cal_6003_v3 + AR6003_BOARD_DATA_SZ,
                        AR6003_BOARD_EXT_DATA_SZ_V2);
    if (rc != WIFI_OK) {
        goto fail;
    }
    rc = put_hi_u32(ATH6KL_AR6003_HI_START_ADDR + HI_OFF_BOARD_EXT_DATA, AR6K_HW211_BDATA_EXT_ADDR);
    if (rc != WIFI_OK) {
        goto fail;
    }
    rc = put_hi_u32(ATH6KL_AR6003_HI_START_ADDR + HI_OFF_BOARD_EXT_DATA_CONFIG,
                    (AR6003_BOARD_EXT_DATA_SZ_V2 << 16) | 1U);
    if (rc != WIFI_OK) {
        goto fail;
    }
    rc = wifi_bmi_write(bdata_addr, wifi_fw_cal_6003_v3, AR6003_BOARD_DATA_SZ);
    if (rc != WIFI_OK) {
        goto fail;
    }
    rc = put_hi_u32(ATH6KL_AR6003_HI_START_ADDR + HI_OFF_BOARD_DATA_INITIALIZED, 1U);
    if (rc != WIFI_OK) {
        goto fail;
    }
    platform_mdelay(100U);
    d.cal_word0 = bmi_read_u32_safe(bdata_addr);
    d.cal_ext = bmi_read_u32_safe(AR6K_HW211_BDATA_EXT_ADDR);
    d.opt_s4 = bmi_read_u32_safe(ATH6KL_AR6003_HI_START_ADDR + HI_OFF_OPTION_FLAG);

    /* Stream athwlan.bin (AR6003 HW 2.1.1, 0x30000582) straight from SDRAM. */
    d.stage = 5U;
    d.detail = 0U;
    const uint8_t *fw_ptr = wifi_fw_athwlan;
    uint32_t fw_len = WIFI_FW_ATHWLAN_LEN;
    uint32_t lz_addr = AR6K_HW211_FW_LZ_ADDR;
    if (mode == 2U) {
        fw_ptr = wifi_fw_athwlan + 16U;
        fw_len = WIFI_FW_ATHWLAN_LEN - 16U;
        lz_addr = 0x00545000U;
    }
    rc = wifi_bmi_lz_stream_start(lz_addr);
    if (rc != WIFI_OK) {
        goto fail;
    }
    for (uint32_t off = 0U; off < fw_len; ) {
        uint32_t chunk = fw_len - off;
        if (chunk > (BMI_DATASZ_MAX - 8U)) {
            chunk = BMI_DATASZ_MAX - 8U;
        }
        d.detail = off;
        if ((chunk & 3U) != 0U) {
            /* Match stock my_download_binary (CODE c43e94..c43ee0) [B]:
             * zero-pad final partial dword to a 4-byte multiple. */
            uint8_t pad[BMI_DATASZ_MAX - 8U];
            uint32_t plen = (chunk + 3U) & ~3U;
            if (plen > sizeof(pad)) {
                plen = sizeof(pad);
            }
            for (uint32_t i = 0U; i < chunk; i++) {
                pad[i] = fw_ptr[off + i];
            }
            for (uint32_t i = chunk; i < plen; i++) {
                pad[i] = 0U;
            }
            rc = wifi_bmi_lz_data(pad, plen);
        } else {
            rc = wifi_bmi_lz_data(fw_ptr + off, chunk);
        }
        if (rc != WIFI_OK) {
            goto fail;
        }
        off += chunk;
    }
    d.detail = fw_len;
    rc = wifi_bmi_lz_stream_start(0U);
    if (rc != WIFI_OK) {
        goto fail;
    }
    platform_mdelay(100U);

    /* Read back first word at APP_START (0x00945E00) BEFORE BMI_DONE! */
    d.app_word0 = bmi_read_u32_safe(AR6K_HW211_APP_START);
    d.opt_s5 = bmi_read_u32_safe(ATH6KL_AR6003_HI_START_ADDR + HI_OFF_OPTION_FLAG);

    /* Set application entry point (normal network mode = 0x00945E00). */
    d.stage = 6U;
    rc = wifi_bmi_set_app_start(AR6K_HW211_APP_START);
    if (rc != WIFI_OK) {
        goto fail;
    }
    platform_mdelay(100U);

    /* Upload data.patch.hw3_0.bin (312 B) to 0x0057FEC8 & record in HI+0x18. */
    d.stage = 7U;
    if (mode != 3U) {
        rc = wifi_bmi_write(AR6K_HW211_PATCH_ADDR, wifi_fw_patch_hw3_0, WIFI_FW_PATCH_HW3_0_LEN);
        if (rc != WIFI_OK) {
            goto fail;
        }
        platform_mdelay(100U);
        rc = put_hi_u32(AR6K_HW211_HI_PATCH_PTR, AR6K_HW211_PATCH_ADDR);
        if (rc != WIFI_OK) {
            goto fail;
        }
        d.pat_word0 = bmi_read_u32_safe(AR6K_HW211_PATCH_ADDR);
    }

    /* Stock CODE c42c48..c42ca0 [B]: restore 0x40C4 & 0x180C0, keep ROM's
     * hi_refclk_hz for athwlan.bin in mode 0 (write 26 MHz only in mode 1).
     * Then match sub_4127C020 (called from ar6000_avail_ev 0x633886C4):
     * write hi_mbox_io_block_sz (0x54066C) = 4 for SPI transport! */
    d.hi_app = bmi_read_u32_safe(ATH6KL_AR6003_HI_START_ADDR + HI_OFF_APP_HOST_INTEREST);
    d.hi_end = bmi_read_u32_safe(ATH6KL_AR6003_HI_START_ADDR + HI_OFF_END_RAM_RESERVE_SZ);
    d.hi_opt = bmi_read_u32_safe(ATH6KL_AR6003_HI_START_ADDR + HI_OFF_OPTION_FLAG);
    d.hi_fail = bmi_read_u32_safe(ATH6KL_AR6003_HI_START_ADDR + 0x08U);
    d.hi_refclk = bmi_read_u32_safe(ATH6KL_AR6003_HI_START_ADDR + HI_OFF_REFCLK_HZ);
    d.bmi_rx_fb = s_bmi_rx_fb;
    if (ok_40c4)  { (void)wifi_bmi_reg_write(0x000040C4U, saved_40c4); }
    if (ok_180c0) { (void)wifi_bmi_reg_write(0x000180C0U, saved_180c0); }
    if (mode == 1U) {
        (void)put_hi_u32(ATH6KL_AR6003_HI_START_ADDR + HI_OFF_REFCLK_HZ, 26000000U);
        d.hi_refclk = 26000000U;
    }
    rc = put_hi_u32(ATH6KL_AR6003_HI_START_ADDR + HI_OFF_MBOX_IO_BLOCK_SZ, HIF_SPI_MBOX_BLOCK_SIZE);
    if (rc != WIFI_OK) {
        goto fail;
    }
    d.hi_blk_sz = bmi_read_u32_safe(ATH6KL_AR6003_HI_START_ADDR + HI_OFF_MBOX_IO_BLOCK_SZ);

    d.stage = 8U;
    rc = wifi_bmi_done();
    if (rc != WIFI_OK) {
        goto fail;
    }

    d.stage = 9U;
    (void)wifi_ar6k_reg_write(AR6K_SPI_REG_INTR_EN, 0x000FU);
    platform_mdelay(150U);
    rc = wifi_htc_start();
    {
        uint8_t ihdr[12];
        for (uint32_t i = 0U; i < sizeof(ihdr); i++) {
            ihdr[i] = 0U;
        }
        if (wifi_ar6k_ext_read(HOST_INT_STATUS_ADDRESS, ihdr, sizeof(ihdr)) == WIFI_OK) {
            d.int0400 = (uint32_t)ihdr[0] | ((uint32_t)ihdr[1] << 8) |
                        ((uint32_t)ihdr[2] << 16) | ((uint32_t)ihdr[3] << 24);
            d.int0404 = (uint32_t)ihdr[4] | ((uint32_t)ihdr[5] << 8) |
                        ((uint32_t)ihdr[6] << 16) | ((uint32_t)ihdr[7] << 24);
            d.int0408 = (uint32_t)ihdr[8] | ((uint32_t)ihdr[9] << 8) |
                        ((uint32_t)ihdr[10] << 16) | ((uint32_t)ihdr[11] << 24);
        }
    }
    if (rc != WIFI_OK) {
        goto fail;
    }
    (void)wifi_ar6k_enable_target_irqs();

    d.stage = 10U;
    rc = wifi_wait_wmi_ready(2000U);
    if (rc != WIFI_OK) {
        goto fail;
    }

    if (diag != NULL) {
        *diag = d;
    }
    return WIFI_OK;

fail:
    if (diag != NULL) {
        *diag = d;
    }
    return rc;
}
