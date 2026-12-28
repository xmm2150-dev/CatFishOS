/*
 * wifi_hw.h - PMB8815 USIF2 (0xE1200000) SPI hardware layer for AR6005G WiFi.
 *
 * Register offsets verified against stock CODE sub_40209380..sub_40209480 and
 * docs/BOOTROM_RE_NOTES.md; live USIF2 probe confirmed on GT-S5222 (2026-12-24).
 * Schematic wiring verified from service manual pages 64-66:
 *   - WLAN_SPI_MISO : USIF2_RXD_MRST (ball J9)  -> PCL[51/52]
 *   - WLAN_SPI_MOSI : USIF2_TXD_MTSR (ball H10) -> PCL[51/52]
 *   - WLAN_SPI_CS   : USIF2_CTS_N    (ball J10) -> PCL[51/52]
 *   - WLAN_INT      : USIF2_RTS_N    (ball H9)  -> logical 0x0A / PCL[53] 0xE48000F4
 *   - WLAN_SPI_CLK  : DIGUP_CLK      (ball J13)
 *   - WLAN_RESET_N  : DIF_D8         (ball C1)
 *   - WLAN_PWR_EN_2 : MAX8985 U300 GPO2 (pin E4, I2C 0x25) -> U101 VWLAN 3.3V/1.8V
 *   - WLAN_PWR_EN   : UCP200 ball F10
 *   - ANT_SEL_B/C/E : driven directly by AR6005G (U100) to F100
 */
#ifndef CATFISHOS_WIFI_HW_H
#define CATFISHOS_WIFI_HW_H

#include <stdint.h>

#define USIF2_BASE              0xE1200000U
#define USIF2_OFF_CLC           0x000U /* WO CLC ctrl: 0x204=MOD_EN, 0x206=CONFIG, 0x205=RUN */
#define USIF2_OFF_STAT          0x004U /* CLC_CNT (bits[7:0]=RMC, CODE sub_4023441C sets 1) */
#define USIF2_OFF_CLC_CNT       0x004U
#define USIF2_OFF_ID            0x008U /* CLC_STAT: bit 0=RUN, bit 1=MODEN (sub_40166D42/4A) */
#define USIF2_OFF_CLC_STAT      0x008U
#define USIF2_OFF_SWCID         0x00CU

#define USIF2_CLC_MOD_EN        0x00000204U /* CODE sub_4023441C/sub_402326F4 (516) */
#define USIF2_CLC_RUN           0x00000205U /* MOD_EN | RUN_CTRL=1 */
#define USIF2_CLC_CONFIG        0x00000206U /* MOD_EN | RUN_CTRL=2 */
#define USIF2_CLC_STAT_RUN      (1U << 0)
#define USIF2_CLC_STAT_MODEN    (1U << 1)
/* True PMB8815 USIF register map (verified vs CODE sub_40209380..40209480,
 * sub_40233204, sub_40233C08, sub_40234A1C, sub_40235B60):
 *   +0x030 = FIFO_CFG   (sub_402093E4, SPI master = 0x88)
 *   +0x034 = FIFO_CTRL  (sub_40209408, 0x80=RX_FLUSH, 0x40=TX_FLUSH)
 *   +0x038 = MRPS_CTRL  (sub_40209454, max RX packet size, 0xFFF in RUN)
 *   +0x040 = TPS_CTRL   (sub_4020947C, TX packet size)
 *   +0x044 = FIFO_STAT  (bits[7:0]=RXFFS, bits[23:16]=TXFFS)
 *   +0x110 = MODE_CFG   (sub_40209448, bit 0=SYNC, bit 1=MA, |=0x0A03, &=~0x4500)
 *   +0x114 = PRTC_CFG   (sub_40209474, bits[4:0]=data bits, |=0x80 for SPI) */
