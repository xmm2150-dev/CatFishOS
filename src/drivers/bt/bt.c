/*
 * bt.c - CSR8810A04 power, clock, pinmux, and USIF3 UART transport.
 *
 * Stock-verified power/clock/reset sequencing (CODE sub_5E73DC /
 * sub_5BBE54 / sub_4007CC48) and 26 MHz USIF3 UART 8E1.
 */
#include "bt_priv.h"

struct bt_state bt_priv_st;
uint8_t bt_priv_tx_frame[560];
uint8_t bt_priv_rx_slip[560];
uint8_t bt_priv_dec_raw[4 + 260 + 2];
struct bt_bcsp_pkt bt_priv_rx_pkt;
uint8_t bt_priv_hci_cmd_buf[255];
uint8_t bt_priv_bccmd_buf[200];
uint8_t bt_priv_ps_pl[6 + 80 * 2];
uint16_t bt_priv_ps_rb[64];
uint8_t bt_priv_hq_pkt[164];
uint8_t bt_priv_hq_resp[164];
uint16_t bt_priv_hq_pkt_len;
uint16_t bt_priv_hq_pkt_full_len;
struct bt_scan_dev bt_priv_scan_devs[BT_SCAN_MAX_DEVS];
uint32_t bt_priv_scan_count;
uint16_t bt_priv_bccmd_seq;
static uint8_t  s_rx_q[4];
static uint8_t  s_rx_q_pos;
static uint8_t  s_rx_q_len;
static uint8_t  s_rx_ring[1024];
static uint16_t s_rx_head;
static uint16_t s_rx_tail;
int      bt_priv_slip_in_frame;
uint32_t bt_priv_slip_len;

const uint8_t bt_priv_bcsp_sync[4]      = { 0xDAU, 0xDCU, 0xEDU, 0xEDU };
const uint8_t bt_priv_bcsp_sync_resp[4] = { 0xACU, 0xAFU, 0xEFU, 0xEEU };
const uint8_t bt_priv_bcsp_conf[4]      = { 0xADU, 0xEFU, 0xACU, 0xEDU };
const uint8_t bt_priv_bcsp_conf_resp[4] = { 0xDEU, 0xADU, 0xD0U, 0xD0U };

const uint8_t bt_priv_h4_hci_reset[4]   = { 0x01U, 0x03U, 0x0CU, 0x00U };

int bt_priv_mem_eq_n(const uint8_t *a, const uint8_t *b, uint32_t n) {
    for (uint32_t i = 0U; i < n; i++) {
        if (a[i] != b[i]) {
            return 0;
        }
    }
    return 1;
}

int bt_priv_mem_eq4(const uint8_t *a, const uint8_t *b) {
    return bt_priv_mem_eq_n(a, b, 4U);
}

void bt_priv_mem_zero(void *dst, uint32_t n) {
    uint8_t *p = (uint8_t *)dst;
    for (uint32_t i = 0U; i < n; i++) {
        p[i] = 0U;
    }
}

void bt_priv_mem_copy(uint8_t *dst, const uint8_t *src, uint32_t n) {
    for (uint32_t i = 0U; i < n; i++) {
        dst[i] = src[i];
    }
}

uint32_t bt_priv_str_len_max(const char *s, uint32_t max_len) {
    uint32_t n = 0U;
    if (s == NULL) {
        return 0U;
    }
    while (n < max_len && s[n] != '\0') {
        n++;
    }
    return n;
}

void bt_priv_copy_clean_name(char *dst, uint32_t cap, const uint8_t *src, uint32_t len) {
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
    bt_priv_mem_zero(out, (uint32_t)sizeof(*out));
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
        *out = bt_priv_st;
    }
}

