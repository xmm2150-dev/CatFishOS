/*
 * net_priv.h - Internal declarations shared between net.c and net_tcp.c.
 */
#ifndef CATFISHOS_NET_PRIV_H
#define CATFISHOS_NET_PRIV_H

#include "net.h"

#define NET_MAX_IP_PKT      1500U
#define NET_TCP_RX_SIZE     2048U
#define NET_TCP_TX_SIZE     1024U
#define NET_TCP_MSS         1360U

#define NET_TCP_F_FIN        0x01U
#define NET_TCP_F_SYN        0x02U
#define NET_TCP_F_RST        0x04U
#define NET_TCP_F_PSH        0x08U
#define NET_TCP_F_ACK        0x10U

struct tcp_ctx {
    uint8_t  state;
    uint8_t  peer_closed;
    uint8_t  tx_has_fin;
    uint8_t  retries;
    uint16_t local_port;
    uint16_t remote_port;
    uint32_t remote_ip;
    uint32_t snd_una;
    uint32_t snd_nxt;
    uint32_t rcv_nxt;
    uint32_t last_tx_ms;
    uint16_t peer_wnd;
    uint16_t tx_len;
    uint8_t  tx_buf[NET_TCP_TX_SIZE];
    uint16_t rx_head;
    uint16_t rx_tail;
    uint8_t  rx_buf[NET_TCP_RX_SIZE];
};

extern struct net_state net_priv_st;
extern struct tcp_ctx   net_priv_tcp;
extern uint8_t          net_priv_tx_l4_buf[NET_MAX_IP_PKT - 20U];
extern uint16_t         net_priv_port_ctr;
extern uint32_t         net_priv_xid_ctr;
extern uint32_t         net_priv_last_now_ms;

void     net_priv_zero(void *dst, size_t n);
void     net_priv_copy(void *dst, const void *src, size_t n);
uint16_t net_priv_get_be16(const uint8_t *p);
void     net_priv_put_be16(uint8_t *p, uint16_t v);
uint32_t net_priv_get_be32(const uint8_t *p);
void     net_priv_put_be32(uint8_t *p, uint32_t v);
uint16_t net_priv_cksum_pseudo(uint32_t src_ip, uint32_t dst_ip, uint8_t proto,
                               const uint8_t *data, uint32_t len);
int      net_priv_ip4_send_raw(uint32_t src_ip, uint32_t dst_ip, uint8_t proto,
                               const uint8_t *payld, uint16_t plen, uint32_t now_ms);

void net_priv_handle_tcp_rx(uint32_t src_ip, const uint8_t *p, uint16_t len, uint32_t now_ms);
void net_priv_tcp_tick(uint32_t now_ms);

#endif
