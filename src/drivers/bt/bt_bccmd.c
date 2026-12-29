/*
 * bt_bccmd.c - CSR BCCMD transport, PSKey bootstrap, radiotest, and probe.
 */
#include "bt_priv.h"

static int bccmd_xfer(uint16_t type, uint16_t varid,
                      const uint8_t *payload, uint16_t plen,
                      uint8_t *resp_out, uint32_t resp_cap,
                      uint32_t *resp_len_out, uint16_t *stat_out,
                      uint32_t timeout_ms) {
    if (!bt_priv_st.bcsp_synced) {
        return BT_ERR_NO_HW;
    }
    if (plen > 0U && payload == NULL) {
        return BT_ERR_INVAL;
    }
    /* Match stock CODE sub_4141D10C: total bytes = max(18, 10 + plen), even. */
    uint32_t total_bytes = 10U + (uint32_t)plen;
    if (total_bytes < 18U) {
        total_bytes = 18U;
    } else if ((total_bytes & 1U) != 0U) {
        total_bytes++;
    }
    if (total_bytes > sizeof(bt_priv_bccmd_buf)) {
        return BT_ERR_INVAL;
    }
    uint16_t total_words = (uint16_t)(total_bytes / 2U);
    bt_priv_mem_zero(bt_priv_bccmd_buf, total_bytes);

    uint16_t req_seq = ++bt_priv_bccmd_seq;
    bt_priv_bccmd_buf[0] = (uint8_t)(type & 0xFFU);
    bt_priv_bccmd_buf[1] = (uint8_t)((type >> 8) & 0xFFU);
    bt_priv_bccmd_buf[2] = (uint8_t)(total_words & 0xFFU);
    bt_priv_bccmd_buf[3] = (uint8_t)((total_words >> 8) & 0xFFU);
    bt_priv_bccmd_buf[4] = (uint8_t)(req_seq & 0xFFU);
    bt_priv_bccmd_buf[5] = (uint8_t)((req_seq >> 8) & 0xFFU);
    bt_priv_bccmd_buf[6] = (uint8_t)(varid & 0xFFU);
    bt_priv_bccmd_buf[7] = (uint8_t)((varid >> 8) & 0xFFU);
    if (plen > 0U) {
        bt_priv_mem_copy(bt_priv_bccmd_buf + 10U, payload, plen);
    }

    uint8_t seq = bt_priv_st.tx_seq;
    uint8_t expect_ack = (uint8_t)((seq + 1U) & 7U);
    int rc = bt_priv_bcsp_send_pkt(seq, bt_priv_st.rx_ack, 1U, BT_BCSP_CH_BCCMD,
                           bt_priv_bccmd_buf, (uint16_t)total_bytes);
    if (rc != BT_OK) {
        return rc;
    }
    bt_priv_st.tx_seq = expect_ack;

    if (timeout_ms == 0U) {
        return BT_OK;
    }

    uint32_t tries = (timeout_ms < 50U) ? 1U : (timeout_ms / 50U);
    uint32_t retx_at = (tries >= 2U) ? (tries / 2U) : 0U;
    int retx_done = 0;
    int got_peer_ack = 0;

    for (uint32_t t = 0U; t < tries; t++) {
        if (!got_peer_ack && !retx_done && retx_at > 0U && t == retx_at) {
            (void)bt_priv_bcsp_send_pkt(seq, bt_priv_st.rx_ack, 1U, BT_BCSP_CH_BCCMD,
                                bt_priv_bccmd_buf, (uint16_t)total_bytes);
            retx_done = 1;
        }
        uint32_t rlen = 0U;
        rc = bt_priv_bcsp_recv_pkt(&bt_priv_rx_pkt, 50U, NULL, 0U, &rlen);
        if (rc != BT_OK) {
            continue;
        }
        int is_dup = bt_priv_bcsp_handle_rel_ack(&bt_priv_rx_pkt);
        if (bt_priv_rx_pkt.ch == BT_BCSP_CH_LE) {
            bt_priv_bcsp_handle_le(&bt_priv_rx_pkt);
            if (!got_peer_ack && bt_priv_rx_pkt.len >= 4U && bt_priv_mem_eq4(bt_priv_rx_pkt.data, bt_priv_bcsp_conf)) {
                (void)bt_priv_bcsp_send_pkt(seq, bt_priv_st.rx_ack, 1U, BT_BCSP_CH_BCCMD,
                                    bt_priv_bccmd_buf, (uint16_t)total_bytes);
            }
            continue;
        }
        if (((bt_priv_rx_pkt.ack - expect_ack) & 7U) < 4U) {
            got_peer_ack = 1;
        }
        if (is_dup) {
            continue;
        }
        if (bt_priv_rx_pkt.ch != BT_BCSP_CH_ACK && bt_priv_rx_pkt.ch != BT_BCSP_CH_BCCMD) {
            bt_priv_record_unexp_pkt(&bt_priv_rx_pkt);
            continue;
        }
        if (bt_priv_rx_pkt.ch != BT_BCSP_CH_BCCMD || bt_priv_rx_pkt.len < 18U) {
            continue;
        }
        uint16_t rtype  = (uint16_t)(bt_priv_rx_pkt.data[0] | ((uint16_t)bt_priv_rx_pkt.data[1] << 8));
        uint16_t rseq   = (uint16_t)(bt_priv_rx_pkt.data[4] | ((uint16_t)bt_priv_rx_pkt.data[5] << 8));
        uint16_t rvarid = (uint16_t)(bt_priv_rx_pkt.data[6] | ((uint16_t)bt_priv_rx_pkt.data[7] << 8));
        uint16_t rstat  = (uint16_t)(bt_priv_rx_pkt.data[8] | ((uint16_t)bt_priv_rx_pkt.data[9] << 8));
        if (rtype == BT_BCCMD_GETRESP && rseq == req_seq && rvarid == varid) {
            if (stat_out != NULL) {
                *stat_out = rstat;
            }
            if (resp_out != NULL && resp_cap > 0U) {
                uint32_t n = (bt_priv_rx_pkt.len < resp_cap) ? (uint32_t)bt_priv_rx_pkt.len : resp_cap;
                bt_priv_mem_copy(resp_out, bt_priv_rx_pkt.data, n);
                if (resp_len_out != NULL) {
                    *resp_len_out = n;
                }
            }
            return (rstat == 0U) ? BT_OK : BT_ERR_PROTO;
        }
    }
    if (!got_peer_ack && bt_priv_st.tx_seq == expect_ack) {
        bt_priv_st.tx_seq = seq;
    }
    return BT_ERR_TIMEOUT;
}