#define USIF2_OFF_MODE_CFG      0x030U /* legacy name; actually FIFO_CFG (0x88 for SPI) */
#define USIF2_OFF_FIFO_CFG_TRUE 0x030U
#define USIF2_OFF_PRTC_CFG      0x034U /* legacy name; actually FIFO_CTRL (0x80/0x40) */
#define USIF2_OFF_FIFO_CTRL_34  0x034U
#define USIF2_OFF_MRPS_CTRL     0x038U
#define USIF2_OFF_TPS_CTRL      0x040U
#define USIF2_OFF_FIFO_STAT_ALT 0x044U
#define USIF2_OFF_IMSC          0x084U
#define USIF2_OFF_ICR           0x098U
#define USIF2_OFF_FIFO_CFG      0x104U
#define USIF2_OFF_FIFO_CTRL     0x10CU
#define USIF2_OFF_FIFO_STAT     0x110U /* legacy name; actually MODE_CFG (0x10806->0x10A07) */
#define USIF2_OFF_MODE_CFG_TRUE 0x110U
#define USIF2_OFF_TX_FIFO_CTRL  0x114U /* legacy name; actually PRTC_CFG (0x08->0x88) */
#define USIF2_OFF_PRTC_CFG_TRUE 0x114U
#define USIF2_OFF_CS_CFG        0x124U
#define USIF2_OFF_BRG_CFG       0x130U
#define USIF2_OFF_BGR           0x140U
#define USIF2_OFF_FDIV_CFG      0x144U
#define USIF2_OFF_TXD           0x40000U
#define USIF2_OFF_RXD           0x80000U

#define WIFI_PCL_USIF2_51       0xE48000ECU /* lid=112 m0=0x4001 (TX/MOSI), lid=113 m0=0x0010 (RX/MISO) */
#define WIFI_PCL_USIF2_52       0xE48000F0U /* lid=116 m0=0x4010 (CS/CTS), lid=117 m0=0x2001 (RTS) */
#define WIFI_PCL_WLAN_INT_53    0xE48000F4U /* lid=156 (gpio[0x0A]) m0=0x0003 */
#define WIFI_PCL_USIF2_54       0xE48000F8U /* lid=157 (0x9D) m0=0x2500 (CS low) / 0x2700 (CS high) */
#define WIFI_PCL_USIF2_61       0xE4800114U /* lid=114 m0=0x4044 (CODE sub_40233204) */
#define WIFI_PCL_WLAN_RESET_39  0xE48000BCU /* lid=178 (0xB2) DIF_D8 = WLAN_RESET_N (0x0500/0x0700) */

#define WIFI_PCL_GPIO_DEFAULT   0x0000C100U
#define WIFI_PCL51_USIF2_M0     0x00004001U
#define WIFI_PCL52_USIF2_M0     0x00004010U
#define WIFI_PCL53_WLAN_INT_M0  0x00000003U
#define WIFI_PCL54_USIF2_CS_LOW 0x00002500U
#define WIFI_PCL54_USIF2_CS_HI  0x00002700U
#define WIFI_PCL54_USIF2_CS_M0  WIFI_PCL54_USIF2_CS_HI /* idle CS high */
#define WIFI_PCL61_USIF2_CLK_M0 0x00004044U
#define WIFI_PCL39_RESET_LOW    0x00000500U
#define WIFI_PCL39_RESET_HI     0x00000700U

/* MAX8985 (I2C_BUS_PMU, 0x25) reg 0x0B: bit 4=en, bit 1=GPO1(PROX), bit 0=GPO2(WLAN_PWR_EN_2) */
#define WIFI_PMU_I2C_ADDR       0x25U
#define WIFI_PMU_REG_GPO        0x0BU
#define WIFI_PMU_GPO_MASTER_EN  (1U << 4)
#define WIFI_PMU_GPO2_WLAN_EN   (1U << 0)

/* AR6005G/AR6K SPI slave internal registers (live-verified on GT-S5222 [A])
 * Command bits: bit 15 = R/W (1=R, 0=W), bit 14 = INT/EXT (1=INT, 0=EXT). */
