/*
 * wifi_eapol.c - AR6005G/AR6003 WPA2/EAPOL handshake, keys, and Ethernet TX.
 */
#include "wifi_priv.h"

void wifi_set_eth_rx_cb(wifi_eth_rx_cb_t cb, void *ctx) {
    wifi_priv_eth_rx_cb = cb;
    wifi_priv_eth_rx_ctx = ctx;
}

#ifdef CATFISHOS_HOST_TEST
void wifi_wpa_set_snonce_override(const uint8_t *snonce32) {
    if (snonce32 == NULL) {
        wifi_priv_snonce_override_set = 0U;
        wifi_priv_zero(wifi_priv_snonce_override, sizeof(wifi_priv_snonce_override));
    } else {
        wifi_priv_copy(wifi_priv_snonce_override, snonce32, WIFI_WPA_NONCE_LEN);
        wifi_priv_snonce_override_set = 1U;
    }
}
#endif

static void generate_snonce(uint8_t out[WIFI_WPA_NONCE_LEN]) {
#ifdef CATFISHOS_HOST_TEST
    if (wifi_priv_snonce_override_set != 0U) {
        wifi_priv_copy(out, wifi_priv_snonce_override, WIFI_WPA_NONCE_LEN);
        return;
    }
#endif
    uint8_t seed[ATH6KL_ETH_ALEN + ATH6KL_ETH_ALEN + WIFI_WPA_NONCE_LEN + 8U];
    wifi_priv_copy(seed + 0U, wifi_priv_st.mac_addr, ATH6KL_ETH_ALEN);
    wifi_priv_copy(seed + 6U, wifi_priv_st.conn_bssid, ATH6KL_ETH_ALEN);
    wifi_priv_copy(seed + 12U, wifi_priv_wpa.anonce, WIFI_WPA_NONCE_LEN);
    wifi_priv_snonce_ctr++;
    wifi_priv_put_le32(seed + 44U, wifi_priv_snonce_ctr);
    uint32_t hw_ent = 0x5A3CC3A5U;
#ifndef CATFISHOS_HOST_TEST
    hw_ent ^= rd32(TIMER0_BASE + 0x20U) ^ rd32(TIMER0_BASE + 0x24U);
#endif
    wifi_priv_put_le32(seed + 48U, wifi_priv_st.rx_events ^ (wifi_priv_st.tx_cmds << 16) ^ hw_ent);

    uint8_t h0[WIFI_WPA_SHA1_LEN];
    uint8_t h1[WIFI_WPA_SHA1_LEN];
    wifi_sha1(seed, sizeof(seed), h0);
    wifi_priv_put_le32(seed + 44U, wifi_priv_snonce_ctr + 0x9E3779B9U);
    wifi_sha1(seed, sizeof(seed), h1);
    wifi_priv_copy(out, h0, WIFI_WPA_SHA1_LEN);
    wifi_priv_copy(out + WIFI_WPA_SHA1_LEN, h1, WIFI_WPA_NONCE_LEN - WIFI_WPA_SHA1_LEN);
}

int wifi_set_appie(uint8_t mgmt_frm_type, const uint8_t *ie, uint8_t ie_len) {
    if (wifi_priv_st.link_state < WIFI_STATE_WMI_READY) {
        return WIFI_ERR_STATE;
    }
    if (ie_len > 200U || (ie_len > 0U && ie == NULL)) {
        return WIFI_ERR_INVAL;
    }
    uint8_t body[sizeof(struct wmi_set_appie_hdr) + 200U];
    body[0] = mgmt_frm_type;
    body[1] = ie_len;
    if (ie_len > 0U) {
        wifi_priv_copy(body + sizeof(struct wmi_set_appie_hdr), ie, ie_len);
    }
    return wifi_priv_wmi_send(WMI_SET_APPIE_CMDID, body,
                    (uint16_t)(sizeof(struct wmi_set_appie_hdr) + ie_len));
}

