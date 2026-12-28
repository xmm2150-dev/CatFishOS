/*
 * wifi.c - Atheros AR6005G / AR6003 (AR6K) WiFi driver for CatFishOS.
 *
 * BMI, Host Interest, HTC v2.0/v2.1, and WMI state machines are adapted from
 * upstream ISC-licensed Linux ath6kl (see ath6kl_proto.h for full notice).
 * Hardware notes from Samsung GT-S5222 CODE:
 *   - SPI bus:  /siodev/tyCo/1 = USIF2 (0xE1200000), 26 MHz, 8-bit [B]
 *   - WLAN_INT: logical pin 0x0A (table[0x0A] = 0x9009C)             [B]
 *   - Board power/reset/antenna-switch PCL pins and AR6K SPI slave
 *     register framing are intentionally kept behind struct wifi_ops [C]
 *     so unverified GPIOs are never toggled blindly on live hardware.
 */
#include "wifi.h"
#include "wifi_wpa.h"

#include "mmio.h"
#include <stddef.h>

#define WIFI_USIF_OFF_CLC        0x000U
#define WIFI_USIF_OFF_CON        0x004U
#define WIFI_USIF_OFF_ID         0x008U
#define WIFI_USIF_OFF_STAT       0x044U
#define WIFI_USIF_OFF_FIFO_CTRL  0x110U
#define WIFI_USIF_OFF_BGR_RUN    0x130U
#define WIFI_USIF_OFF_BGR        0x140U

#define WIFI_MAX_MBOX_IO         2048U
#define WIFI_MAX_CTRL_POLL       150U
#define WIFI_MAX_IE_SSID_SCAN    512U
#define WIFI_MAX_EAPOL_FRAME     512U

#define EAPOL_KEY_HDR_LEN        99U
#define EAPOL_KEY_TYPE_PAIRWISE  0x0008U
#define EAPOL_KEY_INSTALL        0x0040U
#define EAPOL_KEY_ACK            0x0080U
#define EAPOL_KEY_MIC            0x0100U
#define EAPOL_KEY_SECURE         0x0200U
#define EAPOL_KEY_ENCRYPTED_DATA 0x1000U

struct wifi_wpa_ctx {
    uint8_t  active;
    uint8_t  ptk_valid;
    uint8_t  grp_cipher;
    uint8_t  pmk[WIFI_WPA_PMK_LEN];
    uint8_t  anonce[WIFI_WPA_NONCE_LEN];
    uint8_t  snonce[WIFI_WPA_NONCE_LEN];
    uint8_t  ptk[WIFI_WPA_PTK_LEN];
    uint8_t  rsn_ie[WIFI_WPA_RSN_IE_LEN];
};

static struct wifi_ops     s_ops;
static struct wifi_state   s_st;
static struct wifi_bss     s_bss[WIFI_MAX_BSS];
static struct wifi_wpa_ctx s_wpa;
static wifi_eth_rx_cb_t    s_eth_rx_cb;
static void               *s_eth_rx_ctx;

static uint8_t  s_tx_buf[WIFI_MAX_MBOX_IO];
static uint8_t  s_rx_buf[WIFI_MAX_MBOX_IO];
static uint8_t  s_eapol_buf[WIFI_MAX_EAPOL_FRAME];
static uint8_t  s_eapol_unwrapped[256];
#ifdef CATFISHOS_HOST_TEST
static uint8_t  s_snonce_override[WIFI_WPA_NONCE_LEN];
static uint8_t  s_snonce_override_set;
#endif
static uint8_t  s_pstream_be_created;
static uint32_t s_snonce_ctr;

/* ---------- Freestanding byte / string helpers ---------- */

static void wifi_zero(void *dst, size_t n) {
    uint8_t *p = (uint8_t *)dst;
    for (size_t i = 0U; i < n; i++) {
        p[i] = 0U;
    }
}

static void wifi_copy(void *dst, const void *src, size_t n) {
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    for (size_t i = 0U; i < n; i++) {
        d[i] = s[i];
    }
}

static int wifi_mem_eq(const void *a, const void *b, size_t n) {
    const uint8_t *pa = (const uint8_t *)a;
    const uint8_t *pb = (const uint8_t *)b;
    for (size_t i = 0U; i < n; i++) {
        if (pa[i] != pb[i]) {
            return 0;
        }
    }
    return 1;
}

static size_t wifi_strnlen(const char *s, size_t max_len) {
    size_t n = 0U;
    if (s == NULL) {
        return 0U;
    }
    while (n < max_len && s[n] != '\0') {
        n++;
    }
    return n;
}

static uint16_t get_le16(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static void put_le16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
}

static uint32_t get_le32(const uint8_t *p) {
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static void put_le32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
    p[2] = (uint8_t)((v >> 16) & 0xFFU);
    p[3] = (uint8_t)((v >> 24) & 0xFFU);
}

static uint16_t get_be16(const uint8_t *p) {
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static void put_be16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)((v >> 8) & 0xFFU);
    p[1] = (uint8_t)(v & 0xFFU);
}

static int hex_nibble(char c) {
    if (c >= '0' && c <= '9') {
        return (int)(c - '0');
    }
    if (c >= 'a' && c <= 'f') {
        return 10 + (int)(c - 'a');
    }
    if (c >= 'A' && c <= 'F') {
        return 10 + (int)(c - 'A');
    }
    return -1;
}

static int parse_hex_psk(const char *s, size_t len, uint8_t out[WIFI_WPA_PMK_LEN]) {
    if (len != WIFI_WPA_PMK_LEN * 2U) {
        return -1;
    }
    for (size_t i = 0U; i < WIFI_WPA_PMK_LEN; i++) {
        int hi = hex_nibble(s[i * 2U]);
        int lo = hex_nibble(s[i * 2U + 1U]);
        if (hi < 0 || lo < 0) {
            return -1;
        }
        out[i] = (uint8_t)((hi << 4) | lo);
    }
    return 0;
}

/* ---------- Lifecycle & safe USIF2 MMIO probe ---------- */

int wifi_init(const struct wifi_ops *ops) {
    wifi_zero(&s_ops, sizeof(s_ops));
    wifi_zero(&s_st, sizeof(s_st));
    wifi_zero(s_bss, sizeof(s_bss));
    wifi_zero(&s_wpa, sizeof(s_wpa));
    /* Preserve s_eth_rx_cb/s_eth_rx_ctx across driver re-init (e.g. wifi_ar6k_boot_fw());
     * upper layers detach explicitly with wifi_set_eth_rx_cb(NULL, NULL). */
#ifdef CATFISHOS_HOST_TEST
    s_snonce_override_set = 0U;
#endif
    s_pstream_be_created = 0U;

    if (ops != NULL) {
        s_ops = *ops;
        s_st.has_ops = 1U;
    }
    s_st.wmi_ctrl_eid = 0xFFU;
    s_st.wmi_data_be_eid = 0xFFU;
    s_st.wmi_data_bk_eid = 0xFFU;
    s_st.wmi_data_vi_eid = 0xFFU;
    s_st.wmi_data_vo_eid = 0xFFU;
    s_st.inited = 1U;
    return WIFI_OK;
}

/* Read-only probe of USIF2 (0xE1200000, /tyCo/1): never writes or toggles pins. */
int wifi_probe_usif(struct wifi_usif_probe *out) {
    struct wifi_usif_probe p;
    wifi_zero(&p, sizeof(p));

    p.probed    = 1U;
    p.clc       = rd32(WIFI_USIF_BASE + WIFI_USIF_OFF_CLC);
    p.con       = rd32(WIFI_USIF_BASE + WIFI_USIF_OFF_CON);
    p.id        = rd32(WIFI_USIF_BASE + WIFI_USIF_OFF_ID);
    p.stat      = rd32(WIFI_USIF_BASE + WIFI_USIF_OFF_STAT);
    p.fifo_ctrl = rd32(WIFI_USIF_BASE + WIFI_USIF_OFF_FIFO_CTRL);
    p.bgr_run   = rd32(WIFI_USIF_BASE + WIFI_USIF_OFF_BGR_RUN);
    p.bgr       = rd32(WIFI_USIF_BASE + WIFI_USIF_OFF_BGR);
    p.bus_ok    = (p.id != 0xFFFFFFFFU && p.id != 0U) ? 1U : 0U;

    s_st.usif = p;
    if (out != NULL) {
        *out = p;
    }
    return p.bus_ok ? WIFI_OK : WIFI_ERR_NO_HW;
}

int wifi_power_on(void) {
    if (!s_st.inited) {
        (void)wifi_init(NULL);
    }
    if (s_ops.power_on == NULL) {
        return WIFI_ERR_NO_HW;
    }
    int rc = s_ops.power_on(s_ops.ctx);
    if (rc != WIFI_OK) {
        return rc;
    }
    s_st.bmi_done_sent = 0U;
    s_st.link_state = WIFI_STATE_BMI;
    return WIFI_OK;
}

int wifi_power_off(void) {
    if (!s_st.inited) {
        return WIFI_OK;
    }
    int rc = WIFI_OK;
    if (s_ops.power_off != NULL) {
        rc = s_ops.power_off(s_ops.ctx);
    }
    s_st.link_state = WIFI_STATE_OFF;
    s_st.bmi_done_sent = 0U;
    s_st.wmi_ctrl_eid = 0xFFU;
    s_st.wmi_data_be_eid = 0xFFU;
    s_st.wmi_data_bk_eid = 0xFFU;
    s_st.wmi_data_vi_eid = 0xFFU;
    s_st.wmi_data_vo_eid = 0xFFU;
    s_st.htc_credits = 0U;
    s_st.conn_freq_mhz = 0U;
    s_st.conn_rssi_dbm = 0;
    s_st.conn_ssid[0] = '\0';
    s_st.assoc_ok = 0U;
    s_st.scanning = 0U;
    s_st.key_ptk_ok = 0U;
    s_st.key_gtk_ok = 0U;
    s_st.power_mode = 0U;
    s_st.eapol_state = WIFI_EAPOL_NONE;
    s_pstream_be_created = 0U;
    wifi_zero(&s_wpa, sizeof(s_wpa));
    wifi_zero(s_st.conn_bssid, sizeof(s_st.conn_bssid));
    return rc;
}

/* ---------- Adapted upstream ath6kl BMI layer (bmi.c) ---------- */

static int bmi_check_ready(void) {
    if (s_ops.bmi_write == NULL || s_ops.bmi_read == NULL) {
        return WIFI_ERR_NO_HW;
    }
    if (s_st.bmi_done_sent) {
        return WIFI_ERR_STATE;
    }
    return WIFI_OK;
}

