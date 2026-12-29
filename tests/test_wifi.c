/*
 * test_wifi.c - Host ASan/UBSan test for ath6kl-adapted AR6005G/AR6003 driver.
 *
 * Exercises the full BMI -> Host Interest -> HTC v2.1 -> WMI Ready/Scan/
 * Connect/Disconnect/Error state machine against a stateful mock AR6003 target,
 * plus safe read-only USIF2 (0xE1200000) probe.
 */
#include "delay.h"
#include "i2c.h"
#include "wifi.h"
#include "wifi_hw.h"
#include "wifi_wpa.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* ---- Host I2C & delay stubs for wifi_ar6k_power_up()/down() ---- */
static uint8_t g_mock_pmu_gpo = 0x10U;
void platform_mdelay(uint32_t ms) { (void)ms; }
void platform_udelay(uint32_t us) { (void)us; }
int i2c_write(enum i2c_bus bus, uint8_t addr7, const uint8_t *buf, uint32_t len) {
    assert(bus == I2C_BUS_PMU && addr7 == WIFI_PMU_I2C_ADDR && len == 2U);
    assert(buf[0] == WIFI_PMU_REG_GPO);
    g_mock_pmu_gpo = buf[1];
    return I2C_OK;
}
int i2c_write_read(enum i2c_bus bus, uint8_t addr7,
                   const uint8_t *tx, uint32_t tx_len,
                   uint8_t *rx, uint32_t rx_len) {
    assert(bus == I2C_BUS_PMU && addr7 == WIFI_PMU_I2C_ADDR);
    assert(tx_len == 1U && tx[0] == WIFI_PMU_REG_GPO && rx_len == 1U);
    rx[0] = g_mock_pmu_gpo;
    return I2C_OK;
}

/* ---- Host MMIO mock for USIF2 (0xE1200000) & PCL ---- */
static uint32_t g_usif_regs[256];
static uint32_t g_pcl_regs[128];
static int      g_allow_mmio_wr;
static uint8_t  g_mock_rxd = 0x5AU;

uint32_t host_mmio_rd32(uint32_t addr) {
    if (addr >= WIFI_USIF_BASE && addr < WIFI_USIF_BASE + 0x400U) {
        if (addr == USIF2_BASE + USIF2_OFF_FIFO_STAT_ALT && g_allow_mmio_wr) {
            /* Mock TX FIFO drained (bits[23:16]=0) and 1 RX byte ready (bits[7:0]=1). */
            return 0x00000001U;
        }
        return g_usif_regs[(addr - WIFI_USIF_BASE) >> 2];
    }
    if (addr == USIF2_BASE + USIF2_OFF_RXD) {
        return (uint32_t)g_mock_rxd;
    }
    if (addr >= 0xE4800000U && addr < 0xE4800200U) {
        return g_pcl_regs[(addr - 0xE4800000U) >> 2];
    }
    return 0xFFFFFFFFU;
}

void host_mmio_wr32(uint32_t addr, uint32_t val) {
    /* wifi_probe_usif() / wifi_usif2_dump_regs() must stay strictly read-only. */
    assert(g_allow_mmio_wr && "unexpected MMIO write during read-only probe");
    if (addr >= WIFI_USIF_BASE && addr < WIFI_USIF_BASE + 0x400U) {
        if (addr == USIF2_BASE + USIF2_OFF_CLC) {
            /* Model hardware CLC_STAT (+0x008): bit 1 = MODEN, bit 0 = RUN. */
            uint32_t st = g_usif_regs[USIF2_OFF_CLC_STAT >> 2] & ~0x3U;
            if ((val & 0xCU) == 0x4U) {
                st |= USIF2_CLC_STAT_MODEN;
            }
            if ((val & 0x3U) == 0x1U) {
                st |= USIF2_CLC_STAT_RUN;
            }
            g_usif_regs[USIF2_OFF_CLC_STAT >> 2] = st;
        }
        g_usif_regs[(addr - WIFI_USIF_BASE) >> 2] = val;
    }
    if (addr >= 0xE4800000U && addr < 0xE4800200U) {
        g_pcl_regs[(addr - 0xE4800000U) >> 2] = val;
    }
}

/* ---- Stateful mock AR6003/AR6005G target ---- */
struct mock_rx_pkt {
    uint8_t  data[256];
    uint32_t len;
};

struct mock_ar6k {
    int powered;
    int bmi_done;
    uint8_t  bmi_resp[256];
    uint32_t bmi_resp_len;
    uint32_t bmi_resp_off;
    uint32_t hi_serial;
    uint32_t hi_bdata;
    uint32_t hi_bdata_init;
    uint32_t hi_bext;
    uint32_t hi_end_ram;
    uint32_t hi_blk_sz;
    uint32_t hi_opt;
    uint32_t lz_addr;
    uint32_t lz_bytes;
    uint32_t app_start;
    uint32_t reg_val;
    uint16_t last_wmi_cmd;
    uint8_t  last_connect_auth;
    uint8_t  last_connect_cipher;
    uint8_t  last_connect_grp_cipher;
    uint8_t  last_connect_bssid[6];
    uint32_t last_connect_flags;
    uint32_t last_connect_len;
    uint32_t last_scan_params_len;
    uint32_t last_start_scan_len;
    uint8_t  last_probed_flag;
    uint8_t  last_probed_ssid_len;
    char     last_probed_ssid[33];
    char     last_connect_ssid[33];
    uint8_t  last_appie_type;
    uint8_t  last_appie_len;
    uint8_t  last_appie[22];
    int      saw_passphrase_cmd;
    int      saw_need_credit_update;
    uint32_t pstream_count;
    uint8_t  last_pstream[64];
    uint32_t last_pstream_len;
    uint32_t power_mode_count;
    uint8_t  last_power_mode;
    uint32_t sync_cmd_count;
    uint8_t  last_sync_map;
    uint32_t data_sync_count;
    int      suppress_auto_connect_ev;
    uint8_t  tx_order[16];
    uint32_t tx_order_len;
    uint8_t  last_data_tx[256];
    uint32_t last_data_tx_len;
    uint8_t  ptk_cmd[51];
    uint32_t ptk_cmd_len;
    uint8_t  gtk_cmd[51];
    uint32_t gtk_cmd_len;
    uint32_t gtk_install_count;
    struct mock_rx_pkt rxq[16];
    uint32_t rx_head;
    uint32_t rx_tail;
};

static uint16_t r_le16(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t r_le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void w_le16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
}

static void w_le32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
    p[2] = (uint8_t)((v >> 16) & 0xFFU);
    p[3] = (uint8_t)((v >> 24) & 0xFFU);
}

static void rx_push(struct mock_ar6k *m, const uint8_t *buf, uint32_t len) {
    assert(m->rx_tail - m->rx_head < 16U);
    struct mock_rx_pkt *pkt = &m->rxq[m->rx_tail % 16U];
    memcpy(pkt->data, buf, len);
    pkt->len = len;
    m->rx_tail++;
}

static void rx_push_htc(struct mock_ar6k *m, uint8_t eid, uint8_t flags,
                        const uint8_t *payld, uint16_t payld_len,
                        const uint8_t *trailer, uint8_t tlen) {
    uint8_t frame[256];
    uint16_t total = (uint16_t)(payld_len + tlen);
    frame[0] = eid;
    frame[1] = flags;
    w_le16(frame + 2, total);
    frame[4] = tlen;
    frame[5] = 0U;
    if (payld_len > 0U && payld != NULL) {
        memcpy(frame + 6, payld, payld_len);
    }
    if (tlen > 0U && trailer != NULL) {
        memcpy(frame + 6 + payld_len, trailer, tlen);
    }
    rx_push(m, frame, (uint32_t)total + 6U);
}

static int mock_power_on(void *ctx) {
    struct mock_ar6k *m = (struct mock_ar6k *)ctx;
    m->powered = 1;
    m->bmi_done = 0;
    return WIFI_OK;
}

static int mock_power_off(void *ctx) {
    struct mock_ar6k *m = (struct mock_ar6k *)ctx;
    m->powered = 0;
    return WIFI_OK;
}

