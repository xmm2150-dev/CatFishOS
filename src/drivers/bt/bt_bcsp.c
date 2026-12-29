/*
 * bt_bcsp.c - CSR BCSP SLIP framing, Link Establishment, HCI, and scan.
 */
#include "bt_priv.h"

uint8_t bt_bcsp_hdr_csum(uint8_t b0, uint8_t b1, uint8_t b2) {
    return (uint8_t)(~(uint32_t)(b0 + b1 + b2));
}

/* Reflected CCITT CRC-16 nibble table matching CSR8810 / Linux hci_bcsp.c. */
static const uint16_t s_bcsp_crc_tbl[16] = {
    0x0000U, 0x1081U, 0x2102U, 0x3183U,
    0x4204U, 0x5285U, 0x6306U, 0x7387U,
    0x8408U, 0x9489U, 0xA50AU, 0xB58BU,
    0xC60CU, 0xD68DU, 0xE70EU, 0xF78FU
};

static uint16_t bcsp_crc_update(uint16_t crc, uint8_t byte) {
    crc = (uint16_t)((crc >> 4) ^ s_bcsp_crc_tbl[(crc ^ byte) & 0x0FU]);
    crc = (uint16_t)((crc >> 4) ^ s_bcsp_crc_tbl[(crc ^ (byte >> 4)) & 0x0FU]);
    return crc;
}

static uint16_t bcsp_crc_reverse(uint16_t crc) {
    uint16_t rev = 0U;
    for (uint32_t i = 0U; i < 16U; i++) {
        rev = (uint16_t)((rev << 1) | (crc & 1U));
        crc >>= 1;
    }
    return rev;
}

uint16_t bt_bcsp_crc16(const uint8_t *data, uint32_t len) {
    uint16_t crc = 0xFFFFU;
    if (data != NULL) {
        for (uint32_t i = 0U; i < len; i++) {
            crc = bcsp_crc_update(crc, data[i]);
        }
    }
    return bcsp_crc_reverse(crc);
}

static uint32_t slip_put(uint8_t *out, uint32_t pos, uint32_t cap, uint8_t byte) {
    if (byte == BT_SLIP_END) {
        if (pos + 2U > cap) {
            return 0U;
        }
        out[pos++] = BT_SLIP_ESC;
        out[pos++] = BT_SLIP_ESC_END;
        return pos;
    }
    if (byte == BT_SLIP_ESC) {
        if (pos + 2U > cap) {
            return 0U;
        }
        out[pos++] = BT_SLIP_ESC;
        out[pos++] = BT_SLIP_ESC_ESC;
        return pos;
    }
    if (pos + 1U > cap) {
        return 0U;
    }
    out[pos++] = byte;
    return pos;
}

uint32_t bt_bcsp_encode_frame(uint8_t seq, uint8_t ack, uint8_t rel, uint8_t ch,
                              const uint8_t *payload, uint16_t len,
                              uint8_t *out, uint32_t out_cap) {
    if (out == NULL || out_cap < 10U || (len > 0U && payload == NULL) || len > 0x0FFFU) {
        return 0U;
    }

    uint8_t use_crc = (ch != BT_BCSP_CH_ACK) ? 1U : 0U;
    uint8_t hdr[4];
    hdr[0] = (uint8_t)((seq & 7U) | ((ack & 7U) << 3) | (use_crc ? 0x40U : 0U) | (rel ? 0x80U : 0U));
    hdr[1] = (uint8_t)((ch & 0x0FU) | ((len & 0x0FU) << 4));
    hdr[2] = (uint8_t)((len >> 4) & 0xFFU);
    hdr[3] = bt_bcsp_hdr_csum(hdr[0], hdr[1], hdr[2]);

    uint16_t crc = 0xFFFFU;
    uint32_t pos = 0U;
    out[pos++] = BT_SLIP_END;
    for (uint32_t i = 0U; i < 4U; i++) {
        if (use_crc) {
            crc = bcsp_crc_update(crc, hdr[i]);
        }
        pos = slip_put(out, pos, out_cap, hdr[i]);
        if (pos == 0U) {
            return 0U;
        }
    }
    for (uint16_t i = 0U; i < len; i++) {
        if (use_crc) {
            crc = bcsp_crc_update(crc, payload[i]);
        }
        pos = slip_put(out, pos, out_cap, payload[i]);
        if (pos == 0U) {
            return 0U;
        }
    }
    if (use_crc) {
        uint16_t final_crc = bcsp_crc_reverse(crc);
        pos = slip_put(out, pos, out_cap, (uint8_t)((final_crc >> 8) & 0xFFU));
        if (pos == 0U) {
            return 0U;
        }
        pos = slip_put(out, pos, out_cap, (uint8_t)(final_crc & 0xFFU));
        if (pos == 0U) {
            return 0U;
        }
    }
    if (pos + 1U > out_cap) {
        return 0U;
    }
    out[pos++] = BT_SLIP_END;
    return pos;
}

static void record_bad_frame(uint8_t reason, const uint8_t *buf, uint32_t len) {
    bt_priv_st.bcsp_bad_hdr++;
    bt_priv_st.last_bad_reason = reason;
    bt_priv_st.last_bad_len = (len > 0xFFFFU) ? 0xFFFFU : (uint16_t)len;
    uint32_t n = (len > sizeof(bt_priv_st.last_bad_raw))
                     ? (uint32_t)sizeof(bt_priv_st.last_bad_raw)
                     : len;
    bt_priv_mem_zero(bt_priv_st.last_bad_raw, (uint32_t)sizeof(bt_priv_st.last_bad_raw));
    if (buf != NULL && n > 0U) {
        bt_priv_mem_copy(bt_priv_st.last_bad_raw, buf, n);
    }
}