int bt_bccmd_get_pskey(uint16_t pskey, uint16_t *words_out,
                       uint16_t max_words, uint16_t *words_len_out) {
    if (words_out == NULL || max_words == 0U || max_words > 80U) {
        return BT_ERR_INVAL;
    }
    uint32_t plen = 6U + (uint32_t)max_words * 2U;
    bt_priv_mem_zero(bt_priv_ps_pl, plen);
    bt_priv_ps_pl[0] = (uint8_t)(pskey & 0xFFU);
    bt_priv_ps_pl[1] = (uint8_t)((pskey >> 8) & 0xFFU);
    bt_priv_ps_pl[2] = (uint8_t)(max_words & 0xFFU);
    bt_priv_ps_pl[3] = (uint8_t)((max_words >> 8) & 0xFFU);
    bt_priv_ps_pl[4] = 0U;
    bt_priv_ps_pl[5] = 0U;

    uint8_t resp[200];
    uint32_t rlen = 0U;
    uint16_t stat = 0U;
    int rc = bccmd_xfer(BT_BCCMD_GETREQ, BT_BCCMD_VAR_PS, bt_priv_ps_pl, (uint16_t)plen,
                        resp, sizeof(resp), &rlen, &stat, 1000U);
    if (rc != BT_OK) {
        if (rc == BT_ERR_PROTO) {
            bt_priv_st.bccmd_fail_key = pskey;
            bt_priv_st.bccmd_fail_stat = stat;
        }
        return rc;
    }
    if (rlen < 16U) {
        return BT_ERR_PROTO;
    }
    uint16_t pslen = (uint16_t)(resp[12] | ((uint16_t)resp[13] << 8));
    uint16_t avail = (uint16_t)((rlen - 16U) / 2U);
    uint16_t n = pslen;
    if (n > avail) {
        n = avail;
    }
    if (n > max_words) {
        n = max_words;
    }
    for (uint16_t i = 0U; i < n; i++) {
        words_out[i] = (uint16_t)(resp[16U + i * 2U] |
                                  ((uint16_t)resp[17U + i * 2U] << 8));
    }
    if (words_len_out != NULL) {
        *words_len_out = n;
    }
    return BT_OK;
}

uint32_t bt_get_hq_pkt(uint8_t *out, uint32_t cap, uint16_t *full_len_out) {
    if (full_len_out != NULL) {
        *full_len_out = bt_priv_hq_pkt_full_len;
    }
    uint32_t n = ((uint32_t)bt_priv_hq_pkt_len < cap) ? (uint32_t)bt_priv_hq_pkt_len : cap;
    if (out != NULL && n > 0U) {
        bt_priv_mem_copy(out, bt_priv_hq_pkt, n);
    }
    return n;
}

int bt_bccmd_get_u16(uint16_t varid, uint16_t *val_out) {
    if (val_out == NULL) {
        return BT_ERR_INVAL;
    }
    uint8_t resp[32];
    uint32_t rlen = 0U;
    uint16_t stat = 0U;
    int rc = bccmd_xfer(BT_BCCMD_GETREQ, varid, NULL, 0U,
                        resp, sizeof(resp), &rlen, &stat, 600U);
    if (rc != BT_OK) {
        if (rc == BT_ERR_PROTO) {
            bt_priv_st.bccmd_fail_key = varid;
            bt_priv_st.bccmd_fail_stat = stat;
        }
        return rc;
    }
    if (rlen < 12U) {
        return BT_ERR_PROTO;
    }
    *val_out = (uint16_t)(resp[10] | ((uint16_t)resp[11] << 8));
    return BT_OK;
}

int bt_bccmd_set_u16(uint16_t varid, uint16_t val) {
    uint8_t pl[2] = { (uint8_t)(val & 0xFFU), (uint8_t)((val >> 8) & 0xFFU) };
    uint16_t stat = 0U;
    int rc = bccmd_xfer(BT_BCCMD_SETREQ, varid, pl, 2U,
                        NULL, 0U, NULL, &stat, 600U);
    if (rc == BT_ERR_PROTO) {
        bt_priv_st.bccmd_fail_key = varid;
        bt_priv_st.bccmd_fail_stat = stat;
    }
    return rc;
}

int bt_bccmd_get_u32(uint16_t varid, uint32_t *val_out) {
    if (val_out == NULL) {
        return BT_ERR_INVAL;
    }
    uint8_t resp[32];
    uint32_t rlen = 0U;
    uint16_t stat = 0U;
    int rc = bccmd_xfer(BT_BCCMD_GETREQ, varid, NULL, 0U,
                        resp, sizeof(resp), &rlen, &stat, 600U);
    if (rc != BT_OK) {
        if (rc == BT_ERR_PROTO) {
            bt_priv_st.bccmd_fail_key = varid;
            bt_priv_st.bccmd_fail_stat = stat;
        }
        return rc;
    }
    if (rlen < 14U) {
        return BT_ERR_PROTO;
    }
    uint16_t hi = (uint16_t)(resp[10] | ((uint16_t)resp[11] << 8));
    uint16_t lo = (uint16_t)(resp[12] | ((uint16_t)resp[13] << 8));
    *val_out = ((uint32_t)hi << 16) | (uint32_t)lo;
    return BT_OK;
}

int bt_bccmd_get_raw(uint16_t varid, uint16_t *stat_out, uint16_t *words_out,
                     uint16_t max_words, uint16_t *nwords_out) {
    uint8_t resp[160];
    uint32_t rlen = 0U;
    uint16_t stat = 0U;
    int rc = bccmd_xfer(BT_BCCMD_GETREQ, varid, NULL, 0U,
                        resp, sizeof(resp), &rlen, &stat, 800U);
    if (stat_out != NULL) {
        *stat_out = stat;
    }
    if (rc != BT_OK) {
        if (nwords_out != NULL) {
            *nwords_out = 0U;
        }
        return rc;
    }
    uint16_t avail = (rlen >= 12U) ? (uint16_t)((rlen - 10U) / 2U) : 0U;
    uint16_t n = (avail < max_words) ? avail : max_words;
    if (words_out != NULL) {
        for (uint16_t i = 0U; i < n; i++) {
            words_out[i] = (uint16_t)(resp[10U + i * 2U] |
                                      ((uint16_t)resp[11U + i * 2U] << 8));
        }
    }
    if (nwords_out != NULL) {
        *nwords_out = n;
    }
    return BT_OK;
}