int wifi_bmi_get_target_info(struct ath6kl_bmi_target_info *out) {
    if (out == NULL) {
        return WIFI_ERR_INVAL;
    }
    int rc = bmi_check_ready();
    if (rc != WIFI_OK) {
        return rc;
    }

    uint8_t cmd[4];
    put_le32(cmd, BMI_GET_TARGET_INFO);
    rc = s_ops.bmi_write(s_ops.ctx, cmd, 4U);
    if (rc != WIFI_OK) {
        return rc;
    }

    uint8_t resp[12];
    wifi_zero(resp, sizeof(resp));
    rc = s_ops.bmi_read(s_ops.ctx, resp, 4U);
    if (rc != WIFI_OK) {
        return rc;
    }

    uint32_t ver = get_le32(resp);
    if (ver == TARGET_VERSION_SENTINAL) {
        rc = s_ops.bmi_read(s_ops.ctx, resp, 4U);
        if (rc != WIFI_OK) {
            return rc;
        }
        uint32_t byte_cnt = get_le32(resp);
        if (byte_cnt != sizeof(struct ath6kl_bmi_target_info)) {
            return WIFI_ERR_PROTO;
        }
        rc = s_ops.bmi_read(s_ops.ctx, resp + 4U, byte_cnt - 4U);
        if (rc != WIFI_OK) {
            return rc;
        }
        out->byte_count = byte_cnt;
        out->version = get_le32(resp + 4U);
        out->type = get_le32(resp + 8U);
    } else {
        out->byte_count = 0U;
        out->version = ver;
        out->type = TARGET_TYPE_AR6003;
    }

    s_st.target_version = out->version;
    s_st.target_type = out->type;
    if (s_st.link_state < WIFI_STATE_BMI) {
        s_st.link_state = WIFI_STATE_BMI;
    }
    return WIFI_OK;
}

int wifi_bmi_read(uint32_t addr, uint8_t *buf, uint32_t len) {
    if (buf == NULL || len == 0U) {
        return WIFI_ERR_INVAL;
    }
    int rc = bmi_check_ready();
    if (rc != WIFI_OK) {
        return rc;
    }

    uint32_t done = 0U;
    while (done < len) {
        uint32_t chunk = len - done;
        if (chunk > BMI_DATASZ_MAX) {
            chunk = BMI_DATASZ_MAX;
        }
        uint8_t cmd[12];
        put_le32(cmd + 0U, BMI_READ_MEMORY);
        put_le32(cmd + 4U, addr + done);
        put_le32(cmd + 8U, chunk);
        rc = s_ops.bmi_write(s_ops.ctx, cmd, 12U);
        if (rc != WIFI_OK) {
            return rc;
        }
        rc = s_ops.bmi_read(s_ops.ctx, buf + done, chunk);
        if (rc != WIFI_OK) {
            return rc;
        }
        done += chunk;
    }
    return WIFI_OK;
}

int wifi_bmi_write(uint32_t addr, const uint8_t *buf, uint32_t len) {
    if (buf == NULL || len == 0U) {
        return WIFI_ERR_INVAL;
    }
    int rc = bmi_check_ready();
    if (rc != WIFI_OK) {
        return rc;
    }

    uint32_t done = 0U;
    while (done < len) {
        uint32_t chunk = len - done;
        uint32_t max_chunk = BMI_DATASZ_MAX - 12U;
        if (chunk > max_chunk) {
            chunk = max_chunk;
        }
        put_le32(s_tx_buf + 0U, BMI_WRITE_MEMORY);
        put_le32(s_tx_buf + 4U, addr + done);
        put_le32(s_tx_buf + 8U, chunk);
        wifi_copy(s_tx_buf + 12U, buf + done, chunk);
        rc = s_ops.bmi_write(s_ops.ctx, s_tx_buf, 12U + chunk);
        if (rc != WIFI_OK) {
            return rc;
        }
        done += chunk;
    }
    return WIFI_OK;
}

int wifi_bmi_reg_read(uint32_t addr, uint32_t *val) {
    if (val == NULL) {
        return WIFI_ERR_INVAL;
    }
    int rc = bmi_check_ready();
    if (rc != WIFI_OK) {
        return rc;
    }

    uint8_t cmd[8];
    put_le32(cmd + 0U, BMI_READ_SOC_REGISTER);
    put_le32(cmd + 4U, addr);
    rc = s_ops.bmi_write(s_ops.ctx, cmd, 8U);
    if (rc != WIFI_OK) {
        return rc;
    }
    uint8_t resp[4];
    rc = s_ops.bmi_read(s_ops.ctx, resp, 4U);
    if (rc != WIFI_OK) {
        return rc;
    }
    *val = get_le32(resp);
    return WIFI_OK;
}

int wifi_bmi_reg_write(uint32_t addr, uint32_t val) {
    int rc = bmi_check_ready();
    if (rc != WIFI_OK) {
        return rc;
    }

    uint8_t cmd[12];
    put_le32(cmd + 0U, BMI_WRITE_SOC_REGISTER);
    put_le32(cmd + 4U, addr);
    put_le32(cmd + 8U, val);
    return s_ops.bmi_write(s_ops.ctx, cmd, 12U);
}

int wifi_bmi_lz_stream_start(uint32_t addr) {
    int rc = bmi_check_ready();
    if (rc != WIFI_OK) {
        return rc;
    }

    uint8_t cmd[8];
    put_le32(cmd + 0U, BMI_LZ_STREAM_START);
    put_le32(cmd + 4U, addr);
    return s_ops.bmi_write(s_ops.ctx, cmd, 8U);
}

int wifi_bmi_lz_data(const uint8_t *buf, uint32_t len) {
    if (buf == NULL || len == 0U) {
        return WIFI_ERR_INVAL;
    }
    int rc = bmi_check_ready();
    if (rc != WIFI_OK) {
        return rc;
    }

    uint32_t done = 0U;
    while (done < len) {
        uint32_t chunk = len - done;
        uint32_t max_chunk = BMI_DATASZ_MAX - 8U;
        if (chunk > max_chunk) {
            chunk = max_chunk;
        }
        put_le32(s_tx_buf + 0U, BMI_LZ_DATA);
        put_le32(s_tx_buf + 4U, chunk);
        wifi_copy(s_tx_buf + 8U, buf + done, chunk);
        rc = s_ops.bmi_write(s_ops.ctx, s_tx_buf, 8U + chunk);
        if (rc != WIFI_OK) {
            return rc;
        }
        done += chunk;
    }
    return WIFI_OK;
}

int wifi_bmi_fast_download(uint32_t addr, const uint8_t *buf, uint32_t len) {
    if (buf == NULL || len == 0U) {
        return WIFI_ERR_INVAL;
    }
    int rc = wifi_bmi_lz_stream_start(addr);
    if (rc != WIFI_OK) {
        return rc;
    }
    rc = wifi_bmi_lz_data(buf, len);
    if (rc != WIFI_OK) {
        return rc;
    }
    /* Upstream ath6kl closes an LZ stream with address 0. */
    return wifi_bmi_lz_stream_start(0U);
}

int wifi_bmi_execute(uint32_t addr, uint32_t *param) {
    int rc = bmi_check_ready();
    if (rc != WIFI_OK) {
        return rc;
    }

    uint8_t cmd[12];
    put_le32(cmd + 0U, BMI_EXECUTE);
    put_le32(cmd + 4U, addr);
    put_le32(cmd + 8U, (param != NULL) ? *param : 0U);
    rc = s_ops.bmi_write(s_ops.ctx, cmd, 12U);
    if (rc != WIFI_OK) {
        return rc;
    }
    uint8_t resp[4];
    rc = s_ops.bmi_read(s_ops.ctx, resp, 4U);
    if (rc != WIFI_OK) {
        return rc;
    }
    if (param != NULL) {
        *param = get_le32(resp);
    }
    return WIFI_OK;
}

int wifi_bmi_set_app_start(uint32_t addr) {
    int rc = bmi_check_ready();
    if (rc != WIFI_OK) {
        return rc;
    }

    uint8_t cmd[8];
    put_le32(cmd + 0U, BMI_SET_APP_START);
    put_le32(cmd + 4U, addr);
    return s_ops.bmi_write(s_ops.ctx, cmd, 8U);
}

int wifi_bmi_done(void) {
    int rc = bmi_check_ready();
    if (rc != WIFI_OK) {
        return rc;
    }

    uint8_t cmd[4];
    put_le32(cmd, BMI_DONE);
    rc = s_ops.bmi_write(s_ops.ctx, cmd, 4U);
    if (rc != WIFI_OK) {
        return rc;
    }
    s_st.bmi_done_sent = 1U;
    return WIFI_OK;
}

static int hi_write32(uint32_t off, uint32_t val) {
    uint8_t le[4];
    put_le32(le, val);
    return wifi_bmi_write(ATH6KL_AR6003_HI_START_ADDR + off, le, 4U);
}

static int hi_read32(uint32_t off, uint32_t *val) {
    uint8_t le[4];
    int rc = wifi_bmi_read(ATH6KL_AR6003_HI_START_ADDR + off, le, 4U);
    if (rc != WIFI_OK) {
        return rc;
    }
    *val = get_le32(le);
    return WIFI_OK;
}

/* Matches GT-S5222 CODE configure_ar6000() Host Interest writes. */
int wifi_configure_ar6003(uint32_t board_data_addr, uint32_t board_ext_addr,
                          uint32_t end_ram_reserve_sz, int enable_serial) {
    int rc = hi_write32(HI_OFF_SERIAL_ENABLE, enable_serial ? 1U : 0U);
    if (rc != WIFI_OK) {
        return rc;
    }
    if (board_data_addr != 0U) {
        rc = hi_write32(HI_OFF_BOARD_DATA, board_data_addr);
        if (rc != WIFI_OK) {
            return rc;
        }
        rc = hi_write32(HI_OFF_BOARD_DATA_INITIALIZED, 1U);
        if (rc != WIFI_OK) {
            return rc;
        }
    }
    if (board_ext_addr != 0U) {
        rc = hi_write32(HI_OFF_BOARD_EXT_DATA, board_ext_addr);
        if (rc != WIFI_OK) {
            return rc;
        }
        rc = hi_write32(HI_OFF_BOARD_EXT_DATA_CONFIG,
                        (AR6003_BOARD_EXT_DATA_SZ << 16) | 1U);
        if (rc != WIFI_OK) {
            return rc;
        }
    }
    if (end_ram_reserve_sz != 0U) {
        rc = hi_write32(HI_OFF_END_RAM_RESERVE_SZ, end_ram_reserve_sz);
        if (rc != WIFI_OK) {
            return rc;
        }
    }
    rc = hi_write32(HI_OFF_MBOX_IO_BLOCK_SZ, HIF_SPI_MBOX_BLOCK_SIZE);
    if (rc != WIFI_OK) {
        return rc;
    }
    uint32_t opt = 0U;
    rc = hi_read32(HI_OFF_OPTION_FLAG, &opt);
    if (rc != WIFI_OK) {
        return rc;
    }
    return hi_write32(HI_OFF_OPTION_FLAG, opt | ATH6KL_OPTION_SLEEP_DISABLE);
}

/* ---------- Adapted upstream ath6kl HTC & WMI layer ---------- */

static int htc_send(uint8_t eid, uint8_t flags, const uint8_t *payload, uint16_t payld_len) {
    if (s_ops.mbox_write == NULL) {
        return WIFI_ERR_NO_HW;
    }
    if ((uint32_t)payld_len + HTC_HDR_LENGTH > sizeof(s_tx_buf)) {
        return WIFI_ERR_INVAL;
    }
    s_tx_buf[0] = eid;
    s_tx_buf[1] = flags;
    put_le16(s_tx_buf + 2U, payld_len);
    s_tx_buf[4] = 0U;
    s_tx_buf[5] = 0U;
    if (payld_len > 0U && payload != NULL) {
        wifi_copy(s_tx_buf + HTC_HDR_LENGTH, payload, payld_len);
    }
    return s_ops.mbox_write(s_ops.ctx, 0U, s_tx_buf, (uint32_t)payld_len + HTC_HDR_LENGTH);
}