int bt_bcsp_decode_frame(const uint8_t *slip_buf, uint32_t slip_len,
                         struct bt_bcsp_pkt *out) {
    if (slip_buf == NULL || out == NULL || slip_len < 4U) {
        return BT_ERR_INVAL;
    }

    uint32_t rlen = 0U;
    int esc = 0;

    for (uint32_t i = 0U; i < slip_len; i++) {
        uint8_t b = slip_buf[i];
        if (esc) {
            if (b == BT_SLIP_ESC_END) {
                b = BT_SLIP_END;
            } else if (b == BT_SLIP_ESC_ESC) {
                b = BT_SLIP_ESC;
            } else {
                record_bad_frame(1U, slip_buf, slip_len);
                return BT_ERR_PROTO;
            }
            esc = 0;
        } else if (b == BT_SLIP_ESC) {
            esc = 1;
            continue;
        } else if (b == BT_SLIP_END) {
            continue;
        }
        if (rlen >= sizeof(bt_priv_dec_raw)) {
            record_bad_frame(2U, slip_buf, slip_len);
            return BT_ERR_PROTO;
        }
        bt_priv_dec_raw[rlen++] = b;
    }

    if (esc || rlen < 4U) {
        record_bad_frame(3U, bt_priv_dec_raw, rlen);
        return BT_ERR_PROTO;
    }

    uint8_t want = bt_bcsp_hdr_csum(bt_priv_dec_raw[0], bt_priv_dec_raw[1], bt_priv_dec_raw[2]);
    if (bt_priv_dec_raw[3] != want) {
        record_bad_frame(4U, bt_priv_dec_raw, rlen);
        return BT_ERR_PROTO;
    }

    uint16_t plen = (uint16_t)(((bt_priv_dec_raw[1] >> 4) & 0x0FU) | ((uint16_t)bt_priv_dec_raw[2] << 4));
    uint8_t has_crc = (uint8_t)((bt_priv_dec_raw[0] >> 6) & 1U);
    if (plen > sizeof(out->data) || rlen < (uint32_t)(4U + plen + (has_crc ? 2U : 0U))) {
        record_bad_frame(5U, bt_priv_dec_raw, rlen);
        return BT_ERR_PROTO;
    }
    if (has_crc) {
        uint16_t got_crc = (uint16_t)(((uint16_t)bt_priv_dec_raw[4U + plen] << 8) |
                                      (uint16_t)bt_priv_dec_raw[5U + plen]);
        uint16_t exp_crc = bt_bcsp_crc16(bt_priv_dec_raw, 4U + plen);
        if (got_crc != exp_crc) {
            record_bad_frame(6U, bt_priv_dec_raw, rlen);
            return BT_ERR_PROTO;
        }
    }

    out->seq = (uint8_t)(bt_priv_dec_raw[0] & 7U);
    out->ack = (uint8_t)((bt_priv_dec_raw[0] >> 3) & 7U);
    out->crc = has_crc;
    out->rel = (uint8_t)((bt_priv_dec_raw[0] >> 7) & 1U);
    out->ch  = (uint8_t)(bt_priv_dec_raw[1] & 0x0FU);
    out->len = plen;
    if (plen > 0U) {
        bt_priv_mem_copy(out->data, bt_priv_dec_raw + 4U, plen);
    }
    return BT_OK;
}

int bt_priv_bcsp_send_pkt(uint8_t seq, uint8_t ack, uint8_t rel, uint8_t ch,
                         const uint8_t *payload, uint16_t len) {
    uint32_t flen = bt_bcsp_encode_frame(seq, ack, rel, ch, payload, len,
                                         bt_priv_tx_frame, sizeof(bt_priv_tx_frame));
    if (flen == 0U) {
        return BT_ERR_INVAL;
    }
    int rc = bt_uart_write(bt_priv_tx_frame, flen);
    if (rc == BT_OK) {
        bt_priv_st.bcsp_tx_pkts++;
    }
    return rc;
}

/* Read one complete SLIP-delimited BCSP frame within timeout_ms (persistent state). */
int bt_priv_bcsp_recv_pkt(struct bt_bcsp_pkt *out, uint32_t timeout_ms,
                         uint8_t *raw_cap, uint32_t raw_cap_sz, uint32_t *raw_len_out) {
    uint32_t rcap_n = 0U;
    uint32_t waited_us = 0U;
    uint32_t rx_noise_bytes = 0U;
    uint32_t limit_us = timeout_ms * 1000U;
    uint32_t grace_us = limit_us + 20000U;

    while (waited_us < limit_us || (bt_priv_slip_in_frame && bt_priv_slip_len > 0U && waited_us < grace_us)) {
        uint8_t b = 0U;
        if (bt_priv_usif3_rx_getc(&b)) {
            bt_priv_st.rx_bytes++;
            waited_us += 87U; /* ~1 byte at 115200 8N1 so slow steady noise still times out */
            if (++rx_noise_bytes >= 8192U) {
                /* Bound loops under continuous UART noise (e.g. baud mismatch). */
                break;
            }
            if (raw_cap != NULL && rcap_n < raw_cap_sz) {
                raw_cap[rcap_n++] = b;
            }
            if (b == BT_SLIP_END) {
                if (bt_priv_slip_in_frame && bt_priv_slip_len >= 4U) {
                    if (raw_len_out != NULL) {
                        *raw_len_out = rcap_n;
                    }
                    int rc = bt_bcsp_decode_frame(bt_priv_rx_slip, bt_priv_slip_len, out);
                    bt_priv_slip_len = 0U;
                    if (rc == BT_OK) {
                        /* Keep in_frame=1: in SLIP/BCSP a single 0xC0 can end
                         * one frame and start the next back-to-back frame. */
                        bt_priv_slip_in_frame = 1;
                        bt_priv_st.bcsp_rx_pkts++;
                        bt_priv_st.last_pkt_ch  = out->ch;
                        bt_priv_st.last_pkt_rel = out->rel;
                        bt_priv_st.last_pkt_seq = out->seq;
                        bt_priv_st.last_pkt_ack = out->ack;
                        bt_priv_st.last_pkt_len = out->len;
                        if (out->len > 0U) {
                            uint32_t n = (out->len > 16U) ? 16U : (uint32_t)out->len;
                            bt_priv_mem_copy(bt_priv_st.last_pkt_data, out->data, n);
                        }
                        return BT_OK;
                    }
                    /* Keep in_frame=1: this 0xC0 may start the next valid frame. */
                    continue;
                }
                bt_priv_slip_in_frame = 1;
                bt_priv_slip_len = 0U;
            } else if (bt_priv_slip_in_frame) {
                if (bt_priv_slip_len < sizeof(bt_priv_rx_slip)) {
                    bt_priv_rx_slip[bt_priv_slip_len++] = b;
                } else {
                    bt_priv_slip_in_frame = 0;
                    bt_priv_slip_len = 0U;
                }
            }
            continue;
        }
        platform_udelay(200U);
        waited_us += 200U;
    }

    if (raw_len_out != NULL) {
        *raw_len_out = rcap_n;
    }
    return BT_ERR_TIMEOUT;
}