#define AR6K_SPI_CMD_READ_INT   0xC000U
#define AR6K_SPI_CMD_WRITE_INT  0x4000U
#define AR6K_SPI_CMD_READ_EXT   0x8000U
#define AR6K_SPI_CMD_WRITE_EXT  0x0000U
#define AR6K_SPI_REG_DMA_SIZE   0x0100U
#define AR6K_SPI_REG_WRBUF_SPC  0x0200U /* live: 0x0C5B (3,163 B) */
#define AR6K_SPI_REG_RDBUF_AVA  0x0300U /* live: 0x0000 */
#define AR6K_SPI_REG_CONFIG     0x0400U /* live: 0x0080 (8-bit, no swap) */
#define AR6K_SPI_REG_STATUS     0x0500U /* live: 0x0025 (DONE=bit0, CLK_ON=bit2) */
#define AR6K_SPI_REG_INTR_CAUSE 0x0C00U
#define AR6K_SPI_REG_INTR_EN    0x0D00U
#define AR6K_SPI_REG_HOST_BSZ   0x0600U /* HOST_CTRL_BYTE_SIZE (bit 6 = 0x40 fixed addr) */
#define AR6K_SPI_REG_HOST_CFG   0x0700U /* HOST_CTRL_CONFIG (CODE c366fc..c36724) */
#define AR6K_SPI_REG_HOST_RD    0x0800U /* HOST_CTRL_RD_PORT (CODE c39660: 0xC800) */
#define AR6K_SPI_REG_HOST_WR    0x0A00U /* HOST_CTRL_WR_PORT (CODE c36698: 0x4A00) */
#define AR6K_SPI_REG_WRBUF_WM   0x1300U /* CODE c37554: set 0 in HcdInitialize */

#define AR6K_SPI_WRBUF_MIN_INIT          0x0C5BU    /* CODE c34d64..c34d68 & live [A] */
#define AR6K_SPI_CFG_IO_ENABLE           0x0080U    /* CODE c34cfc: HcdInitialize 8-bit */
#define AR6K_SPI_CFG_DS_16               0x0006U    /* CODE c37484: 16-bit (mode=1 -> 0x86) */
#define AR6K_SPI_CFG_DS_32               0x0004U    /* CODE c37478: 32-bit (mode=3 -> 0x84) */
#define AR6K_SPI_STATUS_HOST_ACCESS_DONE (1U << 0)  /* CODE c3676c: tst r0, #1 */
#define AR6K_SPI_STATUS_CLK_MASK         0x0006U    /* CODE c36ad0: bits[2:1] */
#define AR6K_SPI_STATUS_CLK_ON           0x0004U    /* CODE c36ad4: cmp #4 */
#define AR6K_SPI_INTR_ERR_MASK           0x000EU    /* CODE c34f34: HcdInitialize */
#define AR6K_SPI_INTR_HOST_CTRL_WR_DONE  (1U << 8)  /* 0x0100 */
#define AR6K_SPI_INTR_HOST_CTRL_RD_DONE  (1U << 9)  /* 0x0200 */
#define AR6K_SPI_INTR_HOST_CTRL_DONE     0x0300U    /* CODE c36950: clear after RD/WR */
#define AR6K_SPI_INTR_INIT_CLEAR         0x0400U    /* CODE c37560: clear in HcdInitialize */
#define AR6K_SPI_HOST_CFG_ENABLE         (1U << 15) /* 0x8000, auto-clears when done */
#define AR6K_SPI_HOST_CFG_DIR_WR         (1U << 14) /* CODE c366fc: 0x4000=WRITE, 0=READ */
#define AR6K_SPI_HOST_BSZ_FIXED_ADDR     (1U << 6)  /* CODE c36650: 0x40=fixed addr */

