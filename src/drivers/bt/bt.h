/*
 * bt.h - CSR8810A04 Bluetooth driver over USIF3 (0xE2100000).
 *
 * Verified facts:
 *   - USIF3 (0xE2100000) is live and clocked out of reset [A] (clc=0, id=0x1c0).
 *   - Chip is CSR8810A04-ICJA-RS (BT 3.0) on /siodev/tyCo/2 (USIF3) [B].
 *   - Initial baudrate is 115200 [B] (CODE sub_4007B224 / sub_4007AE4C).
 *   - Stock CODE uses CSR ABCSP (BCSP SLIP framing, 8E1) [B] (bCsrAbcspPumpTxMsgs).
 *   - Power shares MAX8985 (I2C 0x25) reg 0x0B bit 4|0 (0x11) with WiFi [B]
 *     (CODE sub_4007CC48 -> sub_4022F1FC(1, 1)).
 *   - Clocks & reset from CODE code_image1.bin sub_5E73DC / sub_5BBE54 [B]:
 *       SCU+0x10B4 (0xE49010B4): bits[1:0]=3 (CLKOUT0 32.768 kHz),
 *                                bit 6=1 (0x40 CLKOUT0 enable),
 *                                bit 24=1 (0x01000000 FSYS1 26 MHz BT clk enable).
 *       PCL[70] (0xE4800138, lid=16): 0x0030 (BT_CLK_32KHZ output).
 *       PCL[68] (0xE4800130, gpio=0xA1, lid=41, TRIG_IN): BT_RST active-LOW,
 *               0x0500 (LOW, 100 ms) -> 0x0700 (HIGH, 300 ms).
 *   - USIF3 pinmux from CODE sub_40235D9C + PCL table 0x6348C564 [B]:
 *       PCL[49] (0xE48000E4): lid=122 m0=0x2003 (TX), lid=123 m0=0x0030 (RX)
 *       PCL[50] (0xE48000E8): lid=126 m0=0x0030 (CTS), lid=127 m0=0x2003 (RTS)
 *   - USIF3 kernel clock from CODE sub_4020B6E4(26000000) [B]:
 *       SCU+0x10BC (0xE49010BC) bits[21:16] = 0x13 (26 MHz; reset default 0x0B = 52 MHz).
 *   - Stock CODE 115200 @ 26 MHz table 0x634735B8 (grp=0, v5=10, BRG_CFG bit0=0) [B]:
 *       BGR (+0x140) = 0x01510120 (INC=0x120, DEC=0x151),
 *       FDIV_CFG (+0x144) = 0x19 (25), +0x148 = 0x3A, +0x14C = 0.
 *   - Stock CODE parity from sub_4007AE4C + sub_402334B4 [B]:
 *       parity=2 (EVEN) -> PRTC_CFG (+0x114) = 0x00A00108 (8E1, bits[25:20]=10).
 *   - Live hardware verification of full bring-up is pending [C].
 */
#ifndef CATFISHOS_BT_H
#define CATFISHOS_BT_H

#include <stdint.h>

#define BT_OK               0
#define BT_ERR_INVAL      (-1)
#define BT_ERR_NO_HW      (-2)
#define BT_ERR_TIMEOUT    (-3)
#define BT_ERR_IO         (-4)
#define BT_ERR_PROTO      (-5)