int bt_priv_bcsp_handle_rel_ack(const struct bt_bcsp_pkt *pkt) {
    if (!pkt->rel) {
        return 0; /* unreliable: always deliver */
    }
    int is_dup = 0;
    if (pkt->seq == bt_priv_st.rx_expected_seq) {
        bt_priv_st.rx_expected_seq = (uint8_t)((pkt->seq + 1U) & 7U);
        bt_priv_st.rx_ack = bt_priv_st.rx_expected_seq;
    } else {
        is_dup = 1;
    }
    (void)bt_priv_bcsp_send_pkt(0U, bt_priv_st.rx_ack, 0U, BT_BCSP_CH_ACK, NULL, 0U);
    return is_dup;
}

void bt_priv_bcsp_handle_le(const struct bt_bcsp_pkt *pkt) {
    if (pkt->ch == BT_BCSP_CH_LE && pkt->len >= 4U) {
        if (bt_priv_mem_eq4(pkt->data, bt_priv_bcsp_sync)) {
            (void)bt_priv_bcsp_send_pkt(0U, 0U, 0U, BT_BCSP_CH_LE, bt_priv_bcsp_sync_resp, 4U);
        } else if (bt_priv_mem_eq4(pkt->data, bt_priv_bcsp_conf)) {
            (void)bt_priv_bcsp_send_pkt(0U, 0U, 0U, BT_BCSP_CH_LE, bt_priv_bcsp_conf_resp, 4U);
        }
    }
}

void bt_priv_record_unexp_pkt(const struct bt_bcsp_pkt *pkt) {
    if (pkt->ch == BT_BCSP_CH_HQ && bt_priv_hq_pkt_len == 0U) {
        bt_priv_hq_pkt_full_len = pkt->len;
        uint16_t n = (pkt->len > (uint16_t)sizeof(bt_priv_hq_pkt))
                         ? (uint16_t)sizeof(bt_priv_hq_pkt)
                         : pkt->len;
        if (n > 0U) {
            bt_priv_mem_copy(bt_priv_hq_pkt, pkt->data, n);
        }
        bt_priv_hq_pkt_len = n;
    }
    if (bt_priv_st.unexp_count < 4U) {
        uint8_t idx = bt_priv_st.unexp_count;
        bt_priv_st.unexp_ch[idx] = pkt->ch;
        bt_priv_st.unexp_len[idx] = (pkt->len > 255U) ? 255U : (uint8_t)pkt->len;
        uint32_t n = (pkt->len > 8U) ? 8U : (uint32_t)pkt->len;
        bt_priv_mem_zero(bt_priv_st.unexp_data[idx], 8U);
        if (n > 0U) {
            bt_priv_mem_copy(bt_priv_st.unexp_data[idx], pkt->data, n);
        }
    }
    if (bt_priv_st.unexp_count < 255U) {
        bt_priv_st.unexp_count++;
    }
    /* Stock CODE sub_4134EA90 replies with GETRESP on HQ channel 3 for SETREQ. */
    if (pkt->ch == BT_BCSP_CH_HQ && pkt->len >= 18U &&
        pkt->len <= (uint16_t)sizeof(bt_priv_hq_resp)) {
        uint16_t type = (uint16_t)(pkt->data[0] | ((uint16_t)pkt->data[1] << 8));
        if (type == BT_BCCMD_SETREQ) {
            bt_priv_mem_copy(bt_priv_hq_resp, pkt->data, pkt->len);
            bt_priv_hq_resp[0] = 0x01U; /* BT_BCCMD_GETRESP */
            bt_priv_hq_resp[1] = 0x00U;
            bt_priv_hq_resp[8] = 0x00U; /* status = OK */
            bt_priv_hq_resp[9] = 0x00U;
            if (bt_priv_bcsp_send_pkt(bt_priv_st.tx_seq, bt_priv_st.rx_ack, 1U, BT_BCSP_CH_HQ,
                              bt_priv_hq_resp, pkt->len) == BT_OK) {
                bt_priv_st.tx_seq = (uint8_t)((bt_priv_st.tx_seq + 1U) & 7U);
            }
        }
    }
}

