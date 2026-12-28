/*
 * audio_priv.h - Internal PMB8815 audio/DSP/OneNAND definitions.
 */
#ifndef CATFISHOS_AUDIO_PRIV_H
#define CATFISHOS_AUDIO_PRIV_H

#include "audio.h"
#include "mmio.h"

/* SCU / CGU registers (0xE4900000) */
#define SCU_RST_CTRL          (SCU_BASE + 0x0018U)
#define SCU_DSP_IRQ0          (SCU_BASE + 0x0030U)
#define SCU_DSP_IRQ3          (SCU_BASE + 0x0034U)
#define SCU_CHIP_REV          (SCU_BASE + 0x0060U)
#define SCU_CLK_10A0          (SCU_BASE + 0x10A0U)
#define SCU_CLK_10B0          (SCU_BASE + 0x10B0U)
#define SCU_CLK_10B4          (SCU_BASE + 0x10B4U)
#define SCU_CLK_10B8          (SCU_BASE + 0x10B8U)
#define SCU_CLK_10BC          (SCU_BASE + 0x10BCU)
#define SCU_CLK_10C0          (SCU_BASE + 0x10C0U)
#define SCU_PWR_20A8          (SCU_BASE + 0x20A8U)
#define SCU_CLK_20B0          (SCU_BASE + 0x20B0U)
#define SCU_DSP_IEN           (SCU_BASE + 0x2100U)
#define SCU_DSP_ISTAT         (SCU_BASE + 0x2104U)
#define SCU_DSP_ICLR          (SCU_BASE + 0x210CU)

/* PCL idx 9 = EAR_AMP_EN (headset PA U401 enable on GT-S5222).
 * CODE sub_400BB980 -> sub_40079784(0x2B, on) -> 0x634922BE[0x2B]={pin=0xA0, fn=9}
 * -> 0x6348C564[0xA0]={idx=9, mode0=0x0500} -> 0xE4800020 + 4*9 = 0xE4800044.
 * (0xE48000CC was reg=0x1F idx=43, an LCD DBI pin!) */
#define PCL_EAR_AMP_EN        PCL_REG(9U)

/* PMU Analog LDO sync + register (PMB8815 on-chip AFE power domains 3,4,5) */
#define PMU_SYNC_CTRL         0xE03000E0U
#define PMU_SYNC_STAT         0xE03000E4U
#define PMU_SYNC_TRIG         0xE03000E8U
#define PMU_ANALOG_LDO        (PMU_AFE_BASE + 0x220U)

/* TeakLite DSP registers (32-bit AHB) & shared memory (16-bit, 0xE3301000..0xE3302FFF) */
#define DSP_BASE              0xE3300000U
#define DSP_CTRL              (DSP_BASE + 0x0000U)
#define DSP_A2D_TRIG          (DSP_BASE + 0x0010U)
#define DSP_D2A_CLR           (DSP_BASE + 0x0014U)
#define DSP_D2A_STAT          (DSP_BASE + 0x0018U)

#define DSP_ID_REG            (DSP_BASE + 0x1000U)
#define DSP_BOOT_ID           0x0D02U

#define DSP_LOAD_TYPE         (DSP_BASE + 0x1004U)
#define DSP_LOAD_ADDR         (DSP_BASE + 0x1006U)
#define DSP_LOAD_CNT          (DSP_BASE + 0x1008U)
#define DSP_LOAD_DATA         (DSP_BASE + 0x100AU)

#define DSP_SLOT0_BASE        (DSP_BASE + 0x100AU)
#define DSP_SLOT1_BASE        (DSP_BASE + 0x1042U)
#define DSP_SLOT2_BASE        (DSP_BASE + 0x107AU)

#define DSP_STATE_CLR_REG     (DSP_BASE + 0x116AU)
#define DSP_IRQ1_CLR_REG      (DSP_BASE + 0x1214U)
#define DSP_TONE_BUF          (DSP_BASE + 0x180AU)
#define DSP_TONE_CTRL_CLR     (DSP_BASE + 0x1874U)
#define DSP_PCM_RX_BUF        (DSP_BASE + 0x1BE6U)
#define DSP_PCM_TX_BUF        (DSP_BASE + 0x2226U)
#define DSP_FILTER_TBL_BASE   (DSP_BASE + 0x2604U)
#define DSP_PCM_STAT_REG      (DSP_BASE + 0x274AU) /* RX sample count (CODE sub_401EE3B0) */
#define DSP_PCM_TX_STAT_REG   (DSP_BASE + 0x274CU) /* TX frame slots (CODE sub_401EF168) */
#define DSP_VER_REG           (DSP_BASE + 0x27FCU)

#define DSP_FILTER_TBL_WORDS  163U
#define DSP_MAX_FW_BYTES      16384U
#define AUDIO_DSP_V3_FW_BYTES 12366U

