/*
 * wifi.c - AR6005G/AR6003 HTC, WMI, scan, connect, and polling layer.
 */
#include "wifi_priv.h"

/* ---------- Adapted upstream ath6kl HTC & WMI layer ---------- */

static int htc_send(uint8_t eid, uint8_t flags, const uint8_t *payload, uint16_t payld_len) {
    if (wifi_priv_ops.mbox_write == NULL) {
        return WIFI_ERR_NO_HW;
    }
    if ((uint32_t)payld_len + HTC_HDR_LENGTH > sizeof(wifi_priv_tx_buf)) {
        return WIFI_ERR_INVAL;
    }
    wifi_priv_tx_buf[0] = eid;
    wifi_priv_tx_buf[1] = flags;
    wifi_priv_put_le16(wifi_priv_tx_buf + 2U, payld_len);
    wifi_priv_tx_buf[4] = 0U;
    wifi_priv_tx_buf[5] = 0U;
    if (payld_len > 0U && payload != NULL) {
        wifi_priv_copy(wifi_priv_tx_buf + HTC_HDR_LENGTH, payload, payld_len);
    }
    return wifi_priv_ops.mbox_write(wifi_priv_ops.ctx, 0U, wifi_priv_tx_buf, (uint32_t)payld_len + HTC_HDR_LENGTH);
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
                uint32_t sum = (uint32_t)wifi_priv_st.htc_credits + credits;
                wifi_priv_st.htc_credits = (sum > 0xFFFFU) ? 0xFFFFU : (uint16_t)sum;
            }
        }
        off += rlen;
    }
}

static int htc_connect_service(uint16_t svc_id, uint8_t *out_eid) {
    uint8_t msg[sizeof(struct htc_conn_service_msg)];
    wifi_priv_zero(msg, sizeof(msg));
    wifi_priv_put_le16(msg + 0U, HTC_MSG_CONN_SVC_ID);
    wifi_priv_put_le16(msg + 2U, svc_id);

    int rc = htc_send(HTC_ENDPOINT_0, 0U, msg, (uint16_t)sizeof(msg));
    if (rc != WIFI_OK) {
        return rc;
    }
    for (uint32_t tries = 0U; tries < WIFI_MAX_CTRL_POLL; tries++) {
        uint32_t got = 0U;
        rc = wifi_priv_ops.mbox_read(wifi_priv_ops.ctx, 0U, wifi_priv_rx_buf, (uint32_t)sizeof(wifi_priv_rx_buf), &got);
        if (rc == WIFI_ERR_TIMEOUT) {
            got = 0U;
        } else if (rc != WIFI_OK) {
            return rc;
        }
        if (got >= HTC_HDR_LENGTH) {
            uint16_t payld_len = wifi_priv_get_le16(wifi_priv_rx_buf + 2U);
            if ((uint32_t)payld_len + HTC_HDR_LENGTH > got) {
                return WIFI_ERR_PROTO;
            }
            uint32_t data_len = payld_len;
            if ((wifi_priv_rx_buf[1] & HTC_FLG_RX_TRAILER) != 0U) {
                uint8_t tlen = wifi_priv_rx_buf[4];
                if (tlen <= data_len) {
                    data_len -= tlen;
                    htc_parse_trailer(wifi_priv_rx_buf + HTC_HDR_LENGTH + data_len, tlen);
                }
            }
            if (wifi_priv_rx_buf[0] == HTC_ENDPOINT_0 &&
                data_len >= sizeof(struct htc_conn_service_resp)) {
                const uint8_t *p = wifi_priv_rx_buf + HTC_HDR_LENGTH;
                if (wifi_priv_get_le16(p) == HTC_MSG_CONN_SVC_RESP_ID &&
                    wifi_priv_get_le16(p + 2U) == svc_id) {
                    if (p[4] != HTC_SERVICE_SUCCESS || p[5] >= HTC_ENDPOINT_MAX) {
                        return WIFI_ERR_PROTO;
                    }
                    *out_eid = p[5];
                    return WIFI_OK;
                }
            }
            continue;
        }
        if (wifi_priv_ops.msleep != NULL) {
            wifi_priv_ops.msleep(wifi_priv_ops.ctx, 10U);
        }
    }
    return WIFI_ERR_TIMEOUT;
}

