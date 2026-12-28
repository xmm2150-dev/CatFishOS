/*
 * wifi_bmi.c - AR6005G/AR6003 shared state, helpers, lifecycle, and BMI layer.
 */
#include "wifi_priv.h"

struct wifi_ops     wifi_priv_ops;
struct wifi_state   wifi_priv_st;
struct wifi_bss     wifi_priv_bss[WIFI_MAX_BSS];
struct wifi_wpa_ctx wifi_priv_wpa;
wifi_eth_rx_cb_t    wifi_priv_eth_rx_cb;
void               *wifi_priv_eth_rx_ctx;

uint8_t  wifi_priv_tx_buf[WIFI_MAX_MBOX_IO];
uint8_t  wifi_priv_rx_buf[WIFI_MAX_MBOX_IO];
uint8_t  wifi_priv_eapol_buf[WIFI_MAX_EAPOL_FRAME];
uint8_t  wifi_priv_eapol_unwrapped[256];
#ifdef CATFISHOS_HOST_TEST
uint8_t  wifi_priv_snonce_override[WIFI_WPA_NONCE_LEN];
uint8_t  wifi_priv_snonce_override_set;
#endif
uint8_t  wifi_priv_pstream_be_created;
uint32_t wifi_priv_snonce_ctr;

/* ---------- Freestanding byte / string helpers ---------- */

void wifi_priv_zero(void *dst, size_t n) {
    uint8_t *p = (uint8_t *)dst;
    for (size_t i = 0U; i < n; i++) {
        p[i] = 0U;
    }
}

void wifi_priv_copy(void *dst, const void *src, size_t n) {
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    for (size_t i = 0U; i < n; i++) {
        d[i] = s[i];
    }
}

int wifi_priv_mem_eq(const void *a, const void *b, size_t n) {
    const uint8_t *pa = (const uint8_t *)a;
    const uint8_t *pb = (const uint8_t *)b;
    for (size_t i = 0U; i < n; i++) {
        if (pa[i] != pb[i]) {
            return 0;
        }
    }
    return 1;
}

size_t wifi_priv_strnlen(const char *s, size_t max_len) {
    size_t n = 0U;
    if (s == NULL) {
        return 0U;
    }
    while (n < max_len && s[n] != '\0') {
        n++;
    }
    return n;
}

uint16_t wifi_priv_get_le16(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

void wifi_priv_put_le16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
}

uint32_t wifi_priv_get_le32(const uint8_t *p) {
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

void wifi_priv_put_le32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
    p[2] = (uint8_t)((v >> 16) & 0xFFU);
    p[3] = (uint8_t)((v >> 24) & 0xFFU);
}