int bt_bcsp_ch_probe(uint8_t ch, const uint8_t *payload, uint16_t plen,
                     uint8_t *rx_ch_out, uint8_t *rx_out, uint32_t rx_cap,
                     uint32_t *rx_len_out, uint32_t timeout_ms) {
    if (!bt_priv_st.bcsp_synced) {
        return BT_ERR_NO_HW;
    }
    if (ch > 15U || (plen > 0U && payload == NULL) || plen > sizeof(bt_priv_rx_pkt.data)) {
        return BT_ERR_INVAL;
    }
    if (rx_len_out != NULL) {
        *rx_len_out = 0U;
    }
    uint8_t seq = bt_priv_st.tx_seq;
    uint8_t expect_ack = (uint8_t)((seq + 1U) & 7U);
    int rc = bt_priv_bcsp_send_pkt(seq, bt_priv_st.rx_ack, 1U, ch, payload, plen);
    if (rc != BT_OK) {
        return rc;
    }
    bt_priv_st.tx_seq = expect_ack;

    uint32_t tries = (timeout_ms < 50U) ? 1U : (timeout_ms / 50U);
    int got_peer_ack = 0;
    for (uint32_t t = 0U; t < tries; t++) {
        uint32_t rlen = 0U;
        rc = bt_priv_bcsp_recv_pkt(&bt_priv_rx_pkt, 50U, NULL, 0U, &rlen);
        if (rc != BT_OK) {
            continue;
        }
        int is_dup = bt_priv_bcsp_handle_rel_ack(&bt_priv_rx_pkt);
        if (bt_priv_rx_pkt.ch == BT_BCSP_CH_LE) {
            bt_priv_bcsp_handle_le(&bt_priv_rx_pkt);
            continue;
        }
        if (((bt_priv_rx_pkt.ack - expect_ack) & 7U) < 4U) {
            got_peer_ack = 1;
        }
        if (is_dup || bt_priv_rx_pkt.ch == BT_BCSP_CH_ACK) {
            continue;
        }
        if (rx_ch_out != NULL) {
            *rx_ch_out = bt_priv_rx_pkt.ch;
        }
        if (rx_out != NULL && rx_cap > 0U) {
            uint32_t n = (bt_priv_rx_pkt.len < rx_cap) ? (uint32_t)bt_priv_rx_pkt.len : rx_cap;
            if (n > 0U) {
                bt_priv_mem_copy(rx_out, bt_priv_rx_pkt.data, n);
            }
            if (rx_len_out != NULL) {
                *rx_len_out = n;
            }
        }
        return BT_OK;
    }
    if (!got_peer_ack && bt_priv_st.tx_seq == expect_ack) {
        bt_priv_st.tx_seq = seq;
    }
    return BT_ERR_TIMEOUT;
}

void bt_drain_unsolicited(uint32_t wait_ms) {
    if (!bt_priv_st.bcsp_synced) {
        return;
    }
    uint32_t slices = (wait_ms < 20U) ? 1U : (wait_ms / 20U);
    for (uint32_t i = 0U; i < slices; i++) {
        uint32_t rlen = 0U;
        if (bt_priv_bcsp_recv_pkt(&bt_priv_rx_pkt, 20U, NULL, 0U, &rlen) != BT_OK) {
            continue;
        }
        int is_dup = bt_priv_bcsp_handle_rel_ack(&bt_priv_rx_pkt);
        if (bt_priv_rx_pkt.ch == BT_BCSP_CH_LE) {
            bt_priv_bcsp_handle_le(&bt_priv_rx_pkt);
            continue;
        }
        if (!is_dup && bt_priv_rx_pkt.ch != BT_BCSP_CH_ACK) {
            bt_priv_record_unexp_pkt(&bt_priv_rx_pkt);
        }
    }
}

int bt_bccmd_ps_next(uint16_t prev_key, uint16_t store, uint16_t *next_key_out) {
    if (next_key_out == NULL) {
        return BT_ERR_INVAL;
    }
    uint8_t pl[6];
    pl[0] = (uint8_t)(prev_key & 0xFFU);
    pl[1] = (uint8_t)((prev_key >> 8) & 0xFFU);
    pl[2] = (uint8_t)(store & 0xFFU);
    pl[3] = (uint8_t)((store >> 8) & 0xFFU);
    pl[4] = 0U;
    pl[5] = 0U;

    uint8_t resp[32];
    uint32_t rlen = 0U;
    uint16_t stat = 0U;
    int rc = bccmd_xfer(BT_BCCMD_GETREQ, BT_BCCMD_VAR_PS_NEXT, pl, 6U,
                        resp, sizeof(resp), &rlen, &stat, 600U);
    if (rc != BT_OK) {
        return rc;
    }
    if (rlen < 16U) {
        return BT_ERR_PROTO;
    }
    *next_key_out = (uint16_t)(resp[14] | ((uint16_t)resp[15] << 8));
    return BT_OK;
}

int bt_bccmd_get_build_id(uint16_t *build_id_out) {
    return bt_bccmd_get_u16(BT_BCCMD_VAR_BUILDID, build_id_out);
}

int bt_bccmd_set_pskey(uint16_t pskey, uint16_t store,
                       const uint16_t *words, uint16_t nwords) {
    if ((nwords > 0U && words == NULL) || nwords > 80U) {
        return BT_ERR_INVAL;
    }
    bt_priv_ps_pl[0] = (uint8_t)(pskey & 0xFFU);
    bt_priv_ps_pl[1] = (uint8_t)((pskey >> 8) & 0xFFU);
    bt_priv_ps_pl[2] = (uint8_t)(nwords & 0xFFU);
    bt_priv_ps_pl[3] = (uint8_t)((nwords >> 8) & 0xFFU);
    bt_priv_ps_pl[4] = (uint8_t)(store & 0xFFU);
    bt_priv_ps_pl[5] = (uint8_t)((store >> 8) & 0xFFU);
    for (uint16_t i = 0U; i < nwords; i++) {
        bt_priv_ps_pl[6U + i * 2U] = (uint8_t)(words[i] & 0xFFU);
        bt_priv_ps_pl[7U + i * 2U] = (uint8_t)((words[i] >> 8) & 0xFFU);
    }
    uint16_t stat = 0U;
    int rc = bccmd_xfer(BT_BCCMD_SETREQ, BT_BCCMD_VAR_PS,
                        bt_priv_ps_pl, (uint16_t)(6U + nwords * 2U),
                        NULL, 0U, NULL, &stat, 600U);
    if (rc == BT_ERR_PROTO) {
        bt_priv_st.bccmd_fail_key = pskey;
        bt_priv_st.bccmd_fail_stat = stat;
    }
    return rc;
}