int wifi_htc_start(void) {
    if (wifi_priv_ops.mbox_read == NULL || wifi_priv_ops.mbox_write == NULL) {
        return WIFI_ERR_NO_HW;
    }

    uint32_t got = 0U;
    int rc = WIFI_ERR_TIMEOUT;
    uint32_t ready_data_len = 0U;
    for (uint32_t tries = 0U; tries < WIFI_MAX_CTRL_POLL; tries++) {
        got = 0U;
        rc = wifi_priv_ops.mbox_read(wifi_priv_ops.ctx, 0U, wifi_priv_rx_buf, (uint32_t)sizeof(wifi_priv_rx_buf), &got);
        if (rc == WIFI_ERR_TIMEOUT) {
            got = 0U;
        } else if (rc != WIFI_OK) {
            return rc;
        }
        if (got >= HTC_HDR_LENGTH) {
            uint16_t payld_len = wifi_priv_get_le16(wifi_priv_rx_buf + 2U);
            if ((uint32_t)payld_len + HTC_HDR_LENGTH > got) {
                return WIFI_ERR_PROTO;
            }
            uint32_t data_len = payld_len;
            if ((wifi_priv_rx_buf[1] & HTC_FLG_RX_TRAILER) != 0U) {
                uint8_t tlen = wifi_priv_rx_buf[4];
                if (tlen <= data_len) {
                    data_len -= tlen;
                    htc_parse_trailer(wifi_priv_rx_buf + HTC_HDR_LENGTH + data_len, tlen);
                }
            }
            if (data_len >= sizeof(struct htc_ready_msg) &&
                wifi_priv_rx_buf[0] == HTC_ENDPOINT_0 &&
                wifi_priv_get_le16(wifi_priv_rx_buf + HTC_HDR_LENGTH) == HTC_MSG_READY_ID) {
                ready_data_len = data_len;
                break;
            }
        }
        got = 0U;
        if (wifi_priv_ops.msleep != NULL) {
            wifi_priv_ops.msleep(wifi_priv_ops.ctx, 20U);
        }
    }
    if (got == 0U) {
        return WIFI_ERR_TIMEOUT;
    }

    const uint8_t *p = wifi_priv_rx_buf + HTC_HDR_LENGTH;
    wifi_priv_st.htc_credits = wifi_priv_get_le16(p + 2U);
    wifi_priv_st.htc_credit_sz = wifi_priv_get_le16(p + 4U);
    wifi_priv_st.htc_version = (ready_data_len >= sizeof(struct htc_ready_ext_msg))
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

    wifi_priv_st.wmi_ctrl_eid = ctrl_eid;
    wifi_priv_st.wmi_data_be_eid = data_be_eid;
    wifi_priv_st.wmi_data_bk_eid = data_bk_eid;
    wifi_priv_st.wmi_data_vi_eid = data_vi_eid;
    wifi_priv_st.wmi_data_vo_eid = data_vo_eid;

    if (wifi_priv_st.htc_version >= HTC_VERSION_2P1) {
        uint8_t msg[sizeof(struct htc_setup_comp_ext_msg)];
        wifi_priv_zero(msg, sizeof(msg));
        wifi_priv_put_le16(msg + 0U, HTC_MSG_SETUP_COMPLETE_EX_ID);
        rc = htc_send(HTC_ENDPOINT_0, 0U, msg, (uint16_t)sizeof(msg));
    } else {
        uint8_t msg[sizeof(struct htc_setup_comp_msg)];
        wifi_priv_put_le16(msg + 0U, HTC_MSG_SETUP_COMPLETE_ID);
        rc = htc_send(HTC_ENDPOINT_0, 0U, msg, (uint16_t)sizeof(msg));
    }
    if (rc != WIFI_OK) {
        return rc;
    }

    wifi_priv_st.link_state = WIFI_STATE_HTC_READY;
    wifi_priv_pstream_be_created = 0U;
    return WIFI_OK;
}

uint8_t wifi_priv_htc_tx_flags(void) {
    return (wifi_priv_st.htc_credits <= 12U) ? HTC_FLAGS_NEED_CREDIT_UPDATE : 0U;
}

void wifi_priv_htc_consume_credits(uint32_t total_len) {
    if (wifi_priv_st.htc_credit_sz == 0U) {
        return;
    }
    uint32_t used = (total_len + (uint32_t)wifi_priv_st.htc_credit_sz - 1U) /
                    (uint32_t)wifi_priv_st.htc_credit_sz;
    if (used == 0U) {
        used = 1U;
    }
    wifi_priv_st.htc_credits = (used >= wifi_priv_st.htc_credits)
                           ? 0U
                           : (uint16_t)(wifi_priv_st.htc_credits - used);
}

int wifi_wait_wmi_ready(uint32_t timeout_ms) {
    if (wifi_priv_ops.mbox_read == NULL) {
        return WIFI_ERR_NO_HW;
    }
    uint32_t elapsed = 0U;
    uint32_t max_iters = (timeout_ms / 20U) + 1U;
    for (uint32_t i = 0U; i < max_iters; i++) {
        int prc = wifi_poll(8U);
        if (prc < 0) {
            return prc;
        }
        if (wifi_priv_st.link_state >= WIFI_STATE_WMI_READY) {
            return WIFI_OK;
        }
        if (elapsed >= timeout_ms) {
            break;
        }
        if (wifi_priv_ops.msleep != NULL) {
            wifi_priv_ops.msleep(wifi_priv_ops.ctx, 20U);
        }
        elapsed += 20U;
    }
    return WIFI_ERR_TIMEOUT;
}

