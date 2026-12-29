/*
 * net_tcp.c - Minimal single-socket TCP client (RFC 793).
 */
#include "net_priv.h"

/* ---------- TCP client (RFC 793) ---------- */

static uint16_t tcp_rx_used(void) {
    return (uint16_t)(net_priv_tcp.rx_head - net_priv_tcp.rx_tail);
}

static uint16_t tcp_rx_free(void) {
    return (uint16_t)(NET_TCP_RX_SIZE - tcp_rx_used());
}

static int tcp_send_seg(uint8_t flags, const uint8_t *opts, uint16_t opt_len,
                        uint32_t seq, const uint8_t *payld, uint16_t plen,
                        uint32_t now_ms) {
    uint16_t hdr_len = (uint16_t)(20U + opt_len);
    uint16_t total = (uint16_t)(hdr_len + plen);
    if ((uint32_t)total + 20U > NET_MAX_IP_PKT || (opt_len & 3U) != 0U) {
        return NET_ERR_INVAL;
    }
    uint8_t *seg = net_priv_tx_l4_buf;
    net_priv_put_be16(seg + 0U, net_priv_tcp.local_port);
    net_priv_put_be16(seg + 2U, net_priv_tcp.remote_port);
    net_priv_put_be32(seg + 4U, seq);
    net_priv_put_be32(seg + 8U, net_priv_tcp.rcv_nxt);
    seg[12] = (uint8_t)((hdr_len >> 2) << 4);
    seg[13] = flags;
    net_priv_put_be16(seg + 14U, tcp_rx_free());
    net_priv_put_be16(seg + 16U, 0U);
    net_priv_put_be16(seg + 18U, 0U);
    if (opt_len > 0U && opts != NULL) {
        net_priv_copy(seg + 20U, opts, opt_len);
    }
    if (plen > 0U && payld != NULL) {
        net_priv_copy(seg + hdr_len, payld, plen);
    }
    net_priv_put_be16(seg + 16U, net_priv_cksum_pseudo(net_priv_st.ip, net_priv_tcp.remote_ip, NET_PROTO_TCP, seg, total));
    net_priv_tcp.last_tx_ms = now_ms;
    int rc = net_priv_ip4_send_raw(net_priv_st.ip, net_priv_tcp.remote_ip, NET_PROTO_TCP, seg, total, now_ms);
    if (rc == NET_OK) {
        net_priv_st.tx_tcp++;
    }
    return rc;
}

static int tcp_send_syn(uint32_t now_ms) {
    uint8_t mss_opt[4] = { 2U, 4U, (uint8_t)(NET_TCP_MSS >> 8), (uint8_t)(NET_TCP_MSS & 0xFFU) };
    return tcp_send_seg(NET_TCP_F_SYN, mss_opt, 4U, net_priv_tcp.snd_una, NULL, 0U, now_ms);
}

int net_tcp_connect(uint32_t dst_ip, uint16_t dst_port, uint32_t now_ms) {
    if (net_priv_st.ip == 0U) {
        return NET_ERR_STATE;
    }
    if (dst_ip == 0U || dst_port == 0U) {
        return NET_ERR_INVAL;
    }
    net_priv_last_now_ms = now_ms;
    net_priv_zero(&net_priv_tcp, sizeof(net_priv_tcp));
    net_priv_tcp.remote_ip = dst_ip;
    net_priv_tcp.remote_port = dst_port;
    net_priv_tcp.local_port = (uint16_t)(49152U + (++net_priv_port_ctr & 0x3FFFU));
    net_priv_tcp.snd_una = (now_ms * 1103515245U) ^ (++net_priv_xid_ctr * 2654435761U);
    net_priv_tcp.snd_nxt = net_priv_tcp.snd_una + 1U;
    net_priv_tcp.state = NET_TCP_SYN_SENT;
    net_priv_st.tcp_state = net_priv_tcp.state;
    return tcp_send_syn(now_ms);
}

int net_tcp_is_established(void) {
    return (net_priv_tcp.state == NET_TCP_ESTABLISHED) ? 1 : 0;
}

int net_tcp_is_closed(void) {
    return (net_priv_tcp.state == NET_TCP_CLOSED || net_priv_tcp.state == NET_TCP_RESET) ? 1 : 0;
}

int net_tcp_peer_closed(void) {
    return net_priv_tcp.peer_closed ? 1 : 0;
}