static int mock_bmi_write(void *ctx, const uint8_t *buf, uint32_t len) {
    struct mock_ar6k *m = (struct mock_ar6k *)ctx;
    assert(m->powered && !m->bmi_done && len >= 4U);
    uint32_t cmd = r_le32(buf);
    m->bmi_resp_off = 0U;
    m->bmi_resp_len = 0U;

    switch (cmd) {
        case BMI_GET_TARGET_INFO:
            w_le32(m->bmi_resp + 0, TARGET_VERSION_SENTINAL);
            w_le32(m->bmi_resp + 4, 12U);
            w_le32(m->bmi_resp + 8, 0x31000044U);
            w_le32(m->bmi_resp + 12, TARGET_TYPE_AR6003);
            m->bmi_resp_len = 16U;
            break;
        case BMI_WRITE_MEMORY: {
            uint32_t addr = r_le32(buf + 4);
            uint32_t n = r_le32(buf + 8);
            assert(len == 12U + n);
            if (n == 4U) {
                uint32_t val = r_le32(buf + 12);
                if (addr == ATH6KL_AR6003_HI_START_ADDR + HI_OFF_SERIAL_ENABLE) {
                    m->hi_serial = val;
                } else if (addr == ATH6KL_AR6003_HI_START_ADDR + HI_OFF_BOARD_DATA) {
                    m->hi_bdata = val;
                } else if (addr == ATH6KL_AR6003_HI_START_ADDR + HI_OFF_BOARD_DATA_INITIALIZED) {
                    m->hi_bdata_init = val;
                } else if (addr == ATH6KL_AR6003_HI_START_ADDR + HI_OFF_BOARD_EXT_DATA) {
                    m->hi_bext = val;
                } else if (addr == ATH6KL_AR6003_HI_START_ADDR + HI_OFF_END_RAM_RESERVE_SZ) {
                    m->hi_end_ram = val;
                } else if (addr == ATH6KL_AR6003_HI_START_ADDR + HI_OFF_MBOX_IO_BLOCK_SZ) {
                    m->hi_blk_sz = val;
                } else if (addr == ATH6KL_AR6003_HI_START_ADDR + HI_OFF_OPTION_FLAG) {
                    m->hi_opt = val;
                }
            }
            break;
        }
        case BMI_READ_MEMORY: {
            uint32_t addr = r_le32(buf + 4);
            uint32_t n = r_le32(buf + 8);
            assert(n == 4U);
            if (addr == ATH6KL_AR6003_HI_START_ADDR + HI_OFF_OPTION_FLAG) {
                w_le32(m->bmi_resp, m->hi_opt);
                m->bmi_resp_len = 4U;
            }
            break;
        }
        case BMI_READ_SOC_REGISTER:
            w_le32(m->bmi_resp, m->reg_val);
            m->bmi_resp_len = 4U;
            break;
        case BMI_WRITE_SOC_REGISTER:
            m->reg_val = r_le32(buf + 8);
            break;
        case BMI_LZ_STREAM_START:
            m->lz_addr = r_le32(buf + 4);
            break;
        case BMI_LZ_DATA:
            m->lz_bytes += r_le32(buf + 4);
            break;
        case BMI_SET_APP_START:
            m->app_start = r_le32(buf + 4);
            break;
        case BMI_EXECUTE:
            w_le32(m->bmi_resp, r_le32(buf + 8) ^ 0x55U);
            m->bmi_resp_len = 4U;
            break;
        case BMI_DONE: {
            m->bmi_done = 1;
            uint8_t ready[10];
            memset(ready, 0, sizeof(ready));
            w_le16(ready + 0, HTC_MSG_READY_ID);
            w_le16(ready + 2, 8U);    /* credits */
            w_le16(ready + 4, 1664U); /* credit_sz */
            ready[6] = 5U;
            ready[8] = HTC_VERSION_2P1;
            rx_push_htc(m, HTC_ENDPOINT_0, 0U, ready, sizeof(ready), NULL, 0U);
            break;
        }
        default:
            return WIFI_ERR_PROTO;
    }
    return WIFI_OK;
}

static int mock_bmi_read(void *ctx, uint8_t *buf, uint32_t len) {
    struct mock_ar6k *m = (struct mock_ar6k *)ctx;
    if (m->bmi_resp_off + len > m->bmi_resp_len) {
        return WIFI_ERR_TIMEOUT;
    }
    memcpy(buf, m->bmi_resp + m->bmi_resp_off, len);
    m->bmi_resp_off += len;
    return WIFI_OK;
}

static int mock_mbox_write(void *ctx, uint8_t mbox, const uint8_t *buf, uint32_t len) {
    struct mock_ar6k *m = (struct mock_ar6k *)ctx;
    assert(mbox == 0U && len >= HTC_HDR_LENGTH);
    uint8_t eid = buf[0];
    const uint8_t *p = buf + HTC_HDR_LENGTH;

    if (eid == HTC_ENDPOINT_0) {
        uint16_t mid = r_le16(p);
        if (mid == HTC_MSG_CONN_SVC_ID) {
            uint16_t svc = r_le16(p + 2);
            uint8_t resp[10];
            memset(resp, 0, sizeof(resp));
            w_le16(resp + 0, HTC_MSG_CONN_SVC_RESP_ID);
            w_le16(resp + 2, svc);
            resp[4] = HTC_SERVICE_SUCCESS;
            switch (svc) {
                case WMI_CONTROL_SVC: resp[5] = 1U; break;
                case WMI_DATA_BE_SVC: resp[5] = 2U; break;
                case WMI_DATA_BK_SVC: resp[5] = 3U; break;
                case WMI_DATA_VI_SVC: resp[5] = 4U; break;
                case WMI_DATA_VO_SVC: resp[5] = 5U; break;
                default: resp[4] = HTC_SERVICE_NOT_FOUND; resp[5] = 0xFFU; break;
            }
            w_le16(resp + 6, 1500U);
            rx_push_htc(m, HTC_ENDPOINT_0, 0U, resp, sizeof(resp), NULL, 0U);
        } else if (mid == HTC_MSG_SETUP_COMPLETE_EX_ID) {
            uint8_t wmi_ev[6 + sizeof(struct wmi_ready_event_2)];
            memset(wmi_ev, 0, sizeof(wmi_ev));
            w_le16(wmi_ev + 0, WMI_READY_EVENTID);
            w_le32(wmi_ev + 6, 0x03010002U);
            w_le32(wmi_ev + 10, 1U);
            wmi_ev[14] = 0x00; wmi_ev[15] = 0x03; wmi_ev[16] = 0x7F;
            wmi_ev[17] = 0x11; wmi_ev[18] = 0x22; wmi_ev[19] = 0x33;
            wmi_ev[20] = 0x05; /* WMI_11GN_CAP */
            uint8_t trl[4] = { HTC_RECORD_CREDITS, 2U, 1U, 3U };
            rx_push_htc(m, 1U, HTC_FLG_RX_TRAILER, wmi_ev, (uint16_t)sizeof(wmi_ev), trl, 4U);
        }
    } else if (eid == 1U) {
        if ((buf[1] & HTC_FLAGS_NEED_CREDIT_UPDATE) != 0U) {
            m->saw_need_credit_update = 1;
        }
        uint16_t cid = r_le16(p);
        m->last_wmi_cmd = cid;
        if (cid == WMI_CREATE_PSTREAM_CMDID) {
            const uint8_t *b = p + 6;
            uint32_t blen = r_le16(buf + 2U) - 6U;
            assert(blen == 64U);
            memcpy(m->last_pstream, b, 64U);
            m->last_pstream_len = blen;
            m->pstream_count++;
        } else if (cid == WMI_SET_POWER_MODE_CMDID) {
            const uint8_t *b = p + 6;
            uint32_t blen = r_le16(buf + 2U) - 6U;
            assert(blen == 1U);
            m->last_power_mode = b[0];
            m->power_mode_count++;
        } else if (cid == WMI_SYNCHRONIZE_CMDID) {
            const uint8_t *b = p + 6;
            uint32_t blen = r_le16(buf + 2U) - 6U;
            assert(blen == 1U);
            m->last_sync_map = b[0];
            m->sync_cmd_count++;
            if (m->tx_order_len < 16U) {
                m->tx_order[m->tx_order_len++] = 0x04U; /* WMI_SYNCHRONIZE */
            }
        } else if (cid == WMI_SET_SCAN_PARAMS_CMDID) {
            m->last_scan_params_len = r_le16(buf + 2U) - 6U;
        } else if (cid == WMI_SET_PROBED_SSID_CMDID) {
            const uint8_t *b = p + 6;
            if (b[0] == 0U) {
                m->last_probed_flag = b[1];
                m->last_probed_ssid_len = b[2];
                memcpy(m->last_probed_ssid, b + 3, b[2]);
                m->last_probed_ssid[b[2]] = '\0';
            }
        } else if (cid == WMI_START_SCAN_CMDID) {
            m->last_start_scan_len = r_le16(buf + 2U) - 6U;
        } else if (cid == WMI_SET_APPIE_CMDID) {
            const uint8_t *b = p + 6;
            m->last_appie_type = b[0];
            m->last_appie_len = b[1];
            if (b[1] <= sizeof(m->last_appie)) {
                memcpy(m->last_appie, b + 2, b[1]);
            }
        } else if (cid == WMI_SET_PASSPHRASE_CMDID) {
            m->saw_passphrase_cmd = 1;
        } else if (cid == WMI_ADD_CIPHER_KEY_CMDID) {
            const uint8_t *b = p + 6;
            uint32_t blen = r_le16(buf + 2U) - 6U;
            assert(blen == 51U);
            if (b[2] == WMI_KEY_USAGE_PAIRWISE) {
                memcpy(m->ptk_cmd, b, 51U);
                m->ptk_cmd_len = blen;
                if (m->tx_order_len < 16U) {
                    m->tx_order[m->tx_order_len++] = 0x10U; /* PTK */
                }
            } else if (b[2] == WMI_KEY_USAGE_GROUP) {
                memcpy(m->gtk_cmd, b, 51U);
                m->gtk_cmd_len = blen;
                m->gtk_install_count++;
                if (m->tx_order_len < 16U) {
                    m->tx_order[m->tx_order_len++] = 0x20U; /* GTK */
                }
            }
        } else if (cid == WMI_CONNECT_CMDID) {
            const uint8_t *b = p + 6;
            m->last_connect_len = r_le16(buf + 2U) - 6U;
            m->last_connect_auth = b[2];
            m->last_connect_cipher = b[3];
            m->last_connect_grp_cipher = b[5];
            memcpy(m->last_connect_bssid, b + 42, 6U);
            m->last_connect_flags = r_le32(b + 48);
            uint8_t slen = b[7];
            memcpy(m->last_connect_ssid, b + 8, slen);
            m->last_connect_ssid[slen] = '\0';

            if (!m->suppress_auto_connect_ev) {
                uint8_t ev[6 + 16];
                memset(ev, 0, sizeof(ev));
                w_le16(ev + 0, WMI_CONNECT_EVENTID);
                w_le16(ev + 6, r_le16(b + 40));
                ev[8] = 0xAA; ev[9] = 0xBB; ev[10] = 0xCC;
                ev[11] = 0xDD; ev[12] = 0xEE; ev[13] = 0x01;
                rx_push_htc(m, 1U, 0U, ev, (uint16_t)sizeof(ev), NULL, 0U);
            }
        } else if (cid == WMI_DISCONNECT_CMDID) {
            uint8_t ev[6 + 10];
            memset(ev, 0, sizeof(ev));
            w_le16(ev + 0, WMI_DISCONNECT_EVENTID);
            ev[14] = 3U;
            rx_push_htc(m, 1U, 0U, ev, (uint16_t)sizeof(ev), NULL, 0U);
        }
    } else if (eid == 2U) {
        if ((buf[1] & HTC_FLAGS_NEED_CREDIT_UPDATE) != 0U) {
            m->saw_need_credit_update = 1;
        }
        uint16_t plen = r_le16(buf + 2U);
        if (plen == 6U && buf[HTC_HDR_LENGTH + 1U] == WMI_DATA_HDR_MSG_TYPE_SYNC) {
            m->data_sync_count++;
            if (m->tx_order_len < 16U) {
                m->tx_order[m->tx_order_len++] = 0x05U; /* DATA_MSGTYPE_SYNC */
            }
        } else {
            assert(len <= sizeof(m->last_data_tx));
            memcpy(m->last_data_tx, buf, len);
            m->last_data_tx_len = len;
            if (m->tx_order_len < 16U) {
                m->tx_order[m->tx_order_len++] = 0x01U; /* DATA/EAPOL */
            }
        }
    }
    return WIFI_OK;
}

