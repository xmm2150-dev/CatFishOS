/*
 * bt.c - CSR8810A04 Bluetooth driver over USIF3 (0xE2100000).
 *
 * Implements stock-verified power/clock/reset sequencing (CODE sub_5E73DC /
 * sub_5BBE54 / sub_4007CC48), 26 MHz USIF3 UART 8E1 (stock CODE table
 * 0x634735B8 and Boot ROM fallback), CSR BCSP SLIP framing + Link
 * Establishment (SYNC/CONF, 4- and 5-byte frames), matched reliable HCI
 * command/event exchange, inquiry scan with remote name resolution, and
 * BCCMD PSKey read.
 */
#include "bt.h"

#include "bt_pskeys.h"
#include "delay.h"
#include "i2c.h"
#include "mmio.h"

#include <stddef.h>
#include <stdint.h>

#define BT_SPIN_LIMIT 200000U

#define HCI_EVT_INQUIRY_COMPLETE      0x01U
#define HCI_EVT_INQUIRY_RESULT        0x02U
#define HCI_EVT_REMOTE_NAME_COMPLETE  0x07U
#define HCI_EVT_CMD_COMPLETE          0x0EU
#define HCI_EVT_CMD_STATUS            0x0FU
#define HCI_EVT_INQUIRY_RESULT_RSSI   0x22U
#define HCI_EVT_EXT_INQUIRY_RESULT    0x2FU

#define HCI_OP_INQUIRY                0x0401U
#define HCI_OP_INQUIRY_CANCEL         0x0402U
#define HCI_OP_REMOTE_NAME_REQ        0x0419U
#define HCI_OP_SET_EVENT_MASK         0x0C01U
#define HCI_OP_RESET                  0x0C03U
#define HCI_OP_WRITE_LOCAL_NAME       0x0C13U
#define HCI_OP_WRITE_SCAN_ENABLE      0x0C1AU
#define HCI_OP_WRITE_CLASS_OF_DEV     0x0C24U
#define HCI_OP_WRITE_INQUIRY_MODE     0x0C45U
#define HCI_OP_READ_LOCAL_VERSION     0x1001U
#define HCI_OP_READ_BD_ADDR           0x1009U

static struct bt_state s_bt;
static uint8_t s_tx_frame[560];
static uint8_t s_rx_slip[560];
static uint8_t s_dec_raw[4 + 256 + 2];
static struct bt_bcsp_pkt s_rx_pkt;
static uint8_t s_hci_cmd_buf[255];
static uint8_t s_bccmd_buf[200];
static uint8_t s_ps_pl[6 + 80 * 2];
static uint16_t s_ps_rb[64];
static uint8_t s_hq_pkt[164];
static uint8_t s_hq_resp[164];
static uint16_t s_hq_pkt_len;
static uint16_t s_hq_pkt_full_len;
static struct bt_scan_dev s_scan_devs[BT_SCAN_MAX_DEVS];
static uint32_t s_scan_count;
static uint16_t s_bccmd_seq;
static uint8_t  s_rx_q[4];
static uint8_t  s_rx_q_pos;
static uint8_t  s_rx_q_len;
static uint8_t  s_rx_ring[1024];
static uint16_t s_rx_head;
static uint16_t s_rx_tail;
static int      s_slip_in_frame;
static uint32_t s_slip_len;

static const uint8_t s_bcsp_sync[4]      = { 0xDAU, 0xDCU, 0xEDU, 0xEDU };
static const uint8_t s_bcsp_sync_resp[4] = { 0xACU, 0xAFU, 0xEFU, 0xEEU };
static const uint8_t s_bcsp_conf[4]      = { 0xADU, 0xEFU, 0xACU, 0xEDU };
static const uint8_t s_bcsp_conf_resp[4] = { 0xDEU, 0xADU, 0xD0U, 0xD0U };

static const uint8_t s_h4_hci_reset[4]   = { 0x01U, 0x03U, 0x0CU, 0x00U };

static int mem_eq_n(const uint8_t *a, const uint8_t *b, uint32_t n) {
    for (uint32_t i = 0U; i < n; i++) {
        if (a[i] != b[i]) {
            return 0;
        }
    }
    return 1;
}

static int mem_eq4(const uint8_t *a, const uint8_t *b) {
    return mem_eq_n(a, b, 4U);
}

static void mem_zero(void *dst, uint32_t n) {
    uint8_t *p = (uint8_t *)dst;
    for (uint32_t i = 0U; i < n; i++) {
        p[i] = 0U;
    }
}

static void mem_copy(uint8_t *dst, const uint8_t *src, uint32_t n) {
    for (uint32_t i = 0U; i < n; i++) {
        dst[i] = src[i];
    }
}

static uint32_t str_len_max(const char *s, uint32_t max_len) {
    uint32_t n = 0U;
    if (s == NULL) {
        return 0U;
    }
    while (n < max_len && s[n] != '\0') {
        n++;
    }
    return n;
}

static void copy_clean_name(char *dst, uint32_t cap, const uint8_t *src, uint32_t len) {
    if (cap == 0U) {
        return;
    }
    uint32_t n = (len < cap - 1U) ? len : (cap - 1U);
    uint32_t out_i = 0U;
    for (uint32_t i = 0U; i < n; i++) {
        uint8_t c = src[i];
        if (c == 0U) {
            break;
        }
        dst[out_i++] = (c >= 0x20U && c <= 0x7EU) ? (char)c : '?';
    }
    dst[out_i] = '\0';
}

void bt_usif3_dump_regs(struct bt_usif3_regs *out) {
    if (out == NULL) {
        return;
    }
    out->clc       = rd32(USIF3_BASE + USIF3_OFF_CLC);
    out->clc_cnt   = rd32(USIF3_BASE + USIF3_OFF_CLC_CNT);
    out->clc_stat  = rd32(USIF3_BASE + USIF3_OFF_CLC_STAT);
    out->swcid     = rd32(USIF3_BASE + USIF3_OFF_SWCID);
    out->fifo_cfg  = rd32(USIF3_BASE + USIF3_OFF_FIFO_CFG);
    out->fifo_stat = rd32(USIF3_BASE + USIF3_OFF_FIFO_STAT);
    out->ris       = rd32(USIF3_BASE + USIF3_OFF_RIS);
    out->mss_ctrl  = rd32(USIF3_BASE + USIF3_OFF_MSS_CTRL);
    out->mode_cfg  = rd32(USIF3_BASE + USIF3_OFF_MODE_CFG);
    out->prtc_cfg  = rd32(USIF3_BASE + USIF3_OFF_PRTC_CFG);
    out->brg_cfg   = rd32(USIF3_BASE + USIF3_OFF_BRG_CFG);
    out->bgr       = rd32(USIF3_BASE + USIF3_OFF_BGR);
    out->fdiv_cfg  = rd32(USIF3_BASE + USIF3_OFF_FDIV_CFG);
    out->tmo_cfg   = rd32(USIF3_BASE + USIF3_OFF_TMO_CFG);
    out->scu_804   = rd32(BT_SCU_PWR_REG);
    out->scu_10b4  = rd32(BT_SCU_CLKOUT_REG);
    out->scu_10bc  = rd32(BT_SCU_USIF3_CLK_REG);
    out->pcl49     = rd32(BT_PCL_USIF3_49);
    out->pcl50     = rd32(BT_PCL_USIF3_50);
    out->pcl68     = rd32(BT_PCL_BT_RST);
    out->pcl70     = rd32(BT_PCL_BT_CLK);
    out->pcl72     = rd32(BT_PCL_FSYS_EN);
    out->pmu_gpo   = 0U;
    out->pmu_ok    = 0U;

    uint8_t reg = BT_PMU_REG_GPO;
    uint8_t val = 0U;
    if (i2c_write_read(I2C_BUS_PMU, BT_PMU_I2C_ADDR, &reg, 1U, &val, 1U) == I2C_OK) {
        out->pmu_gpo = val;
        out->pmu_ok  = 1U;
    }
}

void bt_dump_soc_regs(struct bt_soc_regs *out) {
    if (out == NULL) {
        return;
    }
    mem_zero(out, (uint32_t)sizeof(*out));
    /* Read only live-verified SCU/PMU/PCL offsets; unverified registers such
     * as 0xE4900808, 0xE49010AC, or 0xE49020B0/B4 can trigger an imprecise
     * external abort (DFSR=0x1406). */
    out->scu_800[1]  = rd32(0xE4900804U);
    out->scu_10a0[0] = rd32(0xE49010A0U);
    out->scu_10a0[5] = rd32(0xE49010B4U);
    out->scu_10a0[6] = rd32(0xE49010B8U);
    out->scu_10a0[7] = rd32(0xE49010BCU);
    out->scu_10a0[8] = rd32(0xE49010C0U);
    out->scu_10a0[9] = rd32(0xE49010C4U);
    out->scu_20a8[0] = rd32(0xE49020A8U);
    out->pmu_afe[0]  = rd32(0xE4A00220U);
    out->pmu_afe[1]  = rd32(0xE4A00224U);
    for (uint32_t i = 0U; i < 8U; i++) {
        /* PCL[67..74] = 0xE480012C..0xE4800148 (all indices <= 0x4A) */
        out->pcl[i] = rd32(0xE480012CU + (i * 4U));
    }
}

uint32_t bt_sample_clk32k_pin(uint32_t samples, uint32_t *or_out, uint32_t *and_out) {
    if (samples == 0U) {
        samples = 1U;
    } else if (samples > 256U) {
        samples = 256U;
    }
    uint32_t or_v = 0U;
    uint32_t and_v = 0xFFFFFFFFU;
    uint32_t prev_bit = 0U;
    uint32_t toggles = 0U;
    for (uint32_t i = 0U; i < samples; i++) {
        uint32_t v = rd32(BT_PCL_BT_CLK);
        or_v |= v;
        and_v &= v;
        uint32_t bit = (v >> 9) & 1U;
        if (i > 0U && bit != prev_bit) {
            toggles++;
        }
        prev_bit = bit;
        if (i + 1U < samples) {
            platform_udelay(5U);
        }
    }
    if (or_out != NULL) {
        *or_out = or_v;
    }
    if (and_out != NULL) {
        *and_out = and_v;
    }
    return toggles;
}

int bt_pmu_read_regs(uint8_t start_reg, uint8_t *out, uint32_t len) {
    if (out == NULL || len == 0U) {
        return BT_ERR_INVAL;
    }
    for (uint32_t i = 0U; i < len; i++) {
        uint8_t reg = (uint8_t)(start_reg + i);
        uint8_t val = 0U;
        if (i2c_write_read(I2C_BUS_PMU, BT_PMU_I2C_ADDR, &reg, 1U, &val, 1U) != I2C_OK) {
            return BT_ERR_IO;
        }
        out[i] = val;
    }
    return BT_OK;
}

void bt_get_state(struct bt_state *out) {
    if (out != NULL) {
        *out = s_bt;
    }
}

int bt_power_en(int on) {
    uint8_t reg = BT_PMU_REG_GPO;
    uint8_t gpo = 0U;
    if (i2c_write_read(I2C_BUS_PMU, BT_PMU_I2C_ADDR, &reg, 1U, &gpo, 1U) != I2C_OK) {
        return BT_ERR_IO;
    }
    uint8_t next = on ? (uint8_t)(gpo | BT_PMU_GPO_EN_MASK)
                      : (uint8_t)(gpo & (uint8_t)~0x01U);
    uint8_t buf[2] = { BT_PMU_REG_GPO, next };
    if (i2c_write(I2C_BUS_PMU, BT_PMU_I2C_ADDR, buf, 2U) != I2C_OK) {
        return BT_ERR_IO;
    }
    s_bt.powered = on ? 1U : 0U;
    if (!on) {
        s_bt.ready = 0U;
        s_bt.discoverable = 0U;
        s_bt.bcsp_synced = 0U;
        s_bt.proto = BT_PROTO_NONE;
    }
    platform_mdelay(20U);
    return BT_OK;
}

int bt_hw_power_on(void) {
    /* 0) Stock DoUIBTStart (0x4007CC48 -> sub_40155CD4(1) -> sub_4127D188(1)
     *    -> sub_401F3D88(9,1,1) -> sub_402073BC(0, 0x1C80)) enables shared
     *    Wi-Fi/BT rail via SCU+0x804 before MAX8985 GPO2. */
    wr32(BT_SCU_PWR_REG, BT_SCU_PWR_ON);
    mmio_barrier();

    /* 1) Enable shared MAX8985 GPO2 rail (CODE sub_4007CC48 -> sub_4022F1FC(1, 1)). */
    int rc = bt_power_en(1);
    if (rc != BT_OK) {
        return rc;
    }

    /* 2) Enable CLKOUT0 (32.768 kHz) and FSYS1 (26 MHz BT clock) in SCU+0x10B4
     *    per CODE code_image1.bin sub_5E73DC. */
    uint32_t scu = rd32(BT_SCU_CLKOUT_REG);
    scu = (scu & ~BT_SCU_CLKOUT0_MUX_MASK) | BT_SCU_CLKOUT0_32K_EN | BT_SCU_FSYS1_EN;
    wr32(BT_SCU_CLKOUT_REG, scu);
    mmio_barrier();

    /* 3) Configure PCL[70] (0xE4800138, lid=16) for BT_CLK_32KHZ output. */
    wr32(BT_PCL_BT_CLK, BT_PCL_CLK_EN);
    mmio_barrier();

    /* 3b) Configure PCL[72] (0xE4800140, lid=0x25 FSYS_EN / BT_REQ_CLK) to
     *     stock CODE sub_401F6E68 value 0x4001 so U102 can request CLK26M_BT. */
    wr32(BT_PCL_FSYS_EN, BT_PCL_FSYS_EN_VAL);
    mmio_barrier();

    /* 4) Pulse BT_RST (PCL[68] 0xE4800130, gpio=0xA1, TRIG_IN):
     *    LOW 100 ms -> HIGH 300 ms (exact timings from sub_5E73DC). */
    wr32(BT_PCL_BT_RST, BT_PCL_RST_LOW);
    mmio_barrier();
    platform_mdelay(100U);
    wr32(BT_PCL_BT_RST, BT_PCL_RST_HIGH);
    mmio_barrier();
    platform_mdelay(300U);

    s_bt.powered = 1U;
    s_bt.ready = 0U;
    s_bt.discoverable = 0U;
    s_bt.bcsp_synced = 0U;
    s_bt.proto = BT_PROTO_NONE;
    return BT_OK;
}