int bt_bccmd_warm_reset(void) {
    if (!bt_priv_st.bcsp_synced) {
        return BT_ERR_NO_HW;
    }
    uint32_t total_bytes = 18U;
    uint16_t total_words = 9U;
    bt_priv_mem_zero(bt_priv_bccmd_buf, total_bytes);

    uint16_t req_seq = ++bt_priv_bccmd_seq;
    bt_priv_bccmd_buf[0] = (uint8_t)(BT_BCCMD_SETREQ & 0xFFU);
    bt_priv_bccmd_buf[1] = (uint8_t)((BT_BCCMD_SETREQ >> 8) & 0xFFU);
    bt_priv_bccmd_buf[2] = (uint8_t)(total_words & 0xFFU);
    bt_priv_bccmd_buf[3] = (uint8_t)((total_words >> 8) & 0xFFU);
    bt_priv_bccmd_buf[4] = (uint8_t)(req_seq & 0xFFU);
    bt_priv_bccmd_buf[5] = (uint8_t)((req_seq >> 8) & 0xFFU);
    bt_priv_bccmd_buf[6] = (uint8_t)(BT_BCCMD_VAR_WARM_RESET & 0xFFU);
    bt_priv_bccmd_buf[7] = (uint8_t)((BT_BCCMD_VAR_WARM_RESET >> 8) & 0xFFU);

    uint8_t seq = bt_priv_st.tx_seq;
    uint8_t expect_ack = (uint8_t)((seq + 1U) & 7U);
    bt_priv_st.wrst_acked = 0U;

    int rc = bt_priv_bcsp_send_pkt(seq, bt_priv_st.rx_ack, 1U, BT_BCSP_CH_BCCMD,
                           bt_priv_bccmd_buf, (uint16_t)total_bytes);
    if (rc != BT_OK) {
        return rc;
    }
    bt_priv_st.tx_seq = expect_ack;

    for (uint32_t t = 0U; t < 5U; t++) {
        uint32_t rlen = 0U;
        if (bt_priv_bcsp_recv_pkt(&bt_priv_rx_pkt, 30U, NULL, 0U, &rlen) != BT_OK) {
            continue;
        }
        if (bt_priv_rx_pkt.ch == BT_BCSP_CH_LE) {
            if (bt_priv_rx_pkt.len >= 4U &&
                bt_priv_mem_eq4(bt_priv_rx_pkt.data, bt_priv_bcsp_sync)) {
                bt_priv_st.wrst_acked = 2U;
                return BT_OK;
            }
            continue;
        }
        if (((bt_priv_rx_pkt.ack - expect_ack) & 7U) < 4U) {
            bt_priv_st.wrst_acked = 1U;
            return BT_OK;
        }
    }
    return BT_OK;
}

static int apply_pskey_record(uint16_t key, const uint16_t *words, uint16_t nwords) {
    int rc = bt_bccmd_set_pskey(key, BT_PSSTORE_RAM, words, nwords);
    if (rc == BT_OK) {
        bt_priv_st.bccmd_ps_ok++;
        return BT_OK;
    }
    if (rc == BT_ERR_PROTO) {
        bt_priv_st.bccmd_ps_fail++;
        return BT_OK; /* continue on non-fatal PSKey status rejection */
    }
    return rc;
}

static void verify_21f5_readback(void) {
    const struct bt_pskey_entry *ent = NULL;
    for (uint32_t i = 0U; i < g_bt_csr8810_a04_pskey_count; i++) {
        if (g_bt_csr8810_a04_pskeys[i].key == 0x21F5U) {
            ent = &g_bt_csr8810_a04_pskeys[i];
            break;
        }
    }
    if (ent == NULL) {
        return;
    }
    uint16_t rn = 0U;
    int rc = bt_bccmd_get_pskey(0x21F5U, bt_priv_ps_rb, 64U, &rn);
    bt_priv_st.ps_21f5_rb_rc = (int8_t)rc;
    bt_priv_st.ps_21f5_rb_n = (rn > 255U) ? 255U : (uint8_t)rn;
    if (rc != BT_OK) {
        return;
    }
    uint32_t mis = (rn == ent->nwords) ? 0U : 1U;
    uint32_t cmp_n = (rn < ent->nwords) ? (uint32_t)rn : (uint32_t)ent->nwords;
    for (uint32_t i = 0U; i < cmp_n; i++) {
        if (bt_priv_ps_rb[i] != ent->words[i]) {
            mis++;
        }
    }
    bt_priv_st.ps_21f5_rb_mis = (mis > 255U) ? 255U : (uint8_t)mis;
}