int bt_bcsp_sync(uint32_t max_tries) {
    if (max_tries == 0U) {
        max_tries = 1U;
    }

    bt_priv_st.bcsp_synced = 0U;
    bt_priv_st.last_raw_len = 0U;
    bt_priv_st.tx_seq = 0U;
    bt_priv_st.rx_ack = 0U;
    bt_priv_st.rx_expected_seq = 0U;
    bt_priv_st.unexp_count = 0U;
    bt_priv_hq_pkt_len = 0U;
    bt_priv_hq_pkt_full_len = 0U;
    bt_priv_slip_in_frame = 0;
    bt_priv_slip_len = 0U;
    int got_sync_resp = 0;
    int got_conf = 0;

    for (uint32_t i = 0U; i < max_tries; i++) {
        const uint8_t *tx_pl = (got_sync_resp || got_conf) ? bt_priv_bcsp_conf : bt_priv_bcsp_sync;
        int rc = bt_priv_bcsp_send_pkt(0U, 0U, 0U, BT_BCSP_CH_LE, tx_pl, 4U);
        if (rc != BT_OK) {
            return rc;
        }

        /* Drain up to 8 back-to-back LE frames per round so SYNC/SYNC_RESP/CONF
         * complete quickly even when the peer initiates simultaneously. */
        uint32_t wait_ms = 80U;
        for (uint32_t d = 0U; d < 8U; d++) {
            uint32_t rlen = 0U;
            uint32_t off = bt_priv_st.last_raw_len;
            uint8_t *dst = (off < BT_RAW_CAP) ? (bt_priv_st.last_raw + off) : NULL;
            uint32_t rem = (off < BT_RAW_CAP) ? (BT_RAW_CAP - off) : 0U;
            rc = bt_priv_bcsp_recv_pkt(&bt_priv_rx_pkt, wait_ms, dst, rem, &rlen);
            if (rlen > 0U) {
                bt_priv_st.last_raw_len = off + rlen;
            }
            if (rc != BT_OK) {
                break;
            }
            wait_ms = 50U;
            if (bt_priv_rx_pkt.ch == BT_BCSP_CH_LE && bt_priv_rx_pkt.len >= 4U) {
                if (bt_priv_mem_eq4(bt_priv_rx_pkt.data, bt_priv_bcsp_sync)) {
                    (void)bt_priv_bcsp_send_pkt(0U, 0U, 0U, BT_BCSP_CH_LE, bt_priv_bcsp_sync_resp, 4U);
                } else if (bt_priv_mem_eq4(bt_priv_rx_pkt.data, bt_priv_bcsp_sync_resp)) {
                    got_sync_resp = 1;
                    (void)bt_priv_bcsp_send_pkt(0U, 0U, 0U, BT_BCSP_CH_LE, bt_priv_bcsp_conf, 4U);
                } else if (bt_priv_mem_eq4(bt_priv_rx_pkt.data, bt_priv_bcsp_conf)) {
                    got_conf = 1;
                    (void)bt_priv_bcsp_send_pkt(0U, 0U, 0U, BT_BCSP_CH_LE, bt_priv_bcsp_conf_resp, 4U);
                    (void)bt_priv_bcsp_send_pkt(0U, 0U, 0U, BT_BCSP_CH_LE, bt_priv_bcsp_conf, 4U);
                } else if (bt_priv_mem_eq4(bt_priv_rx_pkt.data, bt_priv_bcsp_conf_resp) && (got_sync_resp || got_conf)) {
                    bt_priv_st.bcsp_synced = 1U;
                    bt_priv_st.proto = BT_PROTO_BCSP;
                    /* Drain/answer any trailing peer CONF or SYNC so peer exits Curious state. */
                    for (uint32_t t = 0U; t < 2U; t++) {
                        uint32_t trlen = 0U;
                        if (bt_priv_bcsp_recv_pkt(&bt_priv_rx_pkt, 40U, NULL, 0U, &trlen) != BT_OK) {
                            break;
                        }
                        if (bt_priv_rx_pkt.ch == BT_BCSP_CH_LE && bt_priv_rx_pkt.len >= 4U) {
                            if (bt_priv_mem_eq4(bt_priv_rx_pkt.data, bt_priv_bcsp_conf)) {
                                (void)bt_priv_bcsp_send_pkt(0U, 0U, 0U, BT_BCSP_CH_LE, bt_priv_bcsp_conf_resp, 4U);
                            } else if (bt_priv_mem_eq4(bt_priv_rx_pkt.data, bt_priv_bcsp_sync)) {
                                (void)bt_priv_bcsp_send_pkt(0U, 0U, 0U, BT_BCSP_CH_LE, bt_priv_bcsp_sync_resp, 4U);
                            }
                        }
                    }
                    return BT_OK;
                }
            }
        }
    }
    return BT_ERR_TIMEOUT;
}

static int hci_evt_matches_opcode(const uint8_t *evt, uint32_t len, uint16_t opcode) {
    if (len >= 6U && evt[0] == HCI_EVT_CMD_COMPLETE) {
        uint16_t ev_op = (uint16_t)(evt[3] | ((uint16_t)evt[4] << 8));
        return (ev_op == opcode) ? 1 : 0;
    }
    if (len >= 6U && evt[0] == HCI_EVT_CMD_STATUS) {
        uint16_t ev_op = (uint16_t)(evt[4] | ((uint16_t)evt[5] << 8));
        return (ev_op == opcode) ? 1 : 0;
    }
    return 0;
}