int bt_hw_power_off(void) {
    /* Assert BT_RST LOW (CODE sub_5BBE54). Leave shared MAX8985 GPO2 intact
     * so AR6005G Wi-Fi is unaffected. */
    wr32(BT_PCL_BT_RST, BT_PCL_RST_LOW);
    mmio_barrier();

    /* Gate CLKOUT0 enable (bit 6) and FSYS1 26 MHz BT clock (bit 24). */
    uint32_t scu = rd32(BT_SCU_CLKOUT_REG);
    scu &= ~(0x40U | BT_SCU_FSYS1_EN);
    wr32(BT_SCU_CLKOUT_REG, scu);
    mmio_barrier();

    wr32(BT_PCL_BT_CLK, BT_PCL_GPIO_DEFAULT);
    wr32(BT_PCL_USIF3_49, BT_PCL_GPIO_DEFAULT);
    wr32(BT_PCL_USIF3_50, BT_PCL_GPIO_DEFAULT);
    mmio_barrier();

    s_bt.powered = 0U;
    s_bt.ready = 0U;
    s_bt.discoverable = 0U;
    s_bt.bcsp_synced = 0U;
    s_bt.uart_ready = 0U;
    s_bt.proto = BT_PROTO_NONE;
    return BT_OK;
}

void bt_usif3_set_pinmux(int on, uint32_t pcl49_val, uint32_t pcl50_val) {
    if (on) {
        wr32(BT_PCL_USIF3_49, pcl49_val);
        wr32(BT_PCL_USIF3_50, pcl50_val);
    } else {
        wr32(BT_PCL_USIF3_49, BT_PCL_GPIO_DEFAULT);
        wr32(BT_PCL_USIF3_50, BT_PCL_GPIO_DEFAULT);
    }
    mmio_barrier();
}

int bt_pcl_pulse(uint32_t pcl_addr, uint32_t low_val, uint32_t hi_val) {
    if (pcl_addr < BT_PCL_RANGE_START || pcl_addr > BT_PCL_RANGE_END ||
        (pcl_addr & 3U) != 0U) {
        return BT_ERR_INVAL;
    }
    wr32(pcl_addr, low_val);
    mmio_barrier();
    platform_mdelay(100U);
    wr32(pcl_addr, hi_val);
    mmio_barrier();
    platform_mdelay(300U);
    return BT_OK;
}

static void usif3_set_clk_26m(void) {
    /* Force USIF3 kernel clock to 26 MHz (CODE sub_4020B6E4(26000000)).
     * Reset value in CatFishOS is 0x0B (52 MHz), which doubles UART baudrate. */
    uint32_t scu = rd32(BT_SCU_USIF3_CLK_REG);
    scu = (scu & ~BT_SCU_USIF3_CLK_MASK) | BT_SCU_USIF3_CLK_26M;
    wr32(BT_SCU_USIF3_CLK_REG, scu);
    mmio_barrier();
}

static int usif3_uart_init_core(uint32_t bgr_full, uint32_t fdiv_inc,
                                uint32_t brg_cfg_val, uint32_t tmo_cfg,
                                uint32_t prtc_val, uint8_t profile) {
    uint32_t swcid = rd32(USIF3_BASE + USIF3_OFF_SWCID);
    if (swcid == 0U || swcid == 0xFFFFFFFFU) {
        return BT_ERR_NO_HW;
    }

    usif3_set_clk_26m();

    /* Disable interrupts and enter CONFIG mode (matching live-verified wifi_hw.c). */
    wr32(USIF3_BASE + USIF3_OFF_IMSC, 0U);
    wr32(USIF3_BASE + USIF3_OFF_CLC, USIF3_CLC_MOD_EN);
    mmio_barrier();

    uint32_t spin;
    for (spin = 0U; spin < BT_SPIN_LIMIT; spin++) {
        if ((rd32(USIF3_BASE + USIF3_OFF_CLC_STAT) & USIF3_CLC_STAT_MODEN) != 0U) {
            break;
        }
    }
    if (spin == BT_SPIN_LIMIT) {
        return BT_ERR_TIMEOUT;
    }

    wr32(USIF3_BASE + USIF3_OFF_CLC_CNT, 1U);
    mmio_barrier();
    for (spin = 0U; spin < BT_SPIN_LIMIT; spin++) {
        if ((rd32(USIF3_BASE + USIF3_OFF_CLC_CNT) & 0xFFU) == 1U) {
            break;
        }
    }
    if (spin == BT_SPIN_LIMIT) {
        return BT_ERR_TIMEOUT;
    }

    /* Switch out of RUN before modifying MODE_CFG / PRTC_CFG / BGR. */
    if ((rd32(USIF3_BASE + USIF3_OFF_CLC_STAT) & USIF3_CLC_STAT_RUN) != 0U) {
        wr32(USIF3_BASE + USIF3_OFF_CLC, USIF3_CLC_CONFIG);
        mmio_barrier();
        for (spin = 0U; spin < BT_SPIN_LIMIT; spin++) {
            if ((rd32(USIF3_BASE + USIF3_OFF_CLC_STAT) & USIF3_CLC_STAT_RUN) == 0U) {
                break;
            }
        }
        if (spin == BT_SPIN_LIMIT) {
            return BT_ERR_TIMEOUT;
        }
    }

    wr32(USIF3_BASE + USIF3_OFF_ICR, 0xFFFFFFFFU);
    /* Disable hardware CTS/RTS flow control on 2-wire CSR8810 UART. */
    wr32(USIF3_BASE + USIF3_OFF_MSS_CTRL, 0U);

    /* Async UART mode per docs/BOOTROM_RE_NOTES.md and CODE sub_40232E70. */
    uint32_t mode = rd32(USIF3_BASE + USIF3_OFF_MODE_CFG);
    mode = (mode & ~0x7003U) | 0x00010004U;
    wr32(USIF3_BASE + USIF3_OFF_MODE_CFG, mode);

    wr32(USIF3_BASE + USIF3_OFF_BRG_CFG, brg_cfg_val);
    wr32(USIF3_BASE + USIF3_OFF_BGR, bgr_full);

    uint32_t fdiv = rd32(USIF3_BASE + USIF3_OFF_FDIV_CFG);
    fdiv = (fdiv & ~0x1FFFU) | (fdiv_inc & 0x1FFFU);
    wr32(USIF3_BASE + USIF3_OFF_FDIV_CFG, fdiv);

    wr32(USIF3_BASE + USIF3_OFF_TMO_CFG, tmo_cfg);
    wr32(USIF3_BASE + USIF3_OFF_TMO_14C, 0U);

    uint32_t prtc = rd32(USIF3_BASE + USIF3_OFF_PRTC_CFG);
    prtc = (prtc & ~0x03F0FF1FU) | prtc_val;
    wr32(USIF3_BASE + USIF3_OFF_PRTC_CFG, prtc);

    uint32_t fcfg = rd32(USIF3_BASE + USIF3_OFF_FIFO_CFG);
    fcfg = (fcfg & ~0x00007777U) | USIF3_FIFO_CFG_UART_1B;
    wr32(USIF3_BASE + USIF3_OFF_FIFO_CFG, fcfg);

    /* Enter RUN mode and flush FIFOs. */
    wr32(USIF3_BASE + USIF3_OFF_CLC, USIF3_CLC_RUN);
    mmio_barrier();
    for (spin = 0U; spin < BT_SPIN_LIMIT; spin++) {
        if ((rd32(USIF3_BASE + USIF3_OFF_CLC_STAT) & USIF3_CLC_STAT_RUN) != 0U) {
            break;
        }
    }
    if (spin == BT_SPIN_LIMIT) {
        return BT_ERR_TIMEOUT;
    }

    wr32(USIF3_BASE + USIF3_OFF_FIFO_CTRL, 0xC0U);
    wr32(USIF3_BASE + USIF3_OFF_MRPS_CTRL, 0x3FFFU);
    mmio_barrier();

    s_rx_q_pos = 0U;
    s_rx_q_len = 0U;
    s_rx_head = 0U;
    s_rx_tail = 0U;
    s_slip_in_frame = 0;
    s_slip_len = 0U;
    s_bt.uart_ready = 1U;
    s_bt.baud_profile = profile;
    return BT_OK;
}

int bt_usif3_uart_init(uint32_t bgr, uint32_t fdiv_inc, uint32_t prtc_extra) {
    if (bgr == 0U || fdiv_inc > 0x1FFFU) {
        return BT_ERR_INVAL;
    }
    uint32_t bgr_full = bgr;
    if ((bgr >> 16) == 0U) {
        if (bgr > 0x1FFU) {
            return BT_ERR_INVAL;
        }
        bgr_full = BT_UART_FDIV_DECINC | (bgr & 0x1FFU);
    }
    uint32_t brg_cfg = rd32(USIF3_BASE + USIF3_OFF_BRG_CFG) | 1U;
    return usif3_uart_init_core(bgr_full, fdiv_inc, brg_cfg, 0U,
                                8U | prtc_extra, (uint8_t)BT_BAUD_PROF_ROM_DIV4);
}

int bt_usif3_uart_init_stock(uint32_t prtc_extra) {
    /* Stock CODE 115200 @ 26 MHz config (table 0x634735B8, grp=0, v5=10):
     * preserve BRG_CFG bits (e.g. 0x700) and set bit 0 (BRG_RUN=1) so the
     * baudrate generator stays enabled! Use clean 8E1 (0x0108). */
    uint32_t prtc = (prtc_extra != 0U) ? (8U | prtc_extra) : (8U | BT_PRTC_8E1);
    uint32_t brg_cfg = rd32(USIF3_BASE + USIF3_OFF_BRG_CFG) | 1U;
    return usif3_uart_init_core(BT_UART_CODE_BGR_115200,
                                BT_UART_CODE_FDIV_115200,
                                brg_cfg,
                                BT_UART_CODE_TMO_115200,
                                prtc,
                                (uint8_t)BT_BAUD_PROF_CODE_26M);
}

int bt_usif3_uart_init_stock_52m(uint32_t prtc_extra) {
    /* Same stock CODE BGR with 52 MHz FDIV=0x33 (BC+1=52, exact 1/2 of 0x19). */
    uint32_t prtc = (prtc_extra != 0U) ? (8U | prtc_extra) : (8U | BT_PRTC_8E1);
    uint32_t brg_cfg = rd32(USIF3_BASE + USIF3_OFF_BRG_CFG) | 1U;
    return usif3_uart_init_core(BT_UART_CODE_BGR_115200,
                                BT_UART_CODE_FDIV_52M_115200,
                                brg_cfg,
                                BT_UART_CODE_TMO_52M_115200,
                                prtc,
                                (uint8_t)BT_BAUD_PROF_CODE_52M);
}

int bt_usif3_uart_init_stock_1843200(uint32_t prtc_extra) {
    uint32_t prtc = (prtc_extra != 0U) ? (8U | prtc_extra) : (8U | BT_PRTC_8E1);
    uint32_t brg_cfg = rd32(USIF3_BASE + USIF3_OFF_BRG_CFG) | 1U;
    return usif3_uart_init_core(BT_UART_CODE_BGR_1843200,
                                BT_UART_CODE_FDIV_1843200,
                                brg_cfg,
                                BT_UART_CODE_TMO_1843200,
                                prtc,
                                (uint8_t)BT_BAUD_PROF_CODE_1843K);
}

static int usif3_hw_getc(uint8_t *out) {
    if (s_rx_q_pos < s_rx_q_len) {
        *out = s_rx_q[s_rx_q_pos++];
        return 1;
    }
    uint32_t before = rd32(USIF3_BASE + USIF3_OFF_FIFO_STAT) & 0xFFU;
    if (before == 0U) {
        return 0;
    }
    uint32_t w = rd32(USIF3_BASE + USIF3_OFF_RXD);
    uint32_t after = rd32(USIF3_BASE + USIF3_OFF_FIFO_STAT) & 0xFFU;
    uint32_t popped = (before > after) ? (before - after) : 1U;
    if (popped > 4U) {
        popped = 4U;
    }
    for (uint32_t i = 0U; i < popped; i++) {
        s_rx_q[i] = (uint8_t)((w >> (i * 8U)) & 0xFFU);
    }
    s_rx_q_len = (uint8_t)popped;
    s_rx_q_pos = 1U;
    *out = s_rx_q[0];
    return 1;
}

static void usif3_rx_poll(void) {
    uint8_t b = 0U;
    while (usif3_hw_getc(&b)) {
        uint16_t next = (uint16_t)((s_rx_head + 1U) & 1023U);
        if (next != s_rx_tail) {
            s_rx_ring[s_rx_head] = b;
            s_rx_head = next;
        }
    }
}

static int usif3_rx_getc(uint8_t *out) {
    usif3_rx_poll();
    if (s_rx_tail != s_rx_head) {
        *out = s_rx_ring[s_rx_tail];
        s_rx_tail = (uint16_t)((s_rx_tail + 1U) & 1023U);
        return 1;
    }
    return 0;
}

void bt_uart_flush_rx(void) {
    s_rx_q_pos = 0U;
    s_rx_q_len = 0U;
    s_rx_head = 0U;
    s_rx_tail = 0U;
    s_slip_in_frame = 0;
    s_slip_len = 0U;
    for (uint32_t i = 0U; i < 64U; i++) {
        if ((rd32(USIF3_BASE + USIF3_OFF_FIFO_STAT) & 0xFFU) == 0U) {
            break;
        }
        (void)rd32(USIF3_BASE + USIF3_OFF_RXD);
    }
    wr32(USIF3_BASE + USIF3_OFF_FIFO_CTRL, 0x80U);
    wr32(USIF3_BASE + USIF3_OFF_MRPS_CTRL, 0x3FFFU);
    wr32(USIF3_BASE + USIF3_OFF_FIFO_CTRL, 0x40U);
    mmio_barrier();
}

int bt_uart_write(const uint8_t *buf, uint32_t len) {
    if (buf == NULL || len == 0U) {
        return BT_ERR_INVAL;
    }
    /* Write TPS_CTRL once per chunk so the TX shifter never restarts mid-frame.
     * Keep TXFFS < 4U (safe half-depth of the 8-stage USIF3 TX FIFO in TXFA=2
     * 1-byte mode) and drain RX while waiting so neither FIFO overflows. */
    uint32_t off = 0U;
    while (off < len) {
        uint32_t chunk = len - off;
        if (chunk > sizeof(s_tx_frame)) {
            chunk = sizeof(s_tx_frame);
        }
        wr32(USIF3_BASE + USIF3_OFF_ICR, 0x20000000U);
        wr32(USIF3_BASE + USIF3_OFF_TPS_CTRL, chunk);
        mmio_barrier();

        for (uint32_t i = 0U; i < chunk; i++) {
            uint32_t spin;
            for (spin = 0U; spin < BT_SPIN_LIMIT; spin++) {
                usif3_rx_poll();
                if (((rd32(USIF3_BASE + USIF3_OFF_FIFO_STAT) >> 16) & 0xFFU) < 4U) {
                    break;
                }
            }
            if (spin == BT_SPIN_LIMIT) {
                return BT_ERR_TIMEOUT;
            }
            wr32(USIF3_BASE + USIF3_OFF_TXD, (uint32_t)buf[off + i]);
            s_bt.tx_bytes++;
        }
        mmio_barrier();

        uint32_t spin;
        for (spin = 0U; spin < BT_SPIN_LIMIT; spin++) {
            usif3_rx_poll();
            if (((rd32(USIF3_BASE + USIF3_OFF_FIFO_STAT) >> 16) & 0xFFU) == 0U) {
                break;
            }
        }
        if (spin == BT_SPIN_LIMIT) {
            return BT_ERR_TIMEOUT;
        }
        off += chunk;
    }
    return BT_OK;
}