static void htc_parse_trailer(const uint8_t *trailer, uint32_t tlen) {
    uint32_t off = 0U;
    while (off + 2U <= tlen) {
        uint8_t rec_id = trailer[off];
        uint8_t rlen = trailer[off + 1U];
        off += 2U;
        if (off + rlen > tlen) {
            break;
        }
        if (rec_id == HTC_RECORD_CREDITS) {
            for (uint32_t i = 0U; i + 2U <= rlen; i += 2U) {
                uint8_t credits = trailer[off + i + 1U];
                uint32_t sum = (uint32_t)s_st.htc_credits + credits;
                s_st.htc_credits = (sum > 0xFFFFU) ? 0xFFFFU : (uint16_t)sum;
            }
        }
        off += rlen;
    }
}

static int htc_connect_service(uint16_t svc_id, uint8_t *out_eid) {
    uint8_t msg[sizeof(struct htc_conn_service_msg)];
    wifi_zero(msg, sizeof(msg));
    put_le16(msg + 0U, HTC_MSG_CONN_SVC_ID);
    put_le16(msg + 2U, svc_id);

    int rc = htc_send(HTC_ENDPOINT_0, 0U, msg, (uint16_t)sizeof(msg));
    if (rc != WIFI_OK) {
        return rc;
    }
    for (uint32_t tries = 0U; tries < WIFI_MAX_CTRL_POLL; tries++) {
        uint32_t got = 0U;
        rc = s_ops.mbox_read(s_ops.ctx, 0U, s_rx_buf, (uint32_t)sizeof(s_rx_buf), &got);
        if (rc == WIFI_ERR_TIMEOUT) {
            got = 0U;
        } else if (rc != WIFI_OK) {
            return rc;
        }
        if (got >= HTC_HDR_LENGTH) {
            uint16_t payld_len = get_le16(s_rx_buf + 2U);
            uint32_t data_len = payld_len;
            if ((uint32_t)payld_len + HTC_HDR_LENGTH <= got &&
                (s_rx_buf[1] & HTC_FLG_RX_TRAILER) != 0U) {
                uint8_t tlen = s_rx_buf[4];
                if (tlen <= data_len) {
                    data_len -= tlen;
                    htc_parse_trailer(s_rx_buf + HTC_HDR_LENGTH + data_len, tlen);
                }
            }
            if (s_rx_buf[0] == HTC_ENDPOINT_0 &&
                data_len >= sizeof(struct htc_conn_service_resp)) {
                const uint8_t *p = s_rx_buf + HTC_HDR_LENGTH;
                if (get_le16(p) == HTC_MSG_CONN_SVC_RESP_ID &&
                    get_le16(p + 2U) == svc_id) {
                    if (p[4] != HTC_SERVICE_SUCCESS || p[5] >= HTC_ENDPOINT_MAX) {
                        return WIFI_ERR_PROTO;
                    }
                    *out_eid = p[5];
                    return WIFI_OK;
                }
            }
            continue;
        }
        if (s_ops.msleep != NULL) {
            s_ops.msleep(s_ops.ctx, 10U);
        }
    }
    return WIFI_ERR_TIMEOUT;
}

int wifi_htc_start(void) {
    if (s_ops.mbox_read == NULL || s_ops.mbox_write == NULL) {
        return WIFI_ERR_NO_HW;
    }

    uint32_t got = 0U;
    int rc = WIFI_ERR_TIMEOUT;
    uint32_t ready_data_len = 0U;
    for (uint32_t tries = 0U; tries < WIFI_MAX_CTRL_POLL; tries++) {
        got = 0U;
        rc = s_ops.mbox_read(s_ops.ctx, 0U, s_rx_buf, (uint32_t)sizeof(s_rx_buf), &got);
        if (rc == WIFI_ERR_TIMEOUT) {
            got = 0U;
        } else if (rc != WIFI_OK) {
            return rc;
        }
        if (got >= HTC_HDR_LENGTH) {
            uint16_t payld_len = get_le16(s_rx_buf + 2U);
            uint32_t data_len = payld_len;
            if ((uint32_t)payld_len + HTC_HDR_LENGTH <= got &&
                (s_rx_buf[1] & HTC_FLG_RX_TRAILER) != 0U) {
                uint8_t tlen = s_rx_buf[4];
                if (tlen <= data_len) {
                    data_len -= tlen;
                    htc_parse_trailer(s_rx_buf + HTC_HDR_LENGTH + data_len, tlen);
                }
            }
            if (data_len >= sizeof(struct htc_ready_msg) &&
                s_rx_buf[0] == HTC_ENDPOINT_0 &&
                get_le16(s_rx_buf + HTC_HDR_LENGTH) == HTC_MSG_READY_ID) {
                ready_data_len = data_len;
                break;
            }
        }
        got = 0U;
        if (s_ops.msleep != NULL) {
            s_ops.msleep(s_ops.ctx, 20U);
        }
    }
    if (got == 0U) {
        return WIFI_ERR_TIMEOUT;
    }

    const uint8_t *p = s_rx_buf + HTC_HDR_LENGTH;
    s_st.htc_credits = get_le16(p + 2U);
    s_st.htc_credit_sz = get_le16(p + 4U);
    s_st.htc_version = (ready_data_len >= sizeof(struct htc_ready_ext_msg))
                           ? p[8]
                           : HTC_VERSION_2P0;

    uint8_t ctrl_eid = 0xFFU;
    uint8_t data_be_eid = 0xFFU;
    uint8_t data_bk_eid = 0xFFU;
    uint8_t data_vi_eid = 0xFFU;
    uint8_t data_vo_eid = 0xFFU;
    rc = htc_connect_service(WMI_CONTROL_SVC, &ctrl_eid);
    if (rc != WIFI_OK) {
        return rc;
    }
    rc = htc_connect_service(WMI_DATA_BE_SVC, &data_be_eid);
    if (rc != WIFI_OK) {
        return rc;
    }
    /* Match stock ar6000_init(): best-effort connect BK/VI/VO data services. */
    rc = htc_connect_service(WMI_DATA_BK_SVC, &data_bk_eid);
    if (rc != WIFI_OK && rc != WIFI_ERR_PROTO) {
        return rc;
    }
    if (rc != WIFI_OK) {
        data_bk_eid = 0xFFU;
    }
    rc = htc_connect_service(WMI_DATA_VI_SVC, &data_vi_eid);
    if (rc != WIFI_OK && rc != WIFI_ERR_PROTO) {
        return rc;
    }
    if (rc != WIFI_OK) {
        data_vi_eid = 0xFFU;
    }
    rc = htc_connect_service(WMI_DATA_VO_SVC, &data_vo_eid);
    if (rc != WIFI_OK && rc != WIFI_ERR_PROTO) {
        return rc;
    }
    if (rc != WIFI_OK) {
        data_vo_eid = 0xFFU;
    }

    s_st.wmi_ctrl_eid = ctrl_eid;
    s_st.wmi_data_be_eid = data_be_eid;
    s_st.wmi_data_bk_eid = data_bk_eid;
    s_st.wmi_data_vi_eid = data_vi_eid;
    s_st.wmi_data_vo_eid = data_vo_eid;

    if (s_st.htc_version >= HTC_VERSION_2P1) {
        uint8_t msg[sizeof(struct htc_setup_comp_ext_msg)];
        wifi_zero(msg, sizeof(msg));
        put_le16(msg + 0U, HTC_MSG_SETUP_COMPLETE_EX_ID);
        rc = htc_send(HTC_ENDPOINT_0, 0U, msg, (uint16_t)sizeof(msg));
    } else {
        uint8_t msg[sizeof(struct htc_setup_comp_msg)];
        put_le16(msg + 0U, HTC_MSG_SETUP_COMPLETE_ID);
        rc = htc_send(HTC_ENDPOINT_0, 0U, msg, (uint16_t)sizeof(msg));
    }
    if (rc != WIFI_OK) {
        return rc;
    }

    s_st.link_state = WIFI_STATE_HTC_READY;
    s_pstream_be_created = 0U;
    return WIFI_OK;
}

static uint8_t htc_tx_flags(void) {
    return (s_st.htc_credits <= 12U) ? HTC_FLAGS_NEED_CREDIT_UPDATE : 0U;
}

static void htc_consume_credits(uint32_t total_len) {
    if (s_st.htc_credit_sz == 0U) {
        return;
    }
    uint32_t used = (total_len + (uint32_t)s_st.htc_credit_sz - 1U) /
                    (uint32_t)s_st.htc_credit_sz;
    if (used == 0U) {
        used = 1U;
    }
    s_st.htc_credits = (used >= s_st.htc_credits)
                           ? 0U
                           : (uint16_t)(s_st.htc_credits - used);
}

int wifi_wait_wmi_ready(uint32_t timeout_ms) {
    if (s_ops.mbox_read == NULL) {
        return WIFI_ERR_NO_HW;
    }
    uint32_t elapsed = 0U;
    uint32_t max_iters = (timeout_ms / 20U) + 1U;
    for (uint32_t i = 0U; i < max_iters; i++) {
        int prc = wifi_poll(8U);
        if (prc < 0) {
            return prc;
        }
        if (s_st.link_state >= WIFI_STATE_WMI_READY) {
            return WIFI_OK;
        }
        if (elapsed >= timeout_ms) {
            break;
        }
        if (s_ops.msleep != NULL) {
            s_ops.msleep(s_ops.ctx, 20U);
        }
        elapsed += 20U;
    }
    return WIFI_ERR_TIMEOUT;
}

static int wmi_send(uint16_t cmd_id, const uint8_t *body, uint16_t body_len) {
    if (s_st.wmi_ctrl_eid >= HTC_ENDPOINT_MAX) {
        return WIFI_ERR_STATE;
    }
    if ((uint32_t)body_len + sizeof(struct wmi_cmd_hdr) + HTC_HDR_LENGTH > sizeof(s_tx_buf)) {
        return WIFI_ERR_INVAL;
    }
    uint16_t wmi_len = (uint16_t)(sizeof(struct wmi_cmd_hdr) + body_len);
    uint32_t total_len = (uint32_t)wmi_len + HTC_HDR_LENGTH;
    s_tx_buf[0] = s_st.wmi_ctrl_eid;
    s_tx_buf[1] = htc_tx_flags();
    put_le16(s_tx_buf + 2U, wmi_len);
    s_tx_buf[4] = 0U;
    s_tx_buf[5] = 0U;
    put_le16(s_tx_buf + 6U, cmd_id);
    put_le16(s_tx_buf + 8U, 0U);
    put_le16(s_tx_buf + 10U, 0U);
    if (body_len > 0U && body != NULL) {
        wifi_copy(s_tx_buf + HTC_HDR_LENGTH + sizeof(struct wmi_cmd_hdr), body, body_len);
    }
    int rc = s_ops.mbox_write(s_ops.ctx, 0U, s_tx_buf, total_len);
    if (rc == WIFI_OK) {
        htc_consume_credits(total_len);
        s_st.tx_cmds++;
    }
    return rc;
}

