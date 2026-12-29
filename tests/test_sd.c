/*
 * test_sd.c - Host ASan/UBSan test for the SDHCI driver (src/drivers/sd/sd.c).
 */
#include "mmio.h"
#include "sd.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define MOCK_SD_BLOCKS 8U

static uint32_t s_regs[0x100U / 4U];
static uint32_t s_scu[0x2100U / 4U];
static uint32_t s_pcl[0x100U];
static uint32_t s_afe_220;

static uint8_t  s_card_mem[MOCK_SD_BLOCKS * SD_BLOCK_SIZE];
static uint8_t  s_cmd6_buf[64];
static uint32_t s_cmd_buf_is_cmd6;
static uint32_t s_pio_off;
static uint32_t s_pio_end;
static int      s_pio_dir; /* 1=read, 2=write */
static uint32_t s_acmd_next;
static uint32_t s_acmd41_polls;
static uint32_t s_last_cmd;
static uint32_t s_last_arg;
static uint32_t s_last_xfer;
static uint32_t s_last_nblk;
static uint32_t s_dma_cmds;
static uint32_t s_inject_dma_int;
static uint32_t s_force_timeout;
static uint32_t s_force_crc;
static uint32_t s_force_r1b_hang;
static uint32_t s_defer_resp_irq;
static uint32_t s_last_sig_en;
static uint32_t s_irq_cb_hits;

static void mock_irq_wait(volatile const uint32_t *flag, uint32_t mask,
                          uint32_t timeout_ms) {
    (void)timeout_ms;
    /* Simulate ICU 96 firing immediately after host arming SIGNAL_ENABLE. */
    uint32_t sig = s_regs[0x38U / 4U];
    s_last_sig_en = sig;
    if (s_defer_resp_irq) {
        s_defer_resp_irq = 0U;
        s_regs[0x30U / 4U] |= (1U << 0);
    }
    if ((s_regs[0x30U / 4U] & sig) != 0U) {
        s_irq_cb_hits++;
        sd_irq_handler(96U);
    }
    assert((*flag & mask) != 0U);
}

static void mock_reset(void) {
    memset(s_regs, 0, sizeof(s_regs));
    memset(s_scu, 0, sizeof(s_scu));
    memset(s_pcl, 0, sizeof(s_pcl));
    memset(s_card_mem, 0, sizeof(s_card_mem));
    memset(s_cmd6_buf, 0, sizeof(s_cmd6_buf));
    s_cmd_buf_is_cmd6 = 0U;
    s_afe_220 = 0x1234U;
    s_pio_off = 0U;
    s_pio_end = 0U;
    s_pio_dir = 0;
    s_acmd_next = 0U;
    s_acmd41_polls = 0U;
    s_last_cmd = 0U;
    s_last_arg = 0U;
    s_last_xfer = 0U;
    s_last_nblk = 0U;
    s_dma_cmds = 0U;
    s_inject_dma_int = 0U;
    s_force_timeout = 0U;
    s_force_crc = 0U;
    s_force_r1b_hang = 0U;
    s_defer_resp_irq = 0U;
    s_last_sig_en = 0U;

    /* Host v3.00 (0x02), base clock 48 MHz (0x30 << 8), HS (bit 21), SDMA (bit 22). */
    s_regs[0x40U / 4U] = (48U << 8) | (1U << 21) | (1U << 22);
    s_regs[0xFCU / 4U] = (0x0002U << 16);
    /* Card inserted + stable */
    s_regs[0x24U / 4U] = (1U << 16) | (1U << 17);
    /* Pre-fill PCL with distinct values to check save/restore. */
    for (uint32_t i = 0U; i < 6U; i++) {
        s_pcl[11U + i] = 0xAAA0U + i;
    }
    s_pcl[63U] = 0x5555U;
    sd_host_reset_state();
}

