/*
 * audio.h - Clean-room PMB8815 TeakLite DSP & AFE audio driver for CatFishOS.
 *
 * Supports:
 *   - Read-only OneNAND part_3 TeakLite DSP v3 image & filter table loader
 *   - SCU/CGU audio/DSP clock gating, DSP reset/boot, and 3-slot mailbox
 *   - Analog LDOs (PMU 0xE4A00220) and external headset PA (EAR_AMP_EN PCL idx 9)
 *   - Output routing: Speaker (SPK), Earpiece (RCV), Headset (HS) + volume/mute
 *   - Hardware single/DTMF tone generator (DSP cmd 41/42) & Q15 PCM chimes
 *   - Full-duplex 8 kHz PCM playback TX & microphone capture RX (MIC1 / MIC2)
 *   - Integer-only Q15 sin/cos, DC-block, peak/RMS metering, and mic loopback
 */
#ifndef CATFISHOS_AUDIO_H
#define CATFISHOS_AUDIO_H

#include <stddef.h>
#include <stdint.h>

#define AUDIO_OK          0
#define AUDIO_ERR_INVAL  -1
#define AUDIO_ERR_STATE  -2
#define AUDIO_ERR_NAND   -3
#define AUDIO_ERR_FORMAT -4
#define AUDIO_ERR_TIMEOUT -5

#define AUDIO_PCM_RATE_HZ       8000U
#define AUDIO_PCM_FRAME_SAMPLES 40U   /* 5 ms DSP tick @ 8 kHz (CODE cmd 58/59) */
#define AUDIO_TX_RING_SAMPLES   4096U /* 512 ms @ 8 kHz mono Q15 */
#define AUDIO_RX_RING_SAMPLES   4096U /* 512 ms @ 8 kHz mono Q15 */

#define AUDIO_EVT_TONE_DONE     1U
#define AUDIO_EVT_PCM_FRAME     2U /* Combined TX+RX fallback */
#define AUDIO_EVT_SYNC          3U
#define AUDIO_EVT_PCM_TX        4U /* DSP_INT6 (0x0040): TX frame consumed (200 Hz) */
#define AUDIO_EVT_PCM_RX        5U /* DSP_INT7 (0x0080): RX frame ready (200 Hz) */

enum audio_route {
    AUDIO_ROUTE_NONE = 0,
    AUDIO_ROUTE_SPK  = 1, /* Loudspeaker (SPK_P / SPK_N) */
    AUDIO_ROUTE_RCV  = 2, /* Earpiece receiver (RCV_P / RCV_N) */
    AUDIO_ROUTE_HS   = 3  /* Wired headset (HSL / HSR + EAR_AMP_EN PCL idx 9) */
};

enum audio_mic {
    AUDIO_MIC_NONE = 0,
    AUDIO_MIC_MAIN = 1, /* Onboard MIC400 (MICP1 / MICN1) */
    AUDIO_MIC_AUX  = 2  /* Headset mic (MICP2 / MICN2) */
};

enum audio_chime_id {
    AUDIO_CHIME_BOOT = 0,
    AUDIO_CHIME_BEEP = 1,
    AUDIO_CHIME_ALERT = 2
};

struct audio_ops {
    void (*msleep)(uint32_t ms);
    void (*udelay)(uint32_t us);
    void (*on_event)(uint32_t evt, uint32_t arg);
    void (*log)(const char *tag, uint32_t a, uint32_t b, uint32_t c);
};

enum audio_probe_mode {
    AUDIO_PROBE_OFF  = 0,
    AUDIO_PROBE_TONE = 1,
    AUDIO_PROBE_MIC  = 2
};

struct audio_state {
    uint8_t  dsp_booted;
    uint8_t  fw_loaded;
    uint8_t  afe_active;
    uint8_t  route;
    uint8_t  mic;
    uint8_t  volume;      /* 0..100 */
    uint8_t  mic_gain;    /* 0..100 */
    uint8_t  muted;
    uint8_t  tone_active;
    uint8_t  pcm_tx_active;
    uint8_t  pcm_rx_active;
    uint8_t  loopback;
    uint16_t chip_rev;
    uint16_t dsp_id;
    uint16_t dsp_ver;
    uint16_t fw_sections;
    uint32_t fw_bytes;
    uint8_t  fail_stage;
    uint16_t fail_detail;
    uint16_t fail_ram_probe;
    uint32_t last_d2a_stat;
    uint16_t tone_freq_hz;
    uint16_t tone_ms_left;
    uint16_t mic_peak_q15; /* 0..32767 */
    uint16_t mic_rms_q15;  /* 0..32767 */
    int32_t  mic_dc_q8;    /* 1st-order DC estimate */
    uint32_t dsp_irqs;
    uint32_t tx_frames;
    uint32_t rx_frames;
    uint32_t tx_underruns;
    uint32_t rx_overruns;
    uint32_t cmd_count;
    uint32_t cmd_errors;
    uint32_t tx_buffered;
    uint32_t rx_available;
};