static int mock_mbox_read(void *ctx, uint8_t mbox, uint8_t *buf, uint32_t cap, uint32_t *out_len) {
    struct mock_ar6k *m = (struct mock_ar6k *)ctx;
    (void)mbox;
    if (m->rx_head == m->rx_tail) {
        return WIFI_ERR_TIMEOUT;
    }
    struct mock_rx_pkt *pkt = &m->rxq[m->rx_head % 16U];
    assert(pkt->len <= cap);
    memcpy(buf, pkt->data, pkt->len);
    *out_len = pkt->len;
    m->rx_head++;
    return WIFI_OK;
}

static void push_mock_beacon_rsn(struct mock_ar6k *m, uint16_t freq, uint8_t snr,
                                 const uint8_t bssid[6], const char *ssid,
                                 uint8_t grp_type, const uint8_t *akms, uint8_t akm_cnt,
                                 int privacy) {
    uint8_t slen = (uint8_t)strlen(ssid);
    uint8_t ev[256];
    memset(ev, 0, sizeof(ev));
    w_le16(ev + 0, WMI_BSSINFO_EVENTID);
    w_le16(ev + 6, freq);
    ev[8] = 0x01; /* beacon */
    ev[9] = snr;
    memcpy(ev + 10, bssid, 6);
    if (privacy) {
        w_le16(ev + 6 + 12 + 10, 0x0010U); /* CAP privacy bit */
    }
    uint32_t off = 6U + 12U + 12U;
    ev[off++] = 0U; /* SSID IE */
    ev[off++] = slen;
    memcpy(ev + off, ssid, slen);
    off += slen;
    if (akm_cnt > 0U) {
        uint8_t rsn_len = (uint8_t)(2U + 4U + 2U + 4U + 2U + 4U * akm_cnt);
        ev[off++] = 48U; /* RSN IE */
        ev[off++] = rsn_len;
        w_le16(ev + off, 1U); off += 2U; /* version */
        ev[off++] = 0x00U; ev[off++] = 0x0FU; ev[off++] = 0xACU; ev[off++] = grp_type;
        w_le16(ev + off, 1U); off += 2U; /* 1 pairwise suite (CCMP) */
        ev[off++] = 0x00U; ev[off++] = 0x0FU; ev[off++] = 0xACU; ev[off++] = 4U;
        w_le16(ev + off, akm_cnt); off += 2U;
        for (uint8_t i = 0U; i < akm_cnt; i++) {
            ev[off++] = 0x00U; ev[off++] = 0x0FU; ev[off++] = 0xACU; ev[off++] = akms[i];
        }
    }
    rx_push_htc(m, 1U, 0U, ev, (uint16_t)off, NULL, 0U);
}

static void push_mock_beacon(struct mock_ar6k *m, uint16_t freq, uint8_t snr,
                             const uint8_t bssid[6], const char *ssid) {
    push_mock_beacon_rsn(m, freq, snr, bssid, ssid, 0U, NULL, 0U, 0);
}

/* Test-only AES-128 Key Wrap (RFC 3394) to generate real M3/G1 frames. */
static const uint8_t t_sbox[256] = {
    0x63,0x7c,0x77,0x7b,0xf2,0x6b,0x6f,0xc5,0x30,0x01,0x67,0x2b,0xfe,0xd7,0xab,0x76,
    0xca,0x82,0xc9,0x7d,0xfa,0x59,0x47,0xf0,0xad,0xd4,0xa2,0xaf,0x9c,0xa4,0x72,0xc0,
    0xb7,0xfd,0x93,0x26,0x36,0x3f,0xf7,0xcc,0x34,0xa5,0xe5,0xf1,0x71,0xd8,0x31,0x15,
    0x04,0xc7,0x23,0xc3,0x18,0x96,0x05,0x9a,0x07,0x12,0x80,0xe2,0xeb,0x27,0xb2,0x75,
    0x09,0x83,0x2c,0x1a,0x1b,0x6e,0x5a,0xa0,0x52,0x3b,0xd6,0xb3,0x29,0xe3,0x2f,0x84,
    0x53,0xd1,0x00,0xed,0x20,0xfc,0xb1,0x5b,0x6a,0xcb,0xbe,0x39,0x4a,0x4c,0x58,0xcf,
    0xd0,0xef,0xaa,0xfb,0x43,0x4d,0x33,0x85,0x45,0xf9,0x02,0x7f,0x50,0x3c,0x9f,0xa8,
    0x51,0xa3,0x40,0x8f,0x92,0x9d,0x38,0xf5,0xbc,0xb6,0xda,0x21,0x10,0xff,0xf3,0xd2,
    0xcd,0x0c,0x13,0xec,0x5f,0x97,0x44,0x17,0xc4,0xa7,0x7e,0x3d,0x64,0x5d,0x19,0x73,
    0x60,0x81,0x4f,0xdc,0x22,0x2a,0x90,0x88,0x46,0xee,0xb8,0x14,0xde,0x5e,0x0b,0xdb,
    0xe0,0x32,0x3a,0x0a,0x49,0x06,0x24,0x5c,0xc2,0xd3,0xac,0x62,0x91,0x95,0xe4,0x79,
    0xe7,0xc8,0x37,0x6d,0x8d,0xd5,0x4e,0xa9,0x6c,0x56,0xf4,0xea,0x65,0x7a,0xae,0x08,
    0xba,0x78,0x25,0x2e,0x1c,0xa6,0xb4,0xc6,0xe8,0xdd,0x74,0x1f,0x4b,0xbd,0x8b,0x8a,
    0x70,0x3e,0xb5,0x66,0x48,0x03,0xf6,0x0e,0x61,0x35,0x57,0xb9,0x86,0xc1,0x1d,0x9e,
    0xe1,0xf8,0x98,0x11,0x69,0xd9,0x8e,0x94,0x9b,0x1e,0x87,0xe9,0xce,0x55,0x28,0xdf,
    0x8c,0xa1,0x89,0x0d,0xbf,0xe6,0x42,0x68,0x41,0x99,0x2d,0x0f,0xb0,0x54,0xbb,0x16
};
static const uint8_t t_rcon[10] = { 0x01,0x02,0x04,0x08,0x10,0x20,0x40,0x80,0x1b,0x36 };