uint32_t bt_uart_read(uint8_t *buf, uint32_t cap, uint32_t timeout_ms) {
    if (buf == NULL || cap == 0U) {
        return 0U;
    }
    uint32_t got = 0U;
    uint32_t waited_us = 0U;
    uint32_t limit_us = timeout_ms * 1000U;

    while (got < cap) {
        uint8_t b = 0U;
        if (usif3_rx_getc(&b)) {
            buf[got++] = b;
            s_bt.rx_bytes++;
            /* Keep draining fast while bytes are arriving. */
            waited_us = 0U;
            continue;
        }
        if (got > 0U && waited_us >= 20000U) {
            break;
        }
        if (waited_us >= limit_us) {
            break;
        }
        platform_udelay(200U);
        waited_us += 200U;
    }
    return got;
}

uint8_t bt_bcsp_hdr_csum(uint8_t b0, uint8_t b1, uint8_t b2) {
    return (uint8_t)(~(uint32_t)(b0 + b1 + b2));
}

/* Reflected CCITT CRC-16 nibble table matching CSR8810 / Linux hci_bcsp.c. */
static const uint16_t s_bcsp_crc_tbl[16] = {
    0x0000U, 0x1081U, 0x2102U, 0x3183U,
    0x4204U, 0x5285U, 0x6306U, 0x7387U,
    0x8408U, 0x9489U, 0xA50AU, 0xB58BU,
    0xC60CU, 0xD68DU, 0xE70EU, 0xF78FU
};

static uint16_t bcsp_crc_update(uint16_t crc, uint8_t byte) {
    crc = (uint16_t)((crc >> 4) ^ s_bcsp_crc_tbl[(crc ^ byte) & 0x0FU]);
    crc = (uint16_t)((crc >> 4) ^ s_bcsp_crc_tbl[(crc ^ (byte >> 4)) & 0x0FU]);
    return crc;
}

static uint16_t bcsp_crc_reverse(uint16_t crc) {
    uint16_t rev = 0U;
    for (uint32_t i = 0U; i < 16U; i++) {
        rev = (uint16_t)((rev << 1) | (crc & 1U));
        crc >>= 1;
    }
    return rev;
}

uint16_t bt_bcsp_crc16(const uint8_t *data, uint32_t len) {
    uint16_t crc = 0xFFFFU;
    if (data != NULL) {
        for (uint32_t i = 0U; i < len; i++) {
            crc = bcsp_crc_update(crc, data[i]);
        }
    }
    return bcsp_crc_reverse(crc);
}

static uint32_t slip_put(uint8_t *out, uint32_t pos, uint32_t cap, uint8_t byte) {
    if (byte == BT_SLIP_END) {
        if (pos + 2U > cap) {
            return 0U;
        }
        out[pos++] = BT_SLIP_ESC;
        out[pos++] = BT_SLIP_ESC_END;
        return pos;
    }
    if (byte == BT_SLIP_ESC) {
        if (pos + 2U > cap) {
            return 0U;
        }
        out[pos++] = BT_SLIP_ESC;
        out[pos++] = BT_SLIP_ESC_ESC;
        return pos;
    }
    if (pos + 1U > cap) {
        return 0U;
    }
    out[pos++] = byte;
    return pos;
}

uint32_t bt_bcsp_encode_frame(uint8_t seq, uint8_t ack, uint8_t rel, uint8_t ch,
                              const uint8_t *payload, uint16_t len,
                              uint8_t *out, uint32_t out_cap) {
    if (out == NULL || out_cap < 10U || (len > 0U && payload == NULL) || len > 0x0FFFU) {
        return 0U;
    }

    uint8_t use_crc = (ch != BT_BCSP_CH_ACK) ? 1U : 0U;
    uint8_t hdr[4];
    hdr[0] = (uint8_t)((seq & 7U) | ((ack & 7U) << 3) | (use_crc ? 0x40U : 0U) | (rel ? 0x80U : 0U));
    hdr[1] = (uint8_t)((ch & 0x0FU) | ((len & 0x0FU) << 4));
    hdr[2] = (uint8_t)((len >> 4) & 0xFFU);
    hdr[3] = bt_bcsp_hdr_csum(hdr[0], hdr[1], hdr[2]);

    uint16_t crc = 0xFFFFU;
    uint32_t pos = 0U;
    out[pos++] = BT_SLIP_END;
    for (uint32_t i = 0U; i < 4U; i++) {
        if (use_crc) {
            crc = bcsp_crc_update(crc, hdr[i]);
        }
        pos = slip_put(out, pos, out_cap, hdr[i]);
        if (pos == 0U) {
            return 0U;
        }
    }
    for (uint16_t i = 0U; i < len; i++) {
        if (use_crc) {
            crc = bcsp_crc_update(crc, payload[i]);
        }
        pos = slip_put(out, pos, out_cap, payload[i]);
        if (pos == 0U) {
            return 0U;
        }
    }
    if (use_crc) {
        uint16_t final_crc = bcsp_crc_reverse(crc);
        pos = slip_put(out, pos, out_cap, (uint8_t)((final_crc >> 8) & 0xFFU));
        if (pos == 0U) {
            return 0U;
        }
        pos = slip_put(out, pos, out_cap, (uint8_t)(final_crc & 0xFFU));
        if (pos == 0U) {
            return 0U;
        }
    }
    if (pos + 1U > out_cap) {
        return 0U;
    }
    out[pos++] = BT_SLIP_END;
    return pos;
}

int bt_bcsp_decode_frame(const uint8_t *slip_buf, uint32_t slip_len,
                         struct bt_bcsp_pkt *out) {
    if (slip_buf == NULL || out == NULL || slip_len < 4U) {
        return BT_ERR_INVAL;
    }

    uint32_t rlen = 0U;
    int esc = 0;

    for (uint32_t i = 0U; i < slip_len; i++) {
        uint8_t b = slip_buf[i];
        if (esc) {
            if (b == BT_SLIP_ESC_END) {
                b = BT_SLIP_END;
            } else if (b == BT_SLIP_ESC_ESC) {
                b = BT_SLIP_ESC;
            } else {
                s_bt.bcsp_bad_hdr++;
                return BT_ERR_PROTO;
            }
            esc = 0;
        } else if (b == BT_SLIP_ESC) {
            esc = 1;
            continue;
        } else if (b == BT_SLIP_END) {
            continue;
        }
        if (rlen >= sizeof(s_dec_raw)) {
            s_bt.bcsp_bad_hdr++;
            return BT_ERR_PROTO;
        }
        s_dec_raw[rlen++] = b;
    }

    if (esc || rlen < 4U) {
        s_bt.bcsp_bad_hdr++;
        return BT_ERR_PROTO;
    }

    uint8_t want = bt_bcsp_hdr_csum(s_dec_raw[0], s_dec_raw[1], s_dec_raw[2]);
    if (s_dec_raw[3] != want) {
        s_bt.bcsp_bad_hdr++;
        return BT_ERR_PROTO;
    }

    uint16_t plen = (uint16_t)(((s_dec_raw[1] >> 4) & 0x0FU) | ((uint16_t)s_dec_raw[2] << 4));
    uint8_t has_crc = (uint8_t)((s_dec_raw[0] >> 6) & 1U);
    if (plen > sizeof(out->data) || rlen < (uint32_t)(4U + plen + (has_crc ? 2U : 0U))) {
        s_bt.bcsp_bad_hdr++;
        return BT_ERR_PROTO;
    }
    if (has_crc) {
        uint16_t got_crc = (uint16_t)(((uint16_t)s_dec_raw[4U + plen] << 8) |
                                      (uint16_t)s_dec_raw[5U + plen]);
        uint16_t exp_crc = bt_bcsp_crc16(s_dec_raw, 4U + plen);
        if (got_crc != exp_crc) {
            s_bt.bcsp_bad_hdr++;
            return BT_ERR_PROTO;
        }
    }

    out->seq = (uint8_t)(s_dec_raw[0] & 7U);
    out->ack = (uint8_t)((s_dec_raw[0] >> 3) & 7U);
    out->crc = has_crc;
    out->rel = (uint8_t)((s_dec_raw[0] >> 7) & 1U);
    out->ch  = (uint8_t)(s_dec_raw[1] & 0x0FU);
    out->len = plen;
    if (plen > 0U) {
        mem_copy(out->data, s_dec_raw + 4U, plen);
    }
    return BT_OK;
}

static int bcsp_send_pkt(uint8_t seq, uint8_t ack, uint8_t rel, uint8_t ch,
                         const uint8_t *payload, uint16_t len) {
    uint32_t flen = bt_bcsp_encode_frame(seq, ack, rel, ch, payload, len,
                                         s_tx_frame, sizeof(s_tx_frame));
    if (flen == 0U) {
        return BT_ERR_INVAL;
    }
    int rc = bt_uart_write(s_tx_frame, flen);
    if (rc == BT_OK) {
        s_bt.bcsp_tx_pkts++;
    }
    return rc;
}

/* Read one complete SLIP-delimited BCSP frame within timeout_ms (persistent state). */
static int bcsp_recv_pkt(struct bt_bcsp_pkt *out, uint32_t timeout_ms,
                         uint8_t *raw_cap, uint32_t raw_cap_sz, uint32_t *raw_len_out) {
    uint32_t rcap_n = 0U;
    uint32_t waited_us = 0U;
    uint32_t limit_us = timeout_ms * 1000U;
    uint32_t grace_us = limit_us + 20000U;

    while (waited_us < limit_us || (s_slip_in_frame && s_slip_len > 0U && waited_us < grace_us)) {
        uint8_t b = 0U;
        if (usif3_rx_getc(&b)) {
            s_bt.rx_bytes++;
            if (raw_cap != NULL && rcap_n < raw_cap_sz) {
                raw_cap[rcap_n++] = b;
            }
            if (b == BT_SLIP_END) {
                if (s_slip_in_frame && s_slip_len >= 4U) {
                    if (raw_len_out != NULL) {
                        *raw_len_out = rcap_n;
                    }
                    int rc = bt_bcsp_decode_frame(s_rx_slip, s_slip_len, out);
                    s_slip_len = 0U;
                    if (rc == BT_OK) {
                        /* Keep in_frame=1: in SLIP/BCSP a single 0xC0 can end
                         * one frame and start the next back-to-back frame. */
                        s_slip_in_frame = 1;
                        s_bt.bcsp_rx_pkts++;
                        s_bt.last_pkt_ch  = out->ch;
                        s_bt.last_pkt_rel = out->rel;
                        s_bt.last_pkt_seq = out->seq;
                        s_bt.last_pkt_ack = out->ack;
                        s_bt.last_pkt_len = out->len;
                        if (out->len > 0U) {
                            uint32_t n = (out->len > 16U) ? 16U : (uint32_t)out->len;
                            mem_copy(s_bt.last_pkt_data, out->data, n);
                        }
                        return BT_OK;
                    }
                    /* Keep in_frame=1: this 0xC0 may start the next valid frame. */
                    continue;
                }
                s_slip_in_frame = 1;
                s_slip_len = 0U;
            } else if (s_slip_in_frame) {
                if (s_slip_len < sizeof(s_rx_slip)) {
                    s_rx_slip[s_slip_len++] = b;
                } else {
                    s_slip_in_frame = 0;
                    s_slip_len = 0U;
                }
            }
            continue;
        }
        platform_udelay(200U);
        waited_us += 200U;
    }

    if (raw_len_out != NULL) {
        *raw_len_out = rcap_n;
    }
    return BT_ERR_TIMEOUT;
}

static int bcsp_handle_rel_ack(const struct bt_bcsp_pkt *pkt) {
    if (!pkt->rel) {
        return 0; /* unreliable: always deliver */
    }
    int is_dup = 0;
    if (pkt->seq == s_bt.rx_expected_seq) {
        s_bt.rx_expected_seq = (uint8_t)((pkt->seq + 1U) & 7U);
        s_bt.rx_ack = s_bt.rx_expected_seq;
    } else {
        is_dup = 1;
    }
    (void)bcsp_send_pkt(0U, s_bt.rx_ack, 0U, BT_BCSP_CH_ACK, NULL, 0U);
    return is_dup;
}

static void bcsp_handle_le(const struct bt_bcsp_pkt *pkt) {
    if (pkt->ch == BT_BCSP_CH_LE && pkt->len >= 4U) {
        if (mem_eq4(pkt->data, s_bcsp_sync)) {
            (void)bcsp_send_pkt(0U, 0U, 0U, BT_BCSP_CH_LE, s_bcsp_sync_resp, 4U);
        } else if (mem_eq4(pkt->data, s_bcsp_conf)) {
            (void)bcsp_send_pkt(0U, 0U, 0U, BT_BCSP_CH_LE, s_bcsp_conf_resp, 4U);
        }
    }
}

static void record_unexp_pkt(const struct bt_bcsp_pkt *pkt) {
    if (pkt->ch == BT_BCSP_CH_HQ && s_hq_pkt_len == 0U) {
        s_hq_pkt_full_len = pkt->len;
        uint16_t n = (pkt->len > (uint16_t)sizeof(s_hq_pkt))
                         ? (uint16_t)sizeof(s_hq_pkt)
                         : pkt->len;
        if (n > 0U) {
            mem_copy(s_hq_pkt, pkt->data, n);
        }
        s_hq_pkt_len = n;
    }
    if (s_bt.unexp_count < 4U) {
        uint8_t idx = s_bt.unexp_count;
        s_bt.unexp_ch[idx] = pkt->ch;
        s_bt.unexp_len[idx] = (pkt->len > 255U) ? 255U : (uint8_t)pkt->len;
        uint32_t n = (pkt->len > 8U) ? 8U : (uint32_t)pkt->len;
        mem_zero(s_bt.unexp_data[idx], 8U);
        if (n > 0U) {
            mem_copy(s_bt.unexp_data[idx], pkt->data, n);
        }
    }
    if (s_bt.unexp_count < 255U) {
        s_bt.unexp_count++;
    }
    /* Stock CODE sub_4134EA90 replies with GETRESP on HQ channel 3 for SETREQ. */
    if (pkt->ch == BT_BCSP_CH_HQ && pkt->len >= 18U &&
        pkt->len <= (uint16_t)sizeof(s_hq_resp)) {
        uint16_t type = (uint16_t)(pkt->data[0] | ((uint16_t)pkt->data[1] << 8));
        if (type == BT_BCCMD_SETREQ) {
            mem_copy(s_hq_resp, pkt->data, pkt->len);
            s_hq_resp[0] = 0x01U; /* BT_BCCMD_GETRESP */
            s_hq_resp[1] = 0x00U;
            s_hq_resp[8] = 0x00U; /* status = OK */
            s_hq_resp[9] = 0x00U;
            if (bcsp_send_pkt(s_bt.tx_seq, s_bt.rx_ack, 1U, BT_BCSP_CH_HQ,
                              s_hq_resp, pkt->len) == BT_OK) {
                s_bt.tx_seq = (uint8_t)((s_bt.tx_seq + 1U) & 7U);
            }
        }
    }
}