uint16_t wifi_priv_get_be16(const uint8_t *p) {
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

void wifi_priv_put_be16(uint8_t *p, uint16_t v) {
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

int wifi_priv_parse_hex_psk(const char *s, size_t len, uint8_t out[WIFI_WPA_PMK_LEN]) {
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
    wifi_priv_zero(&wifi_priv_ops, sizeof(wifi_priv_ops));
    wifi_priv_zero(&wifi_priv_st, sizeof(wifi_priv_st));
    wifi_priv_zero(wifi_priv_bss, sizeof(wifi_priv_bss));
    wifi_priv_zero(&wifi_priv_wpa, sizeof(wifi_priv_wpa));
    /* Preserve wifi_priv_eth_rx_cb/wifi_priv_eth_rx_ctx across driver re-init (e.g. wifi_ar6k_boot_fw());
     * upper layers detach explicitly with wifi_set_eth_rx_cb(NULL, NULL). */
#ifdef CATFISHOS_HOST_TEST
    wifi_priv_snonce_override_set = 0U;
#endif
    wifi_priv_pstream_be_created = 0U;

    if (ops != NULL) {
        wifi_priv_ops = *ops;
        wifi_priv_st.has_ops = 1U;
    }
    wifi_priv_st.wmi_ctrl_eid = 0xFFU;
    wifi_priv_st.wmi_data_be_eid = 0xFFU;
    wifi_priv_st.wmi_data_bk_eid = 0xFFU;
    wifi_priv_st.wmi_data_vi_eid = 0xFFU;
    wifi_priv_st.wmi_data_vo_eid = 0xFFU;
    wifi_priv_st.inited = 1U;
    return WIFI_OK;
}

/* Read-only probe of USIF2 (0xE1200000, /tyCo/1): never writes or toggles pins. */
int wifi_probe_usif(struct wifi_usif_probe *out) {
    struct wifi_usif_probe p;
    wifi_priv_zero(&p, sizeof(p));

    p.probed    = 1U;
    p.clc       = rd32(WIFI_USIF_BASE + WIFI_USIF_OFF_CLC);
    p.con       = rd32(WIFI_USIF_BASE + WIFI_USIF_OFF_CON);
    p.id        = rd32(WIFI_USIF_BASE + WIFI_USIF_OFF_ID);
    p.stat      = rd32(WIFI_USIF_BASE + WIFI_USIF_OFF_STAT);
    p.fifo_ctrl = rd32(WIFI_USIF_BASE + WIFI_USIF_OFF_FIFO_CTRL);
    p.bgr_run   = rd32(WIFI_USIF_BASE + WIFI_USIF_OFF_BGR_RUN);
    p.bgr       = rd32(WIFI_USIF_BASE + WIFI_USIF_OFF_BGR);
    p.bus_ok    = (p.id != 0xFFFFFFFFU && p.id != 0U) ? 1U : 0U;

    wifi_priv_st.usif = p;
    if (out != NULL) {
        *out = p;
    }
    return p.bus_ok ? WIFI_OK : WIFI_ERR_NO_HW;
}

int wifi_power_on(void) {
    if (!wifi_priv_st.inited) {
        (void)wifi_init(NULL);
    }
    if (wifi_priv_ops.power_on == NULL) {
        return WIFI_ERR_NO_HW;
    }
    int rc = wifi_priv_ops.power_on(wifi_priv_ops.ctx);
    if (rc != WIFI_OK) {
        return rc;
    }
    wifi_priv_st.bmi_done_sent = 0U;
    wifi_priv_st.link_state = WIFI_STATE_BMI;
    return WIFI_OK;
}

int wifi_power_off(void) {
    if (!wifi_priv_st.inited) {
        return WIFI_OK;
    }
    int rc = WIFI_OK;
    if (wifi_priv_ops.power_off != NULL) {
        rc = wifi_priv_ops.power_off(wifi_priv_ops.ctx);
    }
    wifi_priv_st.link_state = WIFI_STATE_OFF;
    wifi_priv_st.bmi_done_sent = 0U;
    wifi_priv_st.wmi_ctrl_eid = 0xFFU;
    wifi_priv_st.wmi_data_be_eid = 0xFFU;
    wifi_priv_st.wmi_data_bk_eid = 0xFFU;
    wifi_priv_st.wmi_data_vi_eid = 0xFFU;
    wifi_priv_st.wmi_data_vo_eid = 0xFFU;
    wifi_priv_st.htc_credits = 0U;
    wifi_priv_st.conn_freq_mhz = 0U;
    wifi_priv_st.conn_rssi_dbm = 0;
    wifi_priv_st.conn_ssid[0] = '\0';
    wifi_priv_st.assoc_ok = 0U;
    wifi_priv_st.scanning = 0U;
    wifi_priv_st.key_ptk_ok = 0U;
    wifi_priv_st.key_gtk_ok = 0U;
    wifi_priv_st.power_mode = 0U;
    wifi_priv_st.eapol_state = WIFI_EAPOL_NONE;
    wifi_priv_pstream_be_created = 0U;
    wifi_priv_zero(&wifi_priv_wpa, sizeof(wifi_priv_wpa));
    wifi_priv_zero(wifi_priv_st.conn_bssid, sizeof(wifi_priv_st.conn_bssid));
    return rc;
}

/* ---------- Adapted upstream ath6kl BMI layer (bmi.c) ---------- */

static int bmi_check_ready(void) {
    if (wifi_priv_ops.bmi_write == NULL || wifi_priv_ops.bmi_read == NULL) {
        return WIFI_ERR_NO_HW;
    }
    if (wifi_priv_st.bmi_done_sent) {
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
    wifi_priv_put_le32(cmd, BMI_GET_TARGET_INFO);
    rc = wifi_priv_ops.bmi_write(wifi_priv_ops.ctx, cmd, 4U);
    if (rc != WIFI_OK) {
        return rc;
    }

    uint8_t resp[12];
    wifi_priv_zero(resp, sizeof(resp));
    rc = wifi_priv_ops.bmi_read(wifi_priv_ops.ctx, resp, 4U);
    if (rc != WIFI_OK) {
        return rc;
    }

    uint32_t ver = wifi_priv_get_le32(resp);
    if (ver == TARGET_VERSION_SENTINAL) {
        rc = wifi_priv_ops.bmi_read(wifi_priv_ops.ctx, resp, 4U);
        if (rc != WIFI_OK) {
            return rc;
        }
        uint32_t byte_cnt = wifi_priv_get_le32(resp);
        if (byte_cnt != sizeof(struct ath6kl_bmi_target_info)) {
            return WIFI_ERR_PROTO;
        }
        rc = wifi_priv_ops.bmi_read(wifi_priv_ops.ctx, resp + 4U, byte_cnt - 4U);
        if (rc != WIFI_OK) {
            return rc;
        }
        out->byte_count = byte_cnt;
        out->version = wifi_priv_get_le32(resp + 4U);
        out->type = wifi_priv_get_le32(resp + 8U);
    } else {
        out->byte_count = 0U;
        out->version = ver;
        out->type = TARGET_TYPE_AR6003;
    }

    wifi_priv_st.target_version = out->version;
    wifi_priv_st.target_type = out->type;
    if (wifi_priv_st.link_state < WIFI_STATE_BMI) {
        wifi_priv_st.link_state = WIFI_STATE_BMI;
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
        wifi_priv_put_le32(cmd + 0U, BMI_READ_MEMORY);
        wifi_priv_put_le32(cmd + 4U, addr + done);
        wifi_priv_put_le32(cmd + 8U, chunk);
        rc = wifi_priv_ops.bmi_write(wifi_priv_ops.ctx, cmd, 12U);
        if (rc != WIFI_OK) {
            return rc;
        }
        rc = wifi_priv_ops.bmi_read(wifi_priv_ops.ctx, buf + done, chunk);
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
        wifi_priv_put_le32(wifi_priv_tx_buf + 0U, BMI_WRITE_MEMORY);
        wifi_priv_put_le32(wifi_priv_tx_buf + 4U, addr + done);
        wifi_priv_put_le32(wifi_priv_tx_buf + 8U, chunk);
        wifi_priv_copy(wifi_priv_tx_buf + 12U, buf + done, chunk);
        rc = wifi_priv_ops.bmi_write(wifi_priv_ops.ctx, wifi_priv_tx_buf, 12U + chunk);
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
    wifi_priv_put_le32(cmd + 0U, BMI_READ_SOC_REGISTER);
    wifi_priv_put_le32(cmd + 4U, addr);
    rc = wifi_priv_ops.bmi_write(wifi_priv_ops.ctx, cmd, 8U);
    if (rc != WIFI_OK) {
        return rc;
    }
    uint8_t resp[4];
    rc = wifi_priv_ops.bmi_read(wifi_priv_ops.ctx, resp, 4U);
    if (rc != WIFI_OK) {
        return rc;
    }
    *val = wifi_priv_get_le32(resp);
    return WIFI_OK;
}

int wifi_bmi_reg_write(uint32_t addr, uint32_t val) {
    int rc = bmi_check_ready();
    if (rc != WIFI_OK) {
        return rc;
    }

    uint8_t cmd[12];
    wifi_priv_put_le32(cmd + 0U, BMI_WRITE_SOC_REGISTER);
    wifi_priv_put_le32(cmd + 4U, addr);
    wifi_priv_put_le32(cmd + 8U, val);
    return wifi_priv_ops.bmi_write(wifi_priv_ops.ctx, cmd, 12U);
}

int wifi_bmi_lz_stream_start(uint32_t addr) {
    int rc = bmi_check_ready();
    if (rc != WIFI_OK) {
        return rc;
    }

    uint8_t cmd[8];
    wifi_priv_put_le32(cmd + 0U, BMI_LZ_STREAM_START);
    wifi_priv_put_le32(cmd + 4U, addr);
    return wifi_priv_ops.bmi_write(wifi_priv_ops.ctx, cmd, 8U);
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
        wifi_priv_put_le32(wifi_priv_tx_buf + 0U, BMI_LZ_DATA);
        wifi_priv_put_le32(wifi_priv_tx_buf + 4U, chunk);
        wifi_priv_copy(wifi_priv_tx_buf + 8U, buf + done, chunk);
        rc = wifi_priv_ops.bmi_write(wifi_priv_ops.ctx, wifi_priv_tx_buf, 8U + chunk);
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
    wifi_priv_put_le32(cmd + 0U, BMI_EXECUTE);
    wifi_priv_put_le32(cmd + 4U, addr);
    wifi_priv_put_le32(cmd + 8U, (param != NULL) ? *param : 0U);
    rc = wifi_priv_ops.bmi_write(wifi_priv_ops.ctx, cmd, 12U);
    if (rc != WIFI_OK) {
        return rc;
    }
    uint8_t resp[4];
    rc = wifi_priv_ops.bmi_read(wifi_priv_ops.ctx, resp, 4U);
    if (rc != WIFI_OK) {
        return rc;
    }
    if (param != NULL) {
        *param = wifi_priv_get_le32(resp);
    }
    return WIFI_OK;
}

int wifi_bmi_set_app_start(uint32_t addr) {
    int rc = bmi_check_ready();
    if (rc != WIFI_OK) {
        return rc;
    }

    uint8_t cmd[8];
    wifi_priv_put_le32(cmd + 0U, BMI_SET_APP_START);
    wifi_priv_put_le32(cmd + 4U, addr);
    return wifi_priv_ops.bmi_write(wifi_priv_ops.ctx, cmd, 8U);
}

int wifi_bmi_done(void) {
    int rc = bmi_check_ready();
    if (rc != WIFI_OK) {
        return rc;
    }

    uint8_t cmd[4];
    wifi_priv_put_le32(cmd, BMI_DONE);
    rc = wifi_priv_ops.bmi_write(wifi_priv_ops.ctx, cmd, 4U);
    if (rc != WIFI_OK) {
        return rc;
    }
    wifi_priv_st.bmi_done_sent = 1U;
    return WIFI_OK;
}

static int hi_write32(uint32_t off, uint32_t val) {
    uint8_t le[4];
    wifi_priv_put_le32(le, val);
    return wifi_bmi_write(ATH6KL_AR6003_HI_START_ADDR + off, le, 4U);
}

static int hi_read32(uint32_t off, uint32_t *val) {
    uint8_t le[4];
    int rc = wifi_bmi_read(ATH6KL_AR6003_HI_START_ADDR + off, le, 4U);
    if (rc != WIFI_OK) {
        return rc;
    }
    *val = wifi_priv_get_le32(le);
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