static uint8_t t_xtime(uint8_t x) {
    return (uint8_t)((x << 1) ^ ((x & 0x80U) ? 0x1BU : 0x00U));
}

static void t_aes128_enc(const uint8_t key[16], uint8_t s[16]) {
    uint8_t rk[176];
    memcpy(rk, key, 16);
    for (uint32_t i = 16; i < 176; i += 4) {
        uint8_t t0 = rk[i-4], t1 = rk[i-3], t2 = rk[i-2], t3 = rk[i-1];
        if ((i & 15) == 0) {
            uint8_t tmp = t_sbox[t1] ^ t_rcon[(i >> 4) - 1];
            t1 = t_sbox[t2]; t2 = t_sbox[t3]; t3 = t_sbox[t0]; t0 = tmp;
        }
        rk[i+0] = rk[i-16] ^ t0; rk[i+1] = rk[i-15] ^ t1;
        rk[i+2] = rk[i-14] ^ t2; rk[i+3] = rk[i-13] ^ t3;
    }
    for (uint32_t i = 0; i < 16; i++) s[i] ^= rk[i];
    for (uint32_t r = 1; r <= 10; r++) {
        for (uint32_t i = 0; i < 16; i++) s[i] = t_sbox[s[i]];
        uint8_t t = s[1]; s[1]=s[5]; s[5]=s[9]; s[9]=s[13]; s[13]=t;
        t = s[2]; s[2]=s[10]; s[10]=t; t = s[6]; s[6]=s[14]; s[14]=t;
        t = s[15]; s[15]=s[11]; s[11]=s[7]; s[7]=s[3]; s[3]=t;
        if (r < 10) {
            for (uint32_t c = 0; c < 16; c += 4) {
                uint8_t a0=s[c], a1=s[c+1], a2=s[c+2], a3=s[c+3];
                uint8_t xr = a0^a1^a2^a3;
                s[c+0] ^= xr ^ t_xtime(a0^a1);
                s[c+1] ^= xr ^ t_xtime(a1^a2);
                s[c+2] ^= xr ^ t_xtime(a2^a3);
                s[c+3] ^= xr ^ t_xtime(a3^a0);
            }
        }
        for (uint32_t i = 0; i < 16; i++) s[i] ^= rk[r*16 + i];
    }
}

static void t_aes128_wrap(const uint8_t kek[16], const uint8_t *plain,
                          size_t n_blocks, uint8_t *out) {
    uint8_t a[8];
    memset(a, 0xA6, 8);
    memcpy(out + 8, plain, n_blocks * 8);
    for (size_t j = 0; j < 6; j++) {
        for (size_t i = 1; i <= n_blocks; i++) {
            uint8_t b[16];
            memcpy(b, a, 8);
            memcpy(b + 8, out + i * 8, 8);
            t_aes128_enc(kek, b);
            uint32_t t = (uint32_t)(n_blocks * j + i);
            memcpy(a, b, 8);
            a[7] ^= (uint8_t)(t & 0xFFU);
            a[6] ^= (uint8_t)((t >> 8) & 0xFFU);
            memcpy(out + i * 8, b + 8, 8);
        }
    }
    memcpy(out, a, 8);
}

static void rx_push_eapol_from_ap(struct mock_ar6k *m, const uint8_t ap_mac[6],
                                  const uint8_t sta_mac[6],
                                  const uint8_t *eapol, uint16_t eapol_len) {
    uint8_t pkt[256];
    memset(pkt, 0, 6); /* wmi_data_hdr */
    uint8_t *f = pkt + 6;
    memcpy(f + 0, sta_mac, 6);
    memcpy(f + 6, ap_mac, 6);
    f[12] = (uint8_t)(((eapol_len + 8U) >> 8) & 0xFFU);
    f[13] = (uint8_t)((eapol_len + 8U) & 0xFFU);
    f[14] = 0xAA; f[15] = 0xAA; f[16] = 0x03;
    f[17] = 0x00; f[18] = 0x00; f[19] = 0x00;
    f[20] = 0x88; f[21] = 0x8E;
    memcpy(f + 22, eapol, eapol_len);
    rx_push_htc(m, 2U, 0U, pkt, (uint16_t)(6U + 22U + eapol_len), NULL, 0U);
}

static uint32_t g_eth_rx_hits;
static uint16_t g_eth_rx_type;
static void test_eth_rx_cb(const uint8_t src[6], const uint8_t dst[6],
                           uint16_t ethertype, const uint8_t *payload,
                           uint16_t len, void *ctx) {
    (void)src; (void)dst; (void)payload; (void)len; (void)ctx;
    g_eth_rx_hits++;
    g_eth_rx_type = ethertype;
}

static void test_wpa_crypto_vectors(void) {
    /* SHA-1("abc") */
    uint8_t sha[20];
    static const uint8_t exp_sha[20] = {
        0xa9,0x99,0x3e,0x36,0x47,0x06,0x81,0x6a,0xba,0x3e,
        0x25,0x71,0x78,0x50,0xc2,0x6c,0x9c,0xd0,0xd8,0x9d
    };
    wifi_sha1((const uint8_t *)"abc", 3U, sha);
    assert(memcmp(sha, exp_sha, 20U) == 0);

    /* RFC 2202 HMAC-SHA1 Test Case 2 */
    uint8_t mac[20];
    static const uint8_t exp_mac[20] = {
        0xef,0xfc,0xdf,0x6a,0xe5,0xeb,0x2f,0xa2,0xd2,0x74,
        0x16,0xd5,0xf1,0x84,0xdf,0x9c,0x25,0x9a,0x7c,0x79
    };
    wifi_hmac_sha1((const uint8_t *)"Jefe", 4U,
                   (const uint8_t *)"what do ya want for nothing?", 28U, mac);
    assert(memcmp(mac, exp_mac, 20U) == 0);

    /* IEEE 802.11i PBKDF2-SHA1 vector: pass="password", ssid="IEEE", iters=4096 */
    uint8_t pmk[32];
    static const uint8_t exp_pmk[32] = {
        0xf4,0x2c,0x6f,0xc5,0x2d,0xf0,0xeb,0xef,0x9e,0xbb,0x4b,0x90,0xb3,0x8a,0x5f,0x90,
        0x2e,0x83,0xfe,0x1b,0x13,0x5a,0x70,0xe2,0x3a,0xed,0x76,0x2e,0x97,0x10,0xa1,0x2e
    };
    wifi_pbkdf2_sha1((const uint8_t *)"password", 8U,
                     (const uint8_t *)"IEEE", 4U, 4096U, pmk, 32U);
    assert(memcmp(pmk, exp_pmk, 32U) == 0);

    /* RFC 3394 Section 4.1 AES-128 Key Unwrap */
    static const uint8_t kek[16] = {
        0x00,0x01,0x02,0x03,0x04,0x05,0x06,0x07,0x08,0x09,0x0a,0x0b,0x0c,0x0d,0x0e,0x0f
    };
    static const uint8_t exp_plain[16] = {
        0x00,0x11,0x22,0x33,0x44,0x55,0x66,0x77,0x88,0x99,0xaa,0xbb,0xcc,0xdd,0xee,0xff
    };
    static const uint8_t cipher[24] = {
        0x1f,0xa6,0x8b,0x0a,0x81,0x12,0xb4,0x47,
        0xae,0xf3,0x4b,0xd8,0xfb,0x5a,0x7b,0x82,
        0x9d,0x3e,0x86,0x23,0x71,0xd2,0xcf,0xe5
    };
    uint8_t out[16];
    assert(wifi_aes128_unwrap(kek, cipher, 2U, out) == 0);
    assert(memcmp(out, exp_plain, 16U) == 0);
    uint8_t bad[24];
    memcpy(bad, cipher, 24);
    bad[0] ^= 1U;
    assert(wifi_aes128_unwrap(kek, bad, 2U, out) == -1);
}