/* USIF3 register offsets (same IP block as USIF0/USIF2, docs/BOOTROM_RE_NOTES.md) */
#define USIF3_OFF_CLC       0x000U
#define USIF3_OFF_CLC_CNT   0x004U
#define USIF3_OFF_CLC_STAT  0x008U
#define USIF3_OFF_SWCID     0x00CU
#define USIF3_OFF_FIFO_CFG  0x030U
#define USIF3_OFF_FIFO_CTRL 0x034U
#define USIF3_OFF_MRPS_CTRL 0x038U
#define USIF3_OFF_TPS_CTRL  0x040U
#define USIF3_OFF_FIFO_STAT 0x044U
#define USIF3_OFF_RIS       0x080U
#define USIF3_OFF_IMSC      0x084U
#define USIF3_OFF_ICR       0x098U
#define USIF3_OFF_MSS_CTRL  0x10CU
#define USIF3_OFF_MODE_CFG  0x110U
#define USIF3_OFF_PRTC_CFG  0x114U
#define USIF3_OFF_BRG_CFG   0x130U
#define USIF3_OFF_BGR       0x140U
#define USIF3_OFF_FDIV_CFG  0x144U
#define USIF3_OFF_TMO_CFG   0x148U
#define USIF3_OFF_TMO_14C   0x14CU
#define USIF3_OFF_TXD       0x40000U
#define USIF3_OFF_RXD       0x80000U

/* WO CLC control constants (matching live-verified wifi_hw.h / CODE sub_4023441C) */
#define USIF3_CLC_MOD_EN    0x00000204U
#define USIF3_CLC_RUN       0x00000205U
#define USIF3_CLC_CONFIG    0x00000206U
#define USIF3_CLC_STAT_RUN  (1U << 0)
#define USIF3_CLC_STAT_MODEN (1U << 1)

/* UART 1-byte FIFO alignment: TXFA=2, RXFA=2, TXFC/RXFC=0x88 (CODE sub_40233C08) */
#define USIF3_FIFO_CFG_UART_1B 0x00002288U

/* SCU / CGU clock registers for BT and USIF3 (CODE sub_5E73DC / sub_4020B6E4) */
#define BT_SCU_CLKOUT_REG       0xE49010B4U
#define BT_SCU_CLKOUT0_MUX_MASK 0x0000003BU /* bits[5:3] div | bits[1:0] mux */
#define BT_SCU_CLKOUT0_32K_EN   0x00000043U /* bits[1:0]=3 (32.768 kHz) | bit 6 (EN) */
#define BT_SCU_FSYS1_EN         0x01000000U /* bit 24: 32.768 kHz enable (CODE sub_40209C44(0x8000)); sub_40C213DC sets it alongside CLKOUT0; FSYS1 26 MHz is gated by PCL[72] FSYS_EN/BT_REQ_CLK and RFIC 3-wire GSMTU */

#define BT_SCU_PWR_REG          0xE4900804U /* CODE sub_4007CC48 -> sub_40155CD4(1) -> sub_4127D188(1) -> sub_402073BC(0, 0x1C80) */
#define BT_SCU_PWR_MASK         0x00001FFFU /* bits[12:0] managed by stock sub_402072C8 */
#define BT_SCU_PWR_ON           0x00001C80U /* 7296: shared Wi-Fi/BT rail enable */
#define BT_SCU_PWR_OFF          0x00000C80U /* 3200 */

#define BT_SCU_USIF3_CLK_REG    0xE49010BCU
#define BT_SCU_USIF3_CLK_MASK   0x003F0000U
#define BT_SCU_USIF3_CLK_26M    0x00130000U /* mux=3, div=2 -> 26 MHz */

/* PCL slots for USIF3 and BT control (0xE4800020 + 4 * idx) */
#define BT_PCL_USIF3_49     0xE48000E4U
#define BT_PCL_USIF3_50     0xE48000E8U
#define BT_PCL_BT_RST       0xE4800130U /* PCL[68]: gpio 0xA1, lid=41, TRIG_IN */
#define BT_PCL_BT_CLK       0xE4800138U /* PCL[70]: lid=16, BT_CLK_32KHZ */
#define BT_PCL_FSYS_EN      0xE4800140U /* PCL[72]: lid=0x25 FSYS_EN / BT_REQ_CLK */
#define BT_PCL_FSYS_EN_VAL  0x00004001U /* PCL[72] m0=0x4001 (CODE sub_401F6E68 -> sub_401ECEB8(72, 0x4001)) */
#define BT_PCL_RANGE_START  0xE4800020U
#define BT_PCL_RANGE_END    0xE4800148U /* PCL idx 0x4A max valid; >=0x4B aborts */