int bt_csr8810_bootstrap_mode(uint32_t mode) {
    if (mode > BT_BOOT_MODE_STOCK_KEEP_FTRIM) {
        return BT_ERR_INVAL;
    }

    bt_priv_st.bccmd_build_id = 0U;
    bt_priv_st.bccmd_ps_ok = 0U;
    bt_priv_st.bccmd_ps_fail = 0U;
    bt_priv_st.bccmd_fail_key = 0U;
    bt_priv_st.bccmd_fail_stat = 0U;
    bt_priv_st.warm_reset_done = 0U;
    bt_priv_st.wrst_acked = 0U;
    bt_priv_st.ps_01ea_def[0] = 0U;
    bt_priv_st.ps_01ea_def[1] = 0U;
    bt_priv_st.ps_01bf_def = 0U;
    bt_priv_st.ps_01fe_rb = 0U;
    bt_priv_st.ps_21f5_rb_rc = 0;
    bt_priv_st.ps_21f5_rb_n = 0U;
    bt_priv_st.ps_21f5_rb_mis = 0U;
    bt_priv_st.unexp_count = 0U;
    bt_priv_hq_pkt_len = 0U;
    bt_priv_hq_pkt_full_len = 0U;

    uint16_t bid = 0U;
    int rc = bt_bccmd_get_build_id(&bid);
    if (rc != BT_OK) {
        return rc;
    }
    bt_priv_st.bccmd_build_id = bid;

    /* Read ROM defaults for UART bitrate/config before modifying PSKeys (best-effort). */
    uint16_t rwords[2] = { 0U, 0U };
    uint16_t rlen = 0U;
    if (bt_bccmd_get_pskey(0x01EAU, rwords, 2U, &rlen) == BT_OK && rlen >= 2U) {
        bt_priv_st.ps_01ea_def[0] = rwords[0];
        bt_priv_st.ps_01ea_def[1] = rwords[1];
    }
    rwords[0] = 0U;
    rlen = 0U;
    if (bt_bccmd_get_pskey(0x01BFU, rwords, 1U, &rlen) == BT_OK && rlen >= 1U) {
        bt_priv_st.ps_01bf_def = rwords[0];
    }

    /* Common PSKeys from stock CODE sub_4007AA10 (RAM config 0x600A6A68). */
    static const uint16_t ps_01fe[1] = { 0x6590U }; /* PSKEY_ANA_FREQ = 26000 kHz */
    static const uint16_t ps_01ea_1843k[2] = { 0x001CU, 0x2000U }; /* 1,843,200 bps (seg11 0x600A6A78) */
    static const uint16_t ps_01f6[1] = { 0x0000U }; /* PSKEY_ANA_FTRIM = 0 (ext 26 MHz TCXO) */
    static const uint16_t ps_01f9[1] = { 0x0001U }; /* PSKEY_HOST_INTERFACE = BCSP */
    static const uint16_t ps_025d[1] = { 0x0001U }; /* PSKEY_VM_DISABLE */
    static const uint16_t ps_0001[4] = { 0x0099U, 0x9999U, 0x005BU, 0x0002U }; /* PSKEY_BDADDR */
    static const uint16_t ps_03c3_0[1] = { 0x0000U }; /* DEEP_SLEEP_USE_EXT_CLK = 0 */
    static const uint16_t ps_03c3_1[1] = { 0x0001U }; /* DEEP_SLEEP_USE_EXT_CLK = 1 */
    static const uint16_t ps_2579[1] = { 0x0000U };
    static const uint16_t ps_21e4[1] = { 0x0003U };
    static const uint16_t ps_0229_0[1] = { 0x0000U }; /* DEEP_SLEEP_STATE = disabled */
    static const uint16_t ps_0229_3[1] = { 0x0003U }; /* DEEP_SLEEP_STATE = stock */
    static const uint16_t ps_01c6[1] = { 0x0006U }; /* PSKEY_UART_TX_WINDOW_SIZE */
    static const uint16_t ps_0021[1] = { 0x0014U }; /* PSKEY_MAX_TX_POWER */
    static const uint16_t ps_0017[1] = { 0x0014U }; /* PSKEY_DEFAULT_TX_POWER */
    static const uint16_t ps_01b3[2] = { 0x0800U, 0x0012U }; /* PSKEY_PCM_CONFIG32 */

    static const struct bt_pskey_entry common4_ftrim_def_ps[] = {
        { 0x01FEU, 1U, ps_01fe },
        { 0x01F9U, 1U, ps_01f9 },
        { 0x025DU, 1U, ps_025d },
        { 0x0001U, 4U, ps_0001 },
    };
    static const struct bt_pskey_entry common7_min_ps[] = {
        { 0x01FEU, 1U, ps_01fe },
        { 0x01F6U, 1U, ps_01f6 },
        { 0x01F9U, 1U, ps_01f9 },
        { 0x025DU, 1U, ps_025d },
        { 0x0001U, 4U, ps_0001 },
        { 0x03C3U, 1U, ps_03c3_0 },
        { 0x0229U, 1U, ps_0229_0 },
    };
    static const struct bt_pskey_entry common11_nosleep_ps[] = {
        { 0x01FEU, 1U, ps_01fe },
        { 0x01F6U, 1U, ps_01f6 },
        { 0x01F9U, 1U, ps_01f9 },
        { 0x025DU, 1U, ps_025d },
        { 0x0001U, 4U, ps_0001 },
        { 0x03C3U, 1U, ps_03c3_0 },
        { 0x0229U, 1U, ps_0229_0 },
        { 0x01C6U, 1U, ps_01c6 },
        { 0x0021U, 1U, ps_0021 },
        { 0x0017U, 1U, ps_0017 },
        { 0x01B3U, 2U, ps_01b3 },
    };
    static const struct bt_pskey_entry common13_stock_ps[] = {
        { 0x01FEU, 1U, ps_01fe },
        { 0x01F6U, 1U, ps_01f6 },
        { 0x01F9U, 1U, ps_01f9 },
        { 0x025DU, 1U, ps_025d },
        { 0x0001U, 4U, ps_0001 },
        { 0x03C3U, 1U, ps_03c3_1 },
        { 0x2579U, 1U, ps_2579 },
        { 0x21E4U, 1U, ps_21e4 },
        { 0x0229U, 1U, ps_0229_3 },
        { 0x01C6U, 1U, ps_01c6 },
        { 0x0021U, 1U, ps_0021 },
        { 0x0017U, 1U, ps_0017 },
        { 0x01B3U, 2U, ps_01b3 },
    };
    static const struct bt_pskey_entry common14_stock_1843k_ps[] = {
        { 0x01FEU, 1U, ps_01fe },
        { 0x01EAU, 2U, ps_01ea_1843k },
        { 0x01F6U, 1U, ps_01f6 },
        { 0x01F9U, 1U, ps_01f9 },
        { 0x025DU, 1U, ps_025d },
        { 0x0001U, 4U, ps_0001 },
        { 0x03C3U, 1U, ps_03c3_1 },
        { 0x2579U, 1U, ps_2579 },
        { 0x21E4U, 1U, ps_21e4 },
        { 0x0229U, 1U, ps_0229_3 },
        { 0x01C6U, 1U, ps_01c6 },
        { 0x0021U, 1U, ps_0021 },
        { 0x0017U, 1U, ps_0017 },
        { 0x01B3U, 2U, ps_01b3 },
    };

    static const uint8_t rf12_idx[] = {
        0U, 1U, 2U, 3U, 4U, 5U, 9U, 10U, 13U, 14U, 17U, 18U
    };

    const struct bt_pskey_entry *common_tbl = common13_stock_ps;
    uint32_t common_count = (uint32_t)(sizeof(common13_stock_ps) / sizeof(common13_stock_ps[0]));
    int use_all19 = 0;
    int skip_ftrim = 0;
    int skip_rf12 = 0;
    int skip_21f5 = 0;
    int only_21f5 = 0;
    int switch_1843k = 0;
    int keep_rx = 0;
    uint32_t sync_tries = 10U;

    if (mode == BT_BOOT_MODE_STOCK_NO_21F5) {
        use_all19 = 1;
        skip_21f5 = 1;
    } else if (mode == BT_BOOT_MODE_STOCK_ALL32) {
        use_all19 = 1;
    } else if (mode == BT_BOOT_MODE_STOCK_ALL33_1843K) {
        common_tbl = common14_stock_1843k_ps;
        common_count = (uint32_t)(sizeof(common14_stock_1843k_ps) / sizeof(common14_stock_1843k_ps[0]));
        use_all19 = 1;
        switch_1843k = 1;
    } else if (mode == BT_BOOT_MODE_STOCK_NO21F5_1843K) {
        common_tbl = common14_stock_1843k_ps;
        common_count = (uint32_t)(sizeof(common14_stock_1843k_ps) / sizeof(common14_stock_1843k_ps[0]));
        use_all19 = 1;
        skip_21f5 = 1;
        switch_1843k = 1;
    } else if (mode == BT_BOOT_MODE_NOSLEEP_NO_21F5) {
        common_tbl = common11_nosleep_ps;
        common_count = (uint32_t)(sizeof(common11_nosleep_ps) / sizeof(common11_nosleep_ps[0]));
        use_all19 = 1;
        skip_21f5 = 1;
    } else if (mode == BT_BOOT_MODE_NOSLEEP_ALL32) {
        common_tbl = common11_nosleep_ps;
        common_count = (uint32_t)(sizeof(common11_nosleep_ps) / sizeof(common11_nosleep_ps[0]));
        use_all19 = 1;
        keep_rx = 1;
        sync_tries = 20U;
    } else if (mode == BT_BOOT_MODE_MIN_21F5) {
        common_tbl = common7_min_ps;
        common_count = (uint32_t)(sizeof(common7_min_ps) / sizeof(common7_min_ps[0]));
        use_all19 = 1;
        only_21f5 = 1;
        keep_rx = 1;
        sync_tries = 20U;
    } else if (mode == BT_BOOT_MODE_FTRIM_DEF_21F5) {
        common_tbl = common4_ftrim_def_ps;
        common_count = (uint32_t)(sizeof(common4_ftrim_def_ps) / sizeof(common4_ftrim_def_ps[0]));
        use_all19 = 1;
        only_21f5 = 1;
        keep_rx = 1;
        sync_tries = 20U;
    } else if (mode == BT_BOOT_MODE_MIN_NOPATCH) {
        common_tbl = common4_ftrim_def_ps;
        common_count = (uint32_t)(sizeof(common4_ftrim_def_ps) / sizeof(common4_ftrim_def_ps[0]));
        use_all19 = 0;
        skip_rf12 = 1;
        keep_rx = 1;
        sync_tries = 20U;
    } else if (mode == BT_BOOT_MODE_NOSLEEP_KEEP_FTRIM) {
        common_tbl = common11_nosleep_ps;
        common_count = (uint32_t)(sizeof(common11_nosleep_ps) / sizeof(common11_nosleep_ps[0]));
        use_all19 = 1;
        skip_21f5 = 1;
        skip_ftrim = 1;
    } else if (mode == BT_BOOT_MODE_STOCK_KEEP_FTRIM) {
        common_tbl = common13_stock_ps;
        common_count = (uint32_t)(sizeof(common13_stock_ps) / sizeof(common13_stock_ps[0]));
        use_all19 = 1;
        skip_21f5 = 1;
        skip_ftrim = 1;
    }

    for (uint32_t i = 0U; i < common_count; i++) {
        if (skip_ftrim && common_tbl[i].key == 0x01F6U) {
            continue;
        }
        rc = apply_pskey_record(common_tbl[i].key, common_tbl[i].words, common_tbl[i].nwords);
        if (rc != BT_OK) {
            return rc;
        }
    }

    if (bid == BT_CSR8810_A04_BUILD_ID) {
        if (use_all19) {
            for (uint32_t i = 0U; i < g_bt_csr8810_a04_pskey_count; i++) {
                if (skip_21f5 && g_bt_csr8810_a04_pskeys[i].key == 0x21F5U) {
                    continue;
                }
                if (only_21f5 && g_bt_csr8810_a04_pskeys[i].key != 0x21F5U) {
                    continue;
                }
                rc = apply_pskey_record(g_bt_csr8810_a04_pskeys[i].key,
                                        g_bt_csr8810_a04_pskeys[i].words,
                                        g_bt_csr8810_a04_pskeys[i].nwords);
                if (rc != BT_OK) {
                    return rc;
                }
            }
        } else if (!skip_rf12) {
            for (uint32_t i = 0U; i < (uint32_t)(sizeof(rf12_idx) / sizeof(rf12_idx[0])); i++) {
                uint32_t idx = rf12_idx[i];
                if (idx < g_bt_csr8810_a04_pskey_count) {
                    rc = apply_pskey_record(g_bt_csr8810_a04_pskeys[idx].key,
                                            g_bt_csr8810_a04_pskeys[idx].words,
                                            g_bt_csr8810_a04_pskeys[idx].nwords);
                    if (rc != BT_OK) {
                        return rc;
                    }
                }
            }
        }
    }

    uint16_t rb1fe = 0U;
    uint16_t n1fe = 0U;
    if (bt_bccmd_get_pskey(0x01FEU, &rb1fe, 1U, &n1fe) == BT_OK && n1fe >= 1U) {
        bt_priv_st.ps_01fe_rb = rb1fe;
    }
    if (bid == BT_CSR8810_A04_BUILD_ID && use_all19 && !skip_21f5) {
        verify_21f5_readback();
    }

    /* NO_VARIABLE fence before WARM_RESET (matching sub_4007AA10). */
    uint16_t stat = 0U;
    (void)bccmd_xfer(BT_BCCMD_GETREQ, BT_BCCMD_VAR_NO_VAR,
                     NULL, 0U, NULL, 0U, NULL, &stat, 500U);

    rc = bt_bccmd_warm_reset();
    if (rc != BT_OK) {
        return rc;
    }
    bt_priv_st.warm_reset_done = 1U;
    platform_mdelay(250U);

    if (switch_1843k) {
        rc = bt_usif3_uart_init_stock_1843200(BT_PRTC_8E1);
        if (rc != BT_OK) {
            return rc;
        }
    }

    if (!keep_rx) {
        wr32(USIF3_BASE + USIF3_OFF_ICR, 0xFFFFFFFFU);
        mmio_barrier();
        bt_uart_flush_rx();
    }
    bt_priv_st.last_raw_len = 0U;
    return bt_bcsp_sync(sync_tries);
}