static void handle_cmd_write(uint16_t cmd_reg) {
    uint32_t idx = (cmd_reg >> 8) & 0x3FU;
    uint32_t arg = s_regs[0x08U / 4U];
    uint32_t xfer = s_regs[0x0CU / 4U] & 0xFFFFU;
    uint32_t nblk = (s_regs[0x04U / 4U] >> 16) & 0xFFFFU;
    if (nblk == 0U) {
        nblk = 1U;
    }
    s_last_cmd = idx;
    s_last_arg = arg;
    s_last_xfer = xfer;
    s_last_nblk = nblk;

    if (s_force_timeout) {
        s_force_timeout = 0U;
        s_regs[0x30U / 4U] |= (1U << 15) | (1U << 16);
        return;
    }
    if (s_force_crc) {
        s_force_crc = 0U;
        s_regs[0x30U / 4U] |= (1U << 15) | (1U << 17);
        return;
    }

    if (!s_defer_resp_irq) {
        s_regs[0x30U / 4U] |= (1U << 0); /* response complete */
    }
    if (s_acmd_next) {
        s_acmd_next = 0U;
        if (idx == 41U) {
            s_acmd41_polls++;
            s_regs[0x10U / 4U] = (s_acmd41_polls >= 2U) ? 0xC0FF8000U : 0x00FF8000U;
            return;
        }
        if (idx == 6U) {
            s_regs[0x10U / 4U] = 0x00000900U;
            return;
        }
    }

    switch (idx) {
    case 0U:
        break;
    case 8U:
        s_regs[0x10U / 4U] = arg;
        break;
    case 55U:
        s_acmd_next = 1U;
        s_regs[0x10U / 4U] = 0x00000120U;
        break;
    case 2U:
        s_regs[0x10U / 4U] = 0x11223344U;
        s_regs[0x14U / 4U] = 0x55667788U;
        s_regs[0x18U / 4U] = 0x99AABBCCU;
        s_regs[0x1CU / 4U] = 0xDDEEFF00U;
        break;
    case 3U:
        s_regs[0x10U / 4U] = (0x1234U << 16) | 0x0500U;
        break;
    case 9U:
        /* CSD v2.0: CSD[127:8] shifted down 8 -> csd[3]>>22 == 1, C_SIZE at csd[1][29:8]. */
        s_regs[0x10U / 4U] = 0U;
        s_regs[0x14U / 4U] = (1023U << 8);
        s_regs[0x18U / 4U] = 0U;
        s_regs[0x1CU / 4U] = (1U << 22);
        break;
    case 6U:
        assert((s_regs[0x04U / 4U] & 0xFFFU) == 64U);
        assert((xfer & (1U << 4)) != 0U);
        memset(s_cmd6_buf, 0, sizeof(s_cmd6_buf));
        s_cmd6_buf[13] = 0x03U; /* group 1: DS + HS supported */
        s_cmd6_buf[16] = (uint8_t)(arg & 0x0FU);
        s_cmd_buf_is_cmd6 = 1U;
        s_pio_dir = 1;
        s_pio_off = 0U;
        s_pio_end = 64U;
        s_regs[0x10U / 4U] = 0x00000900U;
        s_regs[0x30U / 4U] |= (1U << 5); /* DATA_AVAIL */
        break;
    case 7U:
    case 12U:
    case 16U:
        s_regs[0x10U / 4U] = 0x00000900U;
        if (s_force_r1b_hang) {
            s_force_r1b_hang = 0U;
            s_regs[0x30U / 4U] &= ~(1U << 1); /* leave busy/data_end unasserted */
        } else {
            s_regs[0x30U / 4U] |= (1U << 1); /* transfer/busy complete */
        }
        break;
    case 17U:
    case 18U:
        assert((xfer & (1U << 4)) != 0U);
        if ((xfer & (1U << 0)) != 0U) {
            s_dma_cmds++;
            s_regs[0x30U / 4U] |= s_inject_dma_int ? (1U << 3) : (1U << 1);
            s_inject_dma_int = 0U;
            break;
        }
        assert(arg + nblk <= MOCK_SD_BLOCKS);
        s_cmd_buf_is_cmd6 = 0U;
        s_pio_dir = 1;
        s_pio_off = arg * SD_BLOCK_SIZE;
        s_pio_end = (arg + nblk) * SD_BLOCK_SIZE;
        s_regs[0x30U / 4U] |= (1U << 5); /* DATA_AVAIL */
        break;
    case 24U:
    case 25U:
        assert((xfer & (1U << 4)) == 0U);
        if ((xfer & (1U << 0)) != 0U) {
            s_dma_cmds++;
            s_regs[0x30U / 4U] |= (1U << 1);
            break;
        }
        assert(arg + nblk <= MOCK_SD_BLOCKS);
        s_cmd_buf_is_cmd6 = 0U;
        s_pio_dir = 2;
        s_pio_off = arg * SD_BLOCK_SIZE;
        s_pio_end = (arg + nblk) * SD_BLOCK_SIZE;
        s_regs[0x30U / 4U] |= (1U << 4); /* SPACE_AVAIL */
        break;
    default:
        s_regs[0x10U / 4U] = 0U;
        break;
    }
}