int bt_bcsp_sync(uint32_t max_tries) {
    if (max_tries == 0U) {
        max_tries = 1U;
    }

    s_bt.bcsp_synced = 0U;
    s_bt.tx_seq = 0U;
    s_bt.rx_ack = 0U;
    s_bt.rx_expected_seq = 0U;
    s_bt.unexp_count = 0U;
    s_hq_pkt_len = 0U;
    s_hq_pkt_full_len = 0U;
    s_slip_in_frame = 0;
    s_slip_len = 0U;
    int got_sync_resp = 0;

    for (uint32_t i = 0U; i < max_tries; i++) {
        const uint8_t *tx_pl = got_sync_resp ? s_bcsp_conf : s_bcsp_sync;
        int rc = bcsp_send_pkt(0U, 0U, 0U, BT_BCSP_CH_LE, tx_pl, 4U);
        if (rc != BT_OK) {
            return rc;
        }

        /* Drain up to 8 back-to-back LE frames per round so SYNC/SYNC_RESP/CONF
         * complete quickly even when the peer initiates simultaneously. */
        uint32_t wait_ms = 80U;
        for (uint32_t d = 0U; d < 8U; d++) {
            uint32_t rlen = 0U;
            uint32_t off = s_bt.last_raw_len;
            uint8_t *dst = (off < BT_RAW_CAP) ? (s_bt.last_raw + off) : NULL;
            uint32_t rem = (off < BT_RAW_CAP) ? (BT_RAW_CAP - off) : 0U;
            rc = bcsp_recv_pkt(&s_rx_pkt, wait_ms, dst, rem, &rlen);
            if (rlen > 0U) {
                s_bt.last_raw_len = off + rlen;
            }
            if (rc != BT_OK) {
                break;
            }
            wait_ms = 50U;
            if (s_rx_pkt.ch == BT_BCSP_CH_LE && s_rx_pkt.len >= 4U) {
                if (mem_eq4(s_rx_pkt.data, s_bcsp_sync)) {
                    (void)bcsp_send_pkt(0U, 0U, 0U, BT_BCSP_CH_LE, s_bcsp_sync_resp, 4U);
                } else if (mem_eq4(s_rx_pkt.data, s_bcsp_sync_resp)) {
                    got_sync_resp = 1;
                    (void)bcsp_send_pkt(0U, 0U, 0U, BT_BCSP_CH_LE, s_bcsp_conf, 4U);
                } else if (mem_eq4(s_rx_pkt.data, s_bcsp_conf)) {
                    (void)bcsp_send_pkt(0U, 0U, 0U, BT_BCSP_CH_LE, s_bcsp_conf_resp, 4U);
                } else if (mem_eq4(s_rx_pkt.data, s_bcsp_conf_resp) && got_sync_resp) {
                    s_bt.bcsp_synced = 1U;
                    s_bt.proto = BT_PROTO_BCSP;
                    /* Drain/answer any trailing peer CONF or SYNC so peer exits Curious state. */
                    for (uint32_t t = 0U; t < 2U; t++) {
                        uint32_t trlen = 0U;
                        if (bcsp_recv_pkt(&s_rx_pkt, 40U, NULL, 0U, &trlen) != BT_OK) {
                            break;
                        }
                        if (s_rx_pkt.ch == BT_BCSP_CH_LE && s_rx_pkt.len >= 4U) {
                            if (mem_eq4(s_rx_pkt.data, s_bcsp_conf)) {
                                (void)bcsp_send_pkt(0U, 0U, 0U, BT_BCSP_CH_LE, s_bcsp_conf_resp, 4U);
                            } else if (mem_eq4(s_rx_pkt.data, s_bcsp_sync)) {
                                (void)bcsp_send_pkt(0U, 0U, 0U, BT_BCSP_CH_LE, s_bcsp_sync_resp, 4U);
                            }
                        }
                    }
                    return BT_OK;
                }
            }
        }
    }
    return BT_ERR_TIMEOUT;
}

static int hci_evt_matches_opcode(const uint8_t *evt, uint32_t len, uint16_t opcode) {
    if (len >= 6U && evt[0] == HCI_EVT_CMD_COMPLETE) {
        uint16_t ev_op = (uint16_t)(evt[3] | ((uint16_t)evt[4] << 8));
        return (ev_op == opcode) ? 1 : 0;
    }
    if (len >= 6U && evt[0] == HCI_EVT_CMD_STATUS) {
        uint16_t ev_op = (uint16_t)(evt[4] | ((uint16_t)evt[5] << 8));
        return (ev_op == opcode) ? 1 : 0;
    }
    return 0;
}

int bt_bcsp_hci_cmd(uint16_t opcode, const uint8_t *params, uint8_t plen,
                    uint8_t *evt_out, uint32_t evt_cap, uint32_t *evt_len_out,
                    uint32_t timeout_ms) {
    if (!s_bt.bcsp_synced) {
        return BT_ERR_NO_HW;
    }
    if ((plen > 0U && params == NULL) || plen > 252U) {
        return BT_ERR_INVAL;
    }

    s_hci_cmd_buf[0] = (uint8_t)(opcode & 0xFFU);
    s_hci_cmd_buf[1] = (uint8_t)((opcode >> 8) & 0xFFU);
    s_hci_cmd_buf[2] = plen;
    if (plen > 0U) {
        mem_copy(s_hci_cmd_buf + 3U, params, plen);
    }
    uint16_t cmd_len = (uint16_t)(3U + plen);

    uint8_t seq = s_bt.tx_seq;
    uint8_t expect_ack = (uint8_t)((seq + 1U) & 7U);
    int rc = bcsp_send_pkt(seq, s_bt.rx_ack, 1U, BT_BCSP_CH_HCI_CMD, s_hci_cmd_buf, cmd_len);
    if (rc != BT_OK) {
        return rc;
    }
    s_bt.tx_seq = expect_ack;

    uint32_t tries = (timeout_ms < 100U) ? 1U : (timeout_ms / 100U);
    uint32_t retx_at = (tries >= 2U) ? (tries / 2U) : 0U;
    int retx_done = 0;
    int got_peer_ack = 0;

    for (uint32_t t = 0U; t < tries; t++) {
        if (!got_peer_ack && !retx_done && retx_at > 0U && t == retx_at) {
            (void)bcsp_send_pkt(seq, s_bt.rx_ack, 1U, BT_BCSP_CH_HCI_CMD, s_hci_cmd_buf, cmd_len);
            retx_done = 1;
        }
        uint32_t rlen = 0U;
        rc = bcsp_recv_pkt(&s_rx_pkt, 100U, s_bt.last_raw, BT_RAW_CAP, &rlen);
        if (rlen > 0U) {
            s_bt.last_raw_len = rlen;
        }
        if (rc != BT_OK) {
            continue;
        }
        if (((s_rx_pkt.ack - expect_ack) & 7U) < 4U) {
            got_peer_ack = 1;
        }
        int is_dup = bcsp_handle_rel_ack(&s_rx_pkt);
        if (s_rx_pkt.ch == BT_BCSP_CH_LE) {
            bcsp_handle_le(&s_rx_pkt);
            if (!got_peer_ack && s_rx_pkt.len >= 4U && mem_eq4(s_rx_pkt.data, s_bcsp_conf)) {
                (void)bcsp_send_pkt(seq, s_bt.rx_ack, 1U, BT_BCSP_CH_HCI_CMD, s_hci_cmd_buf, cmd_len);
            }
            continue;
        }
        if (is_dup) {
            continue;
        }
        if (s_rx_pkt.ch == BT_BCSP_CH_HCI_EVT &&
            hci_evt_matches_opcode(s_rx_pkt.data, s_rx_pkt.len, opcode)) {
            if (evt_out != NULL && evt_cap > 0U) {
                uint32_t n = (s_rx_pkt.len < evt_cap) ? (uint32_t)s_rx_pkt.len : evt_cap;
                mem_copy(evt_out, s_rx_pkt.data, n);
                if (evt_len_out != NULL) {
                    *evt_len_out = n;
                }
            }
            return BT_OK;
        }
        if (s_rx_pkt.ch != BT_BCSP_CH_ACK) {
            record_unexp_pkt(&s_rx_pkt);
        }
    }
    if (!got_peer_ack && s_bt.tx_seq == expect_ack) {
        s_bt.tx_seq = seq;
    }
    return BT_ERR_TIMEOUT;
}

static int hci_simple_cmd(uint16_t opcode, const uint8_t *params, uint8_t plen, uint32_t timeout_ms) {
    uint8_t evt[16];
    uint32_t elen = 0U;
    int rc = bt_bcsp_hci_cmd(opcode, params, plen, evt, sizeof(evt), &elen, timeout_ms);
    if (rc != BT_OK) {
        s_bt.last_hci_opcode = opcode;
        s_bt.last_hci_status = 0xFFU;
        return rc;
    }
    if (elen >= 6U && evt[0] == HCI_EVT_CMD_COMPLETE && evt[5] == 0x00U) {
        s_bt.last_hci_opcode = opcode;
        s_bt.last_hci_status = 0x00U;
        return BT_OK;
    }
    if (elen >= 6U && evt[0] == HCI_EVT_CMD_STATUS && evt[2] == 0x00U) {
        s_bt.last_hci_opcode = opcode;
        s_bt.last_hci_status = 0x00U;
        return BT_OK;
    }
    s_bt.last_hci_opcode = opcode;
    if (elen >= 6U && evt[0] == HCI_EVT_CMD_COMPLETE) {
        s_bt.last_hci_status = evt[5];
    } else if (elen >= 6U && evt[0] == HCI_EVT_CMD_STATUS) {
        s_bt.last_hci_status = evt[2];
    } else {
        s_bt.last_hci_status = 0xFFU;
    }
    return BT_ERR_PROTO;
}

int bt_hci_bringup_info(void) {
    uint8_t evt[64];
    uint32_t elen = 0U;

    /* HCI_Reset (0x0C03) */
    int rc = bt_bcsp_hci_cmd(HCI_OP_RESET, NULL, 0U, evt, sizeof(evt), &elen, 1000U);
    if (rc != BT_OK) {
        return rc;
    }

    /* HCI_Read_Local_Version_Information (0x1001) */
    elen = 0U;
    rc = bt_bcsp_hci_cmd(HCI_OP_READ_LOCAL_VERSION, NULL, 0U, evt, sizeof(evt), &elen, 500U);
    if (rc == BT_OK && elen >= 14U && evt[0] == HCI_EVT_CMD_COMPLETE && evt[5] == 0x00U) {
        s_bt.hci_ver   = evt[6];
        s_bt.hci_rev   = (uint16_t)(evt[7] | ((uint16_t)evt[8] << 8));
        s_bt.mfg_id    = (uint16_t)(evt[10] | ((uint16_t)evt[11] << 8));
        s_bt.ver_valid = 1U;
    }

    /* HCI_Read_BD_ADDR (0x1009) */
    elen = 0U;
    rc = bt_bcsp_hci_cmd(HCI_OP_READ_BD_ADDR, NULL, 0U, evt, sizeof(evt), &elen, 500U);
    if (rc == BT_OK && elen >= 12U && evt[0] == HCI_EVT_CMD_COMPLETE && evt[5] == 0x00U) {
        for (uint32_t i = 0U; i < 6U; i++) {
            s_bt.bd_addr[i] = evt[6U + i];
        }
        s_bt.bd_addr_valid = 1U;
    }
    return BT_OK;
}

int bt_set_local_name(const char *name) {
    if (!s_bt.bcsp_synced) {
        return BT_ERR_NO_HW;
    }
    if (name == NULL) {
        return BT_ERR_INVAL;
    }
    uint8_t payload[248];
    mem_zero(payload, sizeof(payload));
    uint32_t n = str_len_max(name, sizeof(payload) - 1U);
    if (n > 0U) {
        mem_copy(payload, (const uint8_t *)name, n);
    }
    return hci_simple_cmd(HCI_OP_WRITE_LOCAL_NAME, payload, (uint8_t)sizeof(payload), 1000U);
}

int bt_set_discoverable(int on) {
    if (!s_bt.bcsp_synced) {
        return BT_ERR_NO_HW;
    }
    uint8_t mode = on ? 0x03U : 0x00U; /* Inquiry Scan | Page Scan */
    int rc = hci_simple_cmd(HCI_OP_WRITE_SCAN_ENABLE, &mode, 1U, 500U);
    if (rc == BT_OK) {
        s_bt.discoverable = on ? 1U : 0U;
    }
    return rc;
}

static void save_prof_rx(uint32_t prof_idx) {
    if (prof_idx >= 3U) {
        return;
    }
    uint32_t n = (s_bt.last_raw_len > 16U) ? 16U : s_bt.last_raw_len;
    s_bt.prof_rx_len[prof_idx] = (uint8_t)n;
    if (n > 0U) {
        mem_copy(s_bt.prof_rx[prof_idx], s_bt.last_raw, n);
    }
}

int bt_finish_hci_setup(void) {
    /* Enable standard + RSSI + Extended Inquiry Result + Remote Name events. */
    static const uint8_t evt_mask[8] = {
        0xFFU, 0xFFU, 0xFBU, 0xFFU, 0x07U, 0xF8U, 0xBFU, 0x3DU
    };
    int rc = hci_simple_cmd(HCI_OP_SET_EVENT_MASK, evt_mask, (uint8_t)sizeof(evt_mask), 500U);
    if (rc != BT_OK) {
        return rc;
    }

    (void)bt_set_local_name("CatFishOS");

    /* Class of Device: Smartphone (0x5A020C). */
    static const uint8_t cod[3] = { 0x0CU, 0x02U, 0x5AU };
    (void)hci_simple_cmd(HCI_OP_WRITE_CLASS_OF_DEV, cod, (uint8_t)sizeof(cod), 500U);

    /* Best-effort: enable Inquiry Result with RSSI (mode 1). */
    uint8_t inq_mode = 0x01U;
    (void)hci_simple_cmd(HCI_OP_WRITE_INQUIRY_MODE, &inq_mode, 1U, 500U);

    s_bt.ready = 1U;
    return BT_OK;
}