int bt_hci_inquiry_cancel(uint8_t *hci_status_out) {
    uint8_t evt[16];
    uint32_t elen = 0U;
    int rc = bt_bcsp_hci_cmd(HCI_OP_INQUIRY_CANCEL, NULL, 0U,
                             evt, sizeof(evt), &elen, 500U);
    if (rc == BT_OK && elen >= 6U && evt[0] == HCI_EVT_CMD_COMPLETE) {
        if (hci_status_out != NULL) {
            *hci_status_out = evt[5];
        }
        return BT_OK;
    }
    if (hci_status_out != NULL) {
        *hci_status_out = 0xFFU;
    }
    return (rc != BT_OK) ? rc : BT_ERR_PROTO;
}

int bt_csr8810_bootstrap(void) {
    return bt_csr8810_bootstrap_mode(BT_BOOT_MODE_NOSLEEP_KEEP_FTRIM);
}

int bt_bccmd_radiotest(uint16_t test_id, uint16_t p1, uint16_t p2, uint16_t p3,
                       uint16_t *stat_out) {
    uint8_t pl[8];
    pl[0] = (uint8_t)(test_id & 0xFFU);
    pl[1] = (uint8_t)((test_id >> 8) & 0xFFU);
    pl[2] = (uint8_t)(p1 & 0xFFU);
    pl[3] = (uint8_t)((p1 >> 8) & 0xFFU);
    pl[4] = (uint8_t)(p2 & 0xFFU);
    pl[5] = (uint8_t)((p2 >> 8) & 0xFFU);
    pl[6] = (uint8_t)(p3 & 0xFFU);
    pl[7] = (uint8_t)((p3 >> 8) & 0xFFU);
    uint16_t stat = 0U;
    int rc = bccmd_xfer(BT_BCCMD_SETREQ, BT_BCCMD_VAR_RADIOTEST,
                        pl, (uint16_t)sizeof(pl), NULL, 0U, NULL, &stat, 600U);
    if (stat_out != NULL) {
        *stat_out = stat;
    }
    if (rc == BT_ERR_PROTO) {
        bt_priv_st.bccmd_fail_key = BT_BCCMD_VAR_RADIOTEST;
        bt_priv_st.bccmd_fail_stat = stat;
    }
    return rc;
}