int bt_bcsp_hci_cmd(uint16_t opcode, const uint8_t *params, uint8_t plen,
                    uint8_t *evt_out, uint32_t evt_cap, uint32_t *evt_len_out,
                    uint32_t timeout_ms) {
    if (!bt_priv_st.bcsp_synced) {
        return BT_ERR_NO_HW;
    }
    if ((plen > 0U && params == NULL) || plen > 252U) {
        return BT_ERR_INVAL;
    }

    bt_priv_hci_cmd_buf[0] = (uint8_t)(opcode & 0xFFU);
    bt_priv_hci_cmd_buf[1] = (uint8_t)((opcode >> 8) & 0xFFU);
    bt_priv_hci_cmd_buf[2] = plen;
    if (plen > 0U) {
        bt_priv_mem_copy(bt_priv_hci_cmd_buf + 3U, params, plen);
    }
    uint16_t cmd_len = (uint16_t)(3U + plen);

    uint8_t seq = bt_priv_st.tx_seq;
    uint8_t expect_ack = (uint8_t)((seq + 1U) & 7U);
    int rc = bt_priv_bcsp_send_pkt(seq, bt_priv_st.rx_ack, 1U, BT_BCSP_CH_HCI_CMD, bt_priv_hci_cmd_buf, cmd_len);
    if (rc != BT_OK) {
        return rc;
    }
    bt_priv_st.tx_seq = expect_ack;

    uint32_t tries = (timeout_ms < 100U) ? 1U : (timeout_ms / 100U);
    uint32_t retx_at = (tries >= 2U) ? (tries / 2U) : 0U;
    int retx_done = 0;
    int got_peer_ack = 0;

    for (uint32_t t = 0U; t < tries; t++) {
        if (!got_peer_ack && !retx_done && retx_at > 0U && t == retx_at) {
            (void)bt_priv_bcsp_send_pkt(seq, bt_priv_st.rx_ack, 1U, BT_BCSP_CH_HCI_CMD, bt_priv_hci_cmd_buf, cmd_len);
            retx_done = 1;
        }
        uint32_t rlen = 0U;
        rc = bt_priv_bcsp_recv_pkt(&bt_priv_rx_pkt, 100U, bt_priv_st.last_raw, BT_RAW_CAP, &rlen);
        if (rlen > 0U) {
            bt_priv_st.last_raw_len = rlen;
        }
        if (rc != BT_OK) {
            continue;
        }
        int is_dup = bt_priv_bcsp_handle_rel_ack(&bt_priv_rx_pkt);
        if (bt_priv_rx_pkt.ch == BT_BCSP_CH_LE) {
            bt_priv_bcsp_handle_le(&bt_priv_rx_pkt);
            if (!got_peer_ack && bt_priv_rx_pkt.len >= 4U && bt_priv_mem_eq4(bt_priv_rx_pkt.data, bt_priv_bcsp_conf)) {
                (void)bt_priv_bcsp_send_pkt(seq, bt_priv_st.rx_ack, 1U, BT_BCSP_CH_HCI_CMD, bt_priv_hci_cmd_buf, cmd_len);
            }
            continue;
        }
        /* Only reliable/ACK-bearing non-LE frames advance peer ack (LE uses ack=0). */
        if (((bt_priv_rx_pkt.ack - expect_ack) & 7U) < 4U) {
            got_peer_ack = 1;
        }
        if (is_dup) {
            continue;
        }
        if (bt_priv_rx_pkt.ch == BT_BCSP_CH_HCI_EVT &&
            hci_evt_matches_opcode(bt_priv_rx_pkt.data, bt_priv_rx_pkt.len, opcode)) {
            if (evt_out != NULL && evt_cap > 0U) {
                uint32_t n = (bt_priv_rx_pkt.len < evt_cap) ? (uint32_t)bt_priv_rx_pkt.len : evt_cap;
                bt_priv_mem_copy(evt_out, bt_priv_rx_pkt.data, n);
                if (evt_len_out != NULL) {
                    *evt_len_out = n;
                }
            }
            return BT_OK;
        }
        if (bt_priv_rx_pkt.ch != BT_BCSP_CH_ACK) {
            bt_priv_record_unexp_pkt(&bt_priv_rx_pkt);
        }
    }
    if (!got_peer_ack && bt_priv_st.tx_seq == expect_ack) {
        bt_priv_st.tx_seq = seq;
    }
    return BT_ERR_TIMEOUT;
}

static int hci_simple_cmd(uint16_t opcode, const uint8_t *params, uint8_t plen, uint32_t timeout_ms) {
    uint8_t evt[16];
    uint32_t elen = 0U;
    int rc = bt_bcsp_hci_cmd(opcode, params, plen, evt, sizeof(evt), &elen, timeout_ms);
    if (rc != BT_OK) {
        bt_priv_st.last_hci_opcode = opcode;
        bt_priv_st.last_hci_status = 0xFFU;
        return rc;
    }
    if (elen >= 6U && evt[0] == HCI_EVT_CMD_COMPLETE && evt[5] == 0x00U) {
        bt_priv_st.last_hci_opcode = opcode;
        bt_priv_st.last_hci_status = 0x00U;
        return BT_OK;
    }
    if (elen >= 6U && evt[0] == HCI_EVT_CMD_STATUS && evt[2] == 0x00U) {
        bt_priv_st.last_hci_opcode = opcode;
        bt_priv_st.last_hci_status = 0x00U;
        return BT_OK;
    }
    bt_priv_st.last_hci_opcode = opcode;
    if (elen >= 6U && evt[0] == HCI_EVT_CMD_COMPLETE) {
        bt_priv_st.last_hci_status = evt[5];
    } else if (elen >= 6U && evt[0] == HCI_EVT_CMD_STATUS) {
        bt_priv_st.last_hci_status = evt[2];
    } else {
        bt_priv_st.last_hci_status = 0xFFU;
    }
    return BT_ERR_PROTO;
}

int bt_hci_bringup_info(void) {
    uint8_t evt[64];
    uint32_t elen = 0U;

    /* HCI_Reset (0x0C03) */
    int rc = bt_bcsp_hci_cmd(HCI_OP_RESET, NULL, 0U, evt, sizeof(evt), &elen, 1000U);
    if (rc != BT_OK) {
        return rc;
    }

    /* HCI_Read_Local_Version_Information (0x1001) */
    elen = 0U;
    rc = bt_bcsp_hci_cmd(HCI_OP_READ_LOCAL_VERSION, NULL, 0U, evt, sizeof(evt), &elen, 500U);
    if (rc == BT_OK && elen >= 14U && evt[0] == HCI_EVT_CMD_COMPLETE && evt[5] == 0x00U) {
        bt_priv_st.hci_ver   = evt[6];
        bt_priv_st.hci_rev   = (uint16_t)(evt[7] | ((uint16_t)evt[8] << 8));
        bt_priv_st.mfg_id    = (uint16_t)(evt[10] | ((uint16_t)evt[11] << 8));
        bt_priv_st.ver_valid = 1U;
    }

    /* HCI_Read_BD_ADDR (0x1009) */
    elen = 0U;
    rc = bt_bcsp_hci_cmd(HCI_OP_READ_BD_ADDR, NULL, 0U, evt, sizeof(evt), &elen, 500U);
    if (rc == BT_OK && elen >= 12U && evt[0] == HCI_EVT_CMD_COMPLETE && evt[5] == 0x00U) {
        for (uint32_t i = 0U; i < 6U; i++) {
            bt_priv_st.bd_addr[i] = evt[6U + i];
        }
        bt_priv_st.bd_addr_valid = 1U;
    }
    return BT_OK;
}