int wifi_priv_wmi_send(uint16_t cmd_id, const uint8_t *body, uint16_t body_len) {
    if (wifi_priv_st.wmi_ctrl_eid >= HTC_ENDPOINT_MAX) {
        return WIFI_ERR_STATE;
    }
    if ((uint32_t)body_len + sizeof(struct wmi_cmd_hdr) + HTC_HDR_LENGTH > sizeof(wifi_priv_tx_buf)) {
        return WIFI_ERR_INVAL;
    }
    uint16_t wmi_len = (uint16_t)(sizeof(struct wmi_cmd_hdr) + body_len);
    uint32_t total_len = (uint32_t)wmi_len + HTC_HDR_LENGTH;
    wifi_priv_tx_buf[0] = wifi_priv_st.wmi_ctrl_eid;
    wifi_priv_tx_buf[1] = wifi_priv_htc_tx_flags();
    wifi_priv_put_le16(wifi_priv_tx_buf + 2U, wmi_len);
    wifi_priv_tx_buf[4] = 0U;
    wifi_priv_tx_buf[5] = 0U;
    wifi_priv_put_le16(wifi_priv_tx_buf + 6U, cmd_id);
    wifi_priv_put_le16(wifi_priv_tx_buf + 8U, 0U);
    wifi_priv_put_le16(wifi_priv_tx_buf + 10U, 0U);
    if (body_len > 0U && body != NULL) {
        wifi_priv_copy(wifi_priv_tx_buf + HTC_HDR_LENGTH + sizeof(struct wmi_cmd_hdr), body, body_len);
    }
    int rc = wifi_priv_ops.mbox_write(wifi_priv_ops.ctx, 0U, wifi_priv_tx_buf, total_len);
    if (rc == WIFI_OK) {
        wifi_priv_htc_consume_credits(total_len);
        wifi_priv_st.tx_cmds++;
    }
    return rc;
}

int wifi_priv_wmi_create_pstream_be(void) {
    uint8_t cmd[sizeof(struct wmi_create_pstream_cmd)];
    wifi_priv_zero(cmd, sizeof(cmd));
    /* Match stock sub_4025559C -> sub_40254D1C: min_service_int=5000, AC_BE=0, implicit=0xFF. */
    wifi_priv_put_le32(cmd + 8U, 5000U);
    cmd[56] = WMM_AC_BE;
    cmd[61] = WMI_IMPLICIT_PSTREAM;
    cmd[62] = 0U;
    int rc = wifi_priv_wmi_send(WMI_CREATE_PSTREAM_CMDID, cmd, (uint16_t)sizeof(cmd));
    if (rc == WIFI_OK) {
        wifi_priv_pstream_be_created = 1U;
    }
    return rc;
}

