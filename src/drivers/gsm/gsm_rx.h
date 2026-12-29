/*
 * gsm_rx.h - Clean-room RX-only GSM/GSMTU driver for PMB8815 / XMM2150.
 *
 * Covers the receive-side hardware blocks documented from stock firmware:
 *   - GSM Timing Unit & RF sequencer (0xE3200000)
 *   - TeakLite DSP modem mailbox Slots 0/1 (0xE330100A / SCU+0x30)
 *
 * Strictly RX-only: no TX event slots, no PA ramping, and no uplink bursts.
 */
#ifndef CATFISHOS_GSM_RX_H
#define CATFISHOS_GSM_RX_H

#include <stdint.h>

#define GSM_RX_OK           0
#define GSM_RX_ERR_INVAL   (-1)
#define GSM_RX_ERR_STATE   (-2)
#define GSM_RX_ERR_NO_HW   (-3)
#define GSM_RX_ERR_TIMEOUT (-4)

/* Base addresses */
#define GSMTU_BASE          0xE3200000U
#define GSMTU_MOD_ID_EXPECT 0x00000400U
#define GSMTU_FRAME_PERIOD  9999U       /* 10000 half-bits = 4.615 ms TDMA */

/* Control / timing / IRQ registers (offsets from GSMTU_BASE) */
#define GSMTU_CLC           0x0000U
#define GSMTU_ID            0x0008U
#define GSMTU_CTRL_10       0x0010U     /* 0xF00F in stock init */
#define GSMTU_RF_CMD        0x0014U     /* 0x0001907C strobe; bit 16 busy */
#define GSMTU_RF_DATA       0x0018U     /* Indirect RF sequencer write port */
#define GSMTU_PER_STAT      0x001CU     /* Bit 16 busy before PERIOD write */
#define GSMTU_PERIOD        0x0020U     /* 9999 (0x270F) */
#define GSMTU_REG_24        0x0024U     /* 0x7FFF in stock init */
#define GSMTU_REG_28        0x0028U
#define GSMTU_QB_CNT        0x0034U     /* Live counter, mask 0x7FFF */
#define GSMTU_EVT_LEN       0x003CU     /* 510 words (170 triples x 3) */
#define GSMTU_IRQ_CTL_40    0x0040U
#define GSMTU_REG_44        0x0044U     /* 0x00100001 in stock init */
#define GSMTU_IRQ_MASK      0x005CU     /* 0 masked, 3 enabled */
#define GSMTU_REG_68        0x0068U     /* 1 in stock init */
#define GSMTU_REG_6C        0x006CU     /* 4 in stock init */
#define GSMTU_REG_70        0x0070U     /* 0x00020003 in stock init */
#define GSMTU_TS_CAP        0x0074U
#define GSMTU_IRQ_STAT      0x00E0U
#define GSMTU_IRQ_CLR       0x00E4U
#define GSMTU_IRQ_SEL       0x00F0U

/* Event RAM slots (offsets from GSMTU_BASE, 20 x 12 B from +0x0C0C) */
#define GSMTU_EVT_BASE      0x0C0CU
#define GSMTU_EVT_NOP       0x0000047CU /* 1148 disables event slot */
#define GSMTU_EVT_RX_BAND0  0x0C10U     /* (arfcn&0x3FF)|band|0x2000, 0 */
#define GSMTU_EVT_RX_GAIN   0x0C70U     /* gain_val, 0x200 */
#define GSMTU_EVT_AFC       0x0D38U     /* 0x47C, afc<<4, (afc>>12)|flags|0x300 */
#define GSMTU_EVT_RX_BAND1  0x0D48U     /* (arfcn&0x3FF)|(band&~0x6000)|0x4000, 0 */
#define GSMTU_EVT_DEF_DC8   0x0DC8U     /* {0x47C, 0x8400, 0x1800} */
#define GSMTU_EVT_DEF_DD4   0x0DD4U     /* {0x47C, 0x8400, 0x1900} */
#define GSMTU_EVT_DEF_DE0   0x0DE0U     /* {0x47C, 0x8400, 0x1800} */
#define GSMTU_EVT_PLL_HI    0x0E68U     /* {(frac>>15)|(q<<8)|1, 0x1800} */
#define GSMTU_EVT_PLL_LO    0x0E74U     /* {frac&0xFFFF, 0x1900} */