static int wmi_create_pstream_be(void) {
    uint8_t cmd[sizeof(struct wmi_create_pstream_cmd)];
    wifi_zero(cmd, sizeof(cmd));
    /* Match stock sub_4025559C -> sub_40254D1C: min_service_int=5000, AC_BE=0, implicit=0xFF. */
    put_le32(cmd + 8U, 5000U);
    cmd[56] = WMM_AC_BE;
    cmd[61] = WMI_IMPLICIT_PSTREAM;
    cmd[62] = 0U;
    int rc = wmi_send(WMI_CREATE_PSTREAM_CMDID, cmd, (uint16_t)sizeof(cmd));
    if (rc == WIFI_OK) {
        s_pstream_be_created = 1U;
    }
    return rc;
}

static int wmi_sync_be(void) {
    if (s_pstream_be_created == 0U) {
        return WIFI_OK;
    }
    if (s_st.wmi_data_be_eid >= HTC_ENDPOINT_MAX) {
        return WIFI_ERR_STATE;
    }
    /* Match stock sub_4025660C -> sub_40254EB8:
     * 1) WMI_SYNCHRONIZE_CMDID (0x0004) on WMI_CONTROL_SVC with dataSyncMap = (1 << AC_BE).
     * 2) 6-byte wmi_data_hdr sync marker (info = 0x02) on WMI_DATA_BE_SVC. */
    uint8_t map = (uint8_t)(1U << WMM_AC_BE);
    int rc = wmi_send(WMI_SYNCHRONIZE_CMDID, &map, 1U);
    if (rc != WIFI_OK) {
        return rc;
    }
    uint8_t frame[HTC_HDR_LENGTH + sizeof(struct wmi_data_hdr)];
    wifi_zero(frame, sizeof(frame));
    frame[0] = s_st.wmi_data_be_eid;
    frame[1] = htc_tx_flags();
    put_le16(frame + 2U, (uint16_t)sizeof(struct wmi_data_hdr));
    frame[HTC_HDR_LENGTH + 1U] = WMI_DATA_HDR_MSG_TYPE_SYNC;
    rc = s_ops.mbox_write(s_ops.ctx, 0U, frame, (uint32_t)sizeof(frame));
    if (rc == WIFI_OK) {
        htc_consume_credits((uint32_t)sizeof(frame));
    }
    return rc;
}

/* Return 1 if [start, ie_len) looks like a valid sequence of 802.11 TLVs. */
static int ie_region_looks_valid(const uint8_t *ie, uint32_t start, uint32_t ie_len) {
    if (start + 2U > ie_len) {
        return 0;
    }
    uint32_t off = start;
    uint32_t count = 0U;
    while (off + 2U <= ie_len && count < 4U) {
        uint8_t len = ie[off + 1U];
        off += 2U + len;
        if (off > ie_len) {
            return 0;
        }
        count++;
    }
    return (count > 0U) ? 1 : 0;
}

static void parse_rsn_ie(const uint8_t *p, uint32_t len, uint8_t *out_sec, uint8_t *out_grp) {
    if (len < 2U) {
        return;
    }
    uint32_t off = 2U; /* version (u16le) */
    uint8_t has_wpa2_akm = 0U;
    uint8_t has_sae_akm = 0U;

    /* Group cipher suite (4 bytes: OUI 00:0F:AC + type). */
    if (off + 4U <= len) {
        if (p[off] == 0x00U && p[off + 1U] == 0x0FU && p[off + 2U] == 0xACU) {
            if (p[off + 3U] == 2U) {
                *out_sec |= WIFI_SEC_TKIP;
                *out_grp = WMI_CRYPT_TKIP;
            } else if (p[off + 3U] == 4U) {
                *out_sec |= WIFI_SEC_CCMP;
                *out_grp = WMI_CRYPT_AES;
            }
        }
        off += 4U;
    }

    /* Pairwise cipher suite count + list. */
    if (off + 2U <= len) {
        uint16_t pcnt = get_le16(p + off);
        off += 2U;
        for (uint16_t i = 0U; i < pcnt && off + 4U <= len; i++) {
            if (p[off] == 0x00U && p[off + 1U] == 0x0FU && p[off + 2U] == 0xACU) {
                if (p[off + 3U] == 2U) {
                    *out_sec |= WIFI_SEC_TKIP;
                } else if (p[off + 3U] == 4U) {
                    *out_sec |= WIFI_SEC_CCMP;
                }
            }
            off += 4U;
        }
    }

    /* AKM suite count + list (00:0F:AC:8 = SAE / WPA3; 1/2/6 = WPA2). */
    if (off + 2U <= len) {
        uint16_t acnt = get_le16(p + off);
        off += 2U;
        for (uint16_t i = 0U; i < acnt && off + 4U <= len; i++) {
            if (p[off] == 0x00U && p[off + 1U] == 0x0FU && p[off + 2U] == 0xACU) {
                uint8_t akm = p[off + 3U];
                if (akm == 8U) {
                    has_sae_akm = 1U;
                } else if (akm == 1U || akm == 2U || akm == 6U) {
                    has_wpa2_akm = 1U;
                }
            }
            off += 4U;
        }
    }

    if (has_sae_akm) {
        *out_sec |= WIFI_SEC_WPA3;
    }
    if (has_wpa2_akm || !has_sae_akm) {
        *out_sec |= WIFI_SEC_WPA2;
    }
}

/* Extract SSID (tag 0), RSN/WPA2/WPA3 (tag 48), and WPA1 (tag 221) IEs. */
static uint8_t parse_beacon_ies(const uint8_t *ie, uint32_t ie_len,
                                char *out_ssid, uint8_t *out_sec, uint8_t *out_grp) {
    uint8_t sec = 0U;
    uint8_t grp = 0U;
    uint8_t ssid_len = 0U;
    out_ssid[0] = '\0';

    if (ie_len > WIFI_MAX_IE_SSID_SCAN) {
        ie_len = WIFI_MAX_IE_SSID_SCAN;
    }
    uint32_t off = 0U;
    /* Skip 12-byte 802.11 beacon/probe-resp fixed fields (tsf+intvl+cap) when present. */
    if (ie_len >= 12U && ie_region_looks_valid(ie, 12U, ie_len)) {
        uint16_t cap = get_le16(ie + 10U);
        if ((cap & 0x0010U) != 0U) {
            sec |= WIFI_SEC_PRIVACY;
        }
        off = 12U;
    }
    while (off + 2U <= ie_len) {
        uint8_t id = ie[off];
        uint8_t len = ie[off + 1U];
        off += 2U;
        if (off + len > ie_len) {
            break;
        }
        if (id == 0U && ssid_len == 0U) {
            uint8_t n = (len > ATH6KL_IEEE80211_MAX_SSID_LEN)
                            ? ATH6KL_IEEE80211_MAX_SSID_LEN
                            : len;
            for (uint8_t i = 0U; i < n; i++) {
                uint8_t c = ie[off + i];
                out_ssid[i] = (c >= 0x20U && c <= 0x7EU) ? (char)c : '?';
            }
            out_ssid[n] = '\0';
            ssid_len = n;
        } else if (id == 48U) {
            parse_rsn_ie(ie + off, len, &sec, &grp);
        } else if (id == 221U && len >= 4U &&
                   ie[off] == 0x00U && ie[off + 1U] == 0x50U &&
                   ie[off + 2U] == 0xF2U && ie[off + 3U] == 0x01U) {
            sec |= WIFI_SEC_WPA;
        }
        off += len;
    }

    *out_sec = sec;
    *out_grp = grp;
    return ssid_len;
}

static void bss_upsert(const struct wmi_bss_info_hdr2 *hdr, const uint8_t *ie, uint32_t ie_len) {
    int slot = -1;
    int existing = 0;
    int weakest = 0;
    for (uint32_t i = 0U; i < WIFI_MAX_BSS; i++) {
        if (s_bss[i].valid && wifi_mem_eq(s_bss[i].bssid, hdr->bssid, ATH6KL_ETH_ALEN)) {
            slot = (int)i;
            existing = 1;
            break;
        }
        if (!s_bss[i].valid && slot < 0) {
            slot = (int)i;
        }
        if (s_bss[i].valid && s_bss[i].rssi_dbm < s_bss[weakest].rssi_dbm) {
            weakest = (int)i;
        }
    }
    if (slot < 0) {
        slot = weakest;
    }

    char parsed_ssid[ATH6KL_IEEE80211_MAX_SSID_LEN + 1U];
    uint8_t sec = 0U;
    uint8_t grp = 0U;
    uint8_t slen = parse_beacon_ies(ie, ie_len, parsed_ssid, &sec, &grp);

    struct wifi_bss *b = &s_bss[slot];
    b->valid = 1U;
    b->freq_mhz = hdr->ch;
    b->rssi_dbm = (int16_t)((int32_t)hdr->snr - 95);
    b->frame_type = hdr->frame_type;
    wifi_copy(b->bssid, hdr->bssid, ATH6KL_ETH_ALEN);
    if (!existing) {
        b->ssid_len = slen;
        wifi_copy(b->ssid, parsed_ssid, (size_t)slen + 1U);
        b->sec_flags = sec;
        b->grp_cipher = grp;
    } else {
        if (slen > 0U || b->ssid_len == 0U) {
            b->ssid_len = slen;
            wifi_copy(b->ssid, parsed_ssid, (size_t)slen + 1U);
        }
        b->sec_flags |= sec;
        if (grp != 0U) {
            b->grp_cipher = grp;
        }
    }

    uint32_t cnt = 0U;
    for (uint32_t i = 0U; i < WIFI_MAX_BSS; i++) {
        if (s_bss[i].valid) {
            cnt++;
        }
    }
    s_st.bss_count = cnt;
}