int bt_up(void) {
    s_bt.ready = 0U;
    s_bt.discoverable = 0U;
    s_bt.ver_valid = 0U;
    s_bt.bd_addr_valid = 0U;
    s_scan_count = 0U;
    mem_zero(s_bt.prof_rx_len, (uint32_t)sizeof(s_bt.prof_rx_len));
    mem_zero(s_bt.prof_rx, (uint32_t)sizeof(s_bt.prof_rx));

    int rc = bt_hw_power_on();
    if (rc != BT_OK) {
        return rc;
    }

    bt_usif3_set_pinmux(1, BT_PCL49_M0_TX, BT_PCL50_M0_CTS);

    /* Attempt 0: live-proven Boot ROM BGR /4 (BGR=0x00CC0097, FDIV=0x17, PRTC=0x108). */
    s_bt.last_raw_len = 0U;
    rc = bt_usif3_uart_init(BT_UART_BGR_115200, BT_UART_ROM_FDIV_115200_26M, BT_PRTC_8E1);
    if (rc == BT_OK) {
        bt_uart_flush_rx();
        rc = bt_bcsp_sync(12U);
        if (rc != BT_OK) {
            save_prof_rx((uint32_t)BT_BAUD_PROF_ROM_DIV4);
        }
    }

    /* Attempt 1: stock CODE 26 MHz 115200 8E1 (BGR=0x01510120, FDIV=0x19, PRTC=0x108). */
    if (rc != BT_OK) {
        s_bt.last_raw_len = 0U;
        rc = bt_usif3_uart_init_stock(BT_PRTC_8E1);
        if (rc == BT_OK) {
            bt_uart_flush_rx();
            rc = bt_bcsp_sync(12U);
            if (rc != BT_OK) {
                save_prof_rx((uint32_t)BT_BAUD_PROF_CODE_26M);
            }
        }
    }

    /* Attempt 2: stock CODE 52 MHz 115200 8E1 (BGR=0x01510120, FDIV=0x33, PRTC=0x108). */
    if (rc != BT_OK) {
        s_bt.last_raw_len = 0U;
        rc = bt_usif3_uart_init_stock_52m(BT_PRTC_8E1);
        if (rc == BT_OK) {
            bt_uart_flush_rx();
            rc = bt_bcsp_sync(8U);
            if (rc != BT_OK) {
                save_prof_rx((uint32_t)BT_BAUD_PROF_CODE_52M);
            }
        }
    }

    if (rc != BT_OK) {
        return rc;
    }

    /* Bootstrap flashless CSR8810A04 ROM with stock PSKeys + WARM_RESET before HCI_Reset. */
    rc = bt_csr8810_bootstrap();
    if (rc != BT_OK) {
        return rc;
    }

    rc = bt_hci_bringup_info();
    if (rc != BT_OK) {
        return rc;
    }

    return bt_finish_hci_setup();
}

int bt_off(void) {
    return bt_hw_power_off();
}

static int scan_upsert(const uint8_t bd_addr[6], uint8_t psr, const uint8_t cod[3],
                       uint16_t clk_off, int has_rssi, int8_t rssi) {
    int idx = -1;
    for (uint32_t i = 0U; i < s_scan_count; i++) {
        if (mem_eq_n(s_scan_devs[i].bd_addr, bd_addr, 6U)) {
            idx = (int)i;
            break;
        }
    }
    if (idx < 0) {
        if (s_scan_count >= BT_SCAN_MAX_DEVS) {
            return -1;
        }
        idx = (int)s_scan_count++;
        mem_zero(&s_scan_devs[idx], (uint32_t)sizeof(s_scan_devs[idx]));
        mem_copy(s_scan_devs[idx].bd_addr, bd_addr, 6U);
    }
    s_scan_devs[idx].page_scan_rep = psr;
    s_scan_devs[idx].cod[0] = cod[0];
    s_scan_devs[idx].cod[1] = cod[1];
    s_scan_devs[idx].cod[2] = cod[2];
    s_scan_devs[idx].clock_offset = clk_off;
    if (has_rssi) {
        s_scan_devs[idx].rssi = rssi;
        s_scan_devs[idx].has_rssi = 1U;
    }
    return idx;
}

static void parse_eir_name(struct bt_scan_dev *dev, const uint8_t *eir, uint32_t len) {
    uint32_t pos = 0U;
    while (pos < len) {
        uint8_t flen = eir[pos];
        if (flen == 0U || pos + 1U + flen > len) {
            break;
        }
        uint8_t ftype = eir[pos + 1U];
        if (ftype == 0x08U || ftype == 0x09U) {
            uint32_t nlen = (uint32_t)(flen - 1U);
            copy_clean_name(dev->name, BT_NAME_MAX, eir + pos + 2U, nlen);
            if (ftype == 0x09U) {
                return;
            }
        }
        pos += (uint32_t)(1U + flen);
    }
}

static void parse_inquiry_event(const uint8_t *evt, uint32_t elen) {
    if (elen < 3U) {
        return;
    }
    uint8_t code = evt[0];
    uint8_t num = evt[2];
    if (code == HCI_EVT_INQUIRY_RESULT || code == HCI_EVT_INQUIRY_RESULT_RSSI) {
        int has_rssi = (code == HCI_EVT_INQUIRY_RESULT_RSSI) ? 1 : 0;
        uint32_t pos = 3U;
        for (uint8_t i = 0U; i < num; i++) {
            if (pos + 14U > elen) {
                break;
            }
            const uint8_t *bd = evt + pos;
            uint8_t psr = evt[pos + 6U];
            const uint8_t *cod = has_rssi ? (evt + pos + 8U) : (evt + pos + 9U);
            uint16_t clk = has_rssi
                ? (uint16_t)(evt[pos + 11U] | ((uint16_t)evt[pos + 12U] << 8))
                : (uint16_t)(evt[pos + 12U] | ((uint16_t)evt[pos + 13U] << 8));
            int8_t rssi = has_rssi ? (int8_t)evt[pos + 13U] : 0;
            (void)scan_upsert(bd, psr, cod, clk, has_rssi, rssi);
            pos += 14U;
        }
    } else if (code == HCI_EVT_EXT_INQUIRY_RESULT && elen >= 17U) {
        const uint8_t *bd = evt + 3U;
        uint8_t psr = evt[9];
        const uint8_t *cod = evt + 11U;
        uint16_t clk = (uint16_t)(evt[14] | ((uint16_t)evt[15] << 8));
        int8_t rssi = (int8_t)evt[16];
        int idx = scan_upsert(bd, psr, cod, clk, 1, rssi);
        if (idx >= 0 && elen > 17U) {
            parse_eir_name(&s_scan_devs[idx], evt + 17U, elen - 17U);
        }
    }
}

static void fetch_remote_name(struct bt_scan_dev *dev) {
    uint8_t params[10];
    mem_copy(params, dev->bd_addr, 6U);
    params[6] = dev->page_scan_rep;
    params[7] = 0U;
    uint16_t clk = (uint16_t)(dev->clock_offset | 0x8000U);
    params[8] = (uint8_t)(clk & 0xFFU);
    params[9] = (uint8_t)((clk >> 8) & 0xFFU);

    uint8_t evt[16];
    uint32_t elen = 0U;
    int rc = bt_bcsp_hci_cmd(HCI_OP_REMOTE_NAME_REQ, params, (uint8_t)sizeof(params),
                             evt, sizeof(evt), &elen, 500U);
    if (rc != BT_OK || elen < 6U || evt[0] != HCI_EVT_CMD_STATUS || evt[2] != 0x00U) {
        return;
    }

    for (uint32_t t = 0U; t < 15U; t++) {
        uint32_t rlen = 0U;
        rc = bcsp_recv_pkt(&s_rx_pkt, 100U, NULL, 0U, &rlen);
        if (rc != BT_OK) {
            continue;
        }
        int is_dup = bcsp_handle_rel_ack(&s_rx_pkt);
        if (s_rx_pkt.ch == BT_BCSP_CH_LE) {
            bcsp_handle_le(&s_rx_pkt);
            continue;
        }
        if (is_dup || s_rx_pkt.ch != BT_BCSP_CH_HCI_EVT || s_rx_pkt.len < 9U) {
            continue;
        }
        if (s_rx_pkt.data[0] == HCI_EVT_REMOTE_NAME_COMPLETE &&
            mem_eq_n(s_rx_pkt.data + 3U, dev->bd_addr, 6U)) {
            if (s_rx_pkt.data[2] == 0x00U) {
                copy_clean_name(dev->name, BT_NAME_MAX, s_rx_pkt.data + 9U,
                                (uint32_t)(s_rx_pkt.len - 9U));
            }
            return;
        }
    }
}

int bt_scan(uint8_t duration_1280ms, struct bt_scan_dev *out_devs,
            uint32_t max_devs, uint32_t *out_count) {
    if (!s_bt.bcsp_synced) {
        return BT_ERR_NO_HW;
    }
    if (duration_1280ms == 0U) {
        duration_1280ms = 4U;
    } else if (duration_1280ms > 10U) {
        duration_1280ms = 10U;
    }

    s_scan_count = 0U;
    uint8_t params[5] = { 0x33U, 0x8BU, 0x9EU, duration_1280ms, 0x00U }; /* GIAC */
    int rc = hci_simple_cmd(HCI_OP_INQUIRY, params, (uint8_t)sizeof(params), 800U);
    if (rc != BT_OK) {
        return rc;
    }

    uint32_t total_ms = (uint32_t)duration_1280ms * 1280U + 2500U;
    uint32_t tries = total_ms / 100U;
    int done = 0;
    s_bt.last_raw_len = 0U;

    for (uint32_t t = 0U; t < tries; t++) {
        uint32_t rlen = 0U;
        uint32_t off = s_bt.last_raw_len;
        uint8_t *dst = (off < BT_RAW_CAP) ? (s_bt.last_raw + off) : NULL;
        uint32_t rem = (off < BT_RAW_CAP) ? (BT_RAW_CAP - off) : 0U;
        rc = bcsp_recv_pkt(&s_rx_pkt, 100U, dst, rem, &rlen);
        if (rlen > 0U) {
            s_bt.last_raw_len = off + rlen;
        }
        if (rc != BT_OK) {
            continue;
        }
        int is_dup = bcsp_handle_rel_ack(&s_rx_pkt);
        if (s_rx_pkt.ch == BT_BCSP_CH_LE) {
            bcsp_handle_le(&s_rx_pkt);
            continue;
        }
        if (is_dup || s_rx_pkt.ch == BT_BCSP_CH_ACK) {
            continue;
        }
        if (s_rx_pkt.ch != BT_BCSP_CH_HCI_EVT || s_rx_pkt.len < 2U) {
            record_unexp_pkt(&s_rx_pkt);
            continue;
        }
        if (s_rx_pkt.data[0] == HCI_EVT_INQUIRY_COMPLETE) {
            done = 1;
            break;
        }
        if (s_rx_pkt.data[0] != HCI_EVT_INQUIRY_RESULT &&
            s_rx_pkt.data[0] != HCI_EVT_INQUIRY_RESULT_RSSI &&
            s_rx_pkt.data[0] != HCI_EVT_EXT_INQUIRY_RESULT) {
            record_unexp_pkt(&s_rx_pkt);
            continue;
        }
        parse_inquiry_event(s_rx_pkt.data, s_rx_pkt.len);
    }

    /* Resolve names for devices without an EIR name (cap at 8 to keep scan snappy). */
    uint32_t name_tries = 0U;
    for (uint32_t i = 0U; i < s_scan_count && name_tries < 8U; i++) {
        if (s_scan_devs[i].name[0] == '\0') {
            fetch_remote_name(&s_scan_devs[i]);
            name_tries++;
        }
    }

    (void)bt_get_scan_results(out_devs, max_devs, out_count);
    return (done || s_scan_count > 0U) ? BT_OK : BT_ERR_TIMEOUT;
}

int bt_get_scan_results(struct bt_scan_dev *out_devs, uint32_t max_devs,
                        uint32_t *out_count) {
    uint32_t n = s_scan_count;
    if (out_devs != NULL && max_devs > 0U) {
        if (n > max_devs) {
            n = max_devs;
        }
        for (uint32_t i = 0U; i < n; i++) {
            out_devs[i] = s_scan_devs[i];
        }
    }
    if (out_count != NULL) {
        *out_count = s_scan_count;
    }
    return BT_OK;
}

static int bccmd_xfer(uint16_t type, uint16_t varid,
                      const uint8_t *payload, uint16_t plen,
                      uint8_t *resp_out, uint32_t resp_cap,
                      uint32_t *resp_len_out, uint16_t *stat_out,
                      uint32_t timeout_ms) {
    if (!s_bt.bcsp_synced) {
        return BT_ERR_NO_HW;
    }
    if (plen > 0U && payload == NULL) {
        return BT_ERR_INVAL;
    }
    /* Match stock CODE sub_4141D10C: total bytes = max(18, 10 + plen), even. */
    uint32_t total_bytes = 10U + (uint32_t)plen;
    if (total_bytes < 18U) {
        total_bytes = 18U;
    } else if ((total_bytes & 1U) != 0U) {
        total_bytes++;
    }
    if (total_bytes > sizeof(s_bccmd_buf)) {
        return BT_ERR_INVAL;
    }
    uint16_t total_words = (uint16_t)(total_bytes / 2U);
    mem_zero(s_bccmd_buf, total_bytes);

    uint16_t req_seq = ++s_bccmd_seq;
    s_bccmd_buf[0] = (uint8_t)(type & 0xFFU);
    s_bccmd_buf[1] = (uint8_t)((type >> 8) & 0xFFU);
    s_bccmd_buf[2] = (uint8_t)(total_words & 0xFFU);
    s_bccmd_buf[3] = (uint8_t)((total_words >> 8) & 0xFFU);
    s_bccmd_buf[4] = (uint8_t)(req_seq & 0xFFU);
    s_bccmd_buf[5] = (uint8_t)((req_seq >> 8) & 0xFFU);
    s_bccmd_buf[6] = (uint8_t)(varid & 0xFFU);
    s_bccmd_buf[7] = (uint8_t)((varid >> 8) & 0xFFU);
    if (plen > 0U) {
        mem_copy(s_bccmd_buf + 10U, payload, plen);
    }

    uint8_t seq = s_bt.tx_seq;
    uint8_t expect_ack = (uint8_t)((seq + 1U) & 7U);
    int rc = bcsp_send_pkt(seq, s_bt.rx_ack, 1U, BT_BCSP_CH_BCCMD,
                           s_bccmd_buf, (uint16_t)total_bytes);
    if (rc != BT_OK) {
        return rc;
    }
    s_bt.tx_seq = expect_ack;

    if (timeout_ms == 0U) {
        return BT_OK;
    }

    uint32_t tries = (timeout_ms < 50U) ? 1U : (timeout_ms / 50U);
    uint32_t retx_at = (tries >= 2U) ? (tries / 2U) : 0U;
    int retx_done = 0;
    int got_peer_ack = 0;

    for (uint32_t t = 0U; t < tries; t++) {
        if (!got_peer_ack && !retx_done && retx_at > 0U && t == retx_at) {
            (void)bcsp_send_pkt(seq, s_bt.rx_ack, 1U, BT_BCSP_CH_BCCMD,
                                s_bccmd_buf, (uint16_t)total_bytes);
            retx_done = 1;
        }
        uint32_t rlen = 0U;
        rc = bcsp_recv_pkt(&s_rx_pkt, 50U, NULL, 0U, &rlen);
        if (rc != BT_OK) {
            continue;
        }
        if (((s_rx_pkt.ack - expect_ack) & 7U) < 4U) {
            got_peer_ack = 1;
        }
        int is_dup = bcsp_handle_rel_ack(&s_rx_pkt);
        if (s_rx_pkt.ch == BT_BCSP_CH_LE) {
            bcsp_handle_le(&s_rx_pkt);
            if (!got_peer_ack && s_rx_pkt.len >= 4U && mem_eq4(s_rx_pkt.data, s_bcsp_conf)) {
                (void)bcsp_send_pkt(seq, s_bt.rx_ack, 1U, BT_BCSP_CH_BCCMD,
                                    s_bccmd_buf, (uint16_t)total_bytes);
            }
            continue;
        }
        if (is_dup) {
            continue;
        }
        if (s_rx_pkt.ch != BT_BCSP_CH_ACK && s_rx_pkt.ch != BT_BCSP_CH_BCCMD) {
            record_unexp_pkt(&s_rx_pkt);
            continue;
        }
        if (s_rx_pkt.ch != BT_BCSP_CH_BCCMD || s_rx_pkt.len < 18U) {
            continue;
        }
        uint16_t rtype  = (uint16_t)(s_rx_pkt.data[0] | ((uint16_t)s_rx_pkt.data[1] << 8));
        uint16_t rseq   = (uint16_t)(s_rx_pkt.data[4] | ((uint16_t)s_rx_pkt.data[5] << 8));
        uint16_t rvarid = (uint16_t)(s_rx_pkt.data[6] | ((uint16_t)s_rx_pkt.data[7] << 8));
        uint16_t rstat  = (uint16_t)(s_rx_pkt.data[8] | ((uint16_t)s_rx_pkt.data[9] << 8));
        if (rtype == BT_BCCMD_GETRESP && rseq == req_seq && rvarid == varid) {
            if (stat_out != NULL) {
                *stat_out = rstat;
            }
            if (resp_out != NULL && resp_cap > 0U) {
                uint32_t n = (s_rx_pkt.len < resp_cap) ? (uint32_t)s_rx_pkt.len : resp_cap;
                mem_copy(resp_out, s_rx_pkt.data, n);
                if (resp_len_out != NULL) {
                    *resp_len_out = n;
                }
            }
            return (rstat == 0U) ? BT_OK : BT_ERR_PROTO;
        }
    }
    if (!got_peer_ack && s_bt.tx_seq == expect_ack) {
        s_bt.tx_seq = seq;
    }
    return BT_ERR_TIMEOUT;
}