int wifi_add_cipher_key(uint8_t key_idx, uint8_t key_type, uint8_t key_usage,
                        const uint8_t *key, uint8_t key_len,
                        const uint8_t rsc[8], const uint8_t mac[ATH6KL_ETH_ALEN]) {
    if (wifi_priv_st.link_state < WIFI_STATE_WMI_READY) {
        return WIFI_ERR_STATE;
    }
    if (key == NULL || key_len == 0U || key_len > 32U || key_idx > 3U) {
        return WIFI_ERR_INVAL;
    }
    uint8_t body[sizeof(struct wmi_add_cipher_key_cmd)];
    wifi_priv_zero(body, sizeof(body));
    body[0] = key_idx;
    body[1] = key_type;
    body[2] = key_usage;
    body[3] = key_len;
    if (rsc != NULL) {
        wifi_priv_copy(body + 4U, rsc, 8U);
    }
    wifi_priv_copy(body + 12U, key, key_len);
    body[44] = WMI_KEY_OP_INIT_VAL;
    if (mac != NULL) {
        wifi_priv_copy(body + 45U, mac, ATH6KL_ETH_ALEN);
    }
    /* Match stock siwencodeext (0x41369EB0) -> wmi_addKey_cmd (0x40253788):
     * SYNC_BEFORE_WMIFLAG (sub_4025660C) flushes pending data frames (e.g. cleartext M4)
     * before installing cipher keys on the target. */
    int rc = wifi_priv_wmi_sync_be();
    if (rc != WIFI_OK) {
        return rc;
    }
    return wifi_priv_wmi_send(WMI_ADD_CIPHER_KEY_CMDID, body, (uint16_t)sizeof(body));
}