#define GSMTU_RF_CMD_MODE   0x0001907CU
#define GSMTU_RF_BUSY_BIT   0x00010000U
#define GSMTU_RF_IND_ADDR   0x1C000000U
#define GSMTU_RF_IND_DATA   0x1D000000U

/* Hardware event queue RAM (sub_405AE460: 0xE3201800 + 4 * idx). */
#define GSMTU_EVT_QUEUE_OFF 0x1800U
#define GSMTU_EVT_WORDS     510U        /* 170 triples (sub_405AE608) */
#define GSMTU_RX_ON_IDX     48U         /* Triple 16 (0x6023335C = 0xE32018C0) */
#define GSMTU_RX_OFF_IDX    69U         /* Triple 23 (0xE3201914) */
#define GSMTU_EVT_SENTINEL  0x7E00U     /* Disabled slot opcode (32256) */
#define GSMTU_SLOT0_MASK    0x00000008U /* +0x44 trigger bit (0x63469EBC[0]) */
#define GSMTU_RX_WIN_LEN_QB 500U        /* Stock power-scan burst width */

/* Shared TeakLite DSP modem mailbox (Slots 0/1; audio uses Slot 2) */
#define GSM_DSP_BASE        0xE3300000U
#define GSM_DSP_D2A_STAT    (GSM_DSP_BASE + 0x0018U)
#define GSM_DSP_BOOT_SIG    (GSM_DSP_BASE + 0x1000U) /* 0x0D02 when ready */
#define GSM_DSP_SLOT0_BASE  (GSM_DSP_BASE + 0x100AU)
#define GSM_DSP_SLOT1_BASE  (GSM_DSP_BASE + 0x1042U)
#define GSM_DSP_SCU_TRIG    0xE4900030U
#define GSM_DSP_SLOT_MAX_ARGS 26U

/* Bands matching stock sub_405B7EF0() */
enum gsm_band {
    GSM_BAND_900     = 0,  /* P-GSM 0..124, E-GSM 975..1023 */
    GSM_BAND_DCS1800 = 1,  /* 512..885 */
    GSM_BAND_PCS1900 = 2,  /* 0x8200 + 0..373 (33280..33653) */
    GSM_BAND_850     = 3,  /* 128..251 */
    GSM_BAND_INVALID = 81
};

/* Modem DSP command IDs observed in dsp_modem.c (RX/control subset) */
#define GSM_DSP_CMD_MODE     1U
#define GSM_DSP_CMD_KEY      6U
#define GSM_DSP_CMD_RX_CFG   7U
#define GSM_DSP_CMD_DATA_8   8U
#define GSM_DSP_CMD_BURST_9  9U
#define GSM_DSP_CMD_CMD_10  10U
#define GSM_DSP_CMD_STATE   11U
#define GSM_DSP_CMD_CMD_12  12U
#define GSM_DSP_CMD_CMD_13  13U
#define GSM_DSP_CMD_CMD_18  18U
#define GSM_DSP_CMD_CMD_19  19U
#define GSM_DSP_CMD_CMD_84  84U

struct gsm_rf_pair {
    uint16_t addr;
    uint32_t val;
};

struct gsm_rf_tables {
    const uint32_t           *init_compact;
    uint32_t                  init_compact_len;
    const struct gsm_rf_pair *init_c;
    uint32_t                  init_c_len;
    const uint16_t           *rx_gain_lut;
    uint32_t                  rx_gain_len;
    const uint16_t           *rx_on_evt;
    uint32_t                  rx_on_evt_len;
    const uint16_t           *rx_off_evt;
    uint32_t                  rx_off_evt_len;
    const uint32_t           *init_d08;
    uint32_t                  init_d08_len;
    const uint32_t           *init_e04;
    uint32_t                  init_e04_len;
};