int bt_set_local_name(const char *name) {
    if (!bt_priv_st.bcsp_synced) {
        return BT_ERR_NO_HW;
    }
    if (name == NULL) {
        return BT_ERR_INVAL;
    }
    uint8_t payload[248];
    bt_priv_mem_zero(payload, sizeof(payload));
    uint32_t n = bt_priv_str_len_max(name, sizeof(payload) - 1U);
    if (n > 0U) {
        bt_priv_mem_copy(payload, (const uint8_t *)name, n);
    }
    return hci_simple_cmd(HCI_OP_WRITE_LOCAL_NAME, payload, (uint8_t)sizeof(payload), 1000U);
}

int bt_set_discoverable(int on) {
    if (!bt_priv_st.bcsp_synced) {
        return BT_ERR_NO_HW;
    }
    uint8_t mode = on ? 0x03U : 0x00U; /* Inquiry Scan | Page Scan */
    int rc = hci_simple_cmd(HCI_OP_WRITE_SCAN_ENABLE, &mode, 1U, 500U);
    if (rc == BT_OK) {
        bt_priv_st.discoverable = on ? 1U : 0U;
    }
    return rc;
}

void bt_priv_save_prof_rx(uint32_t prof_idx) {
    if (prof_idx >= 3U) {
        return;
    }
    uint32_t n = (bt_priv_st.last_raw_len > 16U) ? 16U : bt_priv_st.last_raw_len;
    bt_priv_st.prof_rx_len[prof_idx] = (uint8_t)n;
    if (n > 0U) {
        bt_priv_mem_copy(bt_priv_st.prof_rx[prof_idx], bt_priv_st.last_raw, n);
    }
}

int bt_finish_hci_setup(void) {
    /* Enable standard + RSSI + Extended Inquiry Result + Remote Name events. */
    static const uint8_t evt_mask[8] = {
        0xFFU, 0xFFU, 0xFBU, 0xFFU, 0x07U, 0xF8U, 0xBFU, 0x3DU
    };
    int rc = hci_simple_cmd(HCI_OP_SET_EVENT_MASK, evt_mask, (uint8_t)sizeof(evt_mask), 500U);
    if (rc != BT_OK) {
        return rc;
    }

    (void)bt_set_local_name("CatFishOS");

    /* Class of Device: Smartphone (0x5A020C). */
    static const uint8_t cod[3] = { 0x0CU, 0x02U, 0x5AU };
    (void)hci_simple_cmd(HCI_OP_WRITE_CLASS_OF_DEV, cod, (uint8_t)sizeof(cod), 500U);

    /* Best-effort: enable Inquiry Result with RSSI (mode 1). */
    uint8_t inq_mode = 0x01U;
    (void)hci_simple_cmd(HCI_OP_WRITE_INQUIRY_MODE, &inq_mode, 1U, 500U);

    bt_priv_st.ready = 1U;
    return BT_OK;
}

int bt_up(void) {
    bt_priv_st.ready = 0U;
    bt_priv_st.discoverable = 0U;
    bt_priv_st.ver_valid = 0U;
    bt_priv_st.bd_addr_valid = 0U;
    bt_priv_scan_count = 0U;
    bt_priv_mem_zero(bt_priv_st.prof_rx_len, (uint32_t)sizeof(bt_priv_st.prof_rx_len));
    bt_priv_mem_zero(bt_priv_st.prof_rx, (uint32_t)sizeof(bt_priv_st.prof_rx));

    int rc = bt_hw_power_on();
    if (rc != BT_OK) {
        return rc;
    }

    bt_usif3_set_pinmux(1, BT_PCL49_M0_TX, BT_PCL50_M0_CTS);

    /* Attempt 0: Boot ROM BGR /4 (avoids the post-bt_up prof=0 stall where
     * USIF3 RX retains 16 bytes and RIS sets 0x1000). Once HCI is up, switch
     * to CODE_26M (TMO_CFG=0x3A, PRTC_CFG=0x00A00108) for dbad=0, rpc=4..8ms. */
    bt_priv_st.last_raw_len = 0U;
    rc = bt_usif3_uart_init(BT_UART_BGR_115200, BT_UART_ROM_FDIV_115200_26M, BT_PRTC_8E1);
    if (rc == BT_OK) {
        bt_uart_flush_rx();
        rc = bt_bcsp_sync(12U);
        if (rc != BT_OK) {
            bt_priv_save_prof_rx((uint32_t)BT_BAUD_PROF_ROM_DIV4);
        }
    }

    /* Attempt 1: stock CODE 26 MHz 115200 8E1 fallback. */
    if (rc != BT_OK) {
        bt_priv_st.last_raw_len = 0U;
        rc = bt_usif3_uart_init_stock(BT_PRTC_CODE_8E1);
        if (rc == BT_OK) {
            bt_uart_flush_rx();
            rc = bt_bcsp_sync(20U);
            if (rc != BT_OK) {
                bt_priv_save_prof_rx((uint32_t)BT_BAUD_PROF_CODE_26M);
            }
        }
    }

    /* Attempt 2: stock CODE 52 MHz 115200 8E1 (BGR=0x01510120, FDIV=0x33, PRTC=0x108). */
    if (rc != BT_OK) {
        bt_priv_st.last_raw_len = 0U;
        rc = bt_usif3_uart_init_stock_52m(BT_PRTC_8E1);
        if (rc == BT_OK) {
            bt_uart_flush_rx();
            rc = bt_bcsp_sync(8U);
            if (rc != BT_OK) {
                bt_priv_save_prof_rx((uint32_t)BT_BAUD_PROF_CODE_52M);
            }
        }
    }

    if (rc != BT_OK) {
        return rc;
    }

    /* Bootstrap flashless CSR8810A04 ROM with stock PSKeys + WARM_RESET before HCI_Reset. */
    rc = bt_csr8810_bootstrap();
    if (rc != BT_OK) {
        return rc;
    }

    rc = bt_hci_bringup_info();
    if (rc != BT_OK) {
        return rc;
    }

    rc = bt_finish_hci_setup();
    if (rc != BT_OK) {
        return rc;
    }

    rc = bt_set_discoverable(1);
    if (rc == BT_OK && bt_priv_st.baud_profile != (uint8_t)BT_BAUD_PROF_CODE_26M) {
        (void)bt_usif3_uart_init_stock(BT_PRTC_CODE_8E1);
    }
    return rc;
}