int net_tcp_send(const uint8_t *data, uint16_t len, uint32_t now_ms) {
    if (net_priv_tcp.state != NET_TCP_ESTABLISHED) {
        return NET_ERR_STATE;
    }
    if (data == NULL || len == 0U) {
        return 0;
    }
    if (net_priv_tcp.tx_len > 0U || net_priv_tcp.tx_has_fin) {
        return NET_ERR_BUSY;
    }
    if (len > NET_TCP_TX_SIZE) {
        len = NET_TCP_TX_SIZE;
    }
    if (net_priv_tcp.peer_wnd == 0U) {
        return NET_ERR_BUSY;
    }
    if (len > net_priv_tcp.peer_wnd) {
        len = net_priv_tcp.peer_wnd;
    }
    net_priv_copy(net_priv_tcp.tx_buf, data, len);
    net_priv_tcp.tx_len = len;
    net_priv_tcp.retries = 0U;
    uint32_t seq = net_priv_tcp.snd_una;
    net_priv_tcp.snd_nxt = seq + len;
    int rc = tcp_send_seg(NET_TCP_F_ACK | NET_TCP_F_PSH, NULL, 0U, seq, net_priv_tcp.tx_buf, len, now_ms);
    if (rc != NET_OK) {
        net_priv_tcp.tx_len = 0U;
        net_priv_tcp.snd_nxt = seq;
        return rc;
    }
    return (int)len;
}

uint16_t net_tcp_recv(uint8_t *out, uint16_t cap) {
    if (out == NULL || cap == 0U) {
        return 0U;
    }
    uint16_t avail = tcp_rx_used();
    if (avail == 0U) {
        return 0U;
    }
    uint16_t take = (avail < cap) ? avail : cap;
    for (uint16_t i = 0U; i < take; i++) {
        out[i] = net_priv_tcp.rx_buf[net_priv_tcp.rx_tail & (NET_TCP_RX_SIZE - 1U)];
        net_priv_tcp.rx_tail++;
    }
    return take;
}

void net_tcp_close(uint32_t now_ms) {
    if (net_priv_tcp.state == NET_TCP_ESTABLISHED) {
        net_priv_tcp.state = NET_TCP_FIN_WAIT;
        net_priv_st.tcp_state = net_priv_tcp.state;
        net_priv_tcp.tx_has_fin = 1U;
        net_priv_tcp.retries = 0U;
        uint32_t seq = net_priv_tcp.snd_una + net_priv_tcp.tx_len;
        net_priv_tcp.snd_nxt = seq + 1U;
        (void)tcp_send_seg(NET_TCP_F_FIN | NET_TCP_F_ACK, NULL, 0U, seq, NULL, 0U, now_ms);
    } else {
        net_priv_tcp.state = NET_TCP_CLOSED;
        net_priv_st.tcp_state = net_priv_tcp.state;
    }
}