#define BT_PCL49_M0_TX      0x00002003U
#define BT_PCL50_M0_CTS     0x00000030U
#define BT_PCL_RST_LOW      0x00000500U
#define BT_PCL_RST_HIGH     0x00000700U
#define BT_PCL_CLK_EN       0x00000030U
#define BT_PCL_GPIO_DEFAULT 0x0000C100U

/* MAX8985 (I2C_BUS_PMU, 0x25) reg 0x0B: shared GPO2 rail with WiFi */
#define BT_PMU_I2C_ADDR     0x25U
#define BT_PMU_REG_GPO      0x0BU
#define BT_PMU_GPO_EN_MASK  0x11U /* bit 4 (master) | bit 0 (GPO2) */

/* USIF3 PRTC_CFG parity/frame extras (CODE sub_402334B4) */
#define BT_PRTC_8N1         0x00000000U
#define BT_PRTC_8E1         0x00000100U /* bit 8=PARITY_EN, bit 9=0 (EVEN) */
#define BT_PRTC_8O1         0x00000300U /* bit 8=PARITY_EN, bit 9=1 (ODD) */
#define BT_PRTC_CODE_8E1    0x00A00100U /* bits[25:20]=10, PARITY_EN=1, EVEN */

/* Stock CODE 115200 / 1843200 @ 26 MHz UART divisors (table 0x634735B8, grp=0) */
#define BT_UART_CODE_BGR_115200      0x01510120U /* INC=0x120, DEC=0x151 */
#define BT_UART_CODE_FDIV_115200     0x00000019U /* 25 */
#define BT_UART_CODE_TMO_115200      0x0000003AU
#define BT_UART_CODE_FDIV_52M_115200 0x00000033U /* 51 (BC+1=52, 1/2 of 0x19) */
#define BT_UART_CODE_TMO_52M_115200  0x0000001DU
#define BT_UART_CODE_BGR_1843200     0x04FA01F8U /* v5=14 (0x40273788): INC=0x1F8, DEC=0x4FA */
#define BT_UART_CODE_FDIV_1843200    0x00000000U /* BC+1=1 */
#define BT_UART_CODE_TMO_1843200     0x0000033CU

/* Boot ROM 115200 UART divisor constants (docs/BOOTROM_RE_NOTES.md) */
#define BT_UART_BGR_115200          0x00000097U
#define BT_UART_FDIV_DECINC         0x00CC0000U
#define BT_UART_FDIV_115200         0x00000005U
#define BT_UART_ROM_FDIV_115200_26M 0x00000017U /* 23 (BC+1=24 = 4*6, 1/4 of FDIV=5) */

/* CSR BCSP channels & link-establishment payloads */
#define BT_BCSP_CH_ACK      0U
#define BT_BCSP_CH_LE       1U
#define BT_BCSP_CH_BCCMD    2U
#define BT_BCSP_CH_HQ       3U
#define BT_BCSP_CH_HCI_CMD  5U
#define BT_BCSP_CH_HCI_EVT  5U
#define BT_BCSP_CH_ACL      6U
#define BT_BCSP_CH_SCO      7U

/* CSR BCCMD message types, varids & PS store (stock CODE sub_4007AA10 / sub_4141D10C) */
#define BT_BCCMD_GETREQ          0x0000U
#define BT_BCCMD_GETRESP         0x0001U
#define BT_BCCMD_SETREQ          0x0002U
#define BT_BCCMD_VAR_BUILDID        0x2819U
#define BT_BCCMD_VAR_CHIPVER        0x281AU
#define BT_BCCMD_VAR_CHIPREV        0x281BU
#define BT_BCCMD_VAR_INTERFACE_VER  0x2825U
#define BT_BCCMD_VAR_PIO_PROTECT    0x2828U
#define BT_BCCMD_VAR_RAND           0x282AU
#define BT_BCCMD_VAR_BUILD_NAME     0x282CU
#define BT_BCCMD_VAR_ANA_FTRIM      0x2837U
#define BT_BCCMD_VAR_BUILDID_LOADER 0x2838U
#define BT_BCCMD_VAR_CLOCK          0x2C00U
#define BT_BCCMD_VAR_WARM_RESET     0x4002U
#define BT_BCCMD_VAR_RADIOTEST      0x5004U
#define BT_BCCMD_VAR_NO_VAR         0x6000U
#define BT_BCCMD_VAR_PANIC_ARG      0x6805U
#define BT_BCCMD_VAR_FAULT_ARG      0x6806U
#define BT_BCCMD_VAR_PIO_DIR        0x681EU
#define BT_BCCMD_VAR_PIO            0x681FU
#define BT_BCCMD_VAR_PS             0x7003U
#define BT_BCCMD_VAR_PS_NEXT        0x7005U
#define BT_PSSTORE_RAM             0x0008U