uint32_t host_mmio_rd32(uint32_t addr) {
    if (addr >= SDMMC_BASE && addr < SDMMC_BASE + 0x100U) {
        uint32_t off = addr - SDMMC_BASE;
        if (off == 0x20U && s_pio_dir == 1 && s_pio_off + 4U <= s_pio_end) {
            const uint8_t *src = s_cmd_buf_is_cmd6 ? s_cmd6_buf : s_card_mem;
            uint32_t v = (uint32_t)src[s_pio_off] |
                         ((uint32_t)src[s_pio_off + 1U] << 8) |
                         ((uint32_t)src[s_pio_off + 2U] << 16) |
                         ((uint32_t)src[s_pio_off + 3U] << 24);
            s_pio_off += 4U;
            if (s_pio_off >= s_pio_end) {
                s_pio_dir = 0;
                s_cmd_buf_is_cmd6 = 0U;
                s_regs[0x30U / 4U] |= (1U << 1); /* DATA_END */
            } else if ((s_pio_off % SD_BLOCK_SIZE) == 0U) {
                s_regs[0x30U / 4U] |= (1U << 5); /* DATA_AVAIL for next block */
            }
            return v;
        }
        return s_regs[off / 4U];
    }
    if (addr >= SCU_BASE && addr < SCU_BASE + 0x2100U) {
        return s_scu[(addr - SCU_BASE) / 4U];
    }
    if (addr >= PCL_ARRAY_BASE && addr < PCL_ARRAY_BASE + 0x100U * 4U) {
        return s_pcl[(addr - PCL_ARRAY_BASE) / 4U];
    }
    if (addr == PMU_AFE_BASE + 0x220U) {
        return s_afe_220;
    }
    return 0U;
}

void host_mmio_wr32(uint32_t addr, uint32_t val) {
    if (addr >= SDMMC_BASE && addr < SDMMC_BASE + 0x100U) {
        uint32_t off = addr - SDMMC_BASE;
        if (off == 0x20U && s_pio_dir == 2 && s_pio_off + 4U <= s_pio_end) {
            s_card_mem[s_pio_off]      = (uint8_t)(val & 0xFFU);
            s_card_mem[s_pio_off + 1U] = (uint8_t)((val >> 8) & 0xFFU);
            s_card_mem[s_pio_off + 2U] = (uint8_t)((val >> 16) & 0xFFU);
            s_card_mem[s_pio_off + 3U] = (uint8_t)((val >> 24) & 0xFFU);
            s_pio_off += 4U;
            if (s_pio_off >= s_pio_end) {
                s_pio_dir = 0;
                s_regs[0x30U / 4U] |= (1U << 1); /* DATA_END */
            } else if ((s_pio_off % SD_BLOCK_SIZE) == 0U) {
                s_regs[0x30U / 4U] |= (1U << 4); /* SPACE_AVAIL for next block */
            }
            return;
        }
        if (off == 0x2CU) {
            /* SW_RESET self-clears; INT_CLK_EN immediately sets INT_CLK_STABLE. */
            val &= ~(0xFFU << 24);
            if ((val & 1U) != 0U) {
                val |= 2U;
            }
            s_regs[off / 4U] = val;
            return;
        }
        if (off == 0x30U) {
            /* W1C INT_STATUS */
            s_regs[off / 4U] &= ~val;
            return;
        }
        if (off == 0x0CU) {
            s_regs[off / 4U] = val;
            handle_cmd_write((uint16_t)(val >> 16));
            return;
        }
        if (off == 0x00U && (s_regs[0x30U / 4U] & (1U << 3)) == 0U && s_dma_cmds > 0U) {
            /* Reloading DMA_ADDR after clearing DMA_INT finishes the transfer. */
            s_regs[0x30U / 4U] |= (1U << 1);
        }
        s_regs[off / 4U] = val;
        return;
    }
    if (addr >= PCL_ARRAY_BASE && addr < PCL_ARRAY_BASE + 0x100U * 4U) {
        s_pcl[(addr - PCL_ARRAY_BASE) / 4U] = val;
        return;
    }
    if (addr == PMU_AFE_BASE + 0x220U) {
        s_afe_220 = val;
    }
}