int bt_off(void) {
    return bt_hw_power_off();
}

static int scan_upsert(const uint8_t bd_addr[6], uint8_t psr, const uint8_t cod[3],
                       uint16_t clk_off, int has_rssi, int8_t rssi) {
    int idx = -1;
    for (uint32_t i = 0U; i < bt_priv_scan_count; i++) {
        if (bt_priv_mem_eq_n(bt_priv_scan_devs[i].bd_addr, bd_addr, 6U)) {
            idx = (int)i;
            break;
        }
    }
    if (idx < 0) {
        if (bt_priv_scan_count >= BT_SCAN_MAX_DEVS) {
            return -1;
        }
        idx = (int)bt_priv_scan_count++;
        bt_priv_mem_zero(&bt_priv_scan_devs[idx], (uint32_t)sizeof(bt_priv_scan_devs[idx]));
        bt_priv_mem_copy(bt_priv_scan_devs[idx].bd_addr, bd_addr, 6U);
    }
    bt_priv_scan_devs[idx].page_scan_rep = psr;
    bt_priv_scan_devs[idx].cod[0] = cod[0];
    bt_priv_scan_devs[idx].cod[1] = cod[1];
    bt_priv_scan_devs[idx].cod[2] = cod[2];
    bt_priv_scan_devs[idx].clock_offset = clk_off;
    if (has_rssi) {
        bt_priv_scan_devs[idx].rssi = rssi;
        bt_priv_scan_devs[idx].has_rssi = 1U;
    }
    return idx;
}

static void parse_eir_name(struct bt_scan_dev *dev, const uint8_t *eir, uint32_t len) {
    uint32_t pos = 0U;
    while (pos < len) {
        uint8_t flen = eir[pos];
        if (flen == 0U || pos + 1U + flen > len) {
            break;
        }
        uint8_t ftype = eir[pos + 1U];
        if (ftype == 0x08U || ftype == 0x09U) {
            uint32_t nlen = (uint32_t)(flen - 1U);
            bt_priv_copy_clean_name(dev->name, BT_NAME_MAX, eir + pos + 2U, nlen);
            if (ftype == 0x09U) {
                return;
            }
        }
        pos += (uint32_t)(1U + flen);
    }
}

static void parse_inquiry_event(const uint8_t *evt, uint32_t elen) {
    if (elen < 3U) {
        return;
    }
    uint8_t code = evt[0];
    uint8_t num = evt[2];
    if (code == HCI_EVT_INQUIRY_RESULT || code == HCI_EVT_INQUIRY_RESULT_RSSI) {
        /* BT Core Spec Vol 2 Part E 7.7.2 / 7.7.33: fields are columnar (SoA). */
        int has_rssi = (code == HCI_EVT_INQUIRY_RESULT_RSSI) ? 1 : 0;
        uint32_t n = (uint32_t)num;
        if (n == 0U || 3U + n * 14U > elen) {
            return;
        }
        uint32_t bd_off  = 3U;
        uint32_t psr_off = bd_off + n * 6U;
        uint32_t cod_off = psr_off + n * (has_rssi ? 2U : 3U);
        uint32_t clk_off = cod_off + n * 3U;
        uint32_t rss_off = clk_off + n * 2U;
        for (uint32_t i = 0U; i < n; i++) {
            const uint8_t *bd = evt + bd_off + i * 6U;
            uint8_t psr = evt[psr_off + i];
            const uint8_t *cod = evt + cod_off + i * 3U;
            uint16_t clk = (uint16_t)(evt[clk_off + i * 2U] |
                                      ((uint16_t)evt[clk_off + i * 2U + 1U] << 8));
            int8_t rssi = has_rssi ? (int8_t)evt[rss_off + i] : 0;
            (void)scan_upsert(bd, psr, cod, clk, has_rssi, rssi);
        }
    } else if (code == HCI_EVT_EXT_INQUIRY_RESULT && elen >= 17U) {
        const uint8_t *bd = evt + 3U;
        uint8_t psr = evt[9];
        const uint8_t *cod = evt + 11U;
        uint16_t clk = (uint16_t)(evt[14] | ((uint16_t)evt[15] << 8));
        int8_t rssi = (int8_t)evt[16];
        int idx = scan_upsert(bd, psr, cod, clk, 1, rssi);
        if (idx >= 0 && elen > 17U) {
            parse_eir_name(&bt_priv_scan_devs[idx], evt + 17U, elen - 17U);
        }
    }
}