int main(void) {
    test_wpa_crypto_vectors();

    /* 1. Safe read-only USIF2 probe. */
    memset(g_usif_regs, 0, sizeof(g_usif_regs));
    g_usif_regs[0x008 >> 2] = 0x02015181U;
    g_usif_regs[0x140 >> 2] = 0x00000097U;
    struct wifi_ops ops;
    struct mock_ar6k mock;
    memset(&mock, 0, sizeof(mock));
    mock.hi_opt = 0x02U;

    memset(&ops, 0, sizeof(ops));
    ops.ctx = &mock;
    ops.power_on = mock_power_on;
    ops.power_off = mock_power_off;
    ops.bmi_write = mock_bmi_write;
    ops.bmi_read = mock_bmi_read;
    ops.mbox_write = mock_mbox_write;
    ops.mbox_read = mock_mbox_read;

    /* Register eth_rx_cb before wifi_init() to confirm it survives re-init
     * (e.g. wifi_ar6k_boot_fw() calling wifi_init(&s_ar6k_ops)). */
    g_eth_rx_hits = 0U;
    g_eth_rx_type = 0U;
    wifi_set_eth_rx_cb(test_eth_rx_cb, NULL);
    assert(wifi_init(&ops) == WIFI_OK);
    struct wifi_usif_probe probe;
    assert(wifi_probe_usif(&probe) == WIFI_OK);
    assert(probe.bus_ok == 1U && probe.id == 0x02015181U && probe.bgr == 0x97U);

    /* 2. Power on + BMI target info (sentinel path) + Host Interest + LZ download. */
    assert(wifi_power_on() == WIFI_OK);
    struct ath6kl_bmi_target_info tinfo;
    assert(wifi_bmi_get_target_info(&tinfo) == WIFI_OK);
    assert(tinfo.version == 0x31000044U && tinfo.type == TARGET_TYPE_AR6003);

    assert(wifi_configure_ar6003(0x00540000U, 0x00542800U, 0x1234U, 1) == WIFI_OK);
    assert(mock.hi_serial == 1U);
    assert(mock.hi_bdata == 0x00540000U && mock.hi_bdata_init == 1U);
    assert(mock.hi_bext == 0x00542800U);
    assert(mock.hi_end_ram == 0x1234U);
    assert(mock.hi_blk_sz == HIF_SPI_MBOX_BLOCK_SIZE);
    assert(mock.hi_opt == (0x02U | ATH6KL_OPTION_SLEEP_DISABLE));

    uint8_t fw[500];
    memset(fw, 0xA5, sizeof(fw));
    assert(wifi_bmi_fast_download(0x00502070U, fw, sizeof(fw)) == WIFI_OK);
    assert(mock.lz_bytes == sizeof(fw) && mock.lz_addr == 0U);

    uint32_t param = 0x10U;
    assert(wifi_bmi_execute(0x00944C00U, &param) == WIFI_OK && param == 0x45U);
    assert(wifi_bmi_set_app_start(0x00944C00U) == WIFI_OK && mock.app_start == 0x00944C00U);
    assert(wifi_bmi_reg_write(0x00004000U, 0x12345678U) == WIFI_OK);
    uint32_t rv = 0U;
    assert(wifi_bmi_reg_read(0x00004000U, &rv) == WIFI_OK && rv == 0x12345678U);

    assert(wifi_bmi_done() == WIFI_OK);
    assert(wifi_bmi_done() == WIFI_ERR_STATE);

    /* 3. HTC v2.1 start + WMI ready + credit trailer. */
    assert(wifi_htc_start() == WIFI_OK);
    struct wifi_state st;
    wifi_get_state(&st);
    assert(st.htc_version == HTC_VERSION_2P1);
    assert(st.wmi_ctrl_eid == 1U && st.wmi_data_be_eid == 2U);
    assert(st.wmi_data_bk_eid == 3U && st.wmi_data_vi_eid == 4U && st.wmi_data_vo_eid == 5U);

    assert(wifi_wait_wmi_ready(200U) == WIFI_OK);
    wifi_get_state(&st);
    assert(st.link_state == WIFI_STATE_WMI_READY);
    assert(st.htc_credits == 11U); /* 8 initial + 3 trailer */
    assert(st.mac_addr[0] == 0x00 && st.mac_addr[5] == 0x33);

    /* 4. Scan + beacon SSID/RSSI/RSN(WPA2/WPA3) + hidden preservation + scan complete. */
    assert(wifi_scan(WMI_LONG_SCAN) == WIFI_OK);
    assert(mock.last_scan_params_len == 20U);
    assert(mock.last_start_scan_len == 20U);
    assert(mock.last_probed_flag == WMI_PROBED_SSID_ANY);
    assert(mock.saw_need_credit_update == 1);
    wifi_get_state(&st);
    assert(st.htc_credits == 6U); /* 11 - 5 scan WMI cmds */

    const uint8_t b1[6] = { 0x10, 0x20, 0x30, 0x40, 0x50, 0x01 };
    const uint8_t b2[6] = { 0x10, 0x20, 0x30, 0x40, 0x50, 0x02 };
    const uint8_t b3[6] = { 0x10, 0x20, 0x30, 0x40, 0x50, 0x03 };
    const uint8_t b4[6] = { 0x10, 0x20, 0x30, 0x40, 0x50, 0x04 };
    const uint8_t akm_psk[1] = { 2U };
    const uint8_t akm_sae[1] = { 8U };
    const uint8_t akm_trans[2] = { 2U, 8U };
    push_mock_beacon_rsn(&mock, 2412U, 45U, b1, "CatFishNet", 2U /* TKIP grp */, akm_psk, 1U, 1);
    push_mock_beacon(&mock, 2412U, 50U, b1, ""); /* dedup update preserves SSID & sec */
    push_mock_beacon(&mock, 2437U, 20U, b2, "LabAP");
    push_mock_beacon_rsn(&mock, 2422U, 40U, b3, "RouterWPA3", 4U, akm_sae, 1U, 1);
    push_mock_beacon_rsn(&mock, 2422U, 35U, b4, "RouterTrans", 4U, akm_trans, 2U, 1);
    uint8_t sc[6] = { 0x0A, 0x10, 0, 0, 0, 0 }; /* WMI_SCAN_COMPLETE_EVENTID */
    rx_push_htc(&mock, 1U, 0U, sc, 6U, NULL, 0U);
    assert(wifi_poll(8U) == 6);

    struct wifi_bss list[8];
    uint32_t nb = wifi_get_bss_list(list, 8U);
    assert(nb == 4U);
    assert(strcmp(list[0].ssid, "CatFishNet") == 0 && list[0].rssi_dbm == -45);
    assert((list[0].sec_flags & (WIFI_SEC_WPA2 | WIFI_SEC_TKIP | WIFI_SEC_CCMP)) ==
           (WIFI_SEC_WPA2 | WIFI_SEC_TKIP | WIFI_SEC_CCMP));
    assert(list[0].grp_cipher == WMI_CRYPT_TKIP);
    assert(strcmp(list[1].ssid, "LabAP") == 0 && list[1].rssi_dbm == -75 && list[1].sec_flags == 0U);
    assert(strcmp(list[2].ssid, "RouterWPA3") == 0 &&
           (list[2].sec_flags & (WIFI_SEC_WPA2 | WIFI_SEC_WPA3)) == WIFI_SEC_WPA3);
    assert(strcmp(list[3].ssid, "RouterTrans") == 0 &&
           (list[3].sec_flags & (WIFI_SEC_WPA2 | WIFI_SEC_WPA3)) == (WIFI_SEC_WPA2 | WIFI_SEC_WPA3));

    /* Targeted SSID probe scan. */
    assert(wifi_scan_ssid(WMI_LONG_SCAN, "GuestAP") == WIFI_OK);
    assert(mock.last_probed_flag == WMI_PROBED_SSID_SPECIFIC);
    assert(mock.last_probed_ssid_len == 7U && strcmp(mock.last_probed_ssid, "GuestAP") == 0);
    rx_push_htc(&mock, 1U, 0U, sc, 6U, NULL, 0U);
    assert(wifi_poll(4U) == 1);
    /* Restore CatFishNet entry in cache to test TKIP group cipher auto-select. */
    push_mock_beacon_rsn(&mock, 2412U, 50U, b1, "CatFishNet", 2U, akm_psk, 1U, 1);
    assert(wifi_poll(4U) == 1);

    /* 5. Connect WPA2-PSK (52 B AR6003 cmd + WMI_CRYPT_*), disconnect, command error, power off. */
    assert(wifi_connect_wpa2_psk("CatFishNet", 0U) == WIFI_OK);
    assert(mock.last_connect_len == 52U);
    assert(mock.last_connect_auth == WMI_WPA2_PSK_AUTH);
    assert(mock.last_connect_cipher == WMI_CRYPT_AES);
    assert(mock.last_connect_grp_cipher == WMI_CRYPT_TKIP);
    assert(strcmp(mock.last_connect_ssid, "CatFishNet") == 0);
    assert(wifi_poll(4U) == 1);
    wifi_get_state(&st);
    assert(st.link_state == WIFI_STATE_CONNECTED && st.conn_freq_mhz == 2412U);

    assert(wifi_disconnect() == WIFI_OK);
    assert(wifi_poll(4U) == 1);
    wifi_get_state(&st);
    assert(st.link_state == WIFI_STATE_WMI_READY && st.last_disconn_reason == 3U);

    /* 5a. Open network uses WMI_CRYPT_NONE. */
    assert(wifi_connect_open("LabAP", 2437U) == WIFI_OK);
    assert(mock.last_connect_len == 52U);
    assert(mock.last_connect_cipher == WMI_CRYPT_NONE);
    assert(mock.last_connect_grp_cipher == WMI_CRYPT_NONE);
    assert(wifi_poll(4U) == 1);
    assert(wifi_disconnect() == WIFI_OK);
    assert(wifi_poll(4U) == 1);

    /* 5b. Full host-side WPA2-PSK 4-way handshake (matches stock CODE: NO 0x48,
     * WMI_SET_APPIE 0x3F, ctrl_flags=0x04, EAPOL M1->M2->M3->M4 before PTK/GTK). */
    assert(wifi_connect_wpa2_psk_passphrase("CatFishNet", "short", 2412U) == WIFI_ERR_INVAL);
    uint8_t anonce[32], snonce[32], pmk[32], ptk[48], gtk[16], gtk2[16];
    for (uint32_t i = 0U; i < 32U; i++) {
        anonce[i] = (uint8_t)(0xA0U + i);
        snonce[i] = (uint8_t)(0x50U + i);
    }
    for (uint32_t i = 0U; i < 16U; i++) {
        gtk[i] = (uint8_t)(0xC0U + i);
        gtk2[i] = (uint8_t)(0xD0U + i);
    }
    wifi_wpa_set_snonce_override(snonce);
    mock.saw_passphrase_cmd = 0;
    mock.last_appie_len = 0U;
    mock.tx_order_len = 0U;
    mock.pstream_count = 0U;
    mock.sync_cmd_count = 0U;
    mock.data_sync_count = 0U;
    mock.gtk_install_count = 0U;
    mock.suppress_auto_connect_ev = 1;

    assert(wifi_connect_wpa2_psk_passphrase("CatFishNet", "supersecret123", 0U) == WIFI_OK);
    assert(mock.saw_passphrase_cmd == 0);
    assert(mock.last_appie_type == WMI_FRAME_ASSOC_REQ && mock.last_appie_len == 22U);
    assert(mock.last_appie[0] == 0x30U && mock.last_appie[7] == 2U); /* TKIP grp from cache */
    assert(mock.last_connect_flags == WMI_CONNECT_IGNORE_WPAx_GROUP_CIPHER);
    assert(memcmp(mock.last_connect_bssid, b1, 6U) == 0);

    /* Push WMI_CONNECT_EVENTID (802.11 assoc complete) -> still CONNECTING until 4-way done. */
    uint8_t cev[6 + 16];
    memset(cev, 0, sizeof(cev));
    w_le16(cev + 0, WMI_CONNECT_EVENTID);
    w_le16(cev + 6, 2412U);
    memcpy(cev + 8, b1, 6U);
    rx_push_htc(&mock, 1U, 0U, cev, sizeof(cev), NULL, 0U);
    assert(wifi_poll(4U) == 1);
    wifi_get_state(&st);
    assert(st.assoc_ok == 1U && st.link_state == WIFI_STATE_CONNECTING);
    assert(st.eapol_state == WIFI_EAPOL_WAIT_M1);

    /* Derive expected PMK/PTK for AP verification. */
    wifi_pbkdf2_sha1((const uint8_t *)"supersecret123", 14U,
                     (const uint8_t *)"CatFishNet", 10U, 4096U, pmk, 32U);
    wifi_wpa_prf384(pmk, b1, st.mac_addr, anonce, snonce, ptk);

    /* Invalid GTK length (8 B) must be rejected by wifi_wpa_parse_gtk_kde. */
    {
        uint8_t bad_kde[16] = { 0xDDU, 14U, 0x00U, 0x0FU, 0xACU, 0x01U, 1U, 0U,
                                1, 2, 3, 4, 5, 6, 7, 8 };
        uint8_t gid = 0U, gbuf[32], glen = 0U;
        assert(wifi_wpa_parse_gtk_kde(bad_kde, sizeof(bad_kde), &gid, gbuf, &glen) != 0);
    }

    /* AP sends spoofed EAPOL-Key M1/4 from wrong src_mac -> must be ignored. */
    uint8_t m1[99];
    memset(m1, 0, sizeof(m1));
    m1[0] = 1U; m1[1] = 3U; m1[2] = 0U; m1[3] = 95U;
    m1[4] = 2U; m1[5] = 0x00U; m1[6] = 0x8AU; /* Pairwise | Ack | ver=2 */
    m1[7] = 0U; m1[8] = 16U;
    m1[16] = 1U; /* replay=1 */
    memcpy(m1 + 17, anonce, 32U);
    {
        uint8_t evil_mac[6] = { 0xDE, 0xAD, 0xBE, 0xEF, 0x00, 0x99 };
        rx_push_eapol_from_ap(&mock, evil_mac, st.mac_addr, m1, sizeof(m1));
        assert(wifi_poll(4U) == 1);
        wifi_get_state(&st);
        assert(st.eapol_state == WIFI_EAPOL_WAIT_M1 && st.eapol_tx_count == 0U);
    }

    /* Non-EAPOL data frame before PTK install must NOT reach eth_rx_cb. */
    {
        uint8_t pre_arp[6 + 22 + 28];
        memset(pre_arp, 0, sizeof(pre_arp));
        pre_arp[20] = 0xAA; pre_arp[21] = 0xAA; pre_arp[22] = 0x03;
        pre_arp[26] = 0x08; pre_arp[27] = 0x06;
        rx_push_htc(&mock, 2U, 0U, pre_arp, sizeof(pre_arp), NULL, 0U);
        assert(wifi_poll(4U) == 1);
        assert(g_eth_rx_hits == 0U);
    }

    /* AP sends legitimate EAPOL-Key M1/4. */
    rx_push_eapol_from_ap(&mock, b1, st.mac_addr, m1, sizeof(m1));
    assert(wifi_poll(4U) == 1);
    wifi_get_state(&st);
    assert(st.eapol_state == WIFI_EAPOL_M2_SENT && st.eapol_tx_count == 1U);
    /* Verify implicit WMI_CREATE_PSTREAM_CMDID (64 B, AC_BE) fired before M2. */
    assert(mock.pstream_count == 1U && mock.last_pstream_len == 64U);
    assert(r_le32(mock.last_pstream + 8U) == 5000U);
    assert(mock.last_pstream[56] == WMM_AC_BE);
    assert(mock.last_pstream[61] == WMI_IMPLICIT_PSTREAM);
    assert(mock.last_pstream[62] == 0U);
    /* Verify M2 framing (HTC 6 + WMI_DATA_HDR 6 + DOT3/SNAP 22 + EAPOL 121 = 155 B) & MIC. */
    assert(mock.last_data_tx_len == 6U + 6U + 22U + 121U);
    assert(mock.last_data_tx[0] == 2U);
    assert(mock.last_data_tx[32] == 0x88U && mock.last_data_tx[33] == 0x8EU);
    uint8_t m2_chk[121], m2_mic[16], calc[20];
    memcpy(m2_chk, mock.last_data_tx + 34, sizeof(m2_chk));
    memcpy(m2_mic, m2_chk + 81, 16);
    memset(m2_chk + 81, 0, 16);
    wifi_hmac_sha1(ptk, 16U, m2_chk, sizeof(m2_chk), calc);
    assert(memcmp(m2_mic, calc, 16U) == 0);
    assert(m2_chk[98] == 22U && m2_chk[99] == 0x30U);

    /* AP sends EAPOL-Key M3/4 with AES-128-KW wrapped GTK KDE (key_id=1). */
    uint8_t kde[24];
    memset(kde, 0, sizeof(kde));
    kde[0] = 0xDDU; kde[1] = 22U;
    kde[2] = 0x00U; kde[3] = 0x0FU; kde[4] = 0xACU; kde[5] = 0x01U;
    kde[6] = 1U; /* key_id=1 */
    memcpy(kde + 8, gtk, 16U);
    uint8_t m3[99 + 32];
    memset(m3, 0, sizeof(m3));
    m3[0] = 1U; m3[1] = 3U; m3[2] = 0U; m3[3] = 95U + 32U;
    m3[4] = 2U; m3[5] = 0x13U; m3[6] = 0xCAU; /* Encrypted|Secure|MIC|Ack|Install|Pairwise|v2 */
    m3[7] = 0U; m3[8] = 16U;
    m3[16] = 2U; /* replay=2 */
    memcpy(m3 + 17, anonce, 32U);
    m3[65] = 0x42U; /* RSC[0] */
    m3[97] = 0U; m3[98] = 32U;
    t_aes128_wrap(ptk + 16U, kde, 3U, m3 + 99);
    wifi_hmac_sha1(ptk, 16U, m3, sizeof(m3), calc);
    memcpy(m3 + 81, calc, 16U);

    mock.tx_order_len = 0U;
    rx_push_eapol_from_ap(&mock, b1, st.mac_addr, m3, sizeof(m3));
    assert(wifi_poll(4U) == 1);
    wifi_get_state(&st);
    assert(st.link_state == WIFI_STATE_CONNECTED);
    assert(st.eapol_state == WIFI_EAPOL_DONE && st.key_ptk_ok == 1U && st.key_gtk_ok == 1U);
    /* Verify strict ordering: M4 -> SYNC -> DATA_SYNC -> PTK -> SYNC -> DATA_SYNC -> GTK! */
    assert(mock.tx_order_len == 7U &&
           mock.tx_order[0] == 0x01U &&
           mock.tx_order[1] == 0x04U &&
           mock.tx_order[2] == 0x05U &&
           mock.tx_order[3] == 0x10U &&
           mock.tx_order[4] == 0x04U &&
           mock.tx_order[5] == 0x05U &&
           mock.tx_order[6] == 0x20U);
    assert(mock.sync_cmd_count == 2U && mock.data_sync_count == 2U &&
           mock.last_sync_map == (1U << WMM_AC_BE));
    assert(mock.ptk_cmd[0] == 0U && mock.ptk_cmd[1] == WMI_CRYPT_AES &&
           mock.ptk_cmd[2] == WMI_KEY_USAGE_PAIRWISE && mock.ptk_cmd[3] == 16U &&
           mock.ptk_cmd[44] == WMI_KEY_OP_INIT_VAL);
    assert(memcmp(mock.ptk_cmd + 12, ptk + 32U, 16U) == 0);
    assert(memcmp(mock.ptk_cmd + 45, b1, 6U) == 0);
    static const uint8_t zero_mac[6] = { 0U };
    assert(mock.gtk_cmd[0] == 1U && mock.gtk_cmd[1] == WMI_CRYPT_AES &&
           mock.gtk_cmd[2] == WMI_KEY_USAGE_GROUP && mock.gtk_cmd[3] == 16U &&
           mock.gtk_cmd[4] == 0x42U && mock.gtk_cmd[44] == WMI_KEY_OP_INIT_VAL);
    assert(memcmp(mock.gtk_cmd + 12, gtk, 16U) == 0);
    assert(memcmp(mock.gtk_cmd + 45, zero_mac, 6U) == 0);

    /* Group Key Rekey M1/2 -> sends G2 and installs GTK key_id=2. */
    kde[6] = 2U;
    memcpy(kde + 8, gtk2, 16U);
    uint8_t g1[99 + 32];
    memset(g1, 0, sizeof(g1));
    g1[0] = 1U; g1[1] = 3U; g1[2] = 0U; g1[3] = 95U + 32U;
    g1[4] = 2U; g1[5] = 0x13U; g1[6] = 0x82U; /* Encrypted|Secure|MIC|Ack|v2 (Group) */
    g1[16] = 3U;
    g1[97] = 0U; g1[98] = 32U;
    t_aes128_wrap(ptk + 16U, kde, 3U, g1 + 99);
    wifi_hmac_sha1(ptk, 16U, g1, sizeof(g1), calc);
    memcpy(g1 + 81, calc, 16U);
    rx_push_eapol_from_ap(&mock, b1, st.mac_addr, g1, sizeof(g1));
    assert(wifi_poll(4U) == 1);
    assert(mock.gtk_install_count == 2U && mock.gtk_cmd[0] == 2U);
    assert(memcmp(mock.gtk_cmd + 12, gtk2, 16U) == 0);

    /* KRACK replay: replaying G1 (replay=3) and M3 (replay=2) must NOT reinstall keys. */
    uint32_t tx_before = mock.tx_order_len;
    rx_push_eapol_from_ap(&mock, b1, st.mac_addr, g1, sizeof(g1));
    rx_push_eapol_from_ap(&mock, b1, st.mac_addr, m3, sizeof(m3));
    assert(wifi_poll(4U) == 2);
    assert(mock.gtk_install_count == 2U && mock.tx_order_len == tx_before);

    /* KRACK duplicate-GTK with higher replay=4 must NOT call install_gtk_key again. */
    g1[16] = 4U;
    memset(g1 + 81, 0, 16U);
    wifi_hmac_sha1(ptk, 16U, g1, sizeof(g1), calc);
    memcpy(g1 + 81, calc, 16U);
    rx_push_eapol_from_ap(&mock, b1, st.mac_addr, g1, sizeof(g1));
    assert(wifi_poll(4U) == 1);
    assert(mock.gtk_install_count == 2U);

    /* KRACK M3 with higher replay=5 must NOT reinstall PTK (CVE-2017-13077). */
    m3[16] = 5U;
    memset(m3 + 81, 0, 16U);
    wifi_hmac_sha1(ptk, 16U, m3, sizeof(m3), calc);
    memcpy(m3 + 81, calc, 16U);
    tx_before = mock.tx_order_len;
    rx_push_eapol_from_ap(&mock, b1, st.mac_addr, m3, sizeof(m3));
    assert(wifi_poll(4U) == 1);
    /* Only M4 sent (no 0x10 PTK reinstall on tx_order). */
    for (uint32_t ti = tx_before; ti < mock.tx_order_len; ti++) {
        assert(mock.tx_order[ti] != 0x10U);
    }

    wifi_wpa_set_snonce_override(NULL);
    mock.suppress_auto_connect_ev = 0;

    /* Verify eth_rx_cb survived wifi_init() and EAPOL frames, and receives ARP. */
    assert(g_eth_rx_hits == 0U);
    uint8_t arp_pkt[6 + 22 + 28];
    memset(arp_pkt, 0, sizeof(arp_pkt));
    arp_pkt[20] = 0xAA; arp_pkt[21] = 0xAA; arp_pkt[22] = 0x03;
    arp_pkt[26] = 0x08; arp_pkt[27] = 0x06; /* ARP */
    rx_push_htc(&mock, 2U, 0U, arp_pkt, sizeof(arp_pkt), NULL, 0U);
    assert(wifi_poll(4U) == 1);
    assert(g_eth_rx_hits == 1U && g_eth_rx_type == 0x0806U);
    wifi_set_eth_rx_cb(NULL, NULL);

    /* Verify conn_ssid & conn_freq_mhz populated from scan cache. */
    wifi_get_state(&st);
    assert(strcmp(st.conn_ssid, "CatFishNet") == 0 && st.conn_freq_mhz == 2412U);

    /* Power-mode switching: MAX_PERF (2) <-> REC_POWER (1) + idempotency. */
    assert(wifi_set_power_mode(0U) == WIFI_ERR_INVAL);
    assert(wifi_set_power_mode(WMI_POWER_MODE_MAX_PERF) == WIFI_OK);
    assert(mock.power_mode_count == 1U && mock.last_power_mode == WMI_POWER_MODE_MAX_PERF);
    assert(wifi_set_power_mode(WMI_POWER_MODE_MAX_PERF) == WIFI_OK);
    assert(mock.power_mode_count == 1U);
    wifi_get_state(&st);
    assert(st.power_mode == WMI_POWER_MODE_MAX_PERF);
    assert(wifi_set_power_mode(WMI_POWER_MODE_REC_POWER) == WIFI_OK);
    assert(mock.power_mode_count == 2U && mock.last_power_mode == WMI_POWER_MODE_REC_POWER);
    wifi_get_state(&st);
    assert(st.power_mode == WMI_POWER_MODE_REC_POWER);

    /* Scanning while connected must preserve WIFI_STATE_CONNECTED and clear st.scanning. */
    assert(wifi_scan(WMI_SHORT_SCAN) == WIFI_OK);
    wifi_get_state(&st);
    assert(st.link_state == WIFI_STATE_CONNECTED && st.scanning == 1U);
    uint8_t sc_done[6] = { 0x0A, 0x10, 0, 0, 0, 0 };
    rx_push_htc(&mock, 1U, 0U, sc_done, 6U, NULL, 0U);
    assert(wifi_poll(4U) == 1);
    wifi_get_state(&st);
    assert(st.link_state == WIFI_STATE_CONNECTED && st.scanning == 0U);

    assert(wifi_disconnect() == WIFI_OK);
    assert(wifi_poll(4U) == 1);

    uint8_t err_ev[9];
    memset(err_ev, 0, sizeof(err_ev));
    w_le16(err_ev + 0, WMI_CMDERROR_EVENTID);
    w_le16(err_ev + 6, WMI_CONNECT_CMDID);
    err_ev[8] = 2U;
    rx_push_htc(&mock, 1U, 0U, err_ev, sizeof(err_ev), NULL, 0U);
    assert(wifi_poll(4U) == 1);
    wifi_get_state(&st);
    assert(st.last_wmi_err_cmd == WMI_CONNECT_CMDID && st.last_wmi_err_code == 2U);

    assert(wifi_power_off() == WIFI_OK);
    wifi_get_state(&st);
    assert(st.link_state == WIFI_STATE_OFF && mock.powered == 0);

    /* Truncated HTC READY payload (payld_len + HTC_HDR_LENGTH > got) -> WIFI_ERR_PROTO. */
    {
        uint8_t bad_hdr[6] = { HTC_ENDPOINT_0, 0U, 0x20U, 0x00U, 0U, 0U };
        mock.rx_head = mock.rx_tail = 0U;
        rx_push(&mock, bad_hdr, sizeof(bad_hdr));
        assert(wifi_htc_start() == WIFI_ERR_PROTO);
    }

    /* 6. Read-only USIF2 + PCL dump, then opt-in SPI init & polled xfer. */
    memset(g_pcl_regs, 0, sizeof(g_pcl_regs));
    g_usif_regs[USIF2_OFF_ID >> 2] = 0x000001C0U;
    g_usif_regs[USIF2_OFF_SWCID >> 2] = 0x02015181U;
    g_pcl_regs[(WIFI_PCL_WLAN_INT_53 - 0xE4800000U) >> 2] = 0x0000C100U;
    struct wifi_usif2_regs ur;
    g_allow_mmio_wr = 0;
    wifi_usif2_dump_regs(&ur);
    assert(ur.id == 0x1C0U && ur.swcid == 0x02015181U && ur.pcl53_int == 0xC100U);

    g_allow_mmio_wr = 1;
    assert(wifi_usif2_spi_init(0U) == WIFI_ERR_INVAL);
    assert(wifi_usif2_spi_init(16U) == WIFI_OK);
    assert((g_usif_regs[USIF2_OFF_MODE_CFG_TRUE >> 2] & 0x0A03U) == 0x0A03U);
    assert((g_usif_regs[USIF2_OFF_PRTC_CFG_TRUE >> 2] & 0xFFU) == 0x88U);
    assert((g_usif_regs[USIF2_OFF_FIFO_CFG_TRUE >> 2] & 0xFFU) == 0x88U);
    assert(g_usif_regs[USIF2_OFF_MRPS_CTRL >> 2] == 0x0FFFU);
    assert((g_usif_regs[USIF2_OFF_BGR >> 2] & 0x1FFU) == 16U);
    assert(g_usif_regs[USIF2_OFF_FDIV_CFG >> 2] == 0U);
    assert(g_usif_regs[USIF2_OFF_CLC_CNT >> 2] == 1U);
    assert(g_usif_regs[USIF2_OFF_CLC >> 2] == USIF2_CLC_RUN);
    assert((g_usif_regs[USIF2_OFF_CLC_STAT >> 2] & (USIF2_CLC_STAT_RUN | USIF2_CLC_STAT_MODEN)) ==
           (USIF2_CLC_STAT_RUN | USIF2_CLC_STAT_MODEN));
    const uint8_t tx[2] = { 0x01U, 0x02U };
    uint8_t rx[2] = { 0U, 0U };
    assert(wifi_usif2_spi_xfer(tx, rx, 2U) == WIFI_OK);
    assert(rx[0] == 0x5AU && rx[1] == 0x5AU);
    wifi_usif2_set_pinmux(1);
    wifi_usif2_dump_regs(&ur);
    assert(ur.pcl51 == WIFI_PCL51_USIF2_M0 && ur.pcl52 == WIFI_PCL52_USIF2_M0);
    assert(ur.pcl53_int == WIFI_PCL53_WLAN_INT_M0 && ur.pcl54 == WIFI_PCL54_USIF2_CS_M0);
    assert(ur.pcl61 == WIFI_PCL61_USIF2_CLK_M0);
    wifi_usif2_set_pinmux(0);
    wifi_usif2_dump_regs(&ur);
    assert(ur.pcl51 == WIFI_PCL_GPIO_DEFAULT && ur.pcl61 == WIFI_PCL_GPIO_DEFAULT);

    /* 7. Full AR6005G power_up -> reg_read/write -> power_down sequence. */
    assert(wifi_ar6k_power_up(16U) == WIFI_OK);
    assert(g_mock_pmu_gpo == 0x11U);
    assert(g_pcl_regs[(WIFI_PCL_WLAN_RESET_39 - 0xE4800000U) >> 2] == WIFI_PCL39_RESET_HI);
    assert(g_pcl_regs[(WIFI_PCL_USIF2_54 - 0xE4800000U) >> 2] == WIFI_PCL54_USIF2_CS_HI);
    uint16_t rv16 = 0U;
    assert(wifi_ar6k_reg_read(AR6K_SPI_REG_WRBUF_SPC, &rv16) == WIFI_OK);
    assert(rv16 == 0x5A5AU);
    assert(wifi_ar6k_reg_write(AR6K_SPI_REG_CONFIG, 0x0001U) == WIFI_OK);
    assert(g_pcl_regs[(WIFI_PCL_USIF2_54 - 0xE4800000U) >> 2] == WIFI_PCL54_USIF2_CS_HI);
    /* Mock HOST_CTRL_CONFIG (0x0700) returns 0 (ENABLE auto-cleared). */
    g_usif_regs[USIF2_OFF_ID >> 2] = 0xC3U;
    uint8_t eb[4] = { 0U, 0U, 0U, 0U };
    assert(wifi_ar6k_ext_read(0x0400U, eb, 4U) == WIFI_ERR_TIMEOUT || eb[0] == 0x5AU);
    assert(wifi_ar6k_dma_write(0x0FFCU, eb, 4U) == WIFI_OK);
    assert(wifi_ar6k_dma_read(0x0FFCU, eb, 4U) == WIFI_OK);
    assert(eb[0] == 0x5AU && eb[3] == 0x5AU);

    /* 8. Verify raised 2048 B SPI/DMA limit, 2049 B rejection, and target IRQ enable. */
    static uint8_t big_buf[2049];
    memset(big_buf, 0x3C, sizeof(big_buf));
    assert(wifi_usif2_spi_xfer(big_buf, big_buf, 1664U) == WIFI_OK);
    assert(wifi_usif2_spi_xfer(big_buf, big_buf, 2049U) == WIFI_ERR_INVAL);
    assert(wifi_ar6k_dma_write(0x0800U, big_buf, 1664U) == WIFI_OK);
    assert(wifi_ar6k_dma_write(0x0800U, big_buf, 2049U) == WIFI_ERR_INVAL);
    assert(wifi_ar6k_dma_read(0x0800U, big_buf, 1664U) == WIFI_OK);
    assert(wifi_ar6k_dma_read(0x0800U, big_buf, 2049U) == WIFI_ERR_INVAL);
    assert(wifi_ar6k_enable_target_irqs() == WIFI_ERR_TIMEOUT); /* mock status reg lacks DONE bit */
    const struct wifi_ops *hw_ops = wifi_ar6k_get_ops();
    assert(hw_ops != NULL && hw_ops->mbox_write != NULL && hw_ops->mbox_read != NULL);
    /* Non-4B-aligned MBOX write (6 B -> padded to 8 B at 0x0FF8) succeeds via mock SPI. */
    const uint8_t htc_msg[6] = { 0U, 0U, 0U, 0U, 0U, 0U };
    assert(hw_ops->mbox_write(NULL, 0U, htc_msg, 6U) == WIFI_OK);
    assert(hw_ops->mbox_write(NULL, 0U, htc_msg, 2049U) == WIFI_ERR_INVAL);
    /* Empty mbox_read fallback: mock ext_read times out (STATUS bit 0 == 0),
     * then RDBUF_AVA == 0 returns WIFI_OK with 0 B using 1-byte MRPS framing. */
    g_mock_rxd = 0U;
    g_usif_regs[USIF2_OFF_MRPS_CTRL >> 2] = 0U;
    uint8_t mbox_buf[32];
    uint32_t mbox_got = 99U;
    assert(hw_ops->mbox_read(NULL, 0U, mbox_buf, sizeof(mbox_buf), &mbox_got) == WIFI_OK);
    assert(mbox_got == 0U);
    assert(g_usif_regs[USIF2_OFF_MRPS_CTRL >> 2] == 1U);
    g_mock_rxd = 0x5AU;
    assert(wifi_ar6k_power_down() == WIFI_OK);
    assert(g_mock_pmu_gpo == 0x10U);
    assert(g_pcl_regs[(WIFI_PCL_WLAN_RESET_39 - 0xE4800000U) >> 2] == WIFI_PCL39_RESET_LOW);
    g_allow_mmio_wr = 0;

    printf("[PASS] test_wifi (AR6005G/AR6K BMI+HTC+WMI + USIF2 probe ok)\n");
    return 0;
}