int main(void) {
    mock_reset();

    /* 1. Read-only probe must not modify any PCL or SDHCI register. */
    struct sd_regs regs;
    sd_probe(&regs);
    assert(regs.capabilities == ((48U << 8) | (1U << 21) | (1U << 22)));
    assert(regs.pmu_afe_220 == 0x1234U);
    assert(regs.pcl_11_16[0] == 0xAAA0U && regs.pcl_63 == 0x5555U);

    /* 2. Pinmux save & restore */
    sd_set_pinmux(1);
    for (uint32_t i = 0U; i < 6U; i++) {
        assert(s_pcl[11U + i] == 0x0011U);
    }
    assert(s_pcl[63U] == 0x0002U);
    sd_set_pinmux(0);
    for (uint32_t i = 0U; i < 6U; i++) {
        assert(s_pcl[11U + i] == 0xAAA0U + i);
    }
    assert(s_pcl[63U] == 0x5555U);

    /* 3. Full card init (SDHC v2.0, 512 MiB) */
    sd_set_pinmux(1);
    assert(sd_init() == SD_OK);
    struct sd_info info;
    sd_get_info(&info);
    assert(info.initialized == 1U);
    assert(info.is_v2 == 1U);
    assert(info.is_sdhc == 1U);
    assert(info.rca == 0x1234U);
    assert(info.block_count == 1048576U);
    assert(info.cur_clk_hz == 12000000U);
    assert((s_afe_220 & 0x0003C000U) == 0x0003C000U);
    assert((s_afe_220 & ~0x0003C000U) == 0x1234U);

    /* 4. 4-bit switch */
    assert(sd_set_bus_width(4U) == SD_OK);
    sd_get_info(&info);
    assert(info.bus_width == 4U);
    assert((s_regs[0x28U / 4U] & (1U << 1)) != 0U);

    /* 5. Single-block write/read round-trip (unaligned buffer check too) */
    uint8_t wr[SD_BLOCK_SIZE + 1U];
    uint8_t rd[SD_BLOCK_SIZE + 1U];
    for (uint32_t i = 0U; i < SD_BLOCK_SIZE; i++) {
        wr[i + 1U] = (uint8_t)((i * 7U + 3U) & 0xFFU);
    }
    assert(sd_write_blocks(2U, 1U, wr + 1U) == SD_OK);
    assert(sd_read_blocks(2U, 1U, rd + 1U) == SD_OK);
    assert(memcmp(wr + 1U, rd + 1U, SD_BLOCK_SIZE) == 0);

    /* 6. Multi-block write/read round-trip */
    uint8_t mwr[3U * SD_BLOCK_SIZE];
    uint8_t mrd[3U * SD_BLOCK_SIZE];
    for (uint32_t i = 0U; i < sizeof(mwr); i++) {
        mwr[i] = (uint8_t)(i ^ 0x5AU);
    }
    assert(sd_write_blocks(4U, 3U, mwr) == SD_OK);
    assert(s_last_cmd == 12U);
    assert(sd_read_blocks(4U, 3U, mrd) == SD_OK);
    assert(s_last_cmd == 12U);
    assert(memcmp(mwr, mrd, sizeof(mwr)) == 0);

    /* 7. Error handling (timeout + CRC) */
    uint32_t resp[4];
    s_force_timeout = 1U;
    assert(sd_raw_cmd(8U, 0x1AAU, SD_RESP_R7, resp) == SD_ERR_TIMEOUT);
    s_force_crc = 1U;
    assert(sd_raw_cmd(17U, 0U, SD_RESP_R1, resp) == SD_ERR_CMD_CRC);

    /* 8. Arg validation, SDMA/IRQ checks, stats & deinit */
    assert(sd_card_present() == 1);
    assert(sd_set_irq_mode(1) == SD_ERR_UNSUP);
    sd_set_irq_wait(mock_irq_wait);
    assert(sd_set_irq_mode(1) == SD_OK);
    s_irq_cb_hits = 0U;
    s_last_sig_en = 0U;
    s_defer_resp_irq = 1U;
    assert(sd_raw_cmd(13U, 0x12340000U, SD_RESP_R1, resp) == SD_OK);
    assert(s_irq_cb_hits == 1U);
    assert((s_last_sig_en & 0xFFFF0000U) == 0xFFFF0000U);
    assert(sd_set_irq_mode(0) == SD_OK);

    /* R1B busy timeout must return SD_ERR_TIMEOUT (not SD_OK). */
    s_force_r1b_hang = 1U;
    assert(sd_raw_cmd(12U, 0U, SD_RESP_R1B, resp) == SD_ERR_TIMEOUT);
    struct sd_stats st;
    sd_get_stats(&st);
    assert(st.cmd_count > 0U && st.rd_blocks == 4U && st.wr_blocks == 4U);
    assert(st.pio_xfers == 4U && st.errors >= 2U);
    assert(sd_set_dma_mode(1) == SD_OK);
    /* Zero-copy SDMA on 32-byte aligned buffer issues a single CMD18 (not 8-blk split). */
    static uint8_t aligned_buf[16U * SD_BLOCK_SIZE] __attribute__((aligned(32)));
    s_dma_cmds = 0U;
    s_inject_dma_int = 1U;
    assert(sd_set_acmd12_mode(1) == SD_OK);
    assert(sd_read_blocks(0U, 16U, aligned_buf) == SD_OK);
    assert(s_dma_cmds == 1U);
    assert(s_last_cmd == 18U);
    assert(s_last_nblk == 16U);
    assert((s_last_xfer & (1U << 2)) != 0U); /* Auto-CMD12 */
    /* Unaligned buffer falls back to 8-block bounce chunks. */
    uint8_t unaligned_buf[16U * SD_BLOCK_SIZE + 1U];
    s_dma_cmds = 0U;
    assert(sd_write_blocks(0U, 16U, unaligned_buf + 1U) == SD_OK);
    assert(s_dma_cmds == 2U);
    assert(sd_set_acmd12_mode(0) == SD_OK);
    assert(sd_set_dma_mode(0) == SD_OK);

    /* High Speed (CMD6 check + switch, HISPD bit, 48 MHz v3.0 div=0). */
    assert(sd_set_high_speed(1) == SD_OK);
    sd_get_info(&info);
    assert(info.high_speed == 1U);
    assert(info.cur_clk_hz == 48000000U);
    assert((s_regs[0x28U / 4U] & (1U << 2)) != 0U);
    assert(sd_set_high_speed(0) == SD_OK);
    sd_get_info(&info);
    assert(info.high_speed == 0U);
    assert(info.cur_clk_hz == 24000000U);
    assert((s_regs[0x28U / 4U] & (1U << 2)) == 0U);

    assert(sd_read_blocks(0U, 0U, mrd) == SD_ERR_ARG);
    assert(sd_read_blocks(info.block_count, 1U, mrd) == SD_ERR_ARG);
    assert(sd_read_blocks(0xFFFFFFF0U, 32U, mrd) == SD_ERR_ARG);
    assert(sd_write_blocks(0U, info.block_count + 1U, mwr) == SD_ERR_ARG);
    assert(sd_write_blocks(info.block_count - 1U, 2U, mwr) == SD_ERR_ARG);
    sd_deinit(1);
    assert(s_pcl[11U] == 0xAAA0U);
    assert(s_afe_220 == 0x1234U);
    assert(sd_read_blocks(0U, 1U, mrd) == SD_ERR_STATE);

    printf("[PASS] test_sd (SDHCI probe, mux, SDHC init, 4-bit, HS CMD6, zero-copy SDMA, ACMD12, PIO R/W, errs)\n");
    return 0;
}