struct gsm_pll_cfg {
    uint32_t band;
    uint32_t freq_100khz; /* Downlink carrier frequency in 100 kHz units */
    uint32_t f_unit;      /* Stock synth unit passed to divmod(f_unit, 65) */
    uint16_t int_part;    /* q = f_unit / 65 */
    uint32_t frac_23;     /* 23-bit fractional word (0..0x7FFFFF) */
    uint32_t reg_e68;     /* (frac>>15) | (q<<8) | 1 */
    uint32_t reg_e74;     /* frac & 0xFFFF */
    uint32_t reg_c10;     /* (arfcn&0x3FF) | band_bits | 0x2000 */
    uint32_t reg_d48;     /* (arfcn&0x3FF) | (band_bits&~0x6000) | 0x4000 */
};

struct gsm_rx_state {
    uint8_t  probed;
    uint8_t  initialized;
    uint8_t  has_tables;
    uint8_t  band;
    uint16_t mod_id;
    uint16_t arfcn;
    uint16_t gain_idx;
    uint16_t gain_reg;
    uint16_t afc_dac;
    uint16_t dsp_boot_sig;
    uint32_t clc;
    uint32_t period;
    uint32_t qb_cnt;
    uint32_t irq_stat;
    uint32_t dsp_d2a;
    uint32_t rf_writes;
    uint32_t rf_timeouts;
    uint32_t dsp_cmds;
};

/* Optional vendor table provider (implemented in vendor/gsm/gsm_rf_tables.c). */
#if defined(CATFISHOS_HAS_GSM_VENDOR) && CATFISHOS_HAS_GSM_VENDOR
const struct gsm_rf_tables *gsm_rx_vendor_tables(void);
#endif

/* Pure math helpers (no MMIO side effects). */
uint32_t gsm_rx_arfcn_to_band(uint32_t arfcn);
int      gsm_rx_calc_pll(uint32_t arfcn, struct gsm_pll_cfg *out);
uint32_t gsm_rx_dbm_to_gain_idx(uint32_t neg_dbm);
uint32_t gsm_rx_calc_rxlev(int16_t raw_pwr, int16_t gain_off, int16_t band_off);

/* Hardware control (RX-only). */
void gsm_rx_set_tables(const struct gsm_rf_tables *tbl);
int  gsm_rx_probe(struct gsm_rx_state *out);
int  gsm_rx_init(void);
int  gsm_rx_rf_write_raw(uint32_t word);
int  gsm_rx_rf_write_ind(uint16_t addr, uint32_t val);
int  gsm_rx_tune_arfcn(uint32_t arfcn, uint32_t neg_dbm, struct gsm_pll_cfg *out);
int  gsm_rx_arm_rx_window(uint16_t qb_start, uint16_t width_qb);
int  gsm_rx_set_gain(uint32_t neg_dbm);
int  gsm_rx_set_afc(uint16_t dac_13b, uint8_t flags);
uint32_t gsm_rx_read_qb(void);
void gsm_rx_set_irq_mask(uint32_t mask);
uint32_t gsm_rx_irq_clear(uint32_t mask);
void gsm_rx_stop(void);
void gsm_rx_get_state(struct gsm_rx_state *out);

/* Safe RX-only TeakLite DSP modem mailbox helpers (Slots 0/1 only). */
uint32_t gsm_rx_dsp_read_d2a(void);
int  gsm_rx_dsp_send_modem_cmd(uint16_t cmd, const uint16_t *args, uint32_t n_args);
int  gsm_rx_dsp_cfg_rx_slot(uint16_t slot_id, uint16_t mode,
                            uint16_t a3, uint16_t a4, uint16_t a5);
int  gsm_rx_dsp_disable_rx_slot(uint16_t slot_id, uint16_t arg);

#endif /* CATFISHOS_GSM_RX_H */