static const struct bt_pskey_entry *find_pskey_entry(uint16_t key) {
    for (uint32_t i = 0U; i < g_bt_csr8810_a04_pskey_count; i++) {
        if (g_bt_csr8810_a04_pskeys[i].key == key) {
            return &g_bt_csr8810_a04_pskeys[i];
        }
    }
    return NULL;
}

int bt_patch_probe(uint32_t test_case) {
    if (test_case > 7U) {
        return BT_ERR_INVAL;
    }

    bt_priv_st.bccmd_build_id = 0U;
    bt_priv_st.bccmd_ps_ok = 0U;
    bt_priv_st.bccmd_ps_fail = 0U;
    bt_priv_st.bccmd_fail_key = 0U;
    bt_priv_st.bccmd_fail_stat = 0U;
    bt_priv_st.warm_reset_done = 0U;
    bt_priv_st.wrst_acked = 0U;
    bt_priv_st.unexp_count = 0U;
    bt_priv_hq_pkt_len = 0U;
    bt_priv_hq_pkt_full_len = 0U;

    uint16_t bid = 0U;
    int rc = bt_bccmd_get_build_id(&bid);
    if (rc != BT_OK) {
        return rc;
    }
    bt_priv_st.bccmd_build_id = bid;

    static const uint16_t ps_01fe[1] = { 0x6590U };
    static const uint16_t ps_01f9[1] = { 0x0001U };
    static const uint16_t ps_025d[1] = { 0x0001U };
    static const uint16_t ps_0001[4] = { 0x0099U, 0x9999U, 0x005BU, 0x0002U };
    static const struct bt_pskey_entry base4[] = {
        { 0x01FEU, 1U, ps_01fe },
        { 0x01F9U, 1U, ps_01f9 },
        { 0x025DU, 1U, ps_025d },
        { 0x0001U, 4U, ps_0001 },
    };
    for (uint32_t i = 0U; i < 4U; i++) {
        rc = apply_pskey_record(base4[i].key, base4[i].words, base4[i].nwords);
        if (rc != BT_OK) {
            return rc;
        }
    }

    if (test_case <= 2U) {
        /* 0: 0x212D intact, 1: flip trailer [n-1], 2: flip body [2] */
        const struct bt_pskey_entry *ent = find_pskey_entry(0x212DU);
        if (ent == NULL || ent->nwords < 3U || ent->nwords > 64U) {
            return BT_ERR_NO_HW;
        }
        if (test_case == 0U) {
            rc = apply_pskey_record(0x212DU, ent->words, ent->nwords);
        } else {
            for (uint16_t i = 0U; i < ent->nwords; i++) {
                bt_priv_ps_rb[i] = ent->words[i];
            }
            if (test_case == 1U) {
                bt_priv_ps_rb[ent->nwords - 1U] ^= 0x0001U;
            } else {
                bt_priv_ps_rb[2] ^= 0x0001U;
            }
            rc = apply_pskey_record(0x212DU, bt_priv_ps_rb, ent->nwords);
        }
    } else if (test_case == 3U) {
        /* 0x21F5: minimal enter/leave (no 0xE266) */
        static const uint16_t fn2[2] = { 0xFE0BU, 0xFE0FU };
        rc = apply_pskey_record(0x21F5U, fn2, 2U);
    } else if (test_case == 4U) {
        /* 0x21F5: minimal enter/leave/0xE266 */
        static const uint16_t fn3[3] = { 0xFE0BU, 0xFE0FU, 0xE266U };
        rc = apply_pskey_record(0x21F5U, fn3, 3U);
    } else if (test_case == 5U) {
        /* 0x21F5: stock 58 words with trailer [57] flipped (0xE266 -> 0xE267) */
        const struct bt_pskey_entry *ent = find_pskey_entry(0x21F5U);
        if (ent == NULL || ent->nwords == 0U || ent->nwords > 64U) {
            return BT_ERR_NO_HW;
        }
        for (uint16_t i = 0U; i < ent->nwords; i++) {
            bt_priv_ps_rb[i] = ent->words[i];
        }
        bt_priv_ps_rb[ent->nwords - 1U] ^= 0x0001U;
        rc = apply_pskey_record(0x21F5U, bt_priv_ps_rb, ent->nwords);
    } else if (test_case == 6U) {
        /* 0x21F5: XAP2+ enter; bra -1 (hang test); leave; 0xE266 */
        static const uint16_t fn_loop[4] = { 0xFE0BU, 0xFFE0U, 0xFE0FU, 0xE266U };
        rc = apply_pskey_record(0x21F5U, fn_loop, 4U);
    } else {
        /* 0x21F5: minimal enter/leave/rts (0x00E2) */
        static const uint16_t fn_rts[3] = { 0xFE0BU, 0xFE0FU, 0x00E2U };
        rc = apply_pskey_record(0x21F5U, fn_rts, 3U);
    }
    if (rc != BT_OK) {
        return rc;
    }

    uint16_t stat = 0U;
    (void)bccmd_xfer(BT_BCCMD_GETREQ, BT_BCCMD_VAR_NO_VAR,
                     NULL, 0U, NULL, 0U, NULL, &stat, 500U);
    rc = bt_bccmd_warm_reset();
    if (rc != BT_OK) {
        return rc;
    }
    bt_priv_st.warm_reset_done = 1U;
    platform_mdelay(250U);
    bt_priv_st.last_raw_len = 0U;
    return bt_bcsp_sync(20U);
}