int bt_bccmd_get_pskey(uint16_t pskey, uint16_t *words_out,
                       uint16_t max_words, uint16_t *words_len_out) {
    if (words_out == NULL || max_words == 0U || max_words > 80U) {
        return BT_ERR_INVAL;
    }
    uint32_t plen = 6U + (uint32_t)max_words * 2U;
    mem_zero(s_ps_pl, plen);
    s_ps_pl[0] = (uint8_t)(pskey & 0xFFU);
    s_ps_pl[1] = (uint8_t)((pskey >> 8) & 0xFFU);
    s_ps_pl[2] = (uint8_t)(max_words & 0xFFU);
    s_ps_pl[3] = (uint8_t)((max_words >> 8) & 0xFFU);
    s_ps_pl[4] = 0U;
    s_ps_pl[5] = 0U;

    uint8_t resp[200];
    uint32_t rlen = 0U;
    uint16_t stat = 0U;
    int rc = bccmd_xfer(BT_BCCMD_GETREQ, BT_BCCMD_VAR_PS, s_ps_pl, (uint16_t)plen,
                        resp, sizeof(resp), &rlen, &stat, 1000U);
    if (rc != BT_OK) {
        if (rc == BT_ERR_PROTO) {
            s_bt.bccmd_fail_key = pskey;
            s_bt.bccmd_fail_stat = stat;
        }
        return rc;
    }
    if (rlen < 16U) {
        return BT_ERR_PROTO;
    }
    uint16_t pslen = (uint16_t)(resp[12] | ((uint16_t)resp[13] << 8));
    uint16_t avail = (uint16_t)((rlen - 16U) / 2U);
    uint16_t n = pslen;
    if (n > avail) {
        n = avail;
    }
    if (n > max_words) {
        n = max_words;
    }
    for (uint16_t i = 0U; i < n; i++) {
        words_out[i] = (uint16_t)(resp[16U + i * 2U] |
                                  ((uint16_t)resp[17U + i * 2U] << 8));
    }
    if (words_len_out != NULL) {
        *words_len_out = n;
    }
    return BT_OK;
}

uint32_t bt_get_hq_pkt(uint8_t *out, uint32_t cap, uint16_t *full_len_out) {
    if (full_len_out != NULL) {
        *full_len_out = s_hq_pkt_full_len;
    }
    uint32_t n = ((uint32_t)s_hq_pkt_len < cap) ? (uint32_t)s_hq_pkt_len : cap;
    if (out != NULL && n > 0U) {
        mem_copy(out, s_hq_pkt, n);
    }
    return n;
}

int bt_bccmd_get_u16(uint16_t varid, uint16_t *val_out) {
    if (val_out == NULL) {
        return BT_ERR_INVAL;
    }
    uint8_t resp[32];
    uint32_t rlen = 0U;
    uint16_t stat = 0U;
    int rc = bccmd_xfer(BT_BCCMD_GETREQ, varid, NULL, 0U,
                        resp, sizeof(resp), &rlen, &stat, 600U);
    if (rc != BT_OK) {
        if (rc == BT_ERR_PROTO) {
            s_bt.bccmd_fail_key = varid;
            s_bt.bccmd_fail_stat = stat;
        }
        return rc;
    }
    if (rlen < 12U) {
        return BT_ERR_PROTO;
    }
    *val_out = (uint16_t)(resp[10] | ((uint16_t)resp[11] << 8));
    return BT_OK;
}

int bt_bccmd_set_u16(uint16_t varid, uint16_t val) {
    uint8_t pl[2] = { (uint8_t)(val & 0xFFU), (uint8_t)((val >> 8) & 0xFFU) };
    uint16_t stat = 0U;
    int rc = bccmd_xfer(BT_BCCMD_SETREQ, varid, pl, 2U,
                        NULL, 0U, NULL, &stat, 600U);
    if (rc == BT_ERR_PROTO) {
        s_bt.bccmd_fail_key = varid;
        s_bt.bccmd_fail_stat = stat;
    }
    return rc;
}

int bt_bccmd_get_u32(uint16_t varid, uint32_t *val_out) {
    if (val_out == NULL) {
        return BT_ERR_INVAL;
    }
    uint8_t resp[32];
    uint32_t rlen = 0U;
    uint16_t stat = 0U;
    int rc = bccmd_xfer(BT_BCCMD_GETREQ, varid, NULL, 0U,
                        resp, sizeof(resp), &rlen, &stat, 600U);
    if (rc != BT_OK) {
        if (rc == BT_ERR_PROTO) {
            s_bt.bccmd_fail_key = varid;
            s_bt.bccmd_fail_stat = stat;
        }
        return rc;
    }
    if (rlen < 14U) {
        return BT_ERR_PROTO;
    }
    uint16_t hi = (uint16_t)(resp[10] | ((uint16_t)resp[11] << 8));
    uint16_t lo = (uint16_t)(resp[12] | ((uint16_t)resp[13] << 8));
    *val_out = ((uint32_t)hi << 16) | (uint32_t)lo;
    return BT_OK;
}

int bt_bccmd_get_raw(uint16_t varid, uint16_t *stat_out, uint16_t *words_out,
                     uint16_t max_words, uint16_t *nwords_out) {
    uint8_t resp[160];
    uint32_t rlen = 0U;
    uint16_t stat = 0U;
    int rc = bccmd_xfer(BT_BCCMD_GETREQ, varid, NULL, 0U,
                        resp, sizeof(resp), &rlen, &stat, 800U);
    if (stat_out != NULL) {
        *stat_out = stat;
    }
    if (rc != BT_OK) {
        if (nwords_out != NULL) {
            *nwords_out = 0U;
        }
        return rc;
    }
    uint16_t avail = (rlen >= 12U) ? (uint16_t)((rlen - 10U) / 2U) : 0U;
    uint16_t n = (avail < max_words) ? avail : max_words;
    if (words_out != NULL) {
        for (uint16_t i = 0U; i < n; i++) {
            words_out[i] = (uint16_t)(resp[10U + i * 2U] |
                                      ((uint16_t)resp[11U + i * 2U] << 8));
        }
    }
    if (nwords_out != NULL) {
        *nwords_out = n;
    }
    return BT_OK;
}

int bt_bcsp_ch_probe(uint8_t ch, const uint8_t *payload, uint16_t plen,
                     uint8_t *rx_ch_out, uint8_t *rx_out, uint32_t rx_cap,
                     uint32_t *rx_len_out, uint32_t timeout_ms) {
    if (!s_bt.bcsp_synced) {
        return BT_ERR_NO_HW;
    }
    if (ch > 15U || (plen > 0U && payload == NULL) || plen > sizeof(s_rx_pkt.data)) {
        return BT_ERR_INVAL;
    }
    if (rx_len_out != NULL) {
        *rx_len_out = 0U;
    }
    uint8_t seq = s_bt.tx_seq;
    uint8_t expect_ack = (uint8_t)((seq + 1U) & 7U);
    int rc = bcsp_send_pkt(seq, s_bt.rx_ack, 1U, ch, payload, plen);
    if (rc != BT_OK) {
        return rc;
    }
    s_bt.tx_seq = expect_ack;

    uint32_t tries = (timeout_ms < 50U) ? 1U : (timeout_ms / 50U);
    int got_peer_ack = 0;
    for (uint32_t t = 0U; t < tries; t++) {
        uint32_t rlen = 0U;
        rc = bcsp_recv_pkt(&s_rx_pkt, 50U, NULL, 0U, &rlen);
        if (rc != BT_OK) {
            continue;
        }
        if (((s_rx_pkt.ack - expect_ack) & 7U) < 4U) {
            got_peer_ack = 1;
        }
        int is_dup = bcsp_handle_rel_ack(&s_rx_pkt);
        if (s_rx_pkt.ch == BT_BCSP_CH_LE) {
            bcsp_handle_le(&s_rx_pkt);
            continue;
        }
        if (is_dup || s_rx_pkt.ch == BT_BCSP_CH_ACK) {
            continue;
        }
        if (rx_ch_out != NULL) {
            *rx_ch_out = s_rx_pkt.ch;
        }
        if (rx_out != NULL && rx_cap > 0U) {
            uint32_t n = (s_rx_pkt.len < rx_cap) ? (uint32_t)s_rx_pkt.len : rx_cap;
            if (n > 0U) {
                mem_copy(rx_out, s_rx_pkt.data, n);
            }
            if (rx_len_out != NULL) {
                *rx_len_out = n;
            }
        }
        return BT_OK;
    }
    if (!got_peer_ack && s_bt.tx_seq == expect_ack) {
        s_bt.tx_seq = seq;
    }
    return BT_ERR_TIMEOUT;
}

void bt_drain_unsolicited(uint32_t wait_ms) {
    if (!s_bt.bcsp_synced) {
        return;
    }
    uint32_t slices = (wait_ms < 20U) ? 1U : (wait_ms / 20U);
    for (uint32_t i = 0U; i < slices; i++) {
        uint32_t rlen = 0U;
        if (bcsp_recv_pkt(&s_rx_pkt, 20U, NULL, 0U, &rlen) != BT_OK) {
            continue;
        }
        int is_dup = bcsp_handle_rel_ack(&s_rx_pkt);
        if (s_rx_pkt.ch == BT_BCSP_CH_LE) {
            bcsp_handle_le(&s_rx_pkt);
            continue;
        }
        if (!is_dup && s_rx_pkt.ch != BT_BCSP_CH_ACK) {
            record_unexp_pkt(&s_rx_pkt);
        }
    }
}

int bt_bccmd_ps_next(uint16_t prev_key, uint16_t store, uint16_t *next_key_out) {
    if (next_key_out == NULL) {
        return BT_ERR_INVAL;
    }
    uint8_t pl[6];
    pl[0] = (uint8_t)(prev_key & 0xFFU);
    pl[1] = (uint8_t)((prev_key >> 8) & 0xFFU);
    pl[2] = (uint8_t)(store & 0xFFU);
    pl[3] = (uint8_t)((store >> 8) & 0xFFU);
    pl[4] = 0U;
    pl[5] = 0U;

    uint8_t resp[32];
    uint32_t rlen = 0U;
    uint16_t stat = 0U;
    int rc = bccmd_xfer(BT_BCCMD_GETREQ, BT_BCCMD_VAR_PS_NEXT, pl, 6U,
                        resp, sizeof(resp), &rlen, &stat, 600U);
    if (rc != BT_OK) {
        return rc;
    }
    if (rlen < 16U) {
        return BT_ERR_PROTO;
    }
    *next_key_out = (uint16_t)(resp[14] | ((uint16_t)resp[15] << 8));
    return BT_OK;
}

int bt_bccmd_get_build_id(uint16_t *build_id_out) {
    return bt_bccmd_get_u16(BT_BCCMD_VAR_BUILDID, build_id_out);
}

int bt_bccmd_set_pskey(uint16_t pskey, uint16_t store,
                       const uint16_t *words, uint16_t nwords) {
    if ((nwords > 0U && words == NULL) || nwords > 80U) {
        return BT_ERR_INVAL;
    }
    s_ps_pl[0] = (uint8_t)(pskey & 0xFFU);
    s_ps_pl[1] = (uint8_t)((pskey >> 8) & 0xFFU);
    s_ps_pl[2] = (uint8_t)(nwords & 0xFFU);
    s_ps_pl[3] = (uint8_t)((nwords >> 8) & 0xFFU);
    s_ps_pl[4] = (uint8_t)(store & 0xFFU);
    s_ps_pl[5] = (uint8_t)((store >> 8) & 0xFFU);
    for (uint16_t i = 0U; i < nwords; i++) {
        s_ps_pl[6U + i * 2U] = (uint8_t)(words[i] & 0xFFU);
        s_ps_pl[7U + i * 2U] = (uint8_t)((words[i] >> 8) & 0xFFU);
    }
    uint16_t stat = 0U;
    int rc = bccmd_xfer(BT_BCCMD_SETREQ, BT_BCCMD_VAR_PS,
                        s_ps_pl, (uint16_t)(6U + nwords * 2U),
                        NULL, 0U, NULL, &stat, 600U);
    if (rc == BT_ERR_PROTO) {
        s_bt.bccmd_fail_key = pskey;
        s_bt.bccmd_fail_stat = stat;
    }
    return rc;
}