int wifi_send_eth_frame(const uint8_t dst[ATH6KL_ETH_ALEN], uint16_t ethertype,
                        const uint8_t *payload, uint16_t len) {
    if (wifi_priv_ops.mbox_write == NULL) {
        return WIFI_ERR_NO_HW;
    }
    if (wifi_priv_st.wmi_data_be_eid >= HTC_ENDPOINT_MAX) {
        return WIFI_ERR_STATE;
    }
    if (dst == NULL || (len > 0U && payload == NULL)) {
        return WIFI_ERR_INVAL;
    }
    uint32_t dot3_hdr_len = 22U; /* dst(6)+src(6)+len(2)+LLC/SNAP(6)+ethertype(2) */
    uint32_t wmi_len = sizeof(struct wmi_data_hdr) + dot3_hdr_len + len;
    if (HTC_HDR_LENGTH + wmi_len > sizeof(wifi_priv_tx_buf)) {
        return WIFI_ERR_INVAL;
    }

    if (wifi_priv_pstream_be_created == 0U) {
        int prc = wifi_priv_wmi_create_pstream_be();
        if (prc != WIFI_OK) {
            return prc;
        }
    }

    uint32_t total_len = HTC_HDR_LENGTH + wmi_len;
    wifi_priv_tx_buf[0] = wifi_priv_st.wmi_data_be_eid;
    wifi_priv_tx_buf[1] = wifi_priv_htc_tx_flags();
    wifi_priv_put_le16(wifi_priv_tx_buf + 2U, (uint16_t)wmi_len);
    wifi_priv_tx_buf[4] = 0U;
    wifi_priv_tx_buf[5] = 0U;

    uint8_t *w = wifi_priv_tx_buf + HTC_HDR_LENGTH;
    wifi_priv_zero(w, sizeof(struct wmi_data_hdr));

    uint8_t *f = w + sizeof(struct wmi_data_hdr);
    wifi_priv_copy(f + 0U, dst, ATH6KL_ETH_ALEN);
    wifi_priv_copy(f + 6U, wifi_priv_st.mac_addr, ATH6KL_ETH_ALEN);
    wifi_priv_put_be16(f + 12U, (uint16_t)(len + 8U));
    f[14] = 0xAAU; f[15] = 0xAAU; f[16] = 0x03U;
    f[17] = 0x00U; f[18] = 0x00U; f[19] = 0x00U;
    wifi_priv_put_be16(f + 20U, ethertype);
    if (len > 0U) {
        wifi_priv_copy(f + 22U, payload, len);
    }

    int rc = wifi_priv_ops.mbox_write(wifi_priv_ops.ctx, 0U, wifi_priv_tx_buf, total_len);
    if (rc == WIFI_OK) {
        wifi_priv_htc_consume_credits(total_len);
        wifi_priv_st.data_tx_frames++;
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
    wifi_priv_copy(rx_mic, frame + 81U, 16U);
    wifi_priv_zero(frame + 81U, 16U);
    uint8_t calc[WIFI_WPA_SHA1_LEN];
    wifi_hmac_sha1(kck, 16U, frame, frame_len, calc);
    wifi_priv_copy(frame + 81U, rx_mic, 16U);
    return wifi_ct_eq(rx_mic, calc, 16U);
}

static int replay_is_greater(const uint8_t a[8], const uint8_t b[8]) {
    for (uint32_t i = 0U; i < 8U; i++) {
        if (a[i] > b[i]) {
            return 1;
        }
        if (a[i] < b[i]) {
            return 0;
        }
    }
    return 0;
}

void wifi_priv_handle_eapol_rx(const uint8_t src_mac[ATH6KL_ETH_ALEN],
                            const uint8_t *payload, uint32_t len) {
    if (wifi_priv_wpa.active == 0U || len < EAPOL_KEY_HDR_LEN || len > sizeof(wifi_priv_eapol_buf)) {
        return;
    }
    uint8_t ver = payload[0];
    uint8_t ptype = payload[1];
    uint16_t body_len = wifi_priv_get_be16(payload + 2U);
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

    /* Copy out of wifi_priv_rx_buf before any TX call reuses transport buffers. */
    wifi_priv_copy(wifi_priv_eapol_buf, payload, frame_len);
    uint8_t peer_mac[ATH6KL_ETH_ALEN];
    wifi_priv_copy(peer_mac, src_mac, ATH6KL_ETH_ALEN);
    if (wifi_priv_mem_eq(wifi_priv_st.conn_bssid, "\0\0\0\0\0\0", ATH6KL_ETH_ALEN)) {
        wifi_priv_copy(wifi_priv_st.conn_bssid, peer_mac, ATH6KL_ETH_ALEN);
    } else if (!wifi_priv_mem_eq(peer_mac, wifi_priv_st.conn_bssid, ATH6KL_ETH_ALEN)) {
        return;
    }

    uint16_t key_info = wifi_priv_get_be16(wifi_priv_eapol_buf + 5U);
    uint8_t desc_ver = (uint8_t)(key_info & 0x0007U);
    if (desc_ver != 2U) {
        return;
    }
    uint8_t replay[8];
    uint8_t nonce[WIFI_WPA_NONCE_LEN];
    uint8_t rsc[8];
    wifi_priv_copy(replay, wifi_priv_eapol_buf + 9U, 8U);
    wifi_priv_copy(nonce, wifi_priv_eapol_buf + 17U, WIFI_WPA_NONCE_LEN);
    wifi_priv_copy(rsc, wifi_priv_eapol_buf + 65U, 8U);
    uint16_t kd_len = wifi_priv_get_be16(wifi_priv_eapol_buf + 97U);
    if ((uint32_t)EAPOL_KEY_HDR_LEN + kd_len > frame_len) {
        return;
    }

    if (wifi_priv_wpa.replay_init != 0U &&
        !replay_is_greater(replay, wifi_priv_wpa.last_replay)) {
        return;
    }

    wifi_priv_st.eapol_rx_count++;

    /* Message 1/4: Pairwise=1, Ack=1, MIC=0, Install=0 */
    if ((key_info & (EAPOL_KEY_TYPE_PAIRWISE | EAPOL_KEY_ACK)) ==
            (EAPOL_KEY_TYPE_PAIRWISE | EAPOL_KEY_ACK) &&
        (key_info & (EAPOL_KEY_MIC | EAPOL_KEY_INSTALL)) == 0U) {
        if (wifi_priv_wpa.ptk_installed != 0U ||
            wifi_priv_st.eapol_state == WIFI_EAPOL_DONE) {
            return;
        }
        wifi_priv_copy(wifi_priv_wpa.last_replay, replay, 8U);
        wifi_priv_wpa.replay_init = 1U;
        wifi_priv_copy(wifi_priv_wpa.anonce, nonce, WIFI_WPA_NONCE_LEN);
        generate_snonce(wifi_priv_wpa.snonce);
        wifi_wpa_prf384(wifi_priv_wpa.pmk, wifi_priv_st.conn_bssid, wifi_priv_st.mac_addr,
                        wifi_priv_wpa.anonce, wifi_priv_wpa.snonce, wifi_priv_wpa.ptk);
        wifi_priv_wpa.ptk_valid = 1U;

        uint8_t m2[EAPOL_KEY_HDR_LEN + WIFI_WPA_RSN_IE_LEN];
        wifi_priv_zero(m2, sizeof(m2));
        m2[0] = 1U;
        m2[1] = 3U;
        wifi_priv_put_be16(m2 + 2U, (uint16_t)(sizeof(m2) - 4U));
        m2[4] = 2U;
        wifi_priv_put_be16(m2 + 5U, (uint16_t)(desc_ver | EAPOL_KEY_TYPE_PAIRWISE | EAPOL_KEY_MIC));
        wifi_priv_put_be16(m2 + 7U, 0U);
        wifi_priv_copy(m2 + 9U, replay, 8U);
        wifi_priv_copy(m2 + 17U, wifi_priv_wpa.snonce, WIFI_WPA_NONCE_LEN);
        wifi_priv_put_be16(m2 + 97U, WIFI_WPA_RSN_IE_LEN);
        wifi_priv_copy(m2 + EAPOL_KEY_HDR_LEN, wifi_priv_wpa.rsn_ie, WIFI_WPA_RSN_IE_LEN);

        uint8_t mic[WIFI_WPA_SHA1_LEN];
        wifi_hmac_sha1(wifi_priv_wpa.ptk, 16U, m2, sizeof(m2), mic);
        wifi_priv_copy(m2 + 81U, mic, 16U);

        if (wifi_send_eth_frame(wifi_priv_st.conn_bssid, WMI_ETH_P_EAPOL,
                                m2, (uint16_t)sizeof(m2)) == WIFI_OK) {
            wifi_priv_st.eapol_tx_count++;
            wifi_priv_st.eapol_state = WIFI_EAPOL_M2_SENT;
        } else {
            wifi_priv_st.eapol_state = WIFI_EAPOL_ERR;
        }
        return;
    }

    /* Message 3/4: Pairwise=1, Ack=1, MIC=1, Install=1 */
    if ((key_info & (EAPOL_KEY_TYPE_PAIRWISE | EAPOL_KEY_ACK |
                     EAPOL_KEY_MIC | EAPOL_KEY_INSTALL)) ==
            (EAPOL_KEY_TYPE_PAIRWISE | EAPOL_KEY_ACK |
             EAPOL_KEY_MIC | EAPOL_KEY_INSTALL)) {
        if (wifi_priv_wpa.ptk_valid == 0U ||
            !wifi_priv_mem_eq(nonce, wifi_priv_wpa.anonce, WIFI_WPA_NONCE_LEN)) {
            return;
        }
        if ((key_info & EAPOL_KEY_ENCRYPTED_DATA) == 0U ||
            kd_len < 24U || (kd_len & 7U) != 0U ||
            (uint32_t)(kd_len - 8U) > sizeof(wifi_priv_eapol_unwrapped)) {
            return;
        }
        if (!verify_eapol_mic(wifi_priv_eapol_buf, frame_len, wifi_priv_wpa.ptk)) {
            wifi_priv_st.eapol_state = WIFI_EAPOL_ERR;
            return;
        }

        uint8_t gtk_id = 0U;
        uint8_t gtk_len = 0U;
        uint8_t gtk[WIFI_WPA_GTK_MAX_LEN];
        wifi_priv_zero(gtk, sizeof(gtk));
        size_t n_blk = (size_t)(kd_len / 8U) - 1U;
        if (wifi_aes128_unwrap(wifi_priv_wpa.ptk + 16U, wifi_priv_eapol_buf + EAPOL_KEY_HDR_LEN,
                               n_blk, wifi_priv_eapol_unwrapped) != 0) {
            wifi_priv_st.eapol_state = WIFI_EAPOL_ERR;
            return;
        }
        if (wifi_wpa_parse_gtk_kde(wifi_priv_eapol_unwrapped, n_blk * 8U,
                                   &gtk_id, gtk, &gtk_len) != 0) {
            wifi_priv_st.eapol_state = WIFI_EAPOL_ERR;
            return;
        }

        wifi_priv_copy(wifi_priv_wpa.last_replay, replay, 8U);
        wifi_priv_wpa.replay_init = 1U;

        /* Send Message 4/4 unencrypted BEFORE installing pairwise PTK. */
        uint8_t m4[EAPOL_KEY_HDR_LEN];
        wifi_priv_zero(m4, sizeof(m4));
        m4[0] = 1U;
        m4[1] = 3U;
        wifi_priv_put_be16(m4 + 2U, (uint16_t)(sizeof(m4) - 4U));
        m4[4] = 2U;
        wifi_priv_put_be16(m4 + 5U, (uint16_t)(desc_ver | EAPOL_KEY_TYPE_PAIRWISE |
                                     EAPOL_KEY_MIC | EAPOL_KEY_SECURE));
        wifi_priv_copy(m4 + 9U, replay, 8U);

        uint8_t mic[WIFI_WPA_SHA1_LEN];
        wifi_hmac_sha1(wifi_priv_wpa.ptk, 16U, m4, sizeof(m4), mic);
        wifi_priv_copy(m4 + 81U, mic, 16U);

        if (wifi_send_eth_frame(wifi_priv_st.conn_bssid, WMI_ETH_P_EAPOL,
                                m4, (uint16_t)sizeof(m4)) != WIFI_OK) {
            wifi_priv_st.eapol_state = WIFI_EAPOL_ERR;
            return;
        }
        wifi_priv_st.eapol_tx_count++;

        int ptk_rc = WIFI_OK;
        if (wifi_priv_wpa.ptk_installed == 0U) {
            static const uint8_t zero_rsc[8] = { 0U };
            ptk_rc = wifi_add_cipher_key(0U, WMI_CRYPT_AES, WMI_KEY_USAGE_PAIRWISE,
                                         wifi_priv_wpa.ptk + 32U, 16U, zero_rsc,
                                         wifi_priv_st.conn_bssid);
            if (ptk_rc == WIFI_OK) {
                wifi_priv_wpa.ptk_installed = 1U;
                wifi_priv_st.key_ptk_ok = 1U;
            }
        }
        int gtk_rc = WIFI_OK;
        int same_gtk = (wifi_priv_st.key_gtk_ok != 0U &&
                        gtk_id == wifi_priv_wpa.last_gtk_id &&
                        gtk_len == wifi_priv_wpa.last_gtk_len &&
                        wifi_ct_eq(gtk, wifi_priv_wpa.last_gtk, gtk_len));
        if (!same_gtk) {
            gtk_rc = install_gtk_key(gtk_id, gtk, gtk_len, rsc);
            if (gtk_rc == WIFI_OK) {
                wifi_priv_st.key_gtk_ok = 1U;
                wifi_priv_wpa.last_gtk_id = gtk_id;
                wifi_priv_wpa.last_gtk_len = gtk_len;
                wifi_priv_copy(wifi_priv_wpa.last_gtk, gtk, gtk_len);
            }
        }
        if (ptk_rc != WIFI_OK || gtk_rc != WIFI_OK) {
            wifi_priv_st.eapol_state = WIFI_EAPOL_ERR;
            return;
        }
        wifi_priv_st.assoc_ok = 1U;
        wifi_priv_st.eapol_state = WIFI_EAPOL_DONE;
        wifi_priv_st.link_state = WIFI_STATE_CONNECTED;
        return;
    }

    /* Group Key Message 1/2: Pairwise=0, Ack=1, MIC=1, Secure=1, Encrypted=1 */
    if ((key_info & (EAPOL_KEY_TYPE_PAIRWISE | EAPOL_KEY_ACK | EAPOL_KEY_MIC |
                     EAPOL_KEY_SECURE | EAPOL_KEY_ENCRYPTED_DATA)) ==
            (EAPOL_KEY_ACK | EAPOL_KEY_MIC | EAPOL_KEY_SECURE | EAPOL_KEY_ENCRYPTED_DATA)) {
        if (wifi_priv_st.eapol_state != WIFI_EAPOL_DONE ||
            wifi_priv_wpa.ptk_valid == 0U || kd_len < 24U || (kd_len & 7U) != 0U ||
            (uint32_t)(kd_len - 8U) > sizeof(wifi_priv_eapol_unwrapped)) {
            return;
        }
        if (!verify_eapol_mic(wifi_priv_eapol_buf, frame_len, wifi_priv_wpa.ptk)) {
            wifi_priv_st.eapol_state = WIFI_EAPOL_ERR;
            return;
        }
        size_t n_blk = (size_t)(kd_len / 8U) - 1U;
        if (wifi_aes128_unwrap(wifi_priv_wpa.ptk + 16U, wifi_priv_eapol_buf + EAPOL_KEY_HDR_LEN,
                               n_blk, wifi_priv_eapol_unwrapped) != 0) {
            wifi_priv_st.eapol_state = WIFI_EAPOL_ERR;
            return;
        }
        uint8_t gtk_id = 0U;
        uint8_t gtk_len = 0U;
        uint8_t gtk[WIFI_WPA_GTK_MAX_LEN];
        wifi_priv_zero(gtk, sizeof(gtk));
        if (wifi_wpa_parse_gtk_kde(wifi_priv_eapol_unwrapped, n_blk * 8U,
                                   &gtk_id, gtk, &gtk_len) != 0) {
            return;
        }

        wifi_priv_copy(wifi_priv_wpa.last_replay, replay, 8U);
        wifi_priv_wpa.replay_init = 1U;

        uint8_t g2[EAPOL_KEY_HDR_LEN];
        wifi_priv_zero(g2, sizeof(g2));
        g2[0] = 1U;
        g2[1] = 3U;
        wifi_priv_put_be16(g2 + 2U, (uint16_t)(sizeof(g2) - 4U));
        g2[4] = 2U;
        wifi_priv_put_be16(g2 + 5U, (uint16_t)(desc_ver | EAPOL_KEY_MIC | EAPOL_KEY_SECURE));
        wifi_priv_copy(g2 + 9U, replay, 8U);

        uint8_t mic[WIFI_WPA_SHA1_LEN];
        wifi_hmac_sha1(wifi_priv_wpa.ptk, 16U, g2, sizeof(g2), mic);
        wifi_priv_copy(g2 + 81U, mic, 16U);

        if (wifi_send_eth_frame(wifi_priv_st.conn_bssid, WMI_ETH_P_EAPOL,
                                g2, (uint16_t)sizeof(g2)) != WIFI_OK) {
            wifi_priv_st.eapol_state = WIFI_EAPOL_ERR;
            return;
        }
        wifi_priv_st.eapol_tx_count++;
        int same_gtk = (wifi_priv_st.key_gtk_ok != 0U &&
                        gtk_id == wifi_priv_wpa.last_gtk_id &&
                        gtk_len == wifi_priv_wpa.last_gtk_len &&
                        wifi_ct_eq(gtk, wifi_priv_wpa.last_gtk, gtk_len));
        if (!same_gtk) {
            if (install_gtk_key(gtk_id, gtk, gtk_len, rsc) == WIFI_OK) {
                wifi_priv_st.key_gtk_ok = 1U;
                wifi_priv_wpa.last_gtk_id = gtk_id;
                wifi_priv_wpa.last_gtk_len = gtk_len;
                wifi_priv_copy(wifi_priv_wpa.last_gtk, gtk, gtk_len);
            } else {
                wifi_priv_st.eapol_state = WIFI_EAPOL_ERR;
            }
        }
    }
}