static void handle_wmi_event(const uint8_t *buf, uint32_t len) {
    if (len < sizeof(struct wmi_cmd_hdr)) {
        return;
    }
    uint16_t eid = get_le16(buf);
    const uint8_t *p = buf + sizeof(struct wmi_cmd_hdr);
    uint32_t plen = len - (uint32_t)sizeof(struct wmi_cmd_hdr);
    s_st.rx_events++;
    s_st.last_rx_wmi_id = eid;

    switch (eid) {
        case WMI_READY_EVENTID:
            if (plen >= sizeof(struct wmi_ready_event_2)) {
                s_st.wmi_sw_version = get_le32(p + 0U);
                s_st.wmi_abi_version = get_le32(p + 4U);
                wifi_copy(s_st.mac_addr, p + 8U, ATH6KL_ETH_ALEN);
                s_st.phy_cap = p[14];
                s_st.link_state = WIFI_STATE_WMI_READY;
            }
            break;
        case WMI_REGDOMAIN_EVENTID:
            if (plen >= 4U) {
                s_st.regdomain = get_le32(p);
            }
            break;
        case WMI_BSSINFO_EVENTID:
            if (plen >= sizeof(struct wmi_bss_info_hdr2)) {
                struct wmi_bss_info_hdr2 hdr;
                hdr.ch = get_le16(p + 0U);
                hdr.frame_type = p[2];
                hdr.snr = p[3];
                wifi_copy(hdr.bssid, p + 4U, ATH6KL_ETH_ALEN);
                hdr.ie_mask = get_le16(p + 10U);
                bss_upsert(&hdr, p + sizeof(struct wmi_bss_info_hdr2),
                           plen - (uint32_t)sizeof(struct wmi_bss_info_hdr2));
            }
            break;
        case WMI_SCAN_COMPLETE_EVENTID:
            s_st.scanning = 0U;
            if (s_st.link_state == WIFI_STATE_SCANNING) {
                s_st.link_state = WIFI_STATE_WMI_READY;
            }
            break;
        case WMI_CONNECT_EVENTID:
            if (plen >= sizeof(struct wmi_connect_event_sta)) {
                uint16_t ev_ch = get_le16(p + 0U);
                if (ev_ch != 0U) {
                    s_st.conn_freq_mhz = ev_ch;
                }
                wifi_copy(s_st.conn_bssid, p + 2U, ATH6KL_ETH_ALEN);
                s_st.assoc_ok = 1U;
                if (s_wpa.active == 0U) {
                    s_st.link_state = WIFI_STATE_CONNECTED;
                } else if (s_st.link_state != WIFI_STATE_CONNECTED) {
                    s_st.eapol_state = WIFI_EAPOL_WAIT_M1;
                }
            }
            break;
        case WMI_DISCONNECT_EVENTID:
            if (plen >= sizeof(struct wmi_disconnect_event_hdr)) {
                s_st.last_disconn_reason = p[8];
            }
            s_st.conn_freq_mhz = 0U;
            s_st.conn_rssi_dbm = 0;
            s_st.conn_ssid[0] = '\0';
            wifi_zero(s_st.conn_bssid, sizeof(s_st.conn_bssid));
            s_st.assoc_ok = 0U;
            s_st.scanning = 0U;
            s_st.key_ptk_ok = 0U;
            s_st.key_gtk_ok = 0U;
            s_st.power_mode = 0U;
            s_st.eapol_state = WIFI_EAPOL_NONE;
            s_pstream_be_created = 0U;
            s_wpa.active = 0U;
            s_wpa.ptk_valid = 0U;
            if (s_st.link_state == WIFI_STATE_CONNECTED ||
                s_st.link_state == WIFI_STATE_CONNECTING) {
                s_st.link_state = WIFI_STATE_WMI_READY;
            }
            break;
        case WMI_CMDERROR_EVENTID:
            if (plen >= sizeof(struct wmi_cmd_error_event)) {
                s_st.last_wmi_err_cmd = get_le16(p + 0U);
                s_st.last_wmi_err_code = p[2];
            }
            break;
        default:
            break;
    }
}

void wifi_set_eth_rx_cb(wifi_eth_rx_cb_t cb, void *ctx) {
    s_eth_rx_cb = cb;
    s_eth_rx_ctx = ctx;
}

#ifdef CATFISHOS_HOST_TEST
void wifi_wpa_set_snonce_override(const uint8_t *snonce32) {
    if (snonce32 == NULL) {
        s_snonce_override_set = 0U;
        wifi_zero(s_snonce_override, sizeof(s_snonce_override));
    } else {
        wifi_copy(s_snonce_override, snonce32, WIFI_WPA_NONCE_LEN);
        s_snonce_override_set = 1U;
    }
}
#endif

static void generate_snonce(uint8_t out[WIFI_WPA_NONCE_LEN]) {
#ifdef CATFISHOS_HOST_TEST
    if (s_snonce_override_set != 0U) {
        wifi_copy(out, s_snonce_override, WIFI_WPA_NONCE_LEN);
        return;
    }
#endif
    uint8_t seed[ATH6KL_ETH_ALEN + ATH6KL_ETH_ALEN + WIFI_WPA_NONCE_LEN + 8U];
    wifi_copy(seed + 0U, s_st.mac_addr, ATH6KL_ETH_ALEN);
    wifi_copy(seed + 6U, s_st.conn_bssid, ATH6KL_ETH_ALEN);
    wifi_copy(seed + 12U, s_wpa.anonce, WIFI_WPA_NONCE_LEN);
    s_snonce_ctr++;
    put_le32(seed + 44U, s_snonce_ctr);
    put_le32(seed + 48U, s_st.rx_events ^ (s_st.tx_cmds << 16) ^ 0x5A3CC3A5U);

    uint8_t h0[WIFI_WPA_SHA1_LEN];
    uint8_t h1[WIFI_WPA_SHA1_LEN];
    wifi_sha1(seed, sizeof(seed), h0);
    put_le32(seed + 44U, s_snonce_ctr + 0x9E3779B9U);
    wifi_sha1(seed, sizeof(seed), h1);
    wifi_copy(out, h0, WIFI_WPA_SHA1_LEN);
    wifi_copy(out + WIFI_WPA_SHA1_LEN, h1, WIFI_WPA_NONCE_LEN - WIFI_WPA_SHA1_LEN);
}

int wifi_set_appie(uint8_t mgmt_frm_type, const uint8_t *ie, uint8_t ie_len) {
    if (s_st.link_state < WIFI_STATE_WMI_READY) {
        return WIFI_ERR_STATE;
    }
    if (ie_len > 200U || (ie_len > 0U && ie == NULL)) {
        return WIFI_ERR_INVAL;
    }
    uint8_t body[sizeof(struct wmi_set_appie_hdr) + 200U];
    body[0] = mgmt_frm_type;
    body[1] = ie_len;
    if (ie_len > 0U) {
        wifi_copy(body + sizeof(struct wmi_set_appie_hdr), ie, ie_len);
    }
    return wmi_send(WMI_SET_APPIE_CMDID, body,
                    (uint16_t)(sizeof(struct wmi_set_appie_hdr) + ie_len));
}

int wifi_add_cipher_key(uint8_t key_idx, uint8_t key_type, uint8_t key_usage,
                        const uint8_t *key, uint8_t key_len,
                        const uint8_t rsc[8], const uint8_t mac[ATH6KL_ETH_ALEN]) {
    if (s_st.link_state < WIFI_STATE_WMI_READY) {
        return WIFI_ERR_STATE;
    }
    if (key == NULL || key_len == 0U || key_len > 32U || key_idx > 3U) {
        return WIFI_ERR_INVAL;
    }
    uint8_t body[sizeof(struct wmi_add_cipher_key_cmd)];
    wifi_zero(body, sizeof(body));
    body[0] = key_idx;
    body[1] = key_type;
    body[2] = key_usage;
    body[3] = key_len;
    if (rsc != NULL) {
        wifi_copy(body + 4U, rsc, 8U);
    }
    wifi_copy(body + 12U, key, key_len);
    body[44] = WMI_KEY_OP_INIT_VAL;
    if (mac != NULL) {
        wifi_copy(body + 45U, mac, ATH6KL_ETH_ALEN);
    }
    /* Match stock siwencodeext (0x41369EB0) -> wmi_addKey_cmd (0x40253788):
     * SYNC_BEFORE_WMIFLAG (sub_4025660C) flushes pending data frames (e.g. cleartext M4)
     * before installing cipher keys on the target. */
    int rc = wmi_sync_be();
    if (rc != WIFI_OK) {
        return rc;
    }
    return wmi_send(WMI_ADD_CIPHER_KEY_CMDID, body, (uint16_t)sizeof(body));
}

int wifi_send_eth_frame(const uint8_t dst[ATH6KL_ETH_ALEN], uint16_t ethertype,
                        const uint8_t *payload, uint16_t len) {
    if (s_ops.mbox_write == NULL) {
        return WIFI_ERR_NO_HW;
    }
    if (s_st.wmi_data_be_eid >= HTC_ENDPOINT_MAX) {
        return WIFI_ERR_STATE;
    }
    if (dst == NULL || (len > 0U && payload == NULL)) {
        return WIFI_ERR_INVAL;
    }
    uint32_t dot3_hdr_len = 22U; /* dst(6)+src(6)+len(2)+LLC/SNAP(6)+ethertype(2) */
    uint32_t wmi_len = sizeof(struct wmi_data_hdr) + dot3_hdr_len + len;
    if (HTC_HDR_LENGTH + wmi_len > sizeof(s_tx_buf)) {
        return WIFI_ERR_INVAL;
    }

    if (s_pstream_be_created == 0U) {
        int prc = wmi_create_pstream_be();
        if (prc != WIFI_OK) {
            return prc;
        }
    }

    uint32_t total_len = HTC_HDR_LENGTH + wmi_len;
    s_tx_buf[0] = s_st.wmi_data_be_eid;
    s_tx_buf[1] = htc_tx_flags();
    put_le16(s_tx_buf + 2U, (uint16_t)wmi_len);
    s_tx_buf[4] = 0U;
    s_tx_buf[5] = 0U;

    uint8_t *w = s_tx_buf + HTC_HDR_LENGTH;
    wifi_zero(w, sizeof(struct wmi_data_hdr));

    uint8_t *f = w + sizeof(struct wmi_data_hdr);
    wifi_copy(f + 0U, dst, ATH6KL_ETH_ALEN);
    wifi_copy(f + 6U, s_st.mac_addr, ATH6KL_ETH_ALEN);
    put_be16(f + 12U, (uint16_t)(len + 8U));
    f[14] = 0xAAU; f[15] = 0xAAU; f[16] = 0x03U;
    f[17] = 0x00U; f[18] = 0x00U; f[19] = 0x00U;
    put_be16(f + 20U, ethertype);
    if (len > 0U) {
        wifi_copy(f + 22U, payload, len);
    }

    int rc = s_ops.mbox_write(s_ops.ctx, 0U, s_tx_buf, total_len);
    if (rc == WIFI_OK) {
        htc_consume_credits(total_len);
        s_st.data_tx_frames++;
    }
    return rc;
}

static int install_gtk_key(uint8_t gtk_id, const uint8_t *gtk, uint8_t gtk_len,
                           const uint8_t rsc[8]) {
    /* Match stock siwencodeext (0x41369E48..0x41369E54 -> sub_40DFBF84 -> 0x40049DB8):
     * group key_mac_addr is zero-filled (00:00:00:00:00:00). */
    static const uint8_t zero_mac[ATH6KL_ETH_ALEN] = { 0U };
    uint8_t key_type = (gtk_len == 32U) ? WMI_CRYPT_TKIP : WMI_CRYPT_AES;
    return wifi_add_cipher_key(gtk_id, key_type, WMI_KEY_USAGE_GROUP,
                               gtk, gtk_len, rsc, zero_mac);
}

static int wifi_ct_eq(const uint8_t *a, const uint8_t *b, size_t n) {
    uint8_t diff = 0U;
    for (size_t i = 0U; i < n; i++) {
        diff |= (uint8_t)(a[i] ^ b[i]);
    }
    return (diff == 0U) ? 1 : 0;
}