#define BT_SLIP_END         0xC0U
#define BT_SLIP_ESC         0xDBU
#define BT_SLIP_ESC_END     0xDCU
#define BT_SLIP_ESC_ESC     0xDDU

#define BT_RAW_CAP          32U
#define BT_SCAN_MAX_DEVS    16U
#define BT_NAME_MAX         32U

enum bt_proto_mode {
    BT_PROTO_NONE = 0,
    BT_PROTO_BCSP = 1,
    BT_PROTO_H4   = 2
};

enum bt_baud_profile {
    BT_BAUD_PROF_CODE_26M   = 0,
    BT_BAUD_PROF_ROM_DIV4   = 1,
    BT_BAUD_PROF_CODE_52M   = 2,
    BT_BAUD_PROF_CODE_1843K = 3
};

#define BT_BOOT_MODE_STOCK_COMMON_RF12  0U
#define BT_BOOT_MODE_STOCK_NO_21F5      1U
#define BT_BOOT_MODE_STOCK_ALL32        2U
#define BT_BOOT_MODE_STOCK_ALL33_1843K  3U
#define BT_BOOT_MODE_STOCK_NO21F5_1843K 4U
#define BT_BOOT_MODE_NOSLEEP_NO_21F5    5U
#define BT_BOOT_MODE_NOSLEEP_ALL32      6U
#define BT_BOOT_MODE_MIN_21F5           7U
#define BT_BOOT_MODE_FTRIM_DEF_21F5     8U
#define BT_BOOT_MODE_MIN_NOPATCH        9U
#define BT_BOOT_MODE_NOSLEEP_KEEP_FTRIM 10U
#define BT_BOOT_MODE_STOCK_KEEP_FTRIM   11U

struct bt_usif3_regs {
    uint32_t clc;
    uint32_t clc_cnt;
    uint32_t clc_stat;
    uint32_t swcid;
    uint32_t fifo_cfg;
    uint32_t fifo_stat;
    uint32_t ris;
    uint32_t mss_ctrl;
    uint32_t mode_cfg;
    uint32_t prtc_cfg;
    uint32_t brg_cfg;
    uint32_t bgr;
    uint32_t fdiv_cfg;
    uint32_t tmo_cfg;
    uint32_t scu_804;
    uint32_t scu_10b4;
    uint32_t scu_10bc;
    uint32_t pcl49;
    uint32_t pcl50;
    uint32_t pcl68;
    uint32_t pcl70;
    uint32_t pcl72;
    uint8_t  pmu_gpo;
    uint8_t  pmu_ok;
};

struct bt_bcsp_pkt {
    uint8_t  seq;
    uint8_t  ack;
    uint8_t  crc;
    uint8_t  rel;
    uint8_t  ch;
    uint16_t len;
    uint8_t  data[260]; /* holds 257 B HCI_EVT_EXT_INQUIRY_RESULT */
};

struct bt_scan_dev {
    uint8_t  bd_addr[6];
    uint8_t  cod[3];
    int8_t   rssi;
    uint8_t  has_rssi;
    uint8_t  page_scan_rep;
    uint16_t clock_offset;
    char     name[BT_NAME_MAX];
};