struct wifi_usif2_regs {
    uint32_t clc;
    uint32_t stat;
    uint32_t id;
    uint32_t swcid;
    uint32_t mode_cfg;
    uint32_t prtc_cfg;
    uint32_t mrps_ctrl;
    uint32_t tps_ctrl;
    uint32_t fifo_stat_44;
    uint32_t imsc;
    uint32_t fifo_cfg;
    uint32_t fifo_ctrl;
    uint32_t fifo_stat_110;
    uint32_t tx_fifo_ctrl;
    uint32_t cs_cfg;
    uint32_t brg_cfg;
    uint32_t bgr;
    uint32_t fdiv_cfg;
    uint32_t pcl51;
    uint32_t pcl52;
    uint32_t pcl53_int;
    uint32_t pcl54;
    uint32_t pcl61;
};

/* Strictly read-only dump of USIF2 (0xE1200000) and WLAN PCL registers. */
void wifi_usif2_dump_regs(struct wifi_usif2_regs *out);

/* Opt-in USIF2 PCL muxing (enable!=0 applies CODE m0 values; 0 restores 0xC100). */
void wifi_usif2_set_pinmux(int enable);

/* Opt-in USIF2 synchronous 8-bit SPI master init & polled byte transfer. */
int  wifi_usif2_spi_init(uint32_t bgr_div);
int  wifi_usif2_spi_xfer(const uint8_t *tx, uint8_t *rx, uint32_t len);
/* Optional LE 32-bit word-packed burst mode matching stock CODE sub_40233C58.
 * Defaults to 0 (live-verified 1-byte MRPS=1/TPS=1 framing) until A/B tested. */
void wifi_usif2_set_burst(int enable);
int  wifi_usif2_get_burst(void);

/* Opt-in AR6005G power/reset sequencing, CS-framed internal regs, DoDMA & HOST_CTRL. */
void wifi_ar6k_cs_set(int active_low);
int  wifi_ar6k_reg_read(uint16_t reg, uint16_t *out_val);
int  wifi_ar6k_reg_write(uint16_t reg, uint16_t val);
int  wifi_ar6k_dma_read(uint16_t ext_addr, uint8_t *buf, uint32_t len);
int  wifi_ar6k_dma_write(uint16_t ext_addr, const uint8_t *buf, uint32_t len);
int  wifi_ar6k_ext_read(uint16_t ext_addr, uint8_t *buf, uint32_t len);
int  wifi_ar6k_ext_write(uint16_t ext_addr, const uint8_t *buf, uint32_t len);
struct wifi_boot_diag {
    uint32_t stage;
    uint32_t detail;
    uint32_t ver;
    uint32_t type;
    uint32_t bd_addr;
    uint32_t be_addr;
    uint32_t cal_word0;
    uint32_t app_word0;
    uint32_t pat_word0;
    uint32_t r40c4;
    uint32_t r180c0;
    uint32_t r4028;
    uint32_t r4000;
    uint32_t hi_opt;
    uint32_t hi_opt0;
    uint32_t hi_fail;
    uint32_t r1c284;
    uint32_t int0400;
    uint32_t int0404;
    uint32_t int0408;
    uint32_t c450;
    uint32_t opt_s4;
    uint32_t opt_s5;
    uint32_t cal_ext;
    uint32_t hi_app;
    uint32_t hi_end;
    uint32_t hi_blk_sz;
    uint32_t hi_refclk;
    uint32_t bmi_rx_fb;
};

int  wifi_ar6k_enable_target_irqs(void);
int  wifi_ar6k_bmi_get_target_info(uint32_t *out_ver, uint32_t *out_type, uint32_t *out_raw0);
int  wifi_ar6k_boot_fw(uint32_t mode, struct wifi_boot_diag *diag);
int  wifi_ar6k_power_up(uint32_t bgr_div);
int  wifi_ar6k_power_down(void);

struct wifi_ops;
const struct wifi_ops *wifi_ar6k_get_ops(void);

#endif /* CATFISHOS_WIFI_HW_H */