extern const uint8_t  g_audio_dsp_v3_fw[AUDIO_DSP_V3_FW_BYTES];
extern const uint16_t g_audio_dsp_v3_init_tbl[DSP_FILTER_TBL_WORDS];

/* TeakLite DSP mailbox commands verified from stock CODE */
#define DSP_CMD_INIT_2        2U
#define DSP_CMD_INIT_5        5U
#define DSP_CMD_BOOT_INFO     14U
#define DSP_CMD_EQ_COEF       16U
#define DSP_CMD_AFE_CTRL      20U
#define DSP_CMD_AFE_GAIN      23U
#define DSP_CMD_AUDIO_EN      24U
#define DSP_CMD_RATE_CTRL     26U
#define DSP_CMD_MIX_27        27U
#define DSP_CMD_MIX_DAC       28U
#define DSP_CMD_MIX_PCM_RX    32U
#define DSP_CMD_GAIN_BLK1     33U
#define DSP_CMD_GAIN_BLK2     34U
#define DSP_CMD_GAIN_BLK3     35U
#define DSP_CMD_GAIN_RAMP     36U
#define DSP_CMD_MIX_INIT      40U
#define DSP_CMD_TONE_START    41U
#define DSP_CMD_TONE_STOP     42U
#define DSP_CMD_FILTER_GAIN   48U
#define DSP_CMD_PATH_TONE     52U
#define DSP_CMD_PCM_CFG       58U
#define DSP_CMD_PCM_CTRL      59U
#define DSP_CMD_MIX_DAC_R     76U

#define DSP_ICU_BASE          34U
#define DSP_ICU_LAST          41U

/* OneNAND read-only partition 3 bounds for stock CODE DSP assets */
#define AUDIO_NAND_PART3_FIRST 10U
#define AUDIO_NAND_PART3_SCAN  60U
#define AUDIO_NAND_GUARD_BLOCK 978U /* NVRAM DYN_EEP/STATIC_EEP/BBM start */

#define AUDIO_DSP_V3_BLOCK     34U
#define AUDIO_DSP_V3_PAGE      41U
#define AUDIO_DSP_V3_OFFSET    0x798U
#define AUDIO_DSP_TBL_BLOCK    29U
#define AUDIO_DSP_TBL_PAGE     47U
#define AUDIO_DSP_TBL_OFFSET   0x366U

int audio_nand_load_dsp_assets(uint8_t *fw_buf, uint32_t fw_cap, uint32_t *out_fw_len,
                               uint16_t *init_tbl, uint32_t init_cap, uint32_t *out_init_words);


struct audio_ctx {
    struct audio_state st;
    struct audio_debug dbg;
    uint8_t  rate_active;
    uint16_t fm_cmd23_w4;
    uint16_t pcm_cfg_words[6];
    volatile uint32_t pcm_irqs;
    volatile uint32_t isr_dsp_irqs;
    uint32_t tx_head;
    uint32_t tx_tail;
    uint32_t rx_head;
    uint32_t rx_tail;
    int16_t *tx_ring;
    int16_t *rx_ring;
};

extern const uint16_t audio_priv_eq_defaults[15];
extern struct audio_ops audio_priv_ops;
extern struct audio_ctx audio_priv_ctx;

void audio_priv_msleep(uint32_t ms);
void audio_priv_notify(uint32_t evt, uint32_t arg);
void *audio_priv_alloc(size_t size);
void audio_priv_free(void *ptr);
uint32_t audio_priv_ring_count(uint32_t head, uint32_t tail, uint32_t cap);
uint32_t audio_priv_ring_push(int16_t *ring, uint32_t cap,
                              uint32_t *head, uint32_t *tail,
                              const int16_t *src, uint32_t count,
                              int overwrite);
uint32_t audio_priv_ring_pop(const int16_t *ring, uint32_t cap,
                             uint32_t head, uint32_t *tail,
                             int16_t *dst, uint32_t max_count);
uint16_t audio_priv_read_le16(const uint8_t *p);
void audio_priv_hw_clocks_enable(void);
void audio_priv_hw_headset_pa_set(int enable);
void audio_priv_dsp_trigger_slot(uint32_t slot);
int audio_priv_dsp_fail(uint8_t stage, uint16_t detail);
int audio_priv_dsp_wait_slot_idle(uint32_t slot, uint32_t expected_neg_cmd);
int audio_priv_dsp_send_cmd(uint16_t cmd, const uint16_t *args, uint32_t n_args);
int audio_priv_dsp_apply_afe(void);
void audio_priv_synth_chime_note(uint16_t freq_hz, uint32_t ms, uint16_t peak_q15);
void audio_priv_dsp_write_pcm_tx_buf(const int16_t *frame, uint32_t count);
void audio_priv_pump_pcm_tx_frame(void);
void audio_priv_isr_capture_rx_frame(void);
void audio_priv_pump_pcm_rx_frame(void);

#endif