struct bt_state {
    uint8_t  uart_ready;
    uint8_t  powered;
    uint8_t  ready;
    uint8_t  discoverable;
    uint8_t  baud_profile;   /* enum bt_baud_profile */
    uint8_t  bcsp_synced;
    uint8_t  proto;          /* enum bt_proto_mode */
    uint8_t  tx_seq;
    uint8_t  rx_ack;
    uint8_t  rx_expected_seq;
    uint8_t  bd_addr[6];
    uint8_t  bd_addr_valid;
    uint8_t  hci_ver;
    uint16_t hci_rev;
    uint16_t mfg_id;
    uint8_t  ver_valid;
    uint32_t tx_bytes;
    uint32_t rx_bytes;
    uint32_t bcsp_tx_pkts;
    uint32_t bcsp_rx_pkts;
    uint32_t bcsp_bad_hdr;
    uint8_t  last_bad_reason;
    uint16_t last_bad_len;
    uint8_t  last_bad_raw[24];
    uint32_t last_raw_len;
    uint8_t  last_raw[BT_RAW_CAP];
    uint8_t  prof_rx_len[3];
    uint8_t  prof_rx[3][16];
    uint8_t  last_pkt_ch;
    uint8_t  last_pkt_rel;
    uint8_t  last_pkt_seq;
    uint8_t  last_pkt_ack;
    uint16_t last_pkt_len;
    uint8_t  last_pkt_data[16];
    uint16_t bccmd_build_id;
    uint16_t bccmd_ps_ok;
    uint16_t bccmd_ps_fail;
    uint16_t bccmd_fail_key;
    uint16_t bccmd_fail_stat;
    uint8_t  warm_reset_done;
    uint8_t  wrst_acked;
    uint16_t ps_01ea_def[2];
    uint16_t ps_01bf_def;
    uint16_t ps_01fe_rb;
    int8_t   ps_21f5_rb_rc;
    uint8_t  ps_21f5_rb_n;
    uint8_t  ps_21f5_rb_mis;
    uint16_t last_hci_opcode;
    uint8_t  last_hci_status;
    uint8_t  unexp_count;
    uint8_t  unexp_ch[4];
    uint8_t  unexp_len[4];
    uint8_t  unexp_data[4][8];
};

struct bt_probe_result {
    int      rc;
    uint8_t  powered;
    uint8_t  uart_ok;
    uint8_t  bcsp_sync_ok;
    uint8_t  h4_reset_ok;
    uint8_t  baud_profile;
    uint32_t bcsp_raw_len;
    uint8_t  bcsp_raw[BT_RAW_CAP];
    uint32_t h4_raw_len;
    uint8_t  h4_raw[BT_RAW_CAP];
    struct bt_usif3_regs regs_before;
    struct bt_usif3_regs regs_after;
};

struct bt_soc_regs {
    uint32_t scu_800[3];   /* 0xE4900800..0xE4900808 */
    uint32_t scu_10a0[12]; /* 0xE49010A0..0xE49010CC */
    uint32_t scu_20a8[4];  /* 0xE49020A8, AC, B0, B4 */
    uint32_t pmu_afe[2];   /* 0xE4A00220, 0xE4A00224 */
    uint32_t pcl[8];       /* PCL[67..74]: 0xE480012C..0xE4800148 */
};

/* Register snapshot & control */
void bt_usif3_dump_regs(struct bt_usif3_regs *out);
void bt_dump_soc_regs(struct bt_soc_regs *out);
uint32_t bt_sample_clk32k_pin(uint32_t samples, uint32_t *or_out, uint32_t *and_out);
int  bt_pmu_read_regs(uint8_t start_reg, uint8_t *out, uint32_t len);
void bt_get_state(struct bt_state *out);
int  bt_power_en(int on);
int  bt_hw_power_on(void);
int  bt_hw_power_off(void);
void bt_usif3_set_pinmux(int on, uint32_t pcl49_val, uint32_t pcl50_val);
int  bt_pcl_pulse(uint32_t pcl_addr, uint32_t low_val, uint32_t hi_val);