int wifi_priv_wmi_sync_be(void) {
    if (wifi_priv_pstream_be_created == 0U) {
        return WIFI_OK;
    }
    if (wifi_priv_st.wmi_data_be_eid >= HTC_ENDPOINT_MAX) {
        return WIFI_ERR_STATE;
    }
    /* Match stock sub_4025660C -> sub_40254EB8:
     * 1) WMI_SYNCHRONIZE_CMDID (0x0004) on WMI_CONTROL_SVC with dataSyncMap = (1 << AC_BE).
     * 2) 6-byte wmi_data_hdr sync marker (info = 0x02) on WMI_DATA_BE_SVC. */
    uint8_t map = (uint8_t)(1U << WMM_AC_BE);
    int rc = wifi_priv_wmi_send(WMI_SYNCHRONIZE_CMDID, &map, 1U);
    if (rc != WIFI_OK) {
        return rc;
    }
    uint8_t frame[HTC_HDR_LENGTH + sizeof(struct wmi_data_hdr)];
    wifi_priv_zero(frame, sizeof(frame));
    frame[0] = wifi_priv_st.wmi_data_be_eid;
    frame[1] = wifi_priv_htc_tx_flags();
    wifi_priv_put_le16(frame + 2U, (uint16_t)sizeof(struct wmi_data_hdr));
    frame[HTC_HDR_LENGTH + 1U] = WMI_DATA_HDR_MSG_TYPE_SYNC;
    rc = wifi_priv_ops.mbox_write(wifi_priv_ops.ctx, 0U, frame, (uint32_t)sizeof(frame));
    if (rc == WIFI_OK) {
        wifi_priv_htc_consume_credits((uint32_t)sizeof(frame));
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
        uint16_t pcnt = wifi_priv_get_le16(p + off);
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
        uint16_t acnt = wifi_priv_get_le16(p + off);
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
        uint16_t cap = wifi_priv_get_le16(ie + 10U);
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
        if (wifi_priv_bss[i].valid && wifi_priv_mem_eq(wifi_priv_bss[i].bssid, hdr->bssid, ATH6KL_ETH_ALEN)) {
            slot = (int)i;
            existing = 1;
            break;
        }
        if (!wifi_priv_bss[i].valid && slot < 0) {
            slot = (int)i;
        }
        if (wifi_priv_bss[i].valid && wifi_priv_bss[i].rssi_dbm < wifi_priv_bss[weakest].rssi_dbm) {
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

    struct wifi_bss *b = &wifi_priv_bss[slot];
    b->valid = 1U;
    b->freq_mhz = hdr->ch;
    b->rssi_dbm = (int16_t)((int32_t)hdr->snr - 95);
    b->frame_type = hdr->frame_type;
    wifi_priv_copy(b->bssid, hdr->bssid, ATH6KL_ETH_ALEN);
    if (!existing) {
        b->ssid_len = slen;
        wifi_priv_copy(b->ssid, parsed_ssid, (size_t)slen + 1U);
        b->sec_flags = sec;
        b->grp_cipher = grp;
    } else {
        if (slen > 0U || b->ssid_len == 0U) {
            b->ssid_len = slen;
            wifi_priv_copy(b->ssid, parsed_ssid, (size_t)slen + 1U);
        }
        b->sec_flags |= sec;
        if (grp != 0U) {
            b->grp_cipher = grp;
        }
    }

    uint32_t cnt = 0U;
    for (uint32_t i = 0U; i < WIFI_MAX_BSS; i++) {
        if (wifi_priv_bss[i].valid) {
            cnt++;
        }
    }
    wifi_priv_st.bss_count = cnt;
}

static void handle_wmi_event(const uint8_t *buf, uint32_t len) {
    if (len < sizeof(struct wmi_cmd_hdr)) {
        return;
    }
    uint16_t eid = wifi_priv_get_le16(buf);
    const uint8_t *p = buf + sizeof(struct wmi_cmd_hdr);
    uint32_t plen = len - (uint32_t)sizeof(struct wmi_cmd_hdr);
    wifi_priv_st.rx_events++;
    wifi_priv_st.last_rx_wmi_id = eid;

    switch (eid) {
        case WMI_READY_EVENTID:
            if (plen >= sizeof(struct wmi_ready_event_2)) {
                wifi_priv_st.wmi_sw_version = wifi_priv_get_le32(p + 0U);
                wifi_priv_st.wmi_abi_version = wifi_priv_get_le32(p + 4U);
                wifi_priv_copy(wifi_priv_st.mac_addr, p + 8U, ATH6KL_ETH_ALEN);
                wifi_priv_st.phy_cap = p[14];
                wifi_priv_st.link_state = WIFI_STATE_WMI_READY;
            }
            break;
        case WMI_REGDOMAIN_EVENTID:
            if (plen >= 4U) {
                wifi_priv_st.regdomain = wifi_priv_get_le32(p);
            }
            break;
        case WMI_BSSINFO_EVENTID:
            if (plen >= sizeof(struct wmi_bss_info_hdr2)) {
                struct wmi_bss_info_hdr2 hdr;
                hdr.ch = wifi_priv_get_le16(p + 0U);
                hdr.frame_type = p[2];
                hdr.snr = p[3];
                wifi_priv_copy(hdr.bssid, p + 4U, ATH6KL_ETH_ALEN);
                hdr.ie_mask = wifi_priv_get_le16(p + 10U);
                bss_upsert(&hdr, p + sizeof(struct wmi_bss_info_hdr2),
                           plen - (uint32_t)sizeof(struct wmi_bss_info_hdr2));
            }
            break;
        case WMI_SCAN_COMPLETE_EVENTID:
            wifi_priv_st.scanning = 0U;
            if (wifi_priv_st.link_state == WIFI_STATE_SCANNING) {
                wifi_priv_st.link_state = WIFI_STATE_WMI_READY;
            }
            break;
        case WMI_CONNECT_EVENTID:
            if (plen >= sizeof(struct wmi_connect_event_sta)) {
                uint16_t ev_ch = wifi_priv_get_le16(p + 0U);
                if (ev_ch != 0U) {
                    wifi_priv_st.conn_freq_mhz = ev_ch;
                }
                wifi_priv_copy(wifi_priv_st.conn_bssid, p + 2U, ATH6KL_ETH_ALEN);
                wifi_priv_st.assoc_ok = 1U;
                if (wifi_priv_wpa.active == 0U) {
                    wifi_priv_st.link_state = WIFI_STATE_CONNECTED;
                } else if (wifi_priv_st.link_state != WIFI_STATE_CONNECTED) {
                    wifi_priv_st.eapol_state = WIFI_EAPOL_WAIT_M1;
                }
            }
            break;
        case WMI_DISCONNECT_EVENTID:
            if (plen >= sizeof(struct wmi_disconnect_event_hdr)) {
                wifi_priv_st.last_disconn_reason = p[8];
            }
            wifi_priv_st.conn_freq_mhz = 0U;
            wifi_priv_st.conn_rssi_dbm = 0;
            wifi_priv_st.conn_ssid[0] = '\0';
            wifi_priv_zero(wifi_priv_st.conn_bssid, sizeof(wifi_priv_st.conn_bssid));
            wifi_priv_st.assoc_ok = 0U;
            wifi_priv_st.scanning = 0U;
            wifi_priv_st.key_ptk_ok = 0U;
            wifi_priv_st.key_gtk_ok = 0U;
            wifi_priv_st.power_mode = 0U;
            wifi_priv_st.eapol_state = WIFI_EAPOL_NONE;
            wifi_priv_pstream_be_created = 0U;
            wifi_priv_wpa.active = 0U;
            wifi_priv_wpa.ptk_valid = 0U;
            if (wifi_priv_st.link_state == WIFI_STATE_CONNECTED ||
                wifi_priv_st.link_state == WIFI_STATE_CONNECTING) {
                wifi_priv_st.link_state = WIFI_STATE_WMI_READY;
            }
            break;
        case WMI_CMDERROR_EVENTID:
            if (plen >= sizeof(struct wmi_cmd_error_event)) {
                wifi_priv_st.last_wmi_err_cmd = wifi_priv_get_le16(p + 0U);
                wifi_priv_st.last_wmi_err_code = p[2];
            }
            break;
        default:
            break;
    }
}


static void handle_wmi_data(const uint8_t *buf, uint32_t len) {
    if (len < sizeof(struct wmi_data_hdr)) {
        return;
    }
    uint16_t info2 = wifi_priv_get_le16(buf + 2U);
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
        ethertype = wifi_priv_get_be16(f + 20U);
        payld = f + 22U;
        plen = rem - 22U;
    } else {
        ethertype = wifi_priv_get_be16(f + 12U);
        payld = f + 14U;
        plen = rem - 14U;
    }

    wifi_priv_st.data_rx_frames++;
    wifi_priv_st.last_rx_ethertype = ethertype;
    if (ethertype == WMI_ETH_P_EAPOL) {
        wifi_priv_handle_eapol_rx(src_mac, payld, plen);
    } else if (wifi_priv_st.link_state == WIFI_STATE_CONNECTED &&
               (!wifi_priv_wpa.active || wifi_priv_st.key_ptk_ok != 0U) &&
               wifi_priv_eth_rx_cb != NULL && plen <= 0xFFFFU) {
        wifi_priv_eth_rx_cb(src_mac, dst_mac, ethertype, payld, (uint16_t)plen, wifi_priv_eth_rx_ctx);
    }
}

int wifi_poll(uint32_t max_frames) {
    if (wifi_priv_ops.mbox_read == NULL) {
        return WIFI_ERR_NO_HW;
    }
    uint32_t processed = 0U;
    while (processed < max_frames) {
        uint32_t got = 0U;
        int rc = wifi_priv_ops.mbox_read(wifi_priv_ops.ctx, 0U, wifi_priv_rx_buf, (uint32_t)sizeof(wifi_priv_rx_buf), &got);
        if (rc == WIFI_ERR_TIMEOUT) {
            break;
        }
        if (rc != WIFI_OK) {
            return rc;
        }
        if (got < HTC_HDR_LENGTH) {
            break;
        }
        uint8_t eid = wifi_priv_rx_buf[0];
        uint8_t flags = wifi_priv_rx_buf[1];
        uint16_t payld_len = wifi_priv_get_le16(wifi_priv_rx_buf + 2U);
        if ((uint32_t)payld_len + HTC_HDR_LENGTH > got) {
            return WIFI_ERR_PROTO;
        }
        uint32_t data_len = payld_len;
        if ((flags & HTC_FLG_RX_TRAILER) != 0U) {
            uint8_t tlen = wifi_priv_rx_buf[4];
            if (tlen > data_len) {
                return WIFI_ERR_PROTO;
            }
            data_len -= tlen;
            htc_parse_trailer(wifi_priv_rx_buf + HTC_HDR_LENGTH + data_len, tlen);
        }
        if (eid == wifi_priv_st.wmi_ctrl_eid) {
            handle_wmi_event(wifi_priv_rx_buf + HTC_HDR_LENGTH, data_len);
        } else if (eid != 0xFFU &&
                   (eid == wifi_priv_st.wmi_data_be_eid || eid == wifi_priv_st.wmi_data_bk_eid ||
                    eid == wifi_priv_st.wmi_data_vi_eid || eid == wifi_priv_st.wmi_data_vo_eid)) {
            handle_wmi_data(wifi_priv_rx_buf + HTC_HDR_LENGTH, data_len);
        }
        processed++;
    }
    return (int)processed;
}

int wifi_scan_ssid(uint8_t scan_type, const char *ssid) {
    if (wifi_priv_st.link_state < WIFI_STATE_WMI_READY) {
        return WIFI_ERR_STATE;
    }
    size_t slen = 0U;
    if (ssid != NULL && ssid[0] != '\0') {
        slen = wifi_priv_strnlen(ssid, ATH6KL_IEEE80211_MAX_SSID_LEN + 1U);
        if (slen > ATH6KL_IEEE80211_MAX_SSID_LEN) {
            return WIFI_ERR_INVAL;
        }
    }

    wifi_priv_zero(wifi_priv_bss, sizeof(wifi_priv_bss));
    wifi_priv_st.bss_count = 0U;

    /* 1. WMI_SET_SCAN_PARAMS_CMDID (20 B, stock sub_40255E30 field order). */
    uint8_t params[sizeof(struct wmi_scan_params_cmd)];
    wifi_priv_zero(params, sizeof(params));
    wifi_priv_put_le16(params + 0U, 0U);      /* fg_start_period */
    wifi_priv_put_le16(params + 2U, 0U);      /* fg_end_period */
    wifi_priv_put_le16(params + 4U, 0xFFFFU); /* bg_period (disabled) */
    wifi_priv_put_le16(params + 6U, 60U);     /* minact_chdwell_time (ms) */
    wifi_priv_put_le16(params + 8U, 120U);    /* maxact_chdwell_time (ms) */
    params[10] = 3U;                /* short_scan_ratio */
    params[11] = WMI_SCAN_CTRL_DEFAULT;
    wifi_priv_put_le16(params + 12U, 150U);   /* pas_chdwell_time (ms) */
    wifi_priv_put_le16(params + 14U, 0U);     /* max_dfsch_act_time */
    wifi_priv_put_le32(params + 16U, 0U);     /* maxact_scan_per_ssid */
    int rc = wifi_priv_wmi_send(WMI_SET_SCAN_PARAMS_CMDID, params, (uint16_t)sizeof(params));
    if (rc != WIFI_OK) {
        return rc;
    }

    /* 2. WMI_SET_PROBED_SSID_CMDID (35 B, stock sub_40255AFC): clear slot 1, set slot 0. */
    uint8_t probe[sizeof(struct wmi_probed_ssid_cmd)];
    wifi_priv_zero(probe, sizeof(probe));
    probe[0] = 1U;
    probe[1] = WMI_PROBED_SSID_DISABLE;
    rc = wifi_priv_wmi_send(WMI_SET_PROBED_SSID_CMDID, probe, (uint16_t)sizeof(probe));
    if (rc != WIFI_OK) {
        return rc;
    }

    wifi_priv_zero(probe, sizeof(probe));
    probe[0] = 0U;
    if (slen > 0U) {
        probe[1] = WMI_PROBED_SSID_SPECIFIC;
        probe[2] = (uint8_t)slen;
        wifi_priv_copy(probe + 3U, ssid, slen);
    } else {
        probe[1] = WMI_PROBED_SSID_ANY;
        probe[2] = 0U;
    }
    rc = wifi_priv_wmi_send(WMI_SET_PROBED_SSID_CMDID, probe, (uint16_t)sizeof(probe));
    if (rc != WIFI_OK) {
        return rc;
    }

    /* 3. WMI_SET_BSS_FILTER_CMDID (8 B, stock sub_40253DD8). */
    uint8_t filter[sizeof(struct wmi_bss_filter_cmd)];
    wifi_priv_zero(filter, sizeof(filter));
    filter[0] = WMI_ALL_BSS_FILTER;
    rc = wifi_priv_wmi_send(WMI_SET_BSS_FILTER_CMDID, filter, (uint16_t)sizeof(filter));
    if (rc != WIFI_OK) {
        return rc;
    }

    /* 4. WMI_START_SCAN_CMDID (20 B, stock sub_40256560). */
    uint8_t cmd[sizeof(struct wmi_start_scan_cmd)];
    wifi_priv_zero(cmd, sizeof(cmd));
    wifi_priv_put_le32(cmd + 0U, 1U); /* force_fg_scan */
    cmd[16] = (scan_type == WMI_SHORT_SCAN) ? WMI_SHORT_SCAN : WMI_LONG_SCAN;
    cmd[17] = 0U; /* all channels */
    rc = wifi_priv_wmi_send(WMI_START_SCAN_CMDID, cmd, (uint16_t)sizeof(cmd));
    if (rc != WIFI_OK) {
        return rc;
    }
    wifi_priv_st.scanning = 1U;
    if (wifi_priv_st.link_state == WIFI_STATE_WMI_READY) {
        wifi_priv_st.link_state = WIFI_STATE_SCANNING;
    }
    return WIFI_OK;
}

int wifi_scan(uint8_t scan_type) {
    return wifi_scan_ssid(scan_type, NULL);
}

static const struct wifi_bss *find_bss_by_ssid(const char *ssid, size_t slen) {
    const struct wifi_bss *best = NULL;
    for (uint32_t i = 0U; i < WIFI_MAX_BSS; i++) {
        if (wifi_priv_bss[i].valid && wifi_priv_bss[i].ssid_len == slen &&
            wifi_priv_mem_eq(wifi_priv_bss[i].ssid, ssid, slen)) {
            if (best == NULL || wifi_priv_bss[i].rssi_dbm > best->rssi_dbm) {
                best = &wifi_priv_bss[i];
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
    if (wifi_priv_st.link_state < WIFI_STATE_WMI_READY) {
        return WIFI_ERR_STATE;
    }
    size_t slen = wifi_priv_strnlen(ssid, ATH6KL_IEEE80211_MAX_SSID_LEN + 1U);
    if (slen == 0U || slen > ATH6KL_IEEE80211_MAX_SSID_LEN) {
        return WIFI_ERR_INVAL;
    }

    wifi_priv_st.last_wmi_err_cmd = 0U;
    wifi_priv_st.last_wmi_err_code = 0U;
    wifi_priv_st.last_disconn_reason = 0U;
    wifi_priv_st.assoc_ok = 0U;
    wifi_priv_st.scanning = 0U;
    wifi_priv_st.eapol_rx_count = 0U;
    wifi_priv_st.eapol_tx_count = 0U;
    wifi_priv_st.key_ptk_ok = 0U;
    wifi_priv_st.key_gtk_ok = 0U;
    wifi_priv_pstream_be_created = 0U;
    wifi_priv_copy(wifi_priv_st.conn_ssid, ssid, slen);
    wifi_priv_st.conn_ssid[slen] = '\0';
    wifi_priv_st.conn_freq_mhz = freq_mhz;
    const struct wifi_bss *cbss = find_bss_by_ssid(ssid, slen);
    wifi_priv_st.conn_rssi_dbm = (cbss != NULL) ? cbss->rssi_dbm : 0;

    uint8_t cmd[sizeof(struct wmi_connect_cmd)];
    wifi_priv_zero(cmd, sizeof(cmd));
    cmd[0] = WMI_INFRA_NETWORK;
    cmd[1] = WMI_OPEN_AUTH;
    cmd[2] = auth_mode;
    cmd[3] = prwise_cipher;
    cmd[4] = 0U;
    cmd[5] = grp_cipher;
    cmd[6] = 0U;
    cmd[7] = (uint8_t)slen;
    wifi_priv_copy(cmd + 8U, ssid, slen);
    wifi_priv_put_le16(cmd + 40U, freq_mhz);
    if (bssid != NULL) {
        wifi_priv_copy(cmd + 42U, bssid, ATH6KL_ETH_ALEN);
    }
    wifi_priv_put_le32(cmd + 48U, ctrl_flags);

    int rc = wifi_priv_wmi_send(WMI_CONNECT_CMDID, cmd, (uint16_t)sizeof(cmd));
    if (rc == WIFI_OK) {
        wifi_priv_st.link_state = WIFI_STATE_CONNECTING;
    }
    return rc;
}

int wifi_set_passphrase(const char *ssid, const char *passphrase) {
    if (ssid == NULL || passphrase == NULL) {
        return WIFI_ERR_INVAL;
    }
    if (wifi_priv_st.link_state < WIFI_STATE_WMI_READY) {
        return WIFI_ERR_STATE;
    }
    size_t slen = wifi_priv_strnlen(ssid, ATH6KL_IEEE80211_MAX_SSID_LEN + 1U);
    size_t plen = wifi_priv_strnlen(passphrase, ATH6KL_MAX_PASSPHRASE_LEN + 1U);
    if (slen == 0U || slen > ATH6KL_IEEE80211_MAX_SSID_LEN ||
        plen < 8U || plen > ATH6KL_MAX_PASSPHRASE_LEN) {
        return WIFI_ERR_INVAL;
    }

    uint8_t cmd[sizeof(struct wmi_set_passphrase_cmd)];
    wifi_priv_zero(cmd, sizeof(cmd));
    wifi_priv_copy(cmd + 0U, ssid, slen);
    wifi_priv_copy(cmd + ATH6KL_IEEE80211_MAX_SSID_LEN, passphrase, plen);
    cmd[ATH6KL_IEEE80211_MAX_SSID_LEN + ATH6KL_MAX_PASSPHRASE_LEN] = (uint8_t)slen;
    cmd[ATH6KL_IEEE80211_MAX_SSID_LEN + ATH6KL_MAX_PASSPHRASE_LEN + 1U] = (uint8_t)plen;
    return wifi_priv_wmi_send(WMI_SET_PASSPHRASE_CMDID, cmd, (uint16_t)sizeof(cmd));
}

static int send_bss_filter_none(void) {
    uint8_t filter[sizeof(struct wmi_bss_filter_cmd)];
    wifi_priv_zero(filter, sizeof(filter));
    filter[0] = WMI_NONE_BSS_FILTER;
    return wifi_priv_wmi_send(WMI_SET_BSS_FILTER_CMDID, filter, (uint16_t)sizeof(filter));
}

int wifi_connect_open(const char *ssid, uint16_t freq_mhz) {
    if (ssid == NULL) {
        return WIFI_ERR_INVAL;
    }
    if (wifi_priv_st.link_state < WIFI_STATE_WMI_READY) {
        return WIFI_ERR_STATE;
    }
    const uint8_t *bssid = NULL;
    size_t slen = wifi_priv_strnlen(ssid, ATH6KL_IEEE80211_MAX_SSID_LEN + 1U);
    const struct wifi_bss *bss = find_bss_by_ssid(ssid, slen);
    if (bss != NULL) {
        if (freq_mhz == 0U) {
            freq_mhz = bss->freq_mhz;
        }
        bssid = bss->bssid;
    }
    wifi_priv_zero(&wifi_priv_wpa, sizeof(wifi_priv_wpa));
    wifi_priv_st.eapol_state = WIFI_EAPOL_NONE;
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
    if (wifi_priv_st.link_state < WIFI_STATE_WMI_READY) {
        return WIFI_ERR_STATE;
    }
    uint8_t grp = WMI_CRYPT_AES;
    const uint8_t *bssid = NULL;
    size_t slen = wifi_priv_strnlen(ssid, ATH6KL_IEEE80211_MAX_SSID_LEN + 1U);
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
    wifi_priv_zero(&wifi_priv_wpa, sizeof(wifi_priv_wpa));
    wifi_wpa_build_rsn_ie(grp, wifi_priv_wpa.rsn_ie);
    wifi_priv_st.eapol_state = WIFI_EAPOL_NONE;
    int rc = send_bss_filter_none();
    if (rc != WIFI_OK) {
        return rc;
    }
    rc = wifi_set_appie(WMI_FRAME_ASSOC_REQ, wifi_priv_wpa.rsn_ie, WIFI_WPA_RSN_IE_LEN);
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
    if (wifi_priv_st.link_state < WIFI_STATE_WMI_READY) {
        return WIFI_ERR_STATE;
    }
    size_t slen = wifi_priv_strnlen(ssid, ATH6KL_IEEE80211_MAX_SSID_LEN + 1U);
    size_t plen = wifi_priv_strnlen(passphrase, ATH6KL_MAX_PASSPHRASE_LEN + 1U);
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

    wifi_priv_zero(&wifi_priv_wpa, sizeof(wifi_priv_wpa));
    if (plen == 64U) {
        if (wifi_priv_parse_hex_psk(passphrase, plen, wifi_priv_wpa.pmk) != 0) {
            return WIFI_ERR_INVAL;
        }
    } else {
        wifi_pbkdf2_sha1((const uint8_t *)passphrase, plen,
                         (const uint8_t *)ssid, slen,
                         WIFI_WPA_PBKDF2_ITERS, wifi_priv_wpa.pmk, WIFI_WPA_PMK_LEN);
    }
    wifi_priv_wpa.grp_cipher = grp;
    wifi_wpa_build_rsn_ie(grp, wifi_priv_wpa.rsn_ie);

    int rc = send_bss_filter_none();
    if (rc != WIFI_OK) {
        return rc;
    }
    rc = wifi_set_appie(WMI_FRAME_ASSOC_REQ, wifi_priv_wpa.rsn_ie, WIFI_WPA_RSN_IE_LEN);
    if (rc != WIFI_OK) {
        return rc;
    }

    wifi_priv_wpa.active = 1U;
    wifi_priv_wpa.ptk_valid = 0U;
    wifi_priv_st.eapol_state = WIFI_EAPOL_WAIT_M1;
    /* Match stock CODE 0x413696DC: NO WMI_SET_PASSPHRASE (0x48), NO WPA_OFFLOAD (0x40),
     * ctrl_flags = WMI_CONNECT_IGNORE_WPAx_GROUP_CIPHER (0x04); host runs 4-way EAPOL. */
    rc = wifi_connect_common(ssid, freq_mhz, bssid, WMI_WPA2_PSK_AUTH,
                             WMI_CRYPT_AES, grp,
                             WMI_CONNECT_IGNORE_WPAx_GROUP_CIPHER);
    if (rc != WIFI_OK) {
        wifi_priv_wpa.active = 0U;
        wifi_priv_st.eapol_state = WIFI_EAPOL_NONE;
    }
    return rc;
}

int wifi_set_power_mode(uint8_t power_mode) {
    if (power_mode != WMI_POWER_MODE_REC_POWER &&
        power_mode != WMI_POWER_MODE_MAX_PERF) {
        return WIFI_ERR_INVAL;
    }
    if (wifi_priv_st.link_state < WIFI_STATE_WMI_READY) {
        return WIFI_ERR_STATE;
    }
    if (wifi_priv_st.power_mode == power_mode) {
        return WIFI_OK;
    }
    struct wmi_power_mode_cmd cmd;
    cmd.power_mode = power_mode;
    int rc = wifi_priv_wmi_send(WMI_SET_POWER_MODE_CMDID, (const uint8_t *)&cmd,
                      (uint16_t)sizeof(cmd));
    if (rc == WIFI_OK) {
        wifi_priv_st.power_mode = power_mode;
    }
    return rc;
}

int wifi_disconnect(void) {
    if (wifi_priv_st.link_state < WIFI_STATE_WMI_READY) {
        return WIFI_ERR_STATE;
    }
    return wifi_priv_wmi_send(WMI_DISCONNECT_CMDID, NULL, 0U);
}

int wifi_wmi_raw_cmd(uint16_t cmd_id, const uint8_t *body, uint16_t body_len) {
    if (wifi_priv_st.link_state < WIFI_STATE_WMI_READY) {
        return WIFI_ERR_STATE;
    }
    if (body_len > 0U && body == NULL) {
        return WIFI_ERR_INVAL;
    }
    return wifi_priv_wmi_send(cmd_id, body, body_len);
}

void wifi_get_state(struct wifi_state *out) {
    if (out != NULL) {
        uint32_t flags = irq_save();
        *out = wifi_priv_st;
        irq_restore(flags);
    }
}

uint32_t wifi_get_bss_list(struct wifi_bss *out, uint32_t max_entries) {
    if (out == NULL || max_entries == 0U) {
        return 0U;
    }
    uint32_t flags = irq_save();
    uint32_t copied = 0U;
    for (uint32_t i = 0U; i < WIFI_MAX_BSS && copied < max_entries; i++) {
        if (wifi_priv_bss[i].valid) {
            out[copied++] = wifi_priv_bss[i];
        }
    }
    irq_restore(flags);
    return copied;
}