int bt_power_en(int on) {
    if (board_power_has_gpo_handler()) {
        if (board_gpo_set(BOARD_GPO_RAIL_MASTER | BOARD_GPO_RAIL_GPO2,
                          BOARD_GPO_USER_BT, on ? 1 : 0) != 0) {
            return BT_ERR_IO;
        }
    } else {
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
    }
    bt_priv_st.powered = on ? 1U : 0U;
    if (!on) {
        bt_priv_st.ready = 0U;
        bt_priv_st.discoverable = 0U;
        bt_priv_st.bcsp_synced = 0U;
        bt_priv_st.proto = BT_PROTO_NONE;
    }
    platform_mdelay(20U);
    return BT_OK;
}

int bt_hw_power_on(void) {
    /* 0) Stock DoUIBTStart (0x4007CC48 -> sub_40155CD4(1) -> sub_4127D188(1)
     *    -> sub_401F3D88(9,1,1) -> sub_402073BC(0, 0x1C80)) enables shared
     *    Wi-Fi/BT rail via SCU+0x804 bits[12:0] before MAX8985 GPO2. */
    uint32_t pwr = rd32(BT_SCU_PWR_REG);
    pwr = (pwr & ~BT_SCU_PWR_MASK) | BT_SCU_PWR_ON;
    wr32(BT_SCU_PWR_REG, pwr);
    mmio_barrier();

    /* 1) Enable shared MAX8985 GPO2 rail (CODE sub_4007CC48 -> sub_4022F1FC(1, 1)). */
    int rc = bt_power_en(1);
    if (rc != BT_OK) {
        return rc;
    }

    /* 2) Enable CLKOUT0 (32.768 kHz, div=0) and bit 24 (0x8000 enable) in
     *    SCU+0x10B4 per CODE sub_40C213DC / sub_4018C0D8 / sub_40209C44. */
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

    bt_priv_st.powered = 1U;
    bt_priv_st.ready = 0U;
    bt_priv_st.discoverable = 0U;
    bt_priv_st.bcsp_synced = 0U;
    bt_priv_st.proto = BT_PROTO_NONE;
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

    if (board_power_has_gpo_handler()) {
        (void)board_gpo_set(BOARD_GPO_RAIL_MASTER | BOARD_GPO_RAIL_GPO2,
                            BOARD_GPO_USER_BT, 0);
    }

    bt_priv_st.powered = 0U;
    bt_priv_st.ready = 0U;
    bt_priv_st.discoverable = 0U;
    bt_priv_st.bcsp_synced = 0U;
    bt_priv_st.uart_ready = 0U;
    bt_priv_st.proto = BT_PROTO_NONE;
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

    /* Disable interrupts and enter CONFIG mode (shared USIF CLC helper). */
    if (usif_enter_config(USIF3_BASE, BT_SPIN_LIMIT) != 0) {
        return BT_ERR_TIMEOUT;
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
    if (usif_enter_run(USIF3_BASE, BT_SPIN_LIMIT) != 0) {
        return BT_ERR_TIMEOUT;
    }

    wr32(USIF3_BASE + USIF3_OFF_FIFO_CTRL, 0xC0U);
    wr32(USIF3_BASE + USIF3_OFF_MRPS_CTRL, 0x3FFFU);
    mmio_barrier();

    s_rx_q_pos = 0U;
    s_rx_q_len = 0U;
    s_rx_head = 0U;
    s_rx_tail = 0U;
    bt_priv_slip_in_frame = 0;
    bt_priv_slip_len = 0U;
    bt_priv_st.uart_ready = 1U;
    bt_priv_st.baud_profile = profile;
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

int bt_priv_usif3_rx_getc(uint8_t *out) {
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
    bt_priv_slip_in_frame = 0;
    bt_priv_slip_len = 0U;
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
        if (chunk > sizeof(bt_priv_tx_frame)) {
            chunk = sizeof(bt_priv_tx_frame);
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
            bt_priv_st.tx_bytes++;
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
        if (bt_priv_usif3_rx_getc(&b)) {
            buf[got++] = b;
            bt_priv_st.rx_bytes++;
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