/* UART transport (polling) */
int  bt_usif3_uart_init(uint32_t bgr, uint32_t fdiv_inc, uint32_t prtc_extra);
int  bt_usif3_uart_init_stock(uint32_t prtc_extra);
int  bt_usif3_uart_init_stock_52m(uint32_t prtc_extra);
int  bt_usif3_uart_init_stock_1843200(uint32_t prtc_extra);
int  bt_uart_write(const uint8_t *buf, uint32_t len);
uint32_t bt_uart_read(uint8_t *buf, uint32_t cap, uint32_t timeout_ms);
void bt_uart_flush_rx(void);

/* BCSP framing helpers (unit-testable on host) */
uint8_t bt_bcsp_hdr_csum(uint8_t b0, uint8_t b1, uint8_t b2);
uint16_t bt_bcsp_crc16(const uint8_t *data, uint32_t len);
uint32_t bt_bcsp_encode_frame(uint8_t seq, uint8_t ack, uint8_t rel, uint8_t ch,
                              const uint8_t *payload, uint16_t len,
                              uint8_t *out, uint32_t out_cap);
int bt_bcsp_decode_frame(const uint8_t *slip_buf, uint32_t slip_len,
                         struct bt_bcsp_pkt *out);

/* High-level bring-up & HCI operations */
int bt_bcsp_sync(uint32_t max_tries);
int bt_bcsp_hci_cmd(uint16_t opcode, const uint8_t *params, uint8_t plen,
                    uint8_t *evt_out, uint32_t evt_cap, uint32_t *evt_len_out,
                    uint32_t timeout_ms);
int bt_hci_bringup_info(void);
int bt_hci_inquiry_cancel(uint8_t *hci_status_out);
int bt_up(void);
int bt_off(void);
int bt_set_discoverable(int on);
int bt_set_local_name(const char *name);
int bt_scan(uint8_t duration_1280ms, struct bt_scan_dev *out_devs,
            uint32_t max_devs, uint32_t *out_count);
int bt_get_scan_results(struct bt_scan_dev *out_devs, uint32_t max_devs,
                        uint32_t *out_count);
int bt_bccmd_get_pskey(uint16_t pskey, uint16_t *words_out,
                       uint16_t max_words, uint16_t *words_len_out);
int bt_bccmd_get_u16(uint16_t varid, uint16_t *val_out);
int bt_bccmd_set_u16(uint16_t varid, uint16_t val);
int bt_bccmd_get_u32(uint16_t varid, uint32_t *val_out);
int bt_bccmd_get_raw(uint16_t varid, uint16_t *stat_out, uint16_t *words_out,
                     uint16_t max_words, uint16_t *nwords_out);
int bt_bcsp_ch_probe(uint8_t ch, const uint8_t *payload, uint16_t plen,
                     uint8_t *rx_ch_out, uint8_t *rx_out, uint32_t rx_cap,
                     uint32_t *rx_len_out, uint32_t timeout_ms);
void bt_drain_unsolicited(uint32_t wait_ms);
int bt_bccmd_ps_next(uint16_t prev_key, uint16_t store, uint16_t *next_key_out);
int bt_bccmd_get_build_id(uint16_t *build_id_out);
uint32_t bt_get_hq_pkt(uint8_t *out, uint32_t cap, uint16_t *full_len_out);
int bt_bccmd_set_pskey(uint16_t pskey, uint16_t store,
                       const uint16_t *words, uint16_t nwords);
int bt_bccmd_warm_reset(void);
int bt_bccmd_radiotest(uint16_t test_id, uint16_t p1, uint16_t p2, uint16_t p3,
                       uint16_t *stat_out);
int bt_patch_probe(uint32_t test_case);
int bt_csr8810_bootstrap_mode(uint32_t mode);
int bt_csr8810_bootstrap(void);
int bt_finish_hci_setup(void);
int bt_probe(struct bt_probe_result *res, uint32_t prtc_extra);

#endif /* CATFISHOS_BT_H */