struct audio_debug {
    uint16_t cmd20[8];
    uint16_t cmd23[9];
    uint16_t tdesc[11];
    uint16_t cmd28[11];
    uint16_t cmd32[11];
    uint16_t cmd34[8];
    uint16_t cmd35[4];
    uint16_t cmd58[6];
    uint16_t cmd59[3];
    uint8_t  dsp_audio_en;
};

void audio_set_ops(const struct audio_ops *ops);

/* Initialize audio driver, clocks/PMU/GPIO, and boot embedded TeakLite DSP v3.
 * Clean, deterministic RAM-only boot (zero flash dependency). */
int audio_init(void);

/* Initialize by reading TeakLite DSP v3 & filter table read-only from OneNAND part_3. */
int audio_init_nand(void);

/* Explicitly boot TeakLite DSP from an in-memory section image (and optional 163-word
 * filter init table).  Used by audio_init() after OneNAND read and by unit tests. */
int audio_boot_dsp(const uint8_t *fw_buf, uint32_t fw_len,
                   const uint16_t *init_tbl, uint32_t init_words);

/* Output/input routing and gain controls (0..100%). */
int audio_set_route(enum audio_route route);
int audio_set_mic(enum audio_mic mic);
int audio_set_volume(uint8_t pct);
int audio_set_mic_gain(uint8_t pct);
int audio_set_mute(int mute);

/* Hardware DSP single/dual tone generator (uses DSP tone_buf 0xE330180A + cmd 41/42). */
int audio_tone_start(uint16_t freq_hz, uint16_t freq2_hz,
                     uint16_t duration_ms, uint8_t amp_pct);
int audio_tone_stop(void);

/* 8 kHz integer Q15 PCM playback stream and built-in chimes. */
int audio_pcm_tx_start(void);
int audio_pcm_tx_stop(void);
uint32_t audio_pcm_tx_write(const int16_t *samples, uint32_t count);
int audio_play_chime(enum audio_chime_id preset);

/* 8 kHz microphone capture stream, metering, and live mic->speaker loopback. */
int audio_pcm_rx_start(enum audio_mic mic);
int audio_pcm_rx_stop(void);
uint32_t audio_pcm_rx_read(int16_t *out, uint32_t max_samples);
int audio_set_loopback(int enable);
void audio_reset_mic_meter(void);

/* Stop all active tone/PCM streams and power down AFE safely. */
void audio_stop_all(void);

/* 5 ms service tick (pumps PCM TX/RX frames, tone countdown, and SW tone fallback). */
void audio_poll_5ms(void);

/* Thread-context handler for IPC audio events posted from ISR. */
void audio_handle_event(uint32_t evt);

/* Hardware ICU dispatcher handler for DSP INT0..7 (ICU sources 34..41). */
void audio_dsp_irq_handler(uint32_t icu_src);

void audio_get_state(struct audio_state *out);
void audio_get_debug(struct audio_debug *out);

/* Raw TeakLite DSP command & on-device routing probes (TONE / MIC). */
int audio_dsp_raw_cmd(uint16_t cmd, const uint16_t *args, uint32_t n_args);
int audio_probe_start(enum audio_probe_mode m);
void audio_probe_stop(void);
uint8_t audio_probe_active(void);

/* Pure integer / Q15 helpers (exposed for host ASan/UBSan testing). */
int audio_dsp_validate_image(const uint8_t *buf, uint32_t len,
                             uint16_t *out_sections, uint16_t *out_entry,
                             uint32_t *out_used_bytes);
int16_t audio_q15_sin_phase(uint32_t phase_q32);
int16_t audio_q15_cos_hz(uint16_t freq_hz);
uint16_t audio_pct_to_dsp_gain(uint8_t pct);
void audio_afe_build_words(enum audio_route route, enum audio_mic mic,
                           uint8_t vol_pct, uint8_t mic_pct, int muted,
                           uint16_t cmd20_w[8], uint16_t cmd23_w[9]);
void audio_mic_analyze_frame(const int16_t *samples, uint32_t count,
                             int32_t *dc_state_q8, uint16_t *out_peak,
                             uint16_t *out_rms);

#ifdef CATFISHOS_HOST_TEST
/* Host-only test hooks (absent from ARM firmware builds). */
typedef uint32_t (*audio_host_rd32_t)(uint32_t addr);
typedef void (*audio_host_wr32_t)(uint32_t addr, uint32_t val);
typedef uint16_t (*audio_host_rd16_t)(uint32_t addr);
typedef void (*audio_host_wr16_t)(uint32_t addr, uint16_t val);
typedef int (*audio_host_nand_read_t)(uint32_t block, uint32_t page,
                                      uint8_t *out_2048);

void audio_host_set_io(audio_host_rd32_t r32, audio_host_wr32_t w32,
                       audio_host_rd16_t r16, audio_host_wr16_t w16);
void audio_host_set_nand_reader(audio_host_nand_read_t fn);
void audio_host_reset(void);
#endif

#endif