static int verify_eapol_mic(uint8_t *frame, uint32_t frame_len, const uint8_t kck[16]) {
    uint8_t rx_mic[16];
    wifi_copy(rx_mic, frame + 81U, 16U);
    wifi_zero(frame + 81U, 16U);
    uint8_t calc[WIFI_WPA_SHA1_LEN];
    wifi_hmac_sha1(kck, 16U, frame, frame_len, calc);
    wifi_copy(frame + 81U, rx_mic, 16U);
    return wifi_ct_eq(rx_mic, calc, 16U);
}

static void handle_eapol_rx(const uint8_t src_mac[ATH6KL_ETH_ALEN],
                            const uint8_t *payload, uint32_t len) {
    if (s_wpa.active == 0U || len < EAPOL_KEY_HDR_LEN || len > sizeof(s_eapol_buf)) {
        return;
    }
    uint8_t ver = payload[0];
    uint8_t ptype = payload[1];
    uint16_t body_len = get_be16(payload + 2U);
    if ((ver != 1U && ver != 2U) || ptype != 3U) {
        return;
    }
    uint32_t frame_len = 4U + (uint32_t)body_len;
    if (frame_len < EAPOL_KEY_HDR_LEN || frame_len > len) {
        return;
    }
    if (payload[4] != 2U) { /* RSN Key Descriptor Type = 2 */
        return;
    }

    /* Copy out of s_rx_buf before any TX call reuses transport buffers. */
    wifi_copy(s_eapol_buf, payload, frame_len);
    uint8_t peer_mac[ATH6KL_ETH_ALEN];
    wifi_copy(peer_mac, src_mac, ATH6KL_ETH_ALEN);
    if (wifi_mem_eq(s_st.conn_bssid, "\0\0\0\0\0\0", ATH6KL_ETH_ALEN)) {
        wifi_copy(s_st.conn_bssid, peer_mac, ATH6KL_ETH_ALEN);
    }

    uint16_t key_info = get_be16(s_eapol_buf + 5U);
    uint8_t desc_ver = (uint8_t)(key_info & 0x0007U);
    uint8_t replay[8];
    uint8_t nonce[WIFI_WPA_NONCE_LEN];
    uint8_t rsc[8];
    wifi_copy(replay, s_eapol_buf + 9U, 8U);
    wifi_copy(nonce, s_eapol_buf + 17U, WIFI_WPA_NONCE_LEN);
    wifi_copy(rsc, s_eapol_buf + 65U, 8U);
    uint16_t kd_len = get_be16(s_eapol_buf + 97U);
    if ((uint32_t)EAPOL_KEY_HDR_LEN + kd_len > frame_len) {
        return;
    }

    s_st.eapol_rx_count++;

    /* Message 1/4: Pairwise=1, Ack=1, MIC=0, Install=0 */
    if ((key_info & (EAPOL_KEY_TYPE_PAIRWISE | EAPOL_KEY_ACK)) ==
            (EAPOL_KEY_TYPE_PAIRWISE | EAPOL_KEY_ACK) &&
        (key_info & (EAPOL_KEY_MIC | EAPOL_KEY_INSTALL)) == 0U) {
        wifi_copy(s_wpa.anonce, nonce, WIFI_WPA_NONCE_LEN);
        generate_snonce(s_wpa.snonce);
        wifi_wpa_prf384(s_wpa.pmk, s_st.conn_bssid, s_st.mac_addr,
                        s_wpa.anonce, s_wpa.snonce, s_wpa.ptk);
        s_wpa.ptk_valid = 1U;

        uint8_t m2[EAPOL_KEY_HDR_LEN + WIFI_WPA_RSN_IE_LEN];
        wifi_zero(m2, sizeof(m2));
        m2[0] = 1U;
        m2[1] = 3U;
        put_be16(m2 + 2U, (uint16_t)(sizeof(m2) - 4U));
        m2[4] = 2U;
        put_be16(m2 + 5U, (uint16_t)(desc_ver | EAPOL_KEY_TYPE_PAIRWISE | EAPOL_KEY_MIC));
        put_be16(m2 + 7U, 0U);
        wifi_copy(m2 + 9U, replay, 8U);
        wifi_copy(m2 + 17U, s_wpa.snonce, WIFI_WPA_NONCE_LEN);
        put_be16(m2 + 97U, WIFI_WPA_RSN_IE_LEN);
        wifi_copy(m2 + EAPOL_KEY_HDR_LEN, s_wpa.rsn_ie, WIFI_WPA_RSN_IE_LEN);

        uint8_t mic[WIFI_WPA_SHA1_LEN];
        wifi_hmac_sha1(s_wpa.ptk, 16U, m2, sizeof(m2), mic);
        wifi_copy(m2 + 81U, mic, 16U);

        if (wifi_send_eth_frame(s_st.conn_bssid, WMI_ETH_P_EAPOL,
                                m2, (uint16_t)sizeof(m2)) == WIFI_OK) {
            s_st.eapol_tx_count++;
            s_st.eapol_state = WIFI_EAPOL_M2_SENT;
        } else {
            s_st.eapol_state = WIFI_EAPOL_ERR;
        }
        return;
    }

    /* Message 3/4: Pairwise=1, Ack=1, MIC=1, Install=1 */
    if ((key_info & (EAPOL_KEY_TYPE_PAIRWISE | EAPOL_KEY_ACK |
                     EAPOL_KEY_MIC | EAPOL_KEY_INSTALL)) ==
            (EAPOL_KEY_TYPE_PAIRWISE | EAPOL_KEY_ACK |
             EAPOL_KEY_MIC | EAPOL_KEY_INSTALL)) {
        if (s_wpa.ptk_valid == 0U ||
            !wifi_mem_eq(nonce, s_wpa.anonce, WIFI_WPA_NONCE_LEN)) {
            return;
        }
        if (!verify_eapol_mic(s_eapol_buf, frame_len, s_wpa.ptk)) {
            s_st.eapol_state = WIFI_EAPOL_ERR;
            return;
        }

        uint8_t has_gtk = 0U;
        uint8_t gtk_id = 0U;
        uint8_t gtk_len = 0U;
        uint8_t gtk[WIFI_WPA_GTK_MAX_LEN];
        wifi_zero(gtk, sizeof(gtk));
        if ((key_info & EAPOL_KEY_ENCRYPTED_DATA) != 0U &&
            kd_len >= 24U && (kd_len & 7U) == 0U &&
            (uint32_t)(kd_len - 8U) <= sizeof(s_eapol_unwrapped)) {
            size_t n_blk = (size_t)(kd_len / 8U) - 1U;
            if (wifi_aes128_unwrap(s_wpa.ptk + 16U, s_eapol_buf + EAPOL_KEY_HDR_LEN,
                                   n_blk, s_eapol_unwrapped) != 0) {
                s_st.eapol_state = WIFI_EAPOL_ERR;
                return;
            }
            if (wifi_wpa_parse_gtk_kde(s_eapol_unwrapped, n_blk * 8U,
                                       &gtk_id, gtk, &gtk_len) == 0) {
                has_gtk = 1U;
            }
        }

        /* Send Message 4/4 unencrypted BEFORE installing pairwise PTK. */
        uint8_t m4[EAPOL_KEY_HDR_LEN];
        wifi_zero(m4, sizeof(m4));
        m4[0] = 1U;
        m4[1] = 3U;
        put_be16(m4 + 2U, (uint16_t)(sizeof(m4) - 4U));
        m4[4] = 2U;
        put_be16(m4 + 5U, (uint16_t)(desc_ver | EAPOL_KEY_TYPE_PAIRWISE |
                                     EAPOL_KEY_MIC | EAPOL_KEY_SECURE));
        wifi_copy(m4 + 9U, replay, 8U);

        uint8_t mic[WIFI_WPA_SHA1_LEN];
        wifi_hmac_sha1(s_wpa.ptk, 16U, m4, sizeof(m4), mic);
        wifi_copy(m4 + 81U, mic, 16U);

        if (wifi_send_eth_frame(s_st.conn_bssid, WMI_ETH_P_EAPOL,
                                m4, (uint16_t)sizeof(m4)) != WIFI_OK) {
            s_st.eapol_state = WIFI_EAPOL_ERR;
            return;
        }
        s_st.eapol_tx_count++;

        static const uint8_t zero_rsc[8] = { 0U };
        int ptk_rc = wifi_add_cipher_key(0U, WMI_CRYPT_AES, WMI_KEY_USAGE_PAIRWISE,
                                         s_wpa.ptk + 32U, 16U, zero_rsc,
                                         s_st.conn_bssid);
        if (ptk_rc == WIFI_OK) {
            s_st.key_ptk_ok = 1U;
        }
        int gtk_rc = WIFI_OK;
        if (has_gtk != 0U) {
            gtk_rc = install_gtk_key(gtk_id, gtk, gtk_len, rsc);
            if (gtk_rc == WIFI_OK) {
                s_st.key_gtk_ok = 1U;
            }
        }
        if (ptk_rc != WIFI_OK || gtk_rc != WIFI_OK) {
            s_st.eapol_state = WIFI_EAPOL_ERR;
            return;
        }
        s_st.assoc_ok = 1U;
        s_st.eapol_state = WIFI_EAPOL_DONE;
        s_st.link_state = WIFI_STATE_CONNECTED;
        return;
    }

    /* Group Key Message 1/2: Pairwise=0, Ack=1, MIC=1, Secure=1, Encrypted=1 */
    if ((key_info & (EAPOL_KEY_TYPE_PAIRWISE | EAPOL_KEY_ACK | EAPOL_KEY_MIC |
                     EAPOL_KEY_SECURE | EAPOL_KEY_ENCRYPTED_DATA)) ==
            (EAPOL_KEY_ACK | EAPOL_KEY_MIC | EAPOL_KEY_SECURE | EAPOL_KEY_ENCRYPTED_DATA)) {
        if (s_wpa.ptk_valid == 0U || kd_len < 24U || (kd_len & 7U) != 0U ||
            (uint32_t)(kd_len - 8U) > sizeof(s_eapol_unwrapped)) {
            return;
        }
        if (!verify_eapol_mic(s_eapol_buf, frame_len, s_wpa.ptk)) {
            s_st.eapol_state = WIFI_EAPOL_ERR;
            return;
        }
        size_t n_blk = (size_t)(kd_len / 8U) - 1U;
        if (wifi_aes128_unwrap(s_wpa.ptk + 16U, s_eapol_buf + EAPOL_KEY_HDR_LEN,
                               n_blk, s_eapol_unwrapped) != 0) {
            s_st.eapol_state = WIFI_EAPOL_ERR;
            return;
        }
        uint8_t gtk_id = 0U;
        uint8_t gtk_len = 0U;
        uint8_t gtk[WIFI_WPA_GTK_MAX_LEN];
        wifi_zero(gtk, sizeof(gtk));
        if (wifi_wpa_parse_gtk_kde(s_eapol_unwrapped, n_blk * 8U,
                                   &gtk_id, gtk, &gtk_len) != 0) {
            return;
        }

        uint8_t g2[EAPOL_KEY_HDR_LEN];
        wifi_zero(g2, sizeof(g2));
        g2[0] = 1U;
        g2[1] = 3U;
        put_be16(g2 + 2U, (uint16_t)(sizeof(g2) - 4U));
        g2[4] = 2U;
        put_be16(g2 + 5U, (uint16_t)(desc_ver | EAPOL_KEY_MIC | EAPOL_KEY_SECURE));
        wifi_copy(g2 + 9U, replay, 8U);

        uint8_t mic[WIFI_WPA_SHA1_LEN];
        wifi_hmac_sha1(s_wpa.ptk, 16U, g2, sizeof(g2), mic);
        wifi_copy(g2 + 81U, mic, 16U);

        if (wifi_send_eth_frame(s_st.conn_bssid, WMI_ETH_P_EAPOL,
                                g2, (uint16_t)sizeof(g2)) != WIFI_OK) {
            s_st.eapol_state = WIFI_EAPOL_ERR;
            return;
        }
        s_st.eapol_tx_count++;
        if (install_gtk_key(gtk_id, gtk, gtk_len, rsc) == WIFI_OK) {
            s_st.key_gtk_ok = 1U;
        } else {
            s_st.eapol_state = WIFI_EAPOL_ERR;
        }
    }
}