int bt_bccmd_warm_reset(void) {
    if (!s_bt.bcsp_synced) {
        return BT_ERR_NO_HW;
    }
    uint32_t total_bytes = 18U;
    uint16_t total_words = 9U;
    mem_zero(s_bccmd_buf, total_bytes);

    uint16_t req_seq = ++s_bccmd_seq;
    s_bccmd_buf[0] = (uint8_t)(BT_BCCMD_SETREQ & 0xFFU);
    s_bccmd_buf[1] = (uint8_t)((BT_BCCMD_SETREQ >> 8) & 0xFFU);
    s_bccmd_buf[2] = (uint8_t)(total_words & 0xFFU);
    s_bccmd_buf[3] = (uint8_t)((total_words >> 8) & 0xFFU);
    s_bccmd_buf[4] = (uint8_t)(req_seq & 0xFFU);
    s_bccmd_buf[5] = (uint8_t)((req_seq >> 8) & 0xFFU);
    s_bccmd_buf[6] = (uint8_t)(BT_BCCMD_VAR_WARM_RESET & 0xFFU);
    s_bccmd_buf[7] = (uint8_t)((BT_BCCMD_VAR_WARM_RESET >> 8) & 0xFFU);

    uint8_t seq = s_bt.tx_seq;
    uint8_t expect_ack = (uint8_t)((seq + 1U) & 7U);
    s_bt.wrst_acked = 0U;

    int rc = bcsp_send_pkt(seq, s_bt.rx_ack, 1U, BT_BCSP_CH_BCCMD,
                           s_bccmd_buf, (uint16_t)total_bytes);
    if (rc != BT_OK) {
        return rc;
    }
    s_bt.tx_seq = expect_ack;

    for (uint32_t t = 0U; t < 5U; t++) {
        uint32_t rlen = 0U;
        if (bcsp_recv_pkt(&s_rx_pkt, 30U, NULL, 0U, &rlen) != BT_OK) {
            continue;
        }
        if (((s_rx_pkt.ack - expect_ack) & 7U) < 4U) {
            s_bt.wrst_acked = 1U;
            return BT_OK;
        }
        if (s_rx_pkt.ch == BT_BCSP_CH_LE && s_rx_pkt.len >= 4U &&
            mem_eq4(s_rx_pkt.data, s_bcsp_sync)) {
            s_bt.wrst_acked = 2U;
            return BT_OK;
        }
    }
    return BT_OK;
}

static int apply_pskey_record(uint16_t key, const uint16_t *words, uint16_t nwords) {
    int rc = bt_bccmd_set_pskey(key, BT_PSSTORE_RAM, words, nwords);
    if (rc == BT_OK) {
        s_bt.bccmd_ps_ok++;
        return BT_OK;
    }
    if (rc == BT_ERR_PROTO) {
        s_bt.bccmd_ps_fail++;
        return BT_OK; /* continue on non-fatal PSKey status rejection */
    }
    return rc;
}

static void verify_21f5_readback(void) {
    const struct bt_pskey_entry *ent = NULL;
    for (uint32_t i = 0U; i < g_bt_csr8810_a04_pskey_count; i++) {
        if (g_bt_csr8810_a04_pskeys[i].key == 0x21F5U) {
            ent = &g_bt_csr8810_a04_pskeys[i];
            break;
        }
    }
    if (ent == NULL) {
        return;
    }
    uint16_t rn = 0U;
    int rc = bt_bccmd_get_pskey(0x21F5U, s_ps_rb, 64U, &rn);
    s_bt.ps_21f5_rb_rc = (int8_t)rc;
    s_bt.ps_21f5_rb_n = (rn > 255U) ? 255U : (uint8_t)rn;
    if (rc != BT_OK) {
        return;
    }
    uint32_t mis = (rn == ent->nwords) ? 0U : 1U;
    uint32_t cmp_n = (rn < ent->nwords) ? (uint32_t)rn : (uint32_t)ent->nwords;
    for (uint32_t i = 0U; i < cmp_n; i++) {
        if (s_ps_rb[i] != ent->words[i]) {
            mis++;
        }
    }
    s_bt.ps_21f5_rb_mis = (mis > 255U) ? 255U : (uint8_t)mis;
}

int bt_csr8810_bootstrap_mode(uint32_t mode) {
    if (mode > BT_BOOT_MODE_STOCK_KEEP_FTRIM) {
        return BT_ERR_INVAL;
    }

    s_bt.bccmd_build_id = 0U;
    s_bt.bccmd_ps_ok = 0U;
    s_bt.bccmd_ps_fail = 0U;
    s_bt.bccmd_fail_key = 0U;
    s_bt.bccmd_fail_stat = 0U;
    s_bt.warm_reset_done = 0U;
    s_bt.wrst_acked = 0U;
    s_bt.ps_01ea_def[0] = 0U;
    s_bt.ps_01ea_def[1] = 0U;
    s_bt.ps_01bf_def = 0U;
    s_bt.ps_01fe_rb = 0U;
    s_bt.ps_21f5_rb_rc = 0;
    s_bt.ps_21f5_rb_n = 0U;
    s_bt.ps_21f5_rb_mis = 0U;
    s_bt.unexp_count = 0U;
    s_hq_pkt_len = 0U;
    s_hq_pkt_full_len = 0U;

    uint16_t bid = 0U;
    int rc = bt_bccmd_get_build_id(&bid);
    if (rc != BT_OK) {
        return rc;
    }
    s_bt.bccmd_build_id = bid;

    /* Read ROM defaults for UART bitrate/config before modifying PSKeys (best-effort). */
    uint16_t rwords[2] = { 0U, 0U };
    uint16_t rlen = 0U;
    if (bt_bccmd_get_pskey(0x01EAU, rwords, 2U, &rlen) == BT_OK && rlen >= 2U) {
        s_bt.ps_01ea_def[0] = rwords[0];
        s_bt.ps_01ea_def[1] = rwords[1];
    }
    rwords[0] = 0U;
    rlen = 0U;
    if (bt_bccmd_get_pskey(0x01BFU, rwords, 1U, &rlen) == BT_OK && rlen >= 1U) {
        s_bt.ps_01bf_def = rwords[0];
    }

    /* Common PSKeys from stock CODE sub_4007AA10 (RAM config 0x600A6A68). */
    static const uint16_t ps_01fe[1] = { 0x6590U }; /* PSKEY_ANA_FREQ = 26000 kHz */
    static const uint16_t ps_01ea_1843k[2] = { 0x001CU, 0x2000U }; /* 1,843,200 bps (seg11 0x600A6A78) */
    static const uint16_t ps_01f6[1] = { 0x0000U }; /* PSKEY_ANA_FTRIM = 0 (ext 26 MHz TCXO) */
    static const uint16_t ps_01f9[1] = { 0x0001U }; /* PSKEY_HOST_INTERFACE = BCSP */
    static const uint16_t ps_025d[1] = { 0x0001U }; /* PSKEY_VM_DISABLE */
    static const uint16_t ps_0001[4] = { 0x0099U, 0x9999U, 0x005BU, 0x0002U }; /* PSKEY_BDADDR */
    static const uint16_t ps_03c3_0[1] = { 0x0000U }; /* DEEP_SLEEP_USE_EXT_CLK = 0 */
    static const uint16_t ps_03c3_1[1] = { 0x0001U }; /* DEEP_SLEEP_USE_EXT_CLK = 1 */
    static const uint16_t ps_2579[1] = { 0x0000U };
    static const uint16_t ps_21e4[1] = { 0x0003U };
    static const uint16_t ps_0229_0[1] = { 0x0000U }; /* DEEP_SLEEP_STATE = disabled */
    static const uint16_t ps_0229_3[1] = { 0x0003U }; /* DEEP_SLEEP_STATE = stock */
    static const uint16_t ps_01c6[1] = { 0x0006U }; /* PSKEY_UART_TX_WINDOW_SIZE */
    static const uint16_t ps_0021[1] = { 0x0014U }; /* PSKEY_MAX_TX_POWER */
    static const uint16_t ps_0017[1] = { 0x0014U }; /* PSKEY_DEFAULT_TX_POWER */
    static const uint16_t ps_01b3[2] = { 0x0800U, 0x0012U }; /* PSKEY_PCM_CONFIG32 */

    static const struct bt_pskey_entry common4_ftrim_def_ps[] = {
        { 0x01FEU, 1U, ps_01fe },
        { 0x01F9U, 1U, ps_01f9 },
        { 0x025DU, 1U, ps_025d },
        { 0x0001U, 4U, ps_0001 },
    };
    static const struct bt_pskey_entry common7_min_ps[] = {
        { 0x01FEU, 1U, ps_01fe },
        { 0x01F6U, 1U, ps_01f6 },
        { 0x01F9U, 1U, ps_01f9 },
        { 0x025DU, 1U, ps_025d },
        { 0x0001U, 4U, ps_0001 },
        { 0x03C3U, 1U, ps_03c3_0 },
        { 0x0229U, 1U, ps_0229_0 },
    };
    static const struct bt_pskey_entry common11_nosleep_ps[] = {
        { 0x01FEU, 1U, ps_01fe },
        { 0x01F6U, 1U, ps_01f6 },
        { 0x01F9U, 1U, ps_01f9 },
        { 0x025DU, 1U, ps_025d },
        { 0x0001U, 4U, ps_0001 },
        { 0x03C3U, 1U, ps_03c3_0 },
        { 0x0229U, 1U, ps_0229_0 },
        { 0x01C6U, 1U, ps_01c6 },
        { 0x0021U, 1U, ps_0021 },
        { 0x0017U, 1U, ps_0017 },
        { 0x01B3U, 2U, ps_01b3 },
    };
    static const struct bt_pskey_entry common13_stock_ps[] = {
        { 0x01FEU, 1U, ps_01fe },
        { 0x01F6U, 1U, ps_01f6 },
        { 0x01F9U, 1U, ps_01f9 },
        { 0x025DU, 1U, ps_025d },
        { 0x0001U, 4U, ps_0001 },
        { 0x03C3U, 1U, ps_03c3_1 },
        { 0x2579U, 1U, ps_2579 },
        { 0x21E4U, 1U, ps_21e4 },
        { 0x0229U, 1U, ps_0229_3 },
        { 0x01C6U, 1U, ps_01c6 },
        { 0x0021U, 1U, ps_0021 },
        { 0x0017U, 1U, ps_0017 },
        { 0x01B3U, 2U, ps_01b3 },
    };
    static const struct bt_pskey_entry common14_stock_1843k_ps[] = {
        { 0x01FEU, 1U, ps_01fe },
        { 0x01EAU, 2U, ps_01ea_1843k },
        { 0x01F6U, 1U, ps_01f6 },
        { 0x01F9U, 1U, ps_01f9 },
        { 0x025DU, 1U, ps_025d },
        { 0x0001U, 4U, ps_0001 },
        { 0x03C3U, 1U, ps_03c3_1 },
        { 0x2579U, 1U, ps_2579 },
        { 0x21E4U, 1U, ps_21e4 },
        { 0x0229U, 1U, ps_0229_3 },
        { 0x01C6U, 1U, ps_01c6 },
        { 0x0021U, 1U, ps_0021 },
        { 0x0017U, 1U, ps_0017 },
        { 0x01B3U, 2U, ps_01b3 },
    };

    static const uint8_t rf12_idx[] = {
        0U, 1U, 2U, 3U, 4U, 5U, 9U, 10U, 13U, 14U, 17U, 18U
    };

    const struct bt_pskey_entry *common_tbl = common13_stock_ps;
    uint32_t common_count = (uint32_t)(sizeof(common13_stock_ps) / sizeof(common13_stock_ps[0]));
    int use_all19 = 0;
    int skip_ftrim = 0;
    int skip_rf12 = 0;
    int skip_21f5 = 0;
    int only_21f5 = 0;
    int switch_1843k = 0;
    int keep_rx = 0;
    uint32_t sync_tries = 10U;

    if (mode == BT_BOOT_MODE_STOCK_NO_21F5) {
        use_all19 = 1;
        skip_21f5 = 1;
    } else if (mode == BT_BOOT_MODE_STOCK_ALL32) {
        use_all19 = 1;
    } else if (mode == BT_BOOT_MODE_STOCK_ALL33_1843K) {
        common_tbl = common14_stock_1843k_ps;
        common_count = (uint32_t)(sizeof(common14_stock_1843k_ps) / sizeof(common14_stock_1843k_ps[0]));
        use_all19 = 1;
        switch_1843k = 1;
    } else if (mode == BT_BOOT_MODE_STOCK_NO21F5_1843K) {
        common_tbl = common14_stock_1843k_ps;
        common_count = (uint32_t)(sizeof(common14_stock_1843k_ps) / sizeof(common14_stock_1843k_ps[0]));
        use_all19 = 1;
        skip_21f5 = 1;
        switch_1843k = 1;
    } else if (mode == BT_BOOT_MODE_NOSLEEP_NO_21F5) {
        common_tbl = common11_nosleep_ps;
        common_count = (uint32_t)(sizeof(common11_nosleep_ps) / sizeof(common11_nosleep_ps[0]));
        use_all19 = 1;
        skip_21f5 = 1;
    } else if (mode == BT_BOOT_MODE_NOSLEEP_ALL32) {
        common_tbl = common11_nosleep_ps;
        common_count = (uint32_t)(sizeof(common11_nosleep_ps) / sizeof(common11_nosleep_ps[0]));
        use_all19 = 1;
        keep_rx = 1;
        sync_tries = 20U;
    } else if (mode == BT_BOOT_MODE_MIN_21F5) {
        common_tbl = common7_min_ps;
        common_count = (uint32_t)(sizeof(common7_min_ps) / sizeof(common7_min_ps[0]));
        use_all19 = 1;
        only_21f5 = 1;
        keep_rx = 1;
        sync_tries = 20U;
    } else if (mode == BT_BOOT_MODE_FTRIM_DEF_21F5) {
        common_tbl = common4_ftrim_def_ps;
        common_count = (uint32_t)(sizeof(common4_ftrim_def_ps) / sizeof(common4_ftrim_def_ps[0]));
        use_all19 = 1;
        only_21f5 = 1;
        keep_rx = 1;
        sync_tries = 20U;
    } else if (mode == BT_BOOT_MODE_MIN_NOPATCH) {
        common_tbl = common4_ftrim_def_ps;
        common_count = (uint32_t)(sizeof(common4_ftrim_def_ps) / sizeof(common4_ftrim_def_ps[0]));
        use_all19 = 0;
        skip_rf12 = 1;
        keep_rx = 1;
        sync_tries = 20U;
    } else if (mode == BT_BOOT_MODE_NOSLEEP_KEEP_FTRIM) {
        common_tbl = common11_nosleep_ps;
        common_count = (uint32_t)(sizeof(common11_nosleep_ps) / sizeof(common11_nosleep_ps[0]));
        use_all19 = 1;
        skip_21f5 = 1;
        skip_ftrim = 1;
    } else if (mode == BT_BOOT_MODE_STOCK_KEEP_FTRIM) {
        common_tbl = common13_stock_ps;
        common_count = (uint32_t)(sizeof(common13_stock_ps) / sizeof(common13_stock_ps[0]));
        use_all19 = 1;
        skip_21f5 = 1;
        skip_ftrim = 1;
    }

    for (uint32_t i = 0U; i < common_count; i++) {
        if (skip_ftrim && common_tbl[i].key == 0x01F6U) {
            continue;
        }
        rc = apply_pskey_record(common_tbl[i].key, common_tbl[i].words, common_tbl[i].nwords);
        if (rc != BT_OK) {
            return rc;
        }
    }

    if (bid == BT_CSR8810_A04_BUILD_ID) {
        if (use_all19) {
            for (uint32_t i = 0U; i < g_bt_csr8810_a04_pskey_count; i++) {
                if (skip_21f5 && g_bt_csr8810_a04_pskeys[i].key == 0x21F5U) {
                    continue;
                }
                if (only_21f5 && g_bt_csr8810_a04_pskeys[i].key != 0x21F5U) {
                    continue;
                }
                rc = apply_pskey_record(g_bt_csr8810_a04_pskeys[i].key,
                                        g_bt_csr8810_a04_pskeys[i].words,
                                        g_bt_csr8810_a04_pskeys[i].nwords);
                if (rc != BT_OK) {
                    return rc;
                }
            }
        } else if (!skip_rf12) {
            for (uint32_t i = 0U; i < (uint32_t)(sizeof(rf12_idx) / sizeof(rf12_idx[0])); i++) {
                uint32_t idx = rf12_idx[i];
                if (idx < g_bt_csr8810_a04_pskey_count) {
                    rc = apply_pskey_record(g_bt_csr8810_a04_pskeys[idx].key,
                                            g_bt_csr8810_a04_pskeys[idx].words,
                                            g_bt_csr8810_a04_pskeys[idx].nwords);
                    if (rc != BT_OK) {
                        return rc;
                    }
                }
            }
        }
    }

    uint16_t rb1fe = 0U;
    uint16_t n1fe = 0U;
    if (bt_bccmd_get_pskey(0x01FEU, &rb1fe, 1U, &n1fe) == BT_OK && n1fe >= 1U) {
        s_bt.ps_01fe_rb = rb1fe;
    }
    if (bid == BT_CSR8810_A04_BUILD_ID && use_all19 && !skip_21f5) {
        verify_21f5_readback();
    }

    /* NO_VARIABLE fence before WARM_RESET (matching sub_4007AA10). */
    uint16_t stat = 0U;
    (void)bccmd_xfer(BT_BCCMD_GETREQ, BT_BCCMD_VAR_NO_VAR,
                     NULL, 0U, NULL, 0U, NULL, &stat, 500U);

    rc = bt_bccmd_warm_reset();
    if (rc != BT_OK) {
        return rc;
    }
    s_bt.warm_reset_done = 1U;
    platform_mdelay(250U);

    if (switch_1843k) {
        rc = bt_usif3_uart_init_stock_1843200(BT_PRTC_8E1);
        if (rc != BT_OK) {
            return rc;
        }
    }

    if (!keep_rx) {
        wr32(USIF3_BASE + USIF3_OFF_ICR, 0xFFFFFFFFU);
        mmio_barrier();
        bt_uart_flush_rx();
    }
    s_bt.last_raw_len = 0U;
    return bt_bcsp_sync(sync_tries);
}