int bt_probe(struct bt_probe_result *res, uint32_t prtc_extra) {
    if (res == NULL) {
        return BT_ERR_INVAL;
    }
    bt_priv_mem_zero(res, (uint32_t)sizeof(*res));

    bt_usif3_dump_regs(&res->regs_before);

    /* Enable MAX8985 GPO2, CLKOUT0 32 kHz, FSYS1 26 MHz, PCL[70], and pulse BT_RST PCL[68]. */
    if (bt_hw_power_on() == BT_OK) {
        res->powered = 1U;
    }

    bt_usif3_set_pinmux(1, BT_PCL49_M0_TX, BT_PCL50_M0_CTS);

    uint32_t prtc_use = (prtc_extra != 0U) ? prtc_extra : BT_PRTC_CODE_8E1;

    /* 1) Try stock CODE 26 MHz 115200 8E1 + BCSP Link Establishment. */
    uint32_t prtc_clean = (prtc_extra != 0U) ? prtc_extra : BT_PRTC_8E1;
    (void)prtc_use;
    bt_priv_st.last_raw_len = 0U;
    int rc = bt_usif3_uart_init_stock(prtc_clean);
    bt_usif3_dump_regs(&res->regs_after);
    if (rc != BT_OK) {
        res->rc = rc;
        return rc;
    }
    res->uart_ok = 1U;
    res->baud_profile = (uint8_t)BT_BAUD_PROF_CODE_26M;

    bt_uart_flush_rx();
    if (bt_bcsp_sync(8U) == BT_OK) {
        res->bcsp_sync_ok = 1U;
        res->rc = BT_OK;
        res->bcsp_raw_len = bt_priv_st.last_raw_len;
        if (res->bcsp_raw_len > 0U) {
            bt_priv_mem_copy(res->bcsp_raw, bt_priv_st.last_raw, res->bcsp_raw_len);
        }
        return BT_OK;
    }
    bt_priv_save_prof_rx(0U);

    /* 2) Try Boot ROM BGR /4 (BGR=0x00CC0097, FDIV=0x17) + BCSP Link Establishment. */
    uint32_t rom_prtc = prtc_clean & 0xFFFFU;
    bt_priv_st.last_raw_len = 0U;
    if (bt_usif3_uart_init(BT_UART_BGR_115200, BT_UART_ROM_FDIV_115200_26M, rom_prtc) == BT_OK) {
        bt_usif3_dump_regs(&res->regs_after);
        res->baud_profile = (uint8_t)BT_BAUD_PROF_ROM_DIV4;
        bt_uart_flush_rx();
        if (bt_bcsp_sync(8U) == BT_OK) {
            res->bcsp_sync_ok = 1U;
            res->rc = BT_OK;
            res->bcsp_raw_len = bt_priv_st.last_raw_len;
            if (res->bcsp_raw_len > 0U) {
                bt_priv_mem_copy(res->bcsp_raw, bt_priv_st.last_raw, res->bcsp_raw_len);
            }
            return BT_OK;
        }
        bt_priv_save_prof_rx(1U);
    }

    /* 3) Try stock CODE 52 MHz 115200 8E1 (FDIV=0x33) + BCSP Link Establishment. */
    bt_priv_st.last_raw_len = 0U;
    if (bt_usif3_uart_init_stock_52m(prtc_clean) == BT_OK) {
        bt_usif3_dump_regs(&res->regs_after);
        res->baud_profile = (uint8_t)BT_BAUD_PROF_CODE_52M;
        bt_uart_flush_rx();
        if (bt_bcsp_sync(8U) == BT_OK) {
            res->bcsp_sync_ok = 1U;
            res->rc = BT_OK;
            res->bcsp_raw_len = bt_priv_st.last_raw_len;
            if (res->bcsp_raw_len > 0U) {
                bt_priv_mem_copy(res->bcsp_raw, bt_priv_st.last_raw, res->bcsp_raw_len);
            }
            return BT_OK;
        }
        bt_priv_save_prof_rx(2U);
    }

    res->bcsp_raw_len = bt_priv_st.last_raw_len;
    if (res->bcsp_raw_len > 0U) {
        bt_priv_mem_copy(res->bcsp_raw, bt_priv_st.last_raw, res->bcsp_raw_len);
    }

    /* 4) Fallback: probe plain H4 HCI_Reset (01 03 0C 00). */
    bt_uart_flush_rx();
    if (bt_uart_write(bt_priv_h4_hci_reset, sizeof(bt_priv_h4_hci_reset)) == BT_OK) {
        res->h4_raw_len = bt_uart_read(res->h4_raw, BT_RAW_CAP, 100U);
        if (res->h4_raw_len >= 4U && res->h4_raw[0] == 0x04U && res->h4_raw[1] == 0x0EU) {
            res->h4_reset_ok = 1U;
            bt_priv_st.proto = BT_PROTO_H4;
            res->rc = BT_OK;
            return BT_OK;
        }
    }

    res->rc = BT_ERR_TIMEOUT;
    return BT_ERR_TIMEOUT;
}