static void handle_wmi_data(const uint8_t *buf, uint32_t len) {
    if (len < sizeof(struct wmi_data_hdr)) {
        return;
    }
    uint16_t info2 = get_le16(buf + 2U);
    uint8_t meta_ver = (uint8_t)(info2 >> 13);
    uint32_t off = sizeof(struct wmi_data_hdr);
    /* Match stock CODE sub_402550AC + caller pull (v20==1 -> 6 B, v20==2 -> 3 B). */
    if (meta_ver == 1U) {
        off += 6U;
    } else if (meta_ver == 2U) {
        off += 3U;
    }
    if (off + 14U > len) {
        return;
    }

    const uint8_t *f = buf + off;
    uint32_t rem = len - off;
    const uint8_t *dst_mac = f + 0U;
    const uint8_t *src_mac = f + 6U;
    uint16_t ethertype = 0U;
    const uint8_t *payld = NULL;
    uint32_t plen = 0U;

    if (rem >= 22U &&
        f[14] == 0xAAU && f[15] == 0xAAU && f[16] == 0x03U &&
        f[17] == 0x00U && f[18] == 0x00U && f[19] == 0x00U) {
        ethertype = get_be16(f + 20U);
        payld = f + 22U;
        plen = rem - 22U;
    } else {
        ethertype = get_be16(f + 12U);
        payld = f + 14U;
        plen = rem - 14U;
    }

    s_st.data_rx_frames++;
    s_st.last_rx_ethertype = ethertype;
    if (ethertype == WMI_ETH_P_EAPOL) {
        handle_eapol_rx(src_mac, payld, plen);
    } else if (s_eth_rx_cb != NULL && plen <= 0xFFFFU) {
        s_eth_rx_cb(src_mac, dst_mac, ethertype, payld, (uint16_t)plen, s_eth_rx_ctx);
    }
}

int wifi_poll(uint32_t max_frames) {
    if (s_ops.mbox_read == NULL) {
        return WIFI_ERR_NO_HW;
    }
    uint32_t processed = 0U;
    while (processed < max_frames) {
        uint32_t got = 0U;
        int rc = s_ops.mbox_read(s_ops.ctx, 0U, s_rx_buf, (uint32_t)sizeof(s_rx_buf), &got);
        if (rc == WIFI_ERR_TIMEOUT) {
            break;
        }
        if (rc != WIFI_OK) {
            return rc;
        }
        if (got < HTC_HDR_LENGTH) {
            break;
        }
        uint8_t eid = s_rx_buf[0];
        uint8_t flags = s_rx_buf[1];
        uint16_t payld_len = get_le16(s_rx_buf + 2U);
        if ((uint32_t)payld_len + HTC_HDR_LENGTH > got) {
            return WIFI_ERR_PROTO;
        }
        uint32_t data_len = payld_len;
        if ((flags & HTC_FLG_RX_TRAILER) != 0U) {
            uint8_t tlen = s_rx_buf[4];
            if (tlen > data_len) {
                return WIFI_ERR_PROTO;
            }
            data_len -= tlen;
            htc_parse_trailer(s_rx_buf + HTC_HDR_LENGTH + data_len, tlen);
        }
        if (eid == s_st.wmi_ctrl_eid) {
            handle_wmi_event(s_rx_buf + HTC_HDR_LENGTH, data_len);
        } else if (eid != 0xFFU &&
                   (eid == s_st.wmi_data_be_eid || eid == s_st.wmi_data_bk_eid ||
                    eid == s_st.wmi_data_vi_eid || eid == s_st.wmi_data_vo_eid)) {
            handle_wmi_data(s_rx_buf + HTC_HDR_LENGTH, data_len);
        }
        processed++;
    }
    return (int)processed;
}

int wifi_scan_ssid(uint8_t scan_type, const char *ssid) {
    if (s_st.link_state < WIFI_STATE_WMI_READY) {
        return WIFI_ERR_STATE;
    }
    size_t slen = 0U;
    if (ssid != NULL && ssid[0] != '\0') {
        slen = wifi_strnlen(ssid, ATH6KL_IEEE80211_MAX_SSID_LEN + 1U);
        if (slen > ATH6KL_IEEE80211_MAX_SSID_LEN) {
            return WIFI_ERR_INVAL;
        }
    }

    wifi_zero(s_bss, sizeof(s_bss));
    s_st.bss_count = 0U;

    /* 1. WMI_SET_SCAN_PARAMS_CMDID (20 B, stock sub_40255E30 field order). */
    uint8_t params[sizeof(struct wmi_scan_params_cmd)];
    wifi_zero(params, sizeof(params));
    put_le16(params + 0U, 0U);      /* fg_start_period */
    put_le16(params + 2U, 0U);      /* fg_end_period */
    put_le16(params + 4U, 0xFFFFU); /* bg_period (disabled) */
    put_le16(params + 6U, 60U);     /* minact_chdwell_time (ms) */
    put_le16(params + 8U, 120U);    /* maxact_chdwell_time (ms) */
    params[10] = 3U;                /* short_scan_ratio */
    params[11] = WMI_SCAN_CTRL_DEFAULT;
    put_le16(params + 12U, 150U);   /* pas_chdwell_time (ms) */
    put_le16(params + 14U, 0U);     /* max_dfsch_act_time */
    put_le32(params + 16U, 0U);     /* maxact_scan_per_ssid */
    int rc = wmi_send(WMI_SET_SCAN_PARAMS_CMDID, params, (uint16_t)sizeof(params));
    if (rc != WIFI_OK) {
        return rc;
    }

    /* 2. WMI_SET_PROBED_SSID_CMDID (35 B, stock sub_40255AFC): clear slot 1, set slot 0. */
    uint8_t probe[sizeof(struct wmi_probed_ssid_cmd)];
    wifi_zero(probe, sizeof(probe));
    probe[0] = 1U;
    probe[1] = WMI_PROBED_SSID_DISABLE;
    rc = wmi_send(WMI_SET_PROBED_SSID_CMDID, probe, (uint16_t)sizeof(probe));
    if (rc != WIFI_OK) {
        return rc;
    }

    wifi_zero(probe, sizeof(probe));
    probe[0] = 0U;
    if (slen > 0U) {
        probe[1] = WMI_PROBED_SSID_SPECIFIC;
        probe[2] = (uint8_t)slen;
        wifi_copy(probe + 3U, ssid, slen);
    } else {
        probe[1] = WMI_PROBED_SSID_ANY;
        probe[2] = 0U;
    }
    rc = wmi_send(WMI_SET_PROBED_SSID_CMDID, probe, (uint16_t)sizeof(probe));
    if (rc != WIFI_OK) {
        return rc;
    }

    /* 3. WMI_SET_BSS_FILTER_CMDID (8 B, stock sub_40253DD8). */
    uint8_t filter[sizeof(struct wmi_bss_filter_cmd)];
    wifi_zero(filter, sizeof(filter));
    filter[0] = WMI_ALL_BSS_FILTER;
    rc = wmi_send(WMI_SET_BSS_FILTER_CMDID, filter, (uint16_t)sizeof(filter));
    if (rc != WIFI_OK) {
        return rc;
    }

    /* 4. WMI_START_SCAN_CMDID (20 B, stock sub_40256560). */
    uint8_t cmd[sizeof(struct wmi_start_scan_cmd)];
    wifi_zero(cmd, sizeof(cmd));
    put_le32(cmd + 0U, 1U); /* force_fg_scan */
    cmd[16] = (scan_type == WMI_SHORT_SCAN) ? WMI_SHORT_SCAN : WMI_LONG_SCAN;
    cmd[17] = 0U; /* all channels */
    rc = wmi_send(WMI_START_SCAN_CMDID, cmd, (uint16_t)sizeof(cmd));
    if (rc != WIFI_OK) {
        return rc;
    }
    s_st.scanning = 1U;
    if (s_st.link_state == WIFI_STATE_WMI_READY) {
        s_st.link_state = WIFI_STATE_SCANNING;
    }
    return WIFI_OK;
}

int wifi_scan(uint8_t scan_type) {
    return wifi_scan_ssid(scan_type, NULL);
}

static const struct wifi_bss *find_bss_by_ssid(const char *ssid, size_t slen) {
    const struct wifi_bss *best = NULL;
    for (uint32_t i = 0U; i < WIFI_MAX_BSS; i++) {
        if (s_bss[i].valid && s_bss[i].ssid_len == slen &&
            wifi_mem_eq(s_bss[i].ssid, ssid, slen)) {
            if (best == NULL || s_bss[i].rssi_dbm > best->rssi_dbm) {
                best = &s_bss[i];
            }
        }
    }
    return best;
}

static int wifi_connect_common(const char *ssid, uint16_t freq_mhz,
                               const uint8_t *bssid,
                               uint8_t auth_mode, uint8_t prwise_cipher,
                               uint8_t grp_cipher, uint32_t ctrl_flags) {
    if (ssid == NULL) {
        return WIFI_ERR_INVAL;
    }
    if (s_st.link_state < WIFI_STATE_WMI_READY) {
        return WIFI_ERR_STATE;
    }
    size_t slen = wifi_strnlen(ssid, ATH6KL_IEEE80211_MAX_SSID_LEN + 1U);
    if (slen == 0U || slen > ATH6KL_IEEE80211_MAX_SSID_LEN) {
        return WIFI_ERR_INVAL;
    }

    s_st.last_wmi_err_cmd = 0U;
    s_st.last_wmi_err_code = 0U;
    s_st.last_disconn_reason = 0U;
    s_st.assoc_ok = 0U;
    s_st.scanning = 0U;
    s_st.eapol_rx_count = 0U;
    s_st.eapol_tx_count = 0U;
    s_st.key_ptk_ok = 0U;
    s_st.key_gtk_ok = 0U;
    s_pstream_be_created = 0U;
    wifi_copy(s_st.conn_ssid, ssid, slen);
    s_st.conn_ssid[slen] = '\0';
    s_st.conn_freq_mhz = freq_mhz;
    const struct wifi_bss *cbss = find_bss_by_ssid(ssid, slen);
    s_st.conn_rssi_dbm = (cbss != NULL) ? cbss->rssi_dbm : 0;

    uint8_t cmd[sizeof(struct wmi_connect_cmd)];
    wifi_zero(cmd, sizeof(cmd));
    cmd[0] = WMI_INFRA_NETWORK;
    cmd[1] = WMI_OPEN_AUTH;
    cmd[2] = auth_mode;
    cmd[3] = prwise_cipher;
    cmd[4] = 0U;
    cmd[5] = grp_cipher;
    cmd[6] = 0U;
    cmd[7] = (uint8_t)slen;
    wifi_copy(cmd + 8U, ssid, slen);
    put_le16(cmd + 40U, freq_mhz);
    if (bssid != NULL) {
        wifi_copy(cmd + 42U, bssid, ATH6KL_ETH_ALEN);
    }
    put_le32(cmd + 48U, ctrl_flags);

    int rc = wmi_send(WMI_CONNECT_CMDID, cmd, (uint16_t)sizeof(cmd));
    if (rc == WIFI_OK) {
        s_st.link_state = WIFI_STATE_CONNECTING;
    }
    return rc;
}

