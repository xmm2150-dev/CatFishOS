/*
 * sd.h - Standard SDHCI host controller driver (SDMMC1 @ 0xE1400000, ICU 96).
 *
 * Verified live on GT-S5222 hardware in PIO mode (4-bit / 24 MHz, SDXC v2).
 * Supports optional SDMA transfers (32-byte aligned bounce buffer with ARMv6
 * D-cache clean/invalidate) and storm-proof ICU 96 IRQ wait with WFI sleep.
 */
#ifndef CATFISHOS_SD_H
#define CATFISHOS_SD_H

#include <stdint.h>

#define SD_BLOCK_SIZE          512U
#define SD_BASE_CLK_FALLBACK   48000000U
#define SD_ICU_SRC             96U

/* Return codes */
#define SD_OK                  0
#define SD_ERR_ARG            -1
#define SD_ERR_NOCARD         -2
#define SD_ERR_TIMEOUT        -3
#define SD_ERR_CMD_CRC        -4
#define SD_ERR_CMD_ERR        -5
#define SD_ERR_DATA_ERR       -6
#define SD_ERR_RESET          -7
#define SD_ERR_CLK            -8
#define SD_ERR_UNSUP          -9
#define SD_ERR_STATE         -10

/* Response formats (match SDHCI_CMD_RESP_* encoding) */
#define SD_RESP_NONE           0U
#define SD_RESP_R2             1U /* 136-bit (CID/CSD) */
#define SD_RESP_R1             2U /* 48-bit */
#define SD_RESP_R1B            3U /* 48-bit with busy */
#define SD_RESP_R3             4U /* 48-bit, no CRC (OCR) */
#define SD_RESP_R6             5U /* 48-bit (RCA) */
#define SD_RESP_R7             6U /* 48-bit (CMD8) */

struct sd_regs {
    uint32_t sys_addr;
    uint32_t blk_size_cnt;
    uint32_t arg;
    uint32_t xfer_cmd;
    uint32_t resp[4];
    uint32_t present_state;
    uint32_t host_pwr_ctrl;
    uint32_t clk_to_rst;
    uint32_t int_status;
    uint32_t int_enable;
    uint32_t signal_enable;
    uint32_t capabilities;
    uint32_t capabilities1;
    uint32_t slot_ver;
    uint32_t scu_10b8;
    uint32_t scu_10bc;
    uint32_t scu_10c0;
    uint32_t scu_10c4;
    uint32_t scu_20a8;
    uint32_t pmu_afe_220;
    uint32_t pcl_11_16[6];
    uint32_t pcl_63;
};

struct sd_info {
    uint8_t  initialized;
    uint8_t  pinmux_on;
    uint8_t  is_v2;
    uint8_t  is_sdhc;
    uint8_t  bus_width;
    uint8_t  host_ver;
    uint16_t rca;
    uint32_t base_clk_hz;
    uint32_t cur_clk_hz;
    uint32_t ocr;
    uint32_t cid[4];
    uint32_t csd[4];
    uint32_t block_count;
    uint32_t last_int_stat;
    uint32_t last_pstate;
    uint8_t  last_cmd;
    uint8_t  vmmc_on;
    uint8_t  dma_mode;
    uint8_t  irq_mode;
    uint8_t  high_speed;
    uint8_t  acmd12_mode;
    uint8_t  card_present;
    uint32_t last_err;
};

struct sd_stats {
    uint32_t cmd_count;
    uint32_t rd_blocks;
    uint32_t wr_blocks;
    uint32_t pio_xfers;
    uint32_t dma_xfers;
    uint32_t irq_hits;
    uint32_t errors;
};

/* Kernel hook to sleep in WFI until (*flag & mask) != 0 or timeout_ms passes. */
typedef void (*sd_irq_wait_fn_t)(volatile const uint32_t *flag, uint32_t mask,
                                 uint32_t timeout_ms);

/* Strictly read-only register snapshot (SDHCI + SCU + PMU_AFE + PCL). */
void sd_probe(struct sd_regs *out);

/* Register IRQ wait hook (call from kernel boot before enabling IRQ mode). */
void sd_set_irq_wait(sd_irq_wait_fn_t fn);

/* ICU source 96 interrupt handler (ack + mask completed bits + latch). */
void sd_irq_handler(uint32_t src);

/* Enable/disable SDMA mode, ICU 96 IRQ mode, or Auto-CMD12. */
int  sd_set_dma_mode(int enable);
int  sd_set_irq_mode(int enable);
int  sd_set_acmd12_mode(int enable);

/* Switch card (CMD6) and host controller between Default and High Speed. */
int  sd_set_high_speed(int enable);

/* Read-only card presence check (PRESENT_STATE bit 16). */
int  sd_card_present(void);

/* Statistics accessors. */
void sd_get_stats(struct sd_stats *out);
void sd_reset_stats(void);

/* Save/apply or restore stock SDMMC1 PCL[11..16] and PCL[63] pinmux. */
void sd_set_pinmux(int on);

/* Toggle PMU_AFE +0x220 bits [17:14] (stock pmu_afe_ctrl(9, 12, on)). */
void sd_set_vmmc(int on);

/* Low-level SDHCI controller setup (SW_RESET_ALL, 3.3V, 400 kHz clk). */
int sd_hw_init(void);

/* Set SD clock frequency in Hz (rounds down via SDHCI divider). */
int sd_set_clk_hz(uint32_t target_hz);

/* Set bus width (1 or 4) on host controller only. */
int sd_host_set_width(uint8_t width);

/* Issue an arbitrary SD command (no data phase). */
int sd_raw_cmd(uint8_t cmd_idx, uint32_t arg, uint8_t resp_type,
               uint32_t resp_out[4]);

/* Full card initialization: CMD0, CMD8, ACMD41, CMD2, CMD3, CMD9, CMD7, CMD16. */
int sd_init(void);

/* Switch both card (ACMD6) and host controller to 1-bit or 4-bit mode. */
int sd_set_bus_width(uint8_t width);

/* PIO block read/write (512 B blocks). */
int sd_read_blocks(uint32_t lba, uint32_t count, void *buf);
int sd_write_blocks(uint32_t lba, uint32_t count, const void *buf);

/* Return cached controller and card state. */
void sd_get_info(struct sd_info *out);

/* Power down SDHCI bus power and clock; optionally restore PCL. */
void sd_deinit(int restore_pinmux);

/* Optional hook for unit tests or board reset. */
void sd_host_reset_state(void);

#endif /* CATFISHOS_SD_H */