static void fetch_remote_name(struct bt_scan_dev *dev) {
    uint8_t params[10];
    bt_priv_mem_copy(params, dev->bd_addr, 6U);
    params[6] = dev->page_scan_rep;
    params[7] = 0U;
    uint16_t clk = (uint16_t)(dev->clock_offset | 0x8000U);
    params[8] = (uint8_t)(clk & 0xFFU);
    params[9] = (uint8_t)((clk >> 8) & 0xFFU);

    uint8_t evt[16];
    uint32_t elen = 0U;
    int rc = bt_bcsp_hci_cmd(HCI_OP_REMOTE_NAME_REQ, params, (uint8_t)sizeof(params),
                             evt, sizeof(evt), &elen, 500U);
    if (rc != BT_OK || elen < 6U || evt[0] != HCI_EVT_CMD_STATUS || evt[2] != 0x00U) {
        return;
    }

    for (uint32_t t = 0U; t < 15U; t++) {
        uint32_t rlen = 0U;
        rc = bt_priv_bcsp_recv_pkt(&bt_priv_rx_pkt, 100U, NULL, 0U, &rlen);
        if (rc != BT_OK) {
            continue;
        }
        int is_dup = bt_priv_bcsp_handle_rel_ack(&bt_priv_rx_pkt);
        if (bt_priv_rx_pkt.ch == BT_BCSP_CH_LE) {
            bt_priv_bcsp_handle_le(&bt_priv_rx_pkt);
            continue;
        }
        if (is_dup || bt_priv_rx_pkt.ch != BT_BCSP_CH_HCI_EVT || bt_priv_rx_pkt.len < 9U) {
            continue;
        }
        if (bt_priv_rx_pkt.data[0] == HCI_EVT_REMOTE_NAME_COMPLETE &&
            bt_priv_mem_eq_n(bt_priv_rx_pkt.data + 3U, dev->bd_addr, 6U)) {
            if (bt_priv_rx_pkt.data[2] == 0x00U) {
                bt_priv_copy_clean_name(dev->name, BT_NAME_MAX, bt_priv_rx_pkt.data + 9U,
                                (uint32_t)(bt_priv_rx_pkt.len - 9U));
            }
            return;
        }
    }
}

int bt_scan(uint8_t duration_1280ms, struct bt_scan_dev *out_devs,
            uint32_t max_devs, uint32_t *out_count) {
    if (!bt_priv_st.bcsp_synced) {
        return BT_ERR_NO_HW;
    }
    if (duration_1280ms == 0U) {
        duration_1280ms = 4U;
    } else if (duration_1280ms > 10U) {
        duration_1280ms = 10U;
    }

    bt_priv_scan_count = 0U;
    uint8_t params[5] = { 0x33U, 0x8BU, 0x9EU, duration_1280ms, 0x00U }; /* GIAC */
    int rc = hci_simple_cmd(HCI_OP_INQUIRY, params, (uint8_t)sizeof(params), 800U);
    if (rc != BT_OK) {
        return rc;
    }

    uint32_t total_ms = (uint32_t)duration_1280ms * 1280U + 2500U;
    uint32_t tries = total_ms / 100U;
    int done = 0;
    bt_priv_st.last_raw_len = 0U;

    for (uint32_t t = 0U; t < tries; t++) {
        uint32_t rlen = 0U;
        uint32_t off = bt_priv_st.last_raw_len;
        uint8_t *dst = (off < BT_RAW_CAP) ? (bt_priv_st.last_raw + off) : NULL;
        uint32_t rem = (off < BT_RAW_CAP) ? (BT_RAW_CAP - off) : 0U;
        rc = bt_priv_bcsp_recv_pkt(&bt_priv_rx_pkt, 100U, dst, rem, &rlen);
        if (rlen > 0U) {
            bt_priv_st.last_raw_len = off + rlen;
        }
        if (rc != BT_OK) {
            continue;
        }
        int is_dup = bt_priv_bcsp_handle_rel_ack(&bt_priv_rx_pkt);
        if (bt_priv_rx_pkt.ch == BT_BCSP_CH_LE) {
            bt_priv_bcsp_handle_le(&bt_priv_rx_pkt);
            continue;
        }
        if (is_dup || bt_priv_rx_pkt.ch == BT_BCSP_CH_ACK) {
            continue;
        }
        if (bt_priv_rx_pkt.ch != BT_BCSP_CH_HCI_EVT || bt_priv_rx_pkt.len < 2U) {
            bt_priv_record_unexp_pkt(&bt_priv_rx_pkt);
            continue;
        }
        if (bt_priv_rx_pkt.data[0] == HCI_EVT_INQUIRY_COMPLETE) {
            done = 1;
            break;
        }
        if (bt_priv_rx_pkt.data[0] != HCI_EVT_INQUIRY_RESULT &&
            bt_priv_rx_pkt.data[0] != HCI_EVT_INQUIRY_RESULT_RSSI &&
            bt_priv_rx_pkt.data[0] != HCI_EVT_EXT_INQUIRY_RESULT) {
            bt_priv_record_unexp_pkt(&bt_priv_rx_pkt);
            continue;
        }
        parse_inquiry_event(bt_priv_rx_pkt.data, bt_priv_rx_pkt.len);
    }

    /* Resolve names for devices without an EIR name (cap at 8 to keep scan snappy). */
    uint32_t name_tries = 0U;
    for (uint32_t i = 0U; i < bt_priv_scan_count && name_tries < 8U; i++) {
        if (bt_priv_scan_devs[i].name[0] == '\0') {
            fetch_remote_name(&bt_priv_scan_devs[i]);
            name_tries++;
        }
    }

    (void)bt_get_scan_results(out_devs, max_devs, out_count);
    return (done || bt_priv_scan_count > 0U) ? BT_OK : BT_ERR_TIMEOUT;
}

int bt_get_scan_results(struct bt_scan_dev *out_devs, uint32_t max_devs,
                        uint32_t *out_count) {
    uint32_t n = bt_priv_scan_count;
    if (out_devs != NULL && max_devs > 0U) {
        if (n > max_devs) {
            n = max_devs;
        }
        for (uint32_t i = 0U; i < n; i++) {
            out_devs[i] = bt_priv_scan_devs[i];
        }
    }
    if (out_count != NULL) {
        *out_count = bt_priv_scan_count;
    }
    return BT_OK;
}