void net_priv_handle_tcp_rx(uint32_t src_ip, const uint8_t *p, uint16_t len, uint32_t now_ms) {
    if (net_priv_tcp.state == NET_TCP_CLOSED || net_priv_tcp.state == NET_TCP_RESET || len < 20U) {
        return;
    }
    if (net_priv_cksum_pseudo(src_ip, net_priv_st.ip, NET_PROTO_TCP, p, len) != 0U) {
        return;
    }
    uint16_t sport = net_priv_get_be16(p + 0U);
    uint16_t dport = net_priv_get_be16(p + 2U);
    if (src_ip != net_priv_tcp.remote_ip || sport != net_priv_tcp.remote_port || dport != net_priv_tcp.local_port) {
        return;
    }
    uint16_t hdr_len = (uint16_t)(((p[12] >> 4) & 0x0FU) << 2);
    if (hdr_len < 20U || hdr_len > len) {
        return;
    }
    net_priv_st.rx_tcp++;

    uint32_t seq = net_priv_get_be32(p + 4U);
    uint32_t ack = net_priv_get_be32(p + 8U);
    uint8_t flags = p[13];
    uint16_t new_wnd = net_priv_get_be16(p + 14U);
    const uint8_t *payld = p + hdr_len;
    uint16_t plen = (uint16_t)(len - hdr_len);

    if ((flags & NET_TCP_F_RST) != 0U) {
        int valid_rst = (net_priv_tcp.state == NET_TCP_SYN_SENT)
                            ? (((flags & NET_TCP_F_ACK) != 0U) && ack == net_priv_tcp.snd_nxt)
                            : (seq == net_priv_tcp.rcv_nxt);
        if (valid_rst) {
            net_priv_tcp.state = NET_TCP_RESET;
            net_priv_st.tcp_state = net_priv_tcp.state;
            net_priv_tcp.peer_closed = 1U;
        }
        return;
    }

    if (net_priv_tcp.state == NET_TCP_SYN_SENT) {
        if ((flags & (NET_TCP_F_SYN | NET_TCP_F_ACK)) == (NET_TCP_F_SYN | NET_TCP_F_ACK) &&
            ack == net_priv_tcp.snd_nxt) {
            net_priv_tcp.snd_una = ack;
            net_priv_tcp.rcv_nxt = seq + 1U;
            net_priv_tcp.peer_wnd = new_wnd;
            net_priv_tcp.state = NET_TCP_ESTABLISHED;
            net_priv_st.tcp_state = net_priv_tcp.state;
            net_priv_tcp.retries = 0U;
            (void)tcp_send_seg(NET_TCP_F_ACK, NULL, 0U, net_priv_tcp.snd_una, NULL, 0U, now_ms);
        }
        return;
    }

    /* Advance unacked TX window (ignore ACKs beyond snd_nxt). */
    if ((flags & NET_TCP_F_ACK) != 0U) {
        if ((int32_t)(net_priv_tcp.snd_nxt - ack) >= 0) {
            net_priv_tcp.peer_wnd = new_wnd;
            int32_t diff = (int32_t)(ack - net_priv_tcp.snd_una);
            if (diff > 0) {
                if (net_priv_tcp.tx_len > 0U) {
                    uint16_t acked = ((uint32_t)diff >= net_priv_tcp.tx_len)
                                         ? net_priv_tcp.tx_len : (uint16_t)diff;
                    if (acked < net_priv_tcp.tx_len) {
                        for (uint16_t i = 0U; i < (uint16_t)(net_priv_tcp.tx_len - acked); i++) {
                            net_priv_tcp.tx_buf[i] = net_priv_tcp.tx_buf[i + acked];
                        }
                    }
                    net_priv_tcp.tx_len = (uint16_t)(net_priv_tcp.tx_len - acked);
                    net_priv_tcp.snd_una += acked;
                    diff -= (int32_t)acked;
                }
                if (net_priv_tcp.tx_has_fin && diff > 0) {
                    net_priv_tcp.tx_has_fin = 0U;
                    net_priv_tcp.snd_una++;
                    if (net_priv_tcp.state == NET_TCP_FIN_WAIT && net_priv_tcp.peer_closed) {
                        net_priv_tcp.state = NET_TCP_CLOSED;
                        net_priv_st.tcp_state = net_priv_tcp.state;
                    }
                }
                net_priv_tcp.retries = 0U;
            }
        }
    }

    int need_ack = 0;
    if (plen > 0U) {
        if (seq == net_priv_tcp.rcv_nxt) {
            uint16_t space = tcp_rx_free();
            uint16_t take = (plen < space) ? plen : space;
            for (uint16_t i = 0U; i < take; i++) {
                net_priv_tcp.rx_buf[net_priv_tcp.rx_head & (NET_TCP_RX_SIZE - 1U)] = payld[i];
                net_priv_tcp.rx_head++;
            }
            net_priv_tcp.rcv_nxt += take;
            need_ack = 1;
        } else {
            need_ack = 1; /* duplicate/out-of-order: re-ACK expected seq */
        }
    }
    if ((flags & NET_TCP_F_FIN) != 0U && seq + plen == net_priv_tcp.rcv_nxt) {
        net_priv_tcp.rcv_nxt++;
        net_priv_tcp.peer_closed = 1U;
        need_ack = 1;
        if (net_priv_tcp.state == NET_TCP_FIN_WAIT && !net_priv_tcp.tx_has_fin) {
            net_priv_tcp.state = NET_TCP_CLOSED;
            net_priv_st.tcp_state = net_priv_tcp.state;
        }
    }
    if (need_ack) {
        (void)tcp_send_seg(NET_TCP_F_ACK, NULL, 0U, net_priv_tcp.snd_una + net_priv_tcp.tx_len,
                           NULL, 0U, now_ms);
    }
}


void net_priv_tcp_tick(uint32_t now_ms) {
    if ((net_priv_tcp.state == NET_TCP_SYN_SENT || net_priv_tcp.state == NET_TCP_FIN_WAIT ||
         (net_priv_tcp.state == NET_TCP_ESTABLISHED && net_priv_tcp.tx_len > 0U)) &&
        (uint32_t)(now_ms - net_priv_tcp.last_tx_ms) >= 1000U) {
        if (net_priv_tcp.state == NET_TCP_FIN_WAIT &&
            net_priv_tcp.tx_len == 0U && !net_priv_tcp.tx_has_fin) {
            net_priv_tcp.last_tx_ms = now_ms;
            if (net_priv_tcp.retries >= 4U) {
                net_priv_tcp.state = NET_TCP_RESET;
                net_priv_st.tcp_state = net_priv_tcp.state;
            } else {
                net_priv_tcp.retries++;
            }
            return;
        }
        if (net_priv_tcp.retries >= 4U) {
            net_priv_tcp.state = NET_TCP_RESET;
            net_priv_st.tcp_state = net_priv_tcp.state;
        } else {
            net_priv_tcp.retries++;
            if (net_priv_tcp.state == NET_TCP_SYN_SENT) {
                (void)tcp_send_syn(now_ms);
            } else if (net_priv_tcp.tx_len > 0U) {
                (void)tcp_send_seg(NET_TCP_F_ACK | NET_TCP_F_PSH, NULL, 0U,
                                   net_priv_tcp.snd_una, net_priv_tcp.tx_buf,
                                   net_priv_tcp.tx_len, now_ms);
            } else if (net_priv_tcp.tx_has_fin) {
                (void)tcp_send_seg(NET_TCP_F_FIN | NET_TCP_F_ACK, NULL, 0U,
                                   net_priv_tcp.snd_una, NULL, 0U, now_ms);
            }
        }
    }
}