int wifi_set_passphrase(const char *ssid, const char *passphrase) {
    if (ssid == NULL || passphrase == NULL) {
        return WIFI_ERR_INVAL;
    }
    if (s_st.link_state < WIFI_STATE_WMI_READY) {
        return WIFI_ERR_STATE;
    }
    size_t slen = wifi_strnlen(ssid, ATH6KL_IEEE80211_MAX_SSID_LEN + 1U);
    size_t plen = wifi_strnlen(passphrase, ATH6KL_MAX_PASSPHRASE_LEN + 1U);
    if (slen == 0U || slen > ATH6KL_IEEE80211_MAX_SSID_LEN ||
        plen < 8U || plen > ATH6KL_MAX_PASSPHRASE_LEN) {
        return WIFI_ERR_INVAL;
    }

    uint8_t cmd[sizeof(struct wmi_set_passphrase_cmd)];
    wifi_zero(cmd, sizeof(cmd));
    wifi_copy(cmd + 0U, ssid, slen);
    wifi_copy(cmd + ATH6KL_IEEE80211_MAX_SSID_LEN, passphrase, plen);
    cmd[ATH6KL_IEEE80211_MAX_SSID_LEN + ATH6KL_MAX_PASSPHRASE_LEN] = (uint8_t)slen;
    cmd[ATH6KL_IEEE80211_MAX_SSID_LEN + ATH6KL_MAX_PASSPHRASE_LEN + 1U] = (uint8_t)plen;
    return wmi_send(WMI_SET_PASSPHRASE_CMDID, cmd, (uint16_t)sizeof(cmd));
}

static int send_bss_filter_none(void) {
    uint8_t filter[sizeof(struct wmi_bss_filter_cmd)];
    wifi_zero(filter, sizeof(filter));
    filter[0] = WMI_NONE_BSS_FILTER;
    return wmi_send(WMI_SET_BSS_FILTER_CMDID, filter, (uint16_t)sizeof(filter));
}

int wifi_connect_open(const char *ssid, uint16_t freq_mhz) {
    if (ssid == NULL) {
        return WIFI_ERR_INVAL;
    }
    if (s_st.link_state < WIFI_STATE_WMI_READY) {
        return WIFI_ERR_STATE;
    }
    const uint8_t *bssid = NULL;
    size_t slen = wifi_strnlen(ssid, ATH6KL_IEEE80211_MAX_SSID_LEN + 1U);
    const struct wifi_bss *bss = find_bss_by_ssid(ssid, slen);
    if (bss != NULL) {
        if (freq_mhz == 0U) {
            freq_mhz = bss->freq_mhz;
        }
        bssid = bss->bssid;
    }
    wifi_zero(&s_wpa, sizeof(s_wpa));
    s_st.eapol_state = WIFI_EAPOL_NONE;
    int rc = send_bss_filter_none();
    if (rc != WIFI_OK) {
        return rc;
    }
    rc = wifi_set_appie(WMI_FRAME_ASSOC_REQ, NULL, 0U);
    if (rc != WIFI_OK) {
        return rc;
    }
    return wifi_connect_common(ssid, freq_mhz, bssid, WMI_NONE_AUTH,
                               WMI_CRYPT_NONE, WMI_CRYPT_NONE,
                               WMI_CONNECT_IGNORE_WPAx_GROUP_CIPHER);
}

int wifi_connect_wpa2_psk(const char *ssid, uint16_t freq_mhz) {
    if (ssid == NULL) {
        return WIFI_ERR_INVAL;
    }
    if (s_st.link_state < WIFI_STATE_WMI_READY) {
        return WIFI_ERR_STATE;
    }
    uint8_t grp = WMI_CRYPT_AES;
    const uint8_t *bssid = NULL;
    size_t slen = wifi_strnlen(ssid, ATH6KL_IEEE80211_MAX_SSID_LEN + 1U);
    const struct wifi_bss *bss = find_bss_by_ssid(ssid, slen);
    if (bss != NULL) {
        if (freq_mhz == 0U) {
            freq_mhz = bss->freq_mhz;
        }
        if (bss->grp_cipher == WMI_CRYPT_TKIP || bss->grp_cipher == WMI_CRYPT_AES) {
            grp = bss->grp_cipher;
        }
        bssid = bss->bssid;
    }
    wifi_zero(&s_wpa, sizeof(s_wpa));
    wifi_wpa_build_rsn_ie(grp, s_wpa.rsn_ie);
    s_st.eapol_state = WIFI_EAPOL_NONE;
    int rc = send_bss_filter_none();
    if (rc != WIFI_OK) {
        return rc;
    }
    rc = wifi_set_appie(WMI_FRAME_ASSOC_REQ, s_wpa.rsn_ie, WIFI_WPA_RSN_IE_LEN);
    if (rc != WIFI_OK) {
        return rc;
    }
    return wifi_connect_common(ssid, freq_mhz, bssid, WMI_WPA2_PSK_AUTH,
                               WMI_CRYPT_AES, grp,
                               WMI_CONNECT_IGNORE_WPAx_GROUP_CIPHER);
}

int wifi_connect_wpa2_psk_passphrase(const char *ssid, const char *passphrase, uint16_t freq_mhz) {
    if (ssid == NULL || passphrase == NULL) {
        return WIFI_ERR_INVAL;
    }
    if (s_st.link_state < WIFI_STATE_WMI_READY) {
        return WIFI_ERR_STATE;
    }
    size_t slen = wifi_strnlen(ssid, ATH6KL_IEEE80211_MAX_SSID_LEN + 1U);
    size_t plen = wifi_strnlen(passphrase, ATH6KL_MAX_PASSPHRASE_LEN + 1U);
    if (slen == 0U || slen > ATH6KL_IEEE80211_MAX_SSID_LEN ||
        plen < 8U || plen > ATH6KL_MAX_PASSPHRASE_LEN) {
        return WIFI_ERR_INVAL;
    }

    uint8_t grp = WMI_CRYPT_AES;
    const uint8_t *bssid = NULL;
    const struct wifi_bss *bss = find_bss_by_ssid(ssid, slen);
    if (bss != NULL) {
        if (freq_mhz == 0U) {
            freq_mhz = bss->freq_mhz;
        }
        if (bss->grp_cipher == WMI_CRYPT_TKIP || bss->grp_cipher == WMI_CRYPT_AES) {
            grp = bss->grp_cipher;
        }
        bssid = bss->bssid;
    }

    wifi_zero(&s_wpa, sizeof(s_wpa));
    if (plen == 64U) {
        if (parse_hex_psk(passphrase, plen, s_wpa.pmk) != 0) {
            return WIFI_ERR_INVAL;
        }
    } else {
        wifi_pbkdf2_sha1((const uint8_t *)passphrase, plen,
                         (const uint8_t *)ssid, slen,
                         WIFI_WPA_PBKDF2_ITERS, s_wpa.pmk, WIFI_WPA_PMK_LEN);
    }
    s_wpa.grp_cipher = grp;
    wifi_wpa_build_rsn_ie(grp, s_wpa.rsn_ie);

    int rc = send_bss_filter_none();
    if (rc != WIFI_OK) {
        return rc;
    }
    rc = wifi_set_appie(WMI_FRAME_ASSOC_REQ, s_wpa.rsn_ie, WIFI_WPA_RSN_IE_LEN);
    if (rc != WIFI_OK) {
        return rc;
    }

    s_wpa.active = 1U;
    s_wpa.ptk_valid = 0U;
    s_st.eapol_state = WIFI_EAPOL_WAIT_M1;
    /* Match stock CODE 0x413696DC: NO WMI_SET_PASSPHRASE (0x48), NO WPA_OFFLOAD (0x40),
     * ctrl_flags = WMI_CONNECT_IGNORE_WPAx_GROUP_CIPHER (0x04); host runs 4-way EAPOL. */
    rc = wifi_connect_common(ssid, freq_mhz, bssid, WMI_WPA2_PSK_AUTH,
                             WMI_CRYPT_AES, grp,
                             WMI_CONNECT_IGNORE_WPAx_GROUP_CIPHER);
    if (rc != WIFI_OK) {
        s_wpa.active = 0U;
        s_st.eapol_state = WIFI_EAPOL_NONE;
    }
    return rc;
}

int wifi_set_power_mode(uint8_t power_mode) {
    if (power_mode != WMI_POWER_MODE_REC_POWER &&
        power_mode != WMI_POWER_MODE_MAX_PERF) {
        return WIFI_ERR_INVAL;
    }
    if (s_st.link_state < WIFI_STATE_WMI_READY) {
        return WIFI_ERR_STATE;
    }
    if (s_st.power_mode == power_mode) {
        return WIFI_OK;
    }
    struct wmi_power_mode_cmd cmd;
    cmd.power_mode = power_mode;
    int rc = wmi_send(WMI_SET_POWER_MODE_CMDID, (const uint8_t *)&cmd,
                      (uint16_t)sizeof(cmd));
    if (rc == WIFI_OK) {
        s_st.power_mode = power_mode;
    }
    return rc;
}

int wifi_disconnect(void) {
    if (s_st.link_state < WIFI_STATE_WMI_READY) {
        return WIFI_ERR_STATE;
    }
    return wmi_send(WMI_DISCONNECT_CMDID, NULL, 0U);
}

int wifi_wmi_raw_cmd(uint16_t cmd_id, const uint8_t *body, uint16_t body_len) {
    if (s_st.link_state < WIFI_STATE_WMI_READY) {
        return WIFI_ERR_STATE;
    }
    if (body_len > 0U && body == NULL) {
        return WIFI_ERR_INVAL;
    }
    return wmi_send(cmd_id, body, body_len);
}

void wifi_get_state(struct wifi_state *out) {
    if (out != NULL) {
        *out = s_st;
    }
}

uint32_t wifi_get_bss_list(struct wifi_bss *out, uint32_t max_entries) {
    if (out == NULL || max_entries == 0U) {
        return 0U;
    }
    uint32_t copied = 0U;
    for (uint32_t i = 0U; i < WIFI_MAX_BSS && copied < max_entries; i++) {
        if (s_bss[i].valid) {
            out[copied++] = s_bss[i];
        }
    }
    return copied;
}