int bt_hci_inquiry_cancel(uint8_t *hci_status_out) {
    uint8_t evt[16];
    uint32_t elen = 0U;
    int rc = bt_bcsp_hci_cmd(HCI_OP_INQUIRY_CANCEL, NULL, 0U,
                             evt, sizeof(evt), &elen, 500U);
    if (rc == BT_OK && elen >= 6U && evt[0] == HCI_EVT_CMD_COMPLETE) {
        if (hci_status_out != NULL) {
            *hci_status_out = evt[5];
        }
        return BT_OK;
    }
    if (hci_status_out != NULL) {
        *hci_status_out = 0xFFU;
    }
    return (rc != BT_OK) ? rc : BT_ERR_PROTO;
}

int bt_csr8810_bootstrap(void) {
    return bt_csr8810_bootstrap_mode(BT_BOOT_MODE_NOSLEEP_KEEP_FTRIM);
}

int bt_bccmd_radiotest(uint16_t test_id, uint16_t p1, uint16_t p2, uint16_t p3,
                       uint16_t *stat_out) {
    uint8_t pl[8];
    pl[0] = (uint8_t)(test_id & 0xFFU);
    pl[1] = (uint8_t)((test_id >> 8) & 0xFFU);
    pl[2] = (uint8_t)(p1 & 0xFFU);
    pl[3] = (uint8_t)((p1 >> 8) & 0xFFU);
    pl[4] = (uint8_t)(p2 & 0xFFU);
    pl[5] = (uint8_t)((p2 >> 8) & 0xFFU);
    pl[6] = (uint8_t)(p3 & 0xFFU);
    pl[7] = (uint8_t)((p3 >> 8) & 0xFFU);
    uint16_t stat = 0U;
    int rc = bccmd_xfer(BT_BCCMD_SETREQ, BT_BCCMD_VAR_RADIOTEST,
                        pl, (uint16_t)sizeof(pl), NULL, 0U, NULL, &stat, 600U);
    if (stat_out != NULL) {
        *stat_out = stat;
    }
    if (rc == BT_ERR_PROTO) {
        s_bt.bccmd_fail_key = BT_BCCMD_VAR_RADIOTEST;
        s_bt.bccmd_fail_stat = stat;
    }
    return rc;
}

static const struct bt_pskey_entry *find_pskey_entry(uint16_t key) {
    for (uint32_t i = 0U; i < g_bt_csr8810_a04_pskey_count; i++) {
        if (g_bt_csr8810_a04_pskeys[i].key == key) {
            return &g_bt_csr8810_a04_pskeys[i];
        }
    }
    return NULL;
}

int bt_patch_probe(uint32_t test_case) {
    if (test_case > 7U) {
        return BT_ERR_INVAL;
    }

    s_bt.bccmd_build_id = 0U;
    s_bt.bccmd_ps_ok = 0U;
    s_bt.bccmd_ps_fail = 0U;
    s_bt.bccmd_fail_key = 0U;
    s_bt.bccmd_fail_stat = 0U;
    s_bt.warm_reset_done = 0U;
    s_bt.wrst_acked = 0U;
    s_bt.unexp_count = 0U;
    s_hq_pkt_len = 0U;
    s_hq_pkt_full_len = 0U;

    uint16_t bid = 0U;
    int rc = bt_bccmd_get_build_id(&bid);
    if (rc != BT_OK) {
        return rc;
    }
    s_bt.bccmd_build_id = bid;

    static const uint16_t ps_01fe[1] = { 0x6590U };
    static const uint16_t ps_01f9[1] = { 0x0001U };
    static const uint16_t ps_025d[1] = { 0x0001U };
    static const uint16_t ps_0001[4] = { 0x0099U, 0x9999U, 0x005BU, 0x0002U };
    static const struct bt_pskey_entry base4[] = {
        { 0x01FEU, 1U, ps_01fe },
        { 0x01F9U, 1U, ps_01f9 },
        { 0x025DU, 1U, ps_025d },
        { 0x0001U, 4U, ps_0001 },
    };
    for (uint32_t i = 0U; i < 4U; i++) {
        rc = apply_pskey_record(base4[i].key, base4[i].words, base4[i].nwords);
        if (rc != BT_OK) {
            return rc;
        }
    }

    if (test_case <= 2U) {
        /* 0: 0x212D intact, 1: flip trailer [n-1], 2: flip body [2] */
        const struct bt_pskey_entry *ent = find_pskey_entry(0x212DU);
        if (ent == NULL || ent->nwords < 3U || ent->nwords > 64U) {
            return BT_ERR_NO_HW;
        }
        if (test_case == 0U) {
            rc = apply_pskey_record(0x212DU, ent->words, ent->nwords);
        } else {
            for (uint16_t i = 0U; i < ent->nwords; i++) {
                s_ps_rb[i] = ent->words[i];
            }
            if (test_case == 1U) {
                s_ps_rb[ent->nwords - 1U] ^= 0x0001U;
            } else {
                s_ps_rb[2] ^= 0x0001U;
            }
            rc = apply_pskey_record(0x212DU, s_ps_rb, ent->nwords);
        }
    } else if (test_case == 3U) {
        /* 0x21F5: minimal enter/leave (no 0xE266) */
        static const uint16_t fn2[2] = { 0xFE0BU, 0xFE0FU };
        rc = apply_pskey_record(0x21F5U, fn2, 2U);
    } else if (test_case == 4U) {
        /* 0x21F5: minimal enter/leave/0xE266 */
        static const uint16_t fn3[3] = { 0xFE0BU, 0xFE0FU, 0xE266U };
        rc = apply_pskey_record(0x21F5U, fn3, 3U);
    } else if (test_case == 5U) {
        /* 0x21F5: stock 58 words with trailer [57] flipped (0xE266 -> 0xE267) */
        const struct bt_pskey_entry *ent = find_pskey_entry(0x21F5U);
        if (ent == NULL || ent->nwords == 0U || ent->nwords > 64U) {
            return BT_ERR_NO_HW;
        }
        for (uint16_t i = 0U; i < ent->nwords; i++) {
            s_ps_rb[i] = ent->words[i];
        }
        s_ps_rb[ent->nwords - 1U] ^= 0x0001U;
        rc = apply_pskey_record(0x21F5U, s_ps_rb, ent->nwords);
    } else if (test_case == 6U) {
        /* 0x21F5: XAP2+ enter; bra -1 (hang test); leave; 0xE266 */
        static const uint16_t fn_loop[4] = { 0xFE0BU, 0xFFE0U, 0xFE0FU, 0xE266U };
        rc = apply_pskey_record(0x21F5U, fn_loop, 4U);
    } else {
        /* 0x21F5: minimal enter/leave/rts (0x00E2) */
        static const uint16_t fn_rts[3] = { 0xFE0BU, 0xFE0FU, 0x00E2U };
        rc = apply_pskey_record(0x21F5U, fn_rts, 3U);
    }
    if (rc != BT_OK) {
        return rc;
    }

    uint16_t stat = 0U;
    (void)bccmd_xfer(BT_BCCMD_GETREQ, BT_BCCMD_VAR_NO_VAR,
                     NULL, 0U, NULL, 0U, NULL, &stat, 500U);
    rc = bt_bccmd_warm_reset();
    if (rc != BT_OK) {
        return rc;
    }
    s_bt.warm_reset_done = 1U;
    platform_mdelay(250U);
    s_bt.last_raw_len = 0U;
    return bt_bcsp_sync(20U);
}

int bt_probe(struct bt_probe_result *res, uint32_t prtc_extra) {
    if (res == NULL) {
        return BT_ERR_INVAL;
    }
    mem_zero(res, (uint32_t)sizeof(*res));

    bt_usif3_dump_regs(&res->regs_before);

    /* Enable MAX8985 GPO2, CLKOUT0 32 kHz, FSYS1 26 MHz, PCL[70], and pulse BT_RST PCL[68]. */
    if (bt_hw_power_on() == BT_OK) {
        res->powered = 1U;
    }

    bt_usif3_set_pinmux(1, BT_PCL49_M0_TX, BT_PCL50_M0_CTS);

    uint32_t prtc_use = (prtc_extra != 0U) ? prtc_extra : BT_PRTC_CODE_8E1;

    /* 1) Try stock CODE 26 MHz 115200 8E1 + BCSP Link Establishment. */
    uint32_t prtc_clean = (prtc_extra != 0U) ? prtc_extra : BT_PRTC_8E1;
    (void)prtc_use;
    s_bt.last_raw_len = 0U;
    int rc = bt_usif3_uart_init_stock(prtc_clean);
    bt_usif3_dump_regs(&res->regs_after);
    if (rc != BT_OK) {
        res->rc = rc;
        return rc;
    }
    res->uart_ok = 1U;
    res->baud_profile = (uint8_t)BT_BAUD_PROF_CODE_26M;

    bt_uart_flush_rx();
    if (bt_bcsp_sync(8U) == BT_OK) {
        res->bcsp_sync_ok = 1U;
        res->rc = BT_OK;
        res->bcsp_raw_len = s_bt.last_raw_len;
        if (res->bcsp_raw_len > 0U) {
            mem_copy(res->bcsp_raw, s_bt.last_raw, res->bcsp_raw_len);
        }
        return BT_OK;
    }
    save_prof_rx(0U);

    /* 2) Try Boot ROM BGR /4 (BGR=0x00CC0097, FDIV=0x17) + BCSP Link Establishment. */
    uint32_t rom_prtc = prtc_clean & 0xFFFFU;
    s_bt.last_raw_len = 0U;
    if (bt_usif3_uart_init(BT_UART_BGR_115200, BT_UART_ROM_FDIV_115200_26M, rom_prtc) == BT_OK) {
        bt_usif3_dump_regs(&res->regs_after);
        res->baud_profile = (uint8_t)BT_BAUD_PROF_ROM_DIV4;
        bt_uart_flush_rx();
        if (bt_bcsp_sync(8U) == BT_OK) {
            res->bcsp_sync_ok = 1U;
            res->rc = BT_OK;
            res->bcsp_raw_len = s_bt.last_raw_len;
            if (res->bcsp_raw_len > 0U) {
                mem_copy(res->bcsp_raw, s_bt.last_raw, res->bcsp_raw_len);
            }
            return BT_OK;
        }
        save_prof_rx(1U);
    }

    /* 3) Try stock CODE 52 MHz 115200 8E1 (FDIV=0x33) + BCSP Link Establishment. */
    s_bt.last_raw_len = 0U;
    if (bt_usif3_uart_init_stock_52m(prtc_clean) == BT_OK) {
        bt_usif3_dump_regs(&res->regs_after);
        res->baud_profile = (uint8_t)BT_BAUD_PROF_CODE_52M;
        bt_uart_flush_rx();
        if (bt_bcsp_sync(8U) == BT_OK) {
            res->bcsp_sync_ok = 1U;
            res->rc = BT_OK;
            res->bcsp_raw_len = s_bt.last_raw_len;
            if (res->bcsp_raw_len > 0U) {
                mem_copy(res->bcsp_raw, s_bt.last_raw, res->bcsp_raw_len);
            }
            return BT_OK;
        }
        save_prof_rx(2U);
    }

    res->bcsp_raw_len = s_bt.last_raw_len;
    if (res->bcsp_raw_len > 0U) {
        mem_copy(res->bcsp_raw, s_bt.last_raw, res->bcsp_raw_len);
    }

    /* 4) Fallback: probe plain H4 HCI_Reset (01 03 0C 00). */
    bt_uart_flush_rx();
    if (bt_uart_write(s_h4_hci_reset, sizeof(s_h4_hci_reset)) == BT_OK) {
        res->h4_raw_len = bt_uart_read(res->h4_raw, BT_RAW_CAP, 100U);
        if (res->h4_raw_len >= 4U && res->h4_raw[0] == 0x04U && res->h4_raw[1] == 0x0EU) {
            res->h4_reset_ok = 1U;
            s_bt.proto = BT_PROTO_H4;
            res->rc = BT_OK;
            return BT_OK;
        }
    }

    res->rc = BT_ERR_TIMEOUT;
    return BT_ERR_TIMEOUT;
